/**
 * @file fsdecodedtexturecache.cpp
 * @brief Disk cache of decoded texture pixels, so textures seen before skip JPEG2000 decoding
 *
 * $LicenseInfo:firstyear=2026&license=viewerlgpl$
 * Phoenix Firestorm Viewer Source Code
 * Copyright (C) 2026, The Phoenix Firestorm Project, Inc.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation;
 * version 2.1 of the License only.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301  USA
 *
 * The Phoenix Firestorm Project, Inc., 1831 Oakwood Drive, Fairmont, Minnesota 56031-3225 USA
 * http://www.firestormviewer.org
 * $/LicenseInfo$
 */

#include "llviewerprecompiledheaders.h"

#include "fsdecodedtexturecache.h"

#include "fsyspath.h"
#include "llagent.h"
#include "llcallbacklist.h"
#include "lldir.h"
#include "llfile.h"
#include "llfloaterreg.h"
#include "llimageworker.h"
#include "llviewercontrol.h"
#include "llviewerregion.h"
#include "threadpool.h"

#ifdef LL_USESYSTEMLIBS
# include <zlib.h>
#else
# include "zlib-ng/zlib.h"
#endif

#include <algorithm>
#include <filesystem>
#include <vector>

// File name: <uuid>.<discard>.<width>.<height>.<components>.<region>.fsdt, so the index can be
// rebuilt from a directory listing without opening anything (names without the region field are
// from before region tags and count as unknown region). The file is a small header and the
// pixels, deflated when that saves space.
namespace
{
    constexpr char ENTRY_EXTENSION[] = ".fsdt";
    constexpr char TEMP_EXTENSION[] = ".tmp";
    constexpr U32 FILE_MAGIC = 0x54444346; // "FCDT"
    constexpr U32 FILE_VERSION = 1;
    // Most halvings a load may do to serve a lower resolution than the one stored
    constexpr S32 MAX_LOAD_HALVINGS = 1;
    // Most loads running at once (see tryReserveLoad)
    constexpr S32 MAX_LOADS_IN_FLIGHT = 3;

    struct FileHeader
    {
        U32 mMagic;
        U32 mVersion;
        U16 mWidth;
        U16 mHeight;
        U8 mComponents;
        S8 mDiscard;
        U8 mCompressed;
        U8 mPad;
        U32 mRawSize;
        U32 mDataSize;
    };
}

std::atomic<bool> FSDecodedTextureCache::sEnabled{ false };
std::atomic<U32> FSDecodedTextureCache::sMode{ FSDecodedTextureCache::MODE_LISTED_ONLY };
std::atomic<U32> FSDecodedTextureCache::sMaxMB{ 20480 };
std::atomic<U32> FSDecodedTextureCache::sMinSize{ 256 };
std::atomic<bool> FSDecodedTextureCache::sUncompressed{ false };

// static
FSDecodedTextureCache& FSDecodedTextureCache::instance()
{
    // Never destroyed: as a static its writer pool was destroyed after main returned, when the fiber
    // machinery its queue locks is gone; the lock threw (boost lock_error) out of a destructor and every exit
    // ended in std::terminate, with Windows then holding the process for minutes over its crash report.
    // shutdown() closes the pool in LLAppViewer::cleanup; the process's exit ends its thread.
    //static FSDecodedTextureCache sInstance;
    //return sInstance;
    static FSDecodedTextureCache* sInstance = new FSDecodedTextureCache();
    return *sInstance;
}

// static
S64 FSDecodedTextureCache::now()
{
    return (S64)std::filesystem::file_time_type::clock::now().time_since_epoch().count();
}

// FNV-1a offset basis, i.e. the hash an empty name had before empty names counted as unknown
constexpr U32 EMPTY_NAME_HASH = 2166136261u;

// static
U32 FSDecodedTextureCache::regionHash(const std::string& name)
{
    // FNV-1a over the lower case name, stable between sessions. 0 means unknown.
    if (name.empty())
    {
        return 0;
    }
    U32 hash = EMPTY_NAME_HASH;
    for (char c : name)
    {
        hash ^= (U8)tolower((U8)c);
        hash *= 16777619u;
    }
    return hash ? hash : 1;
}

void FSDecodedTextureCache::init(const std::string& cache_dir, bool purge, bool read_only)
{
    mDir = cache_dir;
    mReadOnly = read_only;

    auto bind_setting = [](const char* name, auto apply)
    {
        if (LLControlVariable* control = gSavedSettings.getControl(name))
        {
            apply(control->getValue());
            control->getSignal()->connect([apply](LLControlVariable*, const LLSD& value, const LLSD&) { apply(value); });
        }
    };
    bind_setting("FSDecodedTextureCache", [](const LLSD& value) { sEnabled = value.asBoolean(); });
    bind_setting("FSDecodedTextureCacheSizeMB", [](const LLSD& value) { sMaxMB = (U32)llmax(value.asInteger(), 0); });
    bind_setting("FSDecodedTextureCacheMinSize", [](const LLSD& value) { sMinSize = (U32)llmax(value.asInteger(), 0); });
    bind_setting("FSDecodedTextureCacheUncompressed", [](const LLSD& value) { sUncompressed = value.asBoolean(); });
    bind_setting("FSDecodedTextureCacheMode", [this](const LLSD& value)
        {
            sMode = (U32)llclamp(value.asInteger(), (LLSD::Integer)MODE_ALL, (LLSD::Integer)MODE_LISTED_ONLY);
            applyModeToEntries();
        });
    bind_setting("FSDecodedTextureCacheRegions", [this](const LLSD& value)
        {
            setPinnedRegions(value.asString());
            applyModeToEntries();
        });
    // Decode ordering lives in llimage, which can't read settings
    bind_setting("FSPrioritizeTextureDecodes", [](const LLSD& value) { LLImageDecodeThread::sPrioritize = value.asBoolean(); });

    gAgent.addRegionChangedCallback([this]() { onRegionChanged(); });

    // Up to FSDecodedTextureCacheSizeMB of files: deleting them here, on the main thread before
    // the login screen, froze startup for minutes after a cache clear. The folder is moved aside instead
    // and deleted by the writer thread below.
    if (purge && !read_only)
    {
        LL_INFOS("DecodedTextureCache") << "Purging " << mDir << LL_ENDL;
        if (!moveDirAside())
        {
            gDirUtilp->deleteDirAndContents(mDir);
        }
    }
    LLFile::mkdir(mDir);

    mWriter = std::make_unique<LL::ThreadPool>("FSDecodedTextureCache", 1);
    mWriter->start();
#if LL_WINDOWS
    // Its writes are many MB a texture (more uncompressed) and come in bursts when arriving
    // somewhere: in background mode Windows gives its disk and memory use the lowest priority, so they
    // no longer hold up the rest of the viewer's file access
    mWriter->getQueue().post([]()
        {
            SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_BEGIN);
        });
#endif
    mWriter->getQueue().post([this]() { scan(); });
    // after the index: the cache is usable while old folders are still being deleted
    if (!read_only)
    {
        mWriter->getQueue().post([this]() { deleteOldDirs(); });
    }
}

namespace
{
    constexpr const char* OLD_DIR_MARK = ".old.";
}

bool FSDecodedTextureCache::moveDirAside()
{
    std::error_code ec;
    if (!std::filesystem::exists(fsyspath(mDir), ec))
    {
        return true; // nothing to delete
    }
    const std::string aside = mDir + OLD_DIR_MARK + std::to_string((U64)LLTimer::getTotalTime());
    std::filesystem::rename(fsyspath(mDir), fsyspath(aside), ec);
    if (ec)
    {
        LL_WARNS("DecodedTextureCache") << "Could not move " << mDir << " aside (" << ec.message() << "), deleting it now" << LL_ENDL;
        return false;
    }
    return true;
}

