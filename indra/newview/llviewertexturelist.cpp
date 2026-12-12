/**
 * @file llviewertexturelist.cpp
 * @brief Object for managing the list of images within a region
 *
 * $LicenseInfo:firstyear=2000&license=viewerlgpl$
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
 * Linden Research, Inc., 945 Battery Street, San Francisco, CA  94111  USA
 * $/LicenseInfo$
 */

#include "llviewerprecompiledheaders.h"

#include <sys/stat.h>

#include "llviewertexturelist.h"

#include "llagent.h"
#include "llgl.h" // fot gathering stats from GL
#include "llimagegl.h"
#include "llvertexbuffer.h" // <FS:Trish/> fs_texture_memory_breakdown
#include "llimagebmp.h"
#include "llimagej2c.h"
#include "llimagetga.h"
#include "llimagejpeg.h"
#include "llimagepng.h"
#include "llimageworker.h"

#include "llsdserialize.h"
#include "llsys.h"
#include "llfilesystem.h"
#include "llxmltree.h"
#include "message.h"

#include "lldrawpoolbump.h" // to init bumpmap images
#include "lltexturecache.h"
#include "lltexturefetch.h"
#include "llviewercontrol.h"
#include "llviewertexture.h"
#include "llviewermedia.h"
#include "llviewernetwork.h"
#include "llviewerregion.h"
#include "llviewerstats.h"
#include "llvoavatarself.h" // <ID:i.doll> [Full-res own avatar textures]
#include "pipeline.h"
#include "lldrawable.h" // <FS:Trish/> FSTextureNewlyVisibleFirst
#include "llface.h" // <FS:Trish/> FSTextureNewlyVisibleFirst
#include "llappviewer.h"
#include "llviewercamera.h" // <FS:Trish/>
#include "llxuiparser.h"
#include "lltracerecording.h"
#include "llviewerdisplay.h"
#include "llviewerwindow.h"
#include "llprogressview.h"
#include "llviewertextureanim.h" // <FS:Trish/> animated texture resolution
#include "llvovolume.h" // <FS:Trish/> animated texture resolution
#include "fstextureupload.h" // <FS:Trish/> FSPerfTextureUploadPBO
#include "fsrender/textures/fstexturerelease.h" // <FS:Trish/> FSTextureReleaseFaceless
#include "fsrender/textures/fsparalleltexture.h" // <FS:Trish/> FSPerfParallelTexturePriority
#include <atomic> // <FS:Trish/> upload encode settings
#include "fsblocktimer.h" // <FS:Trish/> FSPerfProfileLogInterval

////////////////////////////////////////////////////////////////////////////

void (*LLViewerTextureList::sUUIDCallback)(void **, const LLUUID&) = NULL;

S32 LLViewerTextureList::sNumImages = 0;
bool LLViewerTextureList::sTrackFetching = true; // <FS:Trish/>

// <FS:Ansariel> Fast cache stats
U32 LLViewerTextureList::sNumFastCacheReads = 0;

LLViewerTextureList gTextureList;

// <FS:Trish> FSPerfProfileLogInterval: the parts of FS Render Update Images
static LLTrace::BlockTimerStatHandle FTM_FS_TEX_FETCH_LANES("FS Texture Fetch Lanes");
static LLTrace::BlockTimerStatHandle FTM_FS_TEX_SWEEP("FS Texture Priority Sweep");
static LLTrace::BlockTimerStatHandle FTM_FS_TEX_CREATE("FS Texture Create");
static LLTrace::BlockTimerStatHandle FTM_FS_TEX_CALLBACKS("FS Texture Callbacks");

// FSPerfTextureUpdateSlice: a texture whose priority pass would only confirm what it already has.
// It is loaded at exactly the level it wants (nothing to fetch, sharpen or shrink), isn't being
// fetched, created or loaded from the fast cache, waits for no callback, isn't boosted (avatar
// bakes, UI, sculpts, selections) and lights no projector. None of its first faces is on a moving
// or animated object, whose screen size changes while the camera stands still.
static bool fs_texture_settled(LLViewerFetchedTexture* imagep)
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
// </FS:Trish>

extern LLGLSLShader gCopyProgram;

ETexListType get_element_type(S32 priority)
{
    return (priority == LLViewerFetchedTexture::BOOST_ICON || priority == LLViewerFetchedTexture::BOOST_THUMBNAIL) ? TEX_LIST_SCALE : TEX_LIST_STANDARD;
}

///////////////////////////////////////////////////////////////////////////////

LLTextureKey::LLTextureKey()
: textureId(LLUUID::null),
textureType(TEX_LIST_STANDARD)
{
}

LLTextureKey::LLTextureKey(LLUUID id, ETexListType tex_type)
: textureId(id), textureType(tex_type)
{
}

///////////////////////////////////////////////////////////////////////////////

LLViewerTextureList::LLViewerTextureList()
    : mForceResetTextureStats(false),
    mInitialized(false)
{
}

void LLViewerTextureList::init()
{
    mInitialized = true ;
    sNumImages = 0;
    doPreloadImages();
}


void LLViewerTextureList::doPreloadImages()
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;
    LL_DEBUGS("ViewerImages") << "Preloading images..." << LL_ENDL;

    llassert_always(mInitialized) ;
    llassert_always(mImageList.empty()) ;
    llassert_always(mUUIDMap.empty()) ;

    // Set the "missing asset" image
    LLViewerFetchedTexture::sMissingAssetImagep = LLViewerTextureManager::getFetchedTextureFromFile("missing_asset.tga", FTT_LOCAL_FILE, MIPMAP_NO, LLViewerFetchedTexture::BOOST_UI);

    // Set the "white" image
    LLViewerFetchedTexture::sWhiteImagep = LLViewerTextureManager::getFetchedTextureFromFile("white.tga", FTT_LOCAL_FILE, MIPMAP_NO, LLViewerFetchedTexture::BOOST_UI);
    LLTexUnit::sWhiteTexture = LLViewerFetchedTexture::sWhiteImagep->getTexName();
    LLUIImageList* image_list = LLUIImageList::getInstance();

    // Set default particle texture
    LLViewerFetchedTexture::sDefaultParticleImagep = LLViewerTextureManager::getFetchedTextureFromFile("pixiesmall.j2c");

    // Set the default flat normal map
    // BLANK_OBJECT_NORMAL has a version on dataserver, but it has compression artifacts
    LLViewerFetchedTexture::sFlatNormalImagep =
        LLViewerTextureManager::getFetchedTextureFromFile("flatnormal.tga",
                                                          FTT_LOCAL_FILE,
                                                          MIPMAP_NO,
                                                          LLViewerFetchedTexture::BOOST_BUMP,
                                                          LLViewerTexture::FETCHED_TEXTURE,
                                                          0,
                                                          0,
                                                          BLANK_OBJECT_NORMAL);

    // PBR: irradiance
    LLViewerFetchedTexture::sDefaultIrradiancePBRp = LLViewerTextureManager::getFetchedTextureFromFile("default_irradiance.png", FTT_LOCAL_FILE, MIPMAP_YES, LLViewerFetchedTexture::BOOST_UI);

    image_list->initFromFile();

    // turn off clamping and bilinear filtering for uv picking images
    //LLViewerFetchedTexture* uv_test = preloadUIImage("uv_test1.tga", LLUUID::null, false);
    //uv_test->setClamp(false, false);
    //uv_test->setMipFilterNearest(true, true);
    //uv_test = preloadUIImage("uv_test2.tga", LLUUID::null, false);
    //uv_test->setClamp(false, false);
    //uv_test->setMipFilterNearest(true, true);

    LLViewerFetchedTexture* image = LLViewerTextureManager::getFetchedTextureFromFile("silhouette.j2c", FTT_LOCAL_FILE, MIPMAP_YES, LLViewerFetchedTexture::BOOST_UI);
    if (image)
    {
        image->setAddressMode(LLTexUnit::TAM_WRAP);
        mImagePreloads.insert(image);
    }
    image = LLViewerTextureManager::getFetchedTextureFromFile("world/NoEntryLines.png", FTT_LOCAL_FILE, MIPMAP_YES, LLViewerFetchedTexture::BOOST_UI);
    if (image)
    {
        image->setAddressMode(LLTexUnit::TAM_WRAP);
        mImagePreloads.insert(image);
    }
    image = LLViewerTextureManager::getFetchedTextureFromFile("world/NoEntryPassLines.png", FTT_LOCAL_FILE, MIPMAP_YES, LLViewerFetchedTexture::BOOST_UI);
    if (image)
    {
        image->setAddressMode(LLTexUnit::TAM_WRAP);
        mImagePreloads.insert(image);
    }
    image = LLViewerTextureManager::getFetchedTextureFromFile("transparent.j2c", FTT_LOCAL_FILE, MIPMAP_YES, LLViewerFetchedTexture::BOOST_UI, LLViewerTexture::FETCHED_TEXTURE,
        0, 0, IMG_TRANSPARENT);
    if (image)
    {
        image->setAddressMode(LLTexUnit::TAM_WRAP);
        mImagePreloads.insert(image);
    }
    image = LLViewerTextureManager::getFetchedTextureFromFile("alpha_gradient.tga", FTT_LOCAL_FILE, MIPMAP_YES, LLViewerFetchedTexture::BOOST_UI, LLViewerTexture::FETCHED_TEXTURE,
        GL_ALPHA8, GL_ALPHA, IMG_ALPHA_GRAD);
    if (image)
    {
        image->setAddressMode(LLTexUnit::TAM_CLAMP);
        mImagePreloads.insert(image);
    }
    image = LLViewerTextureManager::getFetchedTextureFromFile("alpha_gradient_2d.j2c", FTT_LOCAL_FILE, MIPMAP_YES, LLViewerFetchedTexture::BOOST_UI, LLViewerTexture::FETCHED_TEXTURE,
        GL_ALPHA8, GL_ALPHA, IMG_ALPHA_GRAD_2D);
    if (image)
    {
        image->setAddressMode(LLTexUnit::TAM_CLAMP);
        mImagePreloads.insert(image);
    }
}

static std::string get_texture_list_name()
{
    // <FS:Ansariel> OpenSim compatibility
    //if (LLGridManager::getInstance()->isInProductionGrid())
    if (LLGridManager::getInstance()->isInSLMain())
    // </FS:Ansariel>
    {
        return gDirUtilp->getExpandedFilename(LL_PATH_CACHE,
            "texture_list_" + gSavedSettings.getString("LoginLocation") + "." + gDirUtilp->getUserName() + ".xml");
    }
    else
    {
        const std::string& grid_id_str = LLGridManager::getInstance()->getGridId();
        const std::string& grid_id_lower = utf8str_tolower(grid_id_str);
        return gDirUtilp->getExpandedFilename(LL_PATH_CACHE,
            "texture_list_" + gSavedSettings.getString("LoginLocation") + "." + gDirUtilp->getUserName() + "." + grid_id_lower + ".xml");
    }
}

void LLViewerTextureList::doPrefetchImages()
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;

    // todo: do not load without getViewerAssetUrl()
    // either fail login without caps or provide this
    // in some other way, textures won't load otherwise
    LLViewerFetchedTexture *imagep = findImage(DEFAULT_WATER_NORMAL, TEX_LIST_STANDARD);
    if (!imagep)
    {
        // add it to mImagePreloads only once
        imagep = LLViewerTextureManager::getFetchedTexture(DEFAULT_WATER_NORMAL, FTT_DEFAULT, MIPMAP_YES, LLViewerFetchedTexture::BOOST_UI);
        if (imagep)
        {
            imagep->setAddressMode(LLTexUnit::TAM_WRAP);
            mImagePreloads.insert(imagep);
        }
    }

    LLViewerTextureManager::getFetchedTexture(IMG_SHOT);
    LLViewerTextureManager::getFetchedTexture(IMG_SMOKE_POOF);
    LLViewerFetchedTexture::sSmokeImagep = LLViewerTextureManager::getFetchedTexture(IMG_SMOKE, FTT_DEFAULT, true, LLGLTexture::BOOST_UI);
    LLViewerFetchedTexture::sSmokeImagep->setNoDelete();

    LLStandardBumpmap::addstandard();

    if (LLAppViewer::instance()->getPurgeCache())
    {
        // cache was purged, no point
        return;
    }

    // Pre-fetch textures from last logout
    LLSD imagelist;
    std::string filename = get_texture_list_name();
    llifstream file;
    file.open(filename.c_str());
    if (file.is_open())
    {
        if ( ! LLSDSerialize::fromXML(imagelist, file) )
        {
            file.close();
            LL_WARNS() << "XML parse error reading texture list '" << filename << "'" << LL_ENDL;
            LL_WARNS() << "Removing invalid texture list '" << filename << "'" << LL_ENDL;
            LLFile::remove(filename);
            return;
        }
        file.close();
    }
    S32 texture_count = 0;
    for (LLSD::array_iterator iter = imagelist.beginArray();
         iter != imagelist.endArray(); ++iter)
    {
        LLSD imagesd = *iter;
        LLUUID uuid = imagesd["uuid"];
        S32 pixel_area = imagesd["area"];
        S32 texture_type = imagesd["type"];

        if((LLViewerTexture::FETCHED_TEXTURE == texture_type || LLViewerTexture::LOD_TEXTURE == texture_type) && !LLViewerTexture::isInvisiprim(uuid))
        {
            LLViewerFetchedTexture* image = LLViewerTextureManager::getFetchedTexture(uuid, FTT_DEFAULT, MIPMAP_TRUE, LLGLTexture::BOOST_NONE, texture_type);
            if (image)
            {
                texture_count += 1;
                image->addTextureStats((F32)pixel_area);
            }
        }
    }
    LL_DEBUGS() << "fetched " << texture_count << " images from " << filename << LL_ENDL;
}

