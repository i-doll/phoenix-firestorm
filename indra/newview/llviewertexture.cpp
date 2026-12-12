
/**
 * @file llviewertexture.cpp
 * @brief Object which handles a received image (and associated texture(s))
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

#include "llviewertexture.h"
#include "fsdecodedtexturecache.h" // <FS:Trish/>

// Library includes
#include "llmath.h"
#include <deque> // <FS:Trish/>
#include "llcallbacklist.h" // <FS:Trish/> asynchronous readbacks
#include "llerror.h"
#include "llgl.h"
#include "llglheaders.h"
#include "llhost.h"
#include "llimage.h"
#include "llimagebmp.h"
#include "llimagej2c.h"
#include "llimagetga.h"
#include "llstl.h"
#include "message.h"
#include "lltimer.h"
#include "v4coloru.h"
#include "llnotificationsutil.h"

// viewer includes
#include "llimagegl.h"
#include "lldrawpool.h"
#include "lltexturefetch.h"
#include "llviewertexturelist.h"
#include "llviewercontrol.h"
#include "pipeline.h"
#include "llappviewer.h"
#include "llagent.h" // <FS:Trish/> teleport aware bias hold
#include "llstartup.h" // <FS:Trish/> the login counts as a teleport for the bias hold
#include "llimageworker.h" // <FS:Trish/> FSPerfTextureUploadFullRoomMB: decodes in flight
#include "llagentcamera.h" // <FS:Trish/> camera mode changes logged with the video memory state
#include "fsdiskthread.h" // <FS:Trish/> FSPerfDiskThread
#include "fsrender/budget/fslighterwhilemoving.h" // <FS:Trish/> FSRenderMovingTextureBiasHold
#include "fsrender/textures/fstexturerelease.h" // <FS:Trish/> FSTextureReleaseFaceless
#include <atomic> // <FS:Trish/>
#include <thread> // <FS:Trish/>
#include "fsrender/gpudriven/fsgddarena.h" // <FS:Trish/> fsVertexMemoryTick
#include "fsrender/budget/fsvrampaging.h" // <FS:Trish/> FSVRAMPagingRecovery
#include "llface.h"
#include "llviewercamera.h"
#include "lltextureentry.h"
#include "lltexturemanagerbridge.h"
#include "llmediaentry.h"
#include "llvovolume.h"
#include "llviewermedia.h"
#include "lltexturecache.h"
#include "llviewerwindow.h"
#include "llwindow.h"
#include "fsassetblacklist.h" // <FS:Trish/> Vulkanstorm 507dfde3de: a blacklisted texture is missing at once
#include "llhttpconstants.h" // <FS:Trish/> Vulkanstorm 507dfde3de: HTTP_NOT_FOUND
///////////////////////////////////////////////////////////////////////////////

// statics
LLPointer<LLViewerTexture>        LLViewerTexture::sNullImagep = nullptr;
LLPointer<LLViewerTexture>        LLViewerTexture::sBlackImagep = nullptr;
LLPointer<LLViewerTexture>        LLViewerTexture::sCheckerBoardImagep = nullptr;
LLPointer<LLViewerTexture>        LLViewerTexture::sNeutralORMImagep = nullptr; // <FS:Trish/> LL #5701
LLPointer<LLViewerFetchedTexture> LLViewerFetchedTexture::sMissingAssetImagep = nullptr;
LLPointer<LLViewerFetchedTexture> LLViewerFetchedTexture::sWhiteImagep = nullptr;
LLPointer<LLViewerFetchedTexture> LLViewerFetchedTexture::sDefaultParticleImagep = nullptr;
LLPointer<LLViewerFetchedTexture> LLViewerFetchedTexture::sDefaultImagep = nullptr;
LLPointer<LLViewerFetchedTexture> LLViewerFetchedTexture::sSmokeImagep = nullptr;
LLPointer<LLViewerFetchedTexture> LLViewerFetchedTexture::sFlatNormalImagep = nullptr;
LLPointer<LLViewerFetchedTexture> LLViewerFetchedTexture::sDefaultIrradiancePBRp;
// [SL:KB] - Patch: Render-TextureToggle (Catznip-4.0)
LLPointer<LLViewerFetchedTexture> LLViewerFetchedTexture::sDefaultDiffuseImagep = nullptr;
// [/SL:KB]
LLViewerMediaTexture::media_map_t LLViewerMediaTexture::sMediaMap;
LLTexturePipelineTester* LLViewerTextureManager::sTesterp = nullptr;
F32 LLViewerFetchedTexture::sMaxVirtualSize = 8192.f*8192.f;

const std::string sTesterName("TextureTester");

S32 LLViewerTexture::sImageCount = 0;
S32 LLViewerTexture::sRawCount = 0;
S32 LLViewerTexture::sAuxCount = 0;
LLFrameTimer LLViewerTexture::sEvaluationTimer;
F32 LLViewerTexture::sDesiredDiscardBias = 0.f;

// <FS:Trish> See the declaration
namespace
{
    constexpr F32 FS_DOWNSCALE_MIN_BIAS = 1.15f;     // below: VRAM is at most in the soft zone
    constexpr F32 FS_DOWNSCALE_RECENT_BIAS = 2.f;    // from here, recently drawn textures go too
}

//static
bool LLViewerTexture::fsUnderDownscalePressure()
{
    // The bias can be held up for a while after memory ran out; shrinking textures then only
    // makes them load again, so it also takes memory being tight now
    return sFSVRAMTight && sDesiredDiscardBias > FS_DOWNSCALE_MIN_BIAS;
}

//static
bool LLViewerTexture::fsMayDownscale(const LLImageGL* gl)
{
    if (!fsUnderDownscalePressure())
    {
        return false;
    }
    return sDesiredDiscardBias >= FS_DOWNSCALE_RECENT_BIAS || !gl || !gl->getBoundRecently();
}

//static
bool LLViewerTexture::fsShouldDownscale(S32 current_discard, S32 desired_discard, const LLImageGL* gl)
{
    if (current_discard < 0 || current_discard >= desired_discard)
    {
        return false;
    }
    // A whole level or more too fine: at once, whatever the pressure (one level of hysteresis, as the
    // Alchemy viewer has, on top of the drop deadband in processTextureStats). At the cap and over
    // target 9.2 GB of unboosted textures sat at full size because nothing shrank below bias 1.15.
    if (current_discard < desired_discard - 1)
    {
        return sDesiredDiscardBias >= FS_DOWNSCALE_RECENT_BIAS || !gl || !gl->getBoundRecently();
    }
    // One level too fine: only while memory is tight
    return fsMayDownscale(gl);
}
// </FS:Trish>
S32 LLViewerTexture::sSnapshotDiscardBoost = 0; // <FS:Trish/>
U32 LLViewerTexture::sBiasTexturesUpdated = 0;
// <FS:Trish>
F32 LLViewerTexture::sVRAMUsedMegabytes = 0.f;
F32 LLViewerTexture::sVRAMTargetMegabytes = 0.f;
bool LLViewerTexture::sSystemMemoryLow = false;
bool LLViewerTexture::sFSVRAMTight = false;
bool LLViewerTexture::sFSBiasAtCap = false;
bool LLViewerTexture::sFSHoldSharpening = false;
S32 LLViewerTexture::sVRAMLiveFreeMegabytes = -1;
S32 LLViewerTexture::sVRAMSource = LLViewerTexture::VRAM_SOURCE_ESTIMATE; // FSTextureUseDXGIVRAM
S32 LLViewerTexture::sVRAMLiveUsedMegabytes = -1;
S32 LLViewerTexture::sVRAMLiveBudgetMegabytes = -1;
F32 LLViewerTexture::sFSTexturePressure = 0.f; // FSObjectRetentionFollowsTextureBudget
F32 LLViewerTexture::sFSInflowScale = 1.f;          // texture console
F32 LLViewerTexture::sFSBiasHoldSecondsLeft = 0.f;

//static
const char* LLViewerTexture::vramSourceName()
{
    switch (sVRAMSource)
    {
    case VRAM_SOURCE_DXGI:   return "DXGI";
    case VRAM_SOURCE_DRIVER: return "driver";
    default:                 return "estimate";
    }
}
// </FS:Trish>

S32 LLViewerTexture::sMaxSculptRez = 128; //max sculpt image size
constexpr S32 MAX_CACHED_RAW_IMAGE_AREA = 64 * 64;
const S32 MAX_CACHED_RAW_SCULPT_IMAGE_AREA = LLViewerTexture::sMaxSculptRez * LLViewerTexture::sMaxSculptRez;
constexpr S32 MAX_CACHED_RAW_TERRAIN_IMAGE_AREA = 128 * 128;
constexpr S32 DEFAULT_ICON_DIMENSIONS = 32;
constexpr S32 DEFAULT_THUMBNAIL_DIMENSIONS = 256;
U32 LLViewerTexture::sMinLargeImageSize = 65536; //256 * 256.
U32 LLViewerTexture::sMaxSmallImageSize = MAX_CACHED_RAW_IMAGE_AREA;
bool LLViewerTexture::sFreezeImageUpdates = false;
F32 LLViewerTexture::sCurrentTime = 0.0f;

constexpr F32 MEMORY_CHECK_WAIT_TIME = 1.0f;
//constexpr F32 MIN_VRAM_BUDGET = 768.f; // <FS:Ansariel> Expose max texture VRAM setting
F32 LLViewerTexture::sFreeVRAMMegabytes = MIN_VRAM_BUDGET;
F32 LLViewerTexture::sTargetVRAMMegabytes = (F32)gGLManager.mVRAM; // <FS:Ansariel> Better texture memory diagnostics

LLViewerTexture::EDebugTexels LLViewerTexture::sDebugTexelsMode = LLViewerTexture::DEBUG_TEXELS_OFF;

const F64 log_2 = log(2.0);

LLUUID LLViewerTexture::sInvisiprimTexture1 = LLUUID::null;
LLUUID LLViewerTexture::sInvisiprimTexture2 = LLUUID::null;
#define TEX_INVISIPRIM1 "e97cf410-8e61-7005-ec06-629eba4cd1fb"
#define TEX_INVISIPRIM2 "38b86f85-2575-52a9-a531-23108d8da837"


//----------------------------------------------------------------------------------------------
//namespace: LLViewerTextureAccess
//----------------------------------------------------------------------------------------------

LLLoadedCallbackEntry::LLLoadedCallbackEntry(loaded_callback_func cb,
                      S32 discard_level,
                      bool need_imageraw, // Needs image raw for the callback
                      void* userdata,
                      LLLoadedCallbackEntry::source_callback_list_t* src_callback_list,
                      LLViewerFetchedTexture* target,
                      bool pause)
    : mCallback(cb),
      mLastUsedDiscard(MAX_DISCARD_LEVEL+1),
      mDesiredDiscard(discard_level),
      mNeedsImageRaw(need_imageraw),
      mUserData(userdata),
      mSourceCallbackList(src_callback_list),
      mPaused(pause)
{
    if(mSourceCallbackList)
    {
        mSourceCallbackList->insert(LLTextureKey(target->getID(), (ETexListType)target->getTextureListType()));
    }
}

LLLoadedCallbackEntry::~LLLoadedCallbackEntry()
{
}

void LLLoadedCallbackEntry::removeTexture(LLViewerFetchedTexture* tex)
{
    if (mSourceCallbackList && tex)
    {
        mSourceCallbackList->erase(LLTextureKey(tex->getID(), (ETexListType)tex->getTextureListType()));
    }
}

//static
void LLLoadedCallbackEntry::cleanUpCallbackList(LLLoadedCallbackEntry::source_callback_list_t* callback_list)
{
    //clear texture callbacks.
    if(callback_list && !callback_list->empty())
    {
        for(LLLoadedCallbackEntry::source_callback_list_t::iterator iter = callback_list->begin();
                iter != callback_list->end(); ++iter)
        {
            LLViewerFetchedTexture* tex = gTextureList.findImage(*iter);
            if(tex)
            {
                tex->deleteCallbackEntry(callback_list);
            }
        }
        callback_list->clear();
    }
}

LLViewerMediaTexture* LLViewerTextureManager::createMediaTexture(const LLUUID &media_id, bool usemipmaps, LLImageGL* gl_image)
{
    return new LLViewerMediaTexture(media_id, usemipmaps, gl_image);
}

void LLViewerTextureManager::findFetchedTextures(const LLUUID& id, std::vector<LLViewerFetchedTexture*> &output)
{
    return gTextureList.findTexturesByID(id, output);
}

void  LLViewerTextureManager::findTextures(const LLUUID& id, std::vector<LLViewerTexture*> &output)
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;
    std::vector<LLViewerFetchedTexture*> fetched_output;
    gTextureList.findTexturesByID(id, fetched_output);
    std::vector<LLViewerFetchedTexture*>::iterator iter = fetched_output.begin();
    while (iter != fetched_output.end())
    {
        output.push_back(*iter);
        iter++;
    }

    //search media texture list
    if (output.empty())
    {
        LLViewerTexture* tex;
        tex = LLViewerTextureManager::findMediaTexture(id);
        if (tex)
        {
            output.push_back(tex);
        }
    }

}

LLViewerFetchedTexture* LLViewerTextureManager::findFetchedTexture(const LLUUID& id, S32 tex_type)
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;
    return gTextureList.findImage(id, (ETexListType)tex_type);
}

LLViewerMediaTexture* LLViewerTextureManager::findMediaTexture(const LLUUID &media_id)
{
    return LLViewerMediaTexture::findMediaTexture(media_id);
}

LLViewerMediaTexture*  LLViewerTextureManager::getMediaTexture(const LLUUID& id, bool usemipmaps, LLImageGL* gl_image)
{
    LLViewerMediaTexture* tex = LLViewerMediaTexture::findMediaTexture(id);
    if(!tex)
    {
        tex = LLViewerTextureManager::createMediaTexture(id, usemipmaps, gl_image);
    }

    tex->initVirtualSize();

    return tex;
}

LLViewerFetchedTexture* LLViewerTextureManager::staticCastToFetchedTexture(LLTexture* tex, bool report_error)
{
    if(!tex)
    {
        return NULL;
    }

    S8 type = tex->getType();
    if(type == LLViewerTexture::FETCHED_TEXTURE || type == LLViewerTexture::LOD_TEXTURE)
    {
        return static_cast<LLViewerFetchedTexture*>(tex);
    }

    if(report_error)
    {
        LL_ERRS() << "not a fetched texture type: " << type << LL_ENDL;
    }

    return NULL;
}

LLPointer<LLViewerTexture> LLViewerTextureManager::getLocalTexture(bool usemipmaps, bool generate_gl_tex)
{
    LLPointer<LLViewerTexture> tex = new LLViewerTexture(usemipmaps);
    if(generate_gl_tex)
    {
        tex->generateGLTexture();
        tex->setCategory(LLGLTexture::LOCAL);
    }
    return tex;
}
LLPointer<LLViewerTexture> LLViewerTextureManager::getLocalTexture(const LLUUID& id, bool usemipmaps, bool generate_gl_tex)
{
    LLPointer<LLViewerTexture> tex = new LLViewerTexture(id, usemipmaps);
    if(generate_gl_tex)
    {
        tex->generateGLTexture();
        tex->setCategory(LLGLTexture::LOCAL);
    }
    return tex;
}
LLPointer<LLViewerTexture> LLViewerTextureManager::getLocalTexture(const LLImageRaw* raw, bool usemipmaps)
{
    LLPointer<LLViewerTexture> tex = new LLViewerTexture(raw, usemipmaps);
    tex->setCategory(LLGLTexture::LOCAL);
    return tex;
}
LLPointer<LLViewerTexture> LLViewerTextureManager::getLocalTexture(const U32 width, const U32 height, const U8 components, bool usemipmaps, bool generate_gl_tex)
{
    LLPointer<LLViewerTexture> tex = new LLViewerTexture(width, height, components, usemipmaps);
    if(generate_gl_tex)
    {
        tex->generateGLTexture();
        tex->setCategory(LLGLTexture::LOCAL);
    }
    return tex;
}

LLViewerFetchedTexture* LLViewerTextureManager::getFetchedTexture(const LLImageRaw* raw, FTType type, bool usemipmaps)
{
    LLImageDataSharedLock lock(raw);
    LLViewerFetchedTexture* ret = new LLViewerFetchedTexture(raw, type, usemipmaps);
    gTextureList.addImage(ret, TEX_LIST_STANDARD);
    return ret;
}

LLViewerFetchedTexture* LLViewerTextureManager::getFetchedTexture(
                                                   const LLUUID &image_id,
                                                   FTType f_type,
                                                   bool usemipmaps,
                                                   LLViewerTexture::EBoostLevel boost_priority,
                                                   S8 texture_type,
                                                   LLGLint internal_format,
                                                   LLGLenum primary_format,
                                                   LLHost request_from_host)
{
    return gTextureList.getImage(image_id, f_type, usemipmaps, boost_priority, texture_type, internal_format, primary_format, request_from_host);
}

LLViewerFetchedTexture* LLViewerTextureManager::getFetchedTextureFromFile(
                                                   const std::string& filename,
                                                   FTType f_type,
                                                   bool usemipmaps,
                                                   LLViewerTexture::EBoostLevel boost_priority,
                                                   S8 texture_type,
                                                   LLGLint internal_format,
                                                   LLGLenum primary_format,
                                                   const LLUUID& force_id)
{
    return gTextureList.getImageFromFile(filename, f_type, usemipmaps, boost_priority, texture_type, internal_format, primary_format, force_id);
}

//static
LLViewerFetchedTexture* LLViewerTextureManager::getFetchedTextureFromUrl(const std::string& url,
                                     FTType f_type,
                                     bool usemipmaps,
                                     LLViewerTexture::EBoostLevel boost_priority,
                                     S8 texture_type,
                                     LLGLint internal_format,
                                     LLGLenum primary_format,
                                     const LLUUID& force_id
                                     )
{
    return gTextureList.getImageFromUrl(url, f_type, usemipmaps, boost_priority, texture_type, internal_format, primary_format, force_id);
}

//static
LLImageRaw* LLViewerTextureManager::getRawImageFromMemory(const U8* data, U32 size, std::string_view mimetype)
{
    return gTextureList.getRawImageFromMemory(data, size, mimetype);
}

//static
LLViewerFetchedTexture* LLViewerTextureManager::getFetchedTextureFromMemory(const U8* data, U32 size, std::string_view mimetype)
{
    return gTextureList.getImageFromMemory(data, size, mimetype);
}

LLViewerFetchedTexture* LLViewerTextureManager::getFetchedTextureFromHost(const LLUUID& image_id, FTType f_type, LLHost host)
{
    return gTextureList.getImageFromHost(image_id, f_type, host);
}

// Create a bridge to the viewer texture manager.
class LLViewerTextureManagerBridge : public LLTextureManagerBridge
{
    /*virtual*/ LLPointer<LLGLTexture> getLocalTexture(bool usemipmaps = true, bool generate_gl_tex = true)
    {
        return LLViewerTextureManager::getLocalTexture(usemipmaps, generate_gl_tex);
    }

    /*virtual*/ LLPointer<LLGLTexture> getLocalTexture(const U32 width, const U32 height, const U8 components, bool usemipmaps, bool generate_gl_tex = true)
    {
        return LLViewerTextureManager::getLocalTexture(width, height, components, usemipmaps, generate_gl_tex);
    }

    /*virtual*/ LLGLTexture* getFetchedTexture(const LLUUID &image_id)
    {
        return LLViewerTextureManager::getFetchedTexture(image_id);
    }
};


void LLViewerTextureManager::init()
{
    {
        LLPointer<LLImageRaw> raw = new LLImageRaw(1,1,3);
        raw->clear(0x77, 0x77, 0x77, 0xFF);
        LLViewerTexture::sNullImagep = LLViewerTextureManager::getLocalTexture(raw.get(), true);
    }

    // <FS:Trish> LL #5701: PBR linear packed occlusion (R), roughness (G), metallic (B): unoccluded, fully
    // rough, not metallic. Neither shiny nor darkened, close to a Blinn-Phong surface without a specular map.
    {
        LLPointer<LLImageRaw> raw = new LLImageRaw(1,1,3);
        raw->clear(0xFF, 0xFF, 0x00, 0xFF);
        LLViewerTexture::sNeutralORMImagep = LLViewerTextureManager::getLocalTexture(raw.get(), true);
    }
    // </FS:Trish>

    const S32 dim = 128;
    LLPointer<LLImageRaw> image_raw = new LLImageRaw(dim,dim,3);
    U8* data = image_raw->getData();

    memset(data, 0, dim * dim * 3);
    LLViewerTexture::sBlackImagep = LLViewerTextureManager::getLocalTexture(image_raw.get(), true);

#if 1
    LLPointer<LLViewerFetchedTexture> imagep = LLViewerTextureManager::getFetchedTexture(IMG_DEFAULT);
    LLViewerFetchedTexture::sDefaultImagep = imagep;

    for (S32 i = 0; i<dim; i++)
    {
        for (S32 j = 0; j<dim; j++)
        {
#if 0
            const S32 border = 2;
            if (i<border || j<border || i>=(dim-border) || j>=(dim-border))
            {
                *data++ = 0xff;
                *data++ = 0xff;
                *data++ = 0xff;
            }
            else
#endif
            {
                *data++ = 0x7f;
                *data++ = 0x7f;
                *data++ = 0x7f;
            }
        }
    }
    if (!imagep->createGLTexture(0, image_raw))
    {
        LL_WARNS() << "Failed to create default texture " << IMG_DEFAULT << LL_ENDL;
    }
    image_raw = NULL;
#else
    LLViewerFetchedTexture::sDefaultImagep = LLViewerTextureManager::getFetchedTexture(IMG_DEFAULT, true, LLGLTexture::BOOST_UI);
#endif
    LLViewerFetchedTexture::sDefaultImagep->dontDiscard();
    LLViewerFetchedTexture::sDefaultImagep->setCategory(LLGLTexture::OTHER);

    image_raw = new LLImageRaw(32,32,3);
    data = image_raw->getData();

    for (S32 i = 0; i < (32*32*3); i+=3)
    {
        S32 x = (i % (32*3)) / (3*16);
        S32 y = i / (32*3*16);
        U8 color = ((x + y) % 2) * 255;
        data[i] = color;
        data[i+1] = color;
        data[i+2] = color;
    }

    LLViewerTexture::sCheckerBoardImagep = LLViewerTextureManager::getLocalTexture(image_raw.get(), true);

    LLViewerTexture::initClass();

    // Create a texture manager bridge.
    gTextureManagerBridgep = new LLViewerTextureManagerBridge;

    if (LLMetricPerformanceTesterBasic::isMetricLogRequested(sTesterName) && !LLMetricPerformanceTesterBasic::getTester(sTesterName))
    {
        sTesterp = new LLTexturePipelineTester();
        if (!sTesterp->isValid())
        {
            delete sTesterp;
            sTesterp = NULL;
        }
    }
}

void LLViewerTextureManager::cleanup()
{
    stop_glerror();

    delete gTextureManagerBridgep;
    LLImageGL::sDefaultGLTexture = NULL;
    LLViewerTexture::sNullImagep = NULL;
    LLViewerTexture::sBlackImagep = NULL;
    LLViewerTexture::sCheckerBoardImagep = NULL;
    LLViewerTexture::sNeutralORMImagep = NULL; // <FS:Trish/> LL #5701
    LLViewerFetchedTexture::sDefaultImagep = NULL;
    LLViewerFetchedTexture::sSmokeImagep = NULL;
    LLViewerFetchedTexture::sMissingAssetImagep = NULL;
    LLTexUnit::sWhiteTexture = 0;
    LLViewerFetchedTexture::sWhiteImagep = NULL;

    LLViewerFetchedTexture::sFlatNormalImagep = NULL;
    LLViewerFetchedTexture::sDefaultIrradiancePBRp = NULL;

    LLViewerMediaTexture::cleanUpClass();
}

//----------------------------------------------------------------------------------------------
//----------------------------------------------------------------------------------------------
//start of LLViewerTexture
//----------------------------------------------------------------------------------------------
// static
void LLViewerTexture::initClass()
{
    LLImageGL::sDefaultGLTexture = LLViewerFetchedTexture::sDefaultImagep->getGLTexture();

    if (sInvisiprimTexture1.isNull())
    {
        sInvisiprimTexture1 = LLUUID(TEX_INVISIPRIM1);
    }
    if (sInvisiprimTexture2.isNull())
    {
        sInvisiprimTexture2 = LLUUID(TEX_INVISIPRIM2);
    }
}

// <FS:Trish> FSPerfTextureUploadFullRoomMB: how fast decoded textures may reach the GPU, set by
// LLViewerTexture::updateClass from the room left above the reserve and read by the texture thread
// (fs_pace_thread_upload) and the decode pool (LLImageDecodeThread::setMaxRunning)
namespace FSTextureInflow
{
    std::atomic<F32> sScale{ 1.f }; // 1 with plenty of room, down to 1/8 close to the reserve, 0 while paging
}
// </FS:Trish>

// <FS:Trish> FSTextureVRAMPagingFloorMB, with FSTextureUseLiveVRAM
namespace
{
    F32 fs_live_reserve = -1.f;         // video memory kept free in MB, -1 while the live figure isn't used
    bool fs_paging = false;             // free video memory is down at the driver's floor
    bool fs_paging_started = false;     // paging began on this read: off screen textures are let go at once
    F32 fs_paging_cap = -1.f;           // texture target in MB while paging
    F64 fs_paging_since = 0.0;
    F64 fs_paging_cap_time = 0.0;       // when the cap was last set
    F64 fs_paging_clear_since = -1.0;   // since when free memory has been clearly above the floor
    F32 fs_paging_tracked_start = 0.f;
    F64 fs_view_switch_time = -1.0e9;   // last camera mode change or teleport, for the log

    void fs_end_paging()
    {
        if (fs_paging)
        {
            const F32 tracked = (F32)((LLImageGL::getTextureBytesAllocated() + LLVertexBuffer::getBytesAllocated()) / 1024.0 / 1024.0);
            LL_INFOS("FSTextureBias") << llformat("Video memory paging over after %.1f s: textures and buffers %.0f MB (%.0f MB when it began), bias %.2f",
                                                  LLTimer::getTotalSeconds() - fs_paging_since, tracked, fs_paging_tracked_start,
                                                  LLViewerTexture::sDesiredDiscardBias) << LL_ENDL;
        }
        fs_paging = false;
        fs_paging_started = false;
        fs_paging_cap = -1.f;
        fs_paging_clear_since = -1.0;
        FSTextureRelease::setUrgent(false);
    }

    // Called on every read of the free figure
    void fs_update_paging(S32 free_mb, F32 tracked, F32 reserve, F32 total, F64 now)
    {
        static LLCachedControl<U32> floor_setting(gSavedSettings, "FSTextureVRAMPagingFloorMB", 1536);
        if (floor_setting() == 0)
        {
            fs_end_paging();
            return;
        }
        constexpr F32 PAGING_MARGIN = 256.f;    // MB beyond what gets back to the reserve, so it is clearly over
        constexpr F64 PAGING_STEP_WAIT = 3.0;   // seconds at the cap still at the floor before lowering it
        constexpr F32 PAGING_STEP = 0.04f;      // of the card, each further lowering
        constexpr F32 PAGING_EXIT = 512.f;      // MB above the floor...
        constexpr F64 PAGING_EXIT_TIME = 2.0;   // ...for this long ends it
        // Kept a little under the reserve: the controller holds usage right at the reserve, and reaching
        // it is no sign of paging on its own (an 8 GB card's reserve is 1536 MB, the default floor)
        constexpr F32 FLOOR_BELOW_RESERVE = 256.f;
        const F32 floor = llmin((F32)floor_setting(), reserve - FLOOR_BELOW_RESERVE);
        if (floor <= 0.f)
        {
            fs_end_paging();
            return;
        }
        const F32 free = (F32)free_mb;
        if (free <= floor)
        {
            fs_paging_clear_since = -1.0;
            if (!fs_paging)
            {
                fs_paging = true;
                fs_paging_started = true;
                fs_paging_since = now;
                fs_paging_cap_time = now;
                fs_paging_tracked_start = tracked;
                fs_paging_cap = llmax(tracked - (reserve - free) - PAGING_MARGIN, 1.f);
                LL_WARNS("FSTextureBias") << llformat("Video memory paging: %.0f MB free of %.0f MB (floor %.0f, reserve %.0f), textures and buffers %.0f MB, bias %.2f; cutting textures and buffers to %.0f MB",
                                                      free, total, floor, reserve, tracked, LLViewerTexture::sDesiredDiscardBias, fs_paging_cap) << LL_ENDL;
            }
            else if (now - fs_paging_cap_time > PAGING_STEP_WAIT && tracked <= fs_paging_cap + 64.f)
            {
                // That much has gone and memory is still at the floor: something we don't track grew
                fs_paging_cap = llmax(fs_paging_cap - PAGING_STEP * total, 1.f);
                fs_paging_cap_time = now;
                LL_INFOS("FSTextureBias") << llformat("Video memory still paging at %.0f MB free: cutting textures and buffers to %.0f MB, bias %.2f",
                                                      free, fs_paging_cap, LLViewerTexture::sDesiredDiscardBias) << LL_ENDL;
            }
        }
        else if (fs_paging)
        {
            if (free > floor + PAGING_EXIT)
            {
                if (fs_paging_clear_since < 0.0)
                {
                    fs_paging_clear_since = now;
                }
                else if (now - fs_paging_clear_since >= PAGING_EXIT_TIME)
                {
                    fs_end_paging();
                }
            }
            else
            {
                fs_paging_clear_since = -1.0;
            }
        }
        // Textures on no face go after the shortest delay while paging
        FSTextureRelease::setUrgent(fs_paging);
    }

}
// </FS:Trish>