void FSDecodedTextureCache::deleteOldDirs()
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;
    const fsyspath dir(mDir);
    const std::filesystem::path parent = dir.parent_path();
    const std::string prefix = fsyspath(dir.filename()).string() + OLD_DIR_MARK;
    std::vector<std::filesystem::path> old_dirs;
    std::error_code ec;
    for (std::filesystem::directory_iterator iter(parent, ec), end; !ec && iter != end; iter.increment(ec))
    {
        std::error_code entry_ec;
        if (iter->is_directory(entry_ec) && fsyspath(iter->path().filename()).string().rfind(prefix, 0) == 0)
        {
            old_dirs.push_back(iter->path());
        }
    }
    U32 files = 0;
    for (const auto& old_dir : old_dirs)
    {
        // file by file, so shutdown doesn't wait for gigabytes to go; what's left goes next session
        for (std::filesystem::directory_iterator iter(old_dir, ec), end; !ec && iter != end; iter.increment(ec))
        {
            if (mStopping)
            {
                return;
            }
            std::error_code entry_ec;
            std::filesystem::remove(iter->path(), entry_ec);
            ++files;
        }
        std::filesystem::remove_all(old_dir, ec);
    }
    if (!old_dirs.empty())
    {
        LL_INFOS("DecodedTextureCache") << "Deleted " << old_dirs.size() << " old cache folder(s), " << files << " files" << LL_ENDL;
    }
}

void FSDecodedTextureCache::shutdown()
{
    mReady = false;
    mStopping = true; // a background deletion stops
    if (mWriter)
    {
        mWriter->close();
    }
}

void FSDecodedTextureCache::clear()
{
    mReady = false;
    {
        std::lock_guard<std::mutex> lock(mMutex);
        mEntries.clear();
        mTotalBytes = 0;
    }
    if (mWriter && !mReadOnly)
    {
        // moved aside and deleted file by file, so exiting soon after doesn't wait for it
        mWriter->getQueue().post([this]()
            {
                if (!moveDirAside())
                {
                    gDirUtilp->deleteDirAndContents(mDir);
                }
                LLFile::mkdir(mDir);
                mReady = true;
                deleteOldDirs();
            });
    }
}

// Main thread
void FSDecodedTextureCache::onRegionChanged()
{
    LLViewerRegion* regionp = gAgent.getRegion();
    if (!regionp)
    {
        return;
    }
    // The region changes before its handshake brings the name. Until then nothing is tagged with
    // the old region (current region mode stores nothing), and the name is checked again shortly.
    const U32 region = regionHash(regionp->getName());
    if (!region)
    {
        mCurrentRegion = 0;
        doAfterInterval([this]() { onRegionChanged(); }, 0.5f);
        return;
    }
    const U32 previous = mCurrentRegion.exchange(region);
    if (region == previous)
    {
        return;
    }
    LL_DEBUGS("DecodedTextureCache") << "Region " << regionp->getName() << " (" << region << ")" << LL_ENDL;

    // Also on the first region of a session: logging in somewhere else leaves the last session's
    // region behind just like flying there would
    applyModeToEntries();
}

// Main thread (or init). Current region mode keeps only this region and the listed ones, listed
// only mode just the listed ones. Other modes leave it to size based eviction.
void FSDecodedTextureCache::applyModeToEntries()
{
    if (!mWriter || mReadOnly || !mReady)
    {
        return; // scan() applies it once the index is built
    }
    const U32 mode = sMode;
    const U32 region = mCurrentRegion;
    if (mode == MODE_CURRENT_REGION && region)
    {
        mWriter->getQueue().post([this, region]() { dropOtherRegions(region); });
    }
    else if (mode == MODE_LISTED_ONLY)
    {
        mWriter->getQueue().post([this]() { dropOtherRegions(0); });
    }
}

// Main thread
void FSDecodedTextureCache::setPinnedRegions(const std::string& names)
{
    std::unordered_set<U32> pinned;
    std::string name;
    auto flush = [&]()
    {
        LLStringUtil::trim(name);
        if (!name.empty())
        {
            pinned.insert(regionHash(name));
        }
        name.clear();
    };
    for (char c : names)
    {
        if (c == ',' || c == ';' || c == '\n')
        {
            flush();
        }
        else
        {
            name += c;
        }
    }
    flush();

    std::lock_guard<std::mutex> lock(mMutex);
    mPinnedRegions.swap(pinned);
}

bool FSDecodedTextureCache::isPinned(U32 region) const
{
    return region && mPinnedRegions.count(region);
}

bool FSDecodedTextureCache::allowsLoad(const Entry& entry) const
{
    const U32 region = mCurrentRegion;
    switch (sMode)
    {
    case MODE_LISTED_ONLY:
        // A region that isn't listed neither writes nor reads: textures shared with a listed region
        // (skins, common store textures) were otherwise read in every region, taking the load slots
        // and the disk during the burst after a teleport
        return isPinned(region);
    case MODE_CURRENT_REGION:
        // dropOtherRegions() runs on the writer thread some time after arriving: until then the
        // departed region's entries are still indexed. Untagged entries from before region tags
        // are kept by it and tagged when used.
        return !entry.mRegion || (region && entry.mRegion == region) || isPinned(entry.mRegion);
    default:
        return true;
    }
}

bool FSDecodedTextureCache::wantsStore(bool from_texture_cache) const
{
    if (!isEnabled() || mReadOnly)
    {
        return false;
    }
    const U32 region = mCurrentRegion;
    {
        std::lock_guard<std::mutex> lock(mMutex);
        if (isPinned(region))
        {
            return true;
        }
    }
    switch (sMode)
    {
    case MODE_ALL:
        return true;
    case MODE_REVISITED:
        return from_texture_cache;
    case MODE_CURRENT_REGION:
        return region != 0; // only once we know which region this belongs to
    default:
        return false; // listed only, and the current region isn't listed
    }
}

std::string FSDecodedTextureCache::entryPath(const LLUUID& id, const Entry& entry) const
{
    return llformat("%s%s%s.%d.%u.%u.%u.%08x%s", mDir.c_str(), gDirUtilp->getDirDelimiter().c_str(), id.asString().c_str(),
                    (S32)entry.mDiscard, (U32)entry.mWidth, (U32)entry.mHeight, (U32)entry.mComponents, entry.mRegion, ENTRY_EXTENSION);
}

bool FSDecodedTextureCache::parseEntryName(const std::string& name, LLUUID& id, Entry& entry) const
{
    constexpr size_t UUID_LENGTH = 36;
    const size_t ext_len = sizeof(ENTRY_EXTENSION) - 1;
    if (name.size() <= UUID_LENGTH + ext_len || name.compare(name.size() - ext_len, ext_len, ENTRY_EXTENSION) != 0)
    {
        return false;
    }
    const std::string uuid_str = name.substr(0, UUID_LENGTH);
    if (!LLUUID::validate(uuid_str))
    {
        return false;
    }
    id.set(uuid_str);

    S32 discard = 0;
    U32 width = 0, height = 0, components = 0, region = 0;
    const std::string fields = name.substr(UUID_LENGTH, name.size() - UUID_LENGTH - ext_len);
    const int count = sscanf(fields.c_str(), ".%d.%u.%u.%u.%x", &discard, &width, &height, &components, &region);
    if (count < 4 ||
        discard < 0 || discard > MAX_DISCARD_LEVEL || width == 0 || height == 0 || width > 65535 || height > 65535 ||
        components < 1 || components > 4)
    {
        return false;
    }
    entry.mDiscard = (S8)discard;
    entry.mWidth = (U16)width;
    entry.mHeight = (U16)height;
    entry.mComponents = (U8)components;
    entry.mRegion = count == 5 && region != EMPTY_NAME_HASH ? region : 0;
    return true;
}