///////////////////////////////////////////////////////////////////////////////

LLViewerTextureList::~LLViewerTextureList()
{
}

// <FS:Trish> Set of textures with an active fetch request, for the fetch priority refresh lane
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
// </FS:Trish>

void LLViewerTextureList::shutdown()
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;
    mShuttingDown = true;
    LL_WARNS() << "Shutdown called" << LL_ENDL;
    LLViewerFetchedTexture::fsRunDeferredCommits(true); // <FS:Trish/> Nothing left waiting with a reference held
    LLViewerFetchedTexture::fsClearReadbacks(); // <FS:Trish/> likewise
    // <FS:Trish> Textures can outlive the list from here on
    sTrackFetching = false;
    mFetchingTextures.clear();
    mUrgentUpdates.clear();
    // <FS:Trish> FSTextureVisibleFirstMax: release the visible-first references
    for (auto& imagep : mFSVisibleFirstList)
    {
        imagep->mFSInVisibleFirstList = false;
    }
    mFSVisibleFirstList.clear();
    mFSVisibleFirstIndex = 0;
    // </FS:Trish>
    // <FS:Trish> FSTextureNewlyVisibleFirst
    for (auto& imagep : mFSFreshVisible)
    {
        imagep->mFSFreshQueued = false;
    }
    mFSFreshVisible.clear();
    // </FS:Trish>
    // </FS:Trish>
    // clear out preloads
    mImagePreloads.clear();

    // Write out list of currently loaded textures for precaching on startup
    typedef std::set<std::pair<S32,LLViewerFetchedTexture*> > image_area_list_t;
    image_area_list_t image_area_list;
    for (image_list_t::iterator iter = mImageList.begin();
         iter != mImageList.end(); ++iter)
    {
        LLViewerFetchedTexture* image = *iter;
        if (!image->hasGLTexture() ||
            !image->getUseDiscard() ||
            image->needsAux() ||
            !image->getTargetHost().isInvalid() ||
            !image->getUrl().empty() ||
            image->isInvisiprim()
            )
        {
            continue; // avoid UI, baked, and other special images
        }
        if(!image->getBoundRecently())
        {
            continue ;
        }
        S32 desired = image->getDesiredDiscardLevel();
        if (desired >= 0 && desired < MAX_DISCARD_LEVEL)
        {
            S32 pixel_area = image->getWidth(desired) * image->getHeight(desired);
            image_area_list.insert(std::make_pair(pixel_area, image));
        }
    }

    LLSD imagelist;
    const S32 max_count = 1000;
    S32 count = 0;
    S32 image_type ;
    for (image_area_list_t::reverse_iterator riter = image_area_list.rbegin();
         riter != image_area_list.rend(); ++riter)
    {
        LLViewerFetchedTexture* image = riter->second;
        image_type = (S32)image->getType() ;
        imagelist[count]["area"] = riter->first;
        imagelist[count]["uuid"] = image->getID();
        imagelist[count]["type"] = image_type;
        if (++count >= max_count)
            break;
    }

    if (count > 0 && !gDirUtilp->getExpandedFilename(LL_PATH_CACHE, "").empty())
    {
        std::string filename = get_texture_list_name();
        llofstream file;
        file.open(filename.c_str());
        LL_DEBUGS() << "saving " << imagelist.size() << " image list entries" << LL_ENDL;
        LLSDSerialize::toPrettyXML(imagelist, file);
    }

    //
    // Clean up "loaded" callbacks.
    //
    mCallbackList.clear();

    // Flush all of the references
    while (!mCreateTextureList.empty())
    {
        mCreateTextureList.front()->mCreatePending = false;
        mCreateTextureList.pop();
    }
    mFastCacheList.clear();

    mUUIDMap.clear();
    mFSUUIDIndex.clear(); // <FS:Trish/>

    mImageList.clear();

    mInitialized = false ; //prevent loading textures again.
    mShuttingDown = false;
}

void LLViewerTextureList::dump()
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;
    LL_INFOS() << "LLViewerTextureList::dump()" << LL_ENDL;
    for (image_list_t::iterator it = mImageList.begin(); it != mImageList.end(); ++it)
    {
        LLViewerFetchedTexture* image = *it;

        LL_INFOS() << "priority " << image->getMaxVirtualSize()
        << " boost " << image->getBoostLevel()
        << " size " << image->getWidth() << "x" << image->getHeight()
        << " discard " << image->getDiscardLevel()
        << " desired " << image->getDesiredDiscardLevel()
        << " http://asset.siva.lindenlab.com/" << image->getID() << ".texture"
        << LL_ENDL;
    }
}

void LLViewerTextureList::destroyGL()
{
    LLImageGL::destroyGL();
}

/* Vertical tab container button image IDs
 Seem to not decode when running app in debug.

 const LLUUID BAD_IMG_ONE("1097dcb3-aef9-8152-f471-431d840ea89e");
 const LLUUID BAD_IMG_TWO("bea77041-5835-1661-f298-47e2d32b7a70");
 */

///////////////////////////////////////////////////////////////////////////////

LLViewerFetchedTexture* LLViewerTextureList::getImageFromFile(const std::string& filename,
                                                   FTType f_type,
                                                   bool usemipmaps,
                                                   LLViewerTexture::EBoostLevel boost_priority,
                                                   S8 texture_type,
                                                   LLGLint internal_format,
                                                   LLGLenum primary_format,
                                                   const LLUUID& force_id)
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;
    LL_PROFILE_ZONE_TEXT(filename.c_str(), filename.size());
    if(!mInitialized)
    {
        return NULL ;
    }

    std::string full_path = gDirUtilp->findSkinnedFilename("textures", filename);
    if (full_path.empty())
    {
        LL_WARNS() << "Failed to find local image file: " << filename << LL_ENDL;
        LLViewerTexture::EBoostLevel priority = LLGLTexture::BOOST_UI;
        return LLViewerTextureManager::getFetchedTexture(IMG_DEFAULT, FTT_DEFAULT, true, priority);
    }

    std::string url = "file://" + full_path;

    return getImageFromUrl(url, f_type, usemipmaps, boost_priority, texture_type, internal_format, primary_format, force_id);
}

LLViewerFetchedTexture* LLViewerTextureList::getImageFromUrl(const std::string& url,
                                                   FTType f_type,
                                                   bool usemipmaps,
                                                   LLViewerTexture::EBoostLevel boost_priority,
                                                   S8 texture_type,
                                                   LLGLint internal_format,
                                                   LLGLenum primary_format,
                                                   const LLUUID& force_id)
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;
    if(!mInitialized)
    {
        return NULL ;
    }

    // generate UUID based on hash of filename
    LLUUID new_id;
    if (force_id.notNull())
    {
        new_id = force_id;
    }
    else
    {
        new_id.generate(url);
    }

    LLPointer<LLViewerFetchedTexture> imagep = findImage(new_id, get_element_type(boost_priority));

    if (!imagep.isNull())
    {
        LLViewerFetchedTexture *texture = imagep.get();
        if (texture->getUrl().empty())
        {
            LL_WARNS() << "Requested texture " << new_id << " already exists but does not have a URL" << LL_ENDL;
        }
        else if (texture->getUrl() != url)
        {
            // This is not an error as long as the images really match -
            // e.g. could be two avatars wearing the same outfit.
            LL_DEBUGS("Avatar") << "Requested texture " << new_id
                                << " already exists with a different url, requested: " << url
                                << " current: " << texture->getUrl() << LL_ENDL;
        }

    }
    if (imagep.isNull())
    {
        switch(texture_type)
        {
        case LLViewerTexture::FETCHED_TEXTURE:
            imagep = new LLViewerFetchedTexture(url, f_type, new_id, usemipmaps);
            break ;
        case LLViewerTexture::LOD_TEXTURE:
            imagep = new LLViewerLODTexture(url, f_type, new_id, usemipmaps);
            break ;
        default:
            LL_ERRS() << "Invalid texture type " << texture_type << LL_ENDL ;
        }

        if (internal_format && primary_format)
        {
            imagep->setExplicitFormat(internal_format, primary_format);
        }

        addImage(imagep, get_element_type(boost_priority));

        if (boost_priority != 0)
        {
            if (boost_priority == LLViewerFetchedTexture::BOOST_UI)
            {
                imagep->dontDiscard();
            }
            if (boost_priority == LLViewerFetchedTexture::BOOST_ICON
                || boost_priority == LLViewerFetchedTexture::BOOST_THUMBNAIL)
            {
                // Agent and group Icons are downloadable content, nothing manages
                // icon deletion yet, so they should not persist
                imagep->dontDiscard();
                imagep->forceActive();
            }
            imagep->setBoostLevel(boost_priority);
        }
    }

    imagep->setGLTextureCreated(true);

    return imagep;
}

LLImageRaw* LLViewerTextureList::getRawImageFromMemory(const U8* data, U32 size, std::string_view mimetype)
{
    LLPointer<LLImageFormatted> image = LLImageFormatted::loadFromMemory(data, size, mimetype);

    if (image)
    {
        LLImageRaw* raw_image = new LLImageRaw();
        image->decode(raw_image, 0.f);
        return raw_image;
    }
    else
    {
        return nullptr;
    }
}

LLViewerFetchedTexture* LLViewerTextureList::getImageFromMemory(const U8* data, U32 size, std::string_view mimetype)
{
    LLPointer<LLImageRaw> raw_image = getRawImageFromMemory(data, size, mimetype);
    if (raw_image.notNull())
    {
        LLViewerFetchedTexture* imagep = new LLViewerFetchedTexture(raw_image, FTT_LOCAL_FILE, true);
        addImage(imagep, TEX_LIST_STANDARD);

        imagep->dontDiscard();
        imagep->setBoostLevel(LLViewerFetchedTexture::BOOST_PREVIEW);
        return imagep;
    }
    else
    {
        return nullptr;
    }
}

LLViewerFetchedTexture* LLViewerTextureList::getImage(const LLUUID &image_id,
                                                   FTType f_type,
                                                   bool usemipmaps,
                                                   LLViewerTexture::EBoostLevel boost_priority,
                                                   S8 texture_type,
                                                   LLGLint internal_format,
                                                   LLGLenum primary_format,
                                                   LLHost request_from_host)
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;
    if(!mInitialized)
    {
        return NULL ;
    }

    // Return the image with ID image_id
    // If the image is not found, creates new image and
    // enqueues a request for transmission

    if (image_id.isNull())
    {
        return (LLViewerTextureManager::getFetchedTexture(IMG_DEFAULT, FTT_DEFAULT, true, LLGLTexture::BOOST_UI));
    }

    LLPointer<LLViewerFetchedTexture> imagep = findImage(image_id, get_element_type(boost_priority));
    if (!imagep.isNull())
    {
        LLViewerFetchedTexture *texture = imagep.get();
        if (request_from_host.isOk() &&
            !texture->getTargetHost().isOk())
        {
            LL_WARNS() << "Requested texture " << image_id << " already exists but does not have a host" << LL_ENDL;
        }
        else if (request_from_host.isOk() &&
                 texture->getTargetHost().isOk() &&
                 request_from_host != texture->getTargetHost())
        {
            LL_WARNS() << "Requested texture " << image_id << " already exists with a different target host, requested: "
                    << request_from_host << " current: " << texture->getTargetHost() << LL_ENDL;
        }
        if (f_type != FTT_DEFAULT && imagep->getFTType() != f_type)
        {
            LL_WARNS() << "FTType mismatch: requested " << f_type << " image has " << imagep->getFTType() << LL_ENDL;
        }

    }
    if (imagep.isNull())
    {
        imagep = createImage(image_id, f_type, usemipmaps, boost_priority, texture_type, internal_format, primary_format, request_from_host) ;
    }

    imagep->setGLTextureCreated(true);

    return imagep;
}