//static
void LLViewerTexture::updateClass()
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;
    sCurrentTime = gFrameTimeSeconds;
    FSTextureRelease::updateClass(); // <FS:Trish/> FSTextureReleaseFaceless

    // <FS:Trish> The controller below works on its own state; sDesiredDiscardBias is what the
    // textures see, and it only follows that state in steps (see the end of this function)
    static F32 s_bias_state = 1.f;
    sDesiredDiscardBias = s_bias_state;
    const F32 fs_bias_in = s_bias_state; // the settle floor below compares the controller's move with this
    // </FS:Trish>

    LLTexturePipelineTester* tester = (LLTexturePipelineTester*)LLMetricPerformanceTesterBasic::getTester(sTesterName);
    if (tester)
    {
        tester->update();
    }

    LLViewerMediaTexture::updateClass();
    // This is a divisor used to determine how much VRAM from our overall VRAM budget to use.
    // This is **cumulative** on whatever the detected or manually set VRAM budget is.
    // If we detect 2048MB of VRAM, this will, by default, only use 1024.
    // If you set 1024MB of VRAM, this will, by default, use 512.
    // -Geenz 2025-03-03
    static LLCachedControl<U32> tex_vram_divisor(gSavedSettings, "RenderTextureVRAMDivisor", 2);
    static LLCachedControl<U32> max_vram_budget(gSavedSettings, "RenderMaxVRAMBudget", 0);
    static LLCachedControl<bool> max_vram_budget_enabled(gSavedSettings, "FSLimitTextureVRAMUsage"); // <FS:Ansariel> Expose max texture VRAM setting

    // <FS:Trish> RenderTextureMemoryUsageBias: the tracked bytes counted once, in MB, times a tunable bias
    // (the stock estimate counted them twice)
    //F64 texture_bytes_alloc = LLImageGL::getTextureBytesAllocated() / 1024.0 / 512.0;
    //F64 vertex_bytes_alloc = LLVertexBuffer::getBytesAllocated() / 1024.0 / 512.0;
    static LLCachedControl<F32> tex_mem_usage_bias(gSavedSettings, "RenderTextureMemoryUsageBias", 1.8f);

    // Scale the tracked MB estimate used for low-memory heuristics.
    // 1.0 = tracked MB as-is, values >1 are more conservative.
    const F32 usage_bias = llclamp(tex_mem_usage_bias(), 0.25f, 4.0f);
    F64 texture_bytes_alloc = (LLImageGL::getTextureBytesAllocated() / 1024.0 / 1024.0) * usage_bias;
    F64 vertex_bytes_alloc = (LLVertexBuffer::getBytesAllocated() / 1024.0 / 1024.0) * usage_bias;
    // </FS:Trish>

    // get an estimate of how much video memory we're using
    // <FS:Trish> RenderTextureMemoryUsageBias
    // // NOTE: our metrics miss about half the vram we use, so this biases high but turns out to typically be within 5% of the real number
    // NOTE: this estimate can be tuned via RenderTextureMemoryUsageBias.
    // </FS:Trish>
    F32 used = (F32)ll_round(texture_bytes_alloc + vertex_bytes_alloc);

    // <FS:Ansariel> Expose max texture VRAM setting
    // For debugging purposes, it's useful to be able to set the VRAM budget manually.
    // But when manual control is not enabled, use the VRAM divisor.
    // While we're at it, assume we have 1024 to play with at minimum when the divisor is in use.  Works more elegantly with the logic below this.
    // -Geenz 2025-03-21
    // F32 budget = max_vram_budget == 0 ? llmax(1024, (F32)gGLManager.mVRAM / tex_vram_divisor) : (F32)max_vram_budget;
    F32 budget = !max_vram_budget_enabled ? llmax(1024, (F32)gGLManager.mVRAM / (tex_vram_divisor() > 0.f ? tex_vram_divisor() : 1.f)) : (F32)max_vram_budget;

    // Try to leave at least half a GB for everyone else and for bias,
    // but keep at least 768MB for ourselves
    // Viewer can 'overshoot' target when scene changes, if viewer goes over budget it
    // can negatively impact performance, so leave 20% of a breathing room for
    // 'bias' calculation to kick in.
    F32 target = llmax(llmin(budget - 512.f, budget * 0.8f), MIN_VRAM_BUDGET);

    // <FS:Trish> When the driver reports free video memory, use that instead of the estimate
    // above. The tracked bytes miss render targets, shadow and reflection maps, driver overhead
    // and other programs on the GPU, and how much they miss changes with the scene, window size
    // and settings, so no fixed bias or divisor fits. Here the target is what we hold plus what
    // is actually free, minus a reserve, so going over means the GPU itself is running out.
    // A manually set budget (FSLimitTextureVRAMUsage) still wins.
    //
    // The free figure can only be trusted while the GPU isn't under pressure: once it fills up,
    // the driver moves allocations out to system memory to keep some free, so the figure stays
    // above the reserve while the viewer keeps loading and everything starts paging. So while
    // there is clearly room, also measure how much of the GPU is taken by things we don't track,
    // and under pressure take the last measurement as what is still taken. That part mostly
    // doesn't grow with our textures, so it is kept as an amount rather than a ratio, which
    // would shrink the target by the same factor and leave too little room after a teleport.
    static LLCachedControl<bool> use_live_vram(gSavedSettings, "FSTextureUseLiveVRAM", true);
    // <FS:Trish> FSAutoSizeResources: 0 (the default) sizes the reserve from the card, see below
    static LLCachedControl<U32> live_vram_reserve(gSavedSettings, "FSTextureVRAMReserveMB", 0);
    static LLCachedControl<bool> fs_auto_size(gSavedSettings, "FSAutoSizeResources", true);
    // </FS:Trish>
    //
    // The driver hands freed memory back late. Right after the bias drops textures, what we
    // track has already shrunk but the free figure hasn't grown yet, so for a moment it looks as
    // if something else took that memory: the target fell with our own usage, the bias kept
    // rising, far too much was dropped, then the memory showed up as free all at once and it all
    // loaded back in, over and over. So the target is worked out only when the free figure is
    // read, from what we held at that moment, a drop only counts once it has lasted a few
    // seconds, and what is taken outside of us is the largest seen over a longer window, not
    // sampled right after our own freeing (FSTextureVRAMTargetFraction).
    static LLFrameTimer live_vram_timer;
    static S32 live_vram_free = -1;
    // FSTextureUseDXGIVRAM: with DXGI the live figures are this process's use and the budget the OS
    // grants it (which already leaves out other programs), and "free" is what is left of the budget;
    // what is held outside our textures is then the process use minus what we track, instead of the
    // card minus free minus tracked. -1 while the figure comes from the driver's free memory instead.
    static S32 live_vram_used = -1;
    static S32 live_vram_budget = -1;
    static LLCachedControl<bool> use_dxgi(gSavedSettings, "FSTextureUseDXGIVRAM", true);
    static F32 live_vram_untracked = -1.f; // GPU MB in use outside of what we track, measured without pressure
    static F32 live_vram_target = -1.f;    // held between reads
    static F32 live_target_smoothed = -1.f; // what the bias controller sees (see below)
    static std::deque<std::pair<F64, F32>> live_untracked_samples; // (time, untracked MB)
    static std::deque<std::pair<F64, F32>> live_target_samples;    // (time, target MB)
    constexpr F64 UNTRACKED_WINDOW = 20.0;  // seconds
    constexpr F64 TARGET_DROP_DELAY = 4.0;  // seconds
    if (use_live_vram && !max_vram_budget_enabled)
    {
        const F32 tracked = (F32)ll_round((LLImageGL::getTextureBytesAllocated() + LLVertexBuffer::getBytesAllocated()) / 1024.0 / 1024.0);
        // The query is cheap, but the answer only needs to keep up with the bias ramp
        // <FS:Trish> FSTextureVRAMPagingFloorMB: near the reserve, read it four times as often, so a burst
        // of loads (entering mouselook, a teleport) is seen before it reaches the driver's floor
        const bool live_near_reserve = live_vram_free >= 0 && fs_live_reserve > 0.f && (F32)live_vram_free < fs_live_reserve + 1024.f;
        if (live_vram_free < 0 || live_vram_timer.getElapsedTimeF32() > (live_near_reserve ? 0.25f : 1.f))
        // </FS:Trish>
        {
            // <FS:Trish> FSTextureUseDXGIVRAM: DXGI first (this process against its budget), the driver's
            // free memory (NVX, ATI) when DXGI can't report. Logged once, and again if the source changes.
            U64 dx_used_bytes = 0;
            U64 dx_budget_bytes = 0;
            S32 source = VRAM_SOURCE_ESTIMATE;
            if (use_dxgi && gViewerWindow && gViewerWindow->getWindow() &&
                gViewerWindow->getWindow()->getVideoMemoryInfo(dx_used_bytes, dx_budget_bytes))
            {
                live_vram_used = (S32)(dx_used_bytes >> 20);
                live_vram_budget = (S32)(dx_budget_bytes >> 20);
                live_vram_free = llmax(live_vram_budget - live_vram_used, 0);
                source = VRAM_SOURCE_DXGI;
            }
            else
            {
                live_vram_used = -1;
                live_vram_budget = -1;
                live_vram_free = gGLManager.getAvailableVRAMMegabytes();
                source = live_vram_free >= 0 ? VRAM_SOURCE_DRIVER : VRAM_SOURCE_ESTIMATE;
            }
            if (source != sVRAMSource)
            {
                sVRAMSource = source;
                LL_INFOS("FSTextureBias") << "Live video memory source: "
                                          << (source == VRAM_SOURCE_DXGI ? "DXGI, this process's use against the budget the OS grants it"
                                              : source == VRAM_SOURCE_DRIVER ? "the driver's free memory on the card (NVX or ATI)"
                                              : "none, the stock estimate")
                                          << (source == VRAM_SOURCE_DXGI ? llformat(" (%d MB used of %d MB budget)", live_vram_used, live_vram_budget) : "")
                                          << LL_ENDL;
            }
            // </FS:Trish>
            live_vram_timer.reset();
            if (live_vram_free >= 0)
            {
                const F64 now = LLTimer::getTotalSeconds();
                // <FS:Trish> FSAutoSizeResources. A fixed 2 GB reserve was a quarter of an 8 GB card and a
                // twelfth of a 24 GB one. Left at 0 the reserve is 12% of the card with the
                // setting on, between 1.5 and 3 GB: 8 GB -> 1.5 GB, 12 GB -> 1.5 GB, 16 GB -> 1.9 GB,
                // 24 GB -> 2.9 GB. Not below 1.5 GB: when the GPU fills up the driver moves memory out to
                // keep about 1-1.5 GB free (see FSTextureVRAMReserveMB), so a smaller reserve is never
                // reached and paging starts first. Not above 3 GB: what else runs beside the viewer (the
                // desktop, a browser, a stream) doesn't grow with the card. With the setting off, 0 is 2048
                // as before; any other value is the user's and is used as it is.
                const F32 total = (F32)(gGLManager.mVRAMDetected > 0 ? gGLManager.mVRAMDetected : (S32)gGLManager.mVRAM);
                F32 reserve = (F32)live_vram_reserve();
                if (reserve <= 0.f)
                {
                    reserve = fs_auto_size && total > 0.f ? llclamp(total * 0.12f, 1536.f, 3072.f) : 2048.f;
                }
                static F32 s_logged_reserve = -1.f;
                if (reserve != s_logged_reserve)
                {
                    s_logged_reserve = reserve;
                    LL_INFOS("FSTextureBias") << "Live video memory: keeping " << (S32)reserve << " MB free of " << (S32)total << " MB"
                                              << (live_vram_reserve() > 0 ? " (FSTextureVRAMReserveMB)"
                                                  : fs_auto_size ? " (sized from the card, FSAutoSizeResources)" : " (the fixed default)")
                                              << LL_ENDL;
                }
                // </FS:Trish>
                fs_live_reserve = reserve; // FSTextureVRAMPagingFloorMB, FSPerfTextureUploadFullRoomMB
                // FSTextureVRAMPagingFloorMB: what is taken outside of our textures used to be measured
                // only above twice the reserve (about 4 GB free on a 16 GB card). Once textures filled
                // more than that it was never measured again, so render targets and other programs that
                // grew later were missing from the target. Clearly above the driver's floor is enough.
                // The hold further down is only for drops that follow our own freeing (what we track
                // went down since the last read): those are the driver handing memory back late. While
                // we are loading, a drop in free memory is real and counts at once, or usage ran on
                // to 100% before the target followed and a big batch had to go all at once.
                static F32 live_last_tracked = -1.f;
                static F64 live_last_shrink = -1.0e9;
                constexpr F32 SHRINK_MB = 32.f;
                if (live_last_tracked >= 0.f && tracked < live_last_tracked - SHRINK_MB)
                {
                    live_last_shrink = now;
                }
                live_last_tracked = tracked;
                // FSTextureVRAMTargetFraction: what is taken outside of our textures is the largest seen
                // over the window, so render targets, the desktop and other programs that grew are in the
                // target at once, not only once the smallest sample has aged out. Not measured right after
                // our own freeing (the driver hands that memory back late, so for a few seconds it looks
                // taken by something else), which is what the smallest-of-window used to guard against.
                // FSTextureUseDXGIVRAM: with DXGI, what is held outside our textures is the process use
                // minus what we track; with the driver's free memory, the card minus free minus tracked
                const bool from_dxgi = live_vram_used >= 0 && live_vram_budget > 0;
                const F32 untracked_now = from_dxgi ? llmax((F32)live_vram_used - tracked, 0.f)
                                                    : llmax(total - (F32)live_vram_free - tracked, 0.f);
                if ((F32)live_vram_free > reserve + 1024.f && (from_dxgi || total > (F32)live_vram_free) && now - live_last_shrink > TARGET_DROP_DELAY)
                {
                    live_untracked_samples.emplace_back(now, untracked_now);
                    while (live_untracked_samples.size() > 1 && now - live_untracked_samples.front().first > UNTRACKED_WINDOW)
                    {
                        live_untracked_samples.pop_front();
                    }
                    live_vram_untracked = live_untracked_samples.front().second;
                    for (const auto& sample : live_untracked_samples)
                    {
                        live_vram_untracked = llmax(live_vram_untracked, sample.second);
                    }
                }

                F32 sample_target = tracked + (F32)live_vram_free - reserve;
                if (live_vram_untracked >= 0.f)
                {
                    // FSTextureUseDXGIVRAM: the process budget stands in for the card with DXGI
                    sample_target = llmin(sample_target, (from_dxgi ? (F32)live_vram_budget : total) - reserve - live_vram_untracked);
                }
                // FSTextureVRAMTargetFraction: at most this share of the card. The stock budget counts
                // every texture byte twice, so on a 16 GB card it stops textures and buffers at about
                // 6.5 GB; the live target let them reach 12.2 GB, which 16 decode threads filled 25 s
                // after login, faster than the free figure (read every 0.25-1 s) and the bias could
                // follow, and the driver paged for 39 s with 300-900 ms frames.
                static LLCachedControl<F32> target_fraction(gSavedSettings, "FSTextureVRAMTargetFraction", 0.7f);
                if (target_fraction() > 0.f)
                {
                    sample_target = llmin(sample_target, total * llclamp((F32)target_fraction, 0.1f, 1.f));
                }
                if (now - live_last_shrink > TARGET_DROP_DELAY)
                {
                    live_target_samples.clear();
                }
                live_target_samples.emplace_back(now, sample_target);
                while (live_target_samples.size() > 1 && now - live_target_samples.front().first > TARGET_DROP_DELAY)
                {
                    live_target_samples.pop_front();
                }
                live_vram_target = sample_target;
                for (const auto& sample : live_target_samples)
                {
                    live_vram_target = llmax(live_vram_target, sample.second);
                }
                // FSTextureVRAMPagingFloorMB: the target above follows the free figure, but once the GPU
                // is full the driver keeps that figure at about 1-1.5 GB by moving memory out to system
                // RAM. Whatever the bias then frees is filled by memory paged back in, so the free figure
                // doesn't grow: the hold above took that for the driver handing memory back late and kept
                // the target up, and without the hold the target would sink with every texture dropped.
                // Either way the bias crept up by hundredths a second while every frame waited on paging
                // (seen entering mouselook in a busy place on a 16 GB card: 120-240 ms frames, the GPU
                // busy and the main thread idle). Free memory at that floor means paging has started: the
                // target is then fixed at what has to go to get back to the reserve, and lowered further
                // only if memory stays at the floor after that much has gone.
                fs_update_paging(live_vram_free, tracked, reserve, total, now);
                if (fs_paging)
                {
                    live_target_samples.clear();
                    live_vram_target = fs_paging_cap;
                }
            }
        }
        if (live_vram_free >= 0 && live_vram_target >= 0.f)
        {
            used = tracked;
            target = llmax(live_vram_target, MIN_VRAM_BUDGET);
            // The live target moves on its own while nothing happens in the scene: the budget the OS grants
            // follows other programs and the desktop, and what we hold outside our textures reads high each
            // time the driver is late handing back what the bias just freed. Followed as it is, sitting
            // still swung the target by 2 GB within a minute (11.2 to 13.3 GB on a 20 GB card), the bias
            // hunted between 1.2 and 2.0, and textures were shrunk and loaded back without end. The bias
            // now sees it smoothed over about 8 s. Paging is the emergency and is followed at once.
            constexpr F32 TARGET_SMOOTH_SECONDS = 8.f;
            if (live_target_smoothed < 0.f || fs_paging)
            {
                live_target_smoothed = target;
            }
            else
            {
                const F32 k = 1.f - expf(-llmax(gFrameIntervalSeconds.value(), 0.f) / TARGET_SMOOTH_SECONDS);
                live_target_smoothed += (target - live_target_smoothed) * k;
            }
            target = live_target_smoothed;
        }
        else
        {
            live_target_smoothed = -1.f;
        }
    }
    else
    {
        live_vram_free = -1;
        live_vram_used = -1;   // FSTextureUseDXGIVRAM
        live_vram_budget = -1;
        live_vram_untracked = -1.f;
        live_vram_target = -1.f;
        live_untracked_samples.clear();
        live_target_samples.clear();
        fs_end_paging(); // <FS:Trish/> FSTextureVRAMPagingFloorMB
        fs_live_reserve = -1.f; // <FS:Trish/>
        live_target_smoothed = -1.f; // <FS:Trish/>
        if (sVRAMSource != VRAM_SOURCE_ESTIMATE)
        {
            sVRAMSource = VRAM_SOURCE_ESTIMATE;
            LL_INFOS("FSTextureBias") << "Live video memory source: none, the stock estimate" << LL_ENDL;
        }
    }
    sVRAMLiveFreeMegabytes = live_vram_free;
    sVRAMLiveUsedMegabytes = live_vram_used;     // FSTextureUseDXGIVRAM
    sVRAMLiveBudgetMegabytes = live_vram_budget;
    // </FS:Trish>

    sFreeVRAMMegabytes = llmax(target - used, 0.f);
    sTargetVRAMMegabytes = target; // <FS:Ansariel> Better texture memory diagnostics

    F32 over_pct = (used - target) / target;

    bool is_sys_low = isSystemMemoryLow();
    bool is_low = is_sys_low || over_pct > 0.f;
    bool vram_tight = is_low; // <FS:Trish/> textures may be shrunk (see fsUnderDownscalePressure)
    // <FS:Trish> FSRenderMovingTextureBiasHold: while the camera walks, runs or turns (FSRenderLighterWhileMoving), the
    // soft zone doesn't raise the bias and nothing resident is shrunk: each shrunk texture is a new GL texture (and,
    // bindless, a new handle), thousands of them in the middle of a walk. Textures still load at the bias as it is.
    // Real shortage (over the target, or system memory low) is handled as always. Once still, the soft zone carries
    // on from where it was, so the bias rises as gradually as before, after the walk instead of during it.
    // Released once usage is well into the soft zone (FS_BIAS_HOLD_MAX_DEPTH): held all the way, a long walk
    // went on filling memory past the target, where the bias jumps and the overflow hold recovers far slower.
    bool fs_hold_bias = FSMoving::textureBiasHold() && !is_low;
    constexpr F32 FS_BIAS_HOLD_MAX_DEPTH = 0.7f;
    bool fs_bias_held = false; // FSRenderMotionStats: the hold kept the bias from rising this frame
    // </FS:Trish>

    // <FS:Trish>
    sVRAMUsedMegabytes = used;
    sVRAMTargetMegabytes = target;
    sSystemMemoryLow = is_sys_low;
    // </FS:Trish>

    static bool was_low = false;

    // <FS:Trish> FSTextureBiasHoldSeconds. After usage ran over the target the bias is held where the
    // rise left it for a short while, longer the further it ran over, so the textures a lower bias
    // lets back in don't arrive while the overshoot is still being cleared. Then it comes down at the
    // stock rate (RenderHighMemMinDiscardDecrement, 0.1 a second, as the Second Life viewer does). It
    // used to hold at the bias it ran out at and relax by 0.005 a second: after one overshoot at login
    // the bias sat at 4.0 for four minutes and took twelve more to reach 2.3 with a fifth of the target
    // free, and the scene stayed blurry all that time.
    static LLFrameTimer recovery_timer;     // how long usage has been low enough to lower the bias
    static LLFrameTimer since_over_target;  // reset while usage is over the target or system memory is low
    static F32 over_peak = 0.f;             // furthest over the target in the last such episode
    static bool hold_from_teleport = false; // that episode began during a teleport or the login
    static LLFrameTimer hold_step_timer;    // time since the last step down after a teleport
    // </FS:Trish>

    // <FS:Trish> A teleport (and the login) briefly holds the old and the new region's textures
    // together, so running out of memory then, or while the new scene streams in right after, says
    // little about what the new scene needs. Such a hold is released in steps of the applied bias,
    // one every few seconds once the teleport is over, so the textures each step lets in arrive
    // before the next.
    static LLFrameTimer since_teleport;
    if (gAgent.getTeleportState() != LLAgent::TELEPORT_NONE || LLStartUp::getStartupState() < STATE_STARTED)
    {
        since_teleport.reset();
    }
    constexpr F32 TELEPORT_WINDOW = 15.f;      // seconds after arriving that still count as the teleport
    const bool recent_teleport = since_teleport.getElapsedTimeF32() < TELEPORT_WINDOW;
    // </FS:Trish>

    if (is_low && !was_low)
    {
        // <FS:Trish>
        over_peak = 0.f;
        hold_from_teleport = recent_teleport;
        hold_step_timer.reset();
        // </FS:Trish>
        if (is_sys_low)
        {
            // Not having system memory is more serious, so discard harder
            sDesiredDiscardBias = llmax(sDesiredDiscardBias, 1.5f * LLMemory::getSystemMemoryBudgetFactor());
        }
        else
        {
            // Slam to 1.5 bias the moment we hit low memory (discards off screen textures immediately)
            // <FS:Trish> A capped step: coming from the soft zone the bias is already raised, and a
            // jump to 1.5 crosses every texture threshold at once
            //sDesiredDiscardBias = llmax(sDesiredDiscardBias, 1.5f);
            sDesiredDiscardBias = llmax(sDesiredDiscardBias, llmin(sDesiredDiscardBias + 0.25f, 1.5f));
            // </FS:Trish>
        }

        if (is_sys_low || over_pct > 2.f)
        { // if we're low on system memory, emergency purge off screen textures to avoid a death spiral
            LL_WARNS() << "Low system memory detected, emergency downrezzing off screen textures" << LL_ENDL;
            for (auto& image : gTextureList)
            {
                gTextureList.updateImageDecodePriority(image, false /*will modify gTextureList otherwise!*/);
            }
        }
    }

    was_low = is_low;

    // <FS:Trish> FSTextureVRAMPagingFloorMB: paging just began, let textures off screen go at once
    // instead of waiting for the bias to reach them
    if (fs_paging_started)
    {
        fs_paging_started = false;
        for (auto& image : gTextureList)
        {
            gTextureList.updateImageDecodePriority(image, false /*will modify gTextureList otherwise!*/);
        }
    }
    // </FS:Trish>

    if (is_low)
    {
        // <FS:Trish> FSTextureBiasHoldSeconds: how far over it went decides the length of the hold
        over_peak = llmax(over_peak, over_pct);
        since_over_target.reset();
        sFSBiasHoldSecondsLeft = 0.f; // texture console: the hold starts once usage is back under
        // </FS:Trish>
        // ramp up discard bias over time to free memory
        // <FS:Trish> Paging: no wait
        //if (sEvaluationTimer.getElapsedTimeF32() > MEMORY_CHECK_WAIT_TIME)
        if (sEvaluationTimer.getElapsedTimeF32() > MEMORY_CHECK_WAIT_TIME || fs_paging) // <FS:Trish/> paging: no wait
        // </FS:Trish>
        {
            static LLCachedControl<F32> low_mem_min_discard_increment(gSavedSettings, "RenderLowMemMinDiscardIncrement", .1f);

            F32 increment = low_mem_min_discard_increment + llmax(over_pct, 0.f);
            // <FS:Trish> Paging: every frame waits on it, so the bias rises several steps a second
            // until the cut is made
            constexpr F32 FS_PAGING_BIAS_RATE = 0.6f; // per second
            if (fs_paging)
            {
                increment = llmax(increment, FS_PAGING_BIAS_RATE);
            }
            // </FS:Trish>
            sDesiredDiscardBias += increment * gFrameIntervalSeconds;
        }
    }
    else
    {
        // don't execute above until the slam to 1.5 has a chance to take effect
        sEvaluationTimer.reset();

        // <FS:Beq> Improve windows memory recovery detection
        // Lower discard bias when VRAM has room and system memory has recovered.
        // // lower discard bias over time when at least 10% of budget is free
        // <FS:Trish> Lowering threshold is now a variable, kept below the soft zone further down
        //constexpr F32 FREE_PERCENTAGE_TRESHOLD = -0.1f;
        F32 FREE_PERCENTAGE_TRESHOLD = -0.1f;
        // </FS:Trish>
        // constexpr U32 FREE_SYS_MEM_TRESHOLD = 100;
        // static LLCachedControl<U32> min_free_main_memory(gSavedSettings, "RenderMinFreeMainMemoryThreshold", 512);
        // const S32Megabytes MIN_FREE_MAIN_MEMORY(min_free_main_memory() + FREE_SYS_MEM_TRESHOLD);
        // </FS:Beq>

        // <FS:Trish> Soft zone. Waiting for usage to cross the target means the bias jumps to 1.5
        // in one go and thousands of textures get downscaled at once, which hitches. Close to the
        // target, start raising the bias slowly instead, faster the closer usage gets, so it levels
        // off just under the target and the overflow path is rarely reached. The bias only comes
        // back down once usage is a little below the zone, otherwise it would rise and fall at its
        // edge and textures would keep switching resolution.
        static LLCachedControl<F32> soft_zone_setting(gSavedSettings, "FSTextureBiasSoftZone", 0.1f);
        const F32 soft_zone = llclamp(soft_zone_setting(), 0.f, 0.5f);
        // The band between raising and lowering is wide, as textures take seconds to load or drop
        // after the bias moves; a narrow band let the bias swing back and forth across it.
        if (soft_zone > 0.f)
        {
            FREE_PERCENTAGE_TRESHOLD = llmin(FREE_PERCENTAGE_TRESHOLD, -soft_zone - 0.15f);
        }
        // <FS:Trish> Textures are only shrunk while memory is actually tight: in the soft zone (or
        // close to the target without one). A bias held up after running out still keeps new
        // loads smaller, but no longer shrinks textures while there is plenty of room.
        vram_tight = over_pct > -llmax(soft_zone, 0.1f);
        // FSTextureBiasHoldSeconds: the hold after the last overshoot, up to twice as long the further
        // usage went over the target (1 % over: the setting; 20 % or more: twice it)
        static LLCachedControl<F32> hold_seconds_setting(gSavedSettings, "FSTextureBiasHoldSeconds", 20.f);
        const F32 hold_seconds = llclamp((F32)hold_seconds_setting, 0.f, 300.f) * llclamp(1.f + over_peak * 5.f, 1.f, 2.f);
        const bool holding = since_over_target.getElapsedTimeF32() < hold_seconds;
        sFSBiasHoldSecondsLeft = holding && sDesiredDiscardBias > 1.f ? hold_seconds - since_over_target.getElapsedTimeF32() : 0.f; // texture console
        constexpr F32 RECOVERY_DELAY = 3.f;         // seconds of room before lowering
        constexpr F32 TELEPORT_HOLD_STEP = 0.15f;   // one step of the applied bias
        constexpr F32 TELEPORT_HOLD_STEP_WAIT = 5.f; // seconds between steps
        constexpr F32 BAND_DECREMENT = 0.05f;       // per second, between the soft zone and the lowering threshold
        // </FS:Trish>
        if (soft_zone > 0.f && over_pct > -soft_zone)
        {
            static LLCachedControl<F32> soft_discard_increment(gSavedSettings, "RenderLowMemMinDiscardIncrement", .1f);
            const F32 depth = (over_pct + soft_zone) / soft_zone; // 0 at the edge of the zone, 1 at the target
            // FSRenderMovingTextureBiasHold: no rise while moving, unless deep in the zone
            if (depth >= FS_BIAS_HOLD_MAX_DEPTH)
            {
                fs_hold_bias = false;
            }
            if (fs_hold_bias)
            {
                fs_bias_held = true;
            }
            else
            {
                sDesiredDiscardBias += soft_discard_increment * depth * gFrameIntervalSeconds;
                // A rise here starts the hold before lowering too. Only going over the target used to, so
                // after a rise in the zone the bias came straight back down once usage left it, the
                // textures that let in pushed usage back into the zone, and it rose again.
                since_over_target.reset();
            }
            hold_step_timer.reset();
            recovery_timer.reset(); // the band below no longer resets it, so the delay starts here
        }
        else
        // </FS:Trish>
        if (sDesiredDiscardBias > 1.f
            && over_pct < FREE_PERCENTAGE_TRESHOLD
            // <FS:Beq> Improve windows memory recovery detection
            // && getFreeSystemMemory() > MIN_FREE_MAIN_MEMORY)
            && isSystemMemoryRecovered())
            // </FS:Beq>
        {
            static LLCachedControl<F32> high_mem_discard_decrement(gSavedSettings, "RenderHighMemMinDiscardDecrement", .1f);

            F32 decrement = high_mem_discard_decrement - llmin(over_pct - FREE_PERCENTAGE_TRESHOLD, 0.f);
            // <FS:Trish> At most twice the stock rate. With a lot of room it reached 0.45 a second, 2.0 down to
            // 1.2 in two seconds, faster than the textures it lets in arrive and show what they take.
            decrement = llmin(decrement, 2.f * high_mem_discard_decrement);
            // </FS:Trish>
            // <FS:Trish> Lowering waits until there has been room for a few seconds. Within the hold after
            // an overshoot the bias stays where it is, except that a hold from a teleport or the login
            // comes down one step of the applied bias every few seconds once the teleport is over. After
            // the hold it lowers at the stock rate.
            //sDesiredDiscardBias -= decrement * gFrameIntervalSeconds;
            if (recovery_timer.getElapsedTimeF32() > RECOVERY_DELAY)
            {
                if (!holding)
                {
                    sDesiredDiscardBias -= decrement * gFrameIntervalSeconds;
                }
                else if (hold_from_teleport && !recent_teleport && hold_step_timer.getElapsedTimeF32() > TELEPORT_HOLD_STEP_WAIT)
                {
                    sDesiredDiscardBias -= TELEPORT_HOLD_STEP;
                    hold_step_timer.reset();
                }
            }
            // </FS:Trish>
        }
        // <FS:Trish>
        // Between the soft zone and the lowering threshold the bias used to freeze wherever it
        // was; after the hold it creeps down there, slowly, as the room is modest.
        else if (soft_zone > 0.f && sDesiredDiscardBias > 1.f && over_pct < FREE_PERCENTAGE_TRESHOLD + 0.15f
                 && isSystemMemoryRecovered())
        {
            if (!holding && recovery_timer.getElapsedTimeF32() > RECOVERY_DELAY)
            {
                sDesiredDiscardBias = llmax(sDesiredDiscardBias - BAND_DECREMENT * gFrameIntervalSeconds.value(), 1.f);
            }
        }
        else
        {
            recovery_timer.reset();
            hold_step_timer.reset(); // <FS:Trish/>
        }

        // Back at 1 there is nothing left to hold
        if (sDesiredDiscardBias <= 1.f)
        {
            over_peak = 0.f;
            hold_from_teleport = false;
        }
        // </FS:Trish>
    }
    // <FS:Trish>
    if (is_low)
    {
        recovery_timer.reset();
        hold_step_timer.reset(); // <FS:Trish/>
    }
    // </FS:Trish>

    // <FS:Trish> Settle floor. A bias that has to rise again soon after coming down came down too far: the
    // textures it let back in didn't fit. It used to head for 1 every time, so in a scene that needs a bias
    // above 1 it hunted (1.2 to 2.0 and back while sitting still), shrinking and reloading textures without
    // end. The level it came down to, plus a step, becomes a floor that lowering stops at. The floor is
    // tried a step lower after a minute on it with plenty of room, and forgotten after a teleport or a move
    // of more than 128 m, as the scene and what it needs change: a bias that can afford to come down does.
    {
        constexpr F32 FLOOR_STEP = 0.15f;         // one step of the applied bias
        constexpr F32 RISE_AFTER_LOWER = 30.f;    // seconds: a rise this soon after lowering counts
        constexpr F32 FLOOR_RELAX_SECONDS = 60.f; // on the floor with plenty of room this long: try lower
        constexpr F64 FLOOR_FORGET_DISTANCE = 128.0;
        static F32 s_floor = 1.f;
        static F32 s_last_lower_time = -1000.f;
        static bool s_was_lowering = false;
        static F32 s_lowest_since_rise = 1000.f;   // how far the last lowering went
        static LLFrameTimer s_floor_room_timer;
        static LLVector3d s_floor_pos;

        const F32 now = gFrameTimeSeconds;
        const LLVector3d agent_pos = gAgent.getPositionGlobal();
        if (s_floor > 1.f && (recent_teleport || dist_vec(agent_pos, s_floor_pos) > FLOOR_FORGET_DISTANCE))
        {
            LL_INFOS("FSTextureBias") << llformat("Texture bias settle floor %.2f forgotten (%s)", s_floor,
                                                  recent_teleport ? "teleport" : "moved away") << LL_ENDL;
            s_floor = 1.f;
        }

        const F32 moved = sDesiredDiscardBias - fs_bias_in;
        if (moved < 0.f)
        {
            // Lowering stops at the floor; a bias already below it (the floor was just raised) isn't pushed up
            if (fs_bias_in >= s_floor)
            {
                sDesiredDiscardBias = llmax(sDesiredDiscardBias, s_floor);
            }
            if (sDesiredDiscardBias < fs_bias_in)
            {
                s_was_lowering = true;
                s_last_lower_time = now;
                s_lowest_since_rise = llmin(s_lowest_since_rise, sDesiredDiscardBias);
            }
        }
        else if (moved > 0.f)
        {
            if (s_was_lowering && now - s_last_lower_time < RISE_AFTER_LOWER && s_lowest_since_rise < 1000.f)
            {
                const F32 floor = llclamp(s_lowest_since_rise + FLOOR_STEP, 1.f, 4.f);
                if (floor > s_floor + 0.01f)
                {
                    LL_INFOS("FSTextureBias") << llformat("Texture bias settle floor %.2f: it had to rise again %.0f s after coming down to %.2f",
                                                          floor, now - s_last_lower_time, s_lowest_since_rise) << LL_ENDL;
                    s_floor = floor;
                    s_floor_pos = agent_pos;
                }
            }
            s_was_lowering = false;
            s_lowest_since_rise = 1000.f;
        }

        // Sitting on the floor with plenty of room for a while: try a step lower
        // "plenty": below the soft zone with a quarter of the target to spare beyond it
        static LLCachedControl<F32> floor_soft_zone(gSavedSettings, "FSTextureBiasSoftZone", 0.1f);
        const F32 plenty = -llmax(llclamp((F32)floor_soft_zone, 0.f, 0.5f), 0.1f) - 0.25f;
        const bool on_floor = s_floor > 1.f && sDesiredDiscardBias <= s_floor + 0.01f;
        if (on_floor && !is_low && over_pct < plenty && isSystemMemoryRecovered())
        {
            if (s_floor_room_timer.getElapsedTimeF32() > FLOOR_RELAX_SECONDS)
            {
                s_floor = llmax(s_floor - FLOOR_STEP, 1.f);
                s_floor_room_timer.reset();
                LL_INFOS("FSTextureBias") << llformat("Texture bias settle floor lowered to %.2f: plenty of room for a minute", s_floor) << LL_ENDL;
            }
        }
        else
        {
            s_floor_room_timer.reset();
        }
    }
    // </FS:Trish>

    // <FS:Trish> FSObjectRetentionFollowsTextureBudget: the pressure before the backgrounded bias (5) is
    // applied, so a minimized viewer doesn't drop its out-of-view objects too
    {
        static LLCachedControl<F32> pressure_max_bias(gSavedSettings, "FSTextureMaxDiscardBias", 4.f);
        const F32 cap = llclamp((F32)pressure_max_bias, 4.f, 6.f);
        const F32 by_bias = (llclamp(sDesiredDiscardBias, 1.f, cap) - 1.f) / (cap - 1.f);
        sFSTexturePressure = llclamp(llmax(over_pct, by_bias), 0.f, 1.f);
    }
    // </FS:Trish>

    // set to max discard bias if the window has been backgrounded for a while
    static F32 last_desired_discard_bias = 1.f;
    static F32 last_texture_update_count_bias = 1.f;
    static bool was_backgrounded = false;
    static LLFrameTimer backgrounded_timer;
    static LLCachedControl<F32> minimized_discard_time(gSavedSettings, "TextureDiscardMinimizedTime", 1.f);
    static LLCachedControl<F32> backgrounded_discard_time(gSavedSettings, "TextureDiscardBackgroundedTime", 60.f);

    bool in_background = (gViewerWindow && !gViewerWindow->getWindow()->getVisible()) || !gFocusMgr.getAppHasFocus();
    bool is_minimized  = gViewerWindow && gViewerWindow->getWindow()->getMinimized() && in_background;
    if (in_background)
    {
        F32 discard_time = is_minimized ? minimized_discard_time : backgrounded_discard_time;
        if (discard_time > 0.f && backgrounded_timer.getElapsedTimeF32() > discard_time)
        {
            if (!was_backgrounded)
            {
                LL_INFOS() << "Viewer was " << (is_minimized ? "minimized" : "backgrounded") << " for " << discard_time
                           << "s, freeing up video memory." << LL_ENDL;

                last_desired_discard_bias = sDesiredDiscardBias;
                was_backgrounded = true;
            }
            sDesiredDiscardBias = 5.f;
        }
    }
    else
    {
        backgrounded_timer.reset();
        if (was_backgrounded)
        { // if the viewer was backgrounded
            LL_INFOS() << "Viewer is no longer backgrounded or minimized, resuming normal texture usage." << LL_ENDL;
            was_backgrounded = false;
            sDesiredDiscardBias = last_desired_discard_bias;
        }
    }

    // <FS:Trish> FSTextureMaxDiscardBias: above 4 the per texture limit goes deeper (see
    // fs_texture_bias_limit), so a crowd that still overfills video memory at 4 can shrink further
    //sDesiredDiscardBias = llclamp(sDesiredDiscardBias, 1.f, 4.f);
    static LLCachedControl<F32> max_bias_setting(gSavedSettings, "FSTextureMaxDiscardBias", 4.f);
    const F32 max_bias = llclamp((F32)max_bias_setting, 4.f, 6.f);
    sDesiredDiscardBias = llclamp(sDesiredDiscardBias, 1.f, max_bias); // backgrounded (5) included
    sFSBiasAtCap = sDesiredDiscardBias >= max_bias - 0.01f;
    // While the GPU pages, a texture shrunk for memory in the last 30 s keeps what it shows (updateFetch);
    // it used to hold at the cap with little room too, and with the inflow now following the room
    // (FSPerfTextureUploadFullRoomMB) that only kept visible textures blurry
    sFSHoldSharpening = fs_paging;
    // Every 30 s while the bias is up: where it is and how full video memory is
    {
        static LLFrameTimer s_bias_log_timer;
        if (sDesiredDiscardBias > 1.f && s_bias_log_timer.getElapsedTimeF32() > 30.f)
        {
            s_bias_log_timer.reset();
            LL_INFOS("FSTextureBias") << llformat("Texture discard bias %.2f (cap %.1f), video memory %.0f of %.0f MB used",
                                                  sDesiredDiscardBias, max_bias, sVRAMUsedMegabytes, sVRAMTargetMegabytes) << LL_ENDL;
            // At the cap: what is holding the memory. Not only when over the target: held at the cap, usage
            // sits just under it, and that is when it matters what the bias can't shrink.
            if (sDesiredDiscardBias >= max_bias - 0.01f)
            {
                LL_INFOS("FSTextureBias") << (sVRAMUsedMegabytes > sVRAMTargetMegabytes ? "At the cap and over target: " : "At the cap: ")
                                          << fs_texture_memory_breakdown() << LL_ENDL;
            }
        }
    }
    fsVertexMemoryTick(); // <FS:Trish/> FSVertexMemory, FSVBOPoolTightKeepSeconds, FSGDDArenaReleaseFreed
    FSVRAMPaging::tick(); // <FS:Trish/> FSVRAMPagingRecovery, FSVRAMSupersampleGuard
    // </FS:Trish>

    // <FS:Trish> Backgrounded or minimized, memory is handed back whatever the headroom
    sFSVRAMTight = (vram_tight && !fs_hold_bias) || was_backgrounded; // FSRenderMovingTextureBiasHold: nothing shrunk while moving
    // </FS:Trish>

    // <FS:Trish> Textures see the bias in steps. Their thresholds (on and off screen resets, the
    // vsize divisor, the downscale test) are hard cut-offs, so a bias drifting slowly across one
    // flipped thousands of textures at once, and drifting back flipped them back. Back at 1 it
    // follows at once, as that is where everything is allowed full resolution.
    {
        constexpr F32 BIAS_STEP = 0.15f;
        static F32 s_applied_bias = 1.f;
        // Once the state has settled for a while the applied bias catches up with it, otherwise
        // it could sit up to a step away from it indefinitely
        constexpr F32 SETTLE_TIME = 2.f;
        constexpr F32 SETTLE_EPSILON = 0.01f;
        static F32 s_settle_ref = 1.f;
        static LLFrameTimer s_settle_timer;
        s_bias_state = sDesiredDiscardBias;
        if (fabsf(s_bias_state - s_settle_ref) > SETTLE_EPSILON)
        {
            s_settle_ref = s_bias_state;
            s_settle_timer.reset();
        }
        if (s_bias_state <= 1.f || s_bias_state >= max_bias || fabsf(s_bias_state - s_applied_bias) >= BIAS_STEP // <FS:Trish/>
            || s_settle_timer.getElapsedTimeF32() > SETTLE_TIME)
        {
            // FSRenderMovingTextureBiasHold: no step up while moving; it is applied once still
            if (fs_hold_bias && !was_backgrounded && s_bias_state > s_applied_bias)
            {
                fs_bias_held = true;
            }
            else
            {
                s_applied_bias = s_bias_state;
            }
        }
        // FSRenderMotionStats
        if (fs_bias_held)
        {
            FSMoving::stats().mBiasHoldSeconds += gFrameIntervalSeconds.value();
        }
        sDesiredDiscardBias = s_applied_bias;
    }
    // </FS:Trish>

    // <FS:Trish> Only a real rise restarts the faster update pass; the soft zone raises the
    // bias a little every frame, which kept it running permanently
    //if (last_texture_update_count_bias < sDesiredDiscardBias)
    if (last_texture_update_count_bias + 0.1f <= sDesiredDiscardBias)
    // </FS:Trish>
    {
        // bias increased, reset texture update counter to
        // let updates happen at an increased rate.
        last_texture_update_count_bias = sDesiredDiscardBias;
        sBiasTexturesUpdated = 0;
    }
    else if (last_texture_update_count_bias > sDesiredDiscardBias + 0.1f)
    {
        // bias decreased, 0.1f is there to filter out small fluctuations
        // and not reset sBiasTexturesUpdated too often.
        // Bias jumps to 1.5 at low memory, so getting stuck at 1.1 is not
        // a problem.
        last_texture_update_count_bias = sDesiredDiscardBias;
    }

    // <FS:Trish> Camera mode changes and teleports are logged with the video memory state
    {
        static S32 s_last_camera_mode = -1;
        const F64 now = LLTimer::getTotalSeconds();
        const S32 camera_mode = (S32)gAgentCamera.getCameraMode();
        // Camera mode changes are logged with the video memory state, then again 3 and 10 s later with
        // the frame time since, so a slowdown after entering or leaving mouselook shows what changed
        static S32 s_log_stage = -1;    // next follow-up: 0 at 3 s, 1 at 10 s, -1 none
        static F64 s_frame_sum = 0.0;
        static U32 s_frame_count = 0;
        auto log_view_state = [&](const char* what)
        {
            const F32 tracked_mb = (F32)((LLImageGL::getTextureBytesAllocated() + LLVertexBuffer::getBytesAllocated()) / 1024.0 / 1024.0);
            static LLCachedControl<bool> limit_fps(gSavedSettings, "FSLimitFramerate", false);
            LL_INFOS("FSTextureBias") << what << llformat(": %d MB free (reserve %.0f), textures and buffers %.0f MB, target %.0f MB, bias %.2f, %s, inflow %.2f; app focus %d, frame limit %d; %.1f ms a frame over %u frames",
                                                          live_vram_free, fs_live_reserve, tracked_mb, sVRAMTargetMegabytes, sDesiredDiscardBias,
                                                          fs_paging ? "paging" : "not paging", FSTextureInflow::sScale.load(std::memory_order_relaxed),
                                                          (S32)gFocusMgr.getAppHasFocus(), (S32)limit_fps(),
                                                          s_frame_count > 0 ? s_frame_sum * 1000.0 / (F64)s_frame_count : 0.0, s_frame_count) << LL_ENDL;
            s_frame_sum = 0.0;
            s_frame_count = 0;
        };
        if (camera_mode != s_last_camera_mode)
        {
            if (s_last_camera_mode >= 0)
            {
                log_view_state(llformat("Camera mode %d -> %d", s_last_camera_mode, camera_mode).c_str());
                s_log_stage = 0;
            }
        }
        else if (s_log_stage >= 0 && now - fs_view_switch_time > (s_log_stage == 0 ? 3.0 : 10.0))
        {
            log_view_state(s_log_stage == 0 ? "3 s after the camera mode change" : "10 s after the camera mode change");
            s_log_stage = s_log_stage == 0 ? 1 : -1;
        }
        s_frame_sum += gFrameIntervalSeconds.value();
        ++s_frame_count;
        if (camera_mode != s_last_camera_mode || gAgent.getTeleportState() != LLAgent::TELEPORT_NONE)
        {
            s_last_camera_mode = camera_mode;
            fs_view_switch_time = now;
        }
    }
    // </FS:Trish>

    // <FS:Trish> FSPerfTextureUploadFullRoomMB: decoded textures reach the GPU as fast as the texture thread
    // uploads them and the decode pool decodes them, and 16 decoders filled 12 GB in the first minute after
    // login, faster than the free figure (read every 0.25-1 s) and the bias could follow. The inflow follows
    // the room left above the reserve: the full rate with FSPerfTextureUploadFullRoomMB or more free above
    // it, an eighth of it with 512 MB or less, and none while the GPU is paging. The decode pool runs
    // fewer decodes at once in step, so the decoded images don't pile up in memory waiting to upload.
    {
        static LLCachedControl<U32> full_room(gSavedSettings, "FSPerfTextureUploadFullRoomMB", 4096);
        constexpr F32 MIN_SCALE = 0.125f;
        constexpr F32 NO_ROOM_MB = 512.f;
        const bool live = fs_live_reserve > 0.f && live_vram_free >= 0;
        const F32 room = live ? (F32)live_vram_free - fs_live_reserve : sFreeVRAMMegabytes;
        F32 scale = 1.f;
        if (fs_paging)
        {
            scale = 0.f;
        }
        else if ((F32)full_room() > NO_ROOM_MB)
        {
            scale = llclamp((room - NO_ROOM_MB) / ((F32)full_room() - NO_ROOM_MB), MIN_SCALE, 1.f);
        }
        FSTextureInflow::sScale.store(scale, std::memory_order_relaxed);
        sFSInflowScale = scale; // texture console
        if (LLImageDecodeThread* decoder = LLAppViewer::getImageDecodeThread())
        {
            const U32 width = (U32)decoder->getWidth();
            const U32 running = fs_paging ? 1U : llmax(2U, (U32)ll_round(width * scale));
            LLImageDecodeThread::setMaxRunning(llmin(running, llmax(width, 1U)));
        }
    }
    // </FS:Trish>

    LLViewerTexture::sFreezeImageUpdates = false;
}

