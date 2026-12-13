/**
 * @file pipeline.cpp
 * @brief Rendering pipeline.
 *
 * $LicenseInfo:firstyear=2005&license=viewerlgpl$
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

// <FS:Trish>
// #include "pipeline.h"
//
// // library includes
// #include "llimagepng.h"
// #include "llaudioengine.h" // For debugging.
// #include "llerror.h"
// #include "llviewercontrol.h"
// #include "llfasttimer.h"
// #include "llfontgl.h"
// #include "llfontvertexbuffer.h"
// #include "llnamevalue.h"
// #include "llpointer.h"
// #include "llprimitive.h"
// #include "llvolume.h"
// #include "material_codes.h"
// #include "v3color.h"
// #include "llui.h"
// #include "llglheaders.h"
// #include "llrender.h"
// #include "llstartup.h"
// #include "llwindow.h"   // swapBuffers()
//
// // newview includes
// #include "llagent.h"
// #include "llagentcamera.h"
// #include "llappviewer.h"
// #include "lltexturecache.h"
// #include "lltexturefetch.h"
// #include "llimageworker.h"
// #include "lldrawable.h"
// #include "lldrawpoolalpha.h"
// #include "lldrawpoolavatar.h"
// #include "lldrawpoolbump.h"
// #include "lldrawpooltree.h"
// #include "lldrawpoolwater.h"
// #include "llface.h"
// #include "llfeaturemanager.h"
// #include "llfloatertelehub.h"
// #include "llfloaterreg.h"
// #include "llhudmanager.h"
// #include "llhudnametag.h"
// #include "llhudtext.h"
// #include "lllightconstants.h"
// #include "llmeshrepository.h"
// #include "llpipelinelistener.h"
// #include "llresmgr.h"
// #include "llselectmgr.h"
// #include "llsky.h"
// #include "lltracker.h"
// #include "lltool.h"
// #include "lltoolmgr.h"
// #include "llviewercamera.h"
// #include "llviewermediafocus.h"
// #include "llviewertexturelist.h"
// #include "llviewerobject.h"
// #include "llviewerobjectlist.h"
// #include "llviewerparcelmgr.h"
// #include "llviewerregion.h" // for audio debugging.
// #include "llviewerwindow.h" // For getSpinAxis
// #include "llvoavatarself.h"
// #include "llvocache.h"
// #include "llvosky.h"
// #include "llvowlsky.h"
// #include "llvotree.h"
// #include "llvovolume.h"
// #include "llvosurfacepatch.h"
// #include "llvowater.h"
// #include "llvotree.h"
// #include "llvopartgroup.h"
// #include "llworld.h"
// #include "llcubemap.h"
// #include "llviewershadermgr.h"
// #include "llviewerstats.h"
// #include "llviewerjoystick.h"
// #include "llviewerdisplay.h"
// #include "llspatialpartition.h"
// #include "llmutelist.h"
// #include "lltoolpie.h"
// #include "llnotifications.h"
// #include "llpathinglib.h"
// #include "llfloaterpathfindingconsole.h"
// #include "llfloaterpathfindingcharacters.h"
// #include "llfloatertools.h"
// #include "llfloatersnapshot.h" // <FS:Beq/> for snapshotFrame
// #include "llfloaterflickr.h" // <FS:Beq/> for snapshotFrame
// #include "fsfloaterprimfeed.h" // <FS:Beq/> for snapshotFrame
// #include "llsnapshotlivepreview.h" // <FS:Beq/> for snapshotFrame
// // #include "llpanelface.h"  // <FS:Zi> switchable edit texture/materials panel - include not needed
// #include "llpathfindingpathtool.h"
// #include "llscenemonitor.h"
// #include "llprogressview.h"
// #include "llcleanup.h"
// #include "gltfscenemanager.h"
// // [RLVa:KB] - Checked: RLVa-2.0.0
// #include "llvisualeffect.h"
// #include "rlvactions.h"
// #include "rlvlocks.h"
// // [/RLVa:KB]
//
// #include "llenvironment.h"
//
// #include "llenvironment.h"
// #include "llsettingsvo.h"
//
// #include "SMAAAreaTex.h"
// #include "SMAASearchTex.h"
// #include "llerror.h"
//
// #if LL_CLANG
// #pragma clang diagnostic push
// #pragma clang diagnostic ignored "-Wunused-function"
// #pragma clang diagnostic ignored "-Wunused-variable"
// #elif LL_GNUC
// #pragma GCC diagnostic push
// #pragma GCC diagnostic ignored "-Wunused-function"
// #pragma GCC diagnostic ignored "-Wunused-variable"
// #pragma GCC diagnostic ignored "-Wrestrict"
// #endif
// #ifndef LL_WINDOWS
// #define A_GCC 1
// #endif
// #define A_CPU 1
// #include "app_settings/shaders/class1/deferred/CASF.glsl" // This is also C++
// #if LL_CLANG
// #pragma clang diagnostic pop
// #elif LL_GNUC
// #pragma GCC diagnostic pop
// #endif
//
// extern bool gSnapshot;
#include "fsrender/core/pipeline_internal.h"
#include "fsrender/gbuffer/fstagdepth.h" // <FS:Trish/> FSNameTagIgnoreAlpha
// </FS:Trish>
#include "fsrender/core/fsrenderlifecycle.h" // <FS:Trish/> render-architecture
#include "idvolumetricclouds.h" // <ID:VolumetricClouds/>
#include "idweatherrender.h" // <ID:Weather/>
#include "fsrender/budget/fsvrampaging.h" // <FS:Trish/> FSVRAMSupersampleGuard


bool gShiftFrame = false;

//cached settings
bool LLPipeline::WindLightUseAtmosShaders;
bool LLPipeline::RenderDeferred;
F32 LLPipeline::RenderDeferredSunWash;
U32 LLPipeline::RenderFSAAType;
U32 LLPipeline::RenderResolutionDivisor;
// [SL:KB] - Patch: Settings-RenderResolutionMultiplier | Checked: Catznip-5.4
F32 LLPipeline::RenderResolutionMultiplier;
// [/SL:KB]
bool LLPipeline::RenderUIBuffer;
S32 LLPipeline::RenderShadowDetail;
S32 LLPipeline::RenderShadowSplits;
bool LLPipeline::RenderDeferredSSAO;
F32 LLPipeline::RenderShadowResolutionScale;
bool LLPipeline::RenderDelayCreation;
//bool LLPipeline::RenderAnimateRes; <FS:Beq> FIRE-23122 BUG-225920 Remove broken RenderAnimateRes functionality.
bool LLPipeline::FreezeTime;
S32 LLPipeline::DebugBeaconLineWidth;
F32 LLPipeline::RenderHighlightBrightness;
LLColor4 LLPipeline::RenderHighlightColor;
F32 LLPipeline::RenderHighlightThickness;
bool LLPipeline::RenderSpotLightsInNondeferred;
LLColor4 LLPipeline::PreviewAmbientColor;
LLColor4 LLPipeline::PreviewDiffuse0;
LLColor4 LLPipeline::PreviewSpecular0;
LLColor4 LLPipeline::PreviewDiffuse1;
LLColor4 LLPipeline::PreviewSpecular1;
LLColor4 LLPipeline::PreviewDiffuse2;
LLColor4 LLPipeline::PreviewSpecular2;
LLVector3 LLPipeline::PreviewDirection0;
LLVector3 LLPipeline::PreviewDirection1;
LLVector3 LLPipeline::PreviewDirection2;
F32 LLPipeline::RenderGlowMaxExtractAlpha;
F32 LLPipeline::RenderGlowWarmthAmount;
LLVector3 LLPipeline::RenderGlowLumWeights;
LLVector3 LLPipeline::RenderGlowWarmthWeights;
S32 LLPipeline::RenderGlowResolutionPow;
S32 LLPipeline::RenderGlowIterations;
F32 LLPipeline::RenderGlowWidth;
F32 LLPipeline::RenderGlowStrength;
bool LLPipeline::RenderGlowNoise;
bool LLPipeline::RenderDepthOfField;
bool LLPipeline::RenderDepthOfFieldInEditMode;
// <FS:Beq> FIRE-16728 Add free aim mouse and focus lock
bool LLPipeline::FSFocusPointLocked;
bool LLPipeline::FSFocusPointFollowsPointer;
// </FS:Beq>
F32 LLPipeline::CameraFocusTransitionTime;
F32 LLPipeline::CameraFNumber;
F32 LLPipeline::CameraFocalLength;
F32 LLPipeline::CameraFieldOfView;
F32 LLPipeline::RenderShadowNoise;
F32 LLPipeline::RenderShadowBlurSize;
bool LLPipeline::RenderShadowPCSS;          // <FS:Trish/> Vulkanstorm ec84e25cfb9: PCSS
F32 LLPipeline::RenderShadowPCSSLightSize;  // <FS:Trish/> Vulkanstorm ec84e25cfb9: PCSS
F32 LLPipeline::RenderSSAOScale;
U32 LLPipeline::RenderSSAOMaxScale;
F32 LLPipeline::RenderSSAOFactor;
LLVector3 LLPipeline::RenderSSAOEffect;
F32 LLPipeline::RenderShadowOffsetError;
F32 LLPipeline::RenderShadowBiasError;
F32 LLPipeline::RenderShadowOffset;
F32 LLPipeline::RenderShadowBias;
F32 LLPipeline::RenderSpotShadowOffset;
F32 LLPipeline::RenderSpotShadowBias;
LLDrawable* LLPipeline::RenderSpotLight = nullptr;
F32 LLPipeline::RenderEdgeDepthCutoff;
F32 LLPipeline::RenderEdgeNormCutoff;
LLVector3 LLPipeline::RenderShadowGaussian;
F32 LLPipeline::RenderShadowBlurDistFactor;
bool LLPipeline::RenderDeferredAtmospheric;
F32 LLPipeline::RenderHighlightFadeTime;
F32 LLPipeline::RenderFarClip;
LLVector3 LLPipeline::RenderShadowSplitExponent;
F32 LLPipeline::RenderShadowErrorCutoff;
F32 LLPipeline::RenderShadowFOVCutoff;
bool LLPipeline::CameraOffset;
F32 LLPipeline::CameraMaxCoF;
F32 LLPipeline::CameraDoFResScale;
LLVector3 LLPipeline::RenderVignette;
F32 LLPipeline::RenderAutoHideSurfaceAreaLimit;
bool LLPipeline::RenderScreenSpaceReflections;
S32 LLPipeline::RenderScreenSpaceReflectionIterations;
// <FS:Trish> GCP
//F32 LLPipeline::RenderScreenSpaceReflectionRayStep;
//F32 LLPipeline::RenderScreenSpaceReflectionDistanceBias;
//F32 LLPipeline::RenderScreenSpaceReflectionDepthRejectBias;
//F32 LLPipeline::RenderScreenSpaceReflectionAdaptiveStepMultiplier;
// </FS:Trish>
S32 LLPipeline::RenderScreenSpaceReflectionGlossySamples;
S32 LLPipeline::RenderBufferVisualization;
bool LLPipeline::RenderMirrors;
S32 LLPipeline::RenderHeroProbeUpdateRate;
S32 LLPipeline::RenderHeroProbeConservativeUpdateMultiplier;
bool LLPipeline::RenderAvatarCloth;
LLTrace::EventStatHandle<S64> LLPipeline::sStatBatchSize("renderbatchsize");

// const U32 LLPipeline::MAX_PREVIEW_WIDTH = 512;
constexpr U32 LLPipeline::MAX_PREVIEW_WIDTH = 2048;
constexpr U32 LLPipeline::MAX_PREVIEW_HEIGHT = 2048;

// <FS:Trish>
// const F32 BACKLIGHT_DAY_MAGNITUDE_OBJECT = 0.1f;
// const F32 BACKLIGHT_NIGHT_MAGNITUDE_OBJECT = 0.08f;
// const F32 ALPHA_BLEND_CUTOFF = 0.598f;
// const F32 DEFERRED_LIGHT_FALLOFF = 0.5f;
// const U32 DEFERRED_VB_MASK = LLVertexBuffer::MAP_VERTEX | LLVertexBuffer::MAP_TEXCOORD0 | LLVertexBuffer::MAP_TEXCOORD1;
//
// extern S32 gBoxFrame;
// extern bool gDisplaySwapBuffers;
// extern bool gDebugGL;
// extern bool gCubeSnapshot;
// extern bool gSnapshotNoPost;
// </FS:Trish>


bool    gAvatarBacklight = false;

bool    gDebugPipeline = false;
LLPipeline gPipeline;
const LLMatrix4* gGLLastMatrix = NULL;

LLTrace::BlockTimerStatHandle FTM_RENDER_GEOMETRY("Render Geometry");
LLTrace::BlockTimerStatHandle FTM_RENDER_GRASS("Grass");
LLTrace::BlockTimerStatHandle FTM_RENDER_INVISIBLE("Invisible");
LLTrace::BlockTimerStatHandle FTM_RENDER_SHINY("Shiny");
LLTrace::BlockTimerStatHandle FTM_RENDER_SIMPLE("Simple");
LLTrace::BlockTimerStatHandle FTM_RENDER_TERRAIN("Terrain");
LLTrace::BlockTimerStatHandle FTM_RENDER_TREES("Trees");
LLTrace::BlockTimerStatHandle FTM_RENDER_UI("UI");
LLTrace::BlockTimerStatHandle FTM_RENDER_WATER("Water");
LLTrace::BlockTimerStatHandle FTM_RENDER_WL_SKY("Windlight Sky");
LLTrace::BlockTimerStatHandle FTM_RENDER_ALPHA("Alpha Objects");
LLTrace::BlockTimerStatHandle FTM_RENDER_CHARACTERS("Avatars");
LLTrace::BlockTimerStatHandle FTM_RENDER_BUMP("Bump");
LLTrace::BlockTimerStatHandle FTM_RENDER_MATERIALS("Render Materials");
LLTrace::BlockTimerStatHandle FTM_RENDER_FULLBRIGHT("Fullbright");
LLTrace::BlockTimerStatHandle FTM_RENDER_GLOW("Glow");
LLTrace::BlockTimerStatHandle FTM_GEO_UPDATE("Geo Update");
LLTrace::BlockTimerStatHandle FTM_POOLRENDER("RenderPool");
LLTrace::BlockTimerStatHandle FTM_POOLS("Pools");
LLTrace::BlockTimerStatHandle FTM_DEFERRED_POOLRENDER("RenderPool (Deferred)");
LLTrace::BlockTimerStatHandle FTM_DEFERRED_POOLS("Pools (Deferred)");
LLTrace::BlockTimerStatHandle FTM_POST_DEFERRED_POOLRENDER("RenderPool (Post)");
LLTrace::BlockTimerStatHandle FTM_POST_DEFERRED_POOLS("Pools (Post)");
LLTrace::BlockTimerStatHandle FTM_STATESORT("Sort Draw State");
LLTrace::BlockTimerStatHandle FTM_PIPELINE("Pipeline");
LLTrace::BlockTimerStatHandle FTM_CLIENT_COPY("Client Copy");
LLTrace::BlockTimerStatHandle FTM_RENDER_DEFERRED("Deferred Shading");

LLTrace::BlockTimerStatHandle FTM_RENDER_UI_HUD("HUD");
LLTrace::BlockTimerStatHandle FTM_RENDER_UI_3D("3D");
LLTrace::BlockTimerStatHandle FTM_RENDER_UI_2D("2D");

static LLTrace::BlockTimerStatHandle FTM_STATESORT_DRAWABLE("Sort Drawables");

// <FS:Trish> FSPerfProfileLogInterval: the render passes as block timers, for the profile log's
// "Render breakdown" line. Per pass, per pool type and per shadow map only, never per object or draw.
// They count every view these functions render: cube snapshots and HUDs land in the same timers,
// their totals show under the callers' timers (FS Render Reflection Probes, FS Render HUD).
// static LLStaticHashedString sTint("tint");
// static LLStaticHashedString sAmbiance("ambiance");
// static LLStaticHashedString sAlphaScale("alpha_scale");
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
LLTrace::BlockTimerStatHandle FTM_FS_LIGHT_GATHER("FS Light Gather"); // <FS:Trish/> calcNearbyLights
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
// </FS:Trish>

// <FS:Trish>
LLStaticHashedString sTint("tint");
LLStaticHashedString sAmbiance("ambiance");
LLStaticHashedString sAlphaScale("alpha_scale");
// </FS:Trish>
static LLStaticHashedString sNormMat("norm_mat");
static LLStaticHashedString sOffset("offset");
static LLStaticHashedString sScreenRes("screenRes");
// <FS:Trish>
// static LLStaticHashedString sDelta("delta");
// static LLStaticHashedString sDistFactor("dist_factor");
// static LLStaticHashedString sKern("kern");
// static LLStaticHashedString sKernScale("kern_scale");
// static LLStaticHashedString sSmaaRTMetrics("SMAA_RT_METRICS");
LLStaticHashedString sDelta("delta");
LLStaticHashedString sDistFactor("dist_factor");
LLStaticHashedString sKern("kern");
LLStaticHashedString sKernScale("kern_scale");
LLStaticHashedString sSmaaRTMetrics("SMAA_RT_METRICS");
// </FS:Trish>

//----------------------------------------

// <FS:Trish>
// void drawBox(const LLVector4a& c, const LLVector4a& r);
// void drawBoxOutline(const LLVector3& pos, const LLVector3& size);
// U32 nhpo2(U32 v);
// LLVertexBuffer* ll_create_cube_vb(U32 type_mask);
//
// void display_update_camera();
// </FS:Trish>
void drawBoxOutline(const LLVector3& pos, const LLVector3& size);

//----------------------------------------

S32     LLPipeline::sCompiles = 0;

bool    LLPipeline::sPickAvatar = true;
bool    LLPipeline::sDynamicLOD = true;
bool    LLPipeline::sShowHUDAttachments = true;
bool    LLPipeline::sRenderMOAPBeacons = false;
bool    LLPipeline::sRenderPhysicalBeacons = true;
bool    LLPipeline::sRenderScriptedBeacons = false;
bool    LLPipeline::sRenderScriptedTouchBeacons = true;
bool    LLPipeline::sRenderParticleBeacons = false;
bool    LLPipeline::sRenderSoundBeacons = false;
bool    LLPipeline::sRenderRegionCornerBeacons = false; // <FS:PP> FIRE-33085 Region corner markers
bool    LLPipeline::sRenderBeacons = false;
bool    LLPipeline::sRenderHighlight = true;
LLRender::eTexIndex LLPipeline::sRenderHighlightTextureChannel = LLRender::DIFFUSE_MAP;
bool    LLPipeline::sForceOldBakedUpload = false;
S32     LLPipeline::sUseOcclusion = 0;
bool    LLPipeline::sAutoMaskAlphaDeferred = true;
bool    LLPipeline::sAutoMaskAlphaNonDeferred = false;
bool    LLPipeline::sRenderTransparentWater = true;
bool    LLPipeline::sBakeSunlight = false;
bool    LLPipeline::sNoAlpha = false;
bool    LLPipeline::sUseFarClip = true;
bool    LLPipeline::sShadowRender = false;
LLVector3 LLPipeline::sShadowDistanceOrigin; // <FS:Trish/>
F32     LLPipeline::sShadowMinCasterSize = 0.f; // <FS:Trish/>
bool    LLPipeline::sRenderGlow = false;
bool    LLPipeline::sReflectionRender = false;
bool    LLPipeline::sDistortionRender = false;
bool    LLPipeline::sImpostorRender = false;
bool    LLPipeline::sImpostorRenderAlphaDepthPass = false;
bool    LLPipeline::sShowJellyDollAsImpostor = true;
bool    LLPipeline::sUnderWaterRender = false;
bool    LLPipeline::sTextureBindTest = false;
bool    LLPipeline::sRenderAttachedLights = true;
bool    LLPipeline::sRenderAttachedParticles = true;
bool    LLPipeline::sRenderDeferred = false;
bool    LLPipeline::sReflectionProbesEnabled = false;
S32     LLPipeline::sReflectionProbeLevel = (S32)LLReflectionMap::ProbeLevel::NONE; // <FS:Beq/> [FIRE-35070] Address progressive FPS loss.
S32     LLPipeline::sVisibleLightCount = 0;
bool    LLPipeline::sRenderingHUDs;
S32     LLPipeline::sAvatarOnlyPass = LLPipeline::AVATAR_ONLY_OFF; // <FS:Trish/>
// <FS:Trish> Avatars only snapshot: include options
bool    LLPipeline::sAvatarOnlyAnimesh = true;
bool    LLPipeline::sAvatarOnlySitObjects = false;
bool    LLPipeline::sAvatarOnlyParticles = false;
bool    LLPipeline::sAvatarOnlySelectedObjects = false;
std::set<const LLViewerObject*> LLPipeline::sAvatarOnlySelectedRoots;
// </FS:Trish>
F32     LLPipeline::sDistortionWaterClipPlaneMargin = 1.0125f;
LLVector3 LLPipeline::sLastFocusPoint={};// <FS:Beq/> FIRE-16728 focus point lock & free focus DoF 
bool    LLPipeline::sDoFEnabled = false;

F32 LLPipeline::sVolumeSAFrame = 0.f; // ZK LBG

bool    LLPipeline::sRenderParticles; // <FS:LO> flag to hold correct, user selected, status of particles
// [SL:KB] - Patch: Render-TextureToggle (Catznip-4.0)
bool    LLPipeline::sRenderTextures = true;
// [/SL:KB]

// EventHost API LLPipeline listener.
static LLPipelineListener sPipelineListener;

// <FS:Trish>
// static LLCullResult* sCull = NULL;
LLCullResult* sCull = NULL;
// </FS:Trish>

// <FS:Trish> Bumped whenever a light joins mLights, so a throttled calcNearbyLights rescans at once
U32 sLightSetSerial = 0;
bool sFSShadowCameraMoving = false; // <FS:Trish/> FSRenderShadowReduceWhileMoving, see fs_update_shadow_camera_motion
bool sFSShadowCameraWalking = false; // <FS:Trish/> FSRenderMovingShadowReduce, see fs_update_shadow_camera_motion
// <FS:Trish> FSRenderMovingShadowHold and FSRenderMovingShadowCache: per sun cascade, as last rendered for the main view
bool sFSCascadeHasProj[4] = {};      // the map was drawn with mShadowProjection/mShadowModelview (it had receivers)
F32 sFSCascadeMinCaster[4] = {};     // casters smaller than this were left out of it
// </FS:Trish>

// <FS:Trish> Whether the camera turns or travels fast, and for a quarter second after it settles. Worked out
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
// </FS:Trish>
// </FS:Trish>

void validate_framebuffer_object();

// Add color attachments for deferred rendering
// target -- RenderTarget to add attachments to
// <FS:Trish>
// bool addDeferredAttachments(LLRenderTarget& target, bool for_impostor = false)
bool addDeferredAttachments(LLRenderTarget& target, bool for_impostor)
// </FS:Trish>
{
    U32 orm = GL_RGBA;
    U32 norm = GL_RGBA16;
    U32 emissive = GL_RGB16F;
    // <FS:Beq> FIRE-34483 additional fix
    if (target.getNumTextures() > 1)
    {
        LL_DEBUGS() << "LLPipeline::addDeferredAttachments() - target already has textures - skipping" << LL_ENDL;
        return true;
    }
    // </FS:Beq>
    static LLCachedControl<bool> has_emissive(gSavedSettings, "RenderEnableEmissiveBuffer", false);
    static LLCachedControl<bool> has_hdr(gSavedSettings, "RenderHDREnabled", true);
    bool hdr = has_hdr() && gGLManager.mGLVersion > 4.05f;

    if (!hdr)
    {
        norm = GL_RGB10_A2;
        emissive = GL_RGB;
    }

    // <FS:Trish>
    LLRender::sGBufferNormHDR = hdr;
    // </FS:Trish>

    bool valid = true;
    valid      = valid && target.addColorAttachment(orm);    // frag-data[1] specular OR PBR ORM
    valid      = valid && target.addColorAttachment(norm);
    if (has_emissive)
    {
        valid = valid && target.addColorAttachment(emissive); // frag_data[3] PBR emissive OR material env intensity
    }

    return valid;
}

LLPipeline::LLPipeline() :
    mBackfaceCull(false),
    mMatrixOpCount(0),
    mTextureMatrixOps(0),
    mNumVisibleNodes(0),
    mNumVisibleFaces(0),
    mPoissonOffset(0),

    mInitialized(false),
    mShadersLoaded(false),
    mTransformFeedbackPrimitives(0),
    mRenderDebugFeatureMask(0),
    mRenderDebugMask(0),
    mOldRenderDebugMask(0),
    mMeshDirtyQueryObject(0),
    mGroupQ1Locked(false),
    mResetVertexBuffers(false),
    mLastRebuildPool(NULL),
    mLightMask(0),
    mLightMovingMask(0)
{
    mNoiseMap = 0;
    mTrueNoiseMap = 0;
    // <FS:Trish>
    // mLightFunc = 0;
    // </FS:Trish>

    for(U32 i = 0; i < 8; i++)
    {
        mHWLightColors[i] = LLColor4::black;
    }
}

void LLPipeline::connectRefreshCachedSettingsSafe(const std::string name)
{
    LLPointer<LLControlVariable> cntrl_ptr = gSavedSettings.getControl(name);
    if ( cntrl_ptr.isNull() )
    {
        LL_WARNS() << "Global setting name not found:" << name << LL_ENDL;
    }
    else
    {
        cntrl_ptr->getCommitSignal()->connect(boost::bind(&LLPipeline::refreshCachedSettings));
    }
}

void LLPipeline::init()
{
    refreshCachedSettings();

    mRT = &mMainRT;

    gOctreeMaxCapacity = gSavedSettings.getU32("OctreeMaxNodeCapacity");
    gOctreeMinSize = gSavedSettings.getF32("OctreeMinimumNodeSize");
    sDynamicLOD = gSavedSettings.getBOOL("RenderDynamicLOD");
    sRenderAttachedLights = gSavedSettings.getBOOL("RenderAttachedLights");
    sRenderAttachedParticles = gSavedSettings.getBOOL("RenderAttachedParticles");

    sRenderMOAPBeacons = gSavedSettings.getBOOL("moapbeacon");
    sRenderPhysicalBeacons = gSavedSettings.getBOOL("physicalbeacon");
    sRenderScriptedBeacons = gSavedSettings.getBOOL("scriptsbeacon");
    sRenderScriptedTouchBeacons = gSavedSettings.getBOOL("scripttouchbeacon");
    sRenderParticleBeacons = gSavedSettings.getBOOL("particlesbeacon");
    sRenderSoundBeacons = gSavedSettings.getBOOL("soundsbeacon");
    sRenderRegionCornerBeacons = gSavedSettings.getBOOL("fsregioncornerbeacons"); // <FS:PP> FIRE-33085 Region corner markers
    sRenderBeacons = gSavedSettings.getBOOL("renderbeacons");
    sRenderHighlight = gSavedSettings.getBOOL("renderhighlights");

    mReflectionMapManager.refreshSettings();

    mInitialized = true;

    stop_glerror();

    //create render pass pools
    getPool(LLDrawPool::POOL_WATEREXCLUSION);
    getPool(LLDrawPool::POOL_ALPHA_PRE_WATER);
    getPool(LLDrawPool::POOL_ALPHA_POST_WATER);
    getPool(LLDrawPool::POOL_SIMPLE);
    getPool(LLDrawPool::POOL_ALPHA_MASK);
    getPool(LLDrawPool::POOL_FULLBRIGHT_ALPHA_MASK);
    getPool(LLDrawPool::POOL_GRASS);
    getPool(LLDrawPool::POOL_FULLBRIGHT);
    getPool(LLDrawPool::POOL_BUMP);
    getPool(LLDrawPool::POOL_MATERIALS);
    getPool(LLDrawPool::POOL_GLOW);
    getPool(LLDrawPool::POOL_GLTF_PBR);
    getPool(LLDrawPool::POOL_GLTF_PBR_ALPHA_MASK);

    resetFrameStats();

    if (gSavedSettings.getBOOL("DisableAllRenderFeatures"))
    {
        clearAllRenderDebugFeatures();
    }
    else
    {
        setAllRenderDebugFeatures(); // By default, all debugging features on
    }
    clearAllRenderDebugDisplays(); // All debug displays off

    sRenderParticles = true; // <FS:LO> flag to hold correct, user selected, status of particles

    if (gSavedSettings.getBOOL("DisableAllRenderTypes"))
    {
        clearAllRenderTypes();
    }
    else if (gNonInteractive)
    {
        clearAllRenderTypes();
    }
    else
    {
        setAllRenderTypes(); // By default, all rendering types start enabled
    }

    // make sure RenderPerformanceTest persists (hackity hack hack)
    // disables non-object rendering (UI, sky, water, etc)
    if (gSavedSettings.getBOOL("RenderPerformanceTest"))
    {
        gSavedSettings.setBOOL("RenderPerformanceTest", false);
        gSavedSettings.setBOOL("RenderPerformanceTest", true);
    }

    mOldRenderDebugMask = mRenderDebugMask;

    mBackfaceCull = true;

    // Enable features
    LLViewerShaderMgr::instance()->setShaders();

    //for (U32 i = 0; i < 2; ++i)
    for (U32 i = 0; i < FS_MAX_SPOT_SHADOWS; ++i) // <FS:Trish/>
    {
        mSpotLightFade[i] = 1.f;
    }

    if (mCubeVB.isNull())
    {
        mCubeVB = ll_create_cube_vb(LLVertexBuffer::MAP_VERTEX);
    }

    // <FS:Ansariel> Reset VB during TP
    //mDeferredVB = new LLVertexBuffer(DEFERRED_VB_MASK);
    //mDeferredVB->allocateBuffer(8, 0);
    initDeferredVB();
    // </FS:Ansariel>

    {
        mScreenTriangleVB = new LLVertexBuffer(LLVertexBuffer::MAP_VERTEX);
        mScreenTriangleVB->allocateBuffer(3, 0);
        LLStrider<LLVector3> vert;
        mScreenTriangleVB->getVertexStrider(vert);

        vert[0].set(-1, 1, 0);
        vert[1].set(-1, -3, 0);
        vert[2].set(3, 1, 0);

        mScreenTriangleVB->unmapBuffer();
    }

    //
    // Update all settings to trigger a cached settings refresh
    //
    connectRefreshCachedSettingsSafe("RenderAutoMaskAlphaDeferred");
    connectRefreshCachedSettingsSafe("RenderAutoMaskAlphaNonDeferred");
    connectRefreshCachedSettingsSafe("RenderUseFarClip");
    connectRefreshCachedSettingsSafe("RenderAvatarMaxNonImpostors");
    connectRefreshCachedSettingsSafe("UseOcclusion");
    // DEPRECATED -- connectRefreshCachedSettingsSafe("WindLightUseAtmosShaders");
    // DEPRECATED -- connectRefreshCachedSettingsSafe("RenderDeferred");
    connectRefreshCachedSettingsSafe("RenderDeferredSunWash");
    connectRefreshCachedSettingsSafe("RenderFSAAType");
    connectRefreshCachedSettingsSafe("RenderResolutionDivisor");
// [SL:KB] - Patch: Settings-RenderResolutionMultiplier | Checked: Catznip-5.4
    connectRefreshCachedSettingsSafe("RenderResolutionMultiplier");
// [/SL:KB]
    connectRefreshCachedSettingsSafe("RenderUIBuffer");
    connectRefreshCachedSettingsSafe("RenderShadowDetail");
    connectRefreshCachedSettingsSafe("RenderShadowSplits");
    connectRefreshCachedSettingsSafe("RenderDeferredSSAO");
    connectRefreshCachedSettingsSafe("RenderShadowResolutionScale");
    connectRefreshCachedSettingsSafe("RenderDelayCreation");
//  connectRefreshCachedSettingsSafe("RenderAnimateRes"); <FS:Beq> FIRE-23122 BUG-225920 Remove broken RenderAnimateRes functionality.
    connectRefreshCachedSettingsSafe("FreezeTime");
    connectRefreshCachedSettingsSafe("DebugBeaconLineWidth");
    connectRefreshCachedSettingsSafe("RenderHighlightBrightness");
    connectRefreshCachedSettingsSafe("RenderHighlightColor");
    connectRefreshCachedSettingsSafe("RenderHighlightThickness");
    connectRefreshCachedSettingsSafe("RenderSpotLightsInNondeferred");
    connectRefreshCachedSettingsSafe("PreviewAmbientColor");
    connectRefreshCachedSettingsSafe("PreviewDiffuse0");
    connectRefreshCachedSettingsSafe("PreviewSpecular0");
    connectRefreshCachedSettingsSafe("PreviewDiffuse1");
    connectRefreshCachedSettingsSafe("PreviewSpecular1");
    connectRefreshCachedSettingsSafe("PreviewDiffuse2");
    connectRefreshCachedSettingsSafe("PreviewSpecular2");
    connectRefreshCachedSettingsSafe("PreviewDirection0");
    connectRefreshCachedSettingsSafe("PreviewDirection1");
    connectRefreshCachedSettingsSafe("PreviewDirection2");
    connectRefreshCachedSettingsSafe("RenderGlowMaxExtractAlpha");
    connectRefreshCachedSettingsSafe("RenderGlowWarmthAmount");
    connectRefreshCachedSettingsSafe("RenderGlowLumWeights");
    connectRefreshCachedSettingsSafe("RenderGlowWarmthWeights");
    connectRefreshCachedSettingsSafe("RenderGlowResolutionPow");
    connectRefreshCachedSettingsSafe("RenderGlowIterations");
    connectRefreshCachedSettingsSafe("RenderGlowWidth");
    connectRefreshCachedSettingsSafe("RenderGlowStrength");
    connectRefreshCachedSettingsSafe("RenderGlowNoise");
    connectRefreshCachedSettingsSafe("RenderDepthOfField");
    connectRefreshCachedSettingsSafe("RenderDepthOfFieldInEditMode");
    connectRefreshCachedSettingsSafe("CameraFocusTransitionTime");
    connectRefreshCachedSettingsSafe("CameraFNumber");
    connectRefreshCachedSettingsSafe("CameraFocalLength");
    connectRefreshCachedSettingsSafe("CameraFieldOfView");
    connectRefreshCachedSettingsSafe("RenderShadowNoise");
    connectRefreshCachedSettingsSafe("RenderShadowBlurSize");
    connectRefreshCachedSettingsSafe("RenderShadowPCSS");          // <FS:Trish/> Vulkanstorm ec84e25cfb9: PCSS
    connectRefreshCachedSettingsSafe("RenderShadowPCSSLightSize"); // <FS:Trish/> Vulkanstorm ec84e25cfb9: PCSS
    connectRefreshCachedSettingsSafe("RenderSSAOScale");
    connectRefreshCachedSettingsSafe("RenderSSAOMaxScale");
    connectRefreshCachedSettingsSafe("RenderSSAOFactor");
    connectRefreshCachedSettingsSafe("RenderSSAOEffect");
    connectRefreshCachedSettingsSafe("RenderShadowOffsetError");
    connectRefreshCachedSettingsSafe("RenderShadowBiasError");
    connectRefreshCachedSettingsSafe("RenderShadowOffset");
    connectRefreshCachedSettingsSafe("RenderShadowBias");
    connectRefreshCachedSettingsSafe("RenderSpotShadowOffset");
    connectRefreshCachedSettingsSafe("RenderSpotShadowBias");
    connectRefreshCachedSettingsSafe("RenderEdgeDepthCutoff");
    connectRefreshCachedSettingsSafe("RenderEdgeNormCutoff");
    connectRefreshCachedSettingsSafe("RenderShadowGaussian");
    connectRefreshCachedSettingsSafe("RenderShadowBlurDistFactor");
    connectRefreshCachedSettingsSafe("RenderDeferredAtmospheric");
    connectRefreshCachedSettingsSafe("RenderHighlightFadeTime");
    connectRefreshCachedSettingsSafe("RenderFarClip");
    connectRefreshCachedSettingsSafe("RenderShadowSplitExponent");
    connectRefreshCachedSettingsSafe("RenderShadowErrorCutoff");
    connectRefreshCachedSettingsSafe("RenderShadowFOVCutoff");
    connectRefreshCachedSettingsSafe("CameraOffset");
    connectRefreshCachedSettingsSafe("CameraMaxCoF");
    connectRefreshCachedSettingsSafe("CameraDoFResScale");
    connectRefreshCachedSettingsSafe("RenderAutoHideSurfaceAreaLimit");
    connectRefreshCachedSettingsSafe("RenderScreenSpaceReflections");
    connectRefreshCachedSettingsSafe("RenderScreenSpaceReflectionIterations");
    // <FS:Trish> GCP
    //connectRefreshCachedSettingsSafe("RenderScreenSpaceReflectionRayStep");
    //connectRefreshCachedSettingsSafe("RenderScreenSpaceReflectionDistanceBias");
    //connectRefreshCachedSettingsSafe("RenderScreenSpaceReflectionDepthRejectBias");
    //connectRefreshCachedSettingsSafe("RenderScreenSpaceReflectionAdaptiveStepMultiplier");
    // </FS:Trish>
    connectRefreshCachedSettingsSafe("RenderScreenSpaceReflectionGlossySamples");
    connectRefreshCachedSettingsSafe("RenderBufferVisualization");
    connectRefreshCachedSettingsSafe("RenderMirrors");
    connectRefreshCachedSettingsSafe("RenderHeroProbeUpdateRate");
    connectRefreshCachedSettingsSafe("RenderHeroProbeConservativeUpdateMultiplier");
    connectRefreshCachedSettingsSafe("RenderAvatarCloth");
    connectRefreshCachedSettingsSafe("FSRenderVignette");   // <FS:CR> Import Vignette from Exodus
    // <FS:Ansariel> Make change to RenderAttachedLights & RenderAttachedParticles instant
    connectRefreshCachedSettingsSafe("RenderAttachedLights");
    connectRefreshCachedSettingsSafe("RenderAttachedParticles");
    // </FS:Ansariel>
    // <FS:Beq> FIRE-16728 Add free aim mouse and focus lock
    connectRefreshCachedSettingsSafe("FSFocusPointFollowsPointer");
    connectRefreshCachedSettingsSafe("FSFocusPointLocked");
    // </FS:Beq>
    // <FS:PP> FIRE-33085 Region corner markers
    connectRefreshCachedSettingsSafe("fsregioncornerbeacons");
    // </FS:PP>
    // <FS:PP> FIRE-36767 Sync beacon settings when changed via debug settings
    connectRefreshCachedSettingsSafe("physicalbeacon");
    connectRefreshCachedSettingsSafe("scriptsbeacon");
    connectRefreshCachedSettingsSafe("scripttouchbeacon");
    connectRefreshCachedSettingsSafe("soundsbeacon");
    connectRefreshCachedSettingsSafe("particlesbeacon");
    connectRefreshCachedSettingsSafe("moapbeacon");
    connectRefreshCachedSettingsSafe("renderbeacons");
    connectRefreshCachedSettingsSafe("renderhighlights");
    // </FS:PP>

    LLPointer<LLControlVariable> cntrl_ptr = gSavedSettings.getControl("CollectFontVertexBuffers");
    if (cntrl_ptr.notNull())
    {
        cntrl_ptr->getCommitSignal()->connect([](LLControlVariable* control, const LLSD& value, const LLSD& previous)
        {
            bool enable_buffers = control->getValue().asBoolean();
            LLFontVertexBuffer::enableBufferCollection(enable_buffers);
            LLFontWidthBuffer::enableBufferCollection(enable_buffers);
        });
    }

    cntrl_ptr = gSavedSettings.getControl("CollectUIImageVertexBuffers");
    if (cntrl_ptr.notNull())
    {
        cntrl_ptr->getCommitSignal()->connect([](LLControlVariable* control, const LLSD& value, const LLSD& previous)
        {
            bool enable_buffers = control->getValue().asBoolean();
            LLUIImage::enableDisplayListsCollection(enable_buffers);
        });
    }
}

LLPipeline::~LLPipeline()
{
}

void LLPipeline::cleanup()
{
    assertInitialized();

    FSParallelCull::shutdown(); // <FS:Trish/> FSPerfParallelShadowCull workers
    fs_end_avatar_only_session(false); // <FS:Trish/> avatars only snapshot preview: let go of the drawables it kept

    mGroupQ1.clear() ;

    for(pool_set_t::iterator iter = mPools.begin();
        iter != mPools.end(); )
    {
        pool_set_t::iterator curiter = iter++;
        LLDrawPool* poolp = *curiter;
        if (poolp->isFacePool())
        {
            LLFacePool* face_pool = (LLFacePool*) poolp;
            if (face_pool->mReferences.empty())
            {
                mPools.erase(curiter);
                removeFromQuickLookup( poolp );
                delete poolp;
            }
        }
        else
        {
            mPools.erase(curiter);
            removeFromQuickLookup( poolp );
            delete poolp;
        }
    }

    if (!mTerrainPools.empty())
    {
        LL_WARNS() << "Terrain Pools not cleaned up" << LL_ENDL;
    }
    if (!mTreePools.empty())
    {
        LL_WARNS() << "Tree Pools not cleaned up" << LL_ENDL;
    }

    delete mAlphaPoolPreWater;
    mAlphaPoolPreWater = nullptr;
    delete mAlphaPoolPostWater;
    mAlphaPoolPostWater = nullptr;
    delete mSkyPool;
    mSkyPool = NULL;
    delete mTerrainPool;
    mTerrainPool = NULL;
    delete mWaterPool;
    mWaterPool = NULL;
    delete mSimplePool;
    mSimplePool = NULL;
    delete mFullbrightPool;
    mFullbrightPool = NULL;
    delete mGlowPool;
    mGlowPool = NULL;
    delete mBumpPool;
    mBumpPool = NULL;
    // don't delete wl sky pool it was handled above in the for loop
    //delete mWLSkyPool;
    mWLSkyPool = NULL;
    delete mWaterExclusionPool;
    mWaterExclusionPool = nullptr;

    releaseGLBuffers();

    mFaceSelectImagep = NULL;

    mMovedList.clear();
    mMovedBridge.clear();
    mShiftList.clear();
    fsSpotCacheForgetAll(); // <FS:Trish/> FSPerfSpotShadowCache holds textures

    mInitialized = false;

    mDeferredVB = NULL;
    mScreenTriangleVB = nullptr;

    mCubeVB = NULL;
    gFSPointLightBatch.release(); // <FS:Trish/>
    gFSClusteredLights.release(); // <FS:Trish/>
    gFSPointLightShadows.release(); // <FS:Trish/>
    gFSSpotLightBatch.release(); // <FS:Trish/>
    FSAvatarOcclusion::release(); // <FS:Trish/>

    mReflectionMapManager.cleanup();
    mHeroProbeManager.cleanup();
}

//============================================================================

void LLPipeline::destroyGL()
{
    stop_glerror();
    unloadShaders();
    mHighlightFaces.clear();
    FSLODFade::clear(); // <FS:Trish/> FSRenderFadeLOD: the old shapes it keeps hold vertex buffers

    resetDrawOrders();

    releaseGLBuffers();
    // <FS:Trish> Their queries, here rather than in releaseGLBuffers, which every shader rebuild runs (it reset dynamic
    // resolution's averages each time)
    FSDynamicResolution::releaseGL();
    FSGPUWorkDiag::releaseGL();
    FSAvatarOcclusion::release(); // its uniform buffer (a new context would get a dead name bound and uploaded to)
    // The batched and clustered lights make their buffers and texture buffers only while the names are 0: kept
    // through a context rebuild, they uploaded to dead names and the lights drew nothing
    gFSPointLightBatch.release();
    gFSSpotLightBatch.release();
    gFSClusteredLights.release();
    // </FS:Trish>

    if (mMeshDirtyQueryObject)
    {
        glDeleteQueries(1, &mMeshDirtyQueryObject);
        mMeshDirtyQueryObject = 0;
    }
}

void LLPipeline::requestResizeScreenTexture()
{
    gResizeScreenTexture = true;
}

void LLPipeline::requestResizeShadowTexture()
{
    gResizeShadowTexture = true;
}

void LLPipeline::resizeShadowTexture()
{
    releaseSunShadowTargets();
    releaseSpotShadowTargets();
    // <FS:Trish> Dynamic resolution keeps the shadow maps at the full resolution size
    //allocateShadowBuffer(mRT->screen.getWidth(), mRT->screen.getHeight()); // <FS:Beq> revert and correct previous shadowres fix that leads to FPS drop (FIRE-3200)
    U32 shadow_res_x = mRT->screen.getWidth();
    U32 shadow_res_y = mRT->screen.getHeight();
    if (mRT == &mMainRT)
    {
        FSDynamicResolution::shadowBaseSize(shadow_res_x, shadow_res_y);
    }
    allocateShadowBuffer(shadow_res_x, shadow_res_y); // <FS:Beq> revert and correct previous shadowres fix that leads to FPS drop (FIRE-3200)
    // </FS:Trish>
    gResizeShadowTexture = false;
}

// <FS:Trish> RenderResolutionMultiplier above 1 supersamples: the scene renders larger and the
// final present's bilinear fetch filters it down (an exact 2x2 box at 2.0). Capped at 2 and at
// the largest texture the GPU can allocate. Returns 1 when no scaling applies.
static F32 fs_resolution_multiplier(U32 resX, U32 resY)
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
// </FS:Trish>

void LLPipeline::resizeScreenTexture()
{
    if (gPipeline.shadersLoaded())
    {
        GLuint resX = gViewerWindow->getWorldViewWidthRaw();
        GLuint resY = gViewerWindow->getWorldViewHeightRaw();

// [SL:KB] - Patch: Settings-RenderResolutionMultiplier | Checked: Catznip-5.4
        GLuint scaledResX = resX;
        GLuint scaledResY = resY;
        if ( (RenderResolutionDivisor > 1) && (RenderResolutionDivisor < resX) && (RenderResolutionDivisor < resY) )
        {
            scaledResX /= RenderResolutionDivisor;
            scaledResY /= RenderResolutionDivisor;
        }
        // <FS:Trish> Allow supersampling
        //else if (RenderResolutionMultiplier > 0.f && RenderResolutionMultiplier < 1.f)
        //{
        //    scaledResX = (GLuint)(scaledResX * RenderResolutionMultiplier);
        //    scaledResY = (GLuint)(scaledResY * RenderResolutionMultiplier);
        //}
        else if (F32 mult = fs_resolution_multiplier(resX, resY); mult != 1.f)
        {
            scaledResX = (GLuint)(scaledResX * mult);
            scaledResY = (GLuint)(scaledResY * mult);
        }
        // </FS:Trish>
// [/SL:KB]

//      if (gResizeScreenTexture || (resX != mRT->screen.getWidth()) || (resY != mRT->screen.getHeight()))
// [SL:KB] - Patch: Settings-RenderResolutionMultiplier | Checked: Catznip-5.4
        if (gResizeScreenTexture || (scaledResX != mRT->screen.getWidth()) || (scaledResY != mRT->screen.getHeight()))
// [/SL:KB]
        {
            releaseScreenBuffers();
            releaseSunShadowTargets();
            releaseSpotShadowTargets();
            allocateScreenBuffer(resX,resY);
            gResizeScreenTexture = false;
        }
    }
}

bool LLPipeline::allocateScreenBuffer(U32 resX, U32 resY)
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_DISPLAY;
    eFBOStatus ret = doAllocateScreenBuffer(resX, resY);

    return ret == FBO_SUCCESS_FULLRES;
}


LLPipeline::eFBOStatus LLPipeline::doAllocateScreenBuffer(U32 resX, U32 resY)
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_DISPLAY;
    // try to allocate screen buffers at requested resolution and samples
    // - on failure, shrink number of samples and try again
    // - if not multisampled, shrink resolution and try again (favor X resolution over Y)
    // Make sure to call "releaseScreenBuffers" after each failure to cleanup the partially loaded state

    // refresh cached settings here to protect against inconsistent event handling order
    refreshCachedSettings();

    // <FS:Trish> FSVRAMSupersampleGuard: the supersampling cap for this allocation, and the targets' cost per pixel
    FSVRAMPaging::beforeScreenAllocation(resX, resY, RenderResolutionDivisor > 1 ? 1.f : RenderResolutionMultiplier);
    struct AfterAllocation
    {
        U32 mResX, mResY;
        ~AfterAllocation()
        {
            const F32 mult = LLPipeline::RenderResolutionDivisor > 1 ? 1.f : fs_resolution_multiplier(mResX, mResY);
            FSVRAMPaging::afterScreenAllocation(gPipeline.mRT->screen.getWidth(), gPipeline.mRT->screen.getHeight(), llmax(mult, 1.f));
        }
    } after_allocation{ resX, resY };
    // </FS:Trish>

    eFBOStatus ret = FBO_SUCCESS_FULLRES;
    if (!allocateScreenBufferInternal(resX, resY))
    {
        //failed to allocate at requested specification, return false
        ret = FBO_FAILURE;

        releaseScreenBuffers();

        //reduce resolution
        while (resY > 0 && resX > 0)
        {
            resY /= 2;
            if (allocateScreenBufferInternal(resX, resY))
            {
                return FBO_SUCCESS_LOWRES;
            }
            releaseScreenBuffers();

            resX /= 2;
            if (allocateScreenBufferInternal(resX, resY))
            {
                return FBO_SUCCESS_LOWRES;
            }
            releaseScreenBuffers();
        }

        LL_WARNS() << "Unable to allocate screen buffer at any resolution!" << LL_ENDL;
    }

    return ret;
}

bool LLPipeline::allocateScreenBufferInternal(U32 resX, U32 resY)
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_DISPLAY;
    bool has_hdr = gSavedSettings.getBOOL("RenderHDREnabled");
    bool hdr = gGLManager.mGLVersion > 4.05f && has_hdr;

    if (mRT == &mMainRT)
    { // hacky -- allocate auxillary buffer
        LL_PROFILE_ZONE_NAMED_CATEGORY_DISPLAY("check reflection map setup"); // <FS:Beq/> improve Tracy scoping 
        const U32 fs_fixed_before = LLRenderTarget::sBytesAllocated; // <FS:Trish/> FSVRAMSupersampleGuard

        gCubeSnapshot = true;

        if (sReflectionProbesEnabled)
        {
            mReflectionMapManager.initReflectionMaps();
        }

        mRT = &mAuxillaryRT;
        U32 res = mReflectionMapManager.mProbeResolution * 4;  //multiply by 4 because probes will be 16x super sampled
        allocateScreenBufferInternal(res, res);

        if (RenderMirrors)
        {
            mHeroProbeManager.initReflectionMaps();
            res = mHeroProbeManager.mProbeResolution;  // We also scale the hero probe RT to the probe res since we don't super sample it.
            mRT = &mHeroProbeRT;
            allocateScreenBufferInternal(res, res);
        }

        mRT = &mMainRT;
        gCubeSnapshot = false;
        FSVRAMPaging::excludeFromScreen(LLRenderTarget::sBytesAllocated - fs_fixed_before); // <FS:Trish/> probe and mirror targets don't scale with the window
    }

    // remember these dimensions
    mRT->width = resX;
    mRT->height = resY;

    U32 res_mod = RenderResolutionDivisor;

    //<FS:TS> FIRE-7066: RenderResolutionDivisor broken if higher than
    //      smallest screen dimension
    if (res_mod >= resX)
    {
        res_mod = resX - 1;
    }
    if (res_mod >= resY)
    {
        res_mod = resY - 1;
    }
    //</FS:TS> FIRE-7066

    if (res_mod > 1 && res_mod < resX && res_mod < resY)
    {
        resX /= res_mod;
        resY /= res_mod;
    }
// [SL:KB] - Patch: Settings-RenderResolutionMultiplier | Checked: Catznip-5.4
    // <FS:Trish> Allow supersampling
    //else if (RenderResolutionMultiplier > 0.f && RenderResolutionMultiplier < 1.f)
    //{
    //    resX = (GLuint)(resX * RenderResolutionMultiplier);
    //    resY = (GLuint)(resY * RenderResolutionMultiplier);
    //}
    // Reflection probe and mirror targets have fixed sizes of their own, never supersample those
    else if (F32 mult = fs_resolution_multiplier(resX, resY); mult < 1.f || (mult > 1.f && mRT == &mMainRT))
    {
        resX = (GLuint)(resX * mult);
        resY = (GLuint)(resY * mult);
    }
    // </FS:Trish>
// [/SL:KB]

    // <FS:Trish> Dynamic resolution scales the main view only. The shadow maps and the UI
    // buffer keep the size before it.
    const U32 full_res_x = resX;
    const U32 full_res_y = resY;
    if (mRT == &mMainRT && !gCubeSnapshot)
    {
        FSDynamicResolution::scaleMainTarget(resX, resY);
    }
    // </FS:Trish>

    S32 shadow_detail = RenderShadowDetail;
    bool ssao = RenderDeferredSSAO;

    //allocate deferred rendering color buffers
    if (!mRT->deferredScreen.allocate(resX, resY, GL_RGBA, true)) return false;
    if (!addDeferredAttachments(mRT->deferredScreen)) return false;

    GLuint screenFormat = hdr ? GL_RGBA16F : GL_RGBA;

    if (!mRT->screen.allocate(resX, resY, GL_RGBA16F)) return false;

    mRT->deferredScreen.shareDepthBuffer(mRT->screen);
    // <FS:Trish> WBOIT target held the main depth buffer just replaced
    if (mRT == &mMainRT)
    {
        releaseWBOITTarget();
    }
    // </FS:Trish>

    // <FS:Beq> restore setSphere
    // if (hdr || shadow_detail > 0 || ssao || RenderDepthOfField))
    if (hdr || shadow_detail > 0 || ssao || RenderDepthOfField || RlvActions::hasPostProcess())
    // </FS:Beq>
    { //only need mRT->deferredLight for shadows OR ssao OR dof OR fxaa
        if (!mRT->deferredLight.allocate(resX, resY, screenFormat)) return false;
    }
    else
    {
        mRT->deferredLight.release();
    }

    // <FS:Trish> Separate 8 bit light map, only written when the sun/SSAO pass runs
    if (shadow_detail > 0 || ssao)
    {
        if (!mRT->lightMap.allocate(resX, resY, GL_RGBA)) return false;
    }
    else
    {
        mRT->lightMap.release();
    }
    // </FS:Trish>

    //allocateShadowBuffer(resX, resY);
    // <FS:Trish> Dynamic resolution; FSVRAMSupersampleGuard: the main view's shadow maps don't scale with the window
    //allocateShadowBuffer(full_res_x, full_res_y);
    {
        const U32 fs_shadow_before = LLRenderTarget::sBytesAllocated;
        allocateShadowBuffer(full_res_x, full_res_y);
        if (mRT == &mMainRT && !gCubeSnapshot)
        {
            FSVRAMPaging::excludeFromScreen(LLRenderTarget::sBytesAllocated - fs_shadow_before);
        }
    }
    // </FS:Trish>

    if (!gCubeSnapshot) // hack to not re-allocate various targets for cube snapshots
    {
        LL_PROFILE_ZONE_NAMED_CATEGORY_DISPLAY("non-cube allocations"); // <FS:Beq/> improve Tracy scoping 
        U32 post_color_fmt = gSavedSettings.getBOOL("RenderHighPrecisionPostProcess") ? GL_RGBA16F : GL_RGBA;

        if (RenderUIBuffer)
        {
            LL_PROFILE_ZONE_NAMED_CATEGORY_DISPLAY("UIBuffer"); // <FS:Beq/> improve Tracy scoping 
            //if (!mUIScreen.allocate(resX, resY, GL_RGBA))
            if (!mUIScreen.allocate(full_res_x, full_res_y, GL_RGBA)) // <FS:Trish/> Dynamic resolution: the UI stays at full size
            {
                return false;
            }
        }

        if (RenderFSAAType > 0)
        {
            LL_PROFILE_ZONE_NAMED_CATEGORY_DISPLAY("FSAABuffer"); // <FS:Beq/> improve Tracy scoping 
            // <FS:Trish> With SMAA this only holds edges and the blend buffer holds weights, 8 bit unorm like reference SMAA
            //if (!mFXAAMap.allocate(resX, resY, post_color_fmt)) return false;
            //if (RenderFSAAType == 2)
            //{
            //    LL_PROFILE_ZONE_NAMED_CATEGORY_DISPLAY("SMAABuffer"); // <FS:Beq/> improve Tracy scoping
            //    if (!mSMAABlendBuffer.allocate(resX, resY, post_color_fmt, false)) return false;
            //}
            if (!mFXAAMap.allocate(resX, resY, RenderFSAAType == 2 ? GL_RGBA : post_color_fmt)) return false;
            if (RenderFSAAType == 2)
            {
                LL_PROFILE_ZONE_NAMED_CATEGORY_DISPLAY("SMAABuffer"); // <FS:Beq/> improve Tracy scoping
                if (!mSMAABlendBuffer.allocate(resX, resY, GL_RGBA, false)) return false;
            }
            // </FS:Trish>
        }
        else
        {
            mFXAAMap.release();
            mSMAABlendBuffer.release();
        }

        // <FS:Trish>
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
        // </FS:Trish>

        //water reflection texture (always needed as scratch space whether or not transparent water is enabled)
        mWaterDis.allocate(resX, resY, screenFormat, true);

        if(RenderScreenSpaceReflections)
        {
            LL_PROFILE_ZONE_NAMED_CATEGORY_DISPLAY("SSRBuffer"); // <FS:Beq/> improve Tracy scoping
            // <FS:Trish> Cleared once allocated: the frame after a reallocation (a snapshot makes two)
            // reads it for SSR before its end of frame copy fills it, and new memory isn't zeroed on
            // AMD. Half float garbage there (NaN, infinity) went into the reflections of alpha
            // surfaces, which then reflected it back out of the next frame's copy indefinitely.
            //mSceneMap.allocate(resX, resY, screenFormat, true);
            // <FS:Trish> GCP: with a depth mip chain for the Hi-Z pyramid
            //if (mSceneMap.allocate(resX, resY, screenFormat, true))
            if (mSceneMap.allocate(resX, resY, screenFormat, true, LLTexUnit::TT_TEXTURE, LLTexUnit::TMG_AUTO))
            // </FS:Trish>
            {
                mSceneMap.bindTarget();
                glClearColor(0.f, 0.f, 0.f, 0.f);
                mSceneMap.clear();
                mSceneMap.flush();
            }
            // </FS:Trish>

            // <FS:Trish> GCP: the SSR buffer, at RenderScreenSpaceReflectionsResolutionMultiplier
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
            mSSRMipTemp.resize(ssrMipLevels > 1 ? ssrMipLevels - 1 : 0);
            for (U32 i = 0; i < mSSRMipTemp.size(); ++i)
            {
                U32 mip = i + 1;
                U32 w = llmax(1U, ssrW >> mip);
                U32 h = llmax(1U, ssrH >> mip);
                mSSRMipTemp[i].allocate(w, h, GL_RGBA16F);
            }

            if (fullRes && mSSRBuffer.isComplete())
            {
                mRT->deferredScreen.shareDepthBuffer(mSSRBuffer);
            }
            // </FS:Trish>
        }
        else
        {
            mSceneMap.release();
            mFSSSRStage.release(); // <FS:Trish/>
            // <FS:Trish> GCP
            mSSRBuffer.release();
            mSSRMipTemp.clear();
            // </FS:Trish>
        }

        {LL_PROFILE_ZONE_NAMED_CATEGORY_DISPLAY("mPostMapBuffer"); // <FS:Beq/> improve Tracy scoping 
        mPostPingMap.allocate(resX, resY, post_color_fmt);
        mPostPongMap.allocate(resX, resY, post_color_fmt);
        } // <FS:Beq/> improve Tracy scoping 
        // The water exclusion mask needs its own depth buffer so we can take care of the problem of multiple water planes.
        // Should we ever make water not just a plane, it also aids with that as well as the water planes will be rendered into the mask.
        // Why do we do this? Because it saves us some janky logic in the exclusion shader when we generate the mask.
        // Regardless, this should always only be an R8 texture unless we choose to start having multiple kinds of exclusion that 8 bits can't handle.
        // - Geenz 2025-02-06
        bool success = mWaterExclusionMask.allocate(resX, resY, GL_R8, true);

        assert(success);

        // used to scale down textures
        // See LLViwerTextureList::updateImagesCreateTextures and LLImageGL::scaleDown
        {LL_PROFILE_ZONE_NAMED_CATEGORY_DISPLAY("DownResBuffer");// <FS:Beq/> create an independent preview screen target
        mDownResMap.allocate(1024, 1024, GL_RGBA);
        }// <FS:Beq/> create an independent preview screen target

        // <FS:Beq> create an independent preview screen target
        {LL_PROFILE_ZONE_NAMED_CATEGORY_DISPLAY("PreviewScreenBuffer");
        mPreviewScreen.allocate(MAX_PREVIEW_WIDTH, MAX_PREVIEW_HEIGHT, GL_RGBA, true); 
        } // </FS:Beq>
        {LL_PROFILE_ZONE_NAMED_CATEGORY_DISPLAY("BakeMapBuffer");// <FS:Beq/> create an independent preview screen target
        mBakeMap.allocate(LLAvatarAppearanceDefines::SCRATCH_TEX_WIDTH, LLAvatarAppearanceDefines::SCRATCH_TEX_HEIGHT, GL_RGBA);
        }// <FS:Beq/> create an independent preview screen target
    }
    // <FS:Trish> Reflection probe pack gets water scratch targets at its own size
    else if (mRT == &mAuxillaryRT)
    {
        if (!mRT->waterDis.allocate(resX, resY, screenFormat, true)) return false;
        if (!mRT->waterExclusion.allocate(resX, resY, GL_R8, true)) return false;
    }
    // </FS:Trish>
    //HACK make screenbuffer allocations start failing after 30 seconds
    if (gSavedSettings.getBOOL("SimulateFBOFailure"))
    {
        return false;
    }

    gGL.getTexUnit(0)->disable();

    stop_glerror();

    return true;
}

// must be even to avoid a stripe in the horizontal shadow blur
inline U32 BlurHappySize(U32 x, F32 scale) { return U32( x * scale + 16.0f) & ~0xF; }

bool LLPipeline::allocateShadowBuffer(U32 resX, U32 resY)
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_DISPLAY;
    FSReverseZ::StandardScope fs_standard_depth; // <FS:Trish/> FSRenderReverseZ: the shadow maps keep 24 bit standard depth
    S32 shadow_detail = RenderShadowDetail;

    // <FS:Trish> Fresh maps hold nothing the throttles or the caster cache can reuse
    if (!gCubeSnapshot)
    {
        fsInvalidateShadowReuse();
    }
    // </FS:Trish>

    F32 scale = gCubeSnapshot ? 1.0f : llmax(0.f, RenderShadowResolutionScale); // Don't scale probe shadow maps
    // <FS:Trish> FSRenderShadowSquareMaps: a snapped cascade covers a square of ground, and its detail is set by
    // the map's shorter side; the longer one only added texels. Probe shadows keep the usual fit and maps.
    //U32 sun_shadow_map_width = BlurHappySize(resX, scale);
    //U32 sun_shadow_map_height = BlurHappySize(resY, scale);
    static LLCachedControl<bool> texel_snap(gSavedSettings, "FSRenderShadowTexelSnap", false);
    static LLCachedControl<bool> square_maps(gSavedSettings, "FSRenderShadowSquareMaps", true);
    const bool fs_square = !gCubeSnapshot && texel_snap && square_maps;
    const U32 sun_res_x = fs_square ? llmin(resX, resY) : resX;
    const U32 sun_res_y = fs_square ? llmin(resX, resY) : resY;
    U32 sun_shadow_map_width = BlurHappySize(sun_res_x, scale);
    U32 sun_shadow_map_height = BlurHappySize(sun_res_y, scale);
    // </FS:Trish>

    if (shadow_detail > 0)
    { //allocate 4 sun shadow maps
        // <FS:Trish> The two far cascades can use fewer texels, they cover far more ground per texel anyway
        static LLCachedControl<F32> far_cascade_resolution(gSavedSettings, "FSRenderShadowFarCascadeResolution", 1.f);
        const F32 far_scale = gCubeSnapshot ? 1.f : llclamp((F32)far_cascade_resolution, 0.25f, 1.f);
        // </FS:Trish>
        for (U32 i = 0; i < 4; i++)
        // <FS:Trish>
        {
        // </FS:Trish>
            // <FS:Trish>
            //if (!mRT->shadow[i].allocate(sun_shadow_map_width, sun_shadow_map_height, 0, true))
            const U32 width = i >= 2 ? BlurHappySize(sun_res_x, scale * far_scale) : sun_shadow_map_width;
            const U32 height = i >= 2 ? BlurHappySize(sun_res_y, scale * far_scale) : sun_shadow_map_height;
            if (!mRT->shadow[i].allocate(llmax(width, 16U), llmax(height, 16U), 0, true))
            // </FS:Trish>
            {
                return false;
            }
        }
    }
    else
    {
        for (U32 i = 0; i < 4; i++)
        {
            releaseSunShadowTarget(i);
        }
    }

    if (!gCubeSnapshot) // hack to not allocate spot shadow maps during ReflectionMapManager init
    {
        U32 width = (U32)(resX * scale);
        // <FS:Trish> Spot shadow maps are square at screen width, 3840x3840 each at 4K. Cap them.
        static LLCachedControl<U32> spot_max_res(gSavedSettings, "RenderSpotShadowMaxResolution", 2048);
        if (spot_max_res > 0)
        {
            width = llmin(width, (U32)spot_max_res);
        }
        // </FS:Trish>
        U32 height = width;

        if (shadow_detail > 1)
        { //allocate two spot shadow maps
            U32 spot_shadow_map_width = width;
            U32 spot_shadow_map_height = height;
            for (U32 i = 0; i < 2; i++)
            {
                if (!mSpotShadow[i].allocate(spot_shadow_map_width, spot_shadow_map_height, 0, true))
                {
                    return false;
                }
            }
        }
        else
        {
            releaseSpotShadowTargets();
        }
    }


    // set up shadow map filtering and compare modes
    if (shadow_detail > 0)
    {
        for (U32 i = 0; i < 4; i++)
        {
            LLRenderTarget* shadow_target = getSunShadowTarget(i);
            if (shadow_target)
            {
                gGL.getTexUnit(0)->bind(getSunShadowTarget(i), true);
                gGL.getTexUnit(0)->setTextureFilteringOption(LLTexUnit::TFO_ANISOTROPIC);
                gGL.getTexUnit(0)->setTextureAddressMode(LLTexUnit::TAM_CLAMP);

                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_COMPARE_MODE, GL_COMPARE_REF_TO_TEXTURE);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_COMPARE_FUNC, GL_LEQUAL);
            }
        }
    }

    if (shadow_detail > 1 && !gCubeSnapshot)
    {
        for (U32 i = 0; i < 2; i++)
        {
            LLRenderTarget* shadow_target = getSpotShadowTarget(i);
            if (shadow_target)
            {
                gGL.getTexUnit(0)->bind(shadow_target, true);
                gGL.getTexUnit(0)->setTextureFilteringOption(LLTexUnit::TFO_ANISOTROPIC);
                gGL.getTexUnit(0)->setTextureAddressMode(LLTexUnit::TAM_CLAMP);

                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_COMPARE_MODE, GL_COMPARE_REF_TO_TEXTURE);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_COMPARE_FUNC, GL_LEQUAL);
            }
        }
    }

    return true;
}

//static
void LLPipeline::updateRenderTransparentWater()
{
    sRenderTransparentWater = gSavedSettings.getBOOL("RenderTransparentWater");
}

// static
void LLPipeline::refreshCachedSettings()
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_DISPLAY;
    LLPipeline::sAutoMaskAlphaDeferred = gSavedSettings.getBOOL("RenderAutoMaskAlphaDeferred");
    LLPipeline::sAutoMaskAlphaNonDeferred = gSavedSettings.getBOOL("RenderAutoMaskAlphaNonDeferred");
    LLPipeline::sUseFarClip = gSavedSettings.getBOOL("RenderUseFarClip");
    LLPipeline::sShowJellyDollAsImpostor = gSavedSettings.getBOOL("RenderJellyDollsAsImpostors");
    LLVOAvatar::sMaxNonImpostors = gSavedSettings.getU32("RenderAvatarMaxNonImpostors");
    LLVOAvatar::updateImpostorRendering(LLVOAvatar::sMaxNonImpostors);
    // <FS:Ansariel> Make change to RenderAttachedLights & RenderAttachedParticles instant
    LLPipeline::sRenderAttachedLights = gSavedSettings.getBOOL("RenderAttachedLights");
    LLPipeline::sRenderAttachedParticles = gSavedSettings.getBOOL("RenderAttachedParticles");
    // </FS:Ansariel>
    // <FS:PP> FIRE-33085 Region corner markers
    LLPipeline::sRenderRegionCornerBeacons = gSavedSettings.getBOOL("fsregioncornerbeacons");
    // </FS:PP>
    // <FS:PP> FIRE-36767 Sync beacon settings when changed via debug settings
    LLPipeline::sRenderPhysicalBeacons = gSavedSettings.getBOOL("physicalbeacon");
    LLPipeline::sRenderScriptedBeacons = gSavedSettings.getBOOL("scriptsbeacon");
    LLPipeline::sRenderScriptedTouchBeacons = gSavedSettings.getBOOL("scripttouchbeacon");
    LLPipeline::sRenderSoundBeacons = gSavedSettings.getBOOL("soundsbeacon");
    LLPipeline::sRenderParticleBeacons = gSavedSettings.getBOOL("particlesbeacon");
    LLPipeline::sRenderMOAPBeacons = gSavedSettings.getBOOL("moapbeacon");
    LLPipeline::sRenderBeacons = gSavedSettings.getBOOL("renderbeacons");
    LLPipeline::sRenderHighlight = gSavedSettings.getBOOL("renderhighlights");
    // </FS:PP>

    LLPipeline::sUseOcclusion =
            (!gUseWireframe
            && LLFeatureManager::getInstance()->isFeatureAvailable("UseOcclusion")
            && gSavedSettings.getBOOL("UseOcclusion")) ? 2 : 0;

    WindLightUseAtmosShaders = true; // DEPRECATED -- gSavedSettings.getBOOL("WindLightUseAtmosShaders");
    RenderDeferred = true; // DEPRECATED -- gSavedSettings.getBOOL("RenderDeferred");
    RenderDeferredSunWash = gSavedSettings.getF32("RenderDeferredSunWash");
    RenderFSAAType = gSavedSettings.getU32("RenderFSAAType");
    RenderResolutionDivisor = gSavedSettings.getU32("RenderResolutionDivisor");
// [SL:KB] - Patch: Settings-RenderResolutionMultiplier | Checked: Catznip-5.4
    RenderResolutionMultiplier = gSavedSettings.getF32("RenderResolutionMultiplier");
// [/SL:KB]
    RenderUIBuffer = gSavedSettings.getBOOL("RenderUIBuffer");
    RenderShadowDetail = gSavedSettings.getS32("RenderShadowDetail");
    RenderShadowSplits = gSavedSettings.getS32("RenderShadowSplits");
    RenderDeferredSSAO = gSavedSettings.getBOOL("RenderDeferredSSAO");
    RenderShadowResolutionScale = gSavedSettings.getF32("RenderShadowResolutionScale");
    RenderDelayCreation = gSavedSettings.getBOOL("RenderDelayCreation");
//  RenderAnimateRes = gSavedSettings.getBOOL("RenderAnimateRes"); <FS:Beq> FIRE-23122 BUG-225920 Remove broken RenderAnimateRes functionality.
    FreezeTime = gSavedSettings.getBOOL("FreezeTime");
    DebugBeaconLineWidth = gSavedSettings.getS32("DebugBeaconLineWidth");
    RenderHighlightBrightness = gSavedSettings.getF32("RenderHighlightBrightness");
    RenderHighlightColor = gSavedSettings.getColor4("RenderHighlightColor");
    RenderHighlightThickness = gSavedSettings.getF32("RenderHighlightThickness");
    RenderSpotLightsInNondeferred = gSavedSettings.getBOOL("RenderSpotLightsInNondeferred");
    PreviewAmbientColor = gSavedSettings.getColor4("PreviewAmbientColor");
    PreviewDiffuse0 = gSavedSettings.getColor4("PreviewDiffuse0");
    PreviewSpecular0 = gSavedSettings.getColor4("PreviewSpecular0");
    PreviewDiffuse1 = gSavedSettings.getColor4("PreviewDiffuse1");
    PreviewSpecular1 = gSavedSettings.getColor4("PreviewSpecular1");
    PreviewDiffuse2 = gSavedSettings.getColor4("PreviewDiffuse2");
    PreviewSpecular2 = gSavedSettings.getColor4("PreviewSpecular2");
    PreviewDirection0 = gSavedSettings.getVector3("PreviewDirection0");
    PreviewDirection1 = gSavedSettings.getVector3("PreviewDirection1");
    PreviewDirection2 = gSavedSettings.getVector3("PreviewDirection2");
    RenderGlowMaxExtractAlpha = gSavedSettings.getF32("RenderGlowMaxExtractAlpha");
    RenderGlowWarmthAmount = gSavedSettings.getF32("RenderGlowWarmthAmount");
    RenderGlowLumWeights = gSavedSettings.getVector3("RenderGlowLumWeights");
    RenderGlowWarmthWeights = gSavedSettings.getVector3("RenderGlowWarmthWeights");
    RenderGlowResolutionPow = gSavedSettings.getS32("RenderGlowResolutionPow");
    RenderGlowIterations = gSavedSettings.getS32("RenderGlowIterations");
    RenderGlowWidth = gSavedSettings.getF32("RenderGlowWidth");
    RenderGlowStrength = gSavedSettings.getF32("RenderGlowStrength");
    RenderGlowNoise = gSavedSettings.getBOOL("RenderGlowNoise");
    RenderDepthOfField = gSavedSettings.getBOOL("RenderDepthOfField");
    RenderDepthOfFieldInEditMode = gSavedSettings.getBOOL("RenderDepthOfFieldInEditMode");
    // <FS:Beq> FIRE-16728 Add free aim mouse and focus lock
    FSFocusPointLocked = gSavedSettings.getBOOL("FSFocusPointLocked");
    FSFocusPointFollowsPointer = gSavedSettings.getBOOL("FSFocusPointFollowsPointer");
    // </FS:Beq>
    CameraFocusTransitionTime = gSavedSettings.getF32("CameraFocusTransitionTime");
    CameraFNumber = gSavedSettings.getF32("CameraFNumber");
    CameraFocalLength = gSavedSettings.getF32("CameraFocalLength");
    CameraFieldOfView = gSavedSettings.getF32("CameraFieldOfView");
    RenderShadowNoise = gSavedSettings.getF32("RenderShadowNoise");
    RenderShadowBlurSize = gSavedSettings.getF32("RenderShadowBlurSize");
    RenderShadowPCSS = gSavedSettings.getBOOL("RenderShadowPCSS");                    // <FS:Trish/> Vulkanstorm ec84e25cfb9: PCSS
    RenderShadowPCSSLightSize = gSavedSettings.getF32("RenderShadowPCSSLightSize");  // <FS:Trish/> Vulkanstorm ec84e25cfb9: PCSS
    RenderSSAOScale = gSavedSettings.getF32("RenderSSAOScale");
    RenderSSAOMaxScale = gSavedSettings.getU32("RenderSSAOMaxScale");
    RenderSSAOFactor = gSavedSettings.getF32("RenderSSAOFactor");
    RenderSSAOEffect = gSavedSettings.getVector3("RenderSSAOEffect");
    RenderShadowOffsetError = gSavedSettings.getF32("RenderShadowOffsetError");
    RenderShadowBiasError = gSavedSettings.getF32("RenderShadowBiasError");
    RenderShadowOffset = gSavedSettings.getF32("RenderShadowOffset");
    RenderShadowBias = gSavedSettings.getF32("RenderShadowBias");
    RenderSpotShadowOffset = gSavedSettings.getF32("RenderSpotShadowOffset");
    RenderSpotShadowBias = gSavedSettings.getF32("RenderSpotShadowBias");
    RenderEdgeDepthCutoff = gSavedSettings.getF32("RenderEdgeDepthCutoff");
    RenderEdgeNormCutoff = gSavedSettings.getF32("RenderEdgeNormCutoff");
    RenderShadowGaussian = gSavedSettings.getVector3("RenderShadowGaussian");
    RenderShadowBlurDistFactor = gSavedSettings.getF32("RenderShadowBlurDistFactor");
    RenderDeferredAtmospheric = gSavedSettings.getBOOL("RenderDeferredAtmospheric");
    RenderHighlightFadeTime = gSavedSettings.getF32("RenderHighlightFadeTime");
    RenderFarClip = gSavedSettings.getF32("RenderFarClip");
    RenderShadowSplitExponent = gSavedSettings.getVector3("RenderShadowSplitExponent");
    RenderShadowErrorCutoff = gSavedSettings.getF32("RenderShadowErrorCutoff");
    RenderShadowFOVCutoff = gSavedSettings.getF32("RenderShadowFOVCutoff");
    CameraOffset = gSavedSettings.getBOOL("CameraOffset");
    CameraMaxCoF = gSavedSettings.getF32("CameraMaxCoF");
    CameraDoFResScale = gSavedSettings.getF32("CameraDoFResScale");
    RenderVignette = gSavedSettings.getVector3("FSRenderVignette"); // <FS:Beq/> redo the vignette

    RenderAutoHideSurfaceAreaLimit = gSavedSettings.getF32("RenderAutoHideSurfaceAreaLimit");
    RenderScreenSpaceReflections = gSavedSettings.getBOOL("RenderScreenSpaceReflections");
    RenderScreenSpaceReflectionIterations = gSavedSettings.getS32("RenderScreenSpaceReflectionIterations");
    // <FS:Trish> GCP
    //RenderScreenSpaceReflectionRayStep = gSavedSettings.getF32("RenderScreenSpaceReflectionRayStep");
    //RenderScreenSpaceReflectionDistanceBias = gSavedSettings.getF32("RenderScreenSpaceReflectionDistanceBias");
    //RenderScreenSpaceReflectionDepthRejectBias = gSavedSettings.getF32("RenderScreenSpaceReflectionDepthRejectBias");
    //RenderScreenSpaceReflectionAdaptiveStepMultiplier = gSavedSettings.getF32("RenderScreenSpaceReflectionAdaptiveStepMultiplier");
    // RenderScreenSpaceReflectionGlossySamples = gSavedSettings.getS32("RenderScreenSpaceReflectionGlossySamples");
    // </FS:Trish>
    // <FS:Trish>
    RenderScreenSpaceReflectionGlossySamples = llclamp(gSavedSettings.getS32("RenderScreenSpaceReflectionGlossySamples"), 1, 128);
    // </FS:Trish>
    RenderBufferVisualization = gSavedSettings.getS32("RenderBufferVisualization");
    RenderMirrors = gSavedSettings.getBOOL("RenderMirrors");
    RenderHeroProbeUpdateRate = gSavedSettings.getS32("RenderHeroProbeUpdateRate");
    RenderHeroProbeConservativeUpdateMultiplier = gSavedSettings.getS32("RenderHeroProbeConservativeUpdateMultiplier");
    RenderAvatarCloth = gSavedSettings.getBOOL("RenderAvatarCloth");

    sReflectionProbesEnabled = LLFeatureManager::getInstance()->isFeatureAvailable("RenderReflectionsEnabled") && gSavedSettings.getBOOL("RenderReflectionsEnabled");
    // <FS:Beq> [FIRE-35070] Instead of using the above we'll add a new static level variable to save some lookups. Making the above "work" with ProbeLevel will break everything.
    sReflectionProbeLevel = gSavedSettings.getS32("RenderReflectionProbeLevel");
    // <FS:Beq/>
    RenderSpotLight = nullptr;

    if (gNonInteractive)
    {
        LLVOAvatar::sMaxNonImpostors = 1;
        LLVOAvatar::updateImpostorRendering(LLVOAvatar::sMaxNonImpostors);
    }

    bool enable_buffers = gSavedSettings.getBOOL("CollectFontVertexBuffers");
    LLFontVertexBuffer::enableBufferCollection(enable_buffers);
    LLFontWidthBuffer::enableBufferCollection(enable_buffers);
    enable_buffers = gSavedSettings.getBOOL("CollectUIImageVertexBuffers");
    LLUIImage::enableDisplayListsCollection(enable_buffers);
}

void fs_release_ui_buffer(); // <FS:Trish/> llviewerdisplay.cpp, FSRenderUICap

// <FS:Trish> Dust motes: one point per grid cell around the camera (renderDustMotes)
LLPointer<LLVertexBuffer> sFSDustPoints;
S32 sFSDustPointsRadius = -1;

void fs_release_dust_points()
{
    sFSDustPoints = nullptr;
    sFSDustPointsRadius = -1;
}
// </FS:Trish>

void LLPipeline::releaseGLBuffers()
{
    assertInitialized();

    LLDrawPoolWater::fsReleaseFoamDepth(); // <FS:Trish/> shoreline foam depth
    FSWaterRipples::release(); // <FS:Trish/> interactive ripples
    FSShoreSwells::release(); // <FS:Trish/> shore swells' field
    fs_release_dust_points(); // <FS:Trish/> dust motes
    fs_release_ui_buffer(); // <FS:Trish/> FSRenderUICap
    FSGPUTimers::releaseGL(); // <FS:Trish/> FSRenderGPUTimings: query names die with the context
    gFSPointLightShadows.release(); // <FS:Trish/> FSRenderLocalLightShadows, allocated again when next drawn

    if (mNoiseMap)
    {
        LLImageGL::deleteTextures(1, &mNoiseMap);
        mNoiseMap = 0;
    }

    if (mTrueNoiseMap)
    {
        LLImageGL::deleteTextures(1, &mTrueNoiseMap);
        mTrueNoiseMap = 0;
    }

    if (mSMAAAreaMap)
    {
        LLImageGL::deleteTextures(1, &mSMAAAreaMap);
        mSMAAAreaMap = 0;
    }

    if (mSMAASearchMap)
    {
        LLImageGL::deleteTextures(1, &mSMAASearchMap);
        mSMAASearchMap = 0;
    }

    releaseLUTBuffers();
    FSVRS::releaseGL(); // <FS:Trish/> Variable rate shading
    FSVBOIT::releaseGL(); // <FS:Trish/> FSRenderAlphaVBOIT
    FSWaterPPR::releaseGL(); // <FS:Trish/> FSRenderWaterPPR
    FSVolumetricFog::releaseGL(); // <FS:Trish/> FSRenderVolumetricFog
    FSAerialPerspective::releaseGL(); // <FS:Trish/> FSRenderAerialPerspectiveLUT
    FSSPD::releaseGL(); // <FS:Trish/> FSPerfSinglePassDownsample
    FSTiledSoften::releaseGL(); // <FS:Trish/> FSPerfTiledSoftenLight
    FSFogInterior::releaseGL(); // <FS:Trish/> FSRenderProbeInteriorMask

    mWaterDis.release();

    mSceneMap.release();
    mFSSSRStage.release(); // <FS:Trish/>
    FSShadowDepthFit::release(); // <FS:Trish/>
    FSScreenSpaceShadows::release(); // <FS:Trish/> FSRenderScreenSpaceShadows
    FSShadowScreenFilter::release(); // <FS:Trish/>
    FSTAA::release(); // <FS:Trish/> FSRenderTAA
    FSPhotoShadows::release(); // <FS:Trish/> FSRenderPhotoShadows
    FSRenderLifecycle::releaseGL(); // <FS:Trish/> render-architecture: registered modules

    mWaterExclusionMask.release();

    mPostPingMap.release();
    mPostPongMap.release();

    mFXAAMap.release();

    mUIScreen.release();

    mDownResMap.release();

    mBakeMap.release();

    for (U32 i = 0; i < 3; i++)
    {
        mGlow[i].release();
    }

    mHeroProbeManager.cleanup(); // release hero probes

    releaseScreenBuffers();

    gBumpImageList.destroyGL();
    LLVOAvatar::resetImpostors();

    // <ID:VolumetricClouds>
    if (IDVolumetricClouds::instanceExists())
    {
        IDVolumetricClouds::instance().release();
    }
    // </ID:VolumetricClouds>
    // <ID:Weather>
    if (IDWeatherRender::instanceExists())
    {
        IDWeatherRender::instance().release();
    }
    // </ID:Weather>
}

void LLPipeline::releaseLUTBuffers()
{
    // <FS:Trish>
    // if (mLightFunc)
    // {
    //     LLImageGL::deleteTextures(1, &mLightFunc);
    //     mLightFunc = 0;
    // }
    // </FS:Trish>
    mPbrBrdfLut.release();

    releaseTonyMcMapfaceLut();

    mExposureMap.release();
    mLuminanceMap.release();
    mLastExposure.release();

}

void LLPipeline::releaseShadowBuffers()
{
    releaseSunShadowTargets();
    releaseSpotShadowTargets();
}

void LLPipeline::releaseScreenBuffers()
{
    mRT->screen.release();
    mRT->deferredScreen.release();
    mRT->deferredLight.release();
    mRT->lightMap.release(); // <FS:Trish/>
    mMainRT.fsGTAOHalf.release(); // <FS:Trish/> Half-resolution GTAO
    // <FS:Trish> GCP: SSR buffer
    mSSRBuffer.release();
    mSSRMipTemp.clear();
    // </FS:Trish>
    // <FS:Trish> Bent normals and indirect light
    mMainRT.fsIndirectHalf.release();
    mFSIndirectHistory[0].release();
    mFSIndirectHistory[1].release();
    mFSIndirectHistoryFrame = 0;
    // </FS:Trish>
    // <FS:Trish>
    mRlvSphereDepth.release();
    // </FS:Trish>
    mFSTagDepth.release(); // <FS:Trish/>
    FSTagDepth::release(); // <FS:Trish/> FSNameTagIgnoreAlpha: the opaque cores of alpha
    FSLowResParticles::releaseTargets(); // <FS:Trish/> FSRenderLowResParticles

    mAuxillaryRT.screen.release();
    mAuxillaryRT.deferredScreen.release();
    mAuxillaryRT.deferredLight.release();
    mAuxillaryRT.lightMap.release(); // <FS:Trish/>
    mAuxillaryRT.waterDis.release(); // <FS:Trish/>
    mAuxillaryRT.waterExclusion.release(); // <FS:Trish/>

    mHeroProbeRT.screen.release();
    mHeroProbeRT.deferredScreen.release();
    mHeroProbeRT.deferredLight.release();
    mHeroProbeRT.lightMap.release(); // <FS:Trish/>

    mPreviewScreen.release(); // <FS:Beq/> dedicated preview target

    releaseFSPostTargets(); // <FS:Trish/>
    releaseWBOITTarget(); // <FS:Trish/>
    // <FS:Trish/> FSRenderVolumetricFog, FSRenderAlphaVBOIT and FSRenderWaterPPR keep their grids across screen reallocations
}

void LLPipeline::releaseSunShadowTarget(U32 index)
{
    llassert(index < 4);
    mRT->shadow[index].release();
    // <FS:Trish> Coloured shadow target shared this depth buffer
    if (mRT == &mMainRT)
    {
        releaseColoredShadowTarget(index);
    }
    // </FS:Trish>
}

void LLPipeline::releaseSunShadowTargets()
{
    for (U32 i = 0; i < 4; i++)
    {
        releaseSunShadowTarget(i);
    }
    fsReleaseShadowCache(); // <FS:Trish/> FSPerfShadowStaticCache
    fsReleaseShadowSinglePass(); // <FS:Trish/> FSPerfShadowSinglePass
    fsInvalidateShadowReuse(); // <FS:Trish/>
}

void LLPipeline::releaseSpotShadowTargets()
{
    if (!gCubeSnapshot) // hack to avoid freeing spot shadows during ReflectionMapManager init
    {
        //for (U32 i = 0; i < 2; i++)
        for (U32 i = 0; i < FS_MAX_SPOT_SHADOWS; i++) // <FS:Trish/> slots 2+ are allocated on demand
        // <FS:Trish>
        {
        // </FS:Trish>
            mSpotShadow[i].release();
            fsReleaseSpotStatic(i); // <FS:Trish/> FSPerfSpotShadowSplit
        // <FS:Trish>
        }
        // </FS:Trish>
        fsReleaseSpotColoredTargets(); // <FS:Trish/> they shared these depth buffers
        // <FS:Trish> the projector throttle must not reuse a released map
        for (SpotShadowState& state : mSpotShadowState)
        {
            state.mValid = false;
        }
        fsSpotCacheForgetAll();
        // </FS:Trish>
    }
}

void LLPipeline::createGLBuffers()
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_PIPELINE;
    stop_glerror();
    assertInitialized();

    stop_glerror();

    GLuint resX = gViewerWindow->getWorldViewWidthRaw();
    GLuint resY = gViewerWindow->getWorldViewHeightRaw();

    // allocate screen space glow buffers
    const U32 glow_res = llmax(1, llmin(512, 1 << gSavedSettings.getS32("RenderGlowResolutionPow")));
    const bool glow_hdr = gSavedSettings.getBOOL("RenderGlowHDR");
    const U32 glow_color_fmt = glow_hdr ? GL_RGBA16F : GL_RGBA;
    for (U32 i = 0; i < 3; i++)
    {
        mGlow[i].allocate(512, glow_res, glow_color_fmt);
    }

    allocateScreenBuffer(resX, resY);
    // Do not zero out mRT dimensions here. allocateScreenBuffer() above
    // already sets the correct dimensions. Zeroing them caused resizeShadowTexture()
    // to fail if called immediately after createGLBuffers (e.g., post graphics change).
    // mRT->width = 0;
    // mRT->height = 0;


    if (!mNoiseMap)
    {
        const U32 noiseRes = 128;
        LLVector3 noise[noiseRes*noiseRes];

        F32 scaler = gSavedSettings.getF32("RenderDeferredNoise")/100.f;
        for (U32 i = 0; i < noiseRes*noiseRes; ++i)
        {
            noise[i] = LLVector3(ll_frand()-0.5f, ll_frand()-0.5f, 0.f);
            noise[i].normVec();
            noise[i].mV[2] = ll_frand()*scaler+1.f-scaler/2.f;
        }

        LLImageGL::generateTextures(1, &mNoiseMap);

        gGL.getTexUnit(0)->bindManual(LLTexUnit::TT_TEXTURE, mNoiseMap);
        LLImageGL::setManualImage(LLTexUnit::getInternalType(LLTexUnit::TT_TEXTURE), 0, GL_RGB16F, noiseRes, noiseRes, GL_RGB, GL_FLOAT, noise, false);
        gGL.getTexUnit(0)->setTextureFilteringOption(LLTexUnit::TFO_POINT);
    }

    if (!mTrueNoiseMap)
    {
        const U32 noiseRes = 128;
        F32 noise[noiseRes*noiseRes*3];
        for (U32 i = 0; i < noiseRes*noiseRes*3; i++)
        {
            noise[i] = ll_frand()*2.0f-1.0f;
        }

        LLImageGL::generateTextures(1, &mTrueNoiseMap);
        gGL.getTexUnit(0)->bindManual(LLTexUnit::TT_TEXTURE, mTrueNoiseMap);
        LLImageGL::setManualImage(LLTexUnit::getInternalType(LLTexUnit::TT_TEXTURE), 0, GL_RGB16F, noiseRes, noiseRes, GL_RGB,GL_FLOAT, noise, false);
        gGL.getTexUnit(0)->setTextureFilteringOption(LLTexUnit::TFO_POINT);
    }

    if (!mSMAAAreaMap)
    {
        std::vector<U8> tempBuffer(AREATEX_SIZE);
        for (U32 y = 0; y < AREATEX_HEIGHT; y++)
        {
            U32 srcY = AREATEX_HEIGHT - 1 - y;
            // unsigned int srcY = y;
            memcpy(&tempBuffer[y * AREATEX_PITCH], areaTexBytes + srcY * AREATEX_PITCH, AREATEX_PITCH);
        }

        LLImageGL::generateTextures(1, &mSMAAAreaMap);
        gGL.getTexUnit(0)->bindManual(LLTexUnit::TT_TEXTURE, mSMAAAreaMap);
        LLImageGL::setManualImage(LLTexUnit::getInternalType(LLTexUnit::TT_TEXTURE), 0, GL_RG8, AREATEX_WIDTH, AREATEX_HEIGHT, GL_RG,
            GL_UNSIGNED_BYTE, tempBuffer.data(), false);
        gGL.getTexUnit(0)->setTextureFilteringOption(LLTexUnit::TFO_BILINEAR);
        gGL.getTexUnit(0)->setTextureAddressMode(LLTexUnit::TAM_CLAMP);
    }

    if (!mSMAASearchMap)
    {
        std::vector<U8> tempBuffer(SEARCHTEX_SIZE);
        for (U32 y = 0; y < SEARCHTEX_HEIGHT; y++)
        {
            U32 srcY = SEARCHTEX_HEIGHT - 1 - y;
            // unsigned int srcY = y;
            memcpy(&tempBuffer[y * SEARCHTEX_PITCH], searchTexBytes + srcY * SEARCHTEX_PITCH, SEARCHTEX_PITCH);
        }

        LLImageGL::generateTextures(1, &mSMAASearchMap);
        gGL.getTexUnit(0)->bindManual(LLTexUnit::TT_TEXTURE, mSMAASearchMap);
        LLImageGL::setManualImage(LLTexUnit::getInternalType(LLTexUnit::TT_TEXTURE), 0, GL_R8, SEARCHTEX_WIDTH, SEARCHTEX_HEIGHT,
            GL_RED, GL_UNSIGNED_BYTE, tempBuffer.data(), false);
        gGL.getTexUnit(0)->setTextureFilteringOption(LLTexUnit::TFO_BILINEAR);
        gGL.getTexUnit(0)->setTextureAddressMode(LLTexUnit::TAM_CLAMP);
    }

    if (!mSMAASampleMap)
    {
        LLPointer<LLImageRaw>               raw_image = new LLImageRaw;
        LLPointer<LLImagePNG>               png_image = new LLImagePNG;
        static LLCachedControl<std::string> sample_path(gSavedSettings, "SamplePath", "");
        if (gDirUtilp->fileExists(sample_path()) && png_image->load(sample_path()) && png_image->decode(raw_image, 0.0f))
        {
            U32 format = 0;
            switch (raw_image->getComponents())
            {
            case 1:
                format = GL_RED;
                break;
            case 2:
                format = GL_RG;
                break;
            case 3:
                format = GL_RGB;
                break;
            case 4:
                format = GL_RGBA;
                break;
            default:
                return;
            };
            LLImageGL::generateTextures(1, &mSMAASampleMap);
            gGL.getTexUnit(0)->bindManual(LLTexUnit::TT_TEXTURE, mSMAASampleMap);
            LLImageGL::setManualImage(LLTexUnit::getInternalType(LLTexUnit::TT_TEXTURE), 0, GL_RGB, raw_image->getWidth(),
                raw_image->getHeight(), format, GL_UNSIGNED_BYTE, raw_image->getData(), false);
            stop_glerror();
            gGL.getTexUnit(0)->setTextureFilteringOption(LLTexUnit::TFO_BILINEAR);
            gGL.getTexUnit(0)->setTextureAddressMode(LLTexUnit::TAM_CLAMP);
        }
    }

    createLUTBuffers();

    gBumpImageList.restoreGL();
}

F32 lerpf(F32 a, F32 b, F32 w)
{
    return a + w * (b - a);
}

void LLPipeline::createLUTBuffers()
{
    // <FS:Trish> Twice as tall: the cone-limited slices of FSRenderConeSpecularOcclusion below the stock table
    // (genbrdflutF.glsl, BRDF and fsConeBRDF in deferredUtil.glsl)
    //mPbrBrdfLut.allocate(512, 512, GL_RG16F);
    //     if (!mLightFunc)
    //     {
    //         U32 lightResX = gSavedSettings.getU32("RenderSpecularResX");
    //         U32 lightResY = gSavedSettings.getU32("RenderSpecularResY");
    //         F32* ls = nullptr;
    //         try
    //         {
    //             ls = new F32[lightResX*lightResY];
    //         }
    //         catch (std::bad_alloc&)
    //         {
    //             LLError::LLUserWarningMsg::showOutOfMemory();
    //             // might be better to set the error into mFatalMessage and rethrow
    //             LL_ERRS() << "Bad memory allocation in createLUTBuffers! lightResX: "
    //                 << lightResX << " lightResY: " << lightResY << LL_ENDL;
    //         }
    //         F32 specExp = gSavedSettings.getF32("RenderSpecularExponent");
    //         // Calculate the (normalized) blinn-phong specular lookup texture. (with a few tweaks)
    //         for (U32 y = 0; y < lightResY; ++y)
    //         {
    //             for (U32 x = 0; x < lightResX; ++x)
    //             {
    //                 ls[y*lightResX+x] = 0;
    //                 F32 sa = (F32) x/(lightResX-1);
    //                 F32 spec = (F32) y/(lightResY-1);
    //                 F32 n = spec * spec * specExp;
    //
    //                 // Nothing special here.  Just your typical blinn-phong term.
    //                 spec = powf(sa, n);
    //
    //                 // Apply our normalization function.
    //                 // Note: This is the full equation that applies the full normalization curve, not an approximation.
    //                 // This is fine, given we only need to create our LUT once per buffer initialization.
    //                 spec *= (((n + 2) * (n + 4)) / (8 * F_PI * (powf(2, -n/2) + n)));
    //
    //                 // Since we use R16F, we no longer have a dynamic range issue we need to work around here.
    //                 // Though some older drivers may not like this, newer drivers shouldn't have this problem.
    //                 ls[y*lightResX+x] = spec;
    //             }
    //         }
    //
    //         U32 pix_format = GL_R16F;
    // #if LL_DARWIN
    //         if(!gGLManager.mIsApple)
    //         {
    //             // Need to work around limited precision with 10.6.8 and older drivers
    //             //
    //             pix_format = GL_R32F;
    //         }
    // #endif
    //         LLImageGL::generateTextures(1, &mLightFunc);
    //         gGL.getTexUnit(0)->bindManual(LLTexUnit::TT_TEXTURE, mLightFunc);
    //         LLImageGL::setManualImage(LLTexUnit::getInternalType(LLTexUnit::TT_TEXTURE), 0, pix_format, lightResX, lightResY, GL_RED, GL_FLOAT, ls, false);
    //         gGL.getTexUnit(0)->setTextureAddressMode(LLTexUnit::TAM_CLAMP);
    //         gGL.getTexUnit(0)->setTextureFilteringOption(LLTexUnit::TFO_TRILINEAR);
    //         glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    //         glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    //
    //         delete [] ls;
    //     }
    //
    //     mPbrBrdfLut.allocate(512, 512, GL_RG16F);
    mPbrBrdfLut.allocate(512, 1024, GL_RG16F);
    // </FS:Trish>
    mPbrBrdfLut.bindTarget();

    if (gDeferredGenBrdfLutProgram.isComplete())
    {
        gDeferredGenBrdfLutProgram.bind();
        llassert_always(LLGLSLShader::sCurBoundShaderPtr != nullptr);

        gGL.begin(LLRender::TRIANGLE_STRIP);
        gGL.vertex2f(-1, -1);
        gGL.vertex2f(-1, 1);
        gGL.vertex2f(1, -1);
        gGL.vertex2f(1, 1);
        gGL.end();
        gGL.flush();
    }
    else
    {
        LL_WARNS("Brad") << gDeferredGenBrdfLutProgram.mName << " failed to load, cannot be used!" << LL_ENDL;
    }

    gDeferredGenBrdfLutProgram.unbind();
    mPbrBrdfLut.flush();

    mExposureMap.allocate(1, 1, GL_R16F);
    mExposureMap.bindTarget();
    glClearColor(1, 1, 1, 0);
    mExposureMap.clear();
    glClearColor(0, 0, 0, 0);
    mExposureMap.flush();

    mLuminanceMap.allocate(256, 256, GL_R16F, false, LLTexUnit::TT_TEXTURE, LLTexUnit::TMG_AUTO);
    // <FS:Trish> Defined contents, the luminance pass is skipped while the exposure range is fixed
    mLuminanceMap.bindTarget();
    mLuminanceMap.clear();
    mLuminanceMap.flush();
    // </FS:Trish>

    mLastExposure.allocate(1, 1, GL_R16F);
}


void LLPipeline::restoreGL()
{
    assertInitialized();

    LLViewerShaderMgr::instance()->setShaders();

    for (LLWorld::region_list_t::const_iterator iter = LLWorld::getInstance()->getRegionList().begin();
            iter != LLWorld::getInstance()->getRegionList().end(); ++iter)
    {
        LLViewerRegion* region = *iter;
        for (U32 i = 0; i < LLViewerRegion::NUM_PARTITIONS; i++)
        {
            LLSpatialPartition* part = region->getSpatialPartition(i);
            if (part)
            {
                part->restoreGL();
        }
        }
    }
}

bool LLPipeline::shadersLoaded()
{
    return (assertInitialized() && mShadersLoaded);
}

bool LLPipeline::canUseWindLightShaders() const
{
    return true;
}

bool LLPipeline::canUseAntiAliasing() const
{
    return true;
}

void LLPipeline::unloadShaders()
{
    LLViewerShaderMgr::instance()->unloadShaders();
    mShadersLoaded = false;
}

void LLPipeline::assertInitializedDoError()
{
    LL_ERRS() << "LLPipeline used when uninitialized." << LL_ENDL;
}

//============================================================================

void LLPipeline::enableShadows(const bool enable_shadows)
{
    //should probably do something here to wrangle shadows....
}
// <FS:Trish>
// 10822 lines of upstream code (merge-base 32154d2c2f8 lines 1765-12586) were removed or replaced here; see that revision for the original
// </FS:Trish>