//when this function is called, there is no such texture in the gTextureList with image_id.
LLViewerFetchedTexture* LLViewerTextureList::createImage(const LLUUID &image_id,
                                                   FTType f_type,
                                                   bool usemipmaps,
                                                   LLViewerTexture::EBoostLevel boost_priority,
                                                   S8 texture_type,
                                                   LLGLint internal_format,
                                                   LLGLenum primary_format,
                                                   LLHost request_from_host)
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;
    static LLCachedControl<bool> fast_cache_fetching_enabled(gSavedSettings, "FastCacheFetchEnabled", true); // <FS:Ansariel> Keep Fast Cache option

    LLPointer<LLViewerFetchedTexture> imagep ;
    switch(texture_type)
    {
    case LLViewerTexture::FETCHED_TEXTURE:
        imagep = new LLViewerFetchedTexture(image_id, f_type, request_from_host, usemipmaps);
        break ;
    case LLViewerTexture::LOD_TEXTURE:
        imagep = new LLViewerLODTexture(image_id, f_type, request_from_host, usemipmaps);
        break ;
    default:
        LL_ERRS() << "Invalid texture type " << texture_type << LL_ENDL ;
    }

    if (internal_format && primary_format)
    {
        imagep->setExplicitFormat(internal_format, primary_format);
    }

    // <FS:minerjr> [FIRE-35428] - Mega prim issue - fix compressed sculpted textures
    // Sculpted textures use the RGBA data for coodinates, so any compression can cause artifacts.
    if (boost_priority == LLViewerFetchedTexture::BOOST_SCULPTED)
    {
        // Disable the compression of BOOST_SCULPTED textures
        if (imagep->getGLTexture())
        {
            imagep->getGLTexture()->setAllowCompression(false);
        }
    }
    // </FS:minerjr> [FIRE-35428]

    addImage(imagep, get_element_type(boost_priority));

    if (boost_priority != 0)
    {
        if (boost_priority == LLViewerFetchedTexture::BOOST_UI)
        {
            imagep->dontDiscard();
        }
        if (boost_priority == LLViewerFetchedTexture::BOOST_ICON
            || boost_priority == LLViewerFetchedTexture::BOOST_THUMBNAIL)
        {
            // Agent and group Icons are downloadable content, nothing manages
            // icon deletion yet, so they should not persist.
            imagep->dontDiscard();
            imagep->forceActive();
        }
        imagep->setBoostLevel(boost_priority);
    }
    else
    {
        //by default, the texture can not be removed from memory even if it is not used.
        //here turn this off
        //if this texture should be set to NO_DELETE, call setNoDelete() afterwards.
        imagep->forceActive() ;
    }

    // <FS:Ansariel> Keep Fast Cache option
    // <FS:minerjr> [FIRE-35428] - Mega prim issue - fix compressed sculpted textures
    //if(fast_cache_fetching_enabled)
    // If the texture is Sculpted, don't allow it to be added to fast cache as it can affect the texture.
    if(fast_cache_fetching_enabled && boost_priority != LLViewerFetchedTexture::BOOST_SCULPTED)
    // </FS:minerjr> [FIRE-35428]
    {
        mFastCacheList.insert(imagep);
        imagep->setInFastCacheList(true);
    }
    // </FS:Ansariel>
    return imagep ;
}

void LLViewerTextureList::findTexturesByID(const LLUUID &image_id, std::vector<LLViewerFetchedTexture*> &output)
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;
    LLTextureKey search_key(image_id, TEX_LIST_STANDARD);
    uuid_map_t::iterator iter = mUUIDMap.lower_bound(search_key);
    while (iter != mUUIDMap.end() && iter->first.textureId == image_id)
    {
        output.push_back(iter->second);
        iter++;
    }
}

LLViewerFetchedTexture *LLViewerTextureList::findImage(const LLTextureKey &search_key)
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;
    // <FS:Trish> The hashed index
    //uuid_map_t::iterator iter = mUUIDMap.find(search_key);
    //if (iter == mUUIDMap.end())
    //    return NULL;
    //return iter->second;
    auto iter = mFSUUIDIndex.find(search_key);
    return iter == mFSUUIDIndex.end() ? NULL : iter->second;
    // </FS:Trish>
}

LLViewerFetchedTexture *LLViewerTextureList::findImage(const LLUUID &image_id, ETexListType tex_type)
{
    return findImage(LLTextureKey(image_id, tex_type));
}

void LLViewerTextureList::addImageToList(LLViewerFetchedTexture *image)
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;
    assert_main_thread();
    llassert_always(mInitialized) ;
    llassert(image);
    if (image->isInImageList())
    {   // Flag is already set?
        LL_WARNS() << "LLViewerTextureList::addImageToList - image " << image->getID()  << " already in list" << LL_ENDL;
    }
    else
    {
        if (!(mImageList.insert(image)).second)
        {
            LL_WARNS() << "Error happens when insert image " << image->getID()  << " into mImageList!" << LL_ENDL ;
        }
        image->setInImageList(true);
    }
}

void LLViewerTextureList::removeImageFromList(LLViewerFetchedTexture *image)
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;
    assert_main_thread();
    llassert_always(mInitialized) ;
    llassert(image);

    size_t count = 0;
    if (image->isInImageList())
    {
        image->setInImageList(false);
        count = mImageList.erase(image) ;
        if(count != 1)
        {
            LL_INFOS() << "Image  " << image->getID()
                << " had mInImageList set but mImageList.erase() returned " << count
                << LL_ENDL;
        }
    }
    else
    {   // Something is wrong, image is expected in list or callers should check first
        LL_INFOS() << "Calling removeImageFromList() for " << image->getID()
            << " but doesn't have mInImageList set"
            << " ref count is " << image->getNumRefs()
            << LL_ENDL;
        uuid_map_t::iterator iter = mUUIDMap.find(LLTextureKey(image->getID(), (ETexListType)image->getTextureListType()));
        if(iter == mUUIDMap.end())
        {
            LL_INFOS() << "Image  " << image->getID() << " is also not in mUUIDMap!" << LL_ENDL ;
        }
        else if (iter->second != image)
        {
            LL_INFOS() << "Image  " << image->getID() << " was in mUUIDMap but with different pointer" << LL_ENDL ;
    }
        else
    {
            LL_INFOS() << "Image  " << image->getID() << " was in mUUIDMap with same pointer" << LL_ENDL ;
        }
        count = mImageList.erase(image) ;
        llassert(count != 0);
        if(count != 0)
        {   // it was in the list already?
            LL_WARNS() << "Image  " << image->getID()
                << " had mInImageList false but mImageList.erase() returned " << count
                << LL_ENDL;
        }
    }
}

void LLViewerTextureList::addImage(LLViewerFetchedTexture *new_image, ETexListType tex_type)
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;
    if (!new_image)
    {
        return;
    }
    //llassert(new_image);
    LLUUID image_id = new_image->getID();
    LLTextureKey key(image_id, tex_type);

    LLViewerFetchedTexture *image = findImage(key);
    if (image)
    {
        LL_INFOS() << "Image with ID " << image_id << " already in list" << LL_ENDL;
    }
    sNumImages++;

    addImageToList(new_image);
    mUUIDMap[key] = new_image;
    mFSUUIDIndex[key] = new_image; // <FS:Trish/>
    new_image->setTextureListType(tex_type);
}


void LLViewerTextureList::deleteImage(LLViewerFetchedTexture *image)
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;
    if( image)
    {
        if (image->hasCallbacks())
        {
            mCallbackList.erase(image);
        }
        LLTextureKey key(image->getID(), (ETexListType)image->getTextureListType());
        llverify(mUUIDMap.erase(key) == 1);
        mFSUUIDIndex.erase(key); // <FS:Trish/>
        sNumImages--;
        removeImageFromList(image);
    }
}

///////////////////////////////////////////////////////////////////////////////


void LLViewerTextureList::updateImages(F32 max_time)
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;
    LLViewerFetchedTexture::fsRunDeferredCommits(false); // <FS:Trish/> Uploads that waited for a texture object
    static bool cleared = false;
    if(gTeleportDisplay)
    {
        if(!cleared)
        {
            clearFetchingRequests();
            gPipeline.clearRebuildGroups();
            cleared = true;
            return;
        }
        // ARRIVING is a delay to let things decode, cache and process,
        // so process textures like normal despite gTeleportDisplay
        if (gAgent.getTeleportState() != LLAgent::TELEPORT_ARRIVING)
        {
            return;
        }
    }
    else
    {
        cleared = false;
    }

    LLAppViewer::getTextureFetch()->setTextureBandwidth((F32)LLTrace::get_frame_recording().getPeriodMeanPerSec(LLStatViewer::TEXTURE_NETWORK_DATA_RECEIVED).value());

    {
        using namespace LLStatViewer;
        sample(NUM_IMAGES, sNumImages);
        sample(NUM_RAW_IMAGES, LLImageRaw::sRawImageCount);
        sample(FORMATTED_MEM, F64Bytes(LLImageFormatted::sGlobalFormattedMemory));
    }

    // make sure each call below gets at least its "fair share" of time
    F32 min_time = max_time * 0.33f;
    F32 remaining_time = max_time;

    //loading from fast cache
    remaining_time -= updateImagesLoadingFastCache(remaining_time);
    remaining_time = llmax(remaining_time, min_time);

    //dispatch to texture fetch threads
    remaining_time -= updateImagesFetchTextures(remaining_time);
    remaining_time = llmax(remaining_time, min_time);

    //handle results from decode threads
    // <FS:Trish> FSPerfProfileLogInterval
    //updateImagesCreateTextures(remaining_time);
    {
        FS_RECORD_BLOCK_TIME(FTM_FS_TEX_CREATE);
        updateImagesCreateTextures(remaining_time);
    }
    FS_RECORD_BLOCK_TIME(FTM_FS_TEX_CALLBACKS); // the loaded callbacks below, and the stats
    // </FS:Trish>

    bool didone = false;
    for (image_list_t::iterator iter = mCallbackList.begin();
        iter != mCallbackList.end(); )
    {
        //trigger loaded callbacks on local textures immediately
        // <FS:Trish> Hold a reference, doLoadedCallbacks can remove the texture from the list it is iterating
        //LLViewerFetchedTexture* image = *iter++;
        LLPointer<LLViewerFetchedTexture> image = *iter++;
        // </FS:Trish>
        if (!image->getUrl().empty())
        {
            // Do stuff to handle callbacks, update priorities, etc.
            // <FS:Trish> Don't let a URL texture reset the one-per-frame limit for the others
            //didone = image->doLoadedCallbacks();
            didone = image->doLoadedCallbacks() || didone;
            // </FS:Trish>
        }
        else if (!didone)
        {
            // Do stuff to handle callbacks, update priorities, etc.
            didone = image->doLoadedCallbacks();
        }
    }

    updateImagesUpdateStats();

    // <FS:Trish> TextureFetchPipelineDiagnostics: the texture list's queues and budget, logged every 5 s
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
                            // <FS:Trish> What the bias is reacting to
                            << " vram_used_mb=" << LLViewerTexture::sVRAMUsedMegabytes
                            << " vram_target_mb=" << LLViewerTexture::sVRAMTargetMegabytes
                            << " gpu_free_mb=" << LLViewerTexture::sVRAMLiveFreeMegabytes
                            << " sys_mem_low=" << LLViewerTexture::sSystemMemoryLow
                            // </FS:Trish>
                            << LL_ENDL;
    }
    // </FS:Trish>
}

void LLViewerTextureList::clearFetchingRequests()
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;
    if (LLAppViewer::getTextureFetch()->getNumRequests() == 0)
    {
        return;
    }

    LLAppViewer::getTextureFetch()->deleteAllRequests();

    for (image_list_t::iterator iter = mImageList.begin();
         iter != mImageList.end(); ++iter)
    {
        LLViewerFetchedTexture* imagep = *iter;
        imagep->forceToDeleteRequest() ;
    }
}

extern bool gCubeSnapshot;

// <ID:i.doll> [Full-res own avatar textures]
// True if this object is, or hangs off, something worn by our own avatar. Attachment
// roots carry an attachment state, but linked child prims do not, so walk the parent
// chain rather than trusting isAttachment() alone. Note that LLViewerObject::getAvatar()
// is no good here: for animesh it answers with the control avatar, not the wearer.
bool idIsOwnAttachment(LLViewerObject* objp)
{
    if (!isAgentAvatarValid())
    {
        return false;
    }

    while (objp)
    {
        if (LLVOAvatar* avatarp = objp->asAvatar())
        {
            return avatarp->isSelf();
        }
        objp = (LLViewerObject*)objp->getParent();
    }

    return false;
}
// </ID:i.doll>

// <FS:Trish> FSPerfParallelTexturePriority
//void LLViewerTextureList::updateImageDecodePriority(LLViewerFetchedTexture* imagep, bool flush_images)
void LLViewerTextureList::updateImageDecodePriority(LLViewerFetchedTexture* imagep, bool flush_images,
                                                    const FSTexturePriorityFaces* fs_pre, FSTexturePriorityFaces* fs_out)