//static
U32Megabytes LLViewerTexture::getFreeSystemMemory()
{
    static LLFrameTimer timer;
    static U32Megabytes physical_res = U32Megabytes(U32_MAX);

    if (timer.getElapsedTimeF32() < MEMORY_CHECK_WAIT_TIME) //call this once per second.
    {
        return physical_res;
    }

    timer.reset();

    LLMemory::updateMemoryInfo();
    physical_res = LLMemory::getAvailableMemKB();
    return physical_res;
}

// <FS:Beq> [FIRE-36494] Track Windows commit pressure independently of physical memory.
#if LL_WINDOWS
U32Megabytes getFreeCommitMemory()
{
    static LLFrameTimer timer;
    static U32Megabytes commit_res = U32Megabytes(U32_MAX);

    if (timer.getElapsedTimeF32() < MEMORY_CHECK_WAIT_TIME) //call this once per second.
    {
        return commit_res;
    }

    timer.reset();

    MEMORYSTATUSEX state = {};
    state.dwLength = sizeof(state);
    if (GlobalMemoryStatusEx(&state))
    {
        // ullAvailPageFile is available commit for this process, not just free pagefile.sys space.
        commit_res = U32Megabytes::convert(U64Bytes(state.ullAvailPageFile));
    }

    return commit_res;
}
#endif
// </FS:Beq>

S32Megabytes get_render_free_main_memory_treshold()
{
    static LLCachedControl<U32> min_free_main_memory(gSavedSettings, "RenderMinFreeMainMemoryThreshold", 512);
    const U32Megabytes MIN_FREE_MAIN_MEMORY(min_free_main_memory);
    return MIN_FREE_MAIN_MEMORY;
}

// <FS:Beq> [FIRE-36494] Small memory allocation fail bugsplat reporting improvement
#if LL_WINDOWS
S32Megabytes get_render_free_commit_memory_threshold()
{
    static LLCachedControl<U32> min_free_commit_memory(gSavedSettings, "RenderMinFreeCommitMemoryThresholdMB", 512);
    const U32Megabytes MIN_FREE_COMMIT_MEMORY(min_free_commit_memory);
    return MIN_FREE_COMMIT_MEMORY;
}
#endif
// </FS:Beq>

//static
bool LLViewerTexture::isSystemMemoryLow()
{
    // <FS:Beq> [FIRE-36494] Include Windows commit pressure.
    // return getFreeSystemMemory() < get_render_free_main_memory_treshold();
    const bool physical_low = getFreeSystemMemory() < get_render_free_main_memory_treshold();

#if LL_WINDOWS
    const bool commit_low = getFreeCommitMemory() < get_render_free_commit_memory_threshold();
    return physical_low || commit_low;
#else
    return physical_low;
#endif
    // </FS:Beq>
}

//static
bool LLViewerTexture::isSystemMemoryCritical()
{
    // <FS:Beq> [FIRE-36494] Include Windows commit pressure.
    // return getFreeSystemMemory() < get_render_free_main_memory_treshold() / 2;
    const bool physical_critical = getFreeSystemMemory() < get_render_free_main_memory_treshold() / 2;

#if LL_WINDOWS
    const bool commit_critical = getFreeCommitMemory() < get_render_free_commit_memory_threshold() / 2;
    return physical_critical || commit_critical;
#else
    return physical_critical;
#endif
    // </FS:Beq>
}

// <FS:Beq> [FIRE-36494] Require physical and commit memory to recover on Windows.
//static
bool LLViewerTexture::isSystemMemoryRecovered()
{
    // Leave breathing room above the low-memory thresholds before restoring texture quality.
    const S32Megabytes margin(100);
    const bool physical_recovered =
        getFreeSystemMemory() > get_render_free_main_memory_treshold() + margin;

#if LL_WINDOWS
    return physical_recovered &&
        getFreeCommitMemory() > get_render_free_commit_memory_threshold() + margin;
#else
    return physical_recovered;
#endif
}
// </FS:Beq>

//end of static functions
//-------------------------------------------------------------------------------------------
const U32 LLViewerTexture::sCurrentFileVersion = 1;

LLViewerTexture::LLViewerTexture(bool usemipmaps) :
    LLGLTexture(usemipmaps)
{
    init(true);

    mID.generate();
    sImageCount++;
}

LLViewerTexture::LLViewerTexture(const LLUUID& id, bool usemipmaps) :
    LLGLTexture(usemipmaps),
    mID(id)
{
    init(true);

    sImageCount++;
}

LLViewerTexture::LLViewerTexture(const U32 width, const U32 height, const U8 components, bool usemipmaps)  :
    LLGLTexture(width, height, components, usemipmaps)
{
    init(true);

    mID.generate();
    sImageCount++;
}

LLViewerTexture::LLViewerTexture(const LLImageRaw* raw, bool usemipmaps) :
    LLGLTexture(raw, usemipmaps)
{
    init(true);

    mID.generate();
    sImageCount++;
}

LLViewerTexture::~LLViewerTexture()
{
    // LL_DEBUGS("Avatar") << mID << LL_ENDL;
    cleanup();
    sImageCount--;
}

// virtual
void LLViewerTexture::init(bool firstinit)
{
    mMaxVirtualSize = 0.f;
    // <FS:Trish> Scene (face) demand and explicit demand tracked apart, see updateSceneTextureStats
    mAdditionalVirtualSize = 0.f;
    mAdditionalStatsTime = sCurrentTime;
    mSceneVirtualSize = 0.f;
    mSceneStatsTime = sCurrentTime;
    mHadSceneFaces = false;
    // </FS:Trish>
    mMaxVirtualSizeResetInterval = 1;
    mMaxVirtualSizeResetCounter = mMaxVirtualSizeResetInterval;
    mParcelMedia = NULL;

    memset(&mNumVolumes, 0, sizeof(U32)* LLRender::NUM_VOLUME_TEXTURE_CHANNELS);
    mVolumeList[LLRender::LIGHT_TEX].clear();
    mVolumeList[LLRender::SCULPT_TEX].clear();

    for (U32 i = 0; i < LLRender::NUM_TEXTURE_CHANNELS; i++)
    {
        mNumFaces[i] = 0;
        mFaceList[i].clear();
    }

    mMainQueue  = LL::WorkQueue::getInstance("mainloop");
    mImageQueue = LL::WorkQueue::getInstance("LLImageGL");
}

//virtual
S8 LLViewerTexture::getType() const
{
    return LLViewerTexture::LOCAL_TEXTURE;
}

void LLViewerTexture::cleanup()
{
    if (LLAppViewer::getTextureFetch())
    {
        LLAppViewer::getTextureFetch()->updateRequestPriority(mID, 0.f);
    }

    mFaceList[LLRender::DIFFUSE_MAP].clear();
    mFaceList[LLRender::NORMAL_MAP].clear();
    mFaceList[LLRender::SPECULAR_MAP].clear();
    mVolumeList[LLRender::LIGHT_TEX].clear();
    mVolumeList[LLRender::SCULPT_TEX].clear();
}

// virtual
void LLViewerTexture::dump()
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;
    LLGLTexture::dump();

    LL_INFOS() << "LLViewerTexture"
            << " mID " << mID
            << LL_ENDL;
}

void LLViewerTexture::setBoostLevel(S32 level)
{
    if(mBoostLevel != level)
    {
        mBoostLevel = level;
        if(mBoostLevel != LLViewerTexture::BOOST_NONE &&
            mBoostLevel != LLViewerTexture::BOOST_SELECTED &&
            mBoostLevel != LLViewerTexture::BOOST_ICON &&
            mBoostLevel != LLViewerTexture::BOOST_THUMBNAIL)
        {
            setNoDelete();
        }
    }

    // strongly encourage anything boosted to load at full res
    if (mBoostLevel >= LLViewerTexture::BOOST_HIGH)
    {
        mMaxVirtualSize = 2048.f * 2048.f;
    }
}

bool LLViewerTexture::isActiveFetching()
{
    return false;
}

bool LLViewerTexture::bindDebugImage(const S32 stage)
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;
    if (stage < 0) return false;

    bool res = true;
    if (LLViewerTexture::sCheckerBoardImagep.notNull() && (this != LLViewerTexture::sCheckerBoardImagep.get()))
    {
        res = gGL.getTexUnit(stage)->bind(LLViewerTexture::sCheckerBoardImagep);
    }

    if(!res)
    {
        return bindDefaultImage(stage);
    }

    return res;
}

bool LLViewerTexture::bindDefaultImage(S32 stage)
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;
    if (stage < 0) return false;

    bool res = true;
    if (LLViewerFetchedTexture::sDefaultImagep.notNull() && (this != LLViewerFetchedTexture::sDefaultImagep.get()))
    {
        // use default if we've got it
        res = gGL.getTexUnit(stage)->bind(LLViewerFetchedTexture::sDefaultImagep);
    }
    if (!res && LLViewerTexture::sNullImagep.notNull() && (this != LLViewerTexture::sNullImagep))
    {
        res = gGL.getTexUnit(stage)->bind(LLViewerTexture::sNullImagep);
    }
    if (!res)
    {
        LL_WARNS() << "LLViewerTexture::bindDefaultImage failed." << LL_ENDL;
    }
    stop_glerror();

    LLTexturePipelineTester* tester = (LLTexturePipelineTester*)LLMetricPerformanceTesterBasic::getTester(sTesterName);
    if (tester)
    {
        tester->updateGrayTextureBinding();
    }
    return res;
}

//virtual
bool LLViewerTexture::isMissingAsset()const
{
    return false;
}

//virtual
void LLViewerTexture::forceImmediateUpdate()
{
}

void LLViewerTexture::addTextureStats(F32 virtual_size, bool needs_gltexture) const
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;
    if(needs_gltexture)
    {
        mNeedsGLTexture = true;
    }

    virtual_size = llmin(virtual_size, LLViewerFetchedTexture::sMaxVirtualSize);

    // <FS:Trish> Explicit demand (UI, projectors, etc.), a 2 s peak kept apart from the faces' demand
    if (sCurrentTime - mAdditionalStatsTime > 2.f)
    {
        mAdditionalVirtualSize = 0.f;
        mAdditionalStatsTime = sCurrentTime;
    }
    mAdditionalVirtualSize = llmax(mAdditionalVirtualSize, virtual_size);
    // </FS:Trish>

    if (virtual_size > mMaxVirtualSize)
    {
        mMaxVirtualSize = virtual_size;
    }
}

void LLViewerTexture::resetTextureStats()
{
    mMaxVirtualSize = 0.0f;
    // <FS:Trish> Scene and explicit demand
    mAdditionalVirtualSize = 0.f;
    mSceneVirtualSize = 0.f;
    // </FS:Trish>
    mMaxVirtualSizeResetCounter = 0;
}

//virtual
F32 LLViewerTexture::getMaxVirtualSize()
{
    return mMaxVirtualSize;
}

//virtual
void LLViewerTexture::setKnownDrawSize(S32 width, S32 height)
{
    //nothing here.
}

//virtual
void LLViewerTexture::addFace(U32 ch, LLFace* facep)
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;
    llassert(ch < LLRender::NUM_TEXTURE_CHANNELS);

    if(mNumFaces[ch] >= mFaceList[ch].size())
    {
        mFaceList[ch].resize(2 * mNumFaces[ch] + 1);
    }
    mFaceList[ch][mNumFaces[ch]] = facep;
    facep->setIndexInTex(ch, mNumFaces[ch]);
    mNumFaces[ch]++;
    // <FS:Trish> See updateSceneTextureStats
    mHadSceneFaces = true;
    // </FS:Trish>
    mFSFacelessSince = -1.f; // <FS:Trish/> FSTextureReleaseFaceless
    mLastFaceListUpdateTimer.reset();
    // <FS:Trish> FSRenderTextureCompress: what it is used as
    if (mGLTexturep.notNull())
    {
        // PBR faces bind their material's maps here too: base colour and emissive are colour, the GLTF normal a normal map,
        // the metallic-roughness map an ORM map.
        // Channel 1 is the legacy normal map on faces (ALTERNATE_DIFFUSE_MAP shares it, only for the sky's sun and moon):
        // data, as its alpha holds the environment intensity
        U8 role = LLImageGL::FS_ROLE_DATA;
        if (ch == LLRender::DIFFUSE_MAP || ch == LLRender::BASECOLOR_MAP || ch == LLRender::EMISSIVE_MAP)
        {
            role = LLImageGL::FS_ROLE_COLOR;
        }
        else if (ch == LLRender::GLTF_NORMAL_MAP)
        {
            role = LLImageGL::FS_ROLE_NORMAL;
        }
        else if (ch == LLRender::METALLIC_ROUGHNESS_MAP)
        {
            role = LLImageGL::FS_ROLE_ORM;
        }
        mGLTexturep->fsAddRole(role);
    }
    // </FS:Trish>
}

//virtual
void LLViewerTexture::removeFace(U32 ch, LLFace* facep)
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;
    llassert(ch < LLRender::NUM_TEXTURE_CHANNELS);

    if(mNumFaces[ch] > 1)
    {
        S32 index = facep->getIndexInTex(ch);
        llassert(index < (S32)mFaceList[ch].size());
        llassert(index < (S32)mNumFaces[ch]);
        mFaceList[ch][index] = mFaceList[ch][--mNumFaces[ch]];
        mFaceList[ch][index]->setIndexInTex(ch, index);
    }
    else
    {
        mFaceList[ch].clear();
        mNumFaces[ch] = 0;
    }
    mLastFaceListUpdateTimer.reset();
}