// Writer thread
void FSDecodedTextureCache::scan()
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;
    std::unordered_map<LLUUID, std::pair<Entry, std::filesystem::path>> found;
    std::vector<std::filesystem::path> stale;
    U64 total = 0;

    std::error_code ec;
    for (std::filesystem::directory_iterator iter(fsyspath(mDir), ec), end; !ec && iter != end; iter.increment(ec))
    {
        // directory_entry members come from the listing, no per file stat on Windows
        const std::filesystem::directory_entry& dir_entry = *iter;
        std::error_code entry_ec;
        if (!dir_entry.is_regular_file(entry_ec) || entry_ec)
        {
            continue;
        }

        const std::string name = fsyspath(dir_entry.path().filename()).string();
        LLUUID id;
        Entry entry;
        if (!parseEntryName(name, id, entry))
        {
            // leftovers of interrupted writes
            if (name.size() > 4 && name.compare(name.size() - 4, 4, TEMP_EXTENSION) == 0)
            {
                stale.push_back(dir_entry.path());
            }
            continue;
        }
        entry.mFileBytes = dir_entry.file_size(entry_ec);
        entry.mLastUse = entry_ec ? 0 : (S64)dir_entry.last_write_time(entry_ec).time_since_epoch().count();

        auto [it, inserted] = found.try_emplace(id, entry, dir_entry.path());
        if (!inserted)
        {
            // keep the higher resolution one
            if (entry.mDiscard < it->second.first.mDiscard)
            {
                stale.push_back(it->second.second);
                total -= it->second.first.mFileBytes;
                it->second = { entry, dir_entry.path() };
            }
            else
            {
                stale.push_back(dir_entry.path());
                continue;
            }
        }
        total += entry.mFileBytes;
    }

    for (const auto& path : stale)
    {
        std::filesystem::remove(path, ec);
    }

    std::unordered_map<LLUUID, Entry> entries;
    entries.reserve(found.size());
    for (auto& [id, entry_path] : found)
    {
        entries.emplace(id, entry_path.first);
    }
    {
        std::lock_guard<std::mutex> lock(mMutex);
        mEntries.swap(entries);
        mTotalBytes = total;
    }
    LL_INFOS("DecodedTextureCache") << "Indexed " << found.size() << " decoded textures, " << (total >> 20) << " MB" << LL_ENDL;
    mReady = true;

    const U32 region = mCurrentRegion;
    if (sMode == MODE_CURRENT_REGION && region)
    {
        dropOtherRegions(region);
    }
    else if (sMode == MODE_LISTED_ONLY)
    {
        dropOtherRegions(0);
    }
    evictIfNeeded();
}

bool FSDecodedTextureCache::canLoad(const LLUUID& id, S32 discard) const
{
    if (!isEnabled() || discard < 0)
    {
        return false;
    }
    std::lock_guard<std::mutex> lock(mMutex);
    auto it = mEntries.find(id);
    if (it == mEntries.end() || it->second.mDiscard > discard || !allowsLoad(it->second))
    {
        return false;
    }
    const Entry& entry = it->second;
    const S32 shift = discard - entry.mDiscard;
    // A load reads the whole stored file, 4x the requested pixels per halving: further down, the
    // normal decode of the J2C stream (which only reads what it needs) is cheaper than the disk read
    if (shift > MAX_LOAD_HALVINGS)
    {
        return false;
    }
    // halving needs sizes that divide evenly
    if (((entry.mWidth >> shift) << shift) != entry.mWidth || ((entry.mHeight >> shift) << shift) != entry.mHeight)
    {
        return false;
    }
    const U32 width = entry.mWidth >> shift;
    const U32 height = entry.mHeight >> shift;
    return width > 0 && height > 0 && llmax(width, height) >= sMinSize;
}

bool FSDecodedTextureCache::tryReserveLoad()
{
    S32 in_flight = mLoadsInFlight.load(std::memory_order_relaxed);
    while (in_flight < MAX_LOADS_IN_FLIGHT)
    {
        if (mLoadsInFlight.compare_exchange_weak(in_flight, in_flight + 1, std::memory_order_acq_rel))
        {
            return true;
        }
    }
    return false;
}

void FSDecodedTextureCache::releaseLoad()
{
    mLoadsInFlight.fetch_sub(1, std::memory_order_acq_rel);
}

// Decode pool
LLPointer<LLImageRaw> FSDecodedTextureCache::load(const LLUUID& id, S32 discard)
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;
    Entry entry;
    {
        std::lock_guard<std::mutex> lock(mMutex);
        auto it = mEntries.find(id);
        // Also checks the region again: the agent may have left it while this load waited its turn
        if (it == mEntries.end() || it->second.mDiscard > discard || !allowsLoad(it->second))
        {
            return nullptr;
        }
        entry = it->second;
        it->second.mLastUse = now();
    }

    const std::string path = entryPath(id, entry);
    LLPointer<LLImageRaw> raw;
    bool ok = false;
    if (LLFILE* fp = LLFile::fopen(path, LLFILE_MODE("rb")))
    {
        FileHeader header{};
        if (fread(&header, sizeof(header), 1, fp) == 1 &&
            header.mMagic == FILE_MAGIC && header.mVersion == FILE_VERSION &&
            header.mWidth == entry.mWidth && header.mHeight == entry.mHeight &&
            header.mComponents == entry.mComponents && header.mDiscard == entry.mDiscard &&
            header.mRawSize == (U32)entry.mWidth * entry.mHeight * entry.mComponents)
        {
            raw = new LLImageRaw(entry.mWidth, entry.mHeight, entry.mComponents);
            U8* dest = raw->getData();
            // The packed size comes from the file: a damaged one must not ask for gigabytes
            const bool size_ok = header.mCompressed
                ? header.mDataSize > 0 && header.mDataSize <= compressBound(header.mRawSize)
                : header.mDataSize == header.mRawSize;
            if (dest && size_ok && raw->getDataSize() >= (S32)header.mRawSize)
            {
                if (header.mCompressed)
                {
                    std::vector<U8> packed(header.mDataSize);
                    uLongf dest_len = header.mRawSize;
                    ok = fread(packed.data(), 1, packed.size(), fp) == packed.size() &&
                         uncompress(dest, &dest_len, packed.data(), (uLong)packed.size()) == Z_OK &&
                         dest_len == header.mRawSize;
                }
                else
                {
                    ok = fread(dest, 1, header.mRawSize, fp) == header.mRawSize;
                }
            }
        }
        LLFile::close(fp);
    }

    if (!ok)
    {
        LL_DEBUGS("DecodedTextureCache") << "Dropping unreadable entry " << path << LL_ENDL;
        ++mLoadFailures;
        // Only the entry that was read: the writer may have replaced or retagged it since, which
        // moves the file, and the new one is fine
        dropEntry(id, &path);
        return nullptr;
    }
    ++mLoads;

    // Used in this region now: tag it so leaving the region it came from doesn't drop it
    const U32 region = mCurrentRegion;
    bool retag_here = false;
    if (region && entry.mRegion != region && mWriter && !mReadOnly)
    {
        if (sMode == MODE_CURRENT_REGION)
        {
            retag_here = true;
        }
        else if (sMode == MODE_LISTED_ONLY)
        {
            std::lock_guard<std::mutex> lock(mMutex);
            retag_here = isPinned(region);
        }
    }
    if (retag_here)
    {
        mWriter->getQueue().post([this, id, region]() { retag(id, region); });
    }

    // Halve down to the requested resolution
    S32 width = entry.mWidth;
    S32 height = entry.mHeight;
    for (S32 level = entry.mDiscard; level < discard; ++level)
    {
        width >>= 1;
        height >>= 1;
        LLPointer<LLImageRaw> smaller = new LLImageRaw((U16)width, (U16)height, entry.mComponents);
        if (!smaller->getData())
        {
            return nullptr;
        }
        LLImageBase::generateMip(raw->getData(), smaller->getData(), width, height, entry.mComponents);
        raw = smaller;
    }

    raw->computeAlphaInfo();
    return raw;
}

// Main thread
void FSDecodedTextureCache::setAvatarOnly(const LLUUID& id, bool avatar_only)
{
    std::lock_guard<std::mutex> lock(mAvatarOnlyMutex);
    if (avatar_only)
    {
        mAvatarOnly.insert(id);
    }
    else
    {
        mAvatarOnly.erase(id);
    }
}

// Any thread
bool FSDecodedTextureCache::isAvatarOnly(const LLUUID& id) const
{
    std::lock_guard<std::mutex> lock(mAvatarOnlyMutex);
    return mAvatarOnly.count(id) != 0;
}