// </FS:Trish>
{
    llassert(!gCubeSnapshot);

    constexpr F32 BIAS_TRS_OUT_OF_SCREEN = 1.5f;
    constexpr F32 BIAS_TRS_ON_SCREEN = 1.f;

    if (imagep->getBoostLevel() < LLViewerFetchedTexture::BOOST_HIGH)  // don't bother checking face list for boosted textures
    {
        static LLCachedControl<F32> texture_scale_min(gSavedSettings, "TextureScaleMinAreaFactor", 0.0095f);
        static LLCachedControl<F32> texture_scale_max(gSavedSettings, "TextureScaleMaxAreaFactor", 25.f);
        // <ID:i.doll> [Full-res own avatar textures]
        static LLCachedControl<bool> self_full_res(gSavedSettings, "IDSelfAvatarFullResTextures", false);
        // </ID:i.doll>

        F32 max_vsize = 0.f;
        bool on_screen = false;

        U32 face_count = 0;
        U32 max_faces_to_check = 1024;

        // <FS:Trish> FSTextureOccludedDiscard: faces in the frustum, and whether any of them isn't occluded
        bool fs_any_in_frustum = false;
        bool fs_any_unoccluded = false;
        // </FS:Trish>

        // <FS:Trish> FSPerfParallelTexturePriority: face pass already done on workers
        if (fs_pre)
        {
            max_vsize = fs_pre->mMaxVSize;
            on_screen = fs_pre->mOnScreen;
            face_count = fs_pre->mFaceCount;
        }
        // </FS:Trish>

        // get adjusted bias based on image resolution
        LLImageGL* img = imagep->getGLTexture();
        F32 max_discard = F32(img ? img->getMaxDiscardLevel() : MAX_DISCARD_LEVEL);
        // <FS:Trish> FSTextureMaxDiscardBias: each step of bias above 4 lets a texture go one level deeper;
        // one formula with FSParallelTexture::reduceFaces (FSTextureFaceBias::biasLevel and vsizeBiasFromLevel)
        //F32 bias = llclamp(max_discard - 2.f, 1.f, LLViewerTexture::sDesiredDiscardBias);
        //
        //// convert bias into a vsize scaler
        //bias = (F32) llroundf(powf(4, bias - 1.f));
        // The parallel face pass already applied the bias; these values are used only by the serial loop.
        const F32 fs_bias_level = fs_pre ? 1.f : FSTextureFaceBias::biasLevel(max_discard, LLViewerTexture::sDesiredDiscardBias);
        const F32 bias = fs_pre ? 1.f : FSTextureFaceBias::vsizeBiasFromLevel(fs_bias_level);
        // FSTextureMaterialMapReduce: only unboosted LOD textures (others never shrink back anyway)
        const bool fs_map_reducible = imagep->getType() == LLViewerTexture::LOD_TEXTURE
                                      && imagep->getBoostLevel() == LLViewerTexture::BOOST_NONE;
        // </FS:Trish>

        // <FS:Trish> FSTexturePriorityHiddenFaces, FSTexturePriorityGLTFScale (the face loop of
        // FSParallelTexture::reduceFaces makes the same corrections)
        const FSTextureFaceBias face_bias = fs_pre ? FSTextureFaceBias() : FSTextureFaceBias::current();
        // </FS:Trish>

        LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;
        // <FS:Trish> FSPerfParallelTexturePriority
        //for (U32 i = 0; i < LLRender::NUM_TEXTURE_CHANNELS; ++i)
        for (U32 i = 0; !fs_pre && i < LLRender::NUM_TEXTURE_CHANNELS; ++i)
        // </FS:Trish>
        {
            face_count += imagep->getNumFaces(i);
            S32 faces_to_check = (face_count > max_faces_to_check) ? 0 : imagep->getNumFaces(i);

            for (S32 fi = 0; fi < faces_to_check; ++fi)
            {
                LLFace* face = (*(imagep->getFaceList(i)))[fi];

                if (face && face->getViewerObject())
                {
                    F32 radius;
                    F32 cos_angle_to_view_dir;

                    if ((gFrameCount - face->mLastTextureUpdate) > 10)
                    { // only call calcPixelArea at most once every 10 frames for a given face
                        // this helps eliminate redundant calls to calcPixelArea for faces that have multiple textures
                        // assigned to them, such as is the case with GLTF materials or Blinn-Phong materials
                        face->mInFrustum = face->calcPixelArea(cos_angle_to_view_dir, radius);
                        face->mLastTextureUpdate = gFrameCount;
                    }

                    F32 vsize = face->getPixelArea();

                    // <FS:Trish> FSTexturePriorityHiddenFaces: a face hidden by the occlusion test for a while
                    // counts as off screen
                    //on_screen |= face->mInFrustum;
                    const bool fs_self = face_bias.keepSelf(face);
                    bool in_view, fs_occluded;
                    face_bias.visibility(face, fs_self, in_view, fs_occluded);
                    on_screen |= in_view;
                    // </FS:Trish>
                    // <FS:Trish> FSTextureOccludedDiscard (FSParallelTexture::reduceFaces does the same)
                    if (face->mInFrustum)
                    {
                        fs_any_in_frustum = true;
                        fs_any_unoccluded |= !fs_occluded;
                    }
                    // </FS:Trish>

                    // Scale desired texture resolution higher or lower depending on texture scale
                    //
                    // Minimum usage examples: a 1024x1024 texture with aplhabet (texture atlas),
                    // runing string shows one letter at a time. If texture has ten 100px symbols
                    // per side, minimal scale is (100/1024)^2 = 0.0095
                    //
                    // Maximum usage examples: huge chunk of terrain repeats texture
                    // TODO: make this work with the GLTF texture transforms
                    S32 te_offset = face->getTEOffset();  // offset is -1 if not inited
                    LLViewerObject* objp = face->getViewerObject();
                    const LLTextureEntry* te = (te_offset < 0 || te_offset >= objp->getNumTEs()) ? nullptr : objp->getTE(te_offset);
                    // <FS:Trish> FSTexturePriorityGLTFScale (the GLTF texture transform's repeats for PBR channels)
                    // and texture animations (they screw up their own resolution): one formula with
                    // FSParallelTexture::reduceFaces (FSTextureFaceBias::scale)
                    //F32 min_scale = te ? llmin(fabsf(te->getScaleS()), fabsf(te->getScaleT())) : 1.f;
                    //min_scale = llclamp(min_scale * min_scale, texture_scale_min(), texture_scale_max());
                    F32 min_scale = face_bias.scale(objp, te, te_offset, i, texture_scale_min(), texture_scale_max());
                    // </FS:Trish>
                    vsize /= min_scale;

                    // apply bias to offscreen faces all the time, but only to onscreen faces when bias is large
                    // use mImportanceToCamera to make bias switch a bit more gradual
                    // <FS:Trish> FSTexturePriorityHiddenFaces, FSTextureBiasRamp (a smooth part of the bias for
                    // faces in view instead of the 1.9 cliff; the same rule as before when off), and
                    // FSTextureMaterialMapReduce (material maps far away one level below their colour texture).
                    // FSParallelTexture::reduceFaces does the same.
                    //if (!face->mInFrustum || LLViewerTexture::sDesiredDiscardBias > 1.9f + face->mImportanceToCamera / 2.f)
                    //{
                    //    vsize /= bias;
                    //}
                    // FSTextureBiasDistanceScale: far faces give memory back first (the Alchemy viewer's rule)
                    // FSRenderKeepSelfLoaded: your own avatar's faces count as the most important to the camera
                    const F32 fs_importance = fs_self ? 1.f : face->mImportanceToCamera;
                    vsize /= face_bias.faceDivisor(in_view, fs_importance, bias, fs_bias_level,
                                                   LLViewerTexture::sDesiredDiscardBias, face->getFSCameraDistance(), max_discard);
                    vsize *= face_bias.materialMapScale(i, face, objp, fs_map_reducible, fs_occluded);
                    // </FS:Trish>

                    // boost resolution of textures that are important to the camera
                    // <FS:Trish> FSTexturePriorityHiddenFaces
                    //if (face->mInFrustum)
                    if (in_view)
                    // </FS:Trish>
                    {
                        static LLCachedControl<F32> texture_camera_boost(gSavedSettings, "TextureCameraBoost", 8.f);
                        // <FS:Trish> FSTextureCameraBoostMaxLevels: the boost's effect on the size is capped
                        //vsize *= llmax(face->mImportanceToCamera*texture_camera_boost, 1.f);
                        vsize *= face_bias.cameraBoost(fs_importance, texture_camera_boost); // FSRenderKeepSelfLoaded
                        // </FS:Trish>
                        vsize = face_bias.avatarFloor(objp, vsize); // <FS:Trish/> FSTextureAvatarSmallParts
                    }
                    // <FS:Trish> FSTextureOccludedDiscard: a face in an occluded group counts one level smaller
                    if (fs_occluded)
                    {
                        vsize *= FSTextureFaceBias::OCCLUDED_VSIZE_SCALE;
                    }
                    // </FS:Trish>

                    // <ID:i.doll> [Full-res own avatar textures]
                    // Anything we are wearing is pinned at its native resolution, whatever the
                    // camera is doing. Distance, frustum and memory bias are all bypassed here;
                    // the RenderMaxTextureResolution clamp in processTextureStats still applies.
                    if (self_full_res && idIsOwnAttachment(objp))
                    {
                        vsize = (F32)MAX_IMAGE_AREA;
                    }
                    // </ID:i.doll>

                    max_vsize = llmax(max_vsize, vsize);

                    // addTextureStats limits size to sMaxVirtualSize
                    if (max_vsize >= LLViewerFetchedTexture::sMaxVirtualSize
                        && (on_screen || LLViewerTexture::sDesiredDiscardBias <= BIAS_TRS_ON_SCREEN))
                    {
                        break;
                    }
                }
            }

            if (max_vsize >= LLViewerFetchedTexture::sMaxVirtualSize
                && (on_screen || LLViewerTexture::sDesiredDiscardBias <= BIAS_TRS_ON_SCREEN))
            {
                break;
            }
        }

        // <FS:Trish> FSTextureOccludedDiscard: every face in the frustum is occluded
        const bool fs_only_occluded = fs_pre ? fs_pre->mOnlyOccluded : fs_any_in_frustum && !fs_any_unoccluded;
        // </FS:Trish>

        // <FS:Trish> FSTextureVisibleFirstMax: a texture seen on screen joins the visible-first list, which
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
        // </FS:Trish>

        // <FS:Trish> FSPerfParallelTexturePriorityVerify: report the serial face pass
        if (fs_out)
        {
            fs_out->mMaxVSize = max_vsize;
            fs_out->mOnScreen = on_screen;
            fs_out->mFaceCount = face_count;
            fs_out->mOnlyOccluded = fs_only_occluded; // FSTextureOccludedDiscard
        }
        // </FS:Trish>

        if (face_count > max_faces_to_check)
        { // this texture is used in so many places we should just boost it and not bother checking its vsize
            // this is especially important because the above is not time sliced and can hit multiple ms for a single texture
            max_vsize = MAX_IMAGE_AREA;
        }

        if (imagep->getType() == LLViewerTexture::LOD_TEXTURE && imagep->getBoostLevel() == LLViewerTexture::BOOST_NONE)
        { // conditionally reset max virtual size for unboosted LOD_TEXTURES
          // this is an alternative to decaying mMaxVirtualSize over time
          // that keeps textures from continously downrezzing and uprezzing in the background

            // <FS:Trish> FSTextureOccludedDiscard: a texture shown only on occluded faces is reconsidered
            // too, at any bias, or the larger size it had while visible would hold (a texture on more faces
            // than are checked has no faces looked at, so it is never one of them)
            //if (LLViewerTexture::sDesiredDiscardBias > BIAS_TRS_OUT_OF_SCREEN ||
            //    (!on_screen && LLViewerTexture::sDesiredDiscardBias > BIAS_TRS_ON_SCREEN))
            if (LLViewerTexture::sDesiredDiscardBias > BIAS_TRS_OUT_OF_SCREEN ||
                (!on_screen && LLViewerTexture::sDesiredDiscardBias > BIAS_TRS_ON_SCREEN) ||
                (fs_only_occluded && face_count <= max_faces_to_check))
            // </FS:Trish>
            {
                imagep->mMaxVirtualSize = 0.f;
                // <FS:Trish> Scene demand is held separately (updateSceneTextureStats)
                imagep->mSceneVirtualSize = 0.f;
                // </FS:Trish>
            }
        }

        // <FS:Trish> Scene demand with a 2 s peak hold, kept apart from explicit demand
        //imagep->addTextureStats(max_vsize);
        imagep->updateSceneTextureStats(max_vsize);
        // </FS:Trish>
    }

#if 0
    imagep->setDebugText(llformat("%d/%d - %d/%d -- %d/%d",
        (S32)sqrtf(max_vsize),
        (S32)sqrtf(imagep->mMaxVirtualSize),
        imagep->getDiscardLevel(),
        imagep->getDesiredDiscardLevel(),
        imagep->getWidth(),
        imagep->getFullWidth()));
#endif

    // make sure to addTextureStats for any spotlights that are using this texture
    for (S32 vi = 0; vi < imagep->getNumVolumes(LLRender::LIGHT_TEX); ++vi)
    {
        LLVOVolume* volume = (*imagep->getVolumeList(LLRender::LIGHT_TEX))[vi];
        volume->updateSpotLightPriority();
    }

    F32 max_inactive_time = 20.f; // inactive time before deleting saved raw image
    S32 min_refs = 3; // 1 for mImageList, 1 for mUUIDMap, and 1 for "entries" in updateImagesFetchTextures

    F32 lazy_flush_timeout = 30.f; // delete unused images after 30 seconds

    //
    // Flush formatted images using a lazy flush
    //
    S32 num_refs = imagep->getNumRefs();
    if (num_refs <= min_refs && flush_images)
    {
        if (imagep->getLastReferencedTimer()->getElapsedTimeF32() > lazy_flush_timeout)
        {
            // Remove the unused image from the image list
            deleteImage(imagep);
            return;
        }
    }
    else
    {
        // still referenced outside of image list, reset timer
        imagep->getLastReferencedTimer()->reset();

        if (imagep->hasSavedRawImage())
        {
            if (imagep->getElapsedLastReferencedSavedRawImageTime() > max_inactive_time)
            {
                imagep->destroySavedRawImage();
            }
        }

        if (imagep->isDeleted())
        {
            return;
        }
    }

    if (!imagep->isInImageList())
    {
        return;
    }
    if (imagep->isInFastCacheList())
    {
        return; //wait for loading from the fast cache.
    }

    imagep->processTextureStats();
}

// <FS:Trish> FSPerfTextureUploadBudgetMB / FSPerfTextureUploadPBO
namespace
{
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

        if (log_timer.getElapsedTimeF32() < 60.f) // <FS:Trish/> was 5: a large share of the log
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
// </FS:Trish>

// <FS:Trish> FSTextureNewlyVisibleFirst: called by the main camera's state sort for a drawable it did not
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
// </FS:Trish>

F32 LLViewerTextureList::updateImagesCreateTextures(F32 max_time)
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;
    if (gGLManager.mIsDisabled) return 0.0f;

    //
    // Create GL textures for all textures that need them (images which have been
    // decoded, but haven't been pushed into GL).
    //

    LLTimer create_timer;