S32 LLViewerTexture::getTotalNumFaces() const
{
    S32 ret = 0;

    for (U32 i = 0; i < LLRender::NUM_TEXTURE_CHANNELS; ++i)
    {
        ret += mNumFaces[i];
    }

    return ret;
}

S32 LLViewerTexture::getNumFaces(U32 ch) const
{
    llassert(ch < LLRender::NUM_TEXTURE_CHANNELS);
    return ch < LLRender::NUM_TEXTURE_CHANNELS ? mNumFaces[ch] : 0;
}


//virtual
void LLViewerTexture::addVolume(U32 ch, LLVOVolume* volumep)
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;
    if (mNumVolumes[ch] >= mVolumeList[ch].size())
    {
        mVolumeList[ch].resize(2 * mNumVolumes[ch] + 1);
    }
    mVolumeList[ch][mNumVolumes[ch]] = volumep;
    volumep->setIndexInTex(ch, mNumVolumes[ch]);
    mNumVolumes[ch]++;
    mLastVolumeListUpdateTimer.reset();
}

//virtual
void LLViewerTexture::removeVolume(U32 ch, LLVOVolume* volumep)
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;
    if (mNumVolumes[ch] > 1)
    {
        S32 index = volumep->getIndexInTex(ch);
        llassert(index < (S32)mVolumeList[ch].size());
        llassert(index < (S32)mNumVolumes[ch]);
        mVolumeList[ch][index] = mVolumeList[ch][--mNumVolumes[ch]];
        mVolumeList[ch][index]->setIndexInTex(ch, index);
    }
    else
    {
        mVolumeList[ch].clear();
        mNumVolumes[ch] = 0;
    }
    mLastVolumeListUpdateTimer.reset();
}

S32 LLViewerTexture::getNumVolumes(U32 ch) const
{
    return mNumVolumes[ch];
}

void LLViewerTexture::reorganizeFaceList()
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;
    static const F32 MAX_WAIT_TIME = 20.f; // seconds
    static const U32 MAX_EXTRA_BUFFER_SIZE = 4;

    if(mLastFaceListUpdateTimer.getElapsedTimeF32() < MAX_WAIT_TIME)
    {
        return;
    }

    for (U32 i = 0; i < LLRender::NUM_TEXTURE_CHANNELS; ++i)
    {
        if(mNumFaces[i] + MAX_EXTRA_BUFFER_SIZE > mFaceList[i].size())
    {
        return;
    }

        mFaceList[i].erase(mFaceList[i].begin() + mNumFaces[i], mFaceList[i].end());
    }

    mLastFaceListUpdateTimer.reset();
}

void LLViewerTexture::reorganizeVolumeList()
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;
    static const F32 MAX_WAIT_TIME = 20.f; // seconds
    static const U32 MAX_EXTRA_BUFFER_SIZE = 4;


    for (U32 i = 0; i < LLRender::NUM_VOLUME_TEXTURE_CHANNELS; ++i)
    {
        if (mNumVolumes[i] + MAX_EXTRA_BUFFER_SIZE > mVolumeList[i].size())
        {
            return;
        }
    }

    if(mLastVolumeListUpdateTimer.getElapsedTimeF32() < MAX_WAIT_TIME)
    {
        return;
    }

    mLastVolumeListUpdateTimer.reset();
    for (U32 i = 0; i < LLRender::NUM_VOLUME_TEXTURE_CHANNELS; ++i)
    {
        mVolumeList[i].erase(mVolumeList[i].begin() + mNumVolumes[i], mVolumeList[i].end());
    }
}

bool LLViewerTexture::isLargeImage()
{
    return  (S32)mTexelsPerImage > LLViewerTexture::sMinLargeImageSize;
}

bool LLViewerTexture::isInvisiprim() const
{
    return isInvisiprim(mID);
}

//static
bool LLViewerTexture::isInvisiprim(const LLUUID& id)
{
    return (id == sInvisiprimTexture1) || (id == sInvisiprimTexture2);
}

//virtual
void LLViewerTexture::updateBindStatsForTester()
{
    LLTexturePipelineTester* tester = (LLTexturePipelineTester*)LLMetricPerformanceTesterBasic::getTester(sTesterName);
    if (tester)
    {
        tester->updateTextureBindingStats(this);
    }
}

//----------------------------------------------------------------------------------------------
//end of LLViewerTexture
//----------------------------------------------------------------------------------------------

const std::string& fttype_to_string(const FTType& fttype)
{
    static const std::string ftt_unknown("FTT_UNKNOWN");
    static const std::string ftt_default("FTT_DEFAULT");
    static const std::string ftt_server_bake("FTT_SERVER_BAKE");
    static const std::string ftt_host_bake("FTT_HOST_BAKE");
    static const std::string ftt_map_tile("FTT_MAP_TILE");
    static const std::string ftt_local_file("FTT_LOCAL_FILE");
    static const std::string ftt_error("FTT_ERROR");
    switch(fttype)
    {
        case FTT_UNKNOWN: return ftt_unknown; break;
        case FTT_DEFAULT: return ftt_default; break;
        case FTT_SERVER_BAKE: return ftt_server_bake; break;
        case FTT_HOST_BAKE: return ftt_host_bake; break;
        case FTT_MAP_TILE: return ftt_map_tile; break;
        case FTT_LOCAL_FILE: return ftt_local_file; break;
    }
    return ftt_error;
}

//----------------------------------------------------------------------------------------------
//start of LLViewerFetchedTexture
//----------------------------------------------------------------------------------------------

//static
LLViewerFetchedTexture* LLViewerFetchedTexture::getSmokeImage()
{
    if (sSmokeImagep.isNull())
    {
        sSmokeImagep = LLViewerTextureManager::getFetchedTexture(IMG_SMOKE);
    }

    sSmokeImagep->addTextureStats(1024.f * 1024.f);

    return sSmokeImagep;
}

LLViewerFetchedTexture::LLViewerFetchedTexture(const LLUUID& id, FTType f_type, const LLHost& host, bool usemipmaps)
    : LLViewerTexture(id, usemipmaps),
    mTargetHost(host)
{
    init(true);
    mFTType = f_type;
    if (mFTType == FTT_HOST_BAKE)
    {
        // <FS:Ansariel> [Legacy Bake]
        //LL_WARNS() << "Unsupported fetch type " << mFTType << LL_ENDL;
        mCanUseHTTP = false;
        // </FS:Ansariel> [Legacy Bake]
    }
    generateGLTexture();
}

LLViewerFetchedTexture::LLViewerFetchedTexture(const LLImageRaw* raw, FTType f_type, bool usemipmaps)
    : LLViewerTexture(raw, usemipmaps)
{
    init(true);
    mFTType = f_type;
}

LLViewerFetchedTexture::LLViewerFetchedTexture(const std::string& url, FTType f_type, const LLUUID& id, bool usemipmaps)
    : LLViewerTexture(id, usemipmaps),
    mUrl(url)
{
    init(true);
    mFTType = f_type;
    generateGLTexture();
}

void LLViewerFetchedTexture::init(bool firstinit)
{
    mOrigWidth = 0;
    mOrigHeight = 0;
    mHasAux = false;
    mNeedsAux = false;
    mLastWorkerDiscardLevel = -1;
    mRequestedDiscardLevel = -1;
    // <FS:Trish> The desired discard last sent with a request, so a lower demand reaches the worker
    mLastRequestedDesiredDiscard = -1;
    // </FS:Trish>
    mRequestedDownloadPriority = 0.f;
    mFullyLoaded = false;
    mCanUseHTTP = true;
    mDesiredDiscardLevel = MAX_DISCARD_LEVEL + 1;
    mMinDesiredDiscardLevel = MAX_DISCARD_LEVEL + 1;

    mDecodingAux = false;

    mKnownDrawWidth = 0;
    mKnownDrawHeight = 0;
    mKnownDrawSizeChanged = false;

    if (firstinit)
    {
        mInImageList = 0;
    }

    // Only set mIsMissingAsset true when we know for certain that the database
    // does not contain this image.
    mIsMissingAsset = false;

    mLoadedCallbackDesiredDiscardLevel = S8_MAX;
    mPauseLoadedCallBacks = false;

    mNeedsCreateTexture = false;

    mIsRawImageValid = false;
    mRawDiscardLevel = INVALID_DISCARD_LEVEL;
    mMinDiscardLevel = 0;

    mHasFetcher = false;
    mIsFetching = false;
    mFetchState = 0;
    mFetchPriority = 0;
    mDownloadProgress = 0.f;
    mFetchDeltaTime = 999999.f;
    mRequestDeltaTime = 0.f;
    mForSculpt = false;
    mIsFetched = false;
    mInFastCacheList = false;

    mSavedRawImage = NULL;
    mForceToSaveRawImage  = false;
    mSaveRawImage = false;
    mSavedRawDiscardLevel = -1;
    mDesiredSavedRawDiscardLevel = -1;
    mLastReferencedSavedRawImageTime = 0.0f;
    mKeptSavedRawImageTime = 0.f;
    mLastCallBackActiveTime = 0.f;
    mForceCallbackFetch = false;

    mFTType = FTT_UNKNOWN;
}

LLViewerFetchedTexture::~LLViewerFetchedTexture()
{
    assert_main_thread();
    // <FS:Trish> Leave the texture list's fetching set
    if (mIsFetching)
    {
        gTextureList.onTextureFetchingChanged(this, false);
    }
    // </FS:Trish>
    //*NOTE getTextureFetch can return NULL when Viewer is shutting down.
    // This is due to LLWearableList is singleton and is destroyed after
    // LLAppViewer::cleanup() was called. (see ticket EXT-177)
    if (mHasFetcher && LLAppViewer::getTextureFetch())
    {
        LLAppViewer::getTextureFetch()->deleteRequest(getID(), true);
    }
    cleanup();
}

//virtual
S8 LLViewerFetchedTexture::getType() const
{
    return LLViewerTexture::FETCHED_TEXTURE;
}

FTType LLViewerFetchedTexture::getFTType() const
{
    return mFTType;
}

void LLViewerFetchedTexture::cleanup()
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;
    for(callback_list_t::iterator iter = mLoadedCallbackList.begin();
        iter != mLoadedCallbackList.end(); )
    {
        LLLoadedCallbackEntry *entryp = *iter++;
        // We never finished loading the image.  Indicate failure.
        // Note: this allows mLoadedCallbackUserData to be cleaned up.
        entryp->mCallback( false, this, NULL, NULL, 0, true, entryp->mUserData );
        entryp->removeTexture(this);
        delete entryp;
    }
    mLoadedCallbackList.clear();
    mNeedsAux = false;

    // Clean up image data
    destroyRawImage();
    mSavedRawImage = NULL;
    mSavedRawDiscardLevel = -1;
}

//access the fast cache
void LLViewerFetchedTexture::loadFromFastCache()
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;
    if(!mInFastCacheList)
    {
        return; //no need to access the fast cache.
    }
    // <FS:Trish> FSPerfDiskThread: read on the disk thread, applied on the main thread
    if (FSDiskThread::isEnabled())
    {
        if (mFSFastCachePending)
        {
            return;
        }
        struct FastCacheRead
        {
            LLPointer<LLImageRaw> mRaw;
            S32 mDiscard = 0;
            F32 mSeconds = 0.f;
        };
        auto result = std::make_shared<FastCacheRead>();
        LLPointer<LLViewerFetchedTexture> self = this;
        const LLUUID id = getID();
        mFSFastCachePending = true;
        const bool posted = FSDiskThread::post(
            [id, result]()
            {
                LLTimer timer;
                result->mRaw = LLAppViewer::getTextureCache()->readFromFastCache(id, result->mDiscard);
                result->mSeconds = timer.getElapsedTimeF32();
            },
            [self, result]()
            {
                LLViewerFetchedTexture* tex = self.get();
                tex->mFSFastCachePending = false;
                if (!tex->mInFastCacheList)
                {
                    return;     // reset meanwhile
                }
                tex->mInFastCacheList = false;
                add(LLTextureFetch::sCacheAttempt, 1.0);
                tex->fsApplyFastCacheRaw(result->mRaw, result->mDiscard, result->mSeconds);
            });
        if (posted)
        {
            return;
        }
        mFSFastCachePending = false;
    }
    // </FS:Trish>

    mInFastCacheList = false;

    add(LLTextureFetch::sCacheAttempt, 1.0);

    LLTimer fastCacheTimer;
    // <FS:Trish> FSPerfDiskThread: the rest is fsApplyFastCacheRaw, shared with the disk thread's reads
    //mRawImage = LLAppViewer::getTextureCache()->readFromFastCache(getID(), mRawDiscardLevel);
    S32 discard = 0;
    LLPointer<LLImageRaw> raw = LLAppViewer::getTextureCache()->readFromFastCache(getID(), discard);
    fsApplyFastCacheRaw(raw, discard, fastCacheTimer.getElapsedTimeF32());
}

// FSPerfDiskThread: what loadFromFastCache did with a fast cache read. Main thread.
void LLViewerFetchedTexture::fsApplyFastCacheRaw(LLPointer<LLImageRaw> raw, S32 discard, F32 read_seconds)
{
    if (raw.notNull())
    {
        mRawImage = raw;
        mRawDiscardLevel = discard;
    }
    else
    {
        mRawImage = nullptr;
    }
    // </FS:Trish>
    if(mRawImage.notNull())
    {
        // <FS:Trish> FSPerfDiskThread
        //F32 cachReadTime = fastCacheTimer.getElapsedTimeF32();
        F32 cachReadTime = read_seconds;
        // </FS:Trish>

        add(LLTextureFetch::sCacheHit, 1.0);
        record(LLTextureFetch::sCacheHitRate, LLUnits::Ratio::fromValue(1));
        sample(LLTextureFetch::sCacheReadLatency, cachReadTime);

        mFullWidth = mRawImage->getWidth() << mRawDiscardLevel;
        mFullHeight = mRawImage->getHeight() << mRawDiscardLevel;
        setTexelsPerImage();

        if(mFullWidth > MAX_IMAGE_SIZE || mFullHeight > MAX_IMAGE_SIZE)
        {
            //discard all oversized textures.
            destroyRawImage();
            LL_WARNS() << "oversized, setting as missing" << LL_ENDL;
            setIsMissingAsset();
            mRawDiscardLevel = INVALID_DISCARD_LEVEL;
        }
        else
        {
            if (mBoostLevel == LLGLTexture::BOOST_ICON)
            {
                // We are loading from fast cache, which contains 16x16 images, this check won't pass.
                // it is here in case fast cache changes and for documentation.
                S32 expected_width = llmax(mKnownDrawWidth, DEFAULT_ICON_DIMENSIONS);
                S32 expected_height = llmax(mKnownDrawHeight, DEFAULT_ICON_DIMENSIONS);
                if (mRawImage && (mRawImage->getWidth() > expected_width || mRawImage->getHeight() > expected_height))
                {
                    // Scale oversized icon, no need to give more work to gl
                    // Since we got mRawImage from fast cache on this thread, no point making a copy.
                    //
                    // BOOST_ICON gets scaling because profile icons can have a bunch of different formats, not just j2c
                    // Might need another pass to use discard for j2c and scaling for everything else.
                    mRawImage->scale(expected_width, expected_height);
                }
            }

            if (mBoostLevel == LLGLTexture::BOOST_THUMBNAIL)
            {
                // We are loading from fast cache, which contains 16x16 images, this check won't pass.
                // it is here in case fast cache changes and for documentation.
                if (mRawImage
                    && (mRawImage->getWidth() > DEFAULT_THUMBNAIL_DIMENSIONS
                        || mRawImage->getHeight() > DEFAULT_THUMBNAIL_DIMENSIONS))
                {
                    // Scale oversized thumbnails to fixed dimensions.
                    mRawImage->scale(DEFAULT_THUMBNAIL_DIMENSIONS, DEFAULT_THUMBNAIL_DIMENSIONS);
                }
            }

            mRequestedDiscardLevel = mDesiredDiscardLevel + 1;
            mIsRawImageValid = true;
            addToCreateTexture();
        }
    }
    else
    {
        record(LLTextureFetch::sCacheHitRate, LLUnits::Ratio::fromValue(0));
    }
}

void LLViewerFetchedTexture::setForSculpt()
{
    static const S32 MAX_INTERVAL = 8; //frames

    forceToSaveRawImage(0, F32_MAX);

    setBoostLevel(llmax((S32)getBoostLevel(),
        (S32)LLGLTexture::BOOST_SCULPTED));

    mForSculpt = true;
    if(isForSculptOnly() && hasGLTexture() && !getBoundRecently())
    {
        destroyGLTexture(); //sculpt image does not need gl texture.
        mTextureState = ACTIVE;
    }
    setMaxVirtualSizeResetInterval(MAX_INTERVAL);
}

bool LLViewerFetchedTexture::isForSculptOnly() const
{
    return mForSculpt && !mNeedsGLTexture;
}

bool LLViewerFetchedTexture::isDeleted()
{
    return mTextureState == DELETED;
}


bool LLViewerFetchedTexture::isFullyLoaded() const
{
    // Unfortunately, the boolean "mFullyLoaded" is never updated correctly so we use that logic
    // to check if the texture is there and completely downloaded
    return (mFullWidth != 0) && (mFullHeight != 0) && !mIsFetching && !mHasFetcher;
}


// virtual
void LLViewerFetchedTexture::dump()
{
    LLViewerTexture::dump();

    LL_INFOS() << "Dump : " << mID
            << ", mIsMissingAsset = " << (S32)mIsMissingAsset
            << ", mFullWidth = " << (S32)mFullWidth
            << ", mFullHeight = " << (S32)mFullHeight
            << ", mOrigWidth = " << (S32)mOrigWidth
            << ", mOrigHeight = " << (S32)mOrigHeight
            << LL_ENDL;
    LL_INFOS() << "     : "
            << " mFullyLoaded = " << (S32)mFullyLoaded
            << ", mFetchState = " << (S32)mFetchState
            << ", mFetchPriority = " << (S32)mFetchPriority
            << ", mDownloadProgress = " << (F32)mDownloadProgress
            << LL_ENDL;
    LL_INFOS() << "     : "
            << " mHasFetcher = " << (S32)mHasFetcher
            << ", mIsFetching = " << (S32)mIsFetching
            << ", mIsFetched = " << (S32)mIsFetched
            << ", mBoostLevel = " << (S32)mBoostLevel
            << LL_ENDL;
}

///////////////////////////////////////////////////////////////////////////////
// ONLY called from LLViewerFetchedTextureList
void LLViewerFetchedTexture::destroyTexture()
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;

    if (mNeedsCreateTexture)//return if in the process of generating a new texture.
    {
        return;
    }

    //LL_DEBUGS("Avatar") << mID << LL_ENDL;
    destroyGLTexture();
    mFullyLoaded = false;
}

void LLViewerFetchedTexture::addToCreateTexture()
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;
    bool force_update = false;
    if (getComponents() != mRawImage->getComponents())
    {
        // We've changed the number of components, so we need to move any
        // objects using this pool to a different pool.
        mComponents = mRawImage->getComponents();
        mGLTexturep->setComponents(mComponents);
        force_update = true;

        for (U32 j = 0; j < LLRender::NUM_TEXTURE_CHANNELS; ++j)
        {
            llassert(mNumFaces[j] <= mFaceList[j].size());

            for(U32 i = 0; i < mNumFaces[j]; i++)
            {
                mFaceList[j][i]->dirtyTexture();
            }
        }

        mSavedRawDiscardLevel = -1;
        mSavedRawImage = NULL;
    }

    if(isForSculptOnly())
    {
        //just update some variables, not to create a real GL texture.
        createGLTexture(mRawDiscardLevel, mRawImage, 0, false);
        mNeedsCreateTexture = false;
        destroyRawImage();
    }
    else if(!force_update && getDiscardLevel() > -1 && getDiscardLevel() <= mRawDiscardLevel)
    {
        mNeedsCreateTexture = false;
        destroyRawImage();
    }
    else
    {
        scheduleCreateTexture();
    }
    return;
}

// ONLY called from LLViewerTextureList
bool LLViewerFetchedTexture::preCreateTexture(S32 usename/*= 0*/)
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;
#if LL_IMAGEGL_THREAD_CHECK
    mGLTexturep->checkActiveThread();
#endif

    if (!mNeedsCreateTexture)
    {
        destroyRawImage();
        return false;
    }
    mNeedsCreateTexture = false;

    if (mRawImage.isNull())
    {
        LL_ERRS() << "LLViewerTexture trying to create texture with no Raw Image" << LL_ENDL;
    }
    if (mRawImage->isBufferInvalid())
    {
        LL_WARNS() << "Can't create a texture: invalid image data" << LL_ENDL;
        destroyRawImage();
        return false;
    }
    //  LL_INFOS() << llformat("IMAGE Creating (%d) [%d x %d] Bytes: %d ",
    //                      mRawDiscardLevel,
    //                      mRawImage->getWidth(), mRawImage->getHeight(),mRawImage->getDataSize())
    //          << mID.getString() << LL_ENDL;

    // <FS:Techwolf Lupindo> texture comment metadata reader
    if (!mRawImage->mComment.empty())
    {
        std::string comment = mRawImage->mComment;
        mComment["comment"] = comment;
        std::size_t position = 0;
        std::size_t length = comment.length();
        while (position < length)
        {
            std::size_t equals_position = comment.find("=", position);
            if (equals_position != std::string::npos)
            {
                std::string type = comment.substr(position, equals_position - position);
                position = comment.find("&", position);
                if (position != std::string::npos)
                {
                    mComment[type] = comment.substr(equals_position + 1, position - (equals_position + 1));
                    position++;
                }
                else
                {
                    mComment[type] = comment.substr(equals_position + 1, length - (equals_position + 1));
                }
            }
            else
            {
                position = equals_position;
            }
        }
    }
    // </FS:Techwolf Lupindo>

    bool res = true;

    // store original size only for locally-sourced images
    if (mUrl.compare(0, 7, "file://") == 0)
    {
        mOrigWidth = mRawImage->getWidth();
        mOrigHeight = mRawImage->getHeight();

        // This is only safe because it's a local image and fetcher doesn't use raw data
        // from local images, but this might become unsafe in case of changes to fetcher
        if (mBoostLevel == BOOST_PREVIEW)
        {
            // A local file with a preview flag likely means mesh's texture upload
            // which should follow normal upload scaling rules
            mRawImage->biasedScaleToPowerOfTwo(LLViewerFetchedTexture::MAX_IMAGE_SIZE_DEFAULT);
        }
        else
        { // leave black border, do not scale image content
            mRawImage->expandToPowerOfTwo(MAX_IMAGE_SIZE, false);
        }

        mFullWidth = mRawImage->getWidth();
        mFullHeight = mRawImage->getHeight();
        setTexelsPerImage();
    }
    else
    {
        mOrigWidth = mFullWidth;
        mOrigHeight = mFullHeight;
    }

    bool size_okay = true;

    S32 discard_level = mRawDiscardLevel;
    if (mRawDiscardLevel < 0)
    {
        LL_DEBUGS() << "Negative raw discard level when creating image: " << mRawDiscardLevel << LL_ENDL;
        discard_level = 0;
    }

    U32 raw_width = mRawImage->getWidth() << discard_level;
    U32 raw_height = mRawImage->getHeight() << discard_level;

    if (raw_width > MAX_IMAGE_SIZE || raw_height > MAX_IMAGE_SIZE)
    {
        LL_INFOS() << "Width or height is greater than " << MAX_IMAGE_SIZE << ": (" << raw_width << "," << raw_height << ")" << LL_ENDL;
        size_okay = false;
    }

    if (!LLImageGL::checkSize(mRawImage->getWidth(), mRawImage->getHeight()))
    {
        // A non power-of-two image was uploaded (through a non standard client)
        LL_INFOS() << "Non power of two width or height: (" << mRawImage->getWidth() << "," << mRawImage->getHeight() << ")" << LL_ENDL;
        size_okay = false;
    }

    if (!size_okay)
    {
        // An inappropriately-sized image was uploaded (through a non standard client)
        // We treat these images as missing assets which causes them to
        // be renderd as 'missing image' and to stop requesting data
        LL_WARNS() << "!size_ok, setting as missing" << LL_ENDL;
        setIsMissingAsset();
        destroyRawImage();
        return false;
    }

    if (mGLTexturep->getHasExplicitFormat())
    {
        LLGLenum format = mGLTexturep->getPrimaryFormat();
        S8 components = mRawImage->getComponents();
        if ((format == GL_RGBA && components < 4)
            || (format == GL_RGB && components < 3))
        {
            LL_WARNS() << "Can't create a texture " << mID << ": invalid image format " << std::hex << format << " vs components " << (U32)components << LL_ENDL;
            // Was expecting specific format but raw texture has insufficient components for
            // such format, using such texture will result in crash or will display wrongly
            // if we change format. Texture might be corrupted server side, so just set as
            // missing and clear cashed texture (do not cause reload loop, will retry&recover
            // during new session)
            setIsMissingAsset();
            destroyRawImage();
            LLAppViewer::getTextureCache()->removeFromCache(mID);
            return false;
        }
    }

    return res;
}

bool LLViewerFetchedTexture::createTexture(S32 usename/*= 0*/)
{
    if (!mNeedsCreateTexture)
    {
        return false;
    }

    bool res = mGLTexturep->createGLTexture(mRawDiscardLevel, mRawImage, usename, true, mBoostLevel);

    return res;
}

void LLViewerFetchedTexture::postCreateTexture()
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;
    if (!mNeedsCreateTexture)
    {
        return;
    }
#if LL_IMAGEGL_THREAD_CHECK
    mGLTexturep->checkActiveThread();
#endif

    setActive();

    // rebuild any volumes that are using this texture for sculpts in case their LoD has changed
    for (U32 i = 0; i < mNumVolumes[LLRender::SCULPT_TEX]; ++i)
    {
        LLVOVolume* volume = mVolumeList[LLRender::SCULPT_TEX][i];
        if (volume)
        {
            volume->mSculptChanged = true;
            gPipeline.markRebuild(volume->mDrawable);
        }
    }

    if (!needsToSaveRawImage())
    {
        mNeedsAux = false;
    }
    destroyRawImage(); // will save raw image if needed

    mNeedsCreateTexture = false;
}

// <FS:Trish>
S64 LLViewerFetchedTexture::sFSThreadUploadBytes = 0;
U32 LLViewerFetchedTexture::sFSThreadUploads = 0;
U32 LLViewerFetchedTexture::sFSThreadSkipped = 0;
// </FS:Trish>

// <FS:Trish> FSRenderThread: texture thread uploads whose main thread half waits for a texture object (main thread)
namespace
{
    struct FSDeferredCommit
    {
        std::function<bool()> mReady;
        std::function<void()> mFinish;
        U32 mFrames = 0;
    };
    std::vector<FSDeferredCommit> sFSDeferredCommits;
    // A refill is replayed within a frame or two; past this it makes its object synchronously after all
    constexpr U32 FS_DEFERRED_COMMIT_MAX_FRAMES = 8;

    void fs_defer_commit(std::function<bool()> ready, std::function<void()> finish)
    {
        sFSDeferredCommits.push_back({ std::move(ready), std::move(finish), 0 });
    }
}
// </FS:Trish>

// <FS:Trish> FSPerfTextureThreadUploadRate: at login the decoded texture cache hands thousands of
// textures to the texture thread within seconds (2.8 GB in 10 s was measured), and uploading them
// as fast as they come floods the driver and the GPU, which the desktop shares: the whole PC
// stutters. The texture thread waits before an upload once it is ahead of the rate (bytes per
// second; up to a tenth of a second of it may come at once). Nothing waits on the main thread.
namespace
{
    std::atomic<F32> sFSUploadRateBytes{ 0.f };     // set on the main thread, 0 = no limit

    // No waiting once the viewer is shutting down or the texture thread is switched off: the paging
    // scale and the rate stop being updated then, and the pool would give up on a sleeping thread
    bool fs_pace_stop()
    {
        return LLApp::isExiting() || !LLImageGLThread::sEnabledTextures;
    }

    // Texture thread only
    void fs_pace_thread_upload(S64 bytes)
    {
        if (bytes <= 0 || fs_pace_stop())
        {
            return;
        }
        // FSPerfTextureUploadFullRoomMB: while the GPU is paging nothing goes up, for up to 2 s at a time,
        // then at the lowest rate so the queue can't stall for good; close to the reserve the rate scales down
        F32 scale = FSTextureInflow::sScale.load(std::memory_order_relaxed);
        if (scale <= 0.f)
        {
            LLTimer paging_wait;
            while (scale <= 0.f && paging_wait.getElapsedTimeF32() < 2.f)
            {
                if (fs_pace_stop())
                {
                    return;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
                scale = FSTextureInflow::sScale.load(std::memory_order_relaxed);
            }
            if (scale <= 0.f)
            {
                scale = 0.125f;
            }
        }
        const F32 rate = sFSUploadRateBytes.load(std::memory_order_relaxed) * scale;
        if (rate <= 0.f)
        {
            return;
        }
        static F64 tokens = 0.0;
        static LLTimer refill;
        static bool started = false;
        const F64 cap = (F64)rate * 0.1;
        if (!started)
        {
            started = true;
            tokens = cap;
            refill.reset();
        }
        while (true)
        {
            tokens = llmin(cap, tokens + (F64)refill.getElapsedTimeAndResetF64() * rate);
            // a single texture bigger than the burst goes once the bucket is full
            if (tokens >= (F64)bytes || tokens >= cap)
            {
                tokens -= (F64)bytes;
                return;
            }
            if (fs_pace_stop())
            {
                return;
            }
            const F64 wait = ((F64)llmin((F64)bytes, cap) - tokens) / rate;
            std::this_thread::sleep_for(std::chrono::microseconds((S64)llclamp(wait * 1.0e6, 500.0, 50000.0)));
        }
    }
}
// </FS:Trish>

// <FS:Trish> Keep in sync with the redundant_load / unwanted_load tests of
// LLViewerTextureList::updateImagesCreateTextures
bool LLViewerFetchedTexture::fsCreateNotNeeded()
{
    if (hasGLTexture() && getDiscardLevel() <= getDesiredDiscardLevel())
    {
        return true;
    }
    return getDesiredDiscardLevel() > MAX_DISCARD_LEVEL &&
           getBoostLevel() == LLGLTexture::BOOST_NONE &&
           getTotalNumFaces() == 0 &&
           getNumVolumes(LLRender::LIGHT_TEX) == 0 &&
           getNumVolumes(LLRender::SCULPT_TEX) == 0 &&
           !hasCallbacks() &&
           !needsToSaveRawImage() &&
           !forSculpt();
}
// </FS:Trish>

void LLViewerFetchedTexture::scheduleCreateTexture()
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;