// Fetch thread
void FSDecodedTextureCache::store(const LLUUID& id, const LLPointer<LLImageRaw>& raw, S32 discard)
{
    if (!isEnabled() || mReadOnly || raw.isNull() || discard < 0 || discard > MAX_DISCARD_LEVEL)
    {
        return;
    }
    if (isAvatarOnly(id))
    {
        return;
    }
    const U16 width = raw->getWidth();
    const U16 height = raw->getHeight();
    const U8 components = (U8)raw->getComponents();
    if (components < 1 || components > 4 || llmax(width, height) < sMinSize)
    {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(mMutex);
        auto it = mEntries.find(id);
        // Each pending write holds its decoded pixels in memory: with the writer at
        // background priority behind a busy disk, stop queueing more than this and keep the rest for
        // another visit
        if (mPendingWrites.size() >= 48)
        {
            return;
        }
        if ((it != mEntries.end() && it->second.mDiscard <= discard) || !mPendingWrites.insert(id).second)
        {
            return;
        }
    }
    const U32 region = mCurrentRegion;
    mWriter->getQueue().post([this, id, raw, discard, width, height, components, region]()
        {
            write(id, raw, discard, width, height, components, region);
            std::lock_guard<std::mutex> lock(mMutex);
            mPendingWrites.erase(id);
        });
}

// Writer thread
void FSDecodedTextureCache::write(const LLUUID& id, const LLPointer<LLImageRaw>& raw, S32 discard, U16 width, U16 height, U8 components, U32 region)
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;
    const U32 raw_size = (U32)width * height * components;
    std::vector<U8> pixels;
    {
        LLImageDataSharedLock lock(raw);
        // The texture may have rescaled its copy meanwhile, then this is not what was decoded
        const U8* data = static_cast<const LLImageRaw*>(raw.get())->getData();
        if (raw->getWidth() != width || raw->getHeight() != height || raw->getComponents() != components ||
            raw->getDataSize() < (S32)raw_size || !data)
        {
            return;
        }
        pixels.assign(data, data + raw_size);
    }

    FileHeader header{};
    header.mMagic = FILE_MAGIC;
    header.mVersion = FILE_VERSION;
    header.mWidth = width;
    header.mHeight = height;
    header.mComponents = components;
    header.mDiscard = (S8)discard;
    header.mRawSize = raw_size;

    // Level 1: inflating stays far cheaper than a JPEG2000 decode, keep it only if it pays.
    // Texture pixels only shrink to about 65%, and inflating is most of a load's cost, so storing
    // them raw is an option for faster loads at about 1.5x the disk space.
    std::vector<U8> packed;
    uLongf packed_len = 0;
    bool compressed = false;
    if (!sUncompressed)
    {
        packed.resize(compressBound(raw_size));
        packed_len = (uLongf)packed.size();
        compressed = compress2(packed.data(), &packed_len, pixels.data(), raw_size, 1) == Z_OK &&
                     packed_len < raw_size - raw_size / 10;
    }
    header.mCompressed = compressed ? 1 : 0;
    header.mDataSize = compressed ? (U32)packed_len : raw_size;
    const U8* payload = compressed ? packed.data() : pixels.data();

    Entry entry;
    entry.mDiscard = (S8)discard;
    entry.mWidth = width;
    entry.mHeight = height;
    entry.mComponents = components;
    entry.mRegion = region;
    entry.mFileBytes = sizeof(header) + header.mDataSize;
    entry.mLastUse = now();

    const std::string path = entryPath(id, entry);
    const std::string temp_path = path + TEMP_EXTENSION;
    bool ok = false;
    if (LLFILE* fp = LLFile::fopen(temp_path, LLFILE_MODE("wb")))
    {
        ok = fwrite(&header, sizeof(header), 1, fp) == 1 && fwrite(payload, 1, header.mDataSize, fp) == header.mDataSize;
        LLFile::close(fp);
    }
    if (ok)
    {
        LLFile::remove(path, ENOENT);
        ok = LLFile::rename(temp_path, path) == 0;
    }
    if (!ok)
    {
        LLFile::remove(temp_path, ENOENT);
        return;
    }

    std::string remove_path;
    {
        std::lock_guard<std::mutex> lock(mMutex);
        auto [it, inserted] = mEntries.try_emplace(id, entry);
        if (inserted)
        {
            mTotalBytes += entry.mFileBytes;
        }
        else
        {
            const std::string existing_path = entryPath(id, it->second);
            if (existing_path == path)
            {
                // same file, rewritten
                mTotalBytes -= it->second.mFileBytes;
                mTotalBytes += entry.mFileBytes;
                it->second = entry;
            }
            else if (it->second.mDiscard <= discard)
            {
                // something at least as good landed meanwhile, ours is redundant
                remove_path = path;
            }
            else
            {
                remove_path = existing_path;
                mTotalBytes -= it->second.mFileBytes;
                mTotalBytes += entry.mFileBytes;
                it->second = entry;
            }
        }
    }
    if (!remove_path.empty())
    {
        LLFile::remove(remove_path, ENOENT);
    }
    ++mStores;

    evictIfNeeded();
}

FSDecodedTextureCache::Stats FSDecodedTextureCache::getStats() const
{
    Stats stats;
    stats.mEnabled = sEnabled;
    stats.mReady = mReady;
    stats.mMaxBytes = (U64)sMaxMB.load() << 20;
    stats.mLoads = mLoads;
    stats.mLoadFailures = mLoadFailures;
    stats.mStores = mStores;
    stats.mRemoved = mRemoved;
    std::lock_guard<std::mutex> lock(mMutex);
    stats.mEntries = (U32)mEntries.size();
    stats.mBytes = mTotalBytes;
    return stats;
}

// Writer thread
void FSDecodedTextureCache::retag(const LLUUID& id, U32 region)
{
    // The rename happens outside mMutex: the fetch thread takes it inside a fetch worker's lock, and the main
    // thread waits on those. Only this thread renames, writes or evicts, so the entry can only have been dropped
    // in between (a load that failed at the old path): then the renamed file goes too.
    std::string old_path;
    std::string new_path;
    U32 old_region = 0;
    {
        std::lock_guard<std::mutex> lock(mMutex);
        auto it = mEntries.find(id);
        if (it == mEntries.end() || it->second.mRegion == region || mPendingWrites.count(id))
        {
            return;
        }
        old_path = entryPath(id, it->second);
        old_region = it->second.mRegion;
        Entry moved = it->second;
        moved.mRegion = region;
        new_path = entryPath(id, moved);
    }
    if (LLFile::rename(old_path, new_path) != 0)
    {
        return;
    }
    bool kept = false;
    {
        std::lock_guard<std::mutex> lock(mMutex);
        auto it = mEntries.find(id);
        if (it != mEntries.end() && it->second.mRegion == old_region)
        {
            it->second.mRegion = region;
            kept = true;
        }
    }
    if (!kept)
    {
        LLFile::remove(new_path, ENOENT);
    }
}

// Writer thread
void FSDecodedTextureCache::dropOtherRegions(U32 region)
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;
    std::vector<std::string> victims;
    {
        std::lock_guard<std::mutex> lock(mMutex);
        for (auto it = mEntries.begin(); it != mEntries.end();)
        {
            const Entry& entry = it->second;
            // untagged entries from before region tags get tagged when they are used
            if (entry.mRegion && entry.mRegion != region && !isPinned(entry.mRegion))
            {
                victims.push_back(entryPath(it->first, entry));
                mTotalBytes -= entry.mFileBytes;
                it = mEntries.erase(it);
            }
            else
            {
                ++it;
            }
        }
    }
    if (!victims.empty())
    {
        LL_INFOS("DecodedTextureCache") << "Dropping " << victims.size() << " decoded textures from other regions" << LL_ENDL;
        mRemoved += (U32)victims.size();
    }
    for (const std::string& path : victims)
    {
        LLFile::remove(path, ENOENT);
    }
}