    // <FS:Trish> FSPerfTextureUploadPBO / FSPerfTextureUploadBudgetMB
    static LLCachedControl<bool> fs_upload_pbo(gSavedSettings, "FSPerfTextureUploadPBO", false);
    static LLCachedControl<F32> fs_upload_budget_mb(gSavedSettings, "FSPerfTextureUploadBudgetMB", 0.f);
    static LLCachedControl<bool> fs_upload_diagnostics(gSavedSettings, "TextureFetchPipelineDiagnostics", false);
    static LLCachedControl<U32> fs_upload_ring_mb(gSavedSettings, "FSPerfTextureUploadRingMB", 192);
    FSTextureUpload::setRingSizeMB(fs_upload_ring_mb);
    FSTextureUpload::setPBOEnabled(fs_upload_pbo);
    // No budget on the teleport screen: nothing is drawn there, so a long frame costs nothing
    const S64 fs_budget_bytes = (fs_upload_budget_mb > 0.f && !gTeleportDisplay) ? (S64)(fs_upload_budget_mb * 1048576.f) : 0;
    const bool fs_track_uploads = fs_upload_pbo || fs_upload_budget_mb > 0.f || fs_upload_diagnostics;
    S64 fs_upload_bytes = 0;
    // The list is served in arrival order within the frame's time budget, which after a teleport put
    // the destination's textures behind everything decoded on the way; now always the boosted and the
    // largest on screen first (cheap: the list rarely holds more than a few hundred)
    // Sorted again only when textures were added since the last frame (only this loop takes any out, so
    // a list longer than it was left has new ones), and every few frames for on-screen size changes and
    // the age promotion: a backlog of thousands was popped, sorted and refilled every frame.
    static size_t s_fs_create_left = 0;
    static U32 s_fs_create_sorted = 0;
    if ((fs_budget_bytes > 0 || mCreateTextureList.size() > 1) &&
        (mCreateTextureList.size() > s_fs_create_left || gFrameCount - s_fs_create_sorted >= 15))
    {
        fs_sort_create_queue(mCreateTextureList);
        s_fs_create_sorted = gFrameCount;
    }
    // </FS:Trish>

    while (!mCreateTextureList.empty())
    {
        // Hold a smart pointer to keep the texture alive throughout processing,
        // even if side effects (e.g. pipeline rebuilds, GL operations) indirectly
        // cause other references to be released. (see: #5426)
        LLPointer<LLViewerFetchedTexture> imagep = mCreateTextureList.front();
        mCreateTextureList.pop();

        if (!imagep)
        {
            continue;
        }

        llassert(imagep->mCreatePending);

        // desired discard may change while an image is being decoded. If the texture in VRAM is sufficient
        // for the current desired discard level, skip the texture creation.  This happens more often than it probably
        // should
        bool redundant_load = imagep->hasGLTexture() && imagep->getDiscardLevel() <= imagep->getDesiredDiscardLevel();

        // <FS:Trish> Skip uploading a texture nothing wants any more
        // Nothing can see or use this texture any more (typically the departed region's, after a
        // teleport): its desired level is "not wanted", and it has no faces, volumes, boost,
        // callbacks or raw-image consumers. Uploading it would spend this frame's creation budget
        // -- which is first come, first served -- on a texture queued for a downscale straight
        // after, ahead of the ones the new view is waiting for. Take the same path as a redundant
        // load: drop the decoded data and clear the pending state. It is fetched again if ever
        // wanted.
        const bool unwanted_load = !redundant_load &&
            imagep->getDesiredDiscardLevel() > MAX_DISCARD_LEVEL &&
            imagep->getBoostLevel() == LLGLTexture::BOOST_NONE &&
            imagep->getTotalNumFaces() == 0 &&
            imagep->getNumVolumes(LLRender::LIGHT_TEX) == 0 &&
            imagep->getNumVolumes(LLRender::SCULPT_TEX) == 0 &&
            !imagep->hasCallbacks() &&
            !imagep->needsToSaveRawImage() &&
            !imagep->forSculpt();

        //if (!redundant_load)
        if (!redundant_load && !unwanted_load)
        // </FS:Trish>
        {
           // <FS:Trish> FSPerfTextureUploadBudgetMB
           if (fs_track_uploads)
           {
               fs_upload_bytes += fs_estimate_upload_bytes(imagep);
           }
           // </FS:Trish>
           imagep->createTexture();
        }

        imagep->postCreateTexture();
        imagep->mCreatePending = false;

        // <FS:Trish> A whole level or more too fine goes at once, one level only under memory pressure
        // (see LLViewerTexture::fsShouldDownscale)
        //if (imagep->hasGLTexture() && imagep->getDiscardLevel() < imagep->getDesiredDiscardLevel() &&
        //   (imagep->getDesiredDiscardLevel() <= MAX_DISCARD_LEVEL))
        if (imagep->hasGLTexture() && (imagep->getDesiredDiscardLevel() <= MAX_DISCARD_LEVEL) &&
            LLViewerTexture::fsShouldDownscale(imagep->getDiscardLevel(), imagep->getDesiredDiscardLevel(), imagep->getGLTexture()))
        // </FS:Trish>
        {
            // NOTE: this may happen if the desired discard reduces while a decode is in progress and does not
            // necessarily indicate a problem, but if log occurrences excede that of dsiplay_stats: FPS,
            // something has probably gone wrong.
            LL_WARNS_ONCE("Texture") << "Texture will be downscaled immediately after loading." << LL_ENDL;
            imagep->scaleDown();
        }

        if (create_timer.getElapsedTimeF32() > max_time)
        {
            break;
        }

        // <FS:Trish> FSPerfTextureUploadBudgetMB: the rest wait for the next frame
        if (fs_budget_bytes > 0 && fs_upload_bytes >= fs_budget_bytes)
        {
            break;
        }
        // </FS:Trish>
    }

    s_fs_create_left = mCreateTextureList.size(); // <FS:Trish/>

    // <FS:Trish> FSPerfTextureUploadBudgetMB / FSPerfTextureUploadPBO
    if (fs_track_uploads)
    {
        fs_record_upload_frame(fs_upload_bytes, create_timer.getElapsedTimeF32(), mCreateTextureList.size(), fs_budget_bytes);
    }
    // </FS:Trish>

    // <FS:Trish> Entries whose texture no longer needs shrinking (its wanted level came back, or it was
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
    // </FS:Trish>

    if (!mDownScaleQueue.empty() && gPipeline.mDownResMap.isComplete())
    {
        LLGLDisable blend(GL_BLEND);
        gGL.setColorMask(true, true);

        // just in case we downres textures, bind downresmap and copy program
        gPipeline.mDownResMap.bindTarget();
        gCopyProgram.bind();
        gPipeline.mScreenTriangleVB->setBuffer();

        // give time to downscaling first -- if mDownScaleQueue is not empty, we're running out of memory and need
        // to free up memory by discarding off screen textures quickly

        // do at least 5 and make sure we don't get too far behind even if it violates
        // the time limit.  If we don't downscale quickly the viewer will hit swap and may
        // freeze.
        // <FS:Trish> FSTextureDownscalesPerFrame: with memory tight, as before (at least this many past
        // the time limit, more with a long create list); with room, at most this many a frame within
        // the time limit, as these are textures shrinking because the scene moved on, not an emergency
        //S32 min_count = (S32)mCreateTextureList.size() / 20 + 5;
        static LLCachedControl<U32> fs_downscales_per_frame(gSavedSettings, "FSTextureDownscalesPerFrame", 8);
        const bool fs_tight = LLViewerTexture::fsUnderDownscalePressure();
        const S32 fs_per_frame = (S32)llclamp((U32)fs_downscales_per_frame, 1U, 1024U);
        S32 min_count = fs_tight ? (S32)mCreateTextureList.size() / 20 + llmax(5, fs_per_frame) : 0;
        S32 fs_left = fs_tight ? S32_MAX : fs_per_frame;
        // </FS:Trish>

        create_timer.reset();
        // <FS:Trish> FSTextureDownscalesPerFrame
        //while (!mDownScaleQueue.empty())
        while (!mDownScaleQueue.empty() && fs_left-- > 0) // <FS:Trish/> FSTextureDownscalesPerFrame
        // </FS:Trish>
        {
            LLViewerFetchedTexture* image = mDownScaleQueue.front();
            llassert(image->mDownScalePending);

            LLImageGL* img = image->getGLTexture();
            // <FS:Trish> FSPerfGPUDrivenPBRBindless: a bindless texture moves to a fresh one to shrink.
            // When none is ready, making one waits for the render thread to work through everything
            // queued (a hitch of tens of milliseconds or more), so the rest wait a frame for the ones
            // just requested instead.
            if (img && img->getHasGLTexture() && !img->fsCanMoveNow())
            {
                break;
            }
            // </FS:Trish>
            // <FS:Trish> FSTextureReleaseFaceless: one back on a face since it was queued is left alone,
            // and what the others free is counted for the log
            //// don't scale down while a new texture is being created, the pending upload would replace the result
            //if (img && img->getHasGLTexture() && !image->needsCreateTexture())
            //{
            //    img->scaleDown(image->getDesiredDiscardLevel());
            //}
            // don't scale down while a new texture is being created, the pending upload would replace the result
            if (img && img->getHasGLTexture() && !image->needsCreateTexture() && !(image->mFSFacelessRelease && image->getTotalNumFaces() > 0))
            {
                const S64 before = img->mTextureMemory.value();
                if (img->scaleDown(image->getDesiredDiscardLevel()) && image->mFSFacelessRelease)
                {
                    FSTextureRelease::noteReleased(before - img->mTextureMemory.value());
                }
            }
            image->mFSFacelessRelease = false;
            // </FS:Trish>

            image->mDownScalePending = false;
            mDownScaleQueue.pop();

            if (create_timer.getElapsedTimeF32() > max_time && --min_count <= 0)
            {
                break;
            }
        }

        gCopyProgram.unbind();
        gPipeline.mDownResMap.flush();
    }

    return create_timer.getElapsedTimeF32();
}

F32 LLViewerTextureList::updateImagesLoadingFastCache(F32 max_time)
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;
    if (gGLManager.mIsDisabled) return 0.0f;
    if(mFastCacheList.empty())
    {
        return 0.f;
    }

    //
    // loading texture raw data from the fast cache directly.
    //

    LLTimer timer;
    image_list_t::iterator enditer = mFastCacheList.begin();
    {
        // Prelock fast cache mutex to avoid waiting multiple times.
        LLMutexTrylock fast_cache_lock(LLAppViewer::getTextureCache()->getFastCacheMutex());
        if (!fast_cache_lock.isLocked())
        {
            // Cache is busy, skip this update cycle to avoid blocking the main thread.
            //
            // Generally fast cache operations are brief and rare in comparison to writing
            // main texture body, but if disk is busy, it can get stuck for multiple
            // seconds, waiting for that long is not practical.
            // But some variant of a timed try lock for 0.1ms or less might be optimal.
            return 0.0f;
        }
        for (image_list_t::iterator iter = mFastCacheList.begin();
            iter != mFastCacheList.end();)
        {
            image_list_t::iterator curiter = iter++;
            enditer = iter;
            LLViewerFetchedTexture* imagep = *curiter;
            imagep->loadFromFastCache();
            // <FS:Ansariel> Fast cache stats
            sNumFastCacheReads++;
            // </FS:Ansariel>
            if (timer.getElapsedTimeF32() > max_time)
                break;
        }
    }
    mFastCacheList.erase(mFastCacheList.begin(), enditer);
    return timer.getElapsedTimeF32();
}

void LLViewerTextureList::forceImmediateUpdate(LLViewerFetchedTexture* imagep)
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;
    if(!imagep || gCubeSnapshot)
    {
        return ;
    }

    imagep->processTextureStats();

    return ;
}