    if (!mNeedsCreateTexture)
    {
        mNeedsCreateTexture = true;
        if (preCreateTexture())
        {
#if LL_IMAGEGL_THREAD_CHECK
            //grab a copy of the raw image data to make sure it isn't modified pending texture creation
            U8* data = mRawImage->getData();
            U8* data_copy = nullptr;
            S32 size = mRawImage->getDataSize();
            if (data != nullptr && size > 0)
            {
                data_copy = new U8[size];
                memcpy(data_copy, data, size);
            }
#endif
            mNeedsCreateTexture = true;
            auto mainq = LLImageGLThread::sEnabledTextures ? mMainQueue.lock() : nullptr;
            // <FS:Trish> The texture thread uploads whatever it gets: skip the loads the main thread's
            // create list would skip (already as sharp on the GPU, or nothing uses it any more)
            if (mainq && fsCreateNotNeeded())
            {
#if LL_IMAGEGL_THREAD_CHECK
                delete[] data_copy;
#endif
                ++sFSThreadSkipped;
                postCreateTexture();
                return;
            }
            if (mainq)
            {
                static LLCachedControl<F32> upload_rate_mb(gSavedSettings, "FSPerfTextureThreadUploadRate", 384.f);
                sFSUploadRateBytes.store(llmax((F32)upload_rate_mb, 0.f) * 1048576.f, std::memory_order_relaxed);
            }
            if (mainq && mRawImage.notNull())
            {   // with its mipmaps
                ++sFSThreadUploads;
                sFSThreadUploadBytes += (S64)mRawImage->getDataSize() * 4 / 3;
            }
            // </FS:Trish>
            if (mainq)
            {
                ref();
                // <FS:Trish> FSRenderThread: this job's staged upload, shared only by its two halves below
                auto prepared = std::make_shared<LLImageGL::FSPreparedUpload>();
                // </FS:Trish>
                mainq->postTo(
                    mImageQueue,
                    // work to be done on LLImageGL worker thread
#if LL_IMAGEGL_THREAD_CHECK
                    // <FS:Trish> FSRenderThread: the staged upload is shared with the main thread half
                    //[this, data, data_copy, size]()
                    [this, data, data_copy, size, prepared]()
                    // </FS:Trish>
                    {
                        mGLTexturep->mActiveThread = LLThread::currentID();
                        //verify data is unmodified
                        llassert(data == mRawImage->getData());
                        llassert(mRawImage->getDataSize() == size);
                        llassert(memcmp(data, data_copy, size) == 0);
#else
                    // <FS:Trish> FSRenderThread: the staged upload is shared with the main thread half
                    //[this]()
                    [this, prepared]()
                    // </FS:Trish>
                    {
#endif
                        // <FS:Trish> FSPerfTextureThreadUploadRate
                        if (mRawImage.notNull())
                        {
                            fs_pace_thread_upload((S64)mRawImage->getDataSize() * 4 / 3);
                        }
                        // </FS:Trish>
                        //actually create the texture on a background thread
                        // <FS:Trish> FSRenderThread: without this thread's GL context when it can. A second
                        // context shares the driver's lock with the render thread, and each upload here held
                        // it while the render thread waited. The pixels go into the upload ring instead and the
                        // main thread records the upload (see below).
                        //createTexture();
                        if (!mNeedsCreateTexture || mGLTexturep.isNull() ||
                            !mGLTexturep->fsPrepareUpload(mRawDiscardLevel, mRawImage, mBoostLevel, *prepared))
                        {
                            createTexture();
                        }
                        // </FS:Trish>

#if LL_IMAGEGL_THREAD_CHECK
                        //verify data is unmodified
                        llassert(data == mRawImage->getData());
                        llassert(mRawImage->getDataSize() == size);
                        llassert(memcmp(data, data_copy, size) == 0);
#endif
                    },
                    // callback to be run on main thread
#if LL_IMAGEGL_THREAD_CHECK
                        // <FS:Trish> FSRenderThread: the upload the texture thread half staged
                        //[this, data, data_copy, size]()
                        [this, data, data_copy, size, prepared]()
                        // </FS:Trish>
                    {
                        mGLTexturep->mActiveThread = LLThread::currentID();
                        llassert(data == mRawImage->getData());
                        llassert(mRawImage->getDataSize() == size);
                        llassert(memcmp(data, data_copy, size) == 0);
                        delete[] data_copy;
#else
                        // <FS:Trish> FSRenderThread: the upload the texture thread half staged
                        //[this]()
                        [this, prepared]()
                        // </FS:Trish>
                        {
#endif
                        // <FS:Trish> FSRenderThread: record the upload this job's texture thread half staged
                        // (the usual way here, if the ring dropped it in between). When the stream has no
                        // texture object ready for it, it waits for a refill (a frame) rather than make one
                        // synchronously, which waits for the render thread to replay everything queued.
                        auto finish = [this, prepared]()
                        {
                        if (prepared->mStaged.mSeq)
                        {
                            if (!mNeedsCreateTexture || mGLTexturep.isNull())
                            {
                                LLImageGL::fsDropPreparedUpload(*prepared);
                            }
                            else if (!mGLTexturep->fsCommitPreparedUpload(*prepared))
                            {
                                createTexture();
                            }
                        }
                        // </FS:Trish>
                        //finalize on main thread
                        postCreateTexture();
                        unref();
                        // <FS:Trish>
                        };
                        auto ready = [this, prepared]()
                        {
                            return !prepared->mStaged.mSeq || !mNeedsCreateTexture || mGLTexturep.isNull() ||
                                   mGLTexturep->fsCanCommitNow();
                        };
                        if (ready())
                        {
                            finish();
                        }
                        else
                        {
                            fs_defer_commit(std::move(ready), std::move(finish));
                        }
                        // </FS:Trish>
                    });
            }
            else
            {
                if (!mCreatePending)
                {
                    mCreatePending = true;
                    gTextureList.mCreateTextureList.push(this);
                }
            }
        }
    }
}

// <FS:Trish> Uploads waiting for a texture object from the stream (see scheduleCreateTexture)
void LLViewerFetchedTexture::fsRunDeferredCommits(bool force)
{
    if (sFSDeferredCommits.empty())
    {
        return;
    }
    // A commit can queue another (createTexture -> scheduleCreateTexture), so run from a copy
    std::vector<FSDeferredCommit> pending;
    pending.swap(sFSDeferredCommits);
    for (FSDeferredCommit& commit : pending)
    {
        // Each one's own reserve call queues the refill it needs; after a few frames it goes anyway
        if (force || ++commit.mFrames > FS_DEFERRED_COMMIT_MAX_FRAMES || commit.mReady())
        {
            commit.mFinish();
        }
        else
        {
            sFSDeferredCommits.push_back(std::move(commit));
        }
    }
}
// </FS:Trish>

// Call with 0,0 to turn this feature off.
//virtual
void LLViewerFetchedTexture::setKnownDrawSize(S32 width, S32 height)
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;
    if(mKnownDrawWidth < width || mKnownDrawHeight < height)
    {
        mKnownDrawWidth = llmax(mKnownDrawWidth, width);
        mKnownDrawHeight = llmax(mKnownDrawHeight, height);

        mKnownDrawSizeChanged = true;
        mFullyLoaded = false;
    }
    addTextureStats((F32)(mKnownDrawWidth * mKnownDrawHeight));
}

void LLViewerFetchedTexture::setDebugText(const std::string& text)
{
    for (U32 i = 0; i < LLRender::NUM_TEXTURE_CHANNELS; ++i)
    {
        for (S32 fi = 0; fi < getNumFaces(i); ++fi)
        {
            LLFace* facep = (*(getFaceList(i)))[fi];

            if (facep)
            {
                LLDrawable* drawable = facep->getDrawable();
                if (drawable)
                {
                    drawable->getVObj()->setDebugText(text);
                }
            }
        }
    }
}

extern bool gCubeSnapshot;

// <FS:Trish> Nametag portraits can share an existing scene texture. A fresh
// request must override its previous desired discard and wake a completed fetch.
void LLViewerFetchedTexture::fsRequestNameTagFullResolution()
{
    if (!fsNameTagNeedsFullResolution())
    {
        // Retry once when a portrait becomes visible after an earlier fetch
        // stopped at a coarser level; don't reset the failure floor every frame.
        mMinDiscardLevel = 0;
    }
    mFSNameTagFullResolutionUntil = LLFrameTimer::getElapsedSeconds() + 2.0;
    // Also refresh virtual size when this texture was already UI-boosted.
    setBoostLevel(llmax((S32)getBoostLevel(), (S32)LLGLTexture::BOOST_UI));
    mDesiredDiscardLevel = 0;
    if (getDiscardLevel() != 0)
    {
        mFullyLoaded = false;
    }
}

bool LLViewerFetchedTexture::fsNameTagNeedsFullResolution() const
{
    return mFSNameTagFullResolutionUntil > LLFrameTimer::getElapsedSeconds();
}
// </FS:Trish>

//virtual
void LLViewerFetchedTexture::processTextureStats()
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;
    llassert(!gCubeSnapshot);  // should only be called when the main camera is active
    llassert(!LLPipeline::sShadowRender);

    // <FS:Trish> Ignore a shared texture's draw-size or residency bias while
    // a nametag requests it, including 4096-pixel profile images.
    if (fsNameTagNeedsFullResolution())
    {
        updateVirtualSize();
        mDesiredDiscardLevel = 0;
        if (getDiscardLevel() != 0) mFullyLoaded = false;
        return;
    }
    // </FS:Trish>

    if(mFullyLoaded)
    {
        if(mDesiredDiscardLevel > mMinDesiredDiscardLevel)//need to load more
        {
            mDesiredDiscardLevel = llmin(mDesiredDiscardLevel, mMinDesiredDiscardLevel);
            mDesiredDiscardLevel = llmin(mDesiredDiscardLevel, (S32)mLoadedCallbackDesiredDiscardLevel);
            mFullyLoaded = false;
        }
        //setDebugText("fully loaded");
    }
    else
    {
        updateVirtualSize();

        static LLCachedControl<bool> textures_fullres(gSavedSettings,"TextureLoadFullRes", false);

        U32 max_tex_res = MAX_IMAGE_SIZE_DEFAULT;
        if (mBoostLevel < LLGLTexture::BOOST_HIGH)
        {
            // restrict texture resolution to download based on RenderMaxTextureResolution
            static LLCachedControl<U32> max_texture_resolution(gSavedSettings, "RenderMaxTextureResolution", 2048);
            // sanity clamp debug setting to avoid settings hack shenanigans
            max_tex_res = (U32)llclamp((U32)max_texture_resolution, 512, MAX_IMAGE_SIZE_DEFAULT);
            mMaxVirtualSize = llmin(mMaxVirtualSize, (F32)(max_tex_res * max_tex_res));
        }

        if (textures_fullres)
        {
            mDesiredDiscardLevel = 0;
        }
        else if (mDontDiscard && (mBoostLevel == LLGLTexture::BOOST_ICON || mBoostLevel == LLGLTexture::BOOST_THUMBNAIL))
        {
            if (mFullWidth > MAX_IMAGE_SIZE_DEFAULT || mFullHeight > MAX_IMAGE_SIZE_DEFAULT)
            {
                // Note that some of the legacy icons are likely to be gifs and pngs, they do not support
                // discard levels, and will be malformed, but they were not supposed to be uploaded at
                // such a massive size, so just assume that this isn't an avatar icon/profile picture, and
                // apply discard.
                mDesiredDiscardLevel = 1; // MAX_IMAGE_SIZE_DEFAULT = 2048 and max size ever is 4096
            }
            else
            {
                mDesiredDiscardLevel = 0;
            }
        }
        else if(!mFullWidth || !mFullHeight)
        {
            mDesiredDiscardLevel =  llmin(getMaxDiscardLevel(), (S32)mLoadedCallbackDesiredDiscardLevel);
        }
        else
        {
            if(!mKnownDrawWidth || !mKnownDrawHeight || (S32)mFullWidth <= mKnownDrawWidth || (S32)mFullHeight <= mKnownDrawHeight)
            {
                if (mFullWidth > max_tex_res || mFullHeight > max_tex_res)
                {
                    mDesiredDiscardLevel = 1;
                }
                else
                {
                    mDesiredDiscardLevel = 0;
                }
            }
            else if(mKnownDrawSizeChanged)//known draw size is set
            {
                mDesiredDiscardLevel = (S8)llmin(log((F32)mFullWidth / mKnownDrawWidth) / log_2,
                                                     log((F32)mFullHeight / mKnownDrawHeight) / log_2);
                mDesiredDiscardLevel =  llclamp(mDesiredDiscardLevel, (S8)0, (S8)getMaxDiscardLevel());
                mDesiredDiscardLevel = llmin(mDesiredDiscardLevel, mMinDesiredDiscardLevel);
                mDesiredDiscardLevel = llmin(mDesiredDiscardLevel, (S32)mLoadedCallbackDesiredDiscardLevel);
            }
            mKnownDrawSizeChanged = false;

            if(getDiscardLevel() >= 0 && (getDiscardLevel() <= mDesiredDiscardLevel))
            {
                mFullyLoaded = true;
            }
        }
    }

    if(mForceToSaveRawImage && mDesiredSavedRawDiscardLevel >= 0) //force to refetch the texture.
    {
        mDesiredDiscardLevel = llmin(mDesiredDiscardLevel, (S8)mDesiredSavedRawDiscardLevel);
        if(getDiscardLevel() < 0 || getDiscardLevel() > mDesiredDiscardLevel)
        {
            mFullyLoaded = false;
        }
    }
}

//============================================================================

// <FS:Trish> Scene demand measured from faces: a 2 s peak hold, so faces crossing mip boundaries don't
// cause downscale and refetch cycles, with explicit demand (addTextureStats) kept separately
void LLViewerFetchedTexture::updateSceneTextureStats(F32 virtual_size)
{
    mNeedsGLTexture = true;
    virtual_size = llmin(virtual_size, sMaxVirtualSize);

    // Explicit consumers must keep their requested resolution even if this
    // texture also happens to be used by a scene face.
    if (getBoostLevel() != BOOST_NONE || !mHadSceneFaces || forSculpt() ||
        hasCallbacks() || needsToSaveRawImage() || mKnownDrawWidth || mKnownDrawHeight ||
        !getUseDiscard() || mMinDesiredDiscardLevel <= getMaxDiscardLevel() || !mMaterialList.empty())
    {
        mMaxVirtualSize = llmax(mMaxVirtualSize, virtual_size);
        return;
    }

    // Hold peaks briefly to avoid repeated downscale/refetch cycles as faces
    // move across mip boundaries. Losing the last face clears scene demand.
    if (!getTotalNumFaces() || sCurrentTime - mSceneStatsTime > 2.f)
    {
        mSceneVirtualSize = 0.f;
        mSceneStatsTime = sCurrentTime;
    }
    mSceneVirtualSize = llmax(mSceneVirtualSize, virtual_size);
    const F32 additional = sCurrentTime - mAdditionalStatsTime <= 2.f ? mAdditionalVirtualSize : 0.f;
    mMaxVirtualSize = llmax(mSceneVirtualSize, additional);
}
// </FS:Trish>

void LLViewerFetchedTexture::updateVirtualSize()
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;
    reorganizeFaceList();
    reorganizeVolumeList();
}

S32 LLViewerFetchedTexture::getCurrentDiscardLevelForFetching()
{
    S32 current_discard = getDiscardLevel();
    if(mForceToSaveRawImage)
    {
        if(mSavedRawDiscardLevel < 0 || current_discard < 0)
        {
            current_discard = -1;
        }
        else
        {
            current_discard = llmax(current_discard, mSavedRawDiscardLevel);
        }
    }

    return current_discard;
}

bool LLViewerFetchedTexture::isActiveFetching()
{
    static LLCachedControl<bool> monitor_enabled(gSavedSettings,"DebugShowTextureInfo");

    // <FS:Ansariel> OpenSim compatibility
    //return mFetchState > 7 && mFetchState < 10 && monitor_enabled; //in state of WAIT_HTTP_REQ or DECODE_IMAGE.
    return mFetchState > 8 && mFetchState < 11 && monitor_enabled; //in state of WAIT_HTTP_REQ or DECODE_IMAGE.
}

void LLViewerFetchedTexture::setBoostLevel(S32 level)
{
    LLViewerTexture::setBoostLevel(level);

    if (level >= LLViewerTexture::BOOST_HIGH)
    {
        mDesiredDiscardLevel = 0;
    }
}

bool LLViewerFetchedTexture::processFetchResults(S32& desired_discard, S32 current_discard, S32 fetch_discard, F32 decode_priority)
{
    // We may have data ready regardless of whether or not we are finished (e.g. waiting on write)
    if (mRawImage.notNull())
    {
        LL_PROFILE_ZONE_NAMED_CATEGORY_TEXTURE("vftuf - has raw image");
        LLTexturePipelineTester* tester = (LLTexturePipelineTester*)LLMetricPerformanceTesterBasic::getTester(sTesterName);
        if (tester)
        {
            mIsFetched = true;
            tester->updateTextureLoadingStats(this, mRawImage, LLAppViewer::getTextureFetch()->isFromLocalCache(mID));
        }
        mRawDiscardLevel = fetch_discard;
        if ((mRawImage->getDataSize() > 0 && mRawDiscardLevel >= 0) &&
            (current_discard < 0 || mRawDiscardLevel < current_discard))
        {
            LL_PROFILE_ZONE_NAMED_CATEGORY_TEXTURE("vftuf - data good");
            // <FS:Trish> A successful fetch clears any map tile back-off
            mMapTileRetryDelay = 0.f;
            mMapTileRetryTime = 0.0;
            // </FS:Trish>

            // This is going to conflict with Develop, just pick from develop
            // where it uses setDimensions instead of setTexelsPerImage
            mFullWidth = mRawImage->getWidth() << mRawDiscardLevel;
            mFullHeight = mRawImage->getHeight() << mRawDiscardLevel;
            setTexelsPerImage();

            if (mFullWidth > MAX_IMAGE_SIZE || mFullHeight > MAX_IMAGE_SIZE)
            {
                //discard all oversized textures.
                destroyRawImage();
                LL_WARNS() << "oversize, setting as missing" << LL_ENDL;
                setIsMissingAsset();
                mRawDiscardLevel = INVALID_DISCARD_LEVEL;
                // <FS:Trish> Keep the texture list's fetching set current
                //mIsFetching = false;
                setIsFetching(false);
                // </FS:Trish>
                mLastPacketTimer.reset();
                return false;
            }

            // <FS:Trish> Vulkanstorm 95c781b500: good data starts the failure count over and lifts a hold at a level
            mFSFetchRetry.clear();
            mMinDiscardLevel = 0;
            // </FS:Trish>

            mIsRawImageValid = true;

            if (mBoostLevel == LLGLTexture::BOOST_ICON)
            {
                S32 expected_width = llmax(mKnownDrawWidth, DEFAULT_ICON_DIMENSIONS);
                S32 expected_height = llmax(mKnownDrawHeight, DEFAULT_ICON_DIMENSIONS);
                if (mRawImage && (mRawImage->getWidth() > expected_width || mRawImage->getHeight() > expected_height))
                {
                    // Scale oversized icon, no need to give more work to gl
                    // Since we got mRawImage from thread worker and image may be in use (ex: writing cache), make a copy
                    //
                    // BOOST_ICON gets scaling because profile icons can have a bunch of different formats, not just j2c
                    // Might need another pass to use discard for j2c and scaling for everything else.
                    LLPointer<LLImageRaw> scaled = mRawImage->scaled(expected_width, expected_height);
                    if (scaled.notNull())
                    {
                        mRawImage = scaled;
                    }
                }
            }

            if (mBoostLevel == LLGLTexture::BOOST_THUMBNAIL)
            {
                if (mRawImage
                    && (mRawImage->getWidth() > DEFAULT_THUMBNAIL_DIMENSIONS
                        || mRawImage->getHeight() > DEFAULT_THUMBNAIL_DIMENSIONS))
                {
                    // Scale oversized icon, no need to give more work to gl
                    // Since we got mRawImage from thread worker and image may be in use (ex: writing cache), make a copy
                    //
                    // Todo: probably needs to be remade to use discard, all inventory thumbnails
                    // are supposed to be j2c, so no need to scale.
                    // But profile picture also can use BOOST_THUMBNAIL and those are not j2c, so
                    // will need to either detect the format or handle profile pictures differently.
                    LLPointer<LLImageRaw> scaled = mRawImage->scaled(DEFAULT_THUMBNAIL_DIMENSIONS, DEFAULT_THUMBNAIL_DIMENSIONS);
                    if (scaled.notNull())
                    {
                        mRawImage = scaled;
                    }
                }
            }

            addToCreateTexture();

            return true;
        }
        else
        {
            LL_PROFILE_ZONE_NAMED_CATEGORY_TEXTURE("vftuf - data not needed");
            // Data is ready but we don't need it
            // (received it already while fetcher was writing to disk)
            destroyRawImage();
            return false; // done
        }
    }

    if (!mIsFetching)
    {
        // <FS:Trish> A transient fetch failure leaves the texture as it was instead of greying or capping it
        //if ((decode_priority > 0)
        //    && (mRawDiscardLevel < 0 || mRawDiscardLevel == INVALID_DISCARD_LEVEL)
        //    && mFetchState > 1) // 1 - initial, make sure fetcher did at least something
        if ((decode_priority > 0)
            && (mRawDiscardLevel < 0 || mRawDiscardLevel == INVALID_DISCARD_LEVEL)
            && mFetchState > 1 // 1 - initial, make sure fetcher did at least something
            && LLTextureFetch::isTransientFetchFailure(mFetchState, mLastHttpGetStatus))
        {
            // Finished without data, but not because the asset is gone: a transient HTTP failure,
            // or a worker aborted before it sent anything (a teleport zeroes every texture's
            // priority, which aborts exactly these). Both branches below are permanent -- one
            // greys the texture out until it is refreshed, the other caps it at whatever blurry
            // level it has now -- so leave the texture as it was. The next updateFetch() visit
            // makes a fresh request at the current desired discard.
            destroyRawImage();
            // </FS:Trish>
            // <FS:Trish> Map tiles stay referenced by the world map and minimap, so a tile whose
            // HTTP request failed (e.g. no DNS) was re-requested forever. Back off 30 s, doubling
            // up to 10 min; a successful fetch resets it. Aborted workers (no HTTP status) don't count.
            if (getFTType() == FTT_MAP_TILE && !mLastHttpGetStatus)
            {
                constexpr F32 MAP_TILE_RETRY_MIN = 30.f;
                constexpr F32 MAP_TILE_RETRY_MAX = 600.f;
                mMapTileRetryDelay = mMapTileRetryDelay > 0.f ? llmin(mMapTileRetryDelay * 2.f, MAP_TILE_RETRY_MAX) : MAP_TILE_RETRY_MIN;
                mMapTileRetryTime = LLFrameTimer::getElapsedSeconds() + mMapTileRetryDelay;
                LL_INFOS("Texture") << "Map tile " << mUrl << " failed (" << mLastHttpGetStatus.toString()
                                    << "), retrying in " << mMapTileRetryDelay << " s" << LL_ENDL;
            }
            // Any other texture refused by the server (5xx, 429) was asked again at every visit, a 429 making the
            // throttling worse: 2 s, doubling up to a minute. An aborted request (no HTTP status) still goes again at once.
            else if (!mLastHttpGetStatus)
            {
                constexpr F32 HTTP_RETRY_MIN = 2.f;
                constexpr F32 HTTP_RETRY_MAX = 60.f;
                mMapTileRetryDelay = mMapTileRetryDelay > 0.f ? llmin(mMapTileRetryDelay * 2.f, HTTP_RETRY_MAX) : HTTP_RETRY_MIN;
                mMapTileRetryTime = LLFrameTimer::getElapsedSeconds() + mMapTileRetryDelay;
            }
            // </FS:Trish>
        // <FS:Trish> The stock test, after the transient failure one above
        }
        else if ((decode_priority > 0)
        // </FS:Trish>
            && (mRawDiscardLevel < 0 || mRawDiscardLevel == INVALID_DISCARD_LEVEL)
            && mFetchState > 1) // 1 - initial, make sure fetcher did at least something
        {
            // We finished but received no data
            // <FS:Trish> Vulkanstorm 95c781b500, 507dfde3de: both branches below are for good (a texture with
            // nothing yet is greyed out as missing until Refresh Textures; one with a level is held there),
            // and they used to run at the first failure: a 403, an empty or broken reply, an aborted request.
            // Ask again after 1, 2 and 4 s first (transient HTTP failures never get here, see above).
            // With no data yet the asset is still missing at once when the server says so (404), when it
            // can't arrive (a local file, a blacklisted asset), when it arrived and did not decode (the
            // fetcher has retried that already), and for server bakes (their own retry rules) and map tiles
            // (an empty region answers with an HTTP error).
            bool fs_give_up = true;
            if (getDiscardLevel() < 0)
            {
                static const LLCore::HttpStatus http_not_found(HTTP_NOT_FOUND);
                bool missing_now = mLastHttpGetStatus == http_not_found
                                   || getFTType() == FTT_LOCAL_FILE
                                   || getFTType() == FTT_SERVER_BAKE
                                   || getFTType() == FTT_MAP_TILE
                                   || FSAssetBlacklist::getInstance()->isBlacklisted(getID(), LLAssetType::AT_TEXTURE);
                if (!missing_now)
                {
                    S32 requested_discard = -1;
                    S32 decoded_discard = -1;
                    bool decoded = false;
                    LLAppViewer::getTextureFetch()->getLastFetchState(getID(), requested_discard, decoded_discard, decoded);
                    missing_now = decoded && decoded_discard < 0;
                }
                fs_give_up = missing_now || !mFSFetchRetry.failed(sCurrentTime);
            }
            else
            {
                fs_give_up = !mFSFetchRetry.failed(sCurrentTime);
            }
            if (!fs_give_up)
            {
                LL_DEBUGS("Texture") << mID << " fetch finished without data, attempt " << mFSFetchRetry.attempts()
                                     << " at " << mFSFetchRetry.notBefore() << ", stats " << mLastHttpGetStatus.toHex()
                                     << " worker state " << mFetchState << LL_ENDL;
            }
            // </FS:Trish>
            // <FS:Trish> Vulkanstorm 95c781b500 (Anne Skydancer)
            //if (getDiscardLevel() < 0)
            if (fs_give_up && getDiscardLevel() < 0) // <FS:Trish/> Vulkanstorm 95c781b500
            // </FS:Trish>
            {
                if (getFTType() != FTT_MAP_TILE)
                {
                    LL_WARNS() << mID
                        << " Fetch failure, setting as missing, decode_priority " << decode_priority
                        << " mRawDiscardLevel " << mRawDiscardLevel
                        << " current_discard " << current_discard
                        << " stats " << mLastHttpGetStatus.toHex()
                        << " worker state " << mFetchState
                        << LL_ENDL;
                }
                setIsMissingAsset();
                desired_discard = -1;
            }
            // <FS:Trish> Vulkanstorm 95c781b500 (Anne Skydancer)
            //else
            else if (fs_give_up) // <FS:Trish/> Vulkanstorm 95c781b500
            // </FS:Trish>
            {
                //LL_WARNS() << mID << ": Setting min discard to " << current_discard << LL_ENDL;
                if (current_discard >= 0)
                {
                    mMinDiscardLevel = current_discard;
                    //desired_discard = current_discard;
                }
                else
                {
                    S32 dis_level = getDiscardLevel();
                    mMinDiscardLevel = dis_level;
                    //desired_discard = dis_level;
                }
                // <FS:Trish> Vulkanstorm 95c781b500
                LL_INFOS("Texture") << mID << " held at discard level " << mMinDiscardLevel << " after "
                                    << FSTextureFetchRetry::ATTEMPTS << " retries without data, stats "
                                    << mLastHttpGetStatus.toHex() << " worker state " << mFetchState << LL_ENDL;
                // </FS:Trish>
            }
            destroyRawImage();

            // <FS:Trish> Vulkanstorm 95c781b500: the worker has finished, delete it now so that the retry
            // makes a fresh request when it is due (setIsMissingAsset has already deleted it if it gave up)
            if (mHasFetcher)
            {
                LLAppViewer::getTextureFetch()->deleteRequest(getID(), true);
                mHasFetcher = false;
            }
            // </FS:Trish>
        }
        else if (mRawImage.notNull())
        {
            // We have data, but our fetch failed to return raw data
            // *TODO: FIgure out why this is happening and fix it
            // Potentially can happen when TEX_LIST_SCALE and TEX_LIST_STANDARD
            // get requested for the same texture id at the same time
            // (two textures, one fetcher)
            destroyRawImage();
        }
    }

    return true;
}

// <FS:Trish> FSDecodedTextureCacheSkipAvatars: a texture of an avatar type (bakes, what is worn), or one
// whose faces are all on avatars and their attachments. One face anywhere else and it is a world texture.
static bool fs_is_avatar_only_texture(LLViewerFetchedTexture* tex)
{
    switch (tex->getBoostLevel())
    {
    case LLGLTexture::BOOST_AVATAR:
    case LLGLTexture::BOOST_AVATAR_BAKED:
    case LLGLTexture::BOOST_AVATAR_SELF:
    case LLGLTexture::BOOST_AVATAR_BAKED_SELF:
        return true;
    default:
        break;
    }
    bool on_avatar = false;
    for (U32 ch = 0; ch < LLRender::NUM_TEXTURE_CHANNELS; ++ch)
    {
        const LLViewerTexture::ll_face_list_t* faces = tex->getFaceList(ch);
        const S32 count = llmin(tex->getNumFaces(ch), (S32)faces->size());
        for (S32 i = 0; i < count; ++i)
        {
            const LLFace* face = (*faces)[i];
            const LLViewerObject* obj = face ? face->getViewerObject() : nullptr;
            if (!obj)
            {
                continue;
            }
            if (obj->isAttachment() || obj->isAvatar())
            {
                on_avatar = true;
            }
            else
            {
                return false;
            }
        }
    }
    return on_avatar;
}
// </FS:Trish>

bool LLViewerFetchedTexture::updateFetch()
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;
    static LLCachedControl<bool> textures_decode_disabled(gSavedSettings, "TextureDecodeDisabled", false);

    if (textures_decode_disabled) // don't fetch the surface textures in wireframe mode
    {
        return false;
    }

    mFetchState = 0;
    mFetchPriority = 0;
    mFetchDeltaTime = 999999.f;
    mRequestDeltaTime = 999999.f;

#ifndef LL_RELEASE_FOR_DOWNLOAD
    if (mID == LLAppViewer::getTextureFetch()->mDebugID)
    {
        LLAppViewer::getTextureFetch()->mDebugCount++; // for setting breakpoints
    }