void FSDecodedTextureCache::dropEntry(const LLUUID& id, const std::string* only_path)
{
    std::string path;
    {
        std::lock_guard<std::mutex> lock(mMutex);
        auto it = mEntries.find(id);
        if (it == mEntries.end())
        {
            return;
        }
        path = entryPath(id, it->second);
        if (only_path && path != *only_path)
        {
            return;
        }
        mTotalBytes -= it->second.mFileBytes;
        mEntries.erase(it);
    }
    ++mRemoved;
    LLFile::remove(path, ENOENT);
}

// Writer thread
void FSDecodedTextureCache::evictIfNeeded()
{
    const U64 max_bytes = (U64)sMaxMB.load() << 20;
    std::vector<std::string> victims;
    {
        std::lock_guard<std::mutex> lock(mMutex);
        if (mTotalBytes <= max_bytes)
        {
            return;
        }
        // Least recently used first, listed regions last, down to 90% so this doesn't run on every write
        std::vector<std::tuple<bool, S64, LLUUID>> order;
        order.reserve(mEntries.size());
        for (const auto& [id, entry] : mEntries)
        {
            order.emplace_back(isPinned(entry.mRegion), entry.mLastUse, id);
        }
        std::sort(order.begin(), order.end());
        const U64 target = max_bytes - max_bytes / 10;
        for (const auto& [pinned, last_use, id] : order)
        {
            if (mTotalBytes <= target)
            {
                break;
            }
            auto it = mEntries.find(id);
            victims.push_back(entryPath(id, it->second));
            mTotalBytes -= it->second.mFileBytes;
            mEntries.erase(it);
        }
    }
    mRemoved += (U32)victims.size();
    for (const std::string& path : victims)
    {
        LLFile::remove(path, ENOENT);
    }
}

//----------------------------------------------------------------------------
// Preferences > Experimental shows how the cache is doing

#include "llbutton.h"
#include "llcombobox.h"
#include "lldiriterator.h"
#include "llfloaterpreference.h"
#include "llnotificationsutil.h"
#include "llsdserialize.h"
#include "lltextbox.h"
#include "lluri.h"
#include "llgl.h"
#include "lluictrl.h"
#include "fsexperimentalindicators.h"

#include <boost/algorithm/string.hpp>

class FSPanelPreferenceExperimental : public LLPanelPreference
{
    LOG_CLASS(FSPanelPreferenceExperimental);   // GCC: the base class's log typedef is private
public:
    FSPanelPreferenceExperimental()
    {
        // Each section heading's "Reset to default" button lists the settings of that section
        mCommitCallbackRegistrar.add("FSExperimental.ResetSection",
            [this](LLUICtrl*, const LLSD& param) { onResetSection(param.asString()); });

        // Preset bar above the tabs
        mCommitCallbackRegistrar.add("FSExperimental.PresetSelect", [this](LLUICtrl*, const LLSD&) { updatePresetButtons(); });
        mCommitCallbackRegistrar.add("FSExperimental.PresetLoad", [this](LLUICtrl*, const LLSD&) { onPresetLoad(); });
        mCommitCallbackRegistrar.add("FSExperimental.PresetSaveAs", [this](LLUICtrl*, const LLSD&) { onPresetSaveAs(); });
        mCommitCallbackRegistrar.add("FSExperimental.PresetDelete", [this](LLUICtrl*, const LLSD&) { onPresetDelete(); });
        // General tab: measures this scene and suggests settings (fssettingstuner.cpp)
        mCommitCallbackRegistrar.add("FSExperimental.SuggestSettings", [](LLUICtrl*, const LLSD&) { LLFloaterReg::showInstance("fs_settings_tuner"); });
    }

    bool postBuild() override
    {
        mCacheStats = findChild<LLTextBox>("decoded_texture_cache_stats");

        // RenderShadowSplitExponent is a Vector3, which no control binds to directly: one
        // spinner per component, written back to the setting on commit
        bindVectorComponent("shadow_split_persp", "RenderShadowSplitExponent", VX);
        bindVectorComponent("shadow_split_ortho", "RenderShadowSplitExponent", VY);
        bindVectorComponent("shadow_split_transition", "RenderShadowSplitExponent", VZ);

        bindSunRaysQuality();

        mPresetCombo = findChild<LLComboBox>("experimental_preset_combo");
        mPresetLoadBtn = findChild<LLButton>("experimental_preset_load");
        mPresetDeleteBtn = findChild<LLButton>("experimental_preset_delete");
        refreshPresetList(LLStringUtil::null);

        findUnsupportedControls(this);
        applyUnsupported();

        // Cost and visual impact marks beside the settings
        mIndicators.build(this);

        return LLPanelPreference::postBuild();
    }

    // The base class saves the setting of every control so Cancel can restore it. Settings edited
    // per component (RenderShadowSplitExponent) have no control of their own, but loading a preset
    // or resetting a section changes them too, so save them as well.
    void saveSettings() override
    {
        LLPanelPreference::saveSettings();
        for (const VectorComponent& component : mVectorComponents)
        {
            if (LLControlVariable* control = gSavedSettings.getControl(component.mSetting))
            {
                mSavedValues[control] = control->getValue();
            }
        }
    }

    void cancel(const std::vector<std::string> settings_to_skip = {}) override
    {
        LLPanelPreference::cancel(settings_to_skip);
        refreshVectorComponents();
        refreshSunRaysQuality();
    }

    // Phototools and quick prefs edit the same setting, so pick up its current value whenever
    // the tab is shown
    void onVisibilityChange(bool new_visibility) override
    {
        LLPanelPreference::onVisibilityChange(new_visibility);
        if (new_visibility)
        {
            refreshVectorComponents();
        }
    }

    void draw() override
    {
        if (mCacheStats && (mStatsDirty || mStatsTimer.getElapsedTimeF32() >= 1.f))
        {
            mStatsDirty = false;
            mStatsTimer.reset();
            mCacheStats->setText(formatStats());
        }
        refreshSunRaysQuality();
        applyUnsupported();
        mIndicators.update();
        LLPanelPreference::draw();
    }

private:
    // Options the graphics driver can't run (most need NVIDIA-only OpenGL extensions) are greyed
    // out, with the reason in front of their tooltip. The code paths already switch themselves
    // off without the extension; this only makes that visible. Re-applied every draw, as rows
    // enabled by another setting (enabled_control) turn themselves back on when it changes.
    static const char* unsupportedReason(const std::string& setting)
    {
        const bool gdd = gGLManager.mFSHasGPUDrivenDraws;
        const bool bindless = gdd && gGLManager.mFSBindlessProcs[0] != nullptr;
        static const std::string bindless_settings[] = {
            "FSPerfGPUDrivenPBRBindless", "FSPerfGPUDrivenLegacy", "FSPerfGPUDrivenLegacyArenaMB",
            "FSPerfGPUDrivenMaterials", "FSPerfGPUDrivenMaterialsArenaMB",
            "FSPerfGPUDrivenShadowAlpha", "FSPerfGPUDrivenShadowAlphaArenaMB" };
        static const std::string gdd_settings[] = {
            "FSPerfGPUDrivenDraws", "FSPerfGPUDrivenDrawsArenaMB", "FSPerfGPUDrivenDrawsVerify",
            "FSPerfGPUDrivenPBR", "FSPerfGPUDrivenPBRArenaMB", "FSPerfGPUDrivenPBRGroupRuns" };
        for (const std::string& name : bindless_settings)
        {
            if (setting == name && !bindless)
            {
                return gdd ? "Not available on this graphics card or driver: needs bindless textures "
                             "(GL_ARB_bindless_texture, NVIDIA GPUs)."
                           : "Not available on this graphics card or driver: needs OpenGL 4.3 multi-draw "
                             "indirect and bindless textures (NVIDIA GPUs).";
            }
        }
        for (const std::string& name : gdd_settings)
        {
            if (setting == name && !gdd)
            {
                return "Not available on this graphics card or driver: needs OpenGL 4.3 multi-draw "
                       "indirect and shader storage buffers.";
            }
        }
        if ((setting == "FSRenderVRS" || setting == "FSRenderVRSPeriphery" || setting == "FSRenderVRSQuality" ||
             setting == "FSRenderVRSRiggedAlpha") &&
            !gGLManager.mHasNVShadingRateImage)
        {
            return "Not available on this graphics card or driver: needs GL_NV_shading_rate_image (NVIDIA GPUs).";
        }
        if (setting == "FSPerfRepresentativeFragmentTest" && !gGLManager.mHasNVRepresentativeFragmentTest)
        {
            return "Not available on this graphics card or driver: needs GL_NV_representative_fragment_test "
                   "(NVIDIA GPUs).";
        }
        if (setting == "FSPerfShadowSinglePass" && gGLManager.mFSVertexViewportIndex <= 0)
        {
            return "Not available on this graphics card or driver: needs the viewport index in the vertex "
                   "shader (GL_ARB_shader_viewport_layer_array, GL_NV_viewport_array2 or "
                   "GL_AMD_vertex_shader_viewport_index).";
        }
        if (setting == "FSPerfParallelShaderCompile" && !gGLManager.mHasParallelShaderCompile)
        {
            return "Not available on this graphics card or driver: needs GL_KHR_parallel_shader_compile.";
        }
        // DXGI reads it on any Windows card (FSTextureUseDXGIVRAM); elsewhere only the NVIDIA and AMD extensions do
#if !LL_WINDOWS
        if (setting == "FSTextureUseLiveVRAM" && !gGLManager.mHasNVXGpuMemoryInfo && !gGLManager.mHasATIMemInfo)
        {
            return "Not available on this graphics card or driver: it doesn't report its free video memory.";
        }
#endif
#if !LL_WINDOWS
        if (setting == "FSRenderThread" || setting == "FSRenderThreadCheck" || setting == "FSRenderThreadFilter" ||
            setting == "FSRenderThreadTextureThread")
        {
            return "Not available on this operating system: the render thread is Windows only.";
        }
        if (setting == "FSTextureUseDXGIVRAM")
        {
            return "Not available on this operating system: DXGI is Windows only.";
        }
#endif
        return nullptr;
    }