F32 LLViewerTextureList::updateImagesFetchTextures(F32 max_time)
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;

    // <FS:Trish> Ready-request lane: the timer starts here, as the lanes ahead of the sweep share its budget
    LLTimer timer;

    // Collect results the fetcher has finished, every frame, instead of when the sweep below
    // happens to reach each texture. updateFetch() alone is cheap -- it is the decode-priority
    // pass (a pixel area per face) that makes the sweep slow -- and priorities do not need
    // recomputing just to pick up data. Bounded by its own slice of the budget; leftovers carry
    // over to the next frame rather than being dropped.
    {
        LL_PROFILE_ZONE_NAMED_CATEGORY_TEXTURE("vtluift - ready requests");
        FS_RECORD_BLOCK_TIME(FTM_FS_TEX_FETCH_LANES); // <FS:Trish/> FSPerfProfileLogInterval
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
    // </FS:Trish>

    // <FS:Trish> Both extra lanes below only matter while something can change: the camera moved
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
    // </FS:Trish>

    // <FS:Trish> Urgent lane for visible textures
    // Give visible textures a small extra pass while reserving most of the
    // budget for the complete sweep (including offscreen cleanup). This scan
    // is cheap and bounded; it does not recalculate pixel areas for candidates.
    // </FS:Trish>
    // <FS:Trish> Reuse the set instead of allocating it every frame
    std::unordered_set<LLViewerFetchedTexture*>& urgent_updates = mUrgentUpdates;
    urgent_updates.clear();
    // </FS:Trish>
    // <FS:Trish> FSTextureVisibleFirstMax: the textures last seen on screen (listed by
    // updateImageDecodePriority) are re-evaluated every frame ahead of the round-robin, up to this many,
    // within a quarter of the budget. The scan of up to 2048 map entries for 32 visible ones below used to
    // do this and found them only one time in a few; it stays as the fallback with the setting at 0.
    // Textures done here are skipped by the sweep and the refresh lane this frame (urgent_updates).
    static LLCachedControl<U32> fs_visible_first_max(gSavedSettings, "FSTextureVisibleFirstMax", 256);
    const bool fs_visible_first = fs_visible_first_max > 0;
    // <FS:Trish> FSTextureNewlyVisibleFirst: textures of drawables that came into view last frame go first.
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
    // </FS:Trish>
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
    // </FS:Trish>
    // <FS:Trish> Urgent lane: scan a bounded slice of the map for visible textures that can still improve
   const U32 scan_count = llmin((U32)mUUIDMap.size(), 2048U);
    auto urgent_iter = mUUIDMap.upper_bound(mLastUrgentUpdateKey);
    { FS_RECORD_BLOCK_TIME(FTM_FS_TEX_FETCH_LANES); // <FS:Trish/> FSPerfProfileLogInterval
    for (U32 scanned = 0; !fs_visible_first && run_urgent_lane && scanned < scan_count && urgent_updates.size() < 32 && !mUUIDMap.empty(); ++scanned) // <FS:Trish/> FSTextureVisibleFirstMax 0: the old scan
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
    } // <FS:Trish/> FSPerfProfileLogInterval
    // </FS:Trish>

    // <FS:Trish> Fetch priority refresh lane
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
        // <FS:Trish> Walk the set of fetching textures instead of scanning the map for them
        //const U32 refresh_scan_count = llmin((U32)mUUIDMap.size(), FETCH_REFRESH_SCAN_COUNT);
        //auto refresh_iter = mUUIDMap.upper_bound(mLastFetchRefreshKey);
        ////for (U32 scanned = 0; scanned < refresh_scan_count && !mUUIDMap.empty(); ++scanned)
        //for (U32 scanned = 0; fetching && scanned < refresh_scan_count && !mUUIDMap.empty(); ++scanned) // <FS:Trish/> only fetching textures qualify
        const U32 refresh_scan_count = (U32)mFetchingTextures.size();
        auto refresh_iter = mFetchingTextures.upper_bound(mLastFetchRefreshTex);
        for (U32 scanned = 0; fetching && scanned < refresh_scan_count && !mFetchingTextures.empty(); ++scanned)
        // </FS:Trish>
        {
            if (timer.getElapsedTimeF32() >= refresh_deadline)
            {
                break;
            }
            // <FS:Trish> Walk the set of fetching textures instead of scanning the map for them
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
            // </FS:Trish>
            updateImageDecodePriority(imagep);
            if (imagep->isInImageList())
            {
                imagep->updateFetch();
                urgent_updates.insert(imagep.get());
            }
            // Updating can erase map entries. Reacquire the iterator by key.
            // <FS:Trish> Updating can also change the fetching set
            refresh_iter = mFetchingTextures.upper_bound(mLastFetchRefreshTex);
            // </FS:Trish>
        }
    }
    // </FS:Trish>

    typedef std::vector<LLPointer<LLViewerFetchedTexture> > entries_list_t;
    entries_list_t entries;

    // update N textures at beginning of mImageList
    U32 update_count = 0;
    static const S32 MIN_UPDATE_COUNT = gSavedSettings.getS32("TextureFetchUpdateMinCount");       // default: 32

    // NOTE:  a texture may be deleted as a side effect of some of these updates
    // Deletion rules check ref count, so be careful not to hold any LLPointer references to the textures here other than the one in entries.

    //update MIN_UPDATE_COUNT or 5% of other textures, whichever is greater
    update_count = llmax((U32) MIN_UPDATE_COUNT, (U32) mUUIDMap.size()/20);
    // <FS:Trish> FSPerfTextureSweepSeconds: 5% a frame goes round every texture in 20 frames, a third of a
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
    // </FS:Trish>
    // <FS:Trish> FSPerfTextureUpdateSlice: with the camera still for a second, a settled texture
    // (see fs_texture_settled) is looked at on one sweep out of every FSPerfTextureUpdateSlicePasses
    // instead of on every sweep (a sweep goes round in 10 to 20 frames). Everything else keeps the
    // full rate, and so does every texture while the camera moves or turns, during a teleport, and
    // in the faster pass after the texture memory bias rises, which has to reach every texture.
    static LLCachedControl<bool> fs_slice(gSavedSettings, "FSPerfTextureUpdateSlice", false);
    static LLCachedControl<U32> fs_slice_passes(gSavedSettings, "FSPerfTextureUpdateSlicePasses", 4);
    static U32 s_fs_sweep_pass = 0;
    const U32 fs_passes = llclamp((U32)fs_slice_passes, 1U, 16U);
    const bool fs_bias_pass = LLViewerTexture::sDesiredDiscardBias > 1.f &&
                              LLViewerTexture::sBiasTexturesUpdated < (U32)mUUIDMap.size();
    const bool fs_thin = fs_slice && fs_passes > 1 && !fs_bias_pass && !gTeleportDisplay &&
                         gFrameTimeSeconds - last_cam_move_time > 1.f && gFrameTimeSeconds >= last_cam_move_time;
    bool fs_scanned = false;
    LLTextureKey fs_scan_end;
    // </FS:Trish>
    if (LLViewerTexture::sDesiredDiscardBias > 1.f
        && LLViewerTexture::sBiasTexturesUpdated < (U32)mUUIDMap.size())
    {
        // We are over memory target. Bias affects discard rates, so update
        // existing textures agresively to free memory faster.
        update_count = (S32)(update_count * LLViewerTexture::sDesiredDiscardBias);

        // This isn't particularly precise and can overshoot, but it doesn't need
        // to be, just making sure it did a full circle and doesn't get stuck updating
        // at bias = 4 with 4 times the rate permanently.
        LLViewerTexture::sBiasTexturesUpdated += update_count;
    }
    update_count = llmin(update_count, (U32) mUUIDMap.size());

    { // copy entries out of UUID map to avoid iterator invalidation from deletion inside updateImageDecodeProiroty or updateFetch below
        LL_PROFILE_ZONE_NAMED_CATEGORY_TEXTURE("vtluift - copy");

        // copy entries out of UUID map for updating
        entries.reserve(update_count);
        uuid_map_t::iterator iter = mUUIDMap.upper_bound(mLastUpdateKey);
        while (update_count-- > 0)
        {
            if (iter == mUUIDMap.end())
            {
                iter = mUUIDMap.begin();
                ++s_fs_sweep_pass; // <FS:Trish/> FSPerfTextureUpdateSlice
            }

            if (iter->second->getGLTexture())
            {
                // <FS:Trish> FSPerfTextureUpdateSlice: a settled texture only on its own sweep of every fs_passes
                //entries.push_back(iter->second);
                if (!fs_thin || (iter->first.textureId.mData[0] + s_fs_sweep_pass) % fs_passes == 0 ||
                    !fs_texture_settled(iter->second.get()))
                {
                    entries.push_back(iter->second);
                }
                // </FS:Trish>
            }
            // <FS:Trish> FSPerfTextureUpdateSlice
            fs_scan_end = iter->first;
            fs_scanned = true;
            // </FS:Trish>
            ++iter;
        }
    }

    // <FS:Trish> The timer starts at the top of the function, ahead of the extra lanes
    //LLTimer timer;
    // </FS:Trish>
    // <FS:Trish> FSPerfParallelTexturePriority: face pass of the whole sweep on workers
    LL_PROFILE_ZONE_NAMED_CATEGORY_TEXTURE("vtluift - sweep");
    FS_RECORD_BLOCK_TIME(FTM_FS_TEX_SWEEP); // FSPerfProfileLogInterval
    // The loop below stops at max_time and the next sweep resumes at mLastUpdateKey, so entries it
    // won't reach are only wasted work for the face pass, which does all of them up front (under
    // memory pressure update_count grows with the bias, to thousands). When the last sweep ran out
    // of time, take about what it managed.
    static size_t s_fs_last_done = 0;
    static bool s_fs_last_limited = false;
    if (s_fs_last_limited)
    {
        const size_t cap = llmax((size_t)64, s_fs_last_done * 3 / 2);
        if (entries.size() > cap)
        {
            entries.resize(cap);
            fs_scanned = false; // FSPerfTextureUpdateSlice: resume after the last one done, as before
        }
    }
    s_fs_last_limited = false;
    const bool fs_parallel = FSParallelTexture::prepare(entries, urgent_updates);
    size_t fs_index = 0;
    // </FS:Trish>
    for (auto& imagep : entries)
    {
        mLastUpdateKey = LLTextureKey(imagep->getID(), (ETexListType)imagep->getTextureListType());

        // <FS:Trish> FSPerfParallelTexturePriority
        const FSTexturePriorityFaces* fs_pre = fs_parallel ? FSParallelTexture::result(fs_index, imagep.get()) : nullptr;
        ++fs_index;
        // </FS:Trish>
        // <FS:Trish> Textures the lanes above updated this frame are skipped
        //if (imagep->getNumRefs() > 1) // make sure this image hasn't been deleted before attempting to update (may happen as a side effect of some other image updating)
        if (imagep->getNumRefs() > 1 && !urgent_updates.count(imagep.get()))
        // </FS:Trish>
        {
            // <FS:Trish> FSPerfParallelTexturePriority
            //updateImageDecodePriority(imagep);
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
            // </FS:Trish>
            // <FS:Trish> Pruning can remove the image
            //imagep->updateFetch();
            // Pruning can remove the image during the priority update.
            if (imagep->isInImageList())
            {
                imagep->updateFetch();
            }
            // </FS:Trish>
        }

        if (timer.getElapsedTimeF32() > max_time)
        {
            s_fs_last_limited = true; // <FS:Trish/>
            fs_scanned = false; // <FS:Trish/> FSPerfTextureUpdateSlice: resume after the last one done
            break;
        }
    }
    s_fs_last_done = fs_index; // <FS:Trish/>
    // <FS:Trish> FSPerfTextureUpdateSlice: the sweep got through all it scanned, the textures it let
    // pass included, so it resumes after the last of those. Resuming after the last one done would
    // scan a stretch of passed textures again every frame and stall the sweep there.
    if (fs_thin && fs_scanned)
    {
        mLastUpdateKey = fs_scan_end;
    }
    // </FS:Trish>
    FSParallelTexture::finish(); // <FS:Trish/> FSPerfParallelTexturePriority

    return timer.getElapsedTimeF32();
}

void LLViewerTextureList::updateImagesUpdateStats()
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;
    if (mForceResetTextureStats)
    {
        for (image_list_t::iterator iter = mImageList.begin();
             iter != mImageList.end(); )
        {
            LLViewerFetchedTexture* imagep = *iter++;
            imagep->resetTextureStats();
        }
        mForceResetTextureStats = false;
    }
}

void LLViewerTextureList::decodeAllImages(F32 max_time)
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;
    LLTimer timer;

    //loading from fast cache
    max_time -= updateImagesLoadingFastCache(max_time);

    // Update texture stats and priorities
    std::vector<LLPointer<LLViewerFetchedTexture> > image_list;
    for (image_list_t::iterator iter = mImageList.begin();
         iter != mImageList.end(); )
    {
        LLViewerFetchedTexture* imagep = *iter++;
        image_list.push_back(imagep);
        imagep->setInImageList(false) ;
    }

    llassert_always(image_list.size() == mImageList.size()) ;
    mImageList.clear();
    for (std::vector<LLPointer<LLViewerFetchedTexture> >::iterator iter = image_list.begin();
         iter != image_list.end(); ++iter)
    {
        LLViewerFetchedTexture* imagep = *iter;
        imagep->processTextureStats();
        addImageToList(imagep);
    }
    image_list.clear();

    // Update fetch (decode)
    for (image_list_t::iterator iter = mImageList.begin();
         iter != mImageList.end(); )
    {
        LLViewerFetchedTexture* imagep = *iter++;
        imagep->updateFetch();
    }
    std::shared_ptr<LL::WorkQueue> main_queue = LLImageGLThread::sEnabledTextures ? LL::WorkQueue::getInstance("mainloop") : NULL;
    // Run threads
    size_t fetch_pending = 0;
    while (1)
    {
        LLAppViewer::instance()->getTextureCache()->update(1); // unpauses the texture cache thread
        LLAppViewer::instance()->getImageDecodeThread()->update(1); // unpauses the image thread
        fetch_pending = LLAppViewer::instance()->getTextureFetch()->update(1); // unpauses the texture fetch thread

        if (LLImageGLThread::sEnabledTextures)
        {
            main_queue->runFor(std::chrono::milliseconds(1));
            fetch_pending += main_queue->size();
        }

        if (fetch_pending == 0 || timer.getElapsedTimeF32() > max_time)
        {
            break;
        }
    }
    // Update fetch again
    for (image_list_t::iterator iter = mImageList.begin();
         iter != mImageList.end(); )
    {
        LLViewerFetchedTexture* imagep = *iter++;
        imagep->updateFetch();
    }
    max_time -= timer.getElapsedTimeF32();
    max_time = llmax(max_time, .001f);
    F32 create_time = updateImagesCreateTextures(max_time);

    LL_DEBUGS("ViewerImages") << "decodeAllImages() took " << timer.getElapsedTimeF32() << " seconds. "
    << " fetch_pending " << fetch_pending
    << " create_time " << create_time
    << LL_ENDL;
}