#endif

    if (mNeedsCreateTexture)
    {
        LL_PROFILE_ZONE_NAMED_CATEGORY_TEXTURE("vftuf - needs create");
        // We may be fetching still (e.g. waiting on write)
        // but don't check until we've processed the raw data we have
        return false;
    }
    if (mIsMissingAsset)
    {
        LL_PROFILE_ZONE_NAMED_CATEGORY_TEXTURE("vftuf - missing asset");
        llassert(!mHasFetcher);
        return false; // skip
    }
    if (!mLoadedCallbackList.empty() && mRawImage.notNull())
    {
        LL_PROFILE_ZONE_NAMED_CATEGORY_TEXTURE("vftuf - callback pending");
        return false; // process any raw image data in callbacks before replacing
    }
    if (mInFastCacheList)
    {
        LL_PROFILE_ZONE_NAMED_CATEGORY_TEXTURE("vftuf - in fast cache");
        return false;
    }
    if (mGLTexturep.isNull())
    { // fix for crash inside getCurrentDiscardLevelForFetching (shouldn't happen but appears to be happening)
        llassert(false);
        return false;
    }

    S32 current_discard = getCurrentDiscardLevelForFetching();
    S32 desired_discard = getDesiredDiscardLevel();
    // <FS:Trish> No fetch priority while the desired discard is beyond the max discard
    //F32 decode_priority = mMaxVirtualSize;
    F32 decode_priority = desired_discard <= getMaxDiscardLevel() ? mMaxVirtualSize : 0.f;
    // </FS:Trish>
    // <FS:Trish> Textures with nothing on screen yet go ahead of sharpening ones that already show something
    if (decode_priority > 0.f && getDiscardLevel() < 0)
    {
        decode_priority += sMaxVirtualSize;
    }
    // </FS:Trish>

    if (mIsFetching)
    {
        LL_PROFILE_ZONE_NAMED_CATEGORY_TEXTURE("vftuf - is fetching");
        // Sets mRawDiscardLevel, mRawImage, mAuxRawImage
        S32 fetch_discard = current_discard;

        if (mRawImage.notNull()) sRawCount--;
        if (mAuxRawImage.notNull()) sAuxCount--;
        // keep in mind that fetcher still might need raw image, don't modify original
        bool finished = LLAppViewer::getTextureFetch()->getRequestFinished(getID(), fetch_discard, mFetchState, mRawImage, mAuxRawImage,
            mLastHttpGetStatus);
        if (mRawImage.notNull()) sRawCount++;
        if (mAuxRawImage.notNull())
        {
            mHasAux = true;
            sAuxCount++;
        }
        if (finished)
        {
            // <FS:Trish> Keep the texture list's fetching set current
            //mIsFetching = false;
            setIsFetching(false);
            // </FS:Trish>
            mLastFetchState = -1;
            mLastPacketTimer.reset();
        }
        else
        {
            // <FS:Trish> Without waiting for a busy worker: these only feed the texture console
            //mFetchState = LLAppViewer::getTextureFetch()->getFetchState(mID, mDownloadProgress, mRequestedDownloadPriority,
            //    mFetchPriority, mFetchDeltaTime, mRequestDeltaTime, mCanUseHTTP);
            const S32 fs_state = LLAppViewer::getTextureFetch()->getFetchState(mID, mDownloadProgress, mRequestedDownloadPriority,
                mFetchPriority, mFetchDeltaTime, mRequestDeltaTime, mCanUseHTTP, true);
            if (fs_state != LLTextureFetch::FS_FETCH_STATE_BUSY)
            {
                mFetchState = fs_state;
            }
            // </FS:Trish>
        }

        if (!processFetchResults(desired_discard, current_discard, fetch_discard, decode_priority))
        {
            return false;
        }

        if (mIsFetching)
        {
            // <FS:Trish> Stop zero-priority fetches sooner
            //static const F32 MAX_HOLD_TIME = 5.0f; //seconds to wait before canceling fecthing if decode_priority is 0.f.
             static const F32 MAX_HOLD_TIME = 1.5f;
            // </FS:Trish>
            if (decode_priority > 0.0f || mStopFetchingTimer.getElapsedTimeF32() > MAX_HOLD_TIME)
            {
                mStopFetchingTimer.reset();
                // <FS:Trish> Every visit sent the priority, taking the queue lock and waiting on the worker's,
                // for each texture in flight. Now only a change the fetch order cares about (a quarter, or to
                // or from zero, which lets the fetcher drop the request), and never waiting on a busy worker:
                // what isn't sent goes on the next visit.
                //LLAppViewer::getTextureFetch()->updateRequestPriority(mID, decode_priority);
                const bool was_zero = mFSSentPriority <= 0.f;
                const bool is_zero = decode_priority <= 0.f;
                const bool changed = mFSSentPriority < 0.f || was_zero != is_zero ||
                                     fabsf(decode_priority - mFSSentPriority) > 0.25f * llmax(decode_priority, mFSSentPriority);
                if (changed && LLAppViewer::getTextureFetch()->fsTryUpdateRequestPriority(mID, decode_priority))
                {
                    mFSSentPriority = decode_priority;
                }
                // </FS:Trish>
            }
        }
    }

    desired_discard = llmin(desired_discard, getMaxDiscardLevel());

    // <FS:Trish> The TextureDiscardLevel override, moved here from the request below so the comparisons use it
    // Compare against the same target that will be sent to the worker.
    static LLCachedControl<U32> sTextureDiscardLevel(gSavedSettings, "TextureDiscardLevel");
    const U32 override_tex_discard_level = sTextureDiscardLevel();
    if (!fsNameTagNeedsFullResolution() && override_tex_discard_level != 0 && override_tex_discard_level <= MAX_DISCARD_LEVEL) // <FS:Trish/> nametag portraits need full resolution
    {
        desired_discard = override_tex_discard_level;
    }
    // </FS:Trish>

    bool make_request = true;
    if (decode_priority <= 0)
    {
        LL_PROFILE_ZONE_NAMED_CATEGORY_TEXTURE("vftuf - priority <= 0");
        make_request = false;
    }
    else if (mDesiredDiscardLevel > getMaxDiscardLevel())
    {
        LL_PROFILE_ZONE_NAMED_CATEGORY_TEXTURE("vftuf - desired > max");
        make_request = false;
    }
    else  if (mNeedsCreateTexture || mIsMissingAsset)
    {
        LL_PROFILE_ZONE_NAMED_CATEGORY_TEXTURE("vftuf - create or missing");
        make_request = false;
    }
    else if (current_discard >= 0 && current_discard <= mMinDiscardLevel)
    {
        LL_PROFILE_ZONE_NAMED_CATEGORY_TEXTURE("vftuf - current < min");
        make_request = false;
    }
    // <FS:Trish> Vulkanstorm 95c781b500: waiting to ask again after a fetch that finished without data
    else if (!mIsFetching && !mFSFetchRetry.ready(sCurrentTime))
    {
        LL_PROFILE_ZONE_NAMED_CATEGORY_TEXTURE("vftuf - retry wait");
        make_request = false;
    }
    // </FS:Trish>
    // <FS:Trish> Failed map tile still backing off
    else if (!mIsFetching && mMapTileRetryTime > 0.0 && LLFrameTimer::getElapsedSeconds() < mMapTileRetryTime)
    {
        LL_PROFILE_ZONE_NAMED_CATEGORY_TEXTURE("vftuf - map tile back-off");
        make_request = false;
    }
    // </FS:Trish>

    if (make_request)
    {
        if (mIsFetching)
        {
            // <FS:Trish> A lower desired resolution reaches the in-flight fetch too
            // // already requested a higher resolution mip
            //if (mRequestedDiscardLevel <= desired_discard)
            // Propagate both increases and decreases in resolution demand.
            // A lower-quality target can avoid another range fetch or decode.
            if (mRequestedDiscardLevel == desired_discard ||
                (mRequestedDiscardLevel < desired_discard && mLastRequestedDesiredDiscard == desired_discard))
            // </FS:Trish>
            {
                LL_PROFILE_ZONE_NAMED_CATEGORY_TEXTURE("vftuf - requested < desired");
                make_request = false;
            }
        }
        else
        {
            // already at a higher resolution mip, don't discard
            if (current_discard >= 0 && current_discard <= desired_discard)
            {
                LL_PROFILE_ZONE_NAMED_CATEGORY_TEXTURE("vftuf - current <= desired");
                make_request = false;
            }
            // <FS:Trish> While the GPU pages: a texture shrunk for memory in the last 30 s keeps what it
            // shows. Sharpening it took the memory something else was then shrunk for, and the two went
            // back and forth (3 GB a minute loaded to the GPU in a busy crowd). Not for boosted textures,
            // and a texture showing nothing still loads.
            else if (sFSHoldSharpening && current_discard >= 0 && mBoostLevel < LLGLTexture::BOOST_HIGH &&
                     sCurrentTime - mFSDownscaleTime < 30.f)
            {
                LL_PROFILE_ZONE_NAMED_CATEGORY_TEXTURE("vftuf - held while paging");
                make_request = false;
            }
            // </FS:Trish>
        }
    }

    if (make_request)
    {
        LL_PROFILE_ZONE_NAMED_CATEGORY_TEXTURE("vftuf - make request");
        S32 w = 0, h = 0, c = 0;
        if (getDiscardLevel() >= 0)
        {
            w = mGLTexturep->getWidth(0);
            h = mGLTexturep->getHeight(0);
            c = mComponents;
        }

        // <FS:Trish> The TextureDiscardLevel override moved up, ahead of the comparisons (see above)
        // // <FS:Ansariel> Replace frequently called gSavedSettings
        // //const U32 override_tex_discard_level = gSavedSettings.getU32("TextureDiscardLevel");
        // static LLCachedControl<U32> sTextureDiscardLevel(gSavedSettings, "TextureDiscardLevel");
        // const U32 override_tex_discard_level = sTextureDiscardLevel();
        // // </FS:Ansariel>
        // if (override_tex_discard_level != 0 && override_tex_discard_level <= MAX_DISCARD_LEVEL)
        // {
        //     desired_discard = override_tex_discard_level;
        // }
        // </FS:Trish>
        // <FS:Trish> FSDecodedTextureCacheSkipAvatars: avatar textures stay out of the decoded texture cache
        {
            static LLCachedControl<bool> skip_avatars(gSavedSettings, "FSDecodedTextureCacheSkipAvatars", true);
            FSDecodedTextureCache::instance().setAvatarOnly(getID(), skip_avatars && fs_is_avatar_only_texture(this));
        }
        // </FS:Trish>

        // bypass texturefetch directly by pulling from LLTextureCache
        S32 fetch_request_response = -1;
        S32 worker_discard = -1;
        fetch_request_response = LLAppViewer::getTextureFetch()->createRequest(mFTType, mUrl, getID(), getTargetHost(), decode_priority,
            w, h, c, desired_discard, needsAux(), mCanUseHTTP);

        if (fetch_request_response >= 0) // positive values and 0 are discard values
        {
            LL_PROFILE_ZONE_NAMED_CATEGORY_TEXTURE("vftuf - request created");
            mHasFetcher = true;
            // <FS:Trish> Keep the texture list's fetching set current
            //mIsFetching = true;
            setIsFetching(true);
            // </FS:Trish>
            mLastWorkerDiscardLevel = worker_discard;
            // in some cases createRequest can modify discard, as an example
            // bake textures are always at discard 0
            mRequestedDiscardLevel = llmin(desired_discard, fetch_request_response);
            // <FS:Trish> See the requested/desired comparison above
            mLastRequestedDesiredDiscard = desired_discard;
            // </FS:Trish>
            mFSSentPriority = decode_priority; // <FS:Trish/> createRequest set it
            // <FS:Trish> Without waiting for a busy worker (an existing request's worker can be mid-work)
            //mFetchState = LLAppViewer::getTextureFetch()->getFetchState(mID, mDownloadProgress, mRequestedDownloadPriority,
            //    mFetchPriority, mFetchDeltaTime, mRequestDeltaTime, mCanUseHTTP);
            const S32 fs_state = LLAppViewer::getTextureFetch()->getFetchState(mID, mDownloadProgress, mRequestedDownloadPriority,
                mFetchPriority, mFetchDeltaTime, mRequestDeltaTime, mCanUseHTTP, true);
            if (fs_state != LLTextureFetch::FS_FETCH_STATE_BUSY)
            {
                mFetchState = fs_state;
            }
            // </FS:Trish>
        }
        else if (fetch_request_response == LLTextureFetch::CREATE_REQUEST_ERROR_TRANSITION)
        {
            LL_PROFILE_ZONE_NAMED_CATEGORY_TEXTURE("vftuf - processing transition error");
            // Request wasn't created because similar one finished or is in a transitional state, check worker state
            // As an example can happen if an image (like a server bake always fetches at dis 0), was scaled down to
            // needed discard after fetching then sudenly needed higher dis and worker wasn't yet deleted. Worker
            // discard will be identical to requested one and worker will have nothing new to do despite GL image
            // not being up to data.
            S32 desired_discard;
            S32 decoded_discard;
            bool decoded;
            S32 fetch_state = LLAppViewer::getTextureFetch()->getLastFetchState(mID, desired_discard, decoded_discard, decoded);
            if (fetch_state > 1 && decoded && decoded_discard >= 0 && decoded_discard <= desired_discard)
            {
                // worker actually has the image
                if (mRawImage.notNull()) sRawCount--;
                if (mAuxRawImage.notNull()) sAuxCount--;
                decoded_discard = LLAppViewer::getTextureFetch()->getLastRawImage(getID(), mRawImage, mAuxRawImage);
                if (mRawImage.notNull()) sRawCount++;
                if (mAuxRawImage.notNull())
                {
                    mHasAux = true;
                    sAuxCount++;
                }
                processFetchResults(desired_discard, current_discard, decoded_discard, decode_priority);
            }

            // <FS:Trish> Delete a finished worker instead of letting it linger
            if (LLAppViewer::getTextureFetch()->deleteRequestIfFinished(getID()))
            {
                mHasFetcher = false;
                mLastFetchState = -1;
            }
            // </FS:Trish>
        }

        // If createRequest() failed, that means one of two things:
        // 1. We're finishing up a request for this UUID, so we
        //    should wait for it to complete
        // 2. We've failed a request for this UUID, so there is
        //    no need to create another request
    }
    else if (mHasFetcher && !mIsFetching)
    {
        // Only delete requests that haven't received any network data
        // for a while.  Note - this is the normal mechanism for
        // deleting requests, not just a place to handle timeouts.
        const F32 FETCH_IDLE_TIME = 0.1f;
        if (mLastPacketTimer.getElapsedTimeF32() > FETCH_IDLE_TIME)
        {
            LL_DEBUGS("Texture") << "exceeded idle time " << FETCH_IDLE_TIME << ", deleting request: " << getID() << LL_ENDL;
            LLAppViewer::getTextureFetch()->deleteRequest(getID(), true);
            mHasFetcher = false;
        }
    }

    return mIsFetching;
}

void LLViewerFetchedTexture::clearFetchedResults()
{
    // <FS:Ansariel> For texture refresh
    mIsMissingAsset = false;
    // <FS:Trish> Vulkanstorm 95c781b500: and the level failed fetches held it at, with any retry wait
    mMinDiscardLevel = 0;
    mFSFetchRetry.clear();
    // </FS:Trish>

    if(mNeedsCreateTexture || mIsFetching)
    {
        return;
    }

    cleanup();
    destroyGLTexture();

    if(getDiscardLevel() >= 0) //sculpty texture, force to invalidate
    {
        mGLTexturep->forceToInvalidateGLTexture();
    }
}

// <FS:Trish> Keep the texture list's fetching set current
void LLViewerFetchedTexture::setIsFetching(bool fetching)
{
    if (mIsFetching != fetching)
    {
        mIsFetching = fetching;
        gTextureList.onTextureFetchingChanged(this, fetching);
    }
}
// </FS:Trish>

void LLViewerFetchedTexture::forceToDeleteRequest()
{
    if (mHasFetcher)
    {
        mHasFetcher = false;
        // <FS:Trish> Keep the texture list's fetching set current
        //mIsFetching = false;
        setIsFetching(false);
        // </FS:Trish>
    }

    resetTextureStats();

    mDesiredDiscardLevel = getMaxDiscardLevel() + 1;
}

void LLViewerFetchedTexture::setIsMissingAsset(bool is_missing)
{
    if (is_missing == mIsMissingAsset)
    {
        return;
    }
    if (is_missing)
    {
        if (mUrl.empty())
        {
            LL_WARNS() << mID << ": Marking image as missing" << LL_ENDL;
        }
        else
        {
            // This may or may not be an error - it is normal to have no
            // map tile on an empty region, but bad if we're failing on a
            // server bake texture.
            if (getFTType() != FTT_MAP_TILE)
            {
                LL_WARNS() << mUrl << ": Marking image as missing" << LL_ENDL;
            }
        }
        if (mHasFetcher)
        {
            LLAppViewer::getTextureFetch()->deleteRequest(getID(), true);
            mHasFetcher = false;
            // <FS:Trish> Keep the texture list's fetching set current
            //mIsFetching = false;
            setIsFetching(false);
            // </FS:Trish>
            mLastPacketTimer.reset();
            mFetchState = 0;
            mFetchPriority = 0;
        }
    }
    else
    {
        LL_INFOS() << mID << ": un-flagging missing asset" << LL_ENDL;
    }
    mIsMissingAsset = is_missing;
}

void LLViewerFetchedTexture::setLoadedCallback( loaded_callback_func loaded_callback,
                                       S32 discard_level, bool keep_imageraw, bool needs_aux, void* userdata,
                                       LLLoadedCallbackEntry::source_callback_list_t* src_callback_list, bool pause)
{
    //
    // Don't do ANYTHING here, just add it to the global callback list
    //
    if (mLoadedCallbackList.empty())
    {
        // Put in list to call this->doLoadedCallbacks() periodically
        gTextureList.mCallbackList.insert(this);
        mLoadedCallbackDesiredDiscardLevel = (S8)discard_level;
    }
    else
    {
        mLoadedCallbackDesiredDiscardLevel = llmin(mLoadedCallbackDesiredDiscardLevel, (S8)discard_level);
    }

    if(mPauseLoadedCallBacks)
    {
        if(!pause)
        {
            unpauseLoadedCallbacks(src_callback_list);
        }
    }
    else if(pause)
    {
        pauseLoadedCallbacks(src_callback_list);
    }

    LLLoadedCallbackEntry* entryp = new LLLoadedCallbackEntry(loaded_callback, discard_level, keep_imageraw, userdata, src_callback_list, this, pause);
    mLoadedCallbackList.push_back(entryp);

    mNeedsAux |= needs_aux;
    if(keep_imageraw)
    {
        mSaveRawImage = true;
    }
    if (mNeedsAux && mAuxRawImage.isNull() && getDiscardLevel() >= 0)
    {
        if(mHasAux)
        {
            //trigger a refetch
            forceToRefetchTexture();
        }
        else
        {
            // We need aux data, but we've already loaded the image, and it didn't have any
            LL_WARNS() << "No aux data available for callback for image:" << getID() << LL_ENDL;
        }
    }
    mLastCallBackActiveTime = sCurrentTime ;
        mLastReferencedSavedRawImageTime = sCurrentTime;
}

void LLViewerFetchedTexture::clearCallbackEntryList()
{
    if(mLoadedCallbackList.empty())
    {
        return;
    }

    for(callback_list_t::iterator iter = mLoadedCallbackList.begin();
            iter != mLoadedCallbackList.end(); )
    {
        LLLoadedCallbackEntry *entryp = *iter;

        // We never finished loading the image.  Indicate failure.
        // Note: this allows mLoadedCallbackUserData to be cleaned up.
        entryp->mCallback(false, this, NULL, NULL, 0, true, entryp->mUserData);
        iter = mLoadedCallbackList.erase(iter);
        delete entryp;
    }
    gTextureList.mCallbackList.erase(this);

    mLoadedCallbackDesiredDiscardLevel = S8_MAX;
    if(needsToSaveRawImage())
    {
        destroySavedRawImage();
    }

    return;
}

void LLViewerFetchedTexture::deleteCallbackEntry(const LLLoadedCallbackEntry::source_callback_list_t* callback_list)
{
    if(mLoadedCallbackList.empty() || !callback_list)
    {
        return;
    }

    S32 desired_discard = S8_MAX;
    S32 desired_raw_discard = INVALID_DISCARD_LEVEL;
    for(callback_list_t::iterator iter = mLoadedCallbackList.begin();
            iter != mLoadedCallbackList.end(); )
    {
        LLLoadedCallbackEntry *entryp = *iter;
        if(entryp->mSourceCallbackList == callback_list)
        {
            // We never finished loading the image.  Indicate failure.
            // Note: this allows mLoadedCallbackUserData to be cleaned up.
            entryp->mCallback(false, this, NULL, NULL, 0, true, entryp->mUserData);
            iter = mLoadedCallbackList.erase(iter);
            delete entryp;
        }
        else
        {
            ++iter;

            desired_discard = llmin(desired_discard, entryp->mDesiredDiscard);
            if(entryp->mNeedsImageRaw)
            {
                desired_raw_discard = llmin(desired_raw_discard, entryp->mDesiredDiscard);
            }
        }
    }

    mLoadedCallbackDesiredDiscardLevel = desired_discard;
    if (mLoadedCallbackList.empty())
    {
        // If we have no callbacks, take us off of the image callback list.
        gTextureList.mCallbackList.erase(this);

        if(needsToSaveRawImage())
        {
            destroySavedRawImage();
        }
    }
    else if(needsToSaveRawImage() && mBoostLevel != LLGLTexture::BOOST_PREVIEW)
    {
        if(desired_raw_discard != INVALID_DISCARD_LEVEL)
        {
            mDesiredSavedRawDiscardLevel = desired_raw_discard;
        }
        else
        {
            destroySavedRawImage();
        }
    }
}

void LLViewerFetchedTexture::unpauseLoadedCallbacks(const LLLoadedCallbackEntry::source_callback_list_t* callback_list)
{
    if(!callback_list)
{
        mPauseLoadedCallBacks = false;
        return;
    }

    bool need_raw = false;
    for(callback_list_t::iterator iter = mLoadedCallbackList.begin();
            iter != mLoadedCallbackList.end(); )
    {
        LLLoadedCallbackEntry *entryp = *iter++;
        if(entryp->mSourceCallbackList == callback_list)
        {
            entryp->mPaused = false;
            if(entryp->mNeedsImageRaw)
            {
                need_raw = true;
            }
        }
    }
    mPauseLoadedCallBacks = false ;
    mLastCallBackActiveTime = sCurrentTime ;
    mForceCallbackFetch = true;
    if(need_raw)
    {
        mSaveRawImage = true;
    }
}

void LLViewerFetchedTexture::pauseLoadedCallbacks(const LLLoadedCallbackEntry::source_callback_list_t* callback_list)
{
    if(!callback_list)
{
        return;
    }

    bool paused = true;

    for(callback_list_t::iterator iter = mLoadedCallbackList.begin();
            iter != mLoadedCallbackList.end(); )
    {
        LLLoadedCallbackEntry *entryp = *iter++;
        if(entryp->mSourceCallbackList == callback_list)
        {
            entryp->mPaused = true;
        }
        else if(!entryp->mPaused)
        {
            paused = false;
        }
    }

    if(paused)
    {
        mPauseLoadedCallBacks = true;//when set, loaded callback is paused.
        resetTextureStats();
        mSaveRawImage = false;
    }
}

bool LLViewerFetchedTexture::doLoadedCallbacks()
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;
    static const F32 MAX_INACTIVE_TIME = 900.f ; //seconds
    static const F32 MAX_IDLE_WAIT_TIME = 5.f ; //seconds

    if (mNeedsCreateTexture)
    {
        return false;
    }
    if(mPauseLoadedCallBacks)
    {
        destroyRawImage();
        return false; //paused
    }
    if(sCurrentTime - mLastCallBackActiveTime > MAX_INACTIVE_TIME && !mIsFetching)
    {
        if (mFTType == FTT_SERVER_BAKE)
        {
            //output some debug info
            LL_INFOS() << "baked texture: " << mID << "clears all call backs due to inactivity." << LL_ENDL;
            LL_INFOS() << mUrl << LL_ENDL;
            LL_INFOS() << "current discard: " << getDiscardLevel() << " current discard for fetch: " << getCurrentDiscardLevelForFetching() <<
                " Desired discard: " << getDesiredDiscardLevel() << "decode Pri: " << mMaxVirtualSize << LL_ENDL;
        }

        clearCallbackEntryList() ; //remove all callbacks.
        return false ;
    }

    bool res = false;

    if (isMissingAsset())
    {
        if (mFTType == FTT_SERVER_BAKE)
        {
            //output some debug info
            LL_INFOS() << "baked texture: " << mID << "is missing." << LL_ENDL;
            LL_INFOS() << mUrl << LL_ENDL;
        }

        for(callback_list_t::iterator iter = mLoadedCallbackList.begin();
            iter != mLoadedCallbackList.end(); )
        {
            LLLoadedCallbackEntry *entryp = *iter++;
            // We never finished loading the image.  Indicate failure.
            // Note: this allows mLoadedCallbackUserData to be cleaned up.
            entryp->mCallback(false, this, NULL, NULL, 0, true, entryp->mUserData);
            delete entryp;
        }
        mLoadedCallbackList.clear();

        // Remove ourself from the global list of textures with callbacks
        gTextureList.mCallbackList.erase(this);
        return false;
    }

    S32 gl_discard = getDiscardLevel();

    // If we don't have a legit GL image, set it to be lower than the worst discard level
    if (gl_discard == -1)
    {
        gl_discard = MAX_DISCARD_LEVEL + 1;
    }

    //
    // Determine the quality levels of textures that we can provide to callbacks
    // and whether we need to do decompression/readback to get it
    //
    S32 current_raw_discard = MAX_DISCARD_LEVEL + 1; // We can always do a readback to get a raw discard
    S32 best_raw_discard = gl_discard;  // Current GL quality level
    S32 current_aux_discard = MAX_DISCARD_LEVEL + 1;
    S32 best_aux_discard = MAX_DISCARD_LEVEL + 1;
    LLImageRaw *current_raw_image = nullptr;

    if (mIsRawImageValid)
    {
        // If we have an existing raw image, we have a baseline for the raw
        // and auxiliary quality levels.
        // Note: we call updateImagesCreateTextures before callbacks, which
        // leads to destroyRawImage and deletes raw image. So this case
        // might be rare or even never trigger as there is never a raw image,
        // only a saved one.
        current_raw_discard = mRawDiscardLevel;
        best_raw_discard = llmin(best_raw_discard, mRawDiscardLevel);
        best_aux_discard = llmin(best_aux_discard, mRawDiscardLevel); // We always decode the aux when we decode the base raw
        current_aux_discard = llmin(current_aux_discard, best_aux_discard);
        current_raw_image = mRawImage;
    }
    else if (mSavedRawImage.notNull())
    {
        // We have a saved raw image, we can use that as our baseline for
        // raw and auxiliary quality levels.
        current_raw_discard = mSavedRawDiscardLevel;
        best_raw_discard = llmin(best_raw_discard, mSavedRawDiscardLevel);
        best_aux_discard = llmin(best_aux_discard, mSavedRawDiscardLevel); // We always decode the aux when we decode the base raw
        current_aux_discard = llmin(current_aux_discard, best_aux_discard);
        current_raw_image = mSavedRawImage;
    }
    else
    {
        // We have no data at all, we need to get it
        // Do this by forcing the best aux discard to be 0.
        best_aux_discard = 0;
    }


    //
    // See if any of the callbacks would actually run using the data that we can provide,
    // and also determine if we need to perform any readbacks or decodes.
    //
    bool run_gl_callbacks = false;
    bool run_raw_callbacks = false;
    bool need_readback = false;

    for(callback_list_t::iterator iter = mLoadedCallbackList.begin();
        iter != mLoadedCallbackList.end(); )
    {
        LLLoadedCallbackEntry *entryp = *iter++;

        if (entryp->mNeedsImageRaw)
        {
            if (mNeedsAux)
            {
                //
                // Need raw and auxiliary channels
                //
                if (entryp->mLastUsedDiscard > current_aux_discard)
                {
                    // We have useful data, run the callbacks
                    run_raw_callbacks = true;
                }
            }
            else
            {
                if (entryp->mLastUsedDiscard > current_raw_discard)
                {
                    // We have useful data, just run the callbacks
                    run_raw_callbacks = true;
                }
                else if (entryp->mLastUsedDiscard > best_raw_discard)
                {
                    // We can readback data, and then run the callbacks
                    need_readback = true;
                    run_raw_callbacks = true;
                }
            }
        }
        else
        {
            // Needs just GL
            if (entryp->mLastUsedDiscard > gl_discard)
            {
                // We have enough data, run this callback requiring GL data
                run_gl_callbacks = true;
            }
        }
    }

    if (need_readback)
    {
        readbackRawImage();
        if (mIsRawImageValid)
        {
            current_raw_discard = mRawDiscardLevel;
            current_raw_image = mRawImage;
        }
    }

    //
    // Run raw/auxiliary data callbacks
    //
    if (run_raw_callbacks && current_raw_image != nullptr && (current_raw_discard <= getMaxDiscardLevel()))
    {
        // Do callbacks which require raw image data.
        //LL_INFOS() << "doLoadedCallbacks raw for " << getID() << LL_ENDL;

        // Call each party interested in the raw data.
        for(callback_list_t::iterator iter = mLoadedCallbackList.begin();
            iter != mLoadedCallbackList.end(); )
        {
            callback_list_t::iterator curiter = iter++;
            LLLoadedCallbackEntry *entryp = *curiter;
            if (entryp->mNeedsImageRaw && (entryp->mLastUsedDiscard > current_raw_discard))
            {
                // If we've loaded all the data there is to load or we've loaded enough
                // to satisfy the interested party, then this is the last time that
                // we're going to call them.

                mLastCallBackActiveTime = sCurrentTime;
                if(mNeedsAux && mAuxRawImage.isNull())
                {
                    LL_WARNS() << "Raw Image with no Aux Data for callback" << LL_ENDL;
                }
                bool final = current_raw_discard <= entryp->mDesiredDiscard;
                //LL_INFOS() << "Running callback for " << getID() << LL_ENDL;
                //LL_INFOS() << current_raw_image->getWidth() << "x" << current_raw_image->getHeight() << LL_ENDL;
                entryp->mLastUsedDiscard = current_raw_discard;
                entryp->mCallback(true, this, current_raw_image, mAuxRawImage, current_raw_discard, final, entryp->mUserData);
                if (final)
                {
                    iter = mLoadedCallbackList.erase(curiter);
                    delete entryp;
                }
                res = true;
            }
        }
    }

    //
    // Run GL callbacks
    //
    if (run_gl_callbacks && (gl_discard <= getMaxDiscardLevel()))
    {
        //LL_INFOS() << "doLoadedCallbacks GL for " << getID() << LL_ENDL;

        // Call the callbacks interested in GL data.
        for(callback_list_t::iterator iter = mLoadedCallbackList.begin();
            iter != mLoadedCallbackList.end(); )
        {
            callback_list_t::iterator curiter = iter++;
            LLLoadedCallbackEntry *entryp = *curiter;
            if (!entryp->mNeedsImageRaw && (entryp->mLastUsedDiscard > gl_discard))
            {
                mLastCallBackActiveTime = sCurrentTime;
                bool final = gl_discard <= entryp->mDesiredDiscard;
                entryp->mLastUsedDiscard = gl_discard;
                entryp->mCallback(true, this, NULL, NULL, gl_discard, final, entryp->mUserData);
                if (final)
                {
                    iter = mLoadedCallbackList.erase(curiter);
                    delete entryp;
                }
                res = true;
            }
        }
    }

    // Done with any raw image data at this point (will be re-created if we still have callbacks)
    destroyRawImage();

    //
    // If we have no callbacks, take us off of the image callback list.
    //
    if (mLoadedCallbackList.empty())
    {
        gTextureList.mCallbackList.erase(this);
    }
    else if(!res && mForceCallbackFetch && sCurrentTime - mLastCallBackActiveTime > MAX_IDLE_WAIT_TIME && !mIsFetching)
    {
        //wait for long enough but no fetching request issued, force one.
        forceToRefetchTexture(mLoadedCallbackDesiredDiscardLevel, 5.f);
        mForceCallbackFetch = false; //fire once.
    }

    return res;
}