    void findUnsupportedControls(LLView* view)
    {
        for (LLView* child : *view->getChildList())
        {
            if (LLUICtrl* ctrl = dynamic_cast<LLUICtrl*>(child))
            {
                LLControlVariable* control = ctrl->getControlVariable();
                const char* reason = control ? unsupportedReason(control->getName()) : nullptr;
                if (reason)
                {
                    const std::string tip = ctrl->getToolTip();
                    ctrl->setToolTip(tip.empty() ? std::string(reason) : std::string(reason) + "\n\n" + tip);
                    mUnsupported.push_back(ctrl->getHandle());
                }
            }
            findUnsupportedControls(child);
        }
    }

    void applyUnsupported()
    {
        for (const LLHandle<LLUICtrl>& handle : mUnsupported)
        {
            if (LLUICtrl* ctrl = handle.get(); ctrl && ctrl->getEnabled())
            {
                ctrl->setEnabled(false);
            }
        }
    }

    std::vector<LLHandle<LLUICtrl>> mUnsupported;

    FSExperimentalIndicators mIndicators;

    // Sets the listed settings (comma separated) back to their defaults. Settings that rebuild
    // shaders when changed do so through their own listeners, and Cancel still restores the values
    // the floater was opened with.
    void onResetSection(const std::string& names)
    {
        std::vector<std::string> list;
        boost::split(list, names, boost::is_any_of(","));
        for (std::string name : list)
        {
            LLStringUtil::trim(name);
            if (name.empty())
            {
                continue;
            }
            LLControlVariable* control = gSavedSettings.getControl(name);
            if (!control)
            {
                LL_WARNS("Preferences") << "Reset to default: no setting " << name << LL_ENDL;
                continue;
            }
            if (!control->isDefault())
            {
                control->resetToDefault(true);
            }
        }
        refreshVectorComponents();
        refreshSunRaysQuality();
    }

    struct VectorComponent
    {
        LLUICtrl* mCtrl;
        std::string mSetting;
        S32 mIndex;
    };

    void bindVectorComponent(const std::string& ctrl_name, const std::string& setting, S32 index)
    {
        LLUICtrl* ctrl = findChild<LLUICtrl>(ctrl_name);
        if (!ctrl || !gSavedSettings.controlExists(setting))
        {
            return;
        }
        ctrl->setCommitCallback([setting, index](LLUICtrl* ctrl, const LLSD&)
        {
            LLVector3 value = gSavedSettings.getVector3(setting);
            value.mV[index] = (F32)ctrl->getValue().asReal();
            gSavedSettings.setVector3(setting, value);
        });
        mVectorComponents.push_back({ ctrl, setting, index });
        ctrl->setValue(gSavedSettings.getVector3(setting).mV[index]);
    }

    void refreshVectorComponents()
    {
        for (const VectorComponent& component : mVectorComponents)
        {
            component.mCtrl->setValue(gSavedSettings.getVector3(component.mSetting).mV[component.mIndex]);
        }
    }

    std::vector<VectorComponent> mVectorComponents;

    // Sun rays quality presets set samples per ray and resolution. The combo has no setting of
    // its own: it shows whichever preset the two values match, else Custom, so editing either
    // spinner, debug settings or a cancelled preferences change all show up in it.
    struct SunRaysPreset
    {
        S32 mSteps;
        F32 mResolution;
    };
    static constexpr SunRaysPreset SUN_RAYS_PRESETS[] = { { 12, 0.5f }, { 24, 0.5f }, { 32, 0.75f } }; // Low, Medium, High
    static constexpr S32 SUN_RAYS_PRESET_COUNT = 3;
    static constexpr S32 SUN_RAYS_CUSTOM = 3;

    void bindSunRaysQuality()
    {
        mSunRaysQuality = findChild<LLUICtrl>("sun_rays_quality");
        if (!mSunRaysQuality)
        {
            return;
        }
        mSunRaysQuality->setCommitCallback([](LLUICtrl* ctrl, const LLSD&)
        {
            const S32 preset = ctrl->getValue().asInteger();
            if (preset >= 0 && preset < SUN_RAYS_PRESET_COUNT)
            {
                gSavedSettings.setS32("FSRenderSunRaysSteps", SUN_RAYS_PRESETS[preset].mSteps);
                gSavedSettings.setF32("FSRenderSunRaysResolution", SUN_RAYS_PRESETS[preset].mResolution);
            }
        });
        refreshSunRaysQuality();
    }

    void refreshSunRaysQuality()
    {
        if (!mSunRaysQuality)
        {
            return;
        }
        static LLCachedControl<S32> steps_setting(gSavedSettings, "FSRenderSunRaysSteps", 24);
        static LLCachedControl<F32> resolution_setting(gSavedSettings, "FSRenderSunRaysResolution", 0.5f);
        const S32 steps = steps_setting;
        const F32 resolution = resolution_setting;
        S32 preset = SUN_RAYS_CUSTOM;
        for (S32 i = 0; i < SUN_RAYS_PRESET_COUNT; ++i)
        {
            if (steps == SUN_RAYS_PRESETS[i].mSteps && fabsf(resolution - SUN_RAYS_PRESETS[i].mResolution) < 0.01f)
            {
                preset = i;
                break;
            }
        }
        if (mSunRaysQuality->getValue().asInteger() != preset || mSunRaysQuality->getValue().isUndefined())
        {
            mSunRaysQuality->setValue(LLSD(preset));
        }
    }

    LLUICtrl* mSunRaysQuality = nullptr;

    //------------------------------------------------------------------------
    // Presets of the rendering tabs' settings.
    //
    // A preset file is an LLSD map { Version: 1, Settings: { name: value, ... } }. A preset covers
    // every setting a control on the tabs in PRESET_TABS is bound to (every tab but General and
    // Logging, sub tabs included), found by walking those tabs whenever a preset is saved or loaded,
    // so settings added to the tabs later are covered without listing them anywhere. Loading sets the
    // settings in the file and resets every other covered setting to its default, so a preset fully
    // defines the state. "Stock Firestorm" is the empty preset, all defaults. Built-in presets ship in
    // app_settings/experimental_presets and are read-only; user presets are saved in
    // user_settings/experimental_presets, one file per preset named after the escaped name.