bool LLViewerTextureList::createUploadFile(LLPointer<LLImageRaw> raw_image,
                                           const std::string& out_filename,
                                           const S32 max_image_dimentions,
                                           const S32 min_image_dimentions)
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;

    LLImageDataSharedLock lock(raw_image);

    // make a copy, since convertToUploadFile scales raw image
    LLPointer<LLImageRaw> scale_image = new LLImageRaw(
        raw_image->getData(),
        raw_image->getWidth(),
        raw_image->getHeight(),
        raw_image->getComponents());

    LLPointer<LLImageJ2C> compressedImage = LLViewerTextureList::convertToUploadFile(scale_image, max_image_dimentions);
    if (compressedImage.isNull())
    {
        LLImage::setLastError("Couldn't convert the image to jpeg2000.");
        LL_INFOS() << "Couldn't convert to j2c, file : " << out_filename << LL_ENDL;
        return false;
    }
    if (compressedImage->getWidth() < min_image_dimentions || compressedImage->getHeight() < min_image_dimentions)
    {
        std::string reason = llformat("Images below %d x %d pixels are not allowed. Actual size: %d x %dpx",
                                      min_image_dimentions,
                                      min_image_dimentions,
                                      compressedImage->getWidth(),
                                      compressedImage->getHeight());
        compressedImage->setLastError(reason);
        return false;
    }
    if (!compressedImage->save(out_filename))
    {
        compressedImage->setLastError("Couldn't create the jpeg2000 image for upload.");
        LL_INFOS() << "Couldn't create output file : " << out_filename << LL_ENDL;
        return false;
    }
    return true;
}


bool LLViewerTextureList::createUploadFile(const std::string& filename,
                                         const std::string& out_filename,
                                         const U8 codec,
                                         const S32 max_image_dimentions,
                                         const S32 min_image_dimentions,
                                         bool force_square)
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;
    try
    {
    // Load the image
    LLPointer<LLImageFormatted> image = LLImageFormatted::createFromType(codec);
    if (image.isNull())
    {
        LL_WARNS() << "Couldn't open the image to be uploaded." << LL_ENDL;
        return false;
    }
    if (!image->load(filename))
    {
        image->setLastError("Couldn't load the image to be uploaded.");
        return false;
    }

    // calcDataSizeJ2C assumes maximum size is 2048 and for bigger images can
    // assign discard to bring imige to needed size, but upload does the scaling
    // as needed, so just reset discard.
    // Assume file is full and has 'discard' 0 data.
    // Todo: probably a better idea to have some setMaxDimentions in J2C
    // called when loading from a local file
    image->setDiscardLevel(0);

    // Decompress or expand it in a raw image structure
    LLPointer<LLImageRaw> raw_image = new LLImageRaw;
    if (!image->decode(raw_image, 0.0f))
    {
        image->setLastError("Couldn't decode the image to be uploaded.");
        return false;
    }
    // Check the image constraints
    if ((image->getComponents() != 3) && (image->getComponents() != 4))
    {
        image->setLastError("Image files with less than 3 or more than 4 components are not supported.");
        return false;
    }
    if (image->getWidth() < min_image_dimentions || image->getHeight() < min_image_dimentions)
    {
        std::string reason = llformat("Images below %d x %d pixels are not allowed. Actual size: %d x %dpx",
            min_image_dimentions,
            min_image_dimentions,
            image->getWidth(),
            image->getHeight());
        image->setLastError(reason);
        return false;
    }
    // Convert to j2c (JPEG2000) and save the file locally
    LLPointer<LLImageJ2C> compressedImage = convertToUploadFile(raw_image, max_image_dimentions, force_square);
    if (compressedImage.isNull())
    {
        image->setLastError("Couldn't convert the image to jpeg2000.");
        LL_INFOS() << "Couldn't convert to j2c, file : " << filename << LL_ENDL;
        return false;
    }
    if (!compressedImage->save(out_filename))
    {
        image->setLastError("Couldn't create the jpeg2000 image for upload.");
        LL_INFOS() << "Couldn't create output file : " << out_filename << LL_ENDL;
        return false;
    }
    // Test to see if the encode and save worked
    LLPointer<LLImageJ2C> integrity_test = new LLImageJ2C;
    if (!integrity_test->loadAndValidate( out_filename ))
    {
        image->setLastError("The created jpeg2000 image is corrupt.");
        LL_INFOS() << "Image file : " << out_filename << " is corrupt" << LL_ENDL;
        return false;
    }
    }
    catch (...)
    {
        LOG_UNHANDLED_EXCEPTION("");
        return false;
    }
    return true;
}

// <FS:Trish> The upload encode settings, readable from any thread (see fsInitUploadEncodeSettings)
namespace
{
    std::atomic<bool> sFSUploadLossless{ false };       // LosslessJ2CUpload
    std::atomic<bool> sFSUploadAdvanced{ false };       // Jpeg2000AdvancedCompression
    std::atomic<S32>  sFSUploadBlockSize{ 64 };         // Jpeg2000BlocksSize
    std::atomic<S32>  sFSUploadPrecinctSize{ 256 };     // Jpeg2000PrecinctsSize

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
// </FS:Trish>

// note: modifies the argument raw_image!!!!
LLPointer<LLImageJ2C> LLViewerTextureList::convertToUploadFile(LLPointer<LLImageRaw> raw_image, const S32 max_image_dimentions, bool force_square, bool force_lossless)
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;
    LLImageDataLock lock(raw_image);

    if (force_square)
    {
        S32 biggest_side = llmax(raw_image->getWidth(), raw_image->getHeight());
        S32 square_size = raw_image->biasedDimToPowerOfTwo(biggest_side, max_image_dimentions);

        raw_image->scale(square_size, square_size);
    }
    else
    {
        raw_image->biasedScaleToPowerOfTwo(max_image_dimentions);
    }
    LLPointer<LLImageJ2C> compressedImage = new LLImageJ2C();

    // <FS:Trish> The setting's copy (fsInitUploadEncodeSettings): gSavedSettings is not for worker threads
    //if (force_lossless ||
    //    (gSavedSettings.getBOOL("LosslessJ2CUpload") &&
    if (force_lossless ||
        (sFSUploadLossless.load() && // <FS:Trish/> was gSavedSettings, not on worker threads
    // </FS:Trish>
            (raw_image->getWidth() * raw_image->getHeight() <= LL_IMAGE_REZ_LOSSLESS_CUTOFF * LL_IMAGE_REZ_LOSSLESS_CUTOFF)))
    {
        compressedImage->setReversible(true);
    }


    // <FS:Trish> Copies of the settings, see fsInitUploadEncodeSettings
    //if (gSavedSettings.getBOOL("Jpeg2000AdvancedCompression"))
    if (sFSUploadAdvanced.load())
    {
        // This test option will create jpeg2000 images with precincts for each level, RPCL ordering
        // and PLT markers. The block size is also optionally modifiable.
        // Note: the images hence created are compatible with older versions of the viewer.
        // Read the blocks and precincts size settings
        //S32 block_size = gSavedSettings.getS32("Jpeg2000BlocksSize");
        //S32 precinct_size = gSavedSettings.getS32("Jpeg2000PrecinctsSize");
        S32 block_size = sFSUploadBlockSize.load();
        S32 precinct_size = sFSUploadPrecinctSize.load();
        // </FS:Trish>
        LL_INFOS() << "Advanced JPEG2000 Compression: precinct = " << precinct_size << ", block = " << block_size << LL_ENDL;
        compressedImage->initEncode(*raw_image, block_size, precinct_size, 0);
    }

    if (!compressedImage->encode(raw_image, 0.0f))
    {
        LL_INFOS() << "convertToUploadFile : encode returns with error!!" << LL_ENDL;
        // Clear up the pointer so we don't leak that one
        compressedImage = NULL;
    }

    return compressedImage;
}

///////////////////////////////////////////////////////////////////////////////

// <FS:Ansariel> OpenSim compatibility
// static
void LLViewerTextureList::receiveImageHeader(LLMessageSystem *msg, void **user_data)
{
    static LLCachedControl<bool> log_texture_traffic(gSavedSettings,"LogTextureNetworkTraffic", false) ;

    LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;

    // Receive image header, copy into image object and decompresses
    // if this is a one-packet image.

    LLUUID id;

    char ip_string[256];
    u32_to_ip_string(msg->getSenderIP(),ip_string);

    U32Bytes received_size ;
    if (msg->getReceiveCompressedSize())
    {
        received_size = (U32Bytes)msg->getReceiveCompressedSize() ;
    }
    else
    {
        received_size = (U32Bytes)msg->getReceiveSize() ;
    }
    add(LLStatViewer::TEXTURE_NETWORK_DATA_RECEIVED, received_size);
    add(LLStatViewer::TEXTURE_PACKETS, 1);

    U8 codec;
    U16 packets;
    U32 totalbytes;
    msg->getUUIDFast(_PREHASH_ImageID, _PREHASH_ID, id);
    msg->getU8Fast(_PREHASH_ImageID, _PREHASH_Codec, codec);
    msg->getU16Fast(_PREHASH_ImageID, _PREHASH_Packets, packets);
    msg->getU32Fast(_PREHASH_ImageID, _PREHASH_Size, totalbytes);

    S32 data_size = msg->getSizeFast(_PREHASH_ImageData, _PREHASH_Data);
    if (!data_size)
    {
        return;
    }
    if (data_size < 0)
    {
        // msg->getSizeFast() is probably trying to tell us there
        // was an error.
        LL_ERRS() << "image header chunk size was negative: "
        << data_size << LL_ENDL;
        return;
    }

    // this buffer gets saved off in the packet list
    U8 *data = new U8[data_size];
    msg->getBinaryDataFast(_PREHASH_ImageData, _PREHASH_Data, data, data_size);

    LLViewerFetchedTexture *image = LLViewerTextureManager::getFetchedTexture(id, FTT_DEFAULT, true, LLGLTexture::BOOST_NONE, LLViewerTexture::LOD_TEXTURE);
    if (!image)
    {
        delete [] data;
        return;
    }
    if(log_texture_traffic)
    {
        gTotalTextureBytesPerBoostLevel[image->getBoostLevel()] += received_size ;
    }

    //image->getLastPacketTimer()->reset();
    bool res = LLAppViewer::getTextureFetch()->receiveImageHeader(msg->getSender(), id, codec, packets, totalbytes, data_size, data);
    if (!res)
    {
        delete[] data;
    }
}

// static
void LLViewerTextureList::receiveImagePacket(LLMessageSystem *msg, void **user_data)
{
    static LLCachedControl<bool> log_texture_traffic(gSavedSettings,"LogTextureNetworkTraffic", false) ;

    LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;

    // Receives image packet, copy into image object,
    // checks if all packets received, decompresses if so.

    LLUUID id;
    U16 packet_num;

    char ip_string[256];
    u32_to_ip_string(msg->getSenderIP(),ip_string);

    U32Bytes received_size ;
    if (msg->getReceiveCompressedSize())
    {
        received_size = (U32Bytes)msg->getReceiveCompressedSize() ;
    }
    else
    {
        received_size = (U32Bytes)msg->getReceiveSize() ;
    }

    add(LLStatViewer::TEXTURE_NETWORK_DATA_RECEIVED, F64Bytes(received_size));
    add(LLStatViewer::TEXTURE_PACKETS, 1);

    //llprintline("Start decode, image header...");
    msg->getUUIDFast(_PREHASH_ImageID, _PREHASH_ID, id);
    msg->getU16Fast(_PREHASH_ImageID, _PREHASH_Packet, packet_num);
    S32 data_size = msg->getSizeFast(_PREHASH_ImageData, _PREHASH_Data);

    if (!data_size)
    {
        return;
    }
    if (data_size < 0)
    {
        // msg->getSizeFast() is probably trying to tell us there
        // was an error.
        LL_ERRS() << "image data chunk size was negative: "
        << data_size << LL_ENDL;
        return;
    }
    if (data_size > MTUBYTES)
    {
        LL_ERRS() << "image data chunk too large: " << data_size << " bytes" << LL_ENDL;
        return;
    }
    U8 *data = new U8[data_size];
    msg->getBinaryDataFast(_PREHASH_ImageData, _PREHASH_Data, data, data_size);

    LLViewerFetchedTexture *image = LLViewerTextureManager::getFetchedTexture(id, FTT_DEFAULT, true, LLGLTexture::BOOST_NONE, LLViewerTexture::LOD_TEXTURE);
    if (!image)
    {
        delete [] data;
        return;
    }
    if(log_texture_traffic)
    {
        gTotalTextureBytesPerBoostLevel[image->getBoostLevel()] += received_size ;
    }

    //image->getLastPacketTimer()->reset();
    bool res = LLAppViewer::getTextureFetch()->receiveImagePacket(msg->getSender(), id, packet_num, data_size, data);
    if (!res)
    {
        delete[] data;
    }
}
// </FS:Ansariel>

// We've been that the asset server does not contain the requested image id.
// static
void LLViewerTextureList::processImageNotInDatabase(LLMessageSystem *msg,void **user_data)
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;
    LLUUID image_id;
    msg->getUUIDFast(_PREHASH_ImageID, _PREHASH_ID, image_id);

    LLViewerFetchedTexture* image = gTextureList.findImage( image_id, TEX_LIST_STANDARD);
    if( image )
    {
        LL_WARNS() << "Image not in db" << LL_ENDL;
        image->setIsMissingAsset();
    }

    image = gTextureList.findImage(image_id, TEX_LIST_SCALE);
    if (image)
    {
        LL_WARNS() << "Icon not in db" << LL_ENDL;
        image->setIsMissingAsset();
    }
}


///////////////////////////////////////////////////////////////////////////////

// explicitly cleanup resources, as this is a singleton class with process
// lifetime so ability to perform std::map operations in destructor is not
// guaranteed.
void LLUIImageList::cleanUp()
{
    LLUIImage::cleanupClass();
    mUIImages.clear();
    mUITextureList.clear() ;
}

