/**
 * @file fspipeline.cpp
 * @brief Firestorm's steps in pipeline.cpp's set up and tear down: the fork's cached settings and static
 * members, the render pass block timers, camera motion, supersampling, the fork's target allocations and
 * the release of its targets and modules. Moved from pipeline.cpp (2026-12-11), code unchanged.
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

#include "fsrender/core/fspipeline.h"

#include "fsrender/core/pipeline_internal.h"
#include "fsrender/core/fsrenderlifecycle.h" // render-architecture: registered modules
#include "fsrender/environment/fspuddleripples.h" // Weather: puddle ripples
#include "fsrender/lighting/fssnowpass.h" // Weather: lying snow
#include "fsrender/budget/fsvrampaging.h" // FSVRAMSupersampleGuard
#include "fsrender/gbuffer/fstagdepth.h" // FSNameTagIgnoreAlpha
#include "fsrender/post/fsuicap.h" // FSRenderUICap: fs_release_ui_buffer

// ---- pipeline.cpp: the fork's cached settings and static members ----
bool LLPipeline::RenderShadowPCSS;          // Vulkanstorm ec84e25cfb9: PCSS
F32 LLPipeline::RenderShadowPCSSLightSize;  // Vulkanstorm ec84e25cfb9: PCSS
LLVector3 LLPipeline::sShadowDistanceOrigin;
F32     LLPipeline::sShadowMinCasterSize = 0.f;
bool    LLPipeline::sShelterRender = false; // Weather
S32     LLPipeline::sAvatarOnlyPass = LLPipeline::AVATAR_ONLY_OFF;
// Avatars only snapshot: include options
bool    LLPipeline::sAvatarOnlyAnimesh = true;
bool    LLPipeline::sAvatarOnlySitObjects = false;
bool    LLPipeline::sAvatarOnlyParticles = false;
bool    LLPipeline::sAvatarOnlySelectedObjects = false;
std::set<const LLViewerObject*> LLPipeline::sAvatarOnlySelectedRoots;

// FSPerfProfileLogInterval: the render passes as block timers, for the profile log's
// "Render breakdown" line. Per pass, per pool type and per shadow map only, never per object or draw.
// They count every view these functions render: cube snapshots and HUDs land in the same timers,
// their totals show under the callers' timers (FS Render Reflection Probes, FS Render HUD).
LLTrace::BlockTimerStatHandle FTM_FS_GBUFFER_SETUP("FS GBuffer Setup");
LLTrace::BlockTimerStatHandle FTM_FS_GBUFFER_OCCLUSION("FS GBuffer Occlusion");
LLTrace::BlockTimerStatHandle FTM_FS_GBUFFER_POOL[] =
{
    LLTrace::BlockTimerStatHandle("FS GBuffer Other"),
    LLTrace::BlockTimerStatHandle("FS GBuffer Sky"),
    LLTrace::BlockTimerStatHandle("FS GBuffer Water Exclusion"),
    LLTrace::BlockTimerStatHandle("FS GBuffer WL Sky"),
    LLTrace::BlockTimerStatHandle("FS GBuffer Simple"),
    LLTrace::BlockTimerStatHandle("FS GBuffer Fullbright"),
    LLTrace::BlockTimerStatHandle("FS GBuffer Bump"),
    LLTrace::BlockTimerStatHandle("FS GBuffer Materials"),
    LLTrace::BlockTimerStatHandle("FS GBuffer PBR"),
    LLTrace::BlockTimerStatHandle("FS GBuffer Terrain"),
    LLTrace::BlockTimerStatHandle("FS GBuffer Grass"),
    LLTrace::BlockTimerStatHandle("FS GBuffer PBR Alpha Mask"),
    LLTrace::BlockTimerStatHandle("FS GBuffer Tree"),
    LLTrace::BlockTimerStatHandle("FS GBuffer Alpha Mask"),
    LLTrace::BlockTimerStatHandle("FS GBuffer Fullbright Alpha Mask"),
    LLTrace::BlockTimerStatHandle("FS GBuffer Avatar"),
    LLTrace::BlockTimerStatHandle("FS GBuffer Animesh"),
    LLTrace::BlockTimerStatHandle("FS GBuffer Glow"),
    LLTrace::BlockTimerStatHandle("FS GBuffer Alpha Pre Water"),
    LLTrace::BlockTimerStatHandle("FS GBuffer Void Water"),
    LLTrace::BlockTimerStatHandle("FS GBuffer Water"),
    LLTrace::BlockTimerStatHandle("FS GBuffer Alpha Post Water"),
    LLTrace::BlockTimerStatHandle("FS GBuffer Alpha"),
};
LLTrace::BlockTimerStatHandle FTM_FS_POST_POOL[] =
{
    LLTrace::BlockTimerStatHandle("FS Post Other"),
    LLTrace::BlockTimerStatHandle("FS Post Sky"),
    LLTrace::BlockTimerStatHandle("FS Post Water Exclusion"),
    LLTrace::BlockTimerStatHandle("FS Post WL Sky"),
    LLTrace::BlockTimerStatHandle("FS Post Simple"),
    LLTrace::BlockTimerStatHandle("FS Post Fullbright"),
    LLTrace::BlockTimerStatHandle("FS Post Bump"),
    LLTrace::BlockTimerStatHandle("FS Post Materials"),
    LLTrace::BlockTimerStatHandle("FS Post PBR"),
    LLTrace::BlockTimerStatHandle("FS Post Terrain"),
    LLTrace::BlockTimerStatHandle("FS Post Grass"),
    LLTrace::BlockTimerStatHandle("FS Post PBR Alpha Mask"),
    LLTrace::BlockTimerStatHandle("FS Post Tree"),
    LLTrace::BlockTimerStatHandle("FS Post Alpha Mask"),
    LLTrace::BlockTimerStatHandle("FS Post Fullbright Alpha Mask"),
    LLTrace::BlockTimerStatHandle("FS Post Avatar"),
    LLTrace::BlockTimerStatHandle("FS Post Animesh"),
    LLTrace::BlockTimerStatHandle("FS Post Glow"),
    LLTrace::BlockTimerStatHandle("FS Post Alpha Pre Water"),
    LLTrace::BlockTimerStatHandle("FS Post Void Water"),
    LLTrace::BlockTimerStatHandle("FS Post Water"),
    LLTrace::BlockTimerStatHandle("FS Post Alpha Post Water"),
    LLTrace::BlockTimerStatHandle("FS Post Alpha"),
};
static_assert(LL_ARRAY_SIZE(FTM_FS_GBUFFER_POOL) == LLDrawPool::NUM_POOL_TYPES, "one timer per pool type");
static_assert(LL_ARRAY_SIZE(FTM_FS_POST_POOL) == LLDrawPool::NUM_POOL_TYPES, "one timer per pool type");
LLTrace::BlockTimerStatHandle FTM_FS_POST_HAZE("FS Post Haze and Water Mask");
LLTrace::BlockTimerStatHandle FTM_FS_POST_DEFERRED("FS Render Alpha and Post Pools");
LLTrace::BlockTimerStatHandle FTM_FS_LIGHT_SUN("FS Light Sun Shadow and SSAO");
LLTrace::BlockTimerStatHandle FTM_FS_LIGHT_SOFTEN("FS Light Shadow Blur");
LLTrace::BlockTimerStatHandle FTM_FS_LIGHT_ATMOS("FS Light Atmospherics SSR Indirect");
LLTrace::BlockTimerStatHandle FTM_FS_LIGHT_LOCAL("FS Light Local Lights");
LLTrace::BlockTimerStatHandle FTM_FS_LIGHT_GATHER("FS Light Gather"); // calcNearbyLights
LLTrace::BlockTimerStatHandle FTM_FS_LIGHT_LOCAL_LOOP("FS Light Local Loop"); // the loop over the nearby lights, in it
LLTrace::BlockTimerStatHandle FTM_FS_LIGHT_PROJECTORS("FS Light Projectors");
LLTrace::BlockTimerStatHandle FTM_FS_LIGHT_FULLSCREEN("FS Light Fullscreen Lights");
LLTrace::BlockTimerStatHandle FTM_FS_SHADOW_UNION_CULL("FS Shadow Union Cull");
LLTrace::BlockTimerStatHandle FTM_FS_SHADOW_CASCADE("FS Shadow Sun Cascade");
LLTrace::BlockTimerStatHandle FTM_FS_SHADOW_FLUSH("FS Shadow Deferred Cascades");
LLTrace::BlockTimerStatHandle FTM_FS_SHADOW_PROJECTOR("FS Shadow Projector");
LLTrace::BlockTimerStatHandle FTM_FS_SHADOW_CULL_SORT("FS Shadow Cull and Sort");
LLTrace::BlockTimerStatHandle FTM_FS_SHADOW_OPAQUE("FS Shadow Opaque");
LLTrace::BlockTimerStatHandle FTM_FS_SHADOW_OCCLUSION("FS Shadow Occlusion");
LLTrace::BlockTimerStatHandle FTM_FS_SHADOW_GEOM("FS Shadow Geom");
LLTrace::BlockTimerStatHandle FTM_FS_SHADOW_ALPHA("FS Shadow Alpha");
LLTrace::BlockTimerStatHandle FTM_FS_SHADOW_SHARED_SORT("FS Shadow Shared Sort"); // FSPerfShadowSharedStateSort: once an update
LLTrace::BlockTimerStatHandle FTM_FS_SHADOW_CASCADE_FILTER("FS Shadow Cascade Filter"); // and each cascade's share of it
LLTrace::BlockTimerStatHandle FTM_FS_SHADOW_SHARED_REBUILD("FS Shadow Shared Rebuild"); // the shared sort's mesh and geometry rebuilds
// its parts, for the long frame log
LLTrace::BlockTimerStatHandle FTM_FS_SHADOW_SHARED_MESH_LOD("FS Shadow Shared Mesh and LOD");
LLTrace::BlockTimerStatHandle FTM_FS_SHADOW_SHARED_DRAWABLE_GEOM("FS Shadow Shared Drawable Geom");
LLTrace::BlockTimerStatHandle FTM_FS_SHADOW_SHARED_PRIORITY("FS Shadow Shared Priority Groups");
LLTrace::BlockTimerStatHandle FTM_FS_SHADOW_SHARED_DELAYED_MESH("FS Shadow Shared Delayed Mesh");
LLTrace::BlockTimerStatHandle FTM_FS_MESH_REPO_NOTIFY("FS Mesh Repo Notify");

LLTrace::BlockTimerStatHandle& fs_pool_timer(LLTrace::BlockTimerStatHandle* table, U32 type)
{
    return table[type < LLDrawPool::NUM_POOL_TYPES ? type : 0];
}

// Bumped whenever a light joins mLights, so a throttled calcNearbyLights rescans at once
U32 sLightSetSerial = 0;
bool sFSShadowCameraMoving = false; // FSRenderShadowReduceWhileMoving, see fs_update_shadow_camera_motion
bool sFSShadowCameraWalking = false; // FSRenderMovingShadowReduce, see fs_update_shadow_camera_motion
// FSRenderMovingShadowHold and FSRenderMovingShadowCache: per sun cascade, as last rendered for the main view
bool sFSCascadeHasProj[4] = {};      // the map was drawn with mShadowProjection/mShadowModelview (it had receivers)
F32 sFSCascadeMinCaster[4] = {};     // casters smaller than this were left out of it

// Whether the camera turns or travels fast, and for a quarter second after it settles. Worked out
// once a frame by updateGeom (before the frame renders); the moving shadow option and the group rebuild
// throttle use it.
bool sFSCameraMovingFast = false;

void fs_update_camera_motion()
{
    static LLVector3 last_origin;
    static LLVector3 last_at;
    static bool have_last = false;
    static LLFrameTimer settle_timer;

    const LLViewerCamera* camera = LLViewerCamera::getInstance();
    const F32 dt = llmax(gFrameIntervalSeconds.value(), 0.001f);
    bool moving = false;
    F32 turn_rate = 0.f; // FSRenderLighterWhileMoving
    F32 speed = 0.f;
    if (have_last)
    {
        turn_rate = acosf(llclamp(camera->getAtAxis() * last_at, -1.f, 1.f)) / dt; // radians per second
        speed = dist_vec(camera->getOrigin(), last_origin) / dt;                   // metres per second
        moving = turn_rate > 0.6f || speed > 20.f; // about 35 degrees a second, or flying fast
    }
    last_origin = camera->getOrigin();
    last_at = camera->getAtAxis();
    have_last = true;

    if (moving)
    {
        settle_timer.resetWithExpiry(0.25f);
    }
    sFSCameraMovingFast = moving || !settle_timer.hasExpired();

    // FSRenderLighterWhileMoving: the walking tier below this, and the detail changes it held back caught up
    // once the camera is still
    FSMoving::updateTier(speed, turn_rate, sFSCameraMovingFast, dt);
    FSMoving::catchUpLOD();
}

// ---- LLPipeline::cleanup ----
void fs_pipeline_cleanup()
{
    gFSPointLightBatch.release();
    gFSClusteredLights.release();
    gFSPointLightShadows.release();
    if (FSShelterMap::instanceExists()) FSShelterMap::instance().release(); // Weather
    if (FSSnowMemory::instanceExists()) FSSnowMemory::instance().release(); // Weather: lying snow
    if (FSDeepSnow::instanceExists()) FSDeepSnow::instance().release(); // Weather: deep snow
    if (FSSnowPass::instanceExists()) FSSnowPass::instance().release(); // Weather: lying snow
    if (FSAvatarWeather::instanceExists()) FSAvatarWeather::instance().release(); // Weather: avatars
    FSPrecipitation::release(); // Weather: the drops' quad and the bolts' buffer, before the context goes
    fs_release_snow_textures(); // Weather: lying snow
    gFSSpotLightBatch.release();
    FSAvatarOcclusion::release();
}

// ---- LLPipeline::destroyGL ----
void fs_destroy_gl()
{
    // Their queries, here rather than in releaseGLBuffers, which every shader rebuild runs (it reset dynamic
    // resolution's averages each time)
    FSDynamicResolution::releaseGL();
    FSGPUWorkDiag::releaseGL();
    FSAvatarOcclusion::release(); // its uniform buffer (a new context would get a dead name bound and uploaded to)
    // The batched and clustered lights make their buffers and texture buffers only while the names are 0: kept
    // through a context rebuild, they uploaded to dead names and the lights drew nothing
    gFSPointLightBatch.release();
    gFSSpotLightBatch.release();
    gFSClusteredLights.release();
}

// RenderResolutionMultiplier above 1 supersamples: the scene renders larger and the
// final present's bilinear fetch filters it down (an exact 2x2 box at 2.0). Capped at 2 and at
// the largest texture the GPU can allocate. Returns 1 when no scaling applies.
F32 fs_resolution_multiplier(U32 resX, U32 resY)
{
    F32 mult = LLPipeline::RenderResolutionMultiplier;
    if (mult <= 0.f || mult == 1.f)
    {
        return 1.f;
    }
    if (mult > 1.f)
    {
        mult = llmin(mult, 2.f, FSVRAMPaging::multiplierCap()); // FSVRAMSupersampleGuard: what the video memory budget holds
        const U32 largest = llmax(llmax(resX, resY), 1u);
        mult = llmax(1.f, llmin(mult, (F32)gGLManager.mGLMaxTextureSize / (F32)largest));
    }
    return mult;
}

// ---- LLPipeline::doAllocateScreenBuffer ----
// FSVRAMSupersampleGuard: the supersampling cap for this allocation, and the targets' cost per pixel
FSAfterScreenAllocation::~FSAfterScreenAllocation()
{
    const F32 mult = LLPipeline::RenderResolutionDivisor > 1 ? 1.f : fs_resolution_multiplier(mResX, mResY);
    FSVRAMPaging::afterScreenAllocation(gPipeline.mRT->screen.getWidth(), gPipeline.mRT->screen.getHeight(), llmax(mult, 1.f));
}

// ---- LLPipeline::allocateScreenBufferInternal ----
bool LLPipeline::fsAllocateLightMap(U32 resX, U32 resY, S32 shadow_detail, bool ssao)
{
    // Separate 8 bit light map, only written when the sun/SSAO pass runs
    if (shadow_detail > 0 || ssao)
    {
        if (!mRT->lightMap.allocate(resX, resY, GL_RGBA)) return false;
    }
    else
    {
        mRT->lightMap.release();
    }
    return true;
}

void LLPipeline::fsAllocateShadowBufferFullRes(U32 full_res_x, U32 full_res_y)
{
    // Dynamic resolution; FSVRAMSupersampleGuard: the main view's shadow maps don't scale with the window
    const U32 fs_shadow_before = LLRenderTarget::sBytesAllocated;
    allocateShadowBuffer(full_res_x, full_res_y);
    if (mRT == &mMainRT && !gCubeSnapshot)
    {
        FSVRAMPaging::excludeFromScreen(LLRenderTarget::sBytesAllocated - fs_shadow_before);
    }
}

bool LLPipeline::fsAllocateRlvSphereDepth(U32 resX, U32 resY)
{
    static LLCachedControl<bool> rlv_sphere_opaque_depth(gSavedSettings, "RLVaDebugSphereUseOpaqueDepth", false);
    if (rlv_sphere_opaque_depth())
    {
        if (!mRlvSphereDepth.allocate(resX, resY, 0, true))
        {
            return false;
        }
    }
    else
    {
        mRlvSphereDepth.release();
    }
    return true;
}

void LLPipeline::fsAllocateSceneMap(U32 resX, U32 resY, GLuint screenFormat)
{
    // Cleared once allocated: the frame after a reallocation (a snapshot makes two)
    // reads it for SSR before its end of frame copy fills it, and new memory isn't zeroed on
    // AMD. Half float garbage there (NaN, infinity) went into the reflections of alpha
    // surfaces, which then reflected it back out of the next frame's copy indefinitely.
    // GCP: with a depth mip chain for the Hi-Z pyramid
    //if (mSceneMap.allocate(resX, resY, screenFormat, true))
    if (mSceneMap.allocate(resX, resY, screenFormat, true, LLTexUnit::TT_TEXTURE, LLTexUnit::TMG_AUTO))
    {
        mSceneMap.bindTarget();
        glClearColor(0.f, 0.f, 0.f, 0.f);
        mSceneMap.clear();
        mSceneMap.flush();
    }

    // GCP: the SSR buffer, at RenderScreenSpaceReflectionsResolutionMultiplier
    // times the screen, with a mip chain the filter blurs for rough surfaces
    static LLCachedControl<F32> ssrScale(gSavedSettings, "RenderScreenSpaceReflectionsResolutionMultiplier", 1.0f);
    F32 scale = llclamp((F32)ssrScale, 0.25f, 1.0f);
    U32 ssrW = llmax(1U, (U32)(resX * scale));
    U32 ssrH = llmax(1U, (U32)(resY * scale));
    bool fullRes = (ssrW == resX && ssrH == resY);
    // At full res: no own depth, share from deferred (zero-copy).
    // At reduced res: allocate own depth, blit from deferred before alpha/water passes.
    // A depth shared last time makes allocate() start over, so sharing again is safe.
    mSSRBuffer.allocate(ssrW, ssrH, GL_RGBA16F, !fullRes, LLTexUnit::TT_TEXTURE, LLTexUnit::TMG_AUTO);

    // Temp targets for the Gaussian ping-pong (one per mip level > 0). Made again at every
    // allocation: the care package kept the first ones, of the first screen size.
    U32 ssrMipLevels = mSSRBuffer.isComplete() ? mSSRBuffer.getMipLevels() : 0;
    // Emptied first: LLRenderTarget copies shallowly and releases in its destructor, so a vector growing
    // over live targets would copy them and free their textures and FBOs twice
    mSSRMipTemp.clear();
    mSSRMipTemp.resize(ssrMipLevels > 1 ? ssrMipLevels - 1 : 0);
    for (U32 i = 0; i < mSSRMipTemp.size(); ++i)
    {
        U32 mip = i + 1;
        U32 w = llmax(1U, ssrW >> mip);
        U32 h = llmax(1U, ssrH >> mip);
        if (!mSSRMipTemp[i].allocate(w, h, GL_RGBA16F) || !mSSRMipTemp[i].isComplete())
        {
            // A level failed (out of video memory): no hand-made chain at all, so the buffer's flush makes its mips
            // as before (renderSSR checks the chain's length) instead of the filter writing into a missing target
            LL_WARNS("Pipeline") << "SSR mip filter target " << mip << " failed to allocate; the SSR mips are made the plain way" << LL_ENDL;
            mSSRMipTemp.clear();
            break;
        }
    }

    if (fullRes && mSSRBuffer.isComplete())
    {
        mRT->deferredScreen.shareDepthBuffer(mSSRBuffer);
    }
}

// ---- LLPipeline::allocateShadowBuffer ----
void fs_cap_spot_shadow_width(U32& width)
{
    // Spot shadow maps are square at screen width, 3840x3840 each at 4K. Cap them.
    static LLCachedControl<U32> spot_max_res(gSavedSettings, "RenderSpotShadowMaxResolution", 2048);
    if (spot_max_res > 0)
    {
        width = llmin(width, (U32)spot_max_res);
    }
}

// ---- LLPipeline::releaseGLBuffers ----
// Dust motes: one point per grid cell around the camera (renderDustMotes)
LLPointer<LLVertexBuffer> sFSDustPoints;
S32 sFSDustPointsRadius = -1;

void fs_release_dust_points()
{
    sFSDustPoints = nullptr;
    sFSDustPointsRadius = -1;
}

void fs_release_gl_resources()
{
    LLDrawPoolWater::fsReleaseFoamDepth(); // shoreline foam depth
    FSWaterRipples::release(); // interactive ripples
    FSPuddleRipples::release(); // Weather: puddle ripples, allocated again at the next source
    FSShoreSwells::release(); // shore swells' field
    fs_release_dust_points(); // dust motes
    fs_release_ui_buffer(); // FSRenderUICap
    FSGPUTimers::releaseGL(); // FSRenderGPUTimings: query names die with the context
    gFSPointLightShadows.release(); // FSRenderLocalLightShadows, allocated again when next drawn
    if (FSShelterMap::instanceExists()) FSShelterMap::instance().release(); // Weather, allocated again when next drawn
    if (FSSnowMemory::instanceExists()) FSSnowMemory::instance().release(); // Weather: lying snow, new cells when next drawn
    if (FSDeepSnow::instanceExists()) FSDeepSnow::instance().release(); // Weather: deep snow, allocated again when next drawn
    if (FSSnowPass::instanceExists()) FSSnowPass::instance().release(); // Weather: lying snow, allocated again when next drawn
    if (FSAvatarWeather::instanceExists()) FSAvatarWeather::instance().release(); // Weather: the avatars' block, its buffer name dies with the context
    FSPrecipitation::release(); // Weather
}

void fs_release_gl_modules()
{
    FSVRS::releaseGL(); // Variable rate shading
    FSVBOIT::releaseGL(); // FSRenderAlphaVBOIT
    FSWaterPPR::releaseGL(); // FSRenderWaterPPR
    FSVolumetricFog::releaseGL(); // FSRenderVolumetricFog
    FSAerialPerspective::releaseGL(); // FSRenderAerialPerspectiveLUT
    FSSPD::releaseGL(); // FSPerfSinglePassDownsample
    FSTiledSoften::releaseGL(); // FSPerfTiledSoftenLight
    FSFogInterior::releaseGL(); // FSRenderProbeInteriorMask
}

void LLPipeline::fsReleaseGLStages()
{
    mFSSSRStage.release();
    FSShadowDepthFit::release();
    FSScreenSpaceShadows::release(); // FSRenderScreenSpaceShadows
    FSShadowScreenFilter::release();
    FSTAA::release(); // FSRenderTAA
    FSPhotoShadows::release(); // FSRenderPhotoShadows
    FSRenderLifecycle::releaseGL(); // render-architecture: registered modules
}

// ---- LLPipeline::releaseScreenBuffers ----
void LLPipeline::fsReleaseScreenBuffers()
{
    mRT->lightMap.release();
    mMainRT.fsGTAOHalf.release(); // Half-resolution GTAO
    // GCP: SSR buffer
    mSSRBuffer.release();
    mSSRMipTemp.clear();
    // Bent normals and indirect light
    mMainRT.fsIndirectHalf.release();
    mFSIndirectHistory[0].release();
    mFSIndirectHistory[1].release();
    mFSIndirectHistoryFrame = 0;
    mRlvSphereDepth.release();
    mFSTagDepth.release();
    FSTagDepth::release(); // FSNameTagIgnoreAlpha: the opaque cores of alpha
    FSLowResParticles::releaseTargets(); // FSRenderLowResParticles
}

// ---- LLPipeline::releaseSpotShadowTargets ----
void LLPipeline::fsReleaseSpotShadowState()
{
    fsReleaseSpotColoredTargets(); // they shared these depth buffers
    // the projector throttle must not reuse a released map
    for (SpotShadowState& state : mSpotShadowState)
    {
        state.mValid = false;
    }
    fsSpotCacheForgetAll();
}