    static constexpr const char* PRESET_DIR = "experimental_presets";
    static constexpr const char* PRESET_STOCK = "stock";
    static constexpr const char* PRESET_BUILTIN_PREFIX = "builtin:";
    static constexpr const char* PRESET_USER_PREFIX = "user:";
    static constexpr const char* PRESET_DEFAULT_BUILTIN = "Balanced";
    static constexpr const char* PRESET_DEFAULT_BUILTIN_AMD = "Balanced-AMD";
    static constexpr S32 PRESET_VERSION = 1;
    static constexpr size_t PRESET_NAME_MAX_LENGTH = 64;

    typedef std::map<std::string, LLControlVariable*> preset_controls_t;

    // Every setting a preset covers, by name
    preset_controls_t collectPresetControls()
    {
        static const char* const PRESET_TABS[] =
        {
            "experimental_photo_tab",
            "experimental_effects_tab",
            "experimental_rendering_tab",
            "experimental_shadows_tab",
            "experimental_performance_tab",
            // Sections moved here from the tabs above when the Experimental tabs were sorted
            // by subject (texture uploads; avatar performance, login, skin, hair). Their other settings,
            // which presets never covered, are in preset_excluded_settings.
            "experimental_textures_tab",
            "experimental_avatar_tab"
        };

        // Settings on those tabs that are not part of the look, such as driver workarounds that
        // need a restart, are listed in the panel's preset_excluded_settings string
        std::set<std::string> excluded;
        if (hasString("preset_excluded_settings"))
        {
            std::vector<std::string> list;
            boost::split(list, getString("preset_excluded_settings"), boost::is_any_of(","));
            for (std::string name : list)
            {
                LLStringUtil::trim(name);
                excluded.insert(name);
            }
        }

        preset_controls_t controls;
        auto add = [&controls, &excluded](LLControlVariable* control)
        {
            if (control && !excluded.count(control->getName()))
            {
                controls.emplace(control->getName(), control);
            }
        };

        for (const char* tab_name : PRESET_TABS)
        {
            LLView* tab = findChild<LLView>(tab_name);
            if (!tab)
            {
                continue;
            }
            std::list<LLView*> view_stack{ tab };
            while (!view_stack.empty())
            {
                LLView* view = view_stack.front();
                view_stack.pop_front();
                if (LLUICtrl* ctrl = dynamic_cast<LLUICtrl*>(view))
                {
                    add(ctrl->getControlVariable());
                }
                for (LLView* child : *view->getChildList())
                {
                    view_stack.push_back(child);
                }
            }
        }

        // Settings edited per component, which no control is bound to
        for (const VectorComponent& component : mVectorComponents)
        {
            add(gSavedSettings.getControl(component.mSetting));
        }

        // Settings on tabs presets don't walk (General), listed in the panel's preset_extra_settings
        if (hasString("preset_extra_settings"))
        {
            std::vector<std::string> list;
            boost::split(list, getString("preset_extra_settings"), boost::is_any_of(","));
            for (std::string name : list)
            {
                LLStringUtil::trim(name);
                if (!name.empty())
                {
                    add(gSavedSettings.getControl(name));
                }
            }
        }
        return controls;
    }

    static std::string userPresetDir()
    {
        const std::string dir = gDirUtilp->getExpandedFilename(LL_PATH_USER_SETTINGS, PRESET_DIR);
        if (!gDirUtilp->fileExists(dir))
        {
            LLFile::mkdir(dir);
        }
        return dir;
    }

    static std::string builtinPresetDir()
    {
        return gDirUtilp->getExpandedFilename(LL_PATH_APP_SETTINGS, PRESET_DIR);
    }

    static std::string presetPath(const std::string& dir, const std::string& name)
    {
        return gDirUtilp->add(dir, LLURI::escape(name) + ".xml");
    }

    // Names of the presets in a directory, sorted
    static std::vector<std::string> listPresets(const std::string& dir)
    {
        std::vector<std::string> names;
        if (!gDirUtilp->fileExists(dir))
        {
            return names;
        }
        LLDirIterator iter(dir, "*.xml");
        std::string file;
        while (iter.next(file))
        {
            names.push_back(LLURI::unescape(gDirUtilp->getBaseFileName(file, true)));
        }
        std::sort(names.begin(), names.end(), [](const std::string& a, const std::string& b)
        {
            return LLStringUtil::compareDict(a, b) < 0;
        });
        return names;
    }

    // Reads the settings map of a preset file
    static bool readPresetFile(const std::string& path, LLSD& settings)
    {
        llifstream file(path.c_str());
        if (!file.is_open())
        {
            LL_WARNS("Preferences") << "Cannot open experimental preset " << path << LL_ENDL;
            return false;
        }
        LLSD preset;
        if (LLSDSerialize::fromXML(preset, file) == LLSDParser::PARSE_FAILURE || !preset.isMap()
            || !preset.has("Settings") || !preset["Settings"].isMap())
        {
            LL_WARNS("Preferences") << "Experimental preset " << path << " is not a valid preset file" << LL_ENDL;
            return false;
        }
        settings = preset["Settings"];
        return true;
    }

    static bool writePresetFile(const std::string& path, const LLSD& settings)
    {
        LLSD preset;
        preset["Version"] = PRESET_VERSION;
        preset["Settings"] = settings;
        llofstream file(path.c_str());
        if (!file.is_open())
        {
            LL_WARNS("Preferences") << "Cannot write experimental preset " << path << LL_ENDL;
            return false;
        }
        LLSDSerialize::toPrettyXML(preset, file);
        file.close();
        return !file.fail();
    }

    // Converts a value read from a preset file to the type of the setting, false if it can't be
    static bool presetValueForControl(LLControlVariable* control, const LLSD& value, LLSD& result)
    {
        if (value.isUndefined())
        {
            return false;
        }
        switch (control->type())
        {
            case TYPE_LLSD:
                result = value;
                return true;
            case TYPE_BOOLEAN:
                // The setting itself parses "true", "false" and the like
                result = value.isString() ? value : LLSD(value.asBoolean());
                return !value.isArray() && !value.isMap();
            case TYPE_U32:
            case TYPE_S32:
                result = value.asInteger();
                return !value.isArray() && !value.isMap();
            case TYPE_F32:
                result = value.asReal();
                return !value.isArray() && !value.isMap();
            case TYPE_STRING:
                result = value.asString();
                return !value.isArray() && !value.isMap();
            default:
                // Vectors, colours, rectangles: an array as long as the default value
                result = value;
                return value.isArray() && value.size() == control->getDefault().size();
        }
    }

    // Sets every covered setting from the preset, or to its default when the preset doesn't have
    // it, through the settings' own setters so their listeners run. Cancel restores the values
    // the floater was opened with, as for any other change on the panel.
    void applyPreset(const LLSD& settings)
    {
        for (const auto& [name, control] : collectPresetControls())
        {
            LLSD value;
            if (settings.has(name) && presetValueForControl(control, settings[name], value))
            {
                control->set(value);
            }
            else
            {
                if (settings.has(name))
                {
                    LL_WARNS("Preferences") << "Experimental preset: invalid value for " << name << ", using the default" << LL_ENDL;
                }
                if (!control->isDefault())
                {
                    control->resetToDefault(true);
                }
            }
        }
        refreshVectorComponents();
        refreshSunRaysQuality();
    }