//virtual
void LLViewerFetchedTexture::forceImmediateUpdate()
{
    //only immediately update a deleted texture which is now being re-used.
    if(!isDeleted())
    {
        return;
    }
    //if already called forceImmediateUpdate()
    if(mInImageList && mMaxVirtualSize == LLViewerFetchedTexture::sMaxVirtualSize)
    {
        return;
    }

    gTextureList.forceImmediateUpdate(this);
    return;
}

bool LLViewerFetchedTexture::needsToSaveRawImage()
{
    return mForceToSaveRawImage || mSaveRawImage;
}

void LLViewerFetchedTexture::destroyRawImage()
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;
    if (mAuxRawImage.notNull() && !needsToSaveRawImage())
    {
        sAuxCount--;
        mAuxRawImage = nullptr;
    }

    if (mRawImage.notNull())
    {
        sRawCount--;

        if(mIsRawImageValid)
        {
            if(needsToSaveRawImage())
            {
                saveRawImage();
            }
        }

        mRawImage = nullptr;

        mIsRawImageValid = false;
        mRawDiscardLevel = INVALID_DISCARD_LEVEL;
    }
}

void LLViewerFetchedTexture::saveRawImage()
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;
    if(mRawImage.isNull() || mRawImage == mSavedRawImage || (mSavedRawDiscardLevel >= 0 && mSavedRawDiscardLevel <= mRawDiscardLevel))
    {
        return;
    }

    LLImageDataSharedLock lock(mRawImage);

    mSavedRawDiscardLevel = mRawDiscardLevel;
    if (mBoostLevel == LLGLTexture::BOOST_ICON)
    {
        S32 expected_width = llmax(mKnownDrawWidth, DEFAULT_ICON_DIMENSIONS);
        S32 expected_height = llmax(mKnownDrawHeight, DEFAULT_ICON_DIMENSIONS);
        if (mRawImage->getWidth() > expected_width || mRawImage->getHeight() > expected_height)
        {
            mSavedRawImage = new LLImageRaw(expected_width, expected_height, mRawImage->getComponents());
            mSavedRawImage->copyScaled(mRawImage);
        }
        else
        {
            mSavedRawImage = new LLImageRaw(mRawImage->getData(), mRawImage->getWidth(), mRawImage->getHeight(), mRawImage->getComponents());
        }
    }
    else if (mBoostLevel == LLGLTexture::BOOST_THUMBNAIL)
    {
        if (mRawImage->getWidth() > DEFAULT_THUMBNAIL_DIMENSIONS || mRawImage->getHeight() > DEFAULT_THUMBNAIL_DIMENSIONS)
        {
            mSavedRawImage = new LLImageRaw(DEFAULT_THUMBNAIL_DIMENSIONS, DEFAULT_THUMBNAIL_DIMENSIONS, mRawImage->getComponents());
            mSavedRawImage->copyScaled(mRawImage);
        }
        else
        {
            mSavedRawImage = new LLImageRaw(mRawImage->getData(), mRawImage->getWidth(), mRawImage->getHeight(), mRawImage->getComponents());
        }
    }
    else if (mBoostLevel == LLGLTexture::BOOST_SCULPTED)
    {
        S32 expected_width = mKnownDrawWidth > 0 ? mKnownDrawWidth : sMaxSculptRez;
        S32 expected_height = mKnownDrawHeight > 0 ? mKnownDrawHeight : sMaxSculptRez;
        if (mRawImage->getWidth() > expected_width || mRawImage->getHeight() > expected_height)
        {
            mSavedRawImage = new LLImageRaw(expected_width, expected_height, mRawImage->getComponents());
            mSavedRawImage->copyScaled(mRawImage);
        }
        else
        {
            mSavedRawImage = new LLImageRaw(mRawImage->getData(), mRawImage->getWidth(), mRawImage->getHeight(), mRawImage->getComponents());
        }
    }
    else
    {
        mSavedRawImage = new LLImageRaw(mRawImage->getData(), mRawImage->getWidth(), mRawImage->getHeight(), mRawImage->getComponents());
    }

    if(mForceToSaveRawImage && mSavedRawDiscardLevel <= mDesiredSavedRawDiscardLevel)
    {
        mForceToSaveRawImage = false;
    }

    mLastReferencedSavedRawImageTime = sCurrentTime;
}

//force to refetch the texture to the discard level
void LLViewerFetchedTexture::forceToRefetchTexture(S32 desired_discard, F32 kept_time)
{
    if(mForceToSaveRawImage)
    {
        desired_discard = llmin(desired_discard, mDesiredSavedRawDiscardLevel);
        kept_time = llmax(kept_time, mKeptSavedRawImageTime);
    }

    //trigger a new fetch.
    mForceToSaveRawImage = true ;
    mDesiredSavedRawDiscardLevel = desired_discard ;
    mKeptSavedRawImageTime = kept_time ;
    mLastReferencedSavedRawImageTime = sCurrentTime ;
    mSavedRawImage = NULL ;
    mSavedRawDiscardLevel = -1 ;
}

void LLViewerFetchedTexture::forceToSaveRawImage(S32 desired_discard, F32 kept_time)
{
    mKeptSavedRawImageTime = kept_time;
    mLastReferencedSavedRawImageTime = sCurrentTime;

    if(mSavedRawDiscardLevel > -1 && mSavedRawDiscardLevel <= desired_discard)
    {
        return; //raw imge is ready.
    }

    if(!mForceToSaveRawImage || mDesiredSavedRawDiscardLevel < 0 || mDesiredSavedRawDiscardLevel > desired_discard)
    {
        mForceToSaveRawImage = true;
        mDesiredSavedRawDiscardLevel = desired_discard;
    }
}

// <FS:Trish> Textures whose readback is in flight, polled once a frame (gIdleCallbacks) until it lands
namespace
{
    std::vector<LLPointer<LLViewerFetchedTexture>> sFSPendingReadbacks;
    bool sFSReadbackPollAdded = false;
}

//static
void LLViewerFetchedTexture::fsClearReadbacks()
{
    if (sFSReadbackPollAdded)
    {
        gIdleCallbacks.deleteFunction(&LLViewerFetchedTexture::fsPollReadbacks, nullptr);
        sFSReadbackPollAdded = false;
    }
    sFSPendingReadbacks.clear(); // left for static destruction, they were released after GL and the fetcher were gone
}

//static
void LLViewerFetchedTexture::fsPollReadbacks(void*)
{
    if (sFSPendingReadbacks.empty())
    {
        return;
    }
    std::vector<LLPointer<LLViewerFetchedTexture>> pending;
    pending.swap(sFSPendingReadbacks);
    for (LLPointer<LLViewerFetchedTexture>& tex : pending)
    {
        // take the result if nobody has (doLoadedCallbacks may have); never ask for a new one from here
        if (tex->mGLTexturep.notNull() && tex->mGLTexturep->fsHasReadback() && !tex->readbackRawImage())
        {
            continue;   // still in flight: it put itself back on the list
        }
        // landed (or gone): sculpt() kept the old shape while it waited, so rebuild, as postCreateTexture does
        for (U32 i = 0; i < tex->mNumVolumes[LLRender::SCULPT_TEX]; ++i)
        {
            LLVOVolume* volume = tex->mVolumeList[LLRender::SCULPT_TEX][i];
            if (volume)
            {
                volume->mSculptChanged = true;
                gPipeline.markRebuild(volume->mDrawable);
            }
        }
    }
}
// </FS:Trish>

// <FS:Trish> Asynchronous readback with the render thread: false while it is in flight
//void LLViewerFetchedTexture::readbackRawImage() // <FS:Trish/>
bool LLViewerFetchedTexture::readbackRawImage()
// </FS:Trish>
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;

    // readback the raw image from vram if the current raw image is null or smaller than the texture
    if (mGLTexturep.notNull() && mGLTexturep->getTexName() != 0 &&
        (mRawImage.isNull() || mRawImage->getWidth() < mGLTexturep->getWidth() || mRawImage->getHeight() < mGLTexturep->getHeight() ))
    {
        // <FS:Trish> With the render thread a synchronous readback waits for its whole queue: ask for it
        // asynchronously, and leave the raw image as it is until it lands
        LLPointer<LLImageRaw> raw = new LLImageRaw();
        const LLImageGL::EFSReadback result = mGLTexturep->fsReadBackRawAsync(-1, raw);
        if (result == LLImageGL::FS_READBACK_PENDING)
        {
            if (std::find(sFSPendingReadbacks.begin(), sFSPendingReadbacks.end(), this) == sFSPendingReadbacks.end())
            {
                sFSPendingReadbacks.push_back(this);
            }
            if (!sFSReadbackPollAdded)
            {
                sFSReadbackPollAdded = true;
                gIdleCallbacks.addFunction(&LLViewerFetchedTexture::fsPollReadbacks, nullptr);
            }
            return false;
        }
        // </FS:Trish>
        if (mRawImage.isNull())
        {
            sRawCount++;
        }
        // <FS:Trish>
        //mRawImage = new LLImageRaw();
        //if (!mGLTexturep->readBackRaw(-1, mRawImage, false))
        mRawImage = raw;
        if (result != LLImageGL::FS_READBACK_DONE)
        // </FS:Trish>
        {
            mRawImage = nullptr;
            mIsRawImageValid = false;
            mRawDiscardLevel = INVALID_DISCARD_LEVEL;
            sRawCount--;
        }
        else
        {
            mIsRawImageValid = true;
            mRawDiscardLevel = mGLTexturep->getDiscardLevel();
        }
    }
    return true; // <FS:Trish/>
}

void LLViewerFetchedTexture::destroySavedRawImage()
{
    if(mLastReferencedSavedRawImageTime < mKeptSavedRawImageTime)
    {
        return; //keep the saved raw image.
    }

    mForceToSaveRawImage  = false;
    mSaveRawImage = false;

    clearCallbackEntryList();

    mSavedRawImage = NULL ;
    mForceToSaveRawImage  = false ;
    mSaveRawImage = false ;
    mSavedRawDiscardLevel = -1 ;
    mDesiredSavedRawDiscardLevel = -1 ;
    mLastReferencedSavedRawImageTime = 0.0f ;
    mKeptSavedRawImageTime = 0.f ;

    if(mAuxRawImage.notNull())
    {
        sAuxCount--;
        mAuxRawImage = NULL;
    }
}

LLImageRaw* LLViewerFetchedTexture::getSavedRawImage()
{
    mLastReferencedSavedRawImageTime = sCurrentTime;

    return mSavedRawImage;
}

const LLImageRaw* LLViewerFetchedTexture::getSavedRawImage() const
{
    return mSavedRawImage;
}

bool LLViewerFetchedTexture::hasSavedRawImage() const
{
    return mSavedRawImage.notNull();
}

F32 LLViewerFetchedTexture::getElapsedLastReferencedSavedRawImageTime() const
{
    return sCurrentTime - mLastReferencedSavedRawImageTime;
}

//----------------------------------------------------------------------------------------------
//end of LLViewerFetchedTexture
//----------------------------------------------------------------------------------------------

//----------------------------------------------------------------------------------------------
//start of LLViewerLODTexture
//----------------------------------------------------------------------------------------------
LLViewerLODTexture::LLViewerLODTexture(const LLUUID& id, FTType f_type, const LLHost& host, bool usemipmaps)
    : LLViewerFetchedTexture(id, f_type, host, usemipmaps)
{
    init(true);
}

LLViewerLODTexture::LLViewerLODTexture(const std::string& url, FTType f_type, const LLUUID& id, bool usemipmaps)
    : LLViewerFetchedTexture(url, f_type, id, usemipmaps)
{
    init(true);
}

void LLViewerLODTexture::init(bool firstinit)
{
    mTexelsPerImage = 64*64;
}

//virtual
S8 LLViewerLODTexture::getType() const
{
    return LLViewerTexture::LOD_TEXTURE;
}

bool LLViewerLODTexture::isUpdateFrozen()
{
    return LLViewerTexture::sFreezeImageUpdates;
}

// This is gauranteed to get called periodically for every texture
//virtual
void LLViewerLODTexture::processTextureStats()
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;
    updateVirtualSize();
    // <FS:Trish> The UUID may already have been created as an LOD texture.
    if (fsNameTagNeedsFullResolution())
    {
        mDesiredDiscardLevel = 0;
        return;
    }
    // </FS:Trish>
    const bool fs_release_faceless = fsFacelessReleaseDue(); // <FS:Trish/> FSTextureReleaseFaceless

    bool did_downscale = false;

    static LLCachedControl<bool> textures_fullres(gSavedSettings,"TextureLoadFullRes", false);

    F32 max_tex_res = MAX_IMAGE_SIZE_DEFAULT;
    if (mBoostLevel < LLGLTexture::BOOST_HIGH)
    {
        // restrict texture resolution to download based on RenderMaxTextureResolution
        static LLCachedControl<U32> max_texture_resolution(gSavedSettings, "RenderMaxTextureResolution", 2048);
        // sanity clamp debug setting to avoid settings hack shenanigans
        max_tex_res = (F32)llclamp((S32)max_texture_resolution, 512, MAX_IMAGE_SIZE_DEFAULT);
        mMaxVirtualSize = llmin(mMaxVirtualSize, max_tex_res * max_tex_res);
    }

    if (textures_fullres)
    {
        mDesiredDiscardLevel = 0;
    }
    // Generate the request priority and render priority
    else if (mDontDiscard || !mUseMipMaps)
    {
        mDesiredDiscardLevel = 0;
        if (mFullWidth > MAX_IMAGE_SIZE_DEFAULT || mFullHeight > MAX_IMAGE_SIZE_DEFAULT)
            mDesiredDiscardLevel = 1; // MAX_IMAGE_SIZE_DEFAULT = 2048 and max size ever is 4096
    }
    else if (mBoostLevel < LLGLTexture::BOOST_HIGH && mMaxVirtualSize <= 10.f)
    {
        // If the image has not been significantly visible in a while, we don't want it
        mDesiredDiscardLevel = llmin(mMinDesiredDiscardLevel, (S8)(MAX_DISCARD_LEVEL + 1));
        mDesiredDiscardLevel = llmin(mDesiredDiscardLevel, (S32)mLoadedCallbackDesiredDiscardLevel);

        // <FS:Trish> Faceless textures are not destroyed under memory pressure: in a busy scene that
        // ran on every pass and textures coming back into view paid a full refetch (grey flashes, hitching).
        // Shrunk instead, under the same memory pressure as visible textures and only when not drawn
        // lately: otherwise everything that loaded at full size and then went out of view (thousands
        // after a login in a busy place) kept its memory, the bias stayed at its cap and every new
        // texture loaded small and late until they were released. A shrunk texture still shows at
        // once when it comes back into view, and sharpens as it loads again.
        if (mBoostLevel < LLGLTexture::BOOST_AVATAR_BAKED && // as for visible textures: not bakes or terrain
            getDiscardLevel() < mDesiredDiscardLevel &&
            !mForceToSaveRawImage &&
            mGLTexturep.notNull() && !mGLTexturep->getBoundRecently() &&
            LLViewerTexture::fsUnderDownscalePressure())
        {
            scaleDown();
        }
        // FSTextureReleaseFaceless: on no face for a while and nothing else uses it, so it goes to its
        // smallest size whatever the memory pressure. Not counted as shrunk for memory (mFSDownscaleTime):
        // when it is back on a face it loads again at once.
        else if (fs_release_faceless &&
                 getDiscardLevel() < llmin((S32)mDesiredDiscardLevel, mGLTexturep->getMaxDiscardLevel()) &&
                 FSTextureRelease::takeBudget(getTextureMemory().value()))
        {
            mFSFacelessRelease = true;
            if (!mDownScalePending)
            {
                mDownScalePending = true;
                gTextureList.mDownScaleQueue.push(this);
            }
        }
        // </FS:Trish>
    }
    else if (!mFullWidth  || !mFullHeight)
    {
        mDesiredDiscardLevel =  getMaxDiscardLevel();
        mDesiredDiscardLevel = llmin(mDesiredDiscardLevel, (S32)mLoadedCallbackDesiredDiscardLevel);
    }
    else
    {
        //static const F64 log_2 = log(2.0);
        static const F64 log_4 = log(4.0);

        F32 discard_level = 0.f;

        // If we know the output width and height, we can force the discard
        // level to the correct value, and thus not decode more texture
        // data than we need to.
        if (mKnownDrawWidth && mKnownDrawHeight)
        {
            S32 draw_texels = mKnownDrawWidth * mKnownDrawHeight;
            draw_texels = llclamp(draw_texels, MIN_IMAGE_AREA, MAX_IMAGE_AREA);

            // Use log_4 because we're in square-pixel space, so an image
            // with twice the width and twice the height will have mTexelsPerImage
            // 4 * draw_size
            discard_level = (F32)(log(mTexelsPerImage / draw_texels) / log_4);
        }
        else
        {
            // Calculate the required scale factor of the image using pixels per texel
            discard_level = (F32)(log(mTexelsPerImage / mMaxVirtualSize) / log_4);
        }

        // <FS:Trish> A deadband on the drop side only: going down a level waits until it is a
        // quarter of a level past the boundary, so a size hovering at a boundary doesn't keep
        // dropping and refetching the texture. Upgrades are never held back: holding them pinned
        // textures at a reduced level (e.g. half resolution, or mid progressive fetch) forever.
        //discard_level = floorf(discard_level);
        // FSTextureDiscardRoundNearest (off): the level nearest to the need instead of the next sharper
        // one, for a texture sized by its pixel area; a texture with a known draw size (UI images,
        // previews) keeps rounding sharper. The deadband then sits a quarter past the nearest boundary.
        {
            static LLCachedControl<bool> round_nearest(gSavedSettings, "FSTextureDiscardRoundNearest", false);
            const bool fs_nearest = round_nearest && !(mKnownDrawWidth && mKnownDrawHeight);
            const F32 wanted = discard_level;
            discard_level = fs_nearest ? floorf(wanted + 0.5f) : floorf(wanted);
            const S32 current = getDiscardLevel();
            if (current >= 0 && hasGLTexture())
            {
                if (discard_level > (F32)current && wanted < (F32)current + (fs_nearest ? 0.75f : 1.25f))
                {
                    discard_level = (F32)current;
                }
            }
        }
        // </FS:Trish>

        // <FS:Trish> A snapshot larger than the window shows each texture over more pixels than
        // the screen does: one discard level per doubling, set while the snapshot waits for them
        discard_level -= (F32)sSnapshotDiscardBoost;
        // </FS:Trish>

        F32 min_discard = 0.f;
        if (mFullWidth > max_tex_res || mFullHeight > max_tex_res)
            min_discard = 1.f;

        discard_level = llclamp(discard_level, min_discard, (F32)MAX_DISCARD_LEVEL);

        // Can't go higher than the max discard level
        mDesiredDiscardLevel = llmin(getMaxDiscardLevel() + 1, (S32)discard_level);
        // Clamp to min desired discard
        mDesiredDiscardLevel = llmin(mMinDesiredDiscardLevel, mDesiredDiscardLevel);

        //
        // At this point we've calculated the quality level that we want,
        // if possible.  Now we check to see if we have it, and take the
        // proper action if we don't.
        //

        S32 current_discard = getDiscardLevel();
        if (mBoostLevel < LLGLTexture::BOOST_AVATAR_BAKED)
        {
            // <FS:Trish> Downscale only under memory pressure
            // A downscale is a GPU pass plus a mipmap rebuild on the main thread, and travelling
            // fast queues thousands of them for textures that are receding -- most of which are
            // deleted shortly after anyway. With VRAM under target (bias 1) they buy nothing; the
            // bias rises as soon as memory is actually needed, and downscaling resumes then.
            //if (current_discard < mDesiredDiscardLevel && !mForceToSaveRawImage)
            // A whole level or more too fine goes at once; one level only under pressure (fsShouldDownscale)
            if (!mForceToSaveRawImage && fsShouldDownscale(current_discard, mDesiredDiscardLevel, mGLTexturep))
            // </FS:Trish>
            { // should scale down
                scaleDown();
            }
        }

        if (isUpdateFrozen() // we are out of memory and nearing max allowed bias
            && mBoostLevel < LLGLTexture::BOOST_SCULPTED
            && mDesiredDiscardLevel < current_discard)
        {
            // stop requesting more
            mDesiredDiscardLevel = current_discard;
        }
        mDesiredDiscardLevel = llmin(mDesiredDiscardLevel, (S32)mLoadedCallbackDesiredDiscardLevel);
    }

    if(mForceToSaveRawImage && mDesiredSavedRawDiscardLevel >= 0)
    {
        mDesiredDiscardLevel = llmin(mDesiredDiscardLevel, (S8)mDesiredSavedRawDiscardLevel);
    }

    // selection manager will immediately reset BOOST_SELECTED but never unsets it
    // unset it immediately after we consume it
    if (getBoostLevel() == BOOST_SELECTED)
    {
        // <FS:minerjr> [FIRE-36016] - Re-added Store/Restore boost levels of selected objects
        //setBoostLevel(BOOST_NONE);
        // Restore the boost level instead of just setting to BOOST_NONE
        // Can cause Sculpts and other boosted objects to lose boost and become subject to discard levels with Bias over 1.0f
        restoreBoostLevel();
        // </FS:minerjr>> [FIRE-36016]
    }
}

// <FS:Trish> No longer used here
//extern LLGLSLShader gCopyProgram;
// </FS:Trish>
// <FS:Trish> FSTextureReleaseFaceless
bool LLViewerFetchedTexture::fsFacelessReleaseDue()
{
    if (!FSTextureRelease::enabled() || getType() != LOD_TEXTURE || mBoostLevel != BOOST_NONE || getTotalNumFaces() > 0)
    {
        mFSFacelessSince = -1.f;
        return false;
    }
    if (mFSFacelessSince < 0.f)
    {
        mFSFacelessSince = sCurrentTime;
        return false;
    }
    const F32 delay = FSTextureRelease::delay();
    // While moving with the texture bias hold nothing resident is shrunk; the time on no face still counts
    if (sCurrentTime - mFSFacelessSince < delay || !FSTextureRelease::active())
    {
        return false;
    }
    // Only scene textures nothing else asks for: never on a face (something else loaded it), sculpt maps,
    // spot light projections, textures that keep or wait for their image (previews, bakes, callbacks),
    // fixed size or minimum discard users, GLTF scene materials, parcel media, and those still loading.
    if (!mHadSceneFaces || mGLTexturep.isNull() || !mGLTexturep->getHasGLTexture() || getDiscardLevel() < 0 ||
        mDontDiscard || !mUseMipMaps || !getUseDiscard() || mForceToSaveRawImage || needsToSaveRawImage() ||
        hasCallbacks() || forSculpt() || mKnownDrawWidth || mKnownDrawHeight ||
        mMinDesiredDiscardLevel <= getMaxDiscardLevel() || !mMaterialList.empty() || hasParcelMedia() ||
        getNumVolumes(LLRender::LIGHT_TEX) > 0 || getNumVolumes(LLRender::SCULPT_TEX) > 0 ||
        isFetching() || mCreatePending)
    {
        return false;
    }
    // Held only by the texture list (and the sweep calling this): LLViewerTextureList deletes it 30 s
    // after its last other reference went, so shrinking it first is GPU work for nothing
    if (getNumRefs() <= 3)
    {
        return false;
    }
    // Drawn, or asked for by something without a face (addTextureStats), within the delay: a HUD-like
    // or particle use between bursts, an environment or preview use. Particle sources are checked by
    // texture as well, for bursts further apart than the delay.
    if (sCurrentTime - mAdditionalStatsTime < delay ||
        LLImageGL::sLastFrameTime - mGLTexturep->mLastBindTime < delay ||
        FSTextureRelease::usedByParticles(this))
    {
        return false;
    }
    return true;
}
// </FS:Trish>

bool LLViewerLODTexture::scaleDown()
{
    if (mGLTexturep.isNull() || !mGLTexturep->getHasGLTexture())
    {
        return false;
    }

    if (!mDownScalePending)
    {
        mDownScalePending = true;
        gTextureList.mDownScaleQueue.push(this);
    }
    mFSDownscaleTime = sCurrentTime; // <FS:Trish/> sFSHoldSharpening

    return true;
}

//----------------------------------------------------------------------------------------------
//end of LLViewerLODTexture
//----------------------------------------------------------------------------------------------

//----------------------------------------------------------------------------------------------
//start of LLViewerMediaTexture
//----------------------------------------------------------------------------------------------
//static
void LLViewerMediaTexture::updateClass()
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;
    static const F32 MAX_INACTIVE_TIME = 30.f;

#if 0
    //force to play media.
    gSavedSettings.setBOOL("AudioStreamingMedia", true);
#endif

    for(media_map_t::iterator iter = sMediaMap.begin(); iter != sMediaMap.end(); )
    {
        LLViewerMediaTexture* mediap = iter->second;

        if(mediap->getNumRefs() == 1) //one reference by sMediaMap
        {
            //
            //Note: delay some time to delete the media textures to stop endlessly creating and immediately removing media texture.
            //
            if(mediap->getLastReferencedTimer()->getElapsedTimeF32() > MAX_INACTIVE_TIME)
            {
                media_map_t::iterator cur = iter++;
                sMediaMap.erase(cur);
                continue;
            }
        }
        ++iter;
    }
}

//static
void LLViewerMediaTexture::removeMediaImplFromTexture(const LLUUID& media_id)
{
    LLViewerMediaTexture* media_tex = findMediaTexture(media_id);
    if(media_tex)
    {
        media_tex->invalidateMediaImpl();
    }
}

//static
void LLViewerMediaTexture::cleanUpClass()
{
    sMediaMap.clear();
}

//static
LLViewerMediaTexture* LLViewerMediaTexture::findMediaTexture(const LLUUID& media_id)
{
    media_map_t::iterator iter = sMediaMap.find(media_id);
    if(iter == sMediaMap.end())
    {
        return NULL;
    }

    LLViewerMediaTexture* media_tex = iter->second;
    media_tex->setMediaImpl();
    media_tex->getLastReferencedTimer()->reset();

    return media_tex;
}

LLViewerMediaTexture::LLViewerMediaTexture(const LLUUID& id, bool usemipmaps, LLImageGL* gl_image)
    : LLViewerTexture(id, usemipmaps),
    mMediaImplp(NULL),
    mUpdateVirtualSizeTime(0)
{
    sMediaMap.insert(std::make_pair(id, this));

    mGLTexturep = gl_image;

    if(mGLTexturep.isNull())
    {
        generateGLTexture();
    }

    mGLTexturep->setAllowCompression(false);

    mGLTexturep->setNeedsAlphaAndPickMask(false);

    mIsPlaying = false;

    setMediaImpl();

    setCategory(LLGLTexture::MEDIA);

    LLViewerTexture* tex = gTextureList.findImage(mID, TEX_LIST_STANDARD);
    if(tex) //this media is a parcel media for tex.
    {
        tex->setParcelMedia(this);
    }
}

//virtual
LLViewerMediaTexture::~LLViewerMediaTexture()
{
    LLViewerTexture* tex = gTextureList.findImage(mID, TEX_LIST_STANDARD);
    if(tex) //this media is a parcel media for tex.
    {
        tex->setParcelMedia(NULL);
    }
}

void LLViewerMediaTexture::reinit(bool usemipmaps /* = true */)
{
    llassert(mGLTexturep.notNull());

    mUseMipMaps = usemipmaps;
    getLastReferencedTimer()->reset();
    mGLTexturep->setUseMipMaps(mUseMipMaps);
    mGLTexturep->setNeedsAlphaAndPickMask(false);
}

void LLViewerMediaTexture::setUseMipMaps(bool mipmap)
{
    mUseMipMaps = mipmap;

    if(mGLTexturep.notNull())
    {
        mGLTexturep->setUseMipMaps(mipmap);
    }
}

//virtual
S8 LLViewerMediaTexture::getType() const
{
    return LLViewerTexture::MEDIA_TEXTURE;
}

void LLViewerMediaTexture::invalidateMediaImpl()
{
    mMediaImplp = NULL;
}

void LLViewerMediaTexture::setMediaImpl()
{
    if(!mMediaImplp)
    {
        mMediaImplp = LLViewerMedia::getInstance()->getMediaImplFromTextureID(mID);
    }
}

