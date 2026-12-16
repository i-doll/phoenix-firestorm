/**
 * @file fsviewertexturelist.cpp
 * @brief Firestorm additions to LLViewerTextureList: the fetch lanes ahead of the priority sweep (ready
 * requests, newly visible, visible first, the urgent scan and the fetch priority refresh), the settled-texture
 * test of FSPerfTextureUpdateSlice, the upload queue's order, budget and log, the downscale queue's filter,
 * the upload encode settings for worker threads and the texture memory breakdown. Split from
 * llviewertexturelist.cpp (2026-12-11), code moved unchanged. The members are declared in
 * fsviewertexturelistmembers.h, inside the class.
 *
 * $LicenseInfo:firstyear=2026&license=viewerlgpl$
 * Phoenix Firestorm Viewer Source Code
 * Copyright (C) 2026, The Phoenix Firestorm Project, Inc.
 *
 * Second Life Viewer Source Code
 * Copyright (C) 2010, Linden Research, Inc.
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

#include "fsrender/textures/fsviewertexturelist.h"

#include <algorithm>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "llviewertexturelist.h"

#include "llappviewer.h"
#include "lldrawable.h"
#include "llface.h"
#include "llimagegl.h"
#include "lltexturefetch.h"
#include "llvertexbuffer.h"
#include "llviewercamera.h"
#include "llviewercontrol.h"
#include "llviewerdisplay.h"
#include "llviewertexture.h"
#include "llviewertextureanim.h"
#include "llvovolume.h"
#include "fstextureupload.h"
#include "fsrender/textures/fstexturerelease.h"
#include "fsrender/textures/fsparalleltexture.h"

extern U32 gFrameCount;

bool LLViewerTextureList::sTrackFetching = true;

// FSPerfProfileLogInterval: the parts of FS Render Update Images
LLTrace::BlockTimerStatHandle FTM_FS_TEX_FETCH_LANES("FS Texture Fetch Lanes");
LLTrace::BlockTimerStatHandle FTM_FS_TEX_SWEEP("FS Texture Priority Sweep");
LLTrace::BlockTimerStatHandle FTM_FS_TEX_CREATE("FS Texture Create");
LLTrace::BlockTimerStatHandle FTM_FS_TEX_CALLBACKS("FS Texture Callbacks");

// FSPerfTextureUpdateSlice: a texture whose priority pass would only confirm what it already has.
// It is loaded at exactly the level it wants (nothing to fetch, sharpen or shrink), isn't being
// fetched, created or loaded from the fast cache, waits for no callback, isn't boosted (avatar
// bakes, UI, sculpts, selections) and lights no projector. None of its first faces is on a moving
// or animated object, whose screen size changes while the camera stands still.
bool fs_texture_settled(LLViewerFetchedTexture* imagep)
{
    if (imagep->getType() != LLViewerTexture::LOD_TEXTURE ||
        imagep->getBoostLevel() != LLGLTexture::BOOST_NONE ||
        !imagep->hasGLTexture() ||
        imagep->isFetching() ||
        imagep->mCreatePending ||
        imagep->mDownScalePending ||
        imagep->isInFastCacheList() ||
        imagep->hasCallbacks() ||
        imagep->forSculpt() ||
        imagep->isMissingAsset() ||
        imagep->getDiscardLevel() < 0 ||
        imagep->getDiscardLevel() != imagep->getDesiredDiscardLevel() ||
        imagep->getNumVolumes(LLRender::LIGHT_TEX) > 0 ||
        imagep->getTotalNumFaces() == 0)
    {
        return false;
    }
    U32 checked = 0;
    for (U32 ch = 0; ch < LLRender::NUM_TEXTURE_CHANNELS && checked < 8; ++ch)
    {
        const S32 count = imagep->getNumFaces(ch);
        for (S32 fi = 0; fi < count && checked < 8; ++fi, ++checked)
        {
            LLFace* face = (*imagep->getFaceList(ch))[fi];
            LLDrawable* drawable = face ? face->getDrawable() : nullptr;
            if (!drawable || drawable->isActive())
            {
                return false;
            }
        }
    }
    return true;
}

// Set of textures with an active fetch request, for the fetch priority refresh lane
void LLViewerTextureList::onTextureFetchingChanged(LLViewerFetchedTexture* imagep, bool fetching)
{
    if (!sTrackFetching)
    {
        return;
    }
    if (fetching)
    {
        mFetchingTextures.insert(imagep);
    }
    else
    {
        mFetchingTextures.erase(imagep);
    }
}

// From shutdown(): nothing left waiting with a reference held, and textures can outlive the
// list from here on
void LLViewerTextureList::fsShutdownLists()
{
    LLViewerFetchedTexture::fsRunDeferredCommits(true); // Nothing left waiting with a reference held
    LLViewerFetchedTexture::fsClearReadbacks(); // likewise
    // Textures can outlive the list from here on
    sTrackFetching = false;
    mFetchingTextures.clear();
    mUrgentUpdates.clear();
    // FSTextureVisibleFirstMax: release the visible-first references
    for (auto& imagep : mFSVisibleFirstList)
    {
        imagep->mFSInVisibleFirstList = false;
    }
    mFSVisibleFirstList.clear();
    mFSVisibleFirstIndex = 0;
    // FSTextureNewlyVisibleFirst
    for (auto& imagep : mFSFreshVisible)
    {
        imagep->mFSFreshQueued = false;
    }
    mFSFreshVisible.clear();
}

// From updateImages()
void LLViewerTextureList::fsLogPipelineDiagnostics(F32 max_time)
{
    // TextureFetchPipelineDiagnostics: the texture list's queues and budget, logged every 5 s
    static LLCachedControl<bool> diagnostics_enabled(gSavedSettings, "TextureFetchPipelineDiagnostics", false);
    static LLFrameTimer diagnostics_timer;
    if (diagnostics_enabled && diagnostics_timer.getElapsedTimeF32() >= 5.f)
    {
        diagnostics_timer.reset();
        LL_INFOS("Texture") << "Texture list: textures=" << mUUIDMap.size()
                            << " create_queue=" << mCreateTextureList.size()
                            << " downscale_queue=" << mDownScaleQueue.size()
                            << " ready_backlog=" << mReadyRequestBacklog.size()
                            << " budget_ms=" << max_time * 1000.f
                            << " discard_bias=" << LLViewerTexture::sDesiredDiscardBias
                            // What the bias is reacting to
                            << " vram_used_mb=" << LLViewerTexture::sVRAMUsedMegabytes
                            << " vram_target_mb=" << LLViewerTexture::sVRAMTargetMegabytes
                            << " gpu_free_mb=" << LLViewerTexture::sVRAMLiveFreeMegabytes
                            << " sys_mem_low=" << LLViewerTexture::sSystemMemoryLow
                            << LL_ENDL;
    }
}

// From updateImageDecodePriority()
void fs_take_precomputed_faces(const FSTexturePriorityFaces* fs_pre, F32& max_vsize, bool& on_screen, U32& face_count)
{
    // FSPerfParallelTexturePriority: face pass already done on workers
    if (fs_pre)
    {
        max_vsize = fs_pre->mMaxVSize;
        on_screen = fs_pre->mOnScreen;
        face_count = fs_pre->mFaceCount;
    }
}

// From updateImageDecodePriority()
void LLViewerTextureList::fsNoteVisibleFirst(LLViewerFetchedTexture* imagep, bool on_screen)
{
    // FSTextureVisibleFirstMax: a texture seen on screen joins the visible-first list, which
    // updateImagesFetchTextures re-evaluates every frame ahead of the round-robin; it leaves the list
    // when a visit there finds it off screen
    imagep->mFSOnScreen = on_screen;
    {
        static LLCachedControl<U32> visible_first_max(gSavedSettings, "FSTextureVisibleFirstMax", 256);
        constexpr size_t VISIBLE_FIRST_LIST_CAP = 8192;
        if (on_screen && !imagep->mFSInVisibleFirstList && visible_first_max > 0 &&
            mFSVisibleFirstList.size() < VISIBLE_FIRST_LIST_CAP)
        {
            imagep->mFSInVisibleFirstList = true;
            mFSVisibleFirstList.emplace_back(imagep);
        }
    }
}

// From updateImageDecodePriority()
void fs_report_serial_faces(FSTexturePriorityFaces* fs_out, F32 max_vsize, bool on_screen, U32 face_count, bool fs_only_occluded)
{
    // FSPerfParallelTexturePriorityVerify: report the serial face pass
    if (fs_out)
    {
        fs_out->mMaxVSize = max_vsize;
        fs_out->mOnScreen = on_screen;
        fs_out->mFaceCount = face_count;
        fs_out->mOnlyOccluded = fs_only_occluded; // FSTextureOccludedDiscard
    }
}

// FSPerfTextureUploadBudgetMB / FSPerfTextureUploadPBO
// Bytes a texture's GL upload moves: the decoded level, plus a third for its mip chain.
S64 fs_estimate_upload_bytes(LLViewerFetchedTexture* imagep)
{
    const LLImageRaw* raw = imagep->getRawImage();
    if (!raw)
    {
        return 0;
    }
    S64 bytes = (S64)raw->getWidth() * (S64)raw->getHeight() * (S64)raw->getComponents();
    if (imagep->getUseMipMaps())
    {
        bytes += bytes / 3;
    }
    return bytes;
}

namespace
{
    // Puts the textures the user is most likely looking at first: boosted ones (own avatar,
    // HUD, UI, selection), then by on-screen size. Stable, so equal ones keep arrival order.
    // A texture that has waited AGE_PROMOTE_FRAMES counts as boosted, so small or off-screen
    // ones can't stay at the back for good while new ones keep arriving (holding their decoded
    // images in memory all that time).
    void fs_sort_create_queue(LLViewerTextureList::image_queue_t& queue)
    {
        constexpr U32 AGE_PROMOTE_FRAMES = 60;
        static std::unordered_map<const LLViewerFetchedTexture*, U32> s_queued_since;
        if (queue.size() < 2)
        {
            s_queued_since.clear();
            return;
        }
        struct Entry
        {
            bool mBoost;
            F32 mSize;
            LLPointer<LLViewerFetchedTexture> mImage;
        };
        // Kept between frames so their storage is reused; items is emptied again before returning so it
        // holds no texture
        static std::vector<Entry> items;
        static std::unordered_map<const LLViewerFetchedTexture*, U32> still_queued;
        items.clear();
        items.reserve(queue.size());
        still_queued.clear();
        still_queued.reserve(queue.size());
        while (!queue.empty())
        {
            LLPointer<LLViewerFetchedTexture> imagep = queue.front();
            queue.pop();
            U32 since = gFrameCount;
            if (imagep.notNull())
            {
                auto it = s_queued_since.find(imagep.get());
                since = it != s_queued_since.end() ? it->second : gFrameCount;
                still_queued.emplace(imagep.get(), since);
            }
            const bool boost = imagep.notNull() &&
                (imagep->getBoostLevel() > LLGLTexture::BOOST_NONE || gFrameCount - since >= AGE_PROMOTE_FRAMES);
            const F32 size = imagep.notNull() ? imagep->getMaxVirtualSize() : -1.f;
            items.push_back({ boost, size, imagep });
        }
        s_queued_since.swap(still_queued);
        std::stable_sort(items.begin(), items.end(),
            [](const Entry& a, const Entry& b)
            {
                if (a.mBoost != b.mBoost)
                {
                    return a.mBoost;
                }
                return a.mSize > b.mSize;
            });
        for (auto& item : items)
        {
            queue.push(item.mImage);
        }
        items.clear();
    }

    // Per-frame upload bytes and time, logged every 60 seconds while any upload happened.
    void fs_record_upload_frame(S64 bytes, F32 seconds, size_t queue_left, S64 budget_bytes)
    {
        static LLFrameTimer log_timer;
        static S64 total_bytes = 0;
        static S64 max_frame_bytes = 0;
        static F32 max_frame_seconds = 0.f;
        static U32 frames = 0;
        static U32 upload_frames = 0;
        static U32 budget_limited_frames = 0;
        static size_t max_queue_left = 0;

        ++frames;
        if (bytes > 0)
        {
            ++upload_frames;
            total_bytes += bytes;
            max_frame_bytes = llmax(max_frame_bytes, bytes);
            max_frame_seconds = llmax(max_frame_seconds, seconds);
        }
        if (budget_bytes > 0 && bytes >= budget_bytes && queue_left > 0)
        {
            ++budget_limited_frames;
        }
        max_queue_left = llmax(max_queue_left, queue_left);

        if (log_timer.getElapsedTimeF32() < 60.f) // was 5: a large share of the log
        {
            return;
        }
        const FSTextureUpload::Stats pbo = FSTextureUpload::takeStats();
        const S64 thread_bytes = LLViewerFetchedTexture::sFSThreadUploadBytes;
        const U32 thread_uploads = LLViewerFetchedTexture::sFSThreadUploads;
        const U32 thread_skipped = LLViewerFetchedTexture::sFSThreadSkipped;
        LLViewerFetchedTexture::sFSThreadUploadBytes = 0;
        LLViewerFetchedTexture::sFSThreadUploads = 0;
        LLViewerFetchedTexture::sFSThreadSkipped = 0;
        if (upload_frames > 0 || thread_uploads > 0 || thread_skipped > 0)
        {
            constexpr F64 MB = 1024.0 * 1024.0;
            LL_INFOS("Texture") << "Texture uploads (60s): frames=" << frames
                                << " upload_frames=" << upload_frames
                                << " total_mb=" << (F64)total_bytes / MB
                                << " avg_mb_per_upload_frame=" << (F64)total_bytes / MB / llmax(upload_frames, 1U)
                                << " max_frame_mb=" << (F64)max_frame_bytes / MB
                                << " max_frame_ms=" << max_frame_seconds * 1000.f
                                << " budget_mb=" << (F64)budget_bytes / MB
                                << " budget_limited_frames=" << budget_limited_frames
                                << " max_queue_left=" << max_queue_left
                                << " pbo=" << (FSTextureUpload::isPBOEnabled() ? 1 : 0)
                                << " pbo_mb=" << (F64)pbo.mPBOBytes / MB
                                << " pbo_levels=" << pbo.mPBOUploads
                                << " pbo_ring_full=" << pbo.mRingFull
                                << " thread_uploads=" << thread_uploads
                                << " thread_mb=" << (F64)thread_bytes / MB
                                << " thread_skipped=" << thread_skipped
                                << " thread_staged=" << pbo.mStaged
                                << " thread_stage_full=" << pbo.mStageFull
                                << " thread_stage_waited=" << pbo.mStageWaited
                                << LL_ENDL;
        }
        log_timer.reset();
        total_bytes = 0;
        max_frame_bytes = 0;
        max_frame_seconds = 0.f;
        frames = 0;
        upload_frames = 0;
        budget_limited_frames = 0;
        max_queue_left = 0;
    }
}

// FSTextureNewlyVisibleFirst: called by the main camera's state sort for a drawable it did not
// see last frame. A texture that comes into view was only asked for more detail once the round-robin
// sweep reached it (a lap takes 10 to 20 frames) and its faces' pixel area was due again (every 10
// frames), so at a high memory bias, turning the camera showed blurred surfaces for a while.
void LLViewerTextureList::fsNoteNewlyVisible(LLDrawable* drawablep)
{
    static LLCachedControl<bool> enabled(gSavedSettings, "FSTextureNewlyVisibleFirst", true);
    if (!enabled || !drawablep || !sTrackFetching)
    {
        return;
    }
    constexpr size_t FRESH_CAP = 4096;
    for (S32 fi = 0; fi < drawablep->getNumFaces(); ++fi)
    {
        LLFace* facep = drawablep->getFace(fi);
        if (!facep)
        {
            continue;
        }
        facep->mLastTextureUpdate = 0; // its pixel area is worked out again at the texture's next update
        for (U32 ch = 0; ch < LLRender::NUM_TEXTURE_CHANNELS; ++ch)
        {
            LLViewerTexture* texp = facep->getTexture(ch);
            LLViewerFetchedTexture* imagep = texp ? LLViewerTextureManager::staticCastToFetchedTexture(texp) : nullptr;
            if (imagep && !imagep->mFSFreshQueued && imagep->isInImageList() && imagep->getDiscardLevel() != 0 &&
                mFSFreshVisible.size() < FRESH_CAP)
            {
                imagep->mFSFreshQueued = true;
                mFSFreshVisible.emplace_back(imagep);
            }
        }
    }
}

// From updateImagesCreateTextures(): the create list's length when the loop left it, for the next frame's sort
static size_t s_fs_create_left = 0;

// From updateImagesCreateTextures(), ahead of the creation loop
void LLViewerTextureList::fsPrepareCreateTextures(S64& fs_budget_bytes, bool& fs_track_uploads)
{
    // FSPerfTextureUploadPBO / FSPerfTextureUploadBudgetMB
    static LLCachedControl<bool> fs_upload_pbo(gSavedSettings, "FSPerfTextureUploadPBO", false);
    static LLCachedControl<F32> fs_upload_budget_mb(gSavedSettings, "FSPerfTextureUploadBudgetMB", 0.f);
    static LLCachedControl<bool> fs_upload_diagnostics(gSavedSettings, "TextureFetchPipelineDiagnostics", false);
    static LLCachedControl<U32> fs_upload_ring_mb(gSavedSettings, "FSPerfTextureUploadRingMB", 192);
    FSTextureUpload::setRingSizeMB(fs_upload_ring_mb);
    FSTextureUpload::setPBOEnabled(fs_upload_pbo);
    // No budget on the teleport screen: nothing is drawn there, so a long frame costs nothing
    fs_budget_bytes = (fs_upload_budget_mb > 0.f && !gTeleportDisplay) ? (S64)(fs_upload_budget_mb * 1048576.f) : 0;
    fs_track_uploads = fs_upload_pbo || fs_upload_budget_mb > 0.f || fs_upload_diagnostics;
    // The list is served in arrival order within the frame's time budget, which after a teleport put
    // the destination's textures behind everything decoded on the way; now always the boosted and the
    // largest on screen first (cheap: the list rarely holds more than a few hundred)
    // Sorted again only when textures were added since the last frame (only this loop takes any out, so
    // a list longer than it was left has new ones), and every few frames for on-screen size changes and
    // the age promotion: a backlog of thousands was popped, sorted and refilled every frame.
    static U32 s_fs_create_sorted = 0;
    if ((fs_budget_bytes > 0 || mCreateTextureList.size() > 1) &&
        (mCreateTextureList.size() > s_fs_create_left || gFrameCount - s_fs_create_sorted >= 15))
    {
        fs_sort_create_queue(mCreateTextureList);
        s_fs_create_sorted = gFrameCount;
    }
}

// From updateImagesCreateTextures(), after the creation loop
void LLViewerTextureList::fsFinishCreateTextures(bool fs_track_uploads, S64 fs_upload_bytes, LLTimer& create_timer, S64 fs_budget_bytes)
{
    s_fs_create_left = mCreateTextureList.size();

    // FSPerfTextureUploadBudgetMB / FSPerfTextureUploadPBO
    if (fs_track_uploads)
    {
        fs_record_upload_frame(fs_upload_bytes, create_timer.getElapsedTimeF32(), mCreateTextureList.size(), fs_budget_bytes);
    }

    // Entries whose texture no longer needs shrinking (its wanted level came back, or it was
    // queued one level too fine while memory was tight and the pressure has passed) are released
    // without the GPU work. The rest stay queued whatever the pressure: a texture a whole level or
    // more too fine is shrunk so memory tracks the scene (fsShouldDownscale).
    // FSTextureReleaseFaceless: textures queued because they are on no face stay queued.
    if (!mDownScaleQueue.empty())
    {
        image_queue_t keep;
        while (!mDownScaleQueue.empty())
        {
            LLViewerFetchedTexture* image = mDownScaleQueue.front();
            const bool faceless = image->mFSFacelessRelease && FSTextureRelease::active() &&
                                  !image->fsNameTagNeedsFullResolution();
            if (faceless || LLViewerTexture::fsShouldDownscale(image->getDiscardLevel(), image->getDesiredDiscardLevel(), image->getGLTexture()))
            {
                keep.push(image);
            }
            else
            {
                image->mDownScalePending = false;
                image->mFSFacelessRelease = false;
            }
            mDownScaleQueue.pop();
        }
        mDownScaleQueue.swap(keep);
    }
}

// From updateImagesCreateTextures(): how many downscales this frame
void LLViewerTextureList::fsDownscaleCounts(S32& min_count, S32& fs_left)
{
    // FSTextureDownscalesPerFrame: with memory tight, as before (at least this many past
    // the time limit, more with a long create list); with room, at most this many a frame within
    // the time limit, as these are textures shrinking because the scene moved on, not an emergency
    static LLCachedControl<U32> fs_downscales_per_frame(gSavedSettings, "FSTextureDownscalesPerFrame", 8);
    const bool fs_tight = LLViewerTexture::fsUnderDownscalePressure();
    const S32 fs_per_frame = (S32)llclamp((U32)fs_downscales_per_frame, 1U, 1024U);
    min_count = fs_tight ? (S32)mCreateTextureList.size() / 20 + llmax(5, fs_per_frame) : 0;
    fs_left = fs_tight ? S32_MAX : fs_per_frame;
}

// From updateImagesCreateTextures()
bool fs_downscale_must_wait(LLImageGL* img)
{
    // FSPerfGPUDrivenPBRBindless: a bindless texture moves to a fresh one to shrink.
    // When none is ready, making one waits for the render thread to work through everything
    // queued (a hitch of tens of milliseconds or more), so the rest wait a frame for the ones
    // just requested instead.
    if (img && img->getHasGLTexture() && !img->fsCanMoveNow())
    {
        return true;
    }
    return false;
}

// From updateImagesCreateTextures(): FSTextureReleaseFaceless, the downscale of one queued texture
void fs_scale_down_queued(LLViewerFetchedTexture* image, LLImageGL* img)
{
    if (img && img->getHasGLTexture() && !image->needsCreateTexture() && !(image->mFSFacelessRelease && image->getTotalNumFaces() > 0))
    {
        const S64 before = img->mTextureMemory.value();
        if (img->scaleDown(image->getDesiredDiscardLevel()) && image->mFSFacelessRelease)
        {
            FSTextureRelease::noteReleased(before - img->mTextureMemory.value());
        }
    }
    image->mFSFacelessRelease = false;
}

// From updateImagesFetchTextures(): the ready-request lane. The lanes ahead of the sweep share
// its budget, so its timer starts before them.
void LLViewerTextureList::fsServiceReadyRequests(LLTimer& timer, F32 max_time)
{
    // Collect results the fetcher has finished, every frame, instead of when the sweep below
    // happens to reach each texture. updateFetch() alone is cheap -- it is the decode-priority
    // pass (a pixel area per face) that makes the sweep slow -- and priorities do not need
    // recomputing just to pick up data. Bounded by its own slice of the budget; leftovers carry
    // over to the next frame rather than being dropped.
    {
        LL_PROFILE_ZONE_NAMED_CATEGORY_TEXTURE("vtluift - ready requests");
        FS_RECORD_BLOCK_TIME(FTM_FS_TEX_FETCH_LANES); // FSPerfProfileLogInterval
        std::vector<LLUUID> ready;
        LLAppViewer::getTextureFetch()->takeReadyRequests(ready);
        std::vector<LLUUID> recheck;
        recheck.swap(mReadyRequestRecheck);
        if (!mReadyRequestBacklog.empty())
        {
            ready.insert(ready.begin(), mReadyRequestBacklog.begin(), mReadyRequestBacklog.end());
            mReadyRequestBacklog.clear();
        }

        auto service = [this](const LLUUID& id, bool first_look) -> void
        {
            for (S32 type = TEX_LIST_STANDARD; type <= TEX_LIST_SCALE; ++type)
            {
                LLPointer<LLViewerFetchedTexture> imagep = findImage(id, (ETexListType)type);
                if (imagep.notNull() && imagep->isFetching() && imagep->isInImageList())
                {
                    imagep->updateFetch();
                    if (first_look && imagep->isFetching())
                    {
                        // Look once more next frame in case the result was not published yet.
                        mReadyRequestRecheck.push_back(id);
                    }
                }
            }
        };

        const F32 ready_budget = max_time * 0.25f;
        size_t i = 0;
        for (; i < recheck.size() && timer.getElapsedTimeF32() < ready_budget; ++i)
        {
            service(recheck[i], false);
        }
        for (size_t j = 0; j < ready.size(); ++j)
        {
            if (timer.getElapsedTimeF32() >= ready_budget)
            {
                mReadyRequestBacklog.assign(ready.begin() + j, ready.end());
                break;
            }
            service(ready[j], true);
        }
    }
}

// From updateImagesFetchTextures(): the newly visible, visible-first, urgent and fetch priority refresh
// lanes. Returns when the camera last moved, for FSPerfTextureUpdateSlice.
F32 LLViewerTextureList::fsUpdateUrgentLanes(LLTimer& timer, F32 max_time)
{
    // Both extra lanes below only matter while something can change: the camera moved
    // recently or textures are being fetched. Idle, they walked up to 4096 map entries every frame
    // and recomputed priorities the regular sweep keeps current anyway.
    static LLVector3 last_cam_origin;
    static LLVector3 last_cam_at;
    static F32 last_cam_view = 0.f;
    static F32 last_cam_move_time = 0.f;
    {
        LLViewerCamera* cam = LLViewerCamera::getInstance();
        if (dist_vec_squared(cam->getOrigin(), last_cam_origin) > 0.01f ||
            cam->getAtAxis() * last_cam_at < 0.9995f ||
            fabsf(cam->getView() - last_cam_view) > 0.001f)
        {
            last_cam_origin = cam->getOrigin();
            last_cam_at = cam->getAtAxis();
            last_cam_view = cam->getView();
            last_cam_move_time = gFrameTimeSeconds;
        }
    }
    const bool fetching = LLAppViewer::getTextureFetch()->getNumRequests() > 0;
    const bool run_urgent_lane = fetching || gFrameTimeSeconds - last_cam_move_time < 2.f || gFrameTimeSeconds < last_cam_move_time;

    // Urgent lane for visible textures
    // Give visible textures a small extra pass while reserving most of the
    // budget for the complete sweep (including offscreen cleanup). This scan
    // is cheap and bounded; it does not recalculate pixel areas for candidates.
    // Reuse the set instead of allocating it every frame
    std::unordered_set<LLViewerFetchedTexture*>& urgent_updates = mUrgentUpdates;
    urgent_updates.clear();
    // FSTextureVisibleFirstMax: the textures last seen on screen (listed by
    // updateImageDecodePriority) are re-evaluated every frame ahead of the round-robin, up to this many,
    // within a quarter of the budget. The scan of up to 2048 map entries for 32 visible ones below used to
    // do this and found them only one time in a few; it stays as the fallback with the setting at 0.
    // Textures done here are skipped by the sweep and the refresh lane this frame (urgent_updates).
    static LLCachedControl<U32> fs_visible_first_max(gSavedSettings, "FSTextureVisibleFirstMax", 256);
    const bool fs_visible_first = fs_visible_first_max > 0;
    // FSTextureNewlyVisibleFirst: textures of drawables that came into view last frame go first.
    // updateImageDecodePriority puts the ones it finds on screen into the visible-first list. Left over
    // when the quarter of the budget runs out: next frame.
    if (!mFSFreshVisible.empty())
    {
        LL_PROFILE_ZONE_NAMED_CATEGORY_TEXTURE("vtluift - newly visible");
        FS_RECORD_BLOCK_TIME(FTM_FS_TEX_FETCH_LANES);
        size_t done = 0;
        for (; done < mFSFreshVisible.size() && timer.getElapsedTimeF32() < max_time * 0.25f; ++done)
        {
            // The list holds a reference; the texture may be deleted from the map meanwhile
            LLPointer<LLViewerFetchedTexture> imagep = mFSFreshVisible[done];
            imagep->mFSFreshQueued = false;
            if (imagep->getNumRefs() > 2 && !imagep->isDeleted() && imagep->isInImageList() &&
                !urgent_updates.count(imagep.get()))
            {
                updateImageDecodePriority(imagep);
                if (imagep->isInImageList())
                {
                    imagep->updateFetch();
                    urgent_updates.insert(imagep.get());
                }
            }
        }
        mFSFreshVisible.erase(mFSFreshVisible.begin(), mFSFreshVisible.begin() + done);
    }
    if (fs_visible_first && run_urgent_lane && !mFSVisibleFirstList.empty())
    {
        LL_PROFILE_ZONE_NAMED_CATEGORY_TEXTURE("vtluift - visible first");
        FS_RECORD_BLOCK_TIME(FTM_FS_TEX_FETCH_LANES); // FSPerfProfileLogInterval
        U32 budget = llmin((U32)fs_visible_first_max, (U32)mFSVisibleFirstList.size());
        // FSPerfTextureSweepSeconds: each visible texture at most every fifth of that (0.1 s at the
        // default), not every frame, so the lane doesn't cost more the faster the viewer runs
        static LLCachedControl<F32> fs_sweep_seconds(gSavedSettings, "FSPerfTextureSweepSeconds", 0.f);
        if (fs_sweep_seconds > 0.f)
        {
            const F32 dt = llclamp((F32)gFrameIntervalSeconds.value(), 0.001f, 0.1f);
            const F32 period = llmax((F32)fs_sweep_seconds * 0.2f, 0.02f);
            budget = llmin(budget, (U32)llceil((F32)mFSVisibleFirstList.size() * dt / period));
        }
        while (budget-- > 0 && !mFSVisibleFirstList.empty())
        {
            if (timer.getElapsedTimeF32() >= max_time * 0.25f)
            {
                break;
            }
            if (mFSVisibleFirstIndex >= mFSVisibleFirstList.size())
            {
                mFSVisibleFirstIndex = 0;
            }
            // The list holds a reference; the texture may be deleted from the map meanwhile
            LLPointer<LLViewerFetchedTexture> imagep = mFSVisibleFirstList[mFSVisibleFirstIndex];
            if (imagep->getNumRefs() > 2 && !imagep->isDeleted() && imagep->isInImageList())
            {
                updateImageDecodePriority(imagep);
                if (imagep->isInImageList())
                {
                    imagep->updateFetch();
                    urgent_updates.insert(imagep.get());
                }
            }
            if (!imagep->mFSOnScreen || imagep->isDeleted() || !imagep->isInImageList())
            {
                // Off screen now, or gone: back to the round-robin
                imagep->mFSInVisibleFirstList = false;
                mFSVisibleFirstList[mFSVisibleFirstIndex] = mFSVisibleFirstList.back();
                mFSVisibleFirstList.pop_back();
            }
            else
            {
                ++mFSVisibleFirstIndex;
            }
        }
    }
    // Urgent lane: scan a bounded slice of the map for visible textures that can still improve
   const U32 scan_count = llmin((U32)mUUIDMap.size(), 2048U);
    auto urgent_iter = mUUIDMap.upper_bound(mLastUrgentUpdateKey);
    { FS_RECORD_BLOCK_TIME(FTM_FS_TEX_FETCH_LANES); // FSPerfProfileLogInterval
    for (U32 scanned = 0; !fs_visible_first && run_urgent_lane && scanned < scan_count && urgent_updates.size() < 32 && !mUUIDMap.empty(); ++scanned) // FSTextureVisibleFirstMax 0: the old scan
    {
        if (timer.getElapsedTimeF32() >= max_time * 0.25f)
        {
            break;
        }
        if (urgent_iter == mUUIDMap.end())
        {
            urgent_iter = mUUIDMap.begin();
        }
        mLastUrgentUpdateKey = urgent_iter->first;
        LLPointer<LLViewerFetchedTexture> imagep = urgent_iter->second;

        // Spend the urgent slots only on textures that can still improve. A visible texture
        // already at full resolution (or a missing asset) gains nothing from an early visit, and
        // used to fill the 32 slots in a busy view, while one that is still grey or blurry
        // waited for the sweep. Checked before the face walk because it is cheaper.
        if (imagep->getGLTexture() == nullptr || imagep->isMissingAsset() || imagep->getDiscardLevel() == 0)
        {
            ++urgent_iter;
            continue;
        }

        bool visible = imagep->isJustBound();
        U32 checked_faces = 0;
        for (U32 ch = 0; !visible && ch < LLRender::NUM_TEXTURE_CHANNELS; ++ch)
        {
            for (S32 fi = 0; !visible && fi < imagep->getNumFaces(ch) && checked_faces < 8; ++fi)
            {
                ++checked_faces;
                LLFace* face = (*imagep->getFaceList(ch))[fi];
                visible = face && face->getDrawable() && face->getDrawable()->isVisible();
            }
        }
        if (visible && imagep->getGLTexture())
        {
            updateImageDecodePriority(imagep);
            if (imagep->isInImageList())
            {
                imagep->updateFetch();
                urgent_updates.insert(imagep.get());
            }
        }
        // Updating can erase map entries. Reacquire the iterator by key.
        urgent_iter = mUUIDMap.upper_bound(mLastUrgentUpdateKey);
    }
    } // FSPerfProfileLogInterval

    // Fetch priority refresh lane
    // Keep the fetcher's priorities current for the textures it is actually working on. A
    // request's priority is only re-sent when that texture's decode priority is recomputed, and
    // the full sweep below takes seconds to come round in a busy region. Moving fast across
    // mainland, the textures just driven past kept the priority they had up close for that long,
    // and the waiter queue -- which is sorted by it -- kept serving them ahead of the region being
    // entered. The fetching set is a small fraction of the list, so a cheap scan for it with its
    // own round-robin refreshes every live request within a fraction of a second.
    {
        LL_PROFILE_ZONE_NAMED_CATEGORY_TEXTURE("vtluift - fetch priorities");
        FS_RECORD_BLOCK_TIME(FTM_FS_TEX_FETCH_LANES); // FSPerfProfileLogInterval
        //static constexpr U32 FETCH_REFRESH_SCAN_COUNT = 2048;
        const F32 refresh_deadline = timer.getElapsedTimeF32() + max_time * 0.15f;
        // Walk the set of fetching textures instead of scanning the map for them
        //const U32 refresh_scan_count = llmin((U32)mUUIDMap.size(), FETCH_REFRESH_SCAN_COUNT);
        //auto refresh_iter = mUUIDMap.upper_bound(mLastFetchRefreshKey);
        ////for (U32 scanned = 0; scanned < refresh_scan_count && !mUUIDMap.empty(); ++scanned)
        //for (U32 scanned = 0; fetching && scanned < refresh_scan_count && !mUUIDMap.empty(); ++scanned) // only fetching textures qualify
        const U32 refresh_scan_count = (U32)mFetchingTextures.size();
        auto refresh_iter = mFetchingTextures.upper_bound(mLastFetchRefreshTex);
        for (U32 scanned = 0; fetching && scanned < refresh_scan_count && !mFetchingTextures.empty(); ++scanned)
        {
            if (timer.getElapsedTimeF32() >= refresh_deadline)
            {
                break;
            }
            // Walk the set of fetching textures instead of scanning the map for them
            if (refresh_iter == mFetchingTextures.end())
            {
                refresh_iter = mFetchingTextures.begin();
            }
            mLastFetchRefreshTex = *refresh_iter;

            LLViewerFetchedTexture* candidate = *refresh_iter;
            if (!candidate->isFetching() || urgent_updates.count(candidate))
            {
                ++refresh_iter;
                continue;
            }

            // Only textures in the map qualify, as with the map scan
            auto map_iter = mUUIDMap.find(LLTextureKey(candidate->getID(), (ETexListType)candidate->getTextureListType()));
            if (map_iter == mUUIDMap.end() || map_iter->second.get() != candidate)
            {
                ++refresh_iter;
                continue;
            }

            LLPointer<LLViewerFetchedTexture> imagep = map_iter->second;
            updateImageDecodePriority(imagep);
            if (imagep->isInImageList())
            {
                imagep->updateFetch();
                urgent_updates.insert(imagep.get());
            }
            // Updating can erase map entries. Reacquire the iterator by key.
            // Updating can also change the fetching set
            refresh_iter = mFetchingTextures.upper_bound(mLastFetchRefreshTex);
        }
    }
    return last_cam_move_time;
}

// From updateImagesFetchTextures()
void LLViewerTextureList::fsLimitSweepCount(U32& update_count, const S32 MIN_UPDATE_COUNT)
{
    // FSPerfTextureSweepSeconds: 5% a frame goes round every texture in 20 frames, a third of a
    // second at 60 fps and a quarter at 85, so the sweep costs more the faster the viewer runs. Take no
    // more than one round in this many seconds instead (5% a frame still caps it, so below about 40 fps
    // nothing changes). Newly visible and fetching textures have their own passes above, and the
    // faster rounds under memory pressure (the bias below) and during a teleport are kept.
    static LLCachedControl<F32> fs_sweep_seconds(gSavedSettings, "FSPerfTextureSweepSeconds", 0.f);
    if (fs_sweep_seconds > 0.f && !gTeleportDisplay)
    {
        const F32 dt = llclamp((F32)gFrameIntervalSeconds.value(), 0.001f, 0.1f);
        const U32 timed = (U32)llceil((F32)mUUIDMap.size() * dt / llmax((F32)fs_sweep_seconds, 0.1f));
        update_count = llmax((U32)MIN_UPDATE_COUNT, llmin(update_count, timed));
    }
}

// From updateImagesFetchTextures(): one texture of the sweep
void LLViewerTextureList::fsUpdateSweptPriority(const LLPointer<LLViewerFetchedTexture>& imagep, const FSTexturePriorityFaces* fs_pre)
{
    // FSPerfParallelTexturePriority
    if (fs_pre && FSParallelTexture::verifying())
    {
        FSTexturePriorityFaces fs_serial;
        fs_serial.mFaceCount = U32_MAX; // stays so when the face pass is skipped (boosted meanwhile)
        updateImageDecodePriority(imagep, true, nullptr, &fs_serial);
        FSParallelTexture::verify(imagep.get(), *fs_pre, fs_serial);
    }
    else
    {
        updateImageDecodePriority(imagep, true, fs_pre);
    }
}

// The upload encode settings, readable from any thread (see fsInitUploadEncodeSettings)
std::atomic<bool> sFSUploadLossless{ false };       // LosslessJ2CUpload
std::atomic<bool> sFSUploadAdvanced{ false };       // Jpeg2000AdvancedCompression
std::atomic<S32>  sFSUploadBlockSize{ 64 };         // Jpeg2000BlocksSize
std::atomic<S32>  sFSUploadPrecinctSize{ 256 };     // Jpeg2000PrecinctsSize

namespace
{
    void fs_read_upload_encode_settings()
    {
        sFSUploadLossless = gSavedSettings.getBOOL("LosslessJ2CUpload");
        sFSUploadAdvanced = gSavedSettings.getBOOL("Jpeg2000AdvancedCompression");
        sFSUploadBlockSize = gSavedSettings.getS32("Jpeg2000BlocksSize");
        sFSUploadPrecinctSize = gSavedSettings.getS32("Jpeg2000PrecinctsSize");
    }
}

//static
void LLViewerTextureList::fsInitUploadEncodeSettings()
{
    fs_read_upload_encode_settings();
    for (const char* name : { "LosslessJ2CUpload", "Jpeg2000AdvancedCompression", "Jpeg2000BlocksSize", "Jpeg2000PrecinctsSize" })
    {
        if (LLControlVariable* control = gSavedSettings.getControl(name))
        {
            control->getSignal()->connect([](LLControlVariable*, const LLSD&, const LLSD&) { fs_read_upload_encode_settings(); });
        }
    }
}

// FSTextureBias: what the tracked video memory is made of. With the bias at its cap and
// memory still over the target, this tells textures that can't shrink (boosted, used on too many
// faces to be measured, on screen near the camera) from ones still waiting to, and from vertex buffers.
std::string fs_texture_memory_breakdown()
{
    struct Bucket
    {
        F64 mb = 0.0;
        U32 count = 0;
        void add(F64 m) { mb += m; ++count; }
    };
    Bucket lod, lod_full, lod_bigger, lod_many_faces, avatar, boosted, ui;
    struct Top { F64 mb; LLViewerFetchedTexture* tex; };
    std::vector<Top> top;
    F64 listed_mb = 0.0;
    for (const LLPointer<LLViewerFetchedTexture>& image_ptr : gTextureList)
    {
        // get(), not ->: LLPointer's const operator-> gives a const texture, and the getters
        // used below aren't const
        LLViewerFetchedTexture* imagep = image_ptr.get();
        if (!imagep || !imagep->hasGLTexture())
        {
            continue;
        }
        const F64 mb = (F64)imagep->getTextureMemory().value() / (1024.0 * 1024.0);
        if (mb <= 0.0)
        {
            continue;
        }
        listed_mb += mb;
        const S32 boost = imagep->getBoostLevel();
        if (boost >= LLGLTexture::BOOST_SUPER_HIGH)
        {
            ui.add(mb);
            continue;
        }
        if (boost >= LLGLTexture::BOOST_HIGH)
        {
            boosted.add(mb);
        }
        else if (boost != LLGLTexture::BOOST_NONE)
        {
            avatar.add(mb);
        }
        else
        {
            lod.add(mb);
            if (imagep->getDiscardLevel() == 0)
            {
                lod_full.add(mb);
            }
            if (imagep->getDiscardLevel() < imagep->getDesiredDiscardLevel())
            {
                lod_bigger.add(mb);
            }
            S32 faces = 0;
            for (U32 ch = 0; ch < LLRender::NUM_TEXTURE_CHANNELS; ++ch)
            {
                faces += imagep->getNumFaces(ch);
            }
            if (faces > 1024)
            {
                lod_many_faces.add(mb);
            }
        }
        top.push_back({ mb, imagep });
    }
    const size_t top_n = llmin(top.size(), (size_t)5);
    std::partial_sort(top.begin(), top.begin() + top_n, top.end(), [](const Top& a, const Top& b) { return a.mb > b.mb; });

    const F64 gl_mb = (F64)LLImageGL::getTextureBytesAllocated() / (1024.0 * 1024.0);
    const F64 vb_mb = (F64)LLVertexBuffer::getBytesAllocated() / (1024.0 * 1024.0);
    std::string out = llformat("textures %.0f MB (%.0f in the texture list), vertex buffers %.0f MB; "
                               "unboosted %.0f MB in %u (full size %.0f MB, still bigger than wanted %.0f MB in %u, "
                               "on over 1024 faces %.0f MB in %u), avatar %.0f MB in %u, boosted %.0f MB in %u, UI/HUD %.0f MB in %u; "
                               "downscales queued %u; largest:",
                               gl_mb, listed_mb, vb_mb,
                               lod.mb, lod.count, lod_full.mb, lod_bigger.mb, lod_bigger.count, lod_many_faces.mb, lod_many_faces.count,
                               avatar.mb, avatar.count, boosted.mb, boosted.count, ui.mb, ui.count,
                               (U32)gTextureList.mDownScaleQueue.size());
    for (size_t i = 0; i < top_n; ++i)
    {
        LLViewerFetchedTexture* tex = top[i].tex;
        out += llformat(" %s %dx%d %.0f MB boost %d discard %d wants %d;",
                        tex->getID().asString().c_str(), tex->getFullWidth(), tex->getFullHeight(), top[i].mb,
                        (S32)tex->getBoostLevel(), (S32)tex->getDiscardLevel(), (S32)tex->getDesiredDiscardLevel());
    }
    return out;
}
