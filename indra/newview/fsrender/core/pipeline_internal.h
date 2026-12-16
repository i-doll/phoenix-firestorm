/**
 * @file pipeline_internal.h
 * @brief What the files split from pipeline.cpp share: its includes, and the file-scope declarations
 * more than one of them uses. Not for code outside the pipeline.
 *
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

#ifndef FS_PIPELINE_INTERNAL_H
#define FS_PIPELINE_INTERNAL_H

#include "pipeline.h"
#include "fsrender/transparency/fsvboit.h" // <FS:Trish/> FSRenderAlphaVBOIT
#include "fsrender/environment/fswaterppr.h" // <FS:Trish/> FSRenderWaterPPR
#include "fsrender/environment/fsvolumetricfog.h" // <FS:Trish/> FSRenderVolumetricFog
#include "fsrender/environment/fsaerialperspective.h" // <FS:Trish/> FSRenderAerialPerspectiveLUT
#include "fsrender/shadows/fsscreenspaceshadows.h" // <FS:Trish/> FSRenderScreenSpaceShadows
#include "fsrender/lighting/fsspd.h" // <FS:Trish/> FSPerfSinglePassDownsample
#include "fsrender/lighting/fstiledsoften.h" // <FS:Trish/> FSPerfTiledSoftenLight
#include "fsreversez.h" // <FS:Trish/> FSRenderReverseZ

// library includes
#include "llimagepng.h"
#include "llaudioengine.h" // For debugging.
#include "llerror.h"
#include "llviewercontrol.h"
#include "llfasttimer.h"
#include "llfontgl.h"
#include "llfontvertexbuffer.h"
#include "llnamevalue.h"
#include "llpointer.h"
#include "llprimitive.h"
#include "llvolume.h"
#include "material_codes.h"
#include "v3color.h"
#include "llui.h"
#include "llglheaders.h"
#include "llrender.h"
#include "fsgputimers.h" // <FS:Trish/> FSRenderGPUTimings
#include "fsrender/debug/fsgpuworkdiag.h" // <FS:Trish/> FSDiagnosticsGPUWork
#include "fsrender/geometry/fsgpuocclusion.h" // <FS:Trish/> FSRenderGPUOcclusionCulling
#include "fsrender/lighting/fsmirrorplanar.h" // <FS:Trish/> FSRenderMirrorPlanar
#include "fsrender/shadows/fsshadowcacheoffenders.h" // <FS:Trish/> FSPerfShadowStaticCacheFilter, FSPerfShadowStaticCacheDemote
#include "llstartup.h"
#include "llwindow.h"   // swapBuffers()

// newview includes
#include "llagent.h"
#include "llagentcamera.h"
#include "llappviewer.h"
#include "lltexturecache.h"
#include "lltexturefetch.h"
#include "llimageworker.h"
#include "lldrawable.h"
#include "lldrawpoolalpha.h"
#include "lldrawpoolavatar.h"
#include "lldrawpoolbump.h"
#include "lldrawpooltree.h"
#include "lldrawpoolwater.h"
#include "llface.h"
#include "llfeaturemanager.h"
#include "llfloatertelehub.h"
#include "llfloaterreg.h"
#include "llhudmanager.h"
#include "llhudnametag.h"
#include "llhudtext.h"
#include "lllightconstants.h"
#include "llmeshrepository.h"
#include "llpipelinelistener.h"
#include "llresmgr.h"
#include "llselectmgr.h"
#include "llsky.h"
#include "lltracker.h"
#include "lltool.h"
#include "lltoolmgr.h"
#include "llviewercamera.h"
#include "llfetchedgltfmaterial.h"
#include "llviewermediafocus.h"
#include "llviewertexturelist.h"
#include "llviewerobject.h"
#include "llviewerobjectlist.h"
#include "llviewerparcelmgr.h"
#include "llviewerregion.h" // for audio debugging.
#include "llviewerwindow.h" // For getSpinAxis
#include "llvoavatarself.h"
#include "llcontrolavatar.h" // <FS:Trish/> Avatars only snapshot
#include "llvocache.h"
#include "llvosky.h"
#include "llvowlsky.h"
#include "llvotree.h"
#include "llvovolume.h"
#include "llvosurfacepatch.h"
#include "llvowater.h"
#include "llvotree.h"
#include "llvopartgroup.h"
#include "llworld.h"
#include "llcubemap.h"
#include "llviewershadermgr.h"
#include "llviewerstats.h"
#include "llviewerjoystick.h"
#include "llviewerdisplay.h"
#include "llspatialpartition.h"
#include "llmutelist.h"
#include "lltoolpie.h"
#include "llnotifications.h"
#include "llpathinglib.h"
#include "llfloaterpathfindingconsole.h"
#include "llfloaterpathfindingcharacters.h"
#include "llfloatertools.h"
#include "llfloatersnapshot.h" // <FS:Beq/> for snapshotFrame
#include "llfloaterflickr.h" // <FS:Beq/> for snapshotFrame
#include "fsfloaterprimfeed.h" // <FS:Beq/> for snapshotFrame
#include "fsrender/lighting/fspointlightbatch.h" // <FS:Trish/> batched local lights
#include "fsrender/lighting/fsclusteredlights.h" // <FS:Trish/> clustered local lights
#include "fsrender/shadows/fspointlightshadows.h" // <FS:Trish/> FSRenderLocalLightShadows
#include "fsprecipitation.h" // <FS:Trish/> Weather
#include "fsshelter.h" // <FS:Trish/> Weather
#include "fsweathermath.h" // <FS:Trish/> Weather
#include "fsweather.h" // <FS:Trish/> Weather
#include "fssnowmemory.h" // <FS:Trish/> Weather: lying snow
#include "fsavatarweather.h" // <FS:Trish/> Weather: avatars gather snow and get wet
#include "fssnowtrails.h" // <FS:Trish/> Weather: snow trails
#include "fsdeepsnow.h" // <FS:Trish/> Weather: deep snow
#include "fsthunder.h" // <FS:Trish/> Weather: thunder
#include "fsrender/lighting/fsspotlightbatch.h" // <FS:Trish/> batched unshadowed spotlights
#include "llsnapshotlivepreview.h" // <FS:Beq/> for snapshotFrame
// #include "llpanelface.h"  // <FS:Zi> switchable edit texture/materials panel - include not needed
#include "llpathfindingpathtool.h"
#include "llscenemonitor.h"
#include "llprogressview.h"
#include "llcleanup.h"
#include "gltfscenemanager.h"
// [RLVa:KB] - Checked: RLVa-2.0.0
#include "llvisualeffect.h"
#include "rlvactions.h"
#include "rlvlocks.h"
// [/RLVa:KB]
#include "fsrender/environment/fswaterripples.h" // <FS:Trish/> FSRenderWaterRipples
#include "fsrender/environment/fsshoreswells.h" // <FS:Trish/> FSRenderShoreSwells
#include "fsrender/shadows/fsshadowdepthfit.h" // <FS:Trish/>
#include "fsrender/shadows/fsshadowscreenfilter.h" // <FS:Trish/>
#include "fsrender/shadows/fsshadowbias.h" // <FS:Trish/> FSRenderShadowBiasMetric, FSRenderShadowCascadeBand
#include "fsrender/geometry/fslodfade.h" // <FS:Trish/> FSRenderFadeLOD

#include "llenvironment.h"

#include "llenvironment.h"
#include "llsettingsvo.h"

#include "SMAAAreaTex.h"
#include "SMAASearchTex.h"
#include "llerror.h"
#include "fsrender/budget/fsdynamicresolution.h" // <FS:Trish/> Dynamic resolution
#include "fsrender/gbuffer/fsvrs.h" // <FS:Trish/> Variable rate shading
#include "fsrepresentativefragment.h" // <FS:Trish/> Representative fragment test for occlusion queries
#include "fstoolmeasure.h" // <FS:Trish/> Measuring tool
#include "fsrender/environment/fsfoginterior.h" // <FS:Trish/> height fog kept out of interiors
#include "fsrender/environment/fswindfield.h" // <FS:Trish/> FSRenderWindEffects
#include "fsrender/transparency/fssoftparticles.h" // <FS:Trish/> FSRenderSoftParticles
#include "fsrender/transparency/fslowresparticles.h" // <FS:Trish/> FSRenderLowResParticles
#include "fsrender/avatars/fsavatarocclusion.h" // <FS:Trish/> FSRenderAvatarOcclusion
#include "fsrender/geometry/fsparallelcull.h" // <FS:Trish/> FSPerfParallelShadowCull
#include "fsrender/shadows/fsshadowcasterculling.h" // <FS:Trish/> FSPerfShadowCasterCulling
#include "fsrender/gpudriven/fsgpudrivendraws.h" // <FS:Trish/> FSPerfGPUDrivenDraws
#include "fsrender/gpudriven/fsgpudrivenshadowalpha.h" // <FS:Trish/> FSPerfGPUDrivenShadowAlpha
#include "fsblocktimer.h" // <FS:Trish/> FSPerfProfileLogInterval render breakdown
#include "fsrender/budget/fslighterwhilemoving.h" // <FS:Trish/> FSRenderLighterWhileMoving
#include "fsrender/post/fstaa.h" // <FS:Trish/> FSRenderTAA
#include "fsrender/core/fsframedata.h" // render-architecture: the main view's per-frame data
#include "fsrender/core/fstargetutil.h" // render-architecture: shared target (re)allocation
#include "fsrender/core/fsdrawutil.h" // render-architecture: fsDrawScreenTriangle
#include "fsrender/core/fsframehooks.h" // render-architecture: the frame points
#include "fsrender/budget/fsframebudget.h" // render-architecture: FSRenderFrameBudget
#include "fsrender/shadows/fsphotoshadows.h" // <FS:Trish/> FSRenderPhotoShadows
#include "fsrender/post/fslensflare.h" // <FS:Trish/> FSRenderLensFlareHQ

// ---- from pipeline.cpp ----
const F32 ALPHA_BLEND_CUTOFF = 0.598f;
const F32 BACKLIGHT_DAY_MAGNITUDE_OBJECT = 0.1f;
const F32 BACKLIGHT_NIGHT_MAGNITUDE_OBJECT = 0.08f;
const F32 DEFERRED_LIGHT_FALLOFF = 0.5f;
const U32 DEFERRED_VB_MASK = LLVertexBuffer::MAP_VERTEX | LLVertexBuffer::MAP_TEXCOORD0 | LLVertexBuffer::MAP_TEXCOORD1;
extern LLTrace::BlockTimerStatHandle FTM_FS_GBUFFER_OCCLUSION;
extern LLTrace::BlockTimerStatHandle FTM_FS_GBUFFER_POOL[];
extern LLTrace::BlockTimerStatHandle FTM_FS_GBUFFER_SETUP;
extern LLTrace::BlockTimerStatHandle FTM_FS_LIGHT_ATMOS;
extern LLTrace::BlockTimerStatHandle FTM_FS_LIGHT_FULLSCREEN;
extern LLTrace::BlockTimerStatHandle FTM_FS_LIGHT_GATHER;
extern LLTrace::BlockTimerStatHandle FTM_FS_LIGHT_LOCAL;
extern LLTrace::BlockTimerStatHandle FTM_FS_LIGHT_LOCAL_LOOP;
extern LLTrace::BlockTimerStatHandle FTM_FS_LIGHT_PROJECTORS;
extern LLTrace::BlockTimerStatHandle FTM_FS_LIGHT_SOFTEN;
extern LLTrace::BlockTimerStatHandle FTM_FS_LIGHT_SUN;
extern LLTrace::BlockTimerStatHandle FTM_FS_MESH_REPO_NOTIFY;
extern LLTrace::BlockTimerStatHandle FTM_FS_POST_DEFERRED;
extern LLTrace::BlockTimerStatHandle FTM_FS_SHADOW_ALPHA;
extern LLTrace::BlockTimerStatHandle FTM_FS_SHADOW_CASCADE;
extern LLTrace::BlockTimerStatHandle FTM_FS_SHADOW_CASCADE_FILTER;
extern LLTrace::BlockTimerStatHandle FTM_FS_SHADOW_CULL_SORT;
extern LLTrace::BlockTimerStatHandle FTM_FS_SHADOW_FLUSH;
extern LLTrace::BlockTimerStatHandle FTM_FS_SHADOW_GEOM;
extern LLTrace::BlockTimerStatHandle FTM_FS_SHADOW_OCCLUSION;
extern LLTrace::BlockTimerStatHandle FTM_FS_SHADOW_OPAQUE;
extern LLTrace::BlockTimerStatHandle FTM_FS_SHADOW_PROJECTOR;
extern LLTrace::BlockTimerStatHandle FTM_FS_SHADOW_SHARED_DELAYED_MESH;
extern LLTrace::BlockTimerStatHandle FTM_FS_SHADOW_SHARED_DRAWABLE_GEOM;
extern LLTrace::BlockTimerStatHandle FTM_FS_SHADOW_SHARED_MESH_LOD;
extern LLTrace::BlockTimerStatHandle FTM_FS_SHADOW_SHARED_PRIORITY;
extern LLTrace::BlockTimerStatHandle FTM_FS_SHADOW_SHARED_REBUILD;
extern LLTrace::BlockTimerStatHandle FTM_FS_SHADOW_SHARED_SORT;
extern LLTrace::BlockTimerStatHandle FTM_FS_SHADOW_UNION_CULL;
extern LLTrace::BlockTimerStatHandle FTM_GEO_UPDATE;
bool addDeferredAttachments(LLRenderTarget& target, bool for_impostor = false);
void display_update_camera();
void fs_check_avatar_only_session();
void fs_end_avatar_only_session(bool restore);
LLTrace::BlockTimerStatHandle& fs_pool_timer(LLTrace::BlockTimerStatHandle* table, U32 type);
void fs_release_dust_points();
void fs_update_camera_motion();
extern bool gAvatarBacklight;
extern bool gCubeSnapshot;
extern bool gShiftFrame;
extern bool gSnapshot;
extern bool gSnapshotNoPost;
U32 nhpo2(U32 v);
LLVertexBuffer* ll_create_cube_vb(U32 type_mask);
extern LLStaticHashedString sAlphaScale;
extern LLStaticHashedString sAmbiance;
extern LLCullResult* sCull;
extern LLStaticHashedString sDelta;
extern LLStaticHashedString sDistFactor;
extern bool sFSCameraMovingFast;
extern bool sFSCascadeHasProj[4];
extern F32 sFSCascadeMinCaster[4];
extern LLPointer<LLVertexBuffer> sFSDustPoints;
extern S32 sFSDustPointsRadius;
extern bool sFSShadowCameraMoving;
extern bool sFSShadowCameraWalking;
extern LLStaticHashedString sKern;
extern LLStaticHashedString sKernScale;
extern U32 sLightSetSerial;
extern LLStaticHashedString sSmaaRTMetrics;
extern LLStaticHashedString sTint;
extern S32 gBoxFrame;
extern bool gDisplaySwapBuffers;
extern bool gDebugGL;
void drawBox(const LLVector4a& c, const LLVector4a& r);
extern LLTrace::BlockTimerStatHandle FTM_FS_POST_HAZE;
extern LLTrace::BlockTimerStatHandle FTM_FS_POST_POOL[];

// ---- from fsrender/post/pipeline_exposure.cpp ----
extern LLTrace::BlockTimerStatHandle FTM_RENDER_BLOOM;
bool fs_deband_enabled();
bool fs_post_chain_8bit();
void fs_set_deband(LLGLSLShader& shader, bool writes_8bit);
bool fs_tonemap_no_post();
extern bool sFSCASLate;
extern F32 sFSCASSharpness;
extern bool sFSTonemapVignette;

// ---- from fsrender/lighting/pipeline_bindshaders.cpp ----
void fs_bind_foliage(LLGLSLShader& shader);
void fs_bind_gtao_half(LLGLSLShader& sun_shader, LLRenderTarget* gtao_half, U32 index = 0);
void fs_bind_indirect(LLGLSLShader& soften, LLRenderTarget* indirect);
void fs_bind_shadow_slope_bias(LLGLSLShader& shader);
void fs_bind_sun_shadow_extras(LLGLSLShader& shader, const glm::mat4& modelview);
void fs_bind_water_caustics(LLGLSLShader& shader);
// The agent space origin's global x, y wrapped at 4096 m: added to agent space positions, it keeps
// hashed patterns (caustics, underwater shafts) to the world across region crossings
glm::vec2 fs_agent_origin_wrapped();
void fs_bind_wet_shore(LLGLSLShader& shader);
bool fs_snow_has_units(const LLGLSLShader& shader, S32 shelter_unit, S32 units); // <FS:Trish/> Weather: lying snow
S32 fs_snow_units_needed(LLGLSLShader& shader); // <FS:Trish/> Weather: the snow's units a lighting program takes
bool fs_bind_rain_ground(LLGLSLShader& shader, S32 shelter_unit, bool snow_units, bool trail_units); // <FS:Trish/> Weather: true with the snow on (the weather pass: anything to draw)
void fs_release_snow_textures(); // <FS:Trish/> Weather: lying snow
S32 fs_weather_first_unit(LLGLSLShader& soften, bool clustered); // <FS:Trish/> Weather: the roof map's unit in a soften program
bool fs_light_map_blurred();
LLRenderTarget* fs_render_gtao_half(LLRenderTarget* light_map);
LLRenderTarget* fs_render_indirect(LLRenderTarget* screen);
LLRenderTarget* fs_render_gtao_from_indirect(LLRenderTarget* light_map, LLRenderTarget* screen, LLRenderTarget*& indirect);
void fs_render_skin_sss(LLRenderTarget* screen, bool tiled);
LLVector3 fs_shadow_matrix_eye(const glm::mat4& m);
void fs_unbind_sun_shadow_extras(LLGLSLShader& shader);

// ---- from fsrender/post/pipeline_effects.cpp ----
bool fs_ensure_target(LLRenderTarget& target, U32 width, U32 height, U32 format);
void fs_composite_rays(LLRenderTarget& screen, LLRenderTarget& depth, LLVertexBuffer* tri, LLRenderTarget* map,
                       const LLColor3& color);

// ---- from fsrender/shadows/pipeline_spotshadows.cpp ----
void fs_log_spot_shadow_stats();

// ---- from fsrender/transparency/pipeline_postdeferred.cpp ----
void fs_render_taa_overlays(LLPipeline& pipe, bool debug_alpha);
bool fs_taa_overlays_visible(LLPipeline& pipe, bool debug_alpha);

// ---- from fsrender/gbuffer/pipeline_gbuffer.cpp ----
bool fs_taa_main_view(const LLPipeline& pipe, const LLCamera& camera);
extern bool sFSTAAOverlayRenderTypes[LLPipeline::NUM_RENDER_TYPES];
extern U32 sFSTagDepthHazeFrame;
void fs_take_tag_depth(LLPipeline& pipe);

// ---- from fsrender/lighting/pipeline_lightingsupport.cpp ----
glm::mat4 look(const LLVector3 pos, const LLVector3 dir, const LLVector3 up);

// ---- from fsrender/debug/pipeline_beacons.cpp ----
void renderMOAPBeacons(LLDrawable *drawablep);
void renderParticleBeacons(LLDrawable *drawablep);
void renderPhysicalBeacons(LLDrawable *drawablep);
void renderScriptedBeacons(LLDrawable* drawablep);
void renderScriptedTouchBeacons(LLDrawable *drawablep);
void renderSoundHighlights(LLDrawable *drawablep);

// ---- from fsrender/post/pipeline_postchain.cpp ----
extern bool sFSFoldVignette;
extern LLColor3 sFSPendingRayColor;
extern LLRenderTarget* sFSPendingRayMap;
extern F32 sFSVignetteQuantize[2];
bool fs_merge_post_passes();

// ---- from fsrender/geometry/pipeline_rebuild.cpp ----
extern F32 sFSGroupRebuildMs;



#endif // FS_PIPELINE_INTERNAL_H