//return true if all faces to reference to this media texture are found
//Note: mMediaFaceList is valid only for the current instant
//      because it does not check the face validity after the current frame.
bool LLViewerMediaTexture::findFaces()
{
    mMediaFaceList.clear();

    bool ret = true;

    LLViewerTexture* tex = gTextureList.findImage(mID, TEX_LIST_STANDARD);
    if(tex) //this media is a parcel media for tex.
    {
        for (U32 ch = 0; ch < LLRender::NUM_TEXTURE_CHANNELS; ++ch)
        {
            const ll_face_list_t* face_list = tex->getFaceList(ch);
            U32 end = tex->getNumFaces(ch);
        for(U32 i = 0; i < end; i++)
        {
            if ((*face_list)[i]->isMediaAllowed())
            {
                mMediaFaceList.push_back((*face_list)[i]);
            }
        }
    }
    }

    if(!mMediaImplp)
    {
        return true;
    }

    //for media on a face.
    const std::list< LLVOVolume* >* obj_list = mMediaImplp->getObjectList();
    std::list< LLVOVolume* >::const_iterator iter = obj_list->begin();
    for(; iter != obj_list->end(); ++iter)
    {
        LLVOVolume* obj = *iter;
        if (obj->isDead())
        {
            // Isn't supposed to happen, objects are supposed to detach
            // themselves on markDead()
            // If this happens, viewer is likely to crash
            llassert(0);
            LL_WARNS() << "Dead object in mMediaImplp's object list" << LL_ENDL;
            ret = false;
            continue;
        }

        if (obj->mDrawable.isNull() || obj->mDrawable->isDead())
        {
            ret = false;
            continue;
        }

        S32 face_id = -1;
        S32 num_faces = obj->mDrawable->getNumFaces();
        while((face_id = obj->getFaceIndexWithMediaImpl(mMediaImplp, face_id)) > -1 && face_id < num_faces)
        {
            LLFace* facep = obj->mDrawable->getFace(face_id);
            if(facep)
            {
                mMediaFaceList.push_back(facep);
            }
            else
            {
                ret = false;
            }
        }
    }

    return ret;
}

void LLViewerMediaTexture::initVirtualSize()
{
    if(mIsPlaying)
    {
        return;
    }

    findFaces();
    for(std::list< LLFace* >::iterator iter = mMediaFaceList.begin(); iter!= mMediaFaceList.end(); ++iter)
    {
        addTextureStats((*iter)->getVirtualSize());
    }
}

void LLViewerMediaTexture::addMediaToFace(LLFace* facep)
{
    if(facep)
    {
        facep->setHasMedia(true);
    }
    if(!mIsPlaying)
    {
        return; //no need to add the face because the media is not in playing.
    }

    switchTexture(LLRender::DIFFUSE_MAP, facep);
}

void LLViewerMediaTexture::removeMediaFromFace(LLFace* facep)
{
    if(!facep)
    {
        return;
    }
    facep->setHasMedia(false);

    if(!mIsPlaying)
    {
        return; //no need to remove the face because the media is not in playing.
    }

    mIsPlaying = false; //set to remove the media from the face.
    switchTexture(LLRender::DIFFUSE_MAP, facep);
    mIsPlaying = true; //set the flag back.

    if(getTotalNumFaces() < 1) //no face referencing to this media
    {
        stopPlaying();
    }
}

//virtual
void LLViewerMediaTexture::addFace(U32 ch, LLFace* facep)
{
    LLViewerTexture::addFace(ch, facep);

    const LLTextureEntry* te = facep->getTextureEntry();
    if(te && te->getID().notNull())
    {
        LLViewerTexture* tex = gTextureList.findImage(te->getID(), TEX_LIST_STANDARD);
        if(tex)
        {
// [SL:KB] - Patch: Render-TextureToggle (Catznip-5.2)
            // See LLViewerMediaTexture::removeFace()
            if (facep->isDefaultTexture(ch))
            {
                return;
            }
// [/SL:KB]
            mTextureList.push_back(tex);//increase the reference number by one for tex to avoid deleting it.
            return;
        }
    }

    //check if it is a parcel media
    if(facep->getTexture() && facep->getTexture() != this && facep->getTexture()->getID() == mID)
    {
        mTextureList.push_back(facep->getTexture()); //a parcel media.
        return;
    }

    if(te && te->getID().notNull()) //should have a texture
    {
        LL_WARNS_ONCE() << "The face's texture " << te->getID() << " is not valid. Face must have a valid texture before media texture." << LL_ENDL;
        // This might break the object, but it likely isn't a 'recoverable' situation.
        LLViewerFetchedTexture* tex = LLViewerTextureManager::getFetchedTexture(te->getID());
        mTextureList.push_back(tex);
    }
}

//virtual
//void LLViewerMediaTexture::removeFace(U32 ch, LLFace* facep)
// [SL:KB] - Patch: Render-TextureToggle (Catznip-5.2)
void LLViewerMediaTexture::removeFace(U32 channel, LLFace* facep)
// [/SL:KB]
{
// [SL:KB] - Patch: Render-TextureToggle (Catznip-5.2)
    LLViewerTexture::removeFace(channel, facep);
// [/SL:KB]
//  LLViewerTexture::removeFace(ch, facep);

    const LLTextureEntry* te = facep->getTextureEntry();
    if(te && te->getID().notNull())
    {
        LLViewerTexture* tex = gTextureList.findImage(te->getID(), TEX_LIST_STANDARD);
        if(tex)
        {
            for(std::list< LLPointer<LLViewerTexture> >::iterator iter = mTextureList.begin();
                iter != mTextureList.end(); ++iter)
            {
                if(*iter == tex)
                {
// [SL:KB] - Patch: Render-TextureToggle (Catznip-5.2)
                    // Switching to the default texture results in clearing the media textures on all prims;
                    // a side-effect is that we loose out on the reference to the original (non-media)
                    // texture potentially letting it dissapear from memory if this was the only reference to it
                    // (which is harmless, it just means we'll need to grab it from the cache or refetch it but
                    // the LL - debug - code at the bottom of addFace/removeFace disagrees so we'll hang on
                    // to it (and then block readding it a seond time higher up)
                    if (facep->isDefaultTexture(channel))
                    {
                        return;
                    }
// [/SL:KB]
                    mTextureList.erase(iter); //decrease the reference number for tex by one.
                    return;
                }
            }

            std::vector<const LLTextureEntry*> te_list;

            for (U32 ch = 0; ch < 3; ++ch)
            {
            //
            //we have some trouble here: the texture of the face is changed.
            //we need to find the former texture, and remove it from the list to avoid memory leaking.

                llassert(mNumFaces[ch] <= mFaceList[ch].size());

                for(U32 j = 0; j < mNumFaces[ch]; j++)
                {
                    te_list.push_back(mFaceList[ch][j]->getTextureEntry());//all textures are in use.
                }
            }

            if (te_list.empty())
            {
                mTextureList.clear();
                return;
            }

            auto end = te_list.size();

            for(std::list< LLPointer<LLViewerTexture> >::iterator iter = mTextureList.begin();
                iter != mTextureList.end(); ++iter)
            {
                size_t i = 0;

                for(i = 0; i < end; i++)
                {
                    if(te_list[i] && te_list[i]->getID() == (*iter)->getID())//the texture is in use.
                    {
                        te_list[i] = NULL;
                        break;
                    }
                }
                if(i == end) //no hit for this texture, remove it.
                {
// [SL:KB] - Patch: Render-TextureToggle (Catznip-5.2)
                    // See above
                    if (facep->isDefaultTexture(channel))
                    {
                        return;
                    }
// [/SL:KB]
                    mTextureList.erase(iter); //decrease the reference number for tex by one.
                    return;
                }
            }
        }
    }

    //check if it is a parcel media
    for(std::list< LLPointer<LLViewerTexture> >::iterator iter = mTextureList.begin();
                iter != mTextureList.end(); ++iter)
    {
        if((*iter)->getID() == mID)
        {
            mTextureList.erase(iter); //decrease the reference number for tex by one.
            return;
        }
    }

    if(te && te->getID().notNull()) //should have a texture but none found
    {
        LL_ERRS() << "mTextureList texture reference number is corrupted. Texture id: " << te->getID() << " List size: " << (U32)mTextureList.size() << LL_ENDL;
    }
}

void LLViewerMediaTexture::stopPlaying()
{
    // Don't stop the media impl playing here -- this breaks non-inworld media (login screen, search, and media browser).
//  if(mMediaImplp)
//  {
//      mMediaImplp->stop();
//  }
    mIsPlaying = false;
}

void LLViewerMediaTexture::switchTexture(U32 ch, LLFace* facep)
{
    if(facep)
    {
        //check if another media is playing on this face.
        if(facep->getTexture() && facep->getTexture() != this
            && facep->getTexture()->getType() == LLViewerTexture::MEDIA_TEXTURE)
        {
            if(mID == facep->getTexture()->getID()) //this is a parcel media
            {
                return; //let the prim media win.
            }
        }

        if(mIsPlaying) //old textures switch to the media texture
        {
            facep->switchTexture(ch, this);
        }
        else //switch to old textures.
        {
            const LLTextureEntry* te = facep->getTextureEntry();
            if(te)
            {
                LLViewerTexture* tex = te->getID().notNull() ? gTextureList.findImage(te->getID(), TEX_LIST_STANDARD) : NULL;
                if(!tex && te->getID() != mID)//try parcel media.
                {
                    tex = gTextureList.findImage(mID, TEX_LIST_STANDARD);
                }
                if(!tex)
                {
                    tex = LLViewerFetchedTexture::sDefaultImagep;
                }
                facep->switchTexture(ch, tex);
            }
        }
    }
}

void LLViewerMediaTexture::setPlaying(bool playing)
{
    if(!mMediaImplp)
    {
        return;
    }
    if(!playing && !mIsPlaying)
    {
        return; //media is already off
    }

    if(playing == mIsPlaying && !mMediaImplp->isUpdated())
    {
        return; //nothing has changed since last time.
    }

    mIsPlaying = playing;
    if(mIsPlaying) //is about to play this media
    {
        if(findFaces())
        {
            //about to update all faces.
            mMediaImplp->setUpdated(false);
        }

        if(mMediaFaceList.empty())//no face pointing to this media
        {
            stopPlaying();
            return;
        }

        for(std::list< LLFace* >::iterator iter = mMediaFaceList.begin(); iter!= mMediaFaceList.end(); ++iter)
        {
            LLFace* facep = *iter;
            switchTexture(LLRender::DIFFUSE_MAP, facep);
        }
    }
    else //stop playing this media
    {
        U32 ch = LLRender::DIFFUSE_MAP;

        llassert(mNumFaces[ch] <= mFaceList[ch].size());
        for(U32 i = mNumFaces[ch]; i; i--)
        {
            switchTexture(ch, mFaceList[ch][i - 1]); //current face could be removed in this function.
        }
    }
    return;
}

//virtual
F32 LLViewerMediaTexture::getMaxVirtualSize()
{
    if(LLFrameTimer::getFrameCount() == mUpdateVirtualSizeTime)
    {
        return mMaxVirtualSize;
    }
    mUpdateVirtualSizeTime = LLFrameTimer::getFrameCount();

    if(!mMaxVirtualSizeResetCounter)
    {
        addTextureStats(0.f, false);//reset
    }

    if(mIsPlaying) //media is playing
    {
        for (U32 ch = 0; ch < LLRender::NUM_TEXTURE_CHANNELS; ++ch)
        {
            llassert(mNumFaces[ch] <= mFaceList[ch].size());
            for(U32 i = 0; i < mNumFaces[ch]; i++)
            {
                LLFace* facep = mFaceList[ch][i];
            if(facep->getDrawable()->isRecentlyVisible())
            {
                addTextureStats(facep->getVirtualSize());
            }
        }
    }
    }
    else //media is not in playing
    {
        findFaces();

        if(!mMediaFaceList.empty())
        {
            for(std::list< LLFace* >::iterator iter = mMediaFaceList.begin(); iter!= mMediaFaceList.end(); ++iter)
            {
                LLFace* facep = *iter;
                if(facep->getDrawable()->isRecentlyVisible())
                {
                    addTextureStats(facep->getVirtualSize());
                }
            }
        }
    }

    if(mMaxVirtualSizeResetCounter > 0)
    {
        mMaxVirtualSizeResetCounter--;
    }
    reorganizeFaceList();
    reorganizeVolumeList();

    return mMaxVirtualSize;
}
//----------------------------------------------------------------------------------------------
//end of LLViewerMediaTexture
//----------------------------------------------------------------------------------------------

//----------------------------------------------------------------------------------------------
//start of LLTexturePipelineTester
//----------------------------------------------------------------------------------------------
LLTexturePipelineTester::LLTexturePipelineTester() : LLMetricPerformanceTesterWithSession(sTesterName)
{
    addMetric("TotalBytesLoaded");
    addMetric("TotalBytesLoadedFromCache");
    addMetric("TotalBytesLoadedForLargeImage");
    addMetric("TotalBytesLoadedForSculpties");
    addMetric("StartFetchingTime");
    addMetric("TotalGrayTime");
    addMetric("TotalStablizingTime");
    addMetric("StartTimeLoadingSculpties");
    addMetric("EndTimeLoadingSculpties");

    addMetric("Time");
    addMetric("TotalBytesBound");
    addMetric("TotalBytesBoundForLargeImage");
    addMetric("PercentageBytesBound");

    mTotalBytesLoaded = (S32Bytes)0;
    mTotalBytesLoadedFromCache = (S32Bytes)0;
    mTotalBytesLoadedForLargeImage = (S32Bytes)0;
    mTotalBytesLoadedForSculpties = (S32Bytes)0;

    reset();
}

LLTexturePipelineTester::~LLTexturePipelineTester()
{
    LLViewerTextureManager::sTesterp = NULL;
}

void LLTexturePipelineTester::update()
{
    mLastTotalBytesUsed = mTotalBytesUsed;
    mLastTotalBytesUsedForLargeImage = mTotalBytesUsedForLargeImage;
    mTotalBytesUsed = (S32Bytes)0;
    mTotalBytesUsedForLargeImage = (S32Bytes)0;

    if(LLAppViewer::getTextureFetch()->getNumRequests() > 0) //fetching list is not empty
    {
        if(mPause)
        {
            //start a new fetching session
            reset();
            mStartFetchingTime = LLImageGL::sLastFrameTime;
            mPause = false;
        }

        //update total gray time
        if(mUsingDefaultTexture)
        {
            mUsingDefaultTexture = false;
            mTotalGrayTime = LLImageGL::sLastFrameTime - mStartFetchingTime;
        }

        //update the stablizing timer.
        updateStablizingTime();

        outputTestResults();
    }
    else if(!mPause)
    {
        //stop the current fetching session
        mPause = true;
        outputTestResults();
        reset();
    }
}

void LLTexturePipelineTester::reset()
{
    mPause = true;

    mUsingDefaultTexture = false;
    mStartStablizingTime = 0.0f;
    mEndStablizingTime = 0.0f;

    mTotalBytesUsed = (S32Bytes)0;
    mTotalBytesUsedForLargeImage = (S32Bytes)0;
    mLastTotalBytesUsed = (S32Bytes)0;
    mLastTotalBytesUsedForLargeImage = (S32Bytes)0;

    mStartFetchingTime = 0.0f;

    mTotalGrayTime = 0.0f;
    mTotalStablizingTime = 0.0f;

    mStartTimeLoadingSculpties = 1.0f;
    mEndTimeLoadingSculpties = 0.0f;
}

//virtual
void LLTexturePipelineTester::outputTestRecord(LLSD *sd)
{
    std::string currentLabel = getCurrentLabelName();
    (*sd)[currentLabel]["TotalBytesLoaded"]              = (LLSD::Integer)mTotalBytesLoaded.value();
    (*sd)[currentLabel]["TotalBytesLoadedFromCache"]     = (LLSD::Integer)mTotalBytesLoadedFromCache.value();
    (*sd)[currentLabel]["TotalBytesLoadedForLargeImage"] = (LLSD::Integer)mTotalBytesLoadedForLargeImage.value();
    (*sd)[currentLabel]["TotalBytesLoadedForSculpties"]  = (LLSD::Integer)mTotalBytesLoadedForSculpties.value();

    (*sd)[currentLabel]["StartFetchingTime"]             = (LLSD::Real)mStartFetchingTime;
    (*sd)[currentLabel]["TotalGrayTime"]                 = (LLSD::Real)mTotalGrayTime;
    (*sd)[currentLabel]["TotalStablizingTime"]           = (LLSD::Real)mTotalStablizingTime;

    (*sd)[currentLabel]["StartTimeLoadingSculpties"]     = (LLSD::Real)mStartTimeLoadingSculpties;
    (*sd)[currentLabel]["EndTimeLoadingSculpties"]       = (LLSD::Real)mEndTimeLoadingSculpties;

    (*sd)[currentLabel]["Time"]                          = LLImageGL::sLastFrameTime;
    (*sd)[currentLabel]["TotalBytesBound"]               = (LLSD::Integer)mLastTotalBytesUsed.value();
    (*sd)[currentLabel]["TotalBytesBoundForLargeImage"]  = (LLSD::Integer)mLastTotalBytesUsedForLargeImage.value();
    (*sd)[currentLabel]["PercentageBytesBound"]          = (LLSD::Real)(100.f * mLastTotalBytesUsed / mTotalBytesLoaded);
}

void LLTexturePipelineTester::updateTextureBindingStats(const LLViewerTexture* imagep)
{
    U32Bytes mem_size = imagep->getTextureMemory();
    mTotalBytesUsed += mem_size;

    if(MIN_LARGE_IMAGE_AREA <= (U32)(mem_size.value() / (U32)imagep->getComponents()))
    {
        mTotalBytesUsedForLargeImage += mem_size;
    }
}

void LLTexturePipelineTester::updateTextureLoadingStats(const LLViewerFetchedTexture* imagep, const LLImageRaw* raw_imagep, bool from_cache)
{
    U32Bytes data_size = (U32Bytes)raw_imagep->getDataSize();
    mTotalBytesLoaded += data_size;

    if(from_cache)
    {
        mTotalBytesLoadedFromCache += data_size;
    }

    if(MIN_LARGE_IMAGE_AREA <= (U32)(data_size.value() / (U32)raw_imagep->getComponents()))
    {
        mTotalBytesLoadedForLargeImage += data_size;
    }

    if(imagep->forSculpt())
    {
        mTotalBytesLoadedForSculpties += data_size;

        if(mStartTimeLoadingSculpties > mEndTimeLoadingSculpties)
        {
            mStartTimeLoadingSculpties = LLImageGL::sLastFrameTime;
        }
        mEndTimeLoadingSculpties = LLImageGL::sLastFrameTime;
    }
}

void LLTexturePipelineTester::updateGrayTextureBinding()
{
    mUsingDefaultTexture = true;
}

void LLTexturePipelineTester::setStablizingTime()
{
    if(mStartStablizingTime <= mStartFetchingTime)
    {
        mStartStablizingTime = LLImageGL::sLastFrameTime;
    }
    mEndStablizingTime = LLImageGL::sLastFrameTime;
}

void LLTexturePipelineTester::updateStablizingTime()
{
    if(mStartStablizingTime > mStartFetchingTime)
    {
        F32 t = mEndStablizingTime - mStartStablizingTime;

        if(t > F_ALMOST_ZERO && (t - mTotalStablizingTime) < F_ALMOST_ZERO)
        {
            //already stablized
            mTotalStablizingTime = LLImageGL::sLastFrameTime - mStartStablizingTime;

            //cancel the timer
            mStartStablizingTime = 0.f;
            mEndStablizingTime = 0.f;
        }
        else
        {
            mTotalStablizingTime = t;
        }
    }
    mTotalStablizingTime = 0.f;
}

//virtual
void LLTexturePipelineTester::compareTestSessions(llofstream* os)
{
    LLTexturePipelineTester::LLTextureTestSession* base_sessionp = dynamic_cast<LLTexturePipelineTester::LLTextureTestSession*>(mBaseSessionp);
    LLTexturePipelineTester::LLTextureTestSession* current_sessionp = dynamic_cast<LLTexturePipelineTester::LLTextureTestSession*>(mCurrentSessionp);
    if(!base_sessionp || !current_sessionp)
    {
        LL_ERRS() << "type of test session does not match!" << LL_ENDL;
    }

    //compare and output the comparison
    *os << llformat("%s\n", getTesterName().c_str());
    *os << llformat("AggregateResults\n");

    compareTestResults(os, "TotalGrayTime", base_sessionp->mTotalGrayTime, current_sessionp->mTotalGrayTime);
    compareTestResults(os, "TotalStablizingTime", base_sessionp->mTotalStablizingTime, current_sessionp->mTotalStablizingTime);
    compareTestResults(os, "StartTimeLoadingSculpties", base_sessionp->mStartTimeLoadingSculpties, current_sessionp->mStartTimeLoadingSculpties);
    compareTestResults(os, "TotalTimeLoadingSculpties", base_sessionp->mTotalTimeLoadingSculpties, current_sessionp->mTotalTimeLoadingSculpties);

    compareTestResults(os, "TotalBytesLoaded", base_sessionp->mTotalBytesLoaded, current_sessionp->mTotalBytesLoaded);
    compareTestResults(os, "TotalBytesLoadedFromCache", base_sessionp->mTotalBytesLoadedFromCache, current_sessionp->mTotalBytesLoadedFromCache);
    compareTestResults(os, "TotalBytesLoadedForLargeImage", base_sessionp->mTotalBytesLoadedForLargeImage, current_sessionp->mTotalBytesLoadedForLargeImage);
    compareTestResults(os, "TotalBytesLoadedForSculpties", base_sessionp->mTotalBytesLoadedForSculpties, current_sessionp->mTotalBytesLoadedForSculpties);

    *os << llformat("InstantResults\n");
    S32 size = llmin(base_sessionp->mInstantPerformanceListCounter, current_sessionp->mInstantPerformanceListCounter);
    for(S32 i = 0; i < size; i++)
    {
        *os << llformat("Time(B-T)-%.4f-%.4f\n", base_sessionp->mInstantPerformanceList[i].mTime, current_sessionp->mInstantPerformanceList[i].mTime);

        compareTestResults(os, "AverageBytesUsedPerSecond", base_sessionp->mInstantPerformanceList[i].mAverageBytesUsedPerSecond,
            current_sessionp->mInstantPerformanceList[i].mAverageBytesUsedPerSecond);

        compareTestResults(os, "AverageBytesUsedForLargeImagePerSecond", base_sessionp->mInstantPerformanceList[i].mAverageBytesUsedForLargeImagePerSecond,
            current_sessionp->mInstantPerformanceList[i].mAverageBytesUsedForLargeImagePerSecond);

        compareTestResults(os, "AveragePercentageBytesUsedPerSecond", base_sessionp->mInstantPerformanceList[i].mAveragePercentageBytesUsedPerSecond,
            current_sessionp->mInstantPerformanceList[i].mAveragePercentageBytesUsedPerSecond);
    }

    if(size < base_sessionp->mInstantPerformanceListCounter)
    {
        for(S32 i = size; i < base_sessionp->mInstantPerformanceListCounter; i++)
        {
            *os << llformat("Time(B-T)-%.4f- \n", base_sessionp->mInstantPerformanceList[i].mTime);

            *os << llformat(", AverageBytesUsedPerSecond, %d, N/A \n", base_sessionp->mInstantPerformanceList[i].mAverageBytesUsedPerSecond);
            *os << llformat(", AverageBytesUsedForLargeImagePerSecond, %d, N/A \n", base_sessionp->mInstantPerformanceList[i].mAverageBytesUsedForLargeImagePerSecond);
            *os << llformat(", AveragePercentageBytesUsedPerSecond, %.4f, N/A \n", base_sessionp->mInstantPerformanceList[i].mAveragePercentageBytesUsedPerSecond);
        }
    }
    else if(size < current_sessionp->mInstantPerformanceListCounter)
    {
        for(S32 i = size; i < current_sessionp->mInstantPerformanceListCounter; i++)
        {
            *os << llformat("Time(B-T)- -%.4f\n", current_sessionp->mInstantPerformanceList[i].mTime);

            *os << llformat(", AverageBytesUsedPerSecond, N/A, %d\n", current_sessionp->mInstantPerformanceList[i].mAverageBytesUsedPerSecond);
            *os << llformat(", AverageBytesUsedForLargeImagePerSecond, N/A, %d\n", current_sessionp->mInstantPerformanceList[i].mAverageBytesUsedForLargeImagePerSecond);
            *os << llformat(", AveragePercentageBytesUsedPerSecond, N/A, %.4f\n", current_sessionp->mInstantPerformanceList[i].mAveragePercentageBytesUsedPerSecond);
        }
    }
}

//virtual
LLMetricPerformanceTesterWithSession::LLTestSession* LLTexturePipelineTester::loadTestSession(LLSD* log)
{
    LLTexturePipelineTester::LLTextureTestSession* sessionp = new LLTexturePipelineTester::LLTextureTestSession();
    if(!sessionp)
    {
        return NULL;
    }

    F32 total_gray_time = 0.f;
    F32 total_stablizing_time = 0.f;
    F32 total_loading_sculpties_time = 0.f;

    F32 start_fetching_time = -1.f;
    F32 start_fetching_sculpties_time = 0.f;

    F32 last_time = 0.0f;
    S32 frame_count = 0;

    sessionp->mInstantPerformanceListCounter = 0;
    sessionp->mInstantPerformanceList.resize(128);
    sessionp->mInstantPerformanceList[sessionp->mInstantPerformanceListCounter].mAverageBytesUsedPerSecond = 0;
    sessionp->mInstantPerformanceList[sessionp->mInstantPerformanceListCounter].mAverageBytesUsedForLargeImagePerSecond = 0;
    sessionp->mInstantPerformanceList[sessionp->mInstantPerformanceListCounter].mAveragePercentageBytesUsedPerSecond = 0.f;
    sessionp->mInstantPerformanceList[sessionp->mInstantPerformanceListCounter].mTime = 0.f;

    //load a session
    std::string currentLabel = getCurrentLabelName();
    bool in_log = (*log).has(currentLabel);
    while (in_log)
    {
        LLSD::String label = currentLabel;

        if(sessionp->mInstantPerformanceListCounter >= (S32)sessionp->mInstantPerformanceList.size())
        {
            sessionp->mInstantPerformanceList.resize(sessionp->mInstantPerformanceListCounter + 128);
        }

        //time
        F32 start_time = (F32)(*log)[label]["StartFetchingTime"].asReal();
        F32 cur_time   = (F32)(*log)[label]["Time"].asReal();
        if(start_time - start_fetching_time > F_ALMOST_ZERO) //fetching has paused for a while
        {
            sessionp->mTotalGrayTime += total_gray_time;
            sessionp->mTotalStablizingTime += total_stablizing_time;

            sessionp->mStartTimeLoadingSculpties = start_fetching_sculpties_time;
            sessionp->mTotalTimeLoadingSculpties += total_loading_sculpties_time;

            start_fetching_time = start_time;
            total_gray_time = 0.f;
            total_stablizing_time = 0.f;
            total_loading_sculpties_time = 0.f;
        }
        else
        {
            total_gray_time = (F32)(*log)[label]["TotalGrayTime"].asReal();
            total_stablizing_time = (F32)(*log)[label]["TotalStablizingTime"].asReal();

            total_loading_sculpties_time = (F32)(*log)[label]["EndTimeLoadingSculpties"].asReal() - (F32)(*log)[label]["StartTimeLoadingSculpties"].asReal();
            if(start_fetching_sculpties_time < 0.f && total_loading_sculpties_time > 0.f)
            {
                start_fetching_sculpties_time = (F32)(*log)[label]["StartTimeLoadingSculpties"].asReal();
            }
        }

        //total loaded bytes
        sessionp->mTotalBytesLoaded = (*log)[label]["TotalBytesLoaded"].asInteger();
        sessionp->mTotalBytesLoadedFromCache = (*log)[label]["TotalBytesLoadedFromCache"].asInteger();
        sessionp->mTotalBytesLoadedForLargeImage = (*log)[label]["TotalBytesLoadedForLargeImage"].asInteger();
        sessionp->mTotalBytesLoadedForSculpties = (*log)[label]["TotalBytesLoadedForSculpties"].asInteger();

        //instant metrics
        sessionp->mInstantPerformanceList[sessionp->mInstantPerformanceListCounter].mAverageBytesUsedPerSecond +=
            (*log)[label]["TotalBytesBound"].asInteger();
        sessionp->mInstantPerformanceList[sessionp->mInstantPerformanceListCounter].mAverageBytesUsedForLargeImagePerSecond +=
            (*log)[label]["TotalBytesBoundForLargeImage"].asInteger();
        sessionp->mInstantPerformanceList[sessionp->mInstantPerformanceListCounter].mAveragePercentageBytesUsedPerSecond +=
            (F32)(*log)[label]["PercentageBytesBound"].asReal();
        frame_count++;
        if(cur_time - last_time >= 1.0f)
        {
            sessionp->mInstantPerformanceList[sessionp->mInstantPerformanceListCounter].mAverageBytesUsedPerSecond /= frame_count;
            sessionp->mInstantPerformanceList[sessionp->mInstantPerformanceListCounter].mAverageBytesUsedForLargeImagePerSecond /= frame_count;
            sessionp->mInstantPerformanceList[sessionp->mInstantPerformanceListCounter].mAveragePercentageBytesUsedPerSecond /= frame_count;
            sessionp->mInstantPerformanceList[sessionp->mInstantPerformanceListCounter].mTime = last_time;

            frame_count = 0;
            last_time = cur_time;
            sessionp->mInstantPerformanceListCounter++;
            sessionp->mInstantPerformanceList[sessionp->mInstantPerformanceListCounter].mAverageBytesUsedPerSecond = 0;
            sessionp->mInstantPerformanceList[sessionp->mInstantPerformanceListCounter].mAverageBytesUsedForLargeImagePerSecond = 0;
            sessionp->mInstantPerformanceList[sessionp->mInstantPerformanceListCounter].mAveragePercentageBytesUsedPerSecond = 0.f;
            sessionp->mInstantPerformanceList[sessionp->mInstantPerformanceListCounter].mTime = 0.f;
        }
        // Next label
        incrementCurrentCount();
        currentLabel = getCurrentLabelName();
        in_log = (*log).has(currentLabel);
    }

    sessionp->mTotalGrayTime += total_gray_time;
    sessionp->mTotalStablizingTime += total_stablizing_time;

    if(sessionp->mStartTimeLoadingSculpties < 0.f)
    {
        sessionp->mStartTimeLoadingSculpties = start_fetching_sculpties_time;
    }
    sessionp->mTotalTimeLoadingSculpties += total_loading_sculpties_time;

    return sessionp;
}

LLTexturePipelineTester::LLTextureTestSession::LLTextureTestSession()
{
    reset();
}
LLTexturePipelineTester::LLTextureTestSession::~LLTextureTestSession()
{
}
void LLTexturePipelineTester::LLTextureTestSession::reset()
{
    mTotalGrayTime = 0.0f;
    mTotalStablizingTime = 0.0f;

    mStartTimeLoadingSculpties = 0.0f;
    mTotalTimeLoadingSculpties = 0.0f;

    mTotalBytesLoaded = 0;
    mTotalBytesLoadedFromCache = 0;
    mTotalBytesLoadedForLargeImage = 0;
    mTotalBytesLoadedForSculpties = 0;

    mInstantPerformanceListCounter = 0;
}
//----------------------------------------------------------------------------------------------
//end of LLTexturePipelineTester
//----------------------------------------------------------------------------------------------