LLUIImagePtr LLUIImageList::getUIImageByID(const LLUUID& image_id, S32 priority)
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;
    // use id as image name
    std::string image_name = image_id.asString();

    // look for existing image
    uuid_ui_image_map_t::iterator found_it = mUIImages.find(image_name);
    if (found_it != mUIImages.end())
    {
        return found_it->second;
    }

    const bool use_mips = false;
    const LLRect scale_rect = LLRect::null;
    const LLRect clip_rect = LLRect::null;
    return loadUIImageByID(image_id, use_mips, scale_rect, clip_rect, (LLViewerTexture::EBoostLevel)priority);
}

LLUIImagePtr LLUIImageList::getUIImage(const std::string& image_name, S32 priority)
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;
    // look for existing image
    uuid_ui_image_map_t::iterator found_it = mUIImages.find(image_name);
    if (found_it != mUIImages.end())
    {
        return found_it->second;
    }

    const bool use_mips = false;
    const LLRect scale_rect = LLRect::null;
    const LLRect clip_rect = LLRect::null;
    return loadUIImageByName(image_name, image_name, use_mips, scale_rect, clip_rect, (LLViewerTexture::EBoostLevel)priority);
}

LLUIImagePtr LLUIImageList::loadUIImageByName(const std::string& name, const std::string& filename,
                                              bool use_mips, const LLRect& scale_rect, const LLRect& clip_rect, LLViewerTexture::EBoostLevel boost_priority,
                                              LLUIImage::EScaleStyle scale_style)
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;
    if (boost_priority == LLGLTexture::BOOST_NONE)
    {
        boost_priority = LLGLTexture::BOOST_UI;
    }
    // <FS:Trish> SoapStorm 2e60c08485
    //LLViewerFetchedTexture* imagep = LLViewerTextureManager::getFetchedTextureFromFile(filename, FTT_LOCAL_FILE, MIPMAP_NO, boost_priority);
    // <SS> Honour textures.xml use_mips. Art drawn well below its size needs mipmaps, or
    // minifying it samples texels unevenly and it comes out jagged and thin.
    LLViewerFetchedTexture* imagep = LLViewerTextureManager::getFetchedTextureFromFile(filename, FTT_LOCAL_FILE,
        use_mips ? MIPMAP_YES : MIPMAP_NO, boost_priority);
    // </FS:Trish>
    return loadUIImage(imagep, name, use_mips, scale_rect, clip_rect, scale_style);
}

LLUIImagePtr LLUIImageList::loadUIImageByID(const LLUUID& id,
                                            bool use_mips, const LLRect& scale_rect, const LLRect& clip_rect, LLViewerTexture::EBoostLevel boost_priority,
                                            LLUIImage::EScaleStyle scale_style)
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;
    if (boost_priority == LLGLTexture::BOOST_NONE)
    {
        boost_priority = LLGLTexture::BOOST_UI;
    }
    LLViewerFetchedTexture* imagep = LLViewerTextureManager::getFetchedTexture(id, FTT_DEFAULT, MIPMAP_NO, boost_priority);
    return loadUIImage(imagep, id.asString(), use_mips, scale_rect, clip_rect, scale_style);
}

LLUIImagePtr LLUIImageList::loadUIImage(LLViewerFetchedTexture* imagep, const std::string& name, bool use_mips, const LLRect& scale_rect, const LLRect& clip_rect,
                                        LLUIImage::EScaleStyle scale_style)
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;
    if (!imagep) return NULL;

    imagep->setAddressMode(LLTexUnit::TAM_CLAMP);

    //don't compress UI images
    imagep->getGLTexture()->setAllowCompression(false);

    LLUIImagePtr new_imagep = new LLUIImage(name, imagep);
    new_imagep->setScaleStyle(scale_style);

    if (imagep->getBoostLevel() != LLGLTexture::BOOST_ICON
        && imagep->getBoostLevel() != LLGLTexture::BOOST_THUMBNAIL
        && imagep->getBoostLevel() != LLGLTexture::BOOST_PREVIEW)
    {
        // Don't add downloadable content into this list
        // all UI images are non-deletable and list does not support deletion
        imagep->setNoDelete();
        mUIImages.insert(std::make_pair(name, new_imagep));
        mUITextureList.push_back(imagep);
    }

    //Note:
    //Some other textures such as ICON also through this flow to be fetched.
    //But only UI textures need to set this callback.
    if(imagep->getBoostLevel() == LLGLTexture::BOOST_UI)
    {
        LLUIImageLoadData* datap = new LLUIImageLoadData;
        datap->mImageName = name;
        datap->mImageScaleRegion = scale_rect;
        datap->mImageClipRegion = clip_rect;

        imagep->setLoadedCallback(onUIImageLoaded, 0, false, false, datap, NULL);
    }
    return new_imagep;
}

LLUIImagePtr LLUIImageList::preloadUIImage(const std::string& name, const std::string& filename, bool use_mips, const LLRect& scale_rect, const LLRect& clip_rect, LLUIImage::EScaleStyle scale_style)
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;
    // look for existing image
    uuid_ui_image_map_t::iterator found_it = mUIImages.find(name);
    if (found_it != mUIImages.end())
    {
        // image already loaded!
        LL_ERRS() << "UI Image " << name << " already loaded." << LL_ENDL;
    }

    return loadUIImageByName(name, filename, use_mips, scale_rect, clip_rect, LLGLTexture::BOOST_UI, scale_style);
}

//static
void LLUIImageList::onUIImageLoaded( bool success, LLViewerFetchedTexture *src_vi, LLImageRaw* src, LLImageRaw* src_aux, S32 discard_level, bool final, void* user_data )
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;
    if(!success || !user_data)
    {
        return;
    }

    LLUIImageLoadData* image_datap = (LLUIImageLoadData*)user_data;
    std::string ui_image_name = image_datap->mImageName;
    LLRect scale_rect = image_datap->mImageScaleRegion;
    LLRect clip_rect = image_datap->mImageClipRegion;
    if (final)
    {
        delete image_datap;
    }

    LLUIImageList* instance = getInstance();

    uuid_ui_image_map_t::iterator found_it = instance->mUIImages.find(ui_image_name);
    if (found_it != instance->mUIImages.end())
    {
        LLUIImagePtr imagep = found_it->second;

        // for images grabbed from local files, apply clipping rectangle to restore original dimensions
        // from power-of-2 gl image
        if (success && imagep.notNull() && src_vi && (src_vi->getUrl().compare(0, 7, "file://")==0))
        {
            F32 full_width = (F32)src_vi->getFullWidth();
            F32 full_height = (F32)src_vi->getFullHeight();
            F32 clip_x = (F32)src_vi->getOriginalWidth() / full_width;
            F32 clip_y = (F32)src_vi->getOriginalHeight() / full_height;
            if (clip_rect != LLRect::null)
            {
                imagep->setClipRegion(LLRectf(llclamp((F32)clip_rect.mLeft / full_width, 0.f, 1.f),
                                            llclamp((F32)clip_rect.mTop / full_height, 0.f, 1.f),
                                            llclamp((F32)clip_rect.mRight / full_width, 0.f, 1.f),
                                            llclamp((F32)clip_rect.mBottom / full_height, 0.f, 1.f)));
            }
            else
            {
                imagep->setClipRegion(LLRectf(0.f, clip_y, clip_x, 0.f));
            }
            if (scale_rect != LLRect::null)
            {
                imagep->setScaleRegion(
                    LLRectf(llclamp((F32)scale_rect.mLeft / (F32)imagep->getWidth(), 0.f, 1.f),
                        llclamp((F32)scale_rect.mTop / (F32)imagep->getHeight(), 0.f, 1.f),
                        llclamp((F32)scale_rect.mRight / (F32)imagep->getWidth(), 0.f, 1.f),
                        llclamp((F32)scale_rect.mBottom / (F32)imagep->getHeight(), 0.f, 1.f)));
            }

            imagep->onImageLoaded();
        }
    }
}

namespace LLInitParam
{
    template<>
    struct TypeValues<LLUIImage::EScaleStyle> : public TypeValuesHelper<LLUIImage::EScaleStyle>
    {
        static void declareValues()
        {
            declare("scale_inner",  LLUIImage::SCALE_INNER);
            declare("scale_outer",  LLUIImage::SCALE_OUTER);
        }
    };

    // <ID:MaterialTheme>
    template<>
    struct TypeValues<LLUIImage::ETintRole> : public TypeValuesHelper<LLUIImage::ETintRole>
    {
        static void declareValues()
        {
            declare("none",  LLUIImage::TINT_ROLE_NONE);
            declare("glyph", LLUIImage::TINT_ROLE_GLYPH);
            declare("art",   LLUIImage::TINT_ROLE_ART);
        }
    };
    // </ID:MaterialTheme>
}

struct UIImageDeclaration : public LLInitParam::Block<UIImageDeclaration>
{
    Mandatory<std::string>      name;
    Optional<std::string>       file_name;
    Optional<bool>              preload;
    Optional<LLRect>            scale;
    Optional<LLRect>            clip;
    Optional<bool>              use_mips;
    Optional<LLUIImage::EScaleStyle> scale_type;
    Optional<LLUIImage::ETintRole> tint_role; // <ID:MaterialTheme/>

    UIImageDeclaration()
    :   name("name"),
        file_name("file_name"),
        preload("preload", false),
        scale("scale"),
        clip("clip"),
        use_mips("use_mips", false),
        scale_type("scale_type", LLUIImage::SCALE_INNER),
        tint_role("tint_role", LLUIImage::TINT_ROLE_NONE) // <ID:MaterialTheme/>
    {}
};

struct UIImageDeclarations : public LLInitParam::Block<UIImageDeclarations>
{
    Mandatory<S32>  version;
    Multiple<UIImageDeclaration> textures;

    UIImageDeclarations()
    :   version("version"),
        textures("texture")
    {}
};

bool LLUIImageList::initFromFile()
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;
    // Look for textures.xml in all the right places. Pass
    // constraint=LLDir::ALL_SKINS because we want to overlay textures.xml
    // from all the skins directories.
    std::vector<std::string> textures_paths =
        gDirUtilp->findSkinnedFilenames(LLDir::TEXTURES, "textures.xml", LLDir::ALL_SKINS);
    std::vector<std::string>::const_iterator pi(textures_paths.begin()), pend(textures_paths.end());
    if (pi == pend)
    {
        LL_WARNS() << "No textures.xml found in skins directories" << LL_ENDL;
        return false;
    }

    // The first (most generic) file gets special validations
    LLXMLNodePtr root;
    if (!LLXMLNode::parseFile(*pi, root, NULL))
    {
        LL_WARNS() << "Unable to parse UI image list file " << *pi << LL_ENDL;
        return false;
    }
    if (!root->hasAttribute("version"))
    {
        LL_WARNS() << "No valid version number in UI image list file " << *pi << LL_ENDL;
        return false;
    }

    UIImageDeclarations images;
    LLXUIParser parser;
    parser.readXUI(root, images, *pi);

    // add components defined in the rest of the skin paths
    while (++pi != pend)
    {
        LLXMLNodePtr update_root;
        if (LLXMLNode::parseFile(*pi, update_root, NULL))
        {
            parser.readXUI(update_root, images, *pi);
        }
    }

    if (!images.validateBlock()) return false;

    std::map<std::string, UIImageDeclaration> merged_declarations;
    for (LLInitParam::ParamIterator<UIImageDeclaration>::const_iterator image_it = images.textures.begin();
        image_it != images.textures.end();
        ++image_it)
    {
        merged_declarations[image_it->name].overwriteFrom(*image_it);
    }

    enum e_decode_pass
    {
        PASS_DECODE_NOW,
        PASS_DECODE_LATER,
        NUM_PASSES
    };

    for (S32 cur_pass = PASS_DECODE_NOW; cur_pass < NUM_PASSES; cur_pass++)
    {
        for (std::map<std::string, UIImageDeclaration>::const_iterator image_it = merged_declarations.begin();
            image_it != merged_declarations.end();
            ++image_it)
        {
            const UIImageDeclaration& image = image_it->second;
            std::string file_name = image.file_name.isProvided() ? image.file_name() : image.name();

            // load high priority textures on first pass (to kick off decode)
            enum e_decode_pass decode_pass = image.preload ? PASS_DECODE_NOW : PASS_DECODE_LATER;
            if (decode_pass != cur_pass)
            {
                continue;
            }
            // <ID:MaterialTheme>
            LLUIImagePtr ui_image = preloadUIImage(image.name, file_name, image.use_mips, image.scale, image.clip, image.scale_type);
            if (ui_image)
            {
                ui_image->setTintRole(image.tint_role);
            }
            // </ID:MaterialTheme>
        }

        // <FS:PP> Speed optimisation
        // if (!gSavedSettings.getBOOL("NoPreload"))
        static LLCachedControl<bool> no_preload(gSavedSettings, "NoPreload");
        if (!no_preload())
        // </FS:PP>
        {
            if (cur_pass == PASS_DECODE_NOW)
            {
                // init fetching and decoding of preloaded images
                gTextureList.decodeAllImages(9.f);
            }
            else
            {
                // decodeAllImages needs two passes to refresh stats and priorities on second pass
                gTextureList.decodeAllImages(1.f);
            }
        }
    }
    return true;
}

// <FS:Trish> FSTextureBias: what the tracked video memory is made of. With the bias at its cap and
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
// </FS:Trish>