    // Fills the preset combo: Stock Firestorm, the built-in presets, then the user's own. Selects
    // the given entry, else keeps the current one, else selects the first.
    void refreshPresetList(const std::string& select_value)
    {
        if (!mPresetCombo)
        {
            return;
        }
        std::string selection = select_value.empty() ? mPresetCombo->getValue().asString() : select_value;
        mPresetCombo->removeall();

        mPresetCombo->add(getString("preset_stock_name"), LLSD(PRESET_STOCK));
        for (const std::string& name : listPresets(builtinPresetDir()))
        {
            LLStringUtil::format_map_t args;
            args["[NAME]"] = name;
            mPresetCombo->add(getString("preset_builtin_label", args), LLSD(PRESET_BUILTIN_PREFIX + name));
        }
        const std::vector<std::string> user_presets = listPresets(userPresetDir());
        if (!user_presets.empty())
        {
            mPresetCombo->addSeparator();
            for (const std::string& name : user_presets)
            {
                mPresetCombo->add(name, LLSD(PRESET_USER_PREFIX + name));
            }
        }

        // Nothing chosen yet: the preset a fresh install starts on (LLAppViewer::initConfiguration and
        // initWindow, which decide by gGLManager.mIsAMD too)
        if (selection.empty())
        {
            selection = std::string(PRESET_BUILTIN_PREFIX) + (gGLManager.mIsAMD ? PRESET_DEFAULT_BUILTIN_AMD : PRESET_DEFAULT_BUILTIN);
        }
        if (!mPresetCombo->selectByValue(LLSD(selection)))
        {
            mPresetCombo->selectFirstItem();
        }
        updatePresetButtons();
    }

    std::string selectedPreset() const
    {
        return mPresetCombo ? mPresetCombo->getValue().asString() : std::string();
    }

    void updatePresetButtons()
    {
        const std::string selected = selectedPreset();
        if (mPresetLoadBtn)
        {
            mPresetLoadBtn->setEnabled(!selected.empty());
        }
        if (mPresetDeleteBtn)
        {
            mPresetDeleteBtn->setEnabled(LLStringUtil::startsWith(selected, PRESET_USER_PREFIX));
        }
    }

    void onPresetLoad()
    {
        const std::string selected = selectedPreset();
        LLSD settings = LLSD::emptyMap();
        std::string name = getString("preset_stock_name");
        if (LLStringUtil::startsWith(selected, PRESET_BUILTIN_PREFIX))
        {
            name = selected.substr(strlen(PRESET_BUILTIN_PREFIX));
            if (!readPresetFile(presetPath(builtinPresetDir(), name), settings))
            {
                LLNotificationsUtil::add("FSExperimentalPresetLoadFailed", LLSD().with("NAME", name));
                return;
            }
        }
        else if (LLStringUtil::startsWith(selected, PRESET_USER_PREFIX))
        {
            name = selected.substr(strlen(PRESET_USER_PREFIX));
            if (!readPresetFile(presetPath(userPresetDir(), name), settings))
            {
                LLNotificationsUtil::add("FSExperimentalPresetLoadFailed", LLSD().with("NAME", name));
                return;
            }
        }
        else if (selected != PRESET_STOCK)
        {
            return;
        }
        LL_INFOS("Preferences") << "Loading experimental preset " << name << LL_ENDL;
        applyPreset(settings);
    }

    void onPresetSaveAs()
    {
        LLSD args;
        const std::string selected = selectedPreset();
        if (LLStringUtil::startsWith(selected, PRESET_USER_PREFIX))
        {
            args["NAME"] = selected.substr(strlen(PRESET_USER_PREFIX));
        }
        LLHandle<FSPanelPreferenceExperimental> handle = getDerivedHandle<FSPanelPreferenceExperimental>();
        LLNotificationsUtil::add("FSExperimentalPresetSaveAs", args, LLSD(),
            [handle](const LLSD& notification, const LLSD& response)
            {
                FSPanelPreferenceExperimental* self = handle.get();
                if (self && LLNotificationsUtil::getSelectedOption(notification, response) == 0)
                {
                    self->onPresetNameEntered(response["message"].asString());
                }
            });
    }

    void onPresetNameEntered(std::string name)
    {
        LLStringUtil::trim(name);
        if (name.empty())
        {
            return;
        }
        if (name.size() > PRESET_NAME_MAX_LENGTH)
        {
            name = utf8str_truncate(name, (S32)PRESET_NAME_MAX_LENGTH);
            LLStringUtil::trim(name);
        }

        // Built-in names stay unambiguous in the list
        std::vector<std::string> reserved = listPresets(builtinPresetDir());
        reserved.push_back(getString("preset_stock_name"));
        for (const std::string& builtin : reserved)
        {
            if (LLStringUtil::compareInsensitive(name, builtin) == 0)
            {
                LLNotificationsUtil::add("FSExperimentalPresetNameReserved", LLSD().with("NAME", name));
                return;
            }
        }

        if (gDirUtilp->fileExists(presetPath(userPresetDir(), name)))
        {
            LLHandle<FSPanelPreferenceExperimental> handle = getDerivedHandle<FSPanelPreferenceExperimental>();
            LLNotificationsUtil::add("FSExperimentalPresetOverwrite", LLSD().with("NAME", name), LLSD(),
                [handle, name](const LLSD& notification, const LLSD& response)
                {
                    FSPanelPreferenceExperimental* self = handle.get();
                    if (self && LLNotificationsUtil::getSelectedOption(notification, response) == 0)
                    {
                        self->savePreset(name);
                    }
                });
            return;
        }
        savePreset(name);
    }

    void savePreset(const std::string& name)
    {
        LLSD settings = LLSD::emptyMap();
        for (const auto& [setting, control] : collectPresetControls())
        {
            settings[setting] = control->getValue();
        }
        if (!writePresetFile(presetPath(userPresetDir(), name), settings))
        {
            LLNotificationsUtil::add("FSExperimentalPresetSaveFailed", LLSD().with("NAME", name));
            return;
        }
        LL_INFOS("Preferences") << "Saved experimental preset " << name << " with " << settings.size() << " settings" << LL_ENDL;
        refreshPresetList(PRESET_USER_PREFIX + name);
    }

    void onPresetDelete()
    {
        const std::string selected = selectedPreset();
        if (!LLStringUtil::startsWith(selected, PRESET_USER_PREFIX))
        {
            return;
        }
        const std::string name = selected.substr(strlen(PRESET_USER_PREFIX));
        LLHandle<FSPanelPreferenceExperimental> handle = getDerivedHandle<FSPanelPreferenceExperimental>();
        LLNotificationsUtil::add("FSExperimentalPresetDelete", LLSD().with("NAME", name), LLSD(),
            [handle, name](const LLSD& notification, const LLSD& response)
            {
                FSPanelPreferenceExperimental* self = handle.get();
                if (LLNotificationsUtil::getSelectedOption(notification, response) != 0)
                {
                    return;
                }
                LLFile::remove(presetPath(userPresetDir(), name));
                if (self)
                {
                    self->refreshPresetList(PRESET_STOCK);
                }
            });
    }

    LLComboBox* mPresetCombo = nullptr;
    LLButton* mPresetLoadBtn = nullptr;
    LLButton* mPresetDeleteBtn = nullptr;

    std::string formatStats() const
    {
        const FSDecodedTextureCache::Stats stats = FSDecodedTextureCache::instance().getStats();
        if (!stats.mEnabled)
        {
            return getString("decoded_cache_stats_off");
        }
        if (!stats.mReady)
        {
            return getString("decoded_cache_stats_indexing");
        }
        LLStringUtil::format_map_t args;
        args["[ENTRIES]"] = llformat("%u", stats.mEntries);
        args["[USED]"] = llformat("%.1f", (F64)stats.mBytes / (1024.0 * 1024.0 * 1024.0));
        args["[MAX]"] = llformat("%.1f", (F64)stats.mMaxBytes / (1024.0 * 1024.0 * 1024.0));
        args["[LOADS]"] = llformat("%u", stats.mLoads);
        args["[FAILURES]"] = llformat("%u", stats.mLoadFailures);
        args["[STORES]"] = llformat("%u", stats.mStores);
        args["[REMOVED]"] = llformat("%u", stats.mRemoved);
        return getString("decoded_cache_stats", args);
    }

    LLTextBox* mCacheStats = nullptr;
    LLFrameTimer mStatsTimer;
    bool mStatsDirty = true;
};

static LLPanelInjector<FSPanelPreferenceExperimental> t_pref_experimental("panel_preference_experimental");
