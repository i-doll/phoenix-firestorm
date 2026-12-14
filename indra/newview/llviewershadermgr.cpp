/**
 * @file llviewershadermgr.cpp
 * @brief Viewer shader manager implementation.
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

#include <boost/lexical_cast.hpp>
#include "fsreversez.h" // <FS:Trish/> FSRenderReverseZ
#include "fsrender/post/fstaa.h" // <FS:Trish/> FSRenderTAA
#include "fsrender/post/fsfsr.h" // <FS:Trish/> FSRenderFSR
#include "fsrender/core/fsrenderlifecycle.h" // <FS:Trish/> render-architecture
#include "fsrender/lighting/fslightcaustics.h" // <FS:Trish/> FSRenderLightCaustics
#include "fsrender/transparency/fsvboit.h" // <FS:Trish/> FSRenderAlphaVBOIT
#include "fsrender/environment/fsvolumetricfog.h" // <FS:Trish/> FSRenderVolumetricFog
#include "fsrender/environment/fsaerialperspective.h" // <FS:Trish/> FSRenderAerialPerspectiveLUT
#include "fsrender/shadows/fsphotoshadows.h" // <FS:Trish/> FSRenderPhotoShadows
#include "fsrender/post/fslensflare.h" // <FS:Trish/> FSRenderLensFlareHQ
extern U32 gFrameCount; // <FS:Trish/> FSRenderCreaseAO: the noise offset while TAA runs
#include "fstaajitter.h" // <FS:Trish/> FSRenderTAATextureBias

#include "idvolumetricclouds.h" // <ID:VolumetricClouds/>
#include "idweatherfog.h" // <ID:Weather/>
#include "llfeaturemanager.h"
#include "llviewershadermgr.h"
#include "llviewercontrol.h"
#include "llversioninfo.h"

#include "llrender.h"
#include "llenvironment.h"
#include "llerrorcontrol.h"
#include "llworld.h"
#include "llsky.h"

#include "pipeline.h"

#include "llfile.h"
// <FS:Trish>
#include "lldiriterator.h"
// </FS:Trish>
#include "llviewerwindow.h"
#include "llwindow.h"

#include "lljoint.h"
#include "llskinningutil.h"
#include "fsrender/lighting/fspointlightbatch.h" // <FS:Trish/>
#include "fsrender/lighting/fsclusteredlights.h" // <FS:Trish/>
#include "fsrender/shadows/fspointlightshadows.h" // <FS:Trish/> FSRenderLocalLightShadows
#include "fsrender/environment/fswindfield.h" // <FS:Trish/> FSRenderWindEffects
#include "fsrender/lighting/fsspotlightbatch.h" // <FS:Trish/>
#include "fsrender/geometry/fsskinpalettebuffer.h" // <FS:Trish/>
#include "fsrender/geometry/fsskinonce.h" // <FS:Trish/>
#include "fsrender/gpudriven/fsgpudrivenmaterials.h" // <FS:Trish/> fsGDDRiggedWanted
#include "fsrender/environment/fswaterripples.h" // <FS:Trish/> FSRenderWaterRipples
#include "fsrender/shadows/fsshadowdepthfit.h" // <FS:Trish/>
#include "fsrender/shadows/fsscreenspaceshadows.h" // <FS:Trish/> FSRenderScreenSpaceShadows
#include "fsrender/lighting/fstiledsoften.h" // <FS:Trish/> FSPerfTiledSoftenLight
#include "fsrender/lighting/fsprobeblend.h" // <FS:Trish/> FSRenderProbeRefreshBlend
#include "fsrender/lighting/fsproberelight.h" // <FS:Trish/> FSPerfProbeRelight
#include "fsrender/debug/fssettingstuner.h" // <FS:Trish/> a measurement starts over on a shader reload
#include "llviewercamera.h" // <FS:Trish/> height fog: far clip for the sky
#include "fsrender/shadows/fsshadowsinglepass.h" // <FS:Trish/>
#include "fsrender/transparency/fssoftparticles.h" // <FS:Trish/>
#include "fsrender/transparency/fslowresparticles.h" // <FS:Trish/> FSRenderLowResParticles
#include "fsrender/avatars/fsavatarocclusion.h" // <FS:Trish/>
#include "fsrender/gpudriven/fsgpudrivendraws.h" // <FS:Trish/> FSPerfGPUDrivenDraws
#include "fsglstream.h" // <FS:Trish/> FSGLStream::DirectScope

static LLStaticHashedString sTexture0("texture0");
static LLStaticHashedString sTexture1("texture1");
static LLStaticHashedString sTex0("tex0");
static LLStaticHashedString sTex1("tex1");
static LLStaticHashedString sDitherTex("dither_tex");
static LLStaticHashedString sGlowMap("glowMap");
static LLStaticHashedString sScreenMap("screenMap");

// Lots of STL stuff in here, using namespace std to keep things more readable
using std::vector;
using std::pair;
using std::make_pair;
using std::string;

bool                LLViewerShaderMgr::sInitialized = false;
bool                LLViewerShaderMgr::sSkipReload = false;
bool                LLViewerShaderMgr::sRiggedLocalOrigin = false; // <FS:Trish/>

LLVector4           gShinyOrigin;

S32 clamp_terrain_mapping(S32 mapping)
{
    // 1 = "flat", 2 not implemented, 3 = triplanar mapping
    mapping = llclamp(mapping, 1, 3);
    if (mapping == 2) { mapping = 1; }
    return mapping;
}

//utility shaders
LLGLSLShader    gOcclusionProgram;
LLGLSLShader    gSkinnedOcclusionProgram;
LLGLSLShader    gOcclusionCubeProgram;
LLGLSLShader    gGlowCombineProgram;
LLGLSLShader    gReflectionMipProgram;
LLGLSLShader    gGaussianProgram;
LLGLSLShader    gRadianceGenProgram;
LLGLSLShader    gHeroRadianceGenProgram;
// <FS:Trish>
// LLGLSLShader    gIrradianceGenProgram;
LLGLSLShader    gSHProjectionProgram;
// </FS:Trish>
LLGLSLShader    gGlowCombineFXAAProgram;
LLGLSLShader    gTwoTextureCompareProgram;
LLGLSLShader    gOneTextureFilterProgram;
LLGLSLShader    gDebugProgram;
LLGLSLShader    gSkinnedDebugProgram;
LLGLSLShader    gNormalDebugProgram[NORMAL_DEBUG_SHADER_COUNT];
LLGLSLShader    gSkinnedNormalDebugProgram[NORMAL_DEBUG_SHADER_COUNT];
LLGLSLShader    gClipProgram;
LLGLSLShader    gAlphaMaskProgram;
LLGLSLShader    gBenchmarkProgram;
LLGLSLShader    gReflectionProbeDisplayProgram;
LLGLSLShader    gCopyProgram;
LLGLSLShader    gCopyDepthProgram;
LLGLSLShader    gPBRTerrainBakeProgram;
LLGLSLShader    gDrawColorProgram;

//object shaders
LLGLSLShader        gObjectPreviewProgram;
LLGLSLShader        gSkinnedObjectPreviewProgram;
LLGLSLShader        gPhysicsPreviewProgram;
LLGLSLShader        gObjectFullbrightAlphaMaskProgram;
LLGLSLShader        gObjectBumpProgram;
LLGLSLShader        gSkinnedObjectBumpProgram;
LLGLSLShader        gObjectAlphaMaskNoColorProgram;

//environment shaders
LLGLSLShader        gWaterProgram;
LLGLSLShader        gUnderWaterProgram;

//interface shaders
LLGLSLShader        gHighlightProgram;
LLGLSLShader        gSkinnedHighlightProgram;
LLGLSLShader        gHighlightNormalProgram;
LLGLSLShader        gHighlightSpecularProgram;

LLGLSLShader        gDeferredHighlightProgram;

LLGLSLShader        gPathfindingProgram;
LLGLSLShader        gPathfindingNoNormalsProgram;

//avatar shader handles
LLGLSLShader        gAvatarProgram;
LLGLSLShader        gImpostorProgram;

// Effects Shaders
LLGLSLShader            gGlowProgram;
LLGLSLShader            gGlowExtractProgram;
LLGLSLShader            gPostScreenSpaceReflectionProgram;
LLGLSLShader            gPostVignetteProgram;   // <FS:CR> Import Vignette from Exodus
LLGLSLShader            gPostSnapshotFrameProgram;   // <FS:Beq/> Add Snapshot frame guide

// Deferred rendering shaders
LLGLSLShader            gDeferredImpostorProgram;
LLGLSLShader            gDeferredDiffuseProgram;
LLGLSLShader            gDeferredDiffuseAlphaMaskProgram;
LLGLSLShader            gDeferredSkinnedDiffuseAlphaMaskProgram;
LLGLSLShader            gDeferredNonIndexedDiffuseAlphaMaskProgram;
LLGLSLShader            gDeferredNonIndexedDiffuseAlphaMaskNoColorProgram;
LLGLSLShader            gDeferredSkinnedDiffuseProgram;
LLGLSLShader            gDeferredSkinnedBumpProgram;
LLGLSLShader            gDeferredBumpProgram;
LLGLSLShader            gDeferredTerrainProgram;
LLGLSLShader            gDeferredTreeProgram;
LLGLSLShader            gDeferredTreeShadowProgram;
LLGLSLShader            gDeferredSkinnedTreeShadowProgram;
LLGLSLShader            gDeferredAvatarProgram;
LLGLSLShader            gDeferredAvatarAlphaProgram;
LLGLSLShader            gDeferredLightProgram;
LLGLSLShader            gDeferredMultiLightProgram[16];
LLGLSLShader            gFSBatchedPointLightProgram; // <FS:Trish/> instanced point lights
LLGLSLShader            gFSBatchedSpotLightProgram; // <FS:Trish/> instanced unshadowed spotlights
LLGLSLShader            gDeferredSpotLightProgram;
LLGLSLShader            gDeferredMultiSpotLightProgram;
LLGLSLShader            gDeferredSunProgram;
LLGLSLShader            gDeferredSunProbeProgram;
LLGLSLShader            gHazeProgram;
LLGLSLShader            gHazeWaterProgram;
LLGLSLShader            gDeferredBlurLightProgram;
LLGLSLShader            gDeferredSoftenProgram;
LLGLSLShader            gDeferredShadowProgram;
LLGLSLShader            gDeferredSkinnedShadowProgram;
LLGLSLShader            gDeferredShadowCubeProgram;
LLGLSLShader            gDeferredShadowAlphaMaskProgram;
LLGLSLShader            gDeferredSkinnedShadowAlphaMaskProgram;
LLGLSLShader            gDeferredShadowGLTFAlphaMaskProgram;
LLGLSLShader            gDeferredSkinnedShadowGLTFAlphaMaskProgram;
LLGLSLShader            gDeferredShadowGLTFAlphaBlendProgram;
LLGLSLShader            gDeferredSkinnedShadowGLTFAlphaBlendProgram;
LLGLSLShader            gDeferredShadowFullbrightAlphaMaskProgram;
LLGLSLShader            gDeferredSkinnedShadowFullbrightAlphaMaskProgram;
LLGLSLShader            gDeferredAvatarShadowProgram;
LLGLSLShader            gDeferredAvatarAlphaShadowProgram;
LLGLSLShader            gDeferredAvatarAlphaMaskShadowProgram;
LLGLSLShader            gDeferredAlphaProgram;
LLGLSLShader            gHUDAlphaProgram;
LLGLSLShader            gDeferredSkinnedAlphaProgram;
LLGLSLShader            gFSDeferredSkinnedAlphaNoDiscardProgram; // <FS:Trish/> FSRenderAlphaRiggedNoDiscard
LLGLSLShader            gDeferredAlphaImpostorProgram;
LLGLSLShader            gDeferredSkinnedAlphaImpostorProgram;
LLGLSLShader            gDeferredAvatarEyesProgram;
LLGLSLShader            gDeferredFullbrightProgram;
LLGLSLShader            gHUDFullbrightProgram;
LLGLSLShader            gDeferredFullbrightAlphaMaskProgram;
LLGLSLShader            gHUDFullbrightAlphaMaskProgram;
LLGLSLShader            gDeferredFullbrightAlphaMaskAlphaProgram;
LLGLSLShader            gHUDFullbrightAlphaMaskAlphaProgram;
LLGLSLShader            gDeferredEmissiveProgram;
LLGLSLShader            gDeferredSkinnedEmissiveProgram;
LLGLSLShader            gDeferredPostProgram;
LLGLSLShader            gDeferredCoFProgram;
LLGLSLShader            gDeferredDoFCombineProgram;
LLGLSLShader            gDeferredPostTonemapProgram;
LLGLSLShader            gNoPostTonemapProgram;
LLGLSLShader            gDeferredPostTonemapGammaCorrectProgram;
LLGLSLShader            gNoPostTonemapGammaCorrectProgram;
LLGLSLShader            gDeferredPostTonemapLegacyGammaCorrectProgram;
LLGLSLShader            gNoPostTonemapLegacyGammaCorrectProgram;
// <FS:Trish> Sun rays, bloom and lens effects
LLGLSLShader            gFSSunRaysProgram;
LLGLSLShader            gFSSunRaysCompositeProgram;
LLGLSLShader            gFSUnderwaterRaysProgram; // <FS:Trish/> Underwater light rays
LLGLSLShader            gFSSpotVolumetricProgram;
LLGLSLShader            gFSSpotVolumetricCompositeProgram;
LLGLSLShader            gFSVolumetricCompositeProgram; // <FS:Trish/> FSRenderMergePostPasses
LLGLSLShader            gFSSpotVolumetricTemporalProgram; // <FS:Trish/> FSRenderSpotVolumetricTemporal
LLGLSLShader            gFSDustMotesProgram; // <FS:Trish/> Dust motes
LLGLSLShader            gFSBloomPrefilterProgram;
LLGLSLShader            gFSBloomDownProgram;
LLGLSLShader            gFSBloomUpProgram;
LLGLSLShader            gFSBloomStreakProgram; // <FS:Trish/> Anamorphic streaks
LLGLSLShader            gFSDualFilterDownProgram; // <FS:Trish/> FSRenderDualFilterBlur
LLGLSLShader            gFSDualFilterUpProgram; // <FS:Trish/> FSRenderDualFilterBlur
LLGLSLShader            gFSLensDirtProgram;
LLGLSLShader            gFSLensEffectsProgram;
LLGLSLShader            gFSAvatarMatteProgram;
LLGLSLShader            gFSPointShadowAtlasProgram; // <FS:Trish/> FSRenderLocalLightShadowDebug
LLGLSLShader            gFSDynResUpscaleProgram; // <FS:Trish/> Dynamic resolution
LLGLSLShader            gFSNISUpscaleProgram; // <FS:Trish/> NVIDIA Image Scaling
// <ID:VolumetricClouds>
LLGLSLShader            gIDCloudsProgram;
LLGLSLShader            gIDCloudsFastProgram;
LLGLSLShader            gIDCloudsCompositeProgram;
LLGLSLShader            gIDCloudShadowProgram;
LLGLSLShader            gIDCloudsReprojectProgram;
LLGLSLShader            gIDCloudsUpsampleProgram;
LLGLSLShader            gIDCloudsFroxelProgram;
LLGLSLShader            gIDCloudsFroxelAccumProgram;
LLGLSLShader            gIDCloudLightCacheProgram;
// </ID:VolumetricClouds>
// <ID:Weather>
LLGLSLShader            gIDShelterProgram;
LLGLSLShader            gIDShelterDebugProgram;
LLGLSLShader            gIDWeatherCanopyProgram;
LLGLSLShader            gIDWeatherFogWallsProgram;
LLGLSLShader            gIDRainProgram;
LLGLSLShader            gIDRainSplashProgram;
LLGLSLShader            gIDRainFarProgram;
LLGLSLShader            gIDRainWetUpdateProgram;
LLGLSLShader            gIDRainWetProgram;
LLGLSLShader            gIDDebrisProgram;
LLGLSLShader            gIDWeatherTumbleweedProgram;
LLGLSLShader            gIDWeatherTumbleweedMotionProgram;
LLGLSLShader            gIDSnowPrintProgram;
LLGLSLShader            gIDSnowBaseProgram;
LLGLSLShader            gIDSnowPointsProgram;
LLGLSLShader            gIDSnowShapeProgram;
LLGLSLShader            gIDSnowCellsProgram;
LLGLSLShader            gIDSnowDeepProgram;
LLGLSLShader            gIDLightningProgram;
LLGLSLShader            gIDAuroraFieldProgram;
LLGLSLShader            gIDAuroraLightProgram;
LLGLSLShader            gIDAuroraSkyProgram;
// </ID:Weather>
// </FS:Trish>
LLGLSLShader            gFSSkinSSSProgram; // <FS:Trish/>
LLGLSLShader            gFSGTAOHalfProgram; // <FS:Trish/> Half-resolution GTAO
// <FS:Trish> GCP: screen-space reflections
LLGLSLShader            gScreenSpaceReflTraceProgram;
LLGLSLShader            gSSRAlphaProgram;
LLGLSLShader            gSkinnedSSRAlphaProgram;
LLGLSLShader            gSSRWaterProgram;
LLGLSLShader            gHiZReduceProgram;
// </FS:Trish>
LLGLSLShader            gFSIndirectHalfProgram; // <FS:Trish/> FSRenderBentNormals, FSRenderSSGI
LLGLSLShader            gFSIndirectTemporalProgram; // <FS:Trish/>
LLGLSLShader            gDeferredPostGammaCorrectProgram;
LLGLSLShader            gLegacyPostGammaCorrectProgram;
LLGLSLShader            gExposureProgram;
LLGLSLShader            gExposureProgramNoFade;
LLGLSLShader            gLuminanceProgram;
LLGLSLShader            gFXAAProgram[4];
LLGLSLShader            gSMAAEdgeDetectProgram[4];
LLGLSLShader            gSMAABlendWeightsProgram[4];
LLGLSLShader            gSMAANeighborhoodBlendProgram[4];
LLGLSLShader            gCASProgram;
LLGLSLShader            gCASLegacyGammaProgram;
LLGLSLShader            gDeferredPostNoDoFProgram;
LLGLSLShader            gDeferredPostNoDoFNoiseProgram;
LLGLSLShader            gDeferredWLSkyProgram;
LLGLSLShader            gEnvironmentMapProgram;
LLGLSLShader            gDeferredWLCloudProgram;
LLGLSLShader            gDeferredWLSunProgram;
LLGLSLShader            gDeferredWLMoonProgram;
LLGLSLShader            gDeferredStarProgram;
LLGLSLShader            gDeferredFullbrightShinyProgram;
LLGLSLShader            gHUDFullbrightShinyProgram;
LLGLSLShader            gDeferredSkinnedFullbrightShinyProgram;
LLGLSLShader            gDeferredSkinnedFullbrightProgram;
LLGLSLShader            gDeferredSkinnedFullbrightAlphaMaskProgram;
LLGLSLShader            gDeferredSkinnedFullbrightAlphaMaskAlphaProgram;
LLGLSLShader            gNormalMapGenProgram;
LLGLSLShader            gDeferredGenBrdfLutProgram;
LLGLSLShader            gDeferredBufferVisualProgram;
// [RLVa:KB] - @setsphere
LLGLSLShader            gRlvSphereProgram;
// [/RLVa:KB]

// Deferred materials shaders
LLGLSLShader            gDeferredMaterialProgram[LLMaterial::SHADER_COUNT*2];
LLGLSLShader            gHUDPBROpaqueProgram;
LLGLSLShader            gPBRGlowProgram;
LLGLSLShader            gPBRGlowSkinnedProgram;
LLGLSLShader            gDeferredPBROpaqueProgram;
LLGLSLShader            gDeferredSkinnedPBROpaqueProgram;
LLGLSLShader            gHUDPBRAlphaProgram;
LLGLSLShader            gDeferredPBRAlphaProgram;
LLGLSLShader            gDeferredSkinnedPBRAlphaProgram;
LLGLSLShader            gDeferredPBRTerrainProgram[TERRAIN_PAINT_TYPE_COUNT];

LLGLSLShader            gGLTFPBRMetallicRoughnessProgram;

// <FS:Trish> Weighted blended order-independent transparency
LLGLSLShader            gFSWBOITCompositeProgram;
bool                    gFSAlphaWBOITShaders = false;  // the alpha shaders were built with FS_WBOIT
bool                    gFSAlphaHybridOITShaders = false; // <FS:Trish/> and with FS_HAIR, rigged and not (FSRenderAlphaHybridOIT)
bool                    gFSAlphaVBOITShaders = false;  // <FS:Trish/> and with FS_VBOIT and fsVBOITF.glsl (FSRenderAlphaVBOIT)
LLGLSLShader            gFSWBOITGlassCompositeProgram; // <FS:Trish/> FSRenderAlphaGlassScattering: the composite with FS_GLASS
// </FS:Trish>

// <FS:Trish> Coloured shadows: translucent casters into the sun cascades' colour maps
LLGLSLShader            gFSColoredShadowProgram;
LLGLSLShader            gFSSkinnedColoredShadowProgram;
LLGLSLShader            gFSColoredShadowPBRProgram;
LLGLSLShader            gFSSkinnedColoredShadowPBRProgram;
bool                    gFSColoredShadowShaders = false;    // the caster programs are built and the soften program samples the maps
// </FS:Trish>


//helper for making a rigged variant of a given shader
static bool make_rigged_variant(LLGLSLShader& shader, LLGLSLShader& riggedShader)
{
    riggedShader.mName = llformat("Skinned %s", shader.mName.c_str());
    riggedShader.mFeatures = shader.mFeatures;
    riggedShader.mFeatures.hasObjectSkinning = true;
    riggedShader.mDefines = shader.mDefines;    // NOTE: Must come before addPermutation

    riggedShader.addPermutation("HAS_SKIN", "1");
    riggedShader.mShaderFiles = shader.mShaderFiles;
    riggedShader.mShaderLevel = shader.mShaderLevel;
    riggedShader.mShaderGroup = shader.mShaderGroup;

    shader.mRiggedVariant = &riggedShader;
    return riggedShader.createShader();
}

// <FS:Trish> Coloured shadows (FSRenderColoredShadows): the programs that draw alpha-blended
// casters into the sun cascades' colour maps. Legacy prims reuse the alpha mask shadow vertex
// shader, glTF materials the glTF one; both share one fragment shader.
static void unload_fs_colored_shadow_casters()
{
    gFSColoredShadowProgram.unload();
    gFSSkinnedColoredShadowProgram.unload();
    gFSColoredShadowPBRProgram.unload();
    gFSSkinnedColoredShadowPBRProgram.unload();
    gFSColoredShadowShaders = false;
}

static bool load_fs_colored_shadow_casters(S32 shader_level)
{
    gFSColoredShadowProgram.mName = "FS Coloured Shadow Caster Shader";
    gFSColoredShadowProgram.mFeatures.mIndexedTextureChannels = LLGLSLShader::sIndexedTextureChannels;
    gFSColoredShadowProgram.mShaderFiles.clear();
    gFSColoredShadowProgram.clearPermutations();
    gFSColoredShadowProgram.mShaderFiles.push_back(make_pair("deferred/shadowAlphaMaskV.glsl", GL_VERTEX_SHADER));
    gFSColoredShadowProgram.mShaderFiles.push_back(make_pair("deferred/fsColoredShadowCasterF.glsl", GL_FRAGMENT_SHADER));
    gFSColoredShadowProgram.mShaderLevel = shader_level;
    bool success = make_rigged_variant(gFSColoredShadowProgram, gFSSkinnedColoredShadowProgram);
    success = success && gFSColoredShadowProgram.createShader();

    if (success)
    {
        gFSColoredShadowPBRProgram.mName = "FS Coloured Shadow glTF Caster Shader";
        gFSColoredShadowPBRProgram.mShaderFiles.clear();
        gFSColoredShadowPBRProgram.clearPermutations();
        gFSColoredShadowPBRProgram.mShaderFiles.push_back(make_pair("deferred/pbrShadowAlphaMaskV.glsl", GL_VERTEX_SHADER));
        gFSColoredShadowPBRProgram.mShaderFiles.push_back(make_pair("deferred/fsColoredShadowCasterF.glsl", GL_FRAGMENT_SHADER));
        gFSColoredShadowPBRProgram.mShaderLevel = shader_level;
        gFSColoredShadowPBRProgram.addPermutation("FS_PBR_CASTER", "1");
        success = make_rigged_variant(gFSColoredShadowPBRProgram, gFSSkinnedColoredShadowPBRProgram);
        success = success && gFSColoredShadowPBRProgram.createShader();
    }

    if (!success)
    {
        LL_WARNS("ShaderLoading") << "FS coloured shadow casters failed to build, coloured shadows stay off" << LL_ENDL;
        unload_fs_colored_shadow_casters();
    }
    return success;
}
// </FS:Trish>

// <FS:Trish> Vulkanstorm ec84e25cfb9: PCSS soft shadows: the deferred sun program's shadow filter
static bool use_pcss_shadows()
{
    return gSavedSettings.getBOOL("RenderShadowPCSS") && gSavedSettings.getS32("RenderShadowDetail") > 0;
}
// </FS:Trish>

// <FS:Trish> FSRenderShadowScreenFilter: the PCSS sun program with its blocker search (GL 3.3),
// its shadowUtil.glsl build and the light map blur filter the sun shadow over its penumbra on the
// screen (fsshadowscreenfilter.cpp)
static bool fs_shadow_screen_filter_built()
{
    return gSavedSettings.getBOOL("FSRenderShadowScreenFilter") && use_pcss_shadows() && gGLManager.mGLVersion >= 3.29f;
}
// </FS:Trish>

// <FS:Trish> FSRenderShadowSlopeBias: the deferred sun programs give the sun shadow lookup the
// surface's normal from the depth buffer (fsShadowSlopeF.glsl)
static void fs_add_shadow_slope_bias(LLGLSLShader& shader)
{
    if (gSavedSettings.getBOOL("FSRenderShadowSlopeBias") && gSavedSettings.getS32("RenderShadowDetail") > 0)
    {
        shader.mShaderFiles.push_back(make_pair("deferred/fsShadowSlopeF.glsl", GL_FRAGMENT_SHADER));
        shader.addPermutation("FS_SHADOW_DEPTH_SLOPE", "1");
    }
}
// </FS:Trish>

// <FS:Trish> Cloud shadows: an extra term of the deferred sun shadow, in
// fsShadowExtrasF.glsl, which joins the sun programs only while cloud shadows are on
static void add_sun_shadow_extras(LLGLSLShader& shader)
{
    static LLCachedControl<bool> cloud_shadows(gSavedSettings, "FSRenderCloudShadows", false);
    if (gSavedSettings.getS32("RenderShadowDetail") <= 0 || !cloud_shadows)
    {
        return; // the light map's sun channel is only read with sun shadows on
    }
    shader.mShaderFiles.push_back(make_pair("deferred/fsShadowExtrasF.glsl", GL_FRAGMENT_SHADER));
    if (cloud_shadows)
    {
        shader.addPermutation("FS_CLOUD_SHADOWS", "1");
    }
}
// </FS:Trish>

// <FS:Trish> Half-resolution GTAO (FSRenderGTAOHalfRes): builds the pass that evaluates GTAO
// once per 2x2 pixels (fsGTAOHalfF.glsl with the unchanged fsGTAOF.glsl) and returns the file
// the sun program links for its FS_GTAO term: the joint bilateral upsample of that pass, or the
// full-resolution GTAO when the setting is off or the pass did not build.
static std::string fs_load_gtao_half(S32 shader_level, S32 slices)
{
    static LLCachedControl<bool> half_res(gSavedSettings, "FSRenderGTAOHalfRes", false);

    gFSGTAOHalfProgram.unload();
    if (!half_res)
    {
        return "deferred/fsGTAOF.glsl";
    }

    gFSGTAOHalfProgram.mName = "FS GTAO Half Resolution";
    gFSGTAOHalfProgram.mFeatures.isDeferred = true;
    gFSGTAOHalfProgram.mShaderFiles.clear();
    gFSGTAOHalfProgram.clearPermutations();
    gFSGTAOHalfProgram.mShaderFiles.push_back(make_pair("deferred/postDeferredNoTCV.glsl", GL_VERTEX_SHADER));
    gFSGTAOHalfProgram.mShaderFiles.push_back(make_pair("deferred/fsGTAOHalfF.glsl", GL_FRAGMENT_SHADER));
    gFSGTAOHalfProgram.mShaderFiles.push_back(make_pair("deferred/fsGTAOF.glsl", GL_FRAGMENT_SHADER));
    gFSGTAOHalfProgram.addPermutation("FS_GTAO_SLICES", llformat("%d", slices));
    gFSGTAOHalfProgram.mShaderLevel = shader_level;
    if (!gFSGTAOHalfProgram.createShader())
    {
        LL_WARNS("ShaderLoading") << "FS GTAO half resolution failed to build, GTAO stays full resolution" << LL_ENDL;
        gFSGTAOHalfProgram.unload();
        return "deferred/fsGTAOF.glsl";
    }
    return "deferred/fsGTAOUpsampleF.glsl";
}
// </FS:Trish>

// <FS:Trish> Specular AA: the tunable roughness filter (fsSpecularAAF.glsl) for the G-buffer
// writers. Strength and threshold are uniforms, uploaded in updateShaderUniforms. Call before
// make_rigged_variant so the skinned copy gets the define and the file too.
static void add_specular_aa(LLGLSLShader* shader)
{
    static LLCachedControl<bool> enabled(gSavedSettings, "FSRenderSpecularAA", false);

    if (enabled)
    {
        shader->addPermutation("FS_SPECULAR_AA", "1");
        shader->mShaderFiles.push_back(make_pair("deferred/fsSpecularAAF.glsl", GL_FRAGMENT_SHADER));
    }
}
// </FS:Trish>

// <FS:Trish> Fade-in (FSRenderFadeIn): the screen-door dissolve (fsFadeInF.glsl) for the world
// G-buffer and alpha programs, never the HUD ones. Call before make_rigged_variant so the skinned
// copy gets the define and the file too.
static void add_fade_in(LLGLSLShader* shader)
{
    static LLCachedControl<bool> enabled(gSavedSettings, "FSRenderFadeIn", false);

    if (enabled)
    {
        shader->addPermutation("FS_FADE_IN", "1");
        shader->mShaderFiles.push_back(make_pair("deferred/fsFadeInF.glsl", GL_FRAGMENT_SHADER));
    }
}
// </FS:Trish>

// <FS:Trish> Terrain anti-tiling (FSRenderTerrainAntiTiling): 0 off, 1 macro variation, 2 hex tiling
static S32 fs_terrain_anti_tiling_mode()
{
    static LLCachedControl<S32> mode(gSavedSettings, "FSRenderTerrainAntiTiling", 0);
    return llclamp((S32)mode, 0, 2);
}

// Every program that links a terrain fragment shader (legacy, PBR, and the paint map bake, which links
// pbrterrainUtilF.glsl) gets the functions it calls while the global define is set
static void add_terrain_anti_tiling(LLGLSLShader* shader)
{
    if (LLGLSLShader::sGlobalDefines.count("FS_TERRAIN_ANTI_TILING"))
    {
        shader->mShaderFiles.push_back(make_pair("deferred/fsTerrainAntiTilingF.glsl", GL_FRAGMENT_SHADER));
    }
}
// </FS:Trish>

// <FS:Trish> Bicubic upsampling (FSRenderBicubicUpsample): the cubic filters of fsBicubicF.glsl for
// the programs that filter a reduced resolution buffer up (sun ray and projector light composites,
// the bloom fetch of the tone mapper) or fetch a history between texels (the projector light and sun shadow
// temporal passes; the indirect light's reads its history texel by texel now, depth-aware)
static void add_bicubic(LLGLSLShader* shader)
{
    static LLCachedControl<bool> enabled(gSavedSettings, "FSRenderBicubicUpsample", false);
    if (enabled)
    {
        shader->addPermutation("FS_BICUBIC", "1");
        shader->mShaderFiles.push_back(make_pair("deferred/fsBicubicF.glsl", GL_FRAGMENT_SHADER));
    }
}
// </FS:Trish>

// <FS:Trish> Soft particles (FSRenderSoftParticles): the depth fade (fsSoftParticlesF.glsl) for the
// programs particles are drawn with: world alpha, fullbright alpha and glow, never the rigged or HUD
// ones. Call after make_rigged_variant, so the skinned copy stays as it was.
static void add_soft_particles(LLGLSLShader* shader)
{
    if (FSSoftParticles::enabled())
    {
        shader->addPermutation("FS_SOFT_PARTICLES", "1");
        shader->mShaderFiles.push_back(make_pair("deferred/fsSoftParticlesF.glsl", GL_FRAGMENT_SHADER));
    }
}
// </FS:Trish>

// <FS:Trish> FSRenderAlphaVBOIT (fsvboit.cpp): every program that gets FS_WBOIT gets FS_VBOIT and the transmittance
// lookup (fsVBOITF.glsl) too, while loadShadersDeferred finds the setting on and the driver able. The file goes on
// once: a static program can pass its files to its rigged variant and take FS_WBOIT again after. The splat itself
// is only in the splat copies of these programs (FSVBOIT::noteSplatSource before each createShader).
static bool sFSUseVBOIT = false;
// The splat copies of those programs (FSVBOIT::splatProgram) were built: only they hold the splat's image atomics
static bool sFSVBOITSplatReady = false;
static void add_fs_vboit(LLGLSLShader& shader)
{
    if (!sFSUseVBOIT)
    {
        return;
    }
    shader.addPermutation("FS_VBOIT", "1");
    for (const auto& file : shader.mShaderFiles)
    {
        if (file.first == "deferred/fsVBOITF.glsl")
        {
            return;
        }
    }
    shader.mShaderFiles.push_back(make_pair("deferred/fsVBOITF.glsl", GL_FRAGMENT_SHADER));
}
// </FS:Trish>

// <FS:Trish> Two-pass rigged alpha (FSRenderHairTwoPass, see LLDrawPoolAlpha::renderRiggedAlphaTwoPass):
// FS_HAIR goes on the rigged world alpha shaders only. make_rigged_variant copies the defines, so the
// static shader takes it off again before it is built.
// Hybrid order-independent transparency (FSRenderAlphaHybridOIT, see LLDrawPoolAlpha::renderHybridOIT)
// needs both on every world alpha shader, rigged and not: FS_HAIR for the core and fringe split,
// FS_WBOIT for the fringe accumulation.
static bool fs_use_hair_two_pass()
{
    static LLCachedControl<bool> two_pass(gSavedSettings, "FSRenderHairTwoPass", false);
    static LLCachedControl<bool> hybrid(gSavedSettings, "FSRenderAlphaHybridOIT", false);
    return two_pass || hybrid || FSVBOIT::standalone(); // FSRenderAlphaVBOIT on its own: the hybrid's shaders
}

static bool make_rigged_variant_fs_hair(LLGLSLShader& shader, LLGLSLShader& riggedShader)
{
    const bool hair = fs_use_hair_two_pass();
    const bool hybrid = gFSAlphaHybridOITShaders;
    if (hair)
    {
        shader.addPermutation("FS_HAIR", "1");
    }
    if (hybrid)
    {   // the caller adds it back for the static shader, as without the hybrid
        shader.addPermutation("FS_WBOIT", "1");
        add_fs_vboit(shader); // <FS:Trish/> FSRenderAlphaVBOIT
    }
    bool success = make_rigged_variant(shader, riggedShader);
    FSVBOIT::noteSplatSource(riggedShader); // <FS:Trish/> FSRenderAlphaVBOIT: its splat copy, with the hybrid OIT
    if (hair && !hybrid)
    {
        shader.removePermutation("FS_HAIR");
    }
    if (hybrid)
    {
        shader.removePermutation("FS_WBOIT");
        shader.removePermutation("FS_VBOIT"); // <FS:Trish/> FSRenderAlphaVBOIT
    }
    return success;
}
// </FS:Trish>

static void add_common_permutations(LLGLSLShader* shader)
{
    static LLCachedControl<bool> emissive(gSavedSettings, "RenderEnableEmissiveBuffer", false);

    if (emissive)
    {
        shader->addPermutation("HAS_EMISSIVE", "1");
    }
}

// <FS:Trish> Avatar skin lighting in the deferred light passes (fsSkinUtil.glsl), on the avatar
// marking of FSRenderSkinSSS. sun: the sun light program (softenLightF.glsl); otherwise a local
// light program. Each takes the options it implements; with none of them on, the program is
// built exactly as before. Tunables are uniforms (fs_bind_skin_lighting in pipeline.cpp).
static void fs_add_skin_lighting(LLGLSLShader& shader, bool sun)
{
    static LLCachedControl<bool> dual_spec(gSavedSettings, "FSRenderSkinDualSpecular", false);
    static LLCachedControl<bool> warm_shadows(gSavedSettings, "FSRenderSkinWarmShadows", false);
    static LLCachedControl<bool> trans_local(gSavedSettings, "FSRenderSkinTranslucencyLocal", false);
    static LLCachedControl<bool> sheen(gSavedSettings, "FSRenderSkinSheen", false);
    static LLCachedControl<bool> detect_material(gSavedSettings, "FSRenderSkinDetectMaterial", false);
    if (!LLGLSLShader::sGlobalDefines.count("FS_SKIN_SSS"))
    {
        return;
    }

    bool any = false;
    if (dual_spec)
    {
        shader.addPermutation("FS_SKIN_DUAL_SPEC", "1"); // sun and local lights
        any = true;
    }
    if (warm_shadows && sun)
    {
        shader.addPermutation("FS_SKIN_WARM_SHADOWS", "1"); // ambient occlusion and the sun's shadow
        any = true;
    }
    if (trans_local && !sun)
    {
        shader.addPermutation("FS_SKIN_TRANS_LOCAL", "1"); // light through thin skin from behind
        any = true;
    }
    if (sheen && sun)
    {
        shader.addPermutation("FS_SKIN_SHEEN", "1"); // rim sheen from the sun and the ambient light
        any = true;
    }
    if (!any)
    {
        return;
    }
    shader.addPermutation("FS_SKIN_LIGHTING", "1");
    if (detect_material)
    {
        shader.addPermutation("FS_SKIN_DETECT_MATERIAL", "1");
    }
    shader.mShaderFiles.push_back(make_pair("deferred/fsSkinUtil.glsl", GL_FRAGMENT_SHADER));
}
// </FS:Trish>

// <FS:Trish> Projector shadow slots past the first two (FSRenderSpotShadowCount above 2) are
// sampled by the projector programs themselves, see fsSpotShadowExtraF.glsl. At the stock two the
// programs are built exactly as before.
// With PCSS (RenderShadowPCSS) the extra slots take the same contact hardening filter as the
// first two: PCSS_SHADOW links the PCSS build of shadowUtil.glsl, and FS_SPOT_PCSS_FETCH mirrors
// the GL 3.3 condition under which that build has PCSS_SHADOW_FETCH (loadBasicShaders).
// Coloured projector shadows (FSRenderColoredShadows and FSRenderColoredShadowsProjectors) link
// fsSpotColoredShadowF.glsl (FS_SPOT_COLORED_SHADOW). With all of them off, nothing is added.
static void fs_add_spot_shadow_extra(LLGLSLShader& shader)
{
    static LLCachedControl<S32> spot_shadow_count(gSavedSettings, "FSRenderSpotShadowCount", 2);
    static LLCachedControl<bool> colored_shadows(gSavedSettings, "FSRenderColoredShadows", false);
    static LLCachedControl<bool> colored_projectors(gSavedSettings, "FSRenderColoredShadowsProjectors", false);
    const bool spot_shadows = gSavedSettings.getS32("RenderShadowDetail") > 1;
    if (spot_shadows && spot_shadow_count > 2)
    {
        shader.addPermutation("FS_SPOT_SHADOW_EXTRA", "1");
        shader.mShaderFiles.push_back(make_pair("deferred/fsSpotShadowExtraF.glsl", GL_FRAGMENT_SHADER));
        if (use_pcss_shadows())
        {
            shader.addPermutation("PCSS_SHADOW", "1");
            if (gGLManager.mGLVersion >= 3.29f)
            {
                shader.addPermutation("FS_SPOT_PCSS_FETCH", "1");
            }
        }
    }
    if (spot_shadows && colored_shadows && colored_projectors)
    {
        shader.addPermutation("FS_SPOT_COLORED_SHADOW", "1");
        shader.mShaderFiles.push_back(make_pair("deferred/fsSpotColoredShadowF.glsl", GL_FRAGMENT_SHADER));
    }
}
// </FS:Trish>


// <FS:Trish> Shadow maps of the local point lights (FSRenderLocalLightShadows): the local light
// programs look up the light's map (fsPointShadowMapF.glsl). Not the batched point lights: a light
// with a map is drawn by the stock light volume instead.
static void fs_add_local_light_shadows(LLGLSLShader& shader)
{
    if (FSPointLightShadows::wantedByShaders())
    {
        shader.addPermutation("FS_POINT_SHADOW_MAP", "1");
        shader.addPermutation("FS_LLS_MAX", llformat("%d", (S32)FSPointLightShadows::MAX_LIGHTS));
        shader.mShaderFiles.push_back(make_pair("deferred/fsPointShadowMapF.glsl", GL_FRAGMENT_SHADER));
    }
}

// Takes out what fs_add_local_light_shadows put in, to build the program again without it
static void fs_remove_local_light_shadows(LLGLSLShader& shader)
{
    shader.removePermutation("FS_POINT_SHADOW_MAP");
    shader.removePermutation("FS_LLS_MAX");
    auto& files = shader.mShaderFiles;
    files.erase(std::remove_if(files.begin(), files.end(),
                               [](const std::pair<std::string, GLenum>& file) { return file.first == "deferred/fsPointShadowMapF.glsl"; }),
                files.end());
}
// </FS:Trish>

static bool make_gltf_variant(LLGLSLShader& shader, LLGLSLShader& variant, bool alpha_blend, bool rigged, bool unlit, bool multi_uv, bool use_sun_shadow)
{
    variant.mName = shader.mName.c_str();
    variant.mFeatures = shader.mFeatures;
    variant.mShaderFiles = shader.mShaderFiles;
    variant.mShaderLevel = shader.mShaderLevel;
    variant.mShaderGroup = shader.mShaderGroup;

    variant.mDefines = shader.mDefines;    // NOTE: Must come before addPermutation

    U32 node_size = 16 * 3;
    U32 max_nodes = gGLManager.mMaxUniformBlockSize / node_size;
    variant.addPermutation("MAX_NODES_PER_GLTF_OBJECT", std::to_string(max_nodes));

    U32 material_size = 16 * 12;
    U32 max_materials = gGLManager.mMaxUniformBlockSize / material_size;
    LLGLSLShader::sMaxGLTFMaterials = max_materials;

    variant.addPermutation("MAX_MATERIALS_PER_GLTF_OBJECT", std::to_string(max_materials));

    U32 max_vec4s = gGLManager.mMaxUniformBlockSize / 16;
    variant.addPermutation("MAX_UBO_VEC4S", std::to_string(max_vec4s));

    if (rigged)
    {
        variant.addPermutation("HAS_SKIN", "1");
    }

    if (unlit)
    {
        variant.addPermutation("UNLIT", "1");
    }

    if (multi_uv)
    {
        variant.addPermutation("MULTI_UV", "1");
    }

    if (alpha_blend)
    {
        variant.addPermutation("ALPHA_BLEND", "1");

        variant.mFeatures.calculatesLighting = false;
        variant.mFeatures.hasLighting = false;
        variant.mFeatures.isAlphaLighting = true;
        variant.mFeatures.hasSrgb = true;
        variant.mFeatures.calculatesAtmospherics = true;
        variant.mFeatures.hasAtmospherics = true;
        variant.mFeatures.hasGamma = true;
        variant.mFeatures.hasShadows = use_sun_shadow;
        variant.mFeatures.isDeferred = true; // include deferredUtils
        variant.mFeatures.hasReflectionProbes = true;

        if (use_sun_shadow)
        {
            variant.addPermutation("HAS_SUN_SHADOW", "1");
        }

        bool success = variant.createShader();
        llassert(success);

        // Alpha Shader Hack
        // See: LLRender::syncMatrices()
        variant.mFeatures.calculatesLighting = true;
        variant.mFeatures.hasLighting = true;

        return success;
    }
    else
    {
        return variant.createShader();
    }
}

static bool make_gltf_variants(LLGLSLShader& shader, bool use_sun_shadow)
{
    shader.mFeatures.mGLTF = true;
    shader.mGLTFVariants.resize(LLGLSLShader::NUM_GLTF_VARIANTS);

    for (U32 i = 0; i < LLGLSLShader::NUM_GLTF_VARIANTS; ++i)
    {
        bool alpha_blend = i & LLGLSLShader::GLTFVariant::ALPHA_BLEND;
        bool rigged = i & LLGLSLShader::GLTFVariant::RIGGED;
        bool unlit = i & LLGLSLShader::GLTFVariant::UNLIT;
        bool multi_uv = i & LLGLSLShader::GLTFVariant::MULTI_UV;

        if (!make_gltf_variant(shader, shader.mGLTFVariants[i], alpha_blend, rigged, unlit, multi_uv, use_sun_shadow))
        {
            return false;
        }
    }

    return true;
}

#ifdef SHOW_ASSERT
// return true if there are no redundant shaders in the given vector
// also checks for redundant variants
static bool no_redundant_shaders(const std::vector<LLGLSLShader*>& shaders)
{
    std::set<std::string> names;
    for (LLGLSLShader* shader : shaders)
    {
        if (names.find(shader->mName) != names.end())
        {
            LL_WARNS("Shader") << "Redundant shader: " << shader->mName << LL_ENDL;
            return false;
        }
        names.insert(shader->mName);

        if (shader->mRiggedVariant)
        {
            if (names.find(shader->mRiggedVariant->mName) != names.end())
            {
                LL_WARNS("Shader") << "Redundant shader: " << shader->mRiggedVariant->mName << LL_ENDL;
                return false;
            }
            names.insert(shader->mRiggedVariant->mName);
        }
    }
    return true;
}
#endif


LLViewerShaderMgr::LLViewerShaderMgr() :
    mShaderLevel(SHADER_COUNT, 0),
    mMaxAvatarShaderLevel(0)
{
}

LLViewerShaderMgr::~LLViewerShaderMgr()
{
    mShaderLevel.clear();
    mShaderList.clear();
}

void LLViewerShaderMgr::finalizeShaderList()
{
    //ONLY shaders that need WL Param management should be added here
    mShaderList.push_back(&gAvatarProgram);
    mShaderList.push_back(&gWaterProgram);
    mShaderList.push_back(&gImpostorProgram);
    mShaderList.push_back(&gObjectBumpProgram);
    mShaderList.push_back(&gObjectFullbrightAlphaMaskProgram);
    mShaderList.push_back(&gObjectAlphaMaskNoColorProgram);
    mShaderList.push_back(&gUnderWaterProgram);
    mShaderList.push_back(&gDeferredSunProgram);
    mShaderList.push_back(&gDeferredSunProbeProgram);
    mShaderList.push_back(&gHazeProgram);
    mShaderList.push_back(&gFSVolumetricFogInjectProgram); // <FS:Trish/> FSRenderVolumetricFog: lit like the haze
    mShaderList.push_back(&gFSAerialPerspectiveBakeProgram); // <FS:Trish/> FSRenderAerialPerspectiveLUT: the haze's own values
    mShaderList.push_back(&gHazeWaterProgram);
    mShaderList.push_back(&gDeferredSoftenProgram);
    mShaderList.push_back(&gDeferredAlphaProgram);
    mShaderList.push_back(&gHUDAlphaProgram);
    mShaderList.push_back(&gDeferredAlphaImpostorProgram);
    mShaderList.push_back(&gDeferredFullbrightProgram);
    mShaderList.push_back(&gHUDFullbrightProgram);
    mShaderList.push_back(&gDeferredFullbrightAlphaMaskProgram);
    mShaderList.push_back(&gHUDFullbrightAlphaMaskProgram);
    mShaderList.push_back(&gDeferredFullbrightAlphaMaskAlphaProgram);
    mShaderList.push_back(&gHUDFullbrightAlphaMaskAlphaProgram);
    mShaderList.push_back(&gDeferredFullbrightShinyProgram);
    mShaderList.push_back(&gHUDFullbrightShinyProgram);
    mShaderList.push_back(&gDeferredEmissiveProgram);
    mShaderList.push_back(&gDeferredAvatarEyesProgram);
    mShaderList.push_back(&gDeferredAvatarAlphaProgram);
    mShaderList.push_back(&gEnvironmentMapProgram);
    mShaderList.push_back(&gDeferredWLSkyProgram);
    mShaderList.push_back(&gDeferredWLCloudProgram);
    mShaderList.push_back(&gDeferredWLMoonProgram);
    mShaderList.push_back(&gDeferredWLSunProgram);
    mShaderList.push_back(&gDeferredPBRAlphaProgram);
    mShaderList.push_back(&gHUDPBRAlphaProgram);
    mShaderList.push_back(&gDeferredPostTonemapProgram);
    mShaderList.push_back(&gNoPostTonemapProgram);
    mShaderList.push_back(&gDeferredPostTonemapGammaCorrectProgram);
    mShaderList.push_back(&gNoPostTonemapGammaCorrectProgram);
    mShaderList.push_back(&gDeferredPostTonemapLegacyGammaCorrectProgram);
    mShaderList.push_back(&gNoPostTonemapLegacyGammaCorrectProgram);
    mShaderList.push_back(&gCASLegacyGammaProgram);
    mShaderList.push_back(&gDeferredPostGammaCorrectProgram); // for gamma
    mShaderList.push_back(&gLegacyPostGammaCorrectProgram);
    mShaderList.push_back(&gDeferredDiffuseProgram);
    mShaderList.push_back(&gDeferredBumpProgram);
    mShaderList.push_back(&gDeferredPBROpaqueProgram);
    // <ID:VolumetricClouds>
    if (IDVolumetricClouds::isSupported())
    {
        mShaderList.push_back(&gIDCloudsProgram);
        mShaderList.push_back(&gIDCloudsFastProgram);
        mShaderList.push_back(&gIDCloudsCompositeProgram);
        mShaderList.push_back(&gIDCloudsFroxelProgram);
    }
    // </ID:VolumetricClouds>

    if (gSavedSettings.getBOOL("GLTFEnabled"))
    {
        mShaderList.push_back(&gGLTFPBRMetallicRoughnessProgram);
    }

    mShaderList.push_back(&gDeferredAvatarProgram);
    mShaderList.push_back(&gDeferredTerrainProgram);

    for (U32 paint_type = 0; paint_type < TERRAIN_PAINT_TYPE_COUNT; ++paint_type)
    {
        mShaderList.push_back(&gDeferredPBRTerrainProgram[paint_type]);
    }

    mShaderList.push_back(&gDeferredDiffuseAlphaMaskProgram);
    mShaderList.push_back(&gDeferredNonIndexedDiffuseAlphaMaskProgram);
    mShaderList.push_back(&gDeferredTreeProgram);
    mShaderList.push_back(&gFSSkinSSSProgram); // <FS:Trish/> Skin SSS reads the sky's sun and ambient
    // <ID:Weather>
    mShaderList.push_back(&gIDRainProgram);
    mShaderList.push_back(&gIDRainSplashProgram);
    mShaderList.push_back(&gIDRainFarProgram);
    mShaderList.push_back(&gIDDebrisProgram);
    // </ID:Weather>

    // make sure there are no redundancies
    llassert(no_redundant_shaders(mShaderList));
}

// static
LLViewerShaderMgr * LLViewerShaderMgr::instance()
{
    if(NULL == sInstance)
    {
        sInstance = new LLViewerShaderMgr();
    }

    return static_cast<LLViewerShaderMgr*>(sInstance);
}

// static
void LLViewerShaderMgr::releaseInstance()
{
    if (sInstance != NULL)
    {
        delete sInstance;
        sInstance = NULL;
    }
}

void LLViewerShaderMgr::initAttribsAndUniforms(void)
{
    if (mReservedAttribs.empty())
    {
        LLShaderMgr::initAttribsAndUniforms();
    }
}


//============================================================================
// Set Levels

S32 LLViewerShaderMgr::getShaderLevel(S32 type)
{
    return mShaderLevel[type];
}

//============================================================================
// Shader Management

// <FS:Trish>
// Hash sorted relative names and contents, including shared GLSL helpers. Run once
// per reload so same-version developer edits cannot reuse stale program binaries.
static bool hashShaderSources(HBXXH128& hash, const std::string& root, const std::string& relative = "")
{
    const std::string directory = root + relative;
    if (!LLFile::isdir(directory))
    {
        return false;
    }
    LLDirIterator iterator(directory, "*");
    std::vector<std::string> names;
    std::string name;
    while (iterator.next(name))
    {
        if (name != "." && name != "..")
        {
            names.push_back(name);
        }
    }
    std::sort(names.begin(), names.end());
    for (const auto& entry : names)
    {
        const std::string path = directory + entry;
        if (LLFile::isdir(path))
        {
            if (!hashShaderSources(hash, root, relative + entry + "/"))
            {
                return false;
            }
        }
        else if (entry.size() >= 5 && entry.compare(entry.size() - 5, 5, ".glsl") == 0)
        {
            LLFILE* file = LLFile::fopen(path, LLFILE_MODE("rb"));
            if (!file)
            {
                return false;
            }
            hash.update(relative + entry);
            char buffer[8192];
            size_t count;
            while ((count = fread(buffer, 1, sizeof(buffer), file)) > 0)
            {
                hash.update(buffer, count);
            }
            const bool failed = ferror(file) != 0;
            fclose(file);
            if (failed)
            {
                return false;
            }
        }
    }
    return true;
}
// </FS:Trish>

// <FS:Trish> A required shader phase failed: when a shader option changed since the last good load
// (or, at startup, an FS shader option is on), some drivers (e.g. AMD) may reject its code. Put
// those options back and let the caller load everything again, instead of exiting. Returns true
// when the caller should retry; each retry reverts more, so this ends.
static bool fsRecoverFromShaderFailure(const char* phase)
{
    // <ID:Weather>
    if (idWeatherFogShaderFailed())
    {
        return true;
    }
    // </ID:Weather>
    return fs_revert_shader_settings_after_failure(phase);
}
// </FS:Trish>

void LLViewerShaderMgr::setShaders()
{
    LL_PROFILE_ZONE_SCOPED;
    //setShaders might be called redundantly by gSavedSettings, so return on reentrance
    static bool reentrance = false;

    if (!gPipeline.mInitialized || !sInitialized || reentrance || sSkipReload)
    {
        return;
    }

    FSSettingsTuner::noteShaderReload(); // <FS:Trish/> its frames and what it changes are not the scene's cost
    mShaderList.clear();

    if (!gGLManager.mHasRequirements)
    {
        // Viewer will show 'hardware requirements' warning later
        LL_INFOS("ShaderLoading") << "Not supported hardware/software" << LL_ENDL;
        return;
    }

    // <FS:Trish> With the render thread on, load with the GL context on this thread: nearly every
    // call of a shader load returns a value, and each would wait for the render thread (~0.4 s a reload)
    FSGLStream::DirectScope fs_direct_gl;
    // </FS:Trish>

    // <FS:Trish> Parallel shader compile and load timing (one log line at the end)
    static LLCachedControl<bool> fs_parallel_compile(gSavedSettings, "FSPerfParallelShaderCompile", false);
    fsBeginLoadStats(fs_parallel_compile);
    // </FS:Trish>

    {
        static LLCachedControl<bool> shader_cache_enabled(gSavedSettings, "RenderShaderCacheEnabled", true);
        // <FS:Trish>
        // static LLUUID old_cache_version;
        // static LLUUID current_cache_version;
        // if (current_cache_version.isNull())
        LLUUID old_cache_version;
        LLUUID current_cache_version;
        bool sources_read = false;
        // </FS:Trish>
        {
            HBXXH128 hash_obj;
            hash_obj.update(LLVersionInfo::instance().getVersion());
            // <FS:Trish>
            // Program binaries are driver-specific.  Do not reuse binaries
            // after an OpenGL driver update even when the viewer version is
            // unchanged.
            hash_obj.update(gGLManager.mDriverVersionVendorString);
            sources_read = hashShaderSources(hash_obj,
                gDirUtilp->getExpandedFilename(LL_PATH_APP_SETTINGS, "shaders") + "/");
            // </FS:Trish>
            current_cache_version = hash_obj.digest();

            old_cache_version = LLUUID(gSavedSettings.getString("RenderShaderCacheVersion"));
            gSavedSettings.setString("RenderShaderCacheVersion", current_cache_version.asString());
        }

        // <FS:Trish>
        // initShaderCache(
        //     shader_cache_enabled,
        bool use_shader_cache = shader_cache_enabled && sources_read;
#if LL_WINDOWS
        use_shader_cache = use_shader_cache &&
            !(gGLManager.mIsAMD && gSavedSettings.getBOOL("RenderAMDDisableShaderCache"));
#endif
        LL_INFOS("ShaderLoading") << "Shader binary cache enabled: " << use_shader_cache << LL_ENDL;
        // </FS:Trish>
        initShaderCache(
            // <FS:Trish>
            use_shader_cache,
            // </FS:Trish>
            old_cache_version,
            current_cache_version,
            LLAppViewer::instance()->isSecondInstance());
    }

    static LLCachedControl<U32> max_texture_index(gSavedSettings, "RenderMaxTextureIndex", 16);

    // when using indexed texture rendering, leave some texture units available for shadow and reflection maps
    static LLCachedControl<S32> reserved_texture_units(gSavedSettings, "RenderReservedTextureIndices", 14);

    LLGLSLShader::sIndexedTextureChannels = 4;
        //llclamp<S32>(max_texture_index, 1, gGLManager.mNumTextureImageUnits-reserved_texture_units);

    reentrance = true;

    // Make sure the compiled shader map is cleared before we recompile shaders.
    mVertexShaderObjects.clear();
    mFragmentShaderObjects.clear();

    initAttribsAndUniforms();
    gPipeline.releaseGLBuffers();

    unloadShaders();

    LLPipeline::sRenderGlow = gSavedSettings.getBOOL("RenderGlow");
    LLPipeline::RenderAvatarCloth = gSavedSettings.getBOOL("RenderAvatarCloth");
    LLPipeline::sRenderTransparentWater = gSavedSettings.getBOOL("RenderTransparentWater");

    if (gViewerWindow)
    {
        gViewerWindow->setCursor(UI_CURSOR_WAIT);
    }

    // Shaders
    LL_INFOS("ShaderLoading") << "\n~~~~~~~~~~~~~~~~~~\n Loading Shaders:\n~~~~~~~~~~~~~~~~~~" << LL_ENDL;
    LL_INFOS("ShaderLoading") << llformat("Using GLSL %d.%d", gGLManager.mGLSLVersionMajor, gGLManager.mGLSLVersionMinor) << LL_ENDL;

    for (S32 i = 0; i < SHADER_COUNT; i++)
    {
        mShaderLevel[i] = 0;
    }
    mMaxAvatarShaderLevel = 0;

    LLVertexBuffer::unbind();

    llassert((gGLManager.mGLSLVersionMajor > 1 || gGLManager.mGLSLVersionMinor >= 10));


    S32 light_class = 3;
    S32 interface_class = 2;
    S32 env_class = 2;
    S32 obj_class = 2;
    S32 effect_class = 2;
    S32 wl_class = 2;
    S32 water_class = 3;
    S32 deferred_class = 3;

    // Trigger a full rebuild of the fallback skybox / cubemap if we've toggled windlight shaders
    if (!wl_class || (mShaderLevel[SHADER_WINDLIGHT] != wl_class && gSky.mVOSkyp.notNull()))
    {
        gSky.mVOSkyp->forceSkyUpdate();
    }

    // Load lighting shaders
    mShaderLevel[SHADER_LIGHTING] = light_class;
    mShaderLevel[SHADER_INTERFACE] = interface_class;
    mShaderLevel[SHADER_ENVIRONMENT] = env_class;
    mShaderLevel[SHADER_WATER] = water_class;
    mShaderLevel[SHADER_OBJECT] = obj_class;
    mShaderLevel[SHADER_EFFECT] = effect_class;
    mShaderLevel[SHADER_WINDLIGHT] = wl_class;
    mShaderLevel[SHADER_DEFERRED] = deferred_class;

    // <FS:Trish> Parallel shader compile: each load phase is one batch
    //std::string shader_name = loadBasicShaders();
    std::string shader_name;
    fsRunBatched([&]() { shader_name = loadBasicShaders(); return shader_name.empty(); });
    // </FS:Trish>
    if (shader_name.empty())
    {
        LL_INFOS("Shader") << "Loaded basic shaders." << LL_ENDL;
    }
    else
    {
        // "ShaderLoading" and "Shader" need to be logged
        LL_WARNS("Shader") << "Failed loading basic shaders.  Retrying with increased log level..." << LL_ENDL;

        LLError::ELevel lvl = LLError::getDefaultLevel();
        LLError::setDefaultLevel(LLError::LEVEL_DEBUG);
        loadBasicShaders();
        LLError::setDefaultLevel(lvl);
        gGLManager.printGLInfoString();
        // <ID:Weather>
        if (idWeatherFogShaderFailed())
        {
            reentrance = false;
            setShaders();
            return;
        }
        // </ID:Weather>
        LL_ERRS() << "Unable to load basic shader " << shader_name << ", verify graphics driver installed and current." << LL_ENDL;
        reentrance = false; // For hygiene only, re-try probably helps nothing
        return;
    }

    // <FS:Trish> As upstream: a phase that fails is warned about and the viewer carries on (it was made fatal, unintended)
    //gPipeline.mShadersLoaded = false;
    gPipeline.mShadersLoaded = true;
    // </FS:Trish>

    // <FS:Trish> Parallel shader compile
    //bool loaded = loadShadersWater();
    bool loaded = fsRunBatched([this]() { return loadShadersWater(); });
    // </FS:Trish>

    if (loaded)
    {
        LL_INFOS() << "Loaded water shaders." << LL_ENDL;
    }
    else
    {
        // <FS:Trish> Shader settings revert on a failed load: retry without the new options rather than exit
        if (fsRecoverFromShaderFailure("water"))
        {
            reentrance = false;
            setShaders();
            return;
        }
        // </FS:Trish>
        // <FS:Trish> a warning, as upstream (made fatal, unintended)
        //LL_ERRS("Shader") << "Failed to load required water shaders. See preceding shader compilation/link errors." << LL_ENDL;
        LL_WARNS() << "Failed to load water shaders." << LL_ENDL;
        llassert(loaded);
        // </FS:Trish>
    }

    if (loaded)
    {
        // <FS:Trish> Parallel shader compile
        //loaded = loadShadersEffects();
        loaded = fsRunBatched([this]() { return loadShadersEffects(); });
        // </FS:Trish>
        if (loaded)
        {
            LL_INFOS() << "Loaded effects shaders." << LL_ENDL;
        }
        else
        {
            // <FS:Trish> Shader settings revert on a failed load: retry without the new options rather than exit
            if (fsRecoverFromShaderFailure("effects"))
            {
                reentrance = false;
                setShaders();
                return;
            }
            // </FS:Trish>
            // <FS:Trish> a warning, as upstream (made fatal, unintended)
            //LL_ERRS("Shader") << "Failed to load required effects shaders. See preceding shader compilation/link errors." << LL_ENDL;
            LL_WARNS() << "Failed to load effects shaders." << LL_ENDL;
            llassert(loaded);
            // </FS:Trish>
        }
    }

    if (loaded)
    {
        // <FS:Trish> Parallel shader compile
        //loaded = loadShadersInterface();
        loaded = fsRunBatched([this]() { return loadShadersInterface(); });
        // </FS:Trish>
        if (loaded)
        {
            LL_INFOS() << "Loaded interface shaders." << LL_ENDL;
        }
        else
        {
            // <FS:Trish> Shader settings revert on a failed load: retry without the new options rather than exit
            if (fsRecoverFromShaderFailure("interface"))
            {
                reentrance = false;
                setShaders();
                return;
            }
            // </FS:Trish>
            // <FS:Trish> a warning, as upstream (made fatal, unintended)
            //LL_ERRS("Shader") << "Failed to load required interface shaders. See preceding shader compilation/link errors." << LL_ENDL;
            LL_WARNS() << "Failed to load interface shaders." << LL_ENDL;
            llassert(loaded);
            // </FS:Trish>
        }
    }

    if (loaded)
    {
        // Load max avatar shaders to set the max level
        mShaderLevel[SHADER_AVATAR] = 3;
        mMaxAvatarShaderLevel = 3;

        // <FS:Trish> Parallel shader compile
        //if (loadShadersObject())
        if (fsRunBatched([this]() { return loadShadersObject(); }))
        // </FS:Trish>
        { //hardware skinning is enabled and rigged attachment shaders loaded correctly
            // cloth is a class3 shader
            constexpr S32 avatar_class = 1;

            // Set the actual level
            mShaderLevel[SHADER_AVATAR] = avatar_class;

            // <FS:Trish> Parallel shader compile
            //loaded = loadShadersAvatar();
            loaded = fsRunBatched([this]() { return loadShadersAvatar(); });
            // </FS:Trish>
            // <FS:Trish>
            if (!loaded)
            {
            // </FS:Trish>
                // <FS:Trish> Shader settings revert on a failed load: retry without the new options rather than exit
                if (fsRecoverFromShaderFailure("avatar"))
                {
                    reentrance = false;
                    setShaders();
                    return;
                }
                // </FS:Trish>
                // <FS:Trish> a warning, as upstream's llassert (made fatal, unintended)
                //LL_ERRS("Shader") << "Failed to load required avatar shaders. See preceding shader compilation/link errors." << LL_ENDL;
                LL_WARNS("Shader") << "Failed to load avatar shaders." << LL_ENDL;
                llassert(loaded);
                // </FS:Trish>
            // <FS:Trish>
            }
            // </FS:Trish>
        }
        else
        {
            // SHOULD NOT BE POSSIBLE
            // Hardware skinning not possible, neither is deferred rendering
            // but both are a hard requirement, viewer will crash without them
            // <FS:Trish> Shader settings revert on a failed load: retry without the new options rather than exit
            if (fsRecoverFromShaderFailure("object"))
            {
                reentrance = false;
                setShaders();
                return;
            }
            // </FS:Trish>
            LL_ERRS() << "Failed to load object shaders, cannot continue." << LL_ENDL;
        }
    }

    llassert(loaded);
    // <FS:Trish> Parallel shader compile
    //loaded = loaded && loadShadersDeferred();
    // A failed batch runs the phase again: drop the material programs it listed the first time
    const size_t fs_list_size = mShaderList.size();
    loaded = loaded && fsRunBatched([this, fs_list_size]() { mShaderList.resize(fs_list_size); return loadShadersDeferred(); });
    // </FS:Trish>
    // <FS:Trish>
    if (!loaded)
    {
    // </FS:Trish>
        // <FS:Trish> Shader settings revert on a failed load: retry without the new options rather than exit
        if (fsRecoverFromShaderFailure("deferred"))
        {
            reentrance = false;
            setShaders();
            return;
        }
        // </FS:Trish>
        // <FS:Trish> a warning, as upstream's llassert, and on (made fatal, unintended)
        //LL_ERRS("Shader") << "Failed to load required deferred shaders. See preceding shader compilation/link errors." << LL_ENDL;
        //reentrance = false;
        //return;
        LL_WARNS("Shader") << "Failed to load deferred shaders." << LL_ENDL;
        llassert(loaded);
        // </FS:Trish>
    // <FS:Trish>
    }
    gPipeline.mShadersLoaded = true;
    // </FS:Trish>
    // <FS:Trish> shader settings revert on a failed load: only a load that worked marks the settings good
    //fs_shader_load_succeeded();
    if (loaded)
    {
        fs_shader_load_succeeded();
    }
    // </FS:Trish>

    if (!LLAppViewer::instance()->isSecondInstance())
    {
        persistShaderCacheMetadata();
    }

    if (gViewerWindow)
    {
        gViewerWindow->setCursor(UI_CURSOR_ARROW);
    }
    gPipeline.createGLBuffers();

    finalizeShaderList();

    // <FS:Trish> FSRenderAlphaCoverage: the shadow casters aren't in mShaderList
    if (LLGLSLShader::sGlobalDefines.count("FS_ALPHA_COVERAGE"))
    {
        fsMarkAllUniformsDirty();
    }
    // </FS:Trish>

    fsEndLoadStats(); // <FS:Trish/>

    reentrance = false;
}

void LLViewerShaderMgr::unloadShaders()
{
    fsGDDReleaseGL(); // <FS:Trish/> FSPerfGPUDrivenDraws arenas
    FSSkinPaletteBuffer::release(); // <FS:Trish/> FSPerfRiggedPaletteBuffer
    FSSkinOnce::release(); // <FS:Trish/> FSRenderSkinOnce
    while (!LLGLSLShader::sInstances.empty())
    {
        LLGLSLShader* shader = *(LLGLSLShader::sInstances.begin());
        shader->unload();
    }

    mShaderLevel[SHADER_LIGHTING] = 0;
    mShaderLevel[SHADER_OBJECT] = 0;
    mShaderLevel[SHADER_AVATAR] = 0;
    mShaderLevel[SHADER_ENVIRONMENT] = 0;
    mShaderLevel[SHADER_WATER] = 0;
    mShaderLevel[SHADER_INTERFACE] = 0;
    mShaderLevel[SHADER_EFFECT] = 0;
    mShaderLevel[SHADER_WINDLIGHT] = 0;

    gPipeline.mShadersLoaded = false;
}

std::string LLViewerShaderMgr::loadBasicShaders()
{
    // Load basic dependency shaders first
    // All of these have to load for any shaders to function

    S32 sum_lights_class = 3;

#if LL_DARWIN
    // Work around driver crashes on older Macs when using deferred rendering
    // NORSPEC-59
    //
    if (gGLManager.mIsMobileGF)
        sum_lights_class = 3;
#endif

    // Use the feature table to mask out the max light level to use.  Also make sure it's at least 1.
    S32 max_light_class = gSavedSettings.getS32("RenderShaderLightingMaxLevel");
    sum_lights_class = llclamp(sum_lights_class, 1, max_light_class);

    // Load the Basic Vertex Shaders at the appropriate level.
    // (in order of shader function call depth for reference purposes, deepest level first)

    vector< pair<string, S32> > shaders;
    shaders.push_back( make_pair( "windlight/atmosphericsVarsV.glsl",       mShaderLevel[SHADER_WINDLIGHT] ) );
    shaders.push_back( make_pair( "windlight/atmosphericsHelpersV.glsl",    mShaderLevel[SHADER_WINDLIGHT] ) );
    shaders.push_back( make_pair( "lighting/lightFuncV.glsl",               mShaderLevel[SHADER_LIGHTING] ) );
    shaders.push_back( make_pair( "lighting/sumLightsV.glsl",               sum_lights_class ) );
    shaders.push_back( make_pair( "lighting/lightV.glsl",                   mShaderLevel[SHADER_LIGHTING] ) );
    shaders.push_back( make_pair( "lighting/lightFuncSpecularV.glsl",       mShaderLevel[SHADER_LIGHTING] ) );
    shaders.push_back( make_pair( "lighting/sumLightsSpecularV.glsl",       sum_lights_class ) );
    shaders.push_back( make_pair( "lighting/lightSpecularV.glsl",           mShaderLevel[SHADER_LIGHTING] ) );
    shaders.push_back( make_pair( "windlight/atmosphericsFuncs.glsl",       mShaderLevel[SHADER_WINDLIGHT] ) );
    shaders.push_back( make_pair( "windlight/atmosphericsV.glsl",           mShaderLevel[SHADER_WINDLIGHT] ) );
    shaders.push_back( make_pair( "environment/srgbF.glsl",                 1 ) );
    shaders.push_back( make_pair( "avatar/avatarSkinV.glsl",                1 ) );
    shaders.push_back( make_pair( "avatar/objectSkinV.glsl",                1 ) );
    shaders.push_back( make_pair( "deferred/textureUtilV.glsl",             1 ) );
    if (gGLManager.mGLSLVersionMajor >= 2 || gGLManager.mGLSLVersionMinor >= 30)
    {
        shaders.push_back( make_pair( "objects/indexedTextureV.glsl",           1 ) );
    }
    shaders.push_back( make_pair( "objects/nonindexedTextureV.glsl",        1 ) );

    std::map<std::string, std::string> attribs;
    attribs["MAX_JOINTS_PER_MESH_OBJECT"] =
        std::to_string(LLSkinningUtil::getMaxJointCount());

    // <FS:Trish> FSPerfRiggedPaletteBuffer: rigged programs read their joint palette from the
    // FSSkinPalette uniform block (fsskinpalettebuffer.cpp)
    {
        const bool palette_buffer = FSSkinPaletteBuffer::wanted();
        if (palette_buffer)
        {
            attribs["FS_SKIN_PALETTE_BUFFER"] = "1";
        }
        FSSkinPaletteBuffer::setShadersBuilt(palette_buffer);
    }
    // </FS:Trish>
    // <FS:Trish> FSRenderSkinOnce: the skinning code takes pre-skinned vertices where a draw has them (fsskinonce.cpp)
    FSSkinOnce::configureShaders(attribs);
    // </FS:Trish>

    // <FS:Trish>
    // Keep these choices in the global defines so shader binaries and all
    // separately compiled skinning dependencies use the same test permutation.
    if (gSavedSettings.getBOOL("RenderRiggedLocalOrigin"))
    {
        attribs["RIGGED_LOCAL_ORIGIN"] = "1";
    }
    if (gSavedSettings.getBOOL("RenderRiggedDirectNormals"))
    {
        attribs["RIGGED_DIRECT_NORMALS"] = "1";
    }
    const bool precise_skinning = gSavedSettings.getBOOL("RenderRiggedPreciseMath") &&
        gGLManager.mGLSLVersionMajor >= 4;
    attribs["SKIN_PRECISE"] = precise_skinning ? "precise" : "";
    if (precise_skinning)
    {
        attribs["RIGGED_PRECISE_MATH"] = "1";
    }
    LL_INFOS("ShaderLoading") << "Rigged skinning tests: local origin="
        << gSavedSettings.getBOOL("RenderRiggedLocalOrigin") << ", direct normals="
        << gSavedSettings.getBOOL("RenderRiggedDirectNormals") << ", precise math="
        << precise_skinning << LL_ENDL;
    // </FS:Trish>

    static LLCachedControl<bool> emissive(gSavedSettings, "RenderEnableEmissiveBuffer", false);

    if (emissive)
    {
        attribs["HAS_EMISSIVE"] = "1";
    }

    // <FS:Trish> The Blinn-Phong exponent (RenderSpecularExponent) is the uniform
    // specular_exponent, uploaded in uploadValueUniforms: as a global define every new value
    // changed every program's cache key and recompiled all of them.
    //// Blinn-Phong exponent at full glossiness, for deferredUtil's blinnPhongLobe. A define
    //// rather than a uniform because it reaches a shared object -- this map is what compiles
    //// those, and a program's own mShaderFiles never see it, which is fine: the lobe is
    //// evaluated in deferredUtil and nowhere else.
    //attribs["SPECULAR_EXPONENT"] = llformat("%.1f", gSavedSettings.getF32("RenderSpecularExponent"));
    // </FS:Trish>

    bool ssr = gSavedSettings.getBOOL("RenderScreenSpaceReflections");

    bool mirrors = gSavedSettings.getBOOL("RenderMirrors");

    bool has_reflection_probes = gSavedSettings.getBOOL("RenderReflectionsEnabled") && gGLManager.mGLVersion > 3.99f;

    S32 probe_level = llclamp(gSavedSettings.getS32("RenderReflectionProbeLevel"), 0, 3);

    S32 shadow_detail            = gSavedSettings.getS32("RenderShadowDetail");

    if (shadow_detail >= 1)
    {
        attribs["SUN_SHADOW"] = "1";

        // <FS:Trish> Fewer shadow lookups away from shadow edges
        if (gSavedSettings.getBOOL("FSRenderShadowFastFilter"))
        {
            attribs["FS_SHADOW_FAST_PCF"] = "1";
        }
        // </FS:Trish>
        // <FS:Trish> Smoother sun shadow edges: a 4x4 tent of hardware comparisons
        if (gSavedSettings.getBOOL("FSRenderShadowSmoothPCF"))
        {
            attribs["FS_SHADOW_SMOOTH_PCF"] = "1";
        }
        // </FS:Trish>

        // <FS:Trish> Smooth sun shadow fade at the far end of the range and dithered cascade
        // transitions (fsShadowFadeF.glsl). The fade's share of the range (FSRenderShadowFadeLength)
        // is the uniform fs_shadow_fade_length, so changing it does not rebuild the shaders.
        static LLCachedControl<bool> smooth_fade(gSavedSettings, "FSRenderShadowSmoothFade", false);
        if (smooth_fade)
        {
            attribs["FS_SHADOW_EDGE_FADE"] = "1";
        }
        // </FS:Trish>

        if (shadow_detail >= 2)
        {
            attribs["SPOT_SHADOW"] = "1";
        }
    }

    if (ssr)
    {
        attribs["SSR"] = "1";
    }

    // <ID:VolumetricClouds> without it no shader declares a cloud sampler, so other platforms keep their texture units
#if LL_LINUX || LL_WINDOWS
    if (IDVolumetricClouds::isSupported())
    {
        attribs["ID_VOLUMETRIC_CLOUDS"] = "1";
    }
#endif
    // </ID:VolumetricClouds>

    if (has_reflection_probes)
    {
        attribs["REFMAP_LEVEL"] = std::to_string(probe_level);
        attribs["REF_SAMPLE_COUNT"] = "32";
    }

    if (mirrors)
    {
        attribs["HERO_PROBES"] = "1";

        // <FS:Trish> Flat mirrors read a planar view (fsmirrorplanar.cpp)
        if (gSavedSettings.getBOOL("FSRenderMirrorPlanar"))
        {
            attribs["FS_HERO_PLANAR"] = "1";
        }
        // </FS:Trish>
    }

    { // PBR terrain
        const S32 mapping = clamp_terrain_mapping(gSavedSettings.getS32("RenderTerrainPBRPlanarSampleCount"));
        attribs["TERRAIN_PLANAR_TEXTURE_SAMPLE_COUNT"] = llformat("%d", mapping);
        // <FS:Trish> The triplanar blend factor is the uniform terrain_triplanar_blend_factor,
        // uploaded in uploadValueUniforms, so changing it does not recompile every program
        //const F32 triplanar_factor = gSavedSettings.getF32("RenderTerrainPBRTriplanarBlendFactor");
        //attribs["TERRAIN_TRIPLANAR_BLEND_FACTOR"] = llformat("%.2f", triplanar_factor);
        // </FS:Trish>
        S32 detail = gSavedSettings.getS32("RenderTerrainPBRDetail");
        detail = llclamp(detail, TERRAIN_PBR_DETAIL_MIN, TERRAIN_PBR_DETAIL_MAX);
        attribs["TERRAIN_PBR_DETAIL"] = llformat("%d", detail);
    }

    // <FS:Trish> Terrain anti-tiling (fsTerrainAntiTilingF.glsl): a global define because the shared
    // pbrterrainUtilF.glsl reads it. 1 macro variation, 2 hex tiling; strength, hex distance and
    // rotation are the uniform fs_terrain_anti_tiling (uploadValueUniforms).
    const S32 fs_anti_tiling = fs_terrain_anti_tiling_mode();
    if (fs_anti_tiling > 0)
    {
        attribs["FS_TERRAIN_ANTI_TILING"] = llformat("%d", fs_anti_tiling);
    }
    // </FS:Trish>

    // <FS:Trish> Skin SSS: avatar g-buffer writers mark their pixels, see LLShaderMgr::loadShaderFile
    static LLCachedControl<bool> fs_skin_sss(gSavedSettings, "FSRenderSkinSSS", false);
    if (fs_skin_sss)
    {
        attribs["FS_SKIN_SSS"] = "1";
    }
    // Backlit foliage: alpha masked g-buffer writers mark their pixels (FS_MASK_FLAG) and the sun
    // light pass lights them from behind
    static LLCachedControl<bool> fs_foliage(gSavedSettings, "FSRenderFoliage", false);
    if (fs_foliage)
    {
        attribs["FS_FOLIAGE"] = "1";
    }
    // Alpha test that holds up at a distance: alpha masked G-buffer and shadow shaders scale the
    // alpha they test by the mip level (FS_ALPHA_SCALE, see LLShaderMgr::loadShaderFile). The
    // strength is the uniform fs_alpha_coverage (uploadValueUniforms).
    static LLCachedControl<bool> fs_alpha_coverage(gSavedSettings, "FSRenderAlphaCoverage", false);
    if (fs_alpha_coverage)
    {
        attribs["FS_ALPHA_COVERAGE"] = "1";
    }
    // </FS:Trish>

    // <FS:Trish> Exponential height fog (fsHeightFogF.glsl), attached next to waterFogF.glsl
    // (LLShaderMgr::attachShaderFeatures) so the haze pass and forward alpha share it. Its values
    // are uniforms (fs_upload_height_fog_uniforms).
    static LLCachedControl<bool> fs_height_fog(gSavedSettings, "FSRenderHeightFog", false);
    if (fs_height_fog)
    {
        attribs["FS_HEIGHT_FOG"] = "1";
    }
    // </FS:Trish>

    // <FS:Trish> FSRenderVolumetricFog: near the main camera the height fog takes its colour from a froxel grid
    // (fsHeightFogF.glsl, fsvolumetricfog.cpp). Needs OpenGL 4.3, from which the programs get GLSL 4.20 and with
    // it the layout binding of the grid's sampler. Its values are uniforms.
    if (fs_height_fog && FSVolumetricFog::wanted())
    {
        attribs["FS_VOLUMETRIC_FOG"] = "1";
    }
    // </FS:Trish>

    // <ID:Weather>
    if (idWeatherFogWanted())
    {
        attribs["FS_HEIGHT_FOG"] = "1";
        attribs["ID_WEATHER_FOG"] = "1";
        if (idWeatherFogWantsVolume())
        {
            attribs["FS_VOLUMETRIC_FOG"] = "1";
        }
    }
    // </ID:Weather>

    // <FS:Trish> FSRenderAerialPerspectiveLUT: the haze pass and the forward alpha read the sky's haze from a table
    // baked once per frame (fsAerialPerspectiveF.glsl, fsaerialperspective.cpp). Needs OpenGL 4.3, from which the
    // programs get GLSL 4.20 and with it the layout binding of the table's sampler.
    if (FSAerialPerspective::wanted())
    {
        attribs["FS_AERIAL_LUT"] = "1";
    }
    // </FS:Trish>

    // <FS:Trish> Multiple-scattering energy compensation (deferredUtil.glsl pbrIbl and pbrPunctual): a
    // global define because the shared deferredUtil.glsl reads it
    static LLCachedControl<bool> fs_multiscatter(gSavedSettings, "FSRenderMultiscatter", false);
    if (fs_multiscatter)
    {
        attribs["FS_MULTISCATTER"] = "1";
    }
    // </FS:Trish>

    // <FS:Trish> FSRenderPhysicalLights: inverse-square local light falloff and sphere light highlights
    // (deferredUtil.glsl calcLegacyDistanceAttenuation, fsSphereLight); a global define because every light
    // shader, the forward alpha and the volumetric fog share the falloff
    static LLCachedControl<bool> fs_physical_lights(gSavedSettings, "FSRenderPhysicalLights", false);
    if (fs_physical_lights)
    {
        attribs["FS_PHYSICAL_LIGHTS"] = "1";
    }
    // </FS:Trish>

    // <FS:Trish> Reverse-Z depth (FSRenderReverseZ, fsreversez.h): every shader object gets REVERSE_Z
    // (LLShaderMgr::loadShaderFile). Decided here, while the shaders and the render targets are unloaded,
    // so both are made again for it; without glClipControl it stays off.
    static LLCachedControl<bool> fs_reverse_z(gSavedSettings, "FSRenderReverseZ", false);
    FSReverseZ::setEnabled(fs_reverse_z && FSReverseZ::supported());
    if (FSReverseZ::enabled())
    {
        attribs["REVERSE_Z"] = "1";
    }
    // </FS:Trish>

    // <FS:Trish> FSRenderTAATextureBias: while TAA is on, the material shaders sample with its texture
    // LOD bias (LLShaderMgr::loadShaderFile, fstaajitter.h). A uniform, 0 outside the jittered passes.
    static LLCachedControl<bool> fs_taa(gSavedSettings, "FSRenderTAA", false);
    const bool fs_jitter_lod = fs_taa || FSFSR::configured(); // render-architecture: FSRenderFSR jitters through TAA
    if (fs_jitter_lod)
    {
        attribs["FS_TAA_LOD_BIAS"] = "1";
    }
    FSTAAJitter::setLodBiasCompiled(fs_jitter_lod);
    // </FS:Trish>

    // <FS:Trish>
    LLGLSLShader::sGlobalDefines = attribs;
    // </FS:Trish>
    sRiggedLocalOrigin = attribs.count("RIGGED_LOCAL_ORIGIN") != 0; // <FS:Trish/>
    LLGLSLShader::sFSHeightFog = attribs.count("FS_HEIGHT_FOG") != 0; // <FS:Trish/>

    // We no longer have to bind the shaders to global glhandles, they are automatically added to a map now.
    for (U32 i = 0; i < shaders.size(); i++)
    {
        // Note usage of GL_VERTEX_SHADER
        if (loadShaderFile(shaders[i].first, shaders[i].second, GL_VERTEX_SHADER, &attribs) == 0)
        {
            LL_WARNS("Shader") << "Failed to load basic vertex shader " << i << ": " << shaders[i].first << LL_ENDL;
            return shaders[i].first;
        }
    }

    // <FS:Trish> FSPerfGPUDrivenRigged: objectSkinV.glsl once more with FS_GDD_RIGGED, for the multi-draw rigged
    // programs (LLShaderFeatures::mFSGDDSkinning). loadShaderFile files every object under its file name, so the
    // stock object is put back and this one filed under its own key. Optional: without it those programs fail to
    // build and their passes stay stock.
    if (fsGDDRiggedWanted())
    {
        std::map<std::string, std::string> gdd_attribs = attribs;
        gdd_attribs["FS_GDD_RIGGED"] = "1";
        S32 level = 1;
        const GLuint stock_skin = mVertexShaderObjects["avatar/objectSkinV.glsl"];
        const GLuint gdd_skin = loadShaderFile("avatar/objectSkinV.glsl", level, GL_VERTEX_SHADER, &gdd_attribs);
        mVertexShaderObjects["avatar/objectSkinV.glsl"] = stock_skin;
        if (gdd_skin)
        {
            mVertexShaderObjects[FS_GDD_SKIN_OBJECT] = gdd_skin;
        }
        else
        {
            LL_WARNS("Shader") << "FSPerfGPUDrivenRigged: objectSkinV.glsl failed to build with FS_GDD_RIGGED; rigged "
                               << "meshes are drawn as before" << LL_ENDL;
        }
    }
    // </FS:Trish>

    // Load the Basic Fragment Shaders at the appropriate level.
    // (in order of shader function call depth for reference purposes, deepest level first)

    shaders.clear();
    S32 ch = 1;

    if (gGLManager.mGLSLVersionMajor > 1 || gGLManager.mGLSLVersionMinor >= 30)
    { //use indexed texture rendering for GLSL >= 1.30
        ch = llmax(LLGLSLShader::sIndexedTextureChannels, 1);
    }


    std::vector<S32> index_channels;
    index_channels.push_back(-1);    shaders.push_back( make_pair( "windlight/atmosphericsVarsF.glsl",      mShaderLevel[SHADER_WINDLIGHT] ) );
    index_channels.push_back(-1);    shaders.push_back( make_pair( "windlight/atmosphericsHelpersF.glsl",       mShaderLevel[SHADER_WINDLIGHT] ) );
    index_channels.push_back(-1);    shaders.push_back( make_pair( "windlight/gammaF.glsl",                 mShaderLevel[SHADER_WINDLIGHT]) );
    index_channels.push_back(-1);    shaders.push_back( make_pair( "windlight/atmosphericsFuncs.glsl",       mShaderLevel[SHADER_WINDLIGHT] ) );
    index_channels.push_back(-1);    shaders.push_back( make_pair( "windlight/atmosphericsF.glsl",          mShaderLevel[SHADER_WINDLIGHT] ) );
    index_channels.push_back(-1);    shaders.push_back( make_pair( "environment/waterFogF.glsl",                mShaderLevel[SHADER_WATER] ) );
    index_channels.push_back(-1);    shaders.push_back( make_pair( "environment/srgbF.glsl",                    mShaderLevel[SHADER_ENVIRONMENT] ) );
    // <FS:Trish> Height fog, attached next to waterFogF.glsl (LLShaderMgr::attachShaderFeatures)
    if (attribs.count("FS_HEIGHT_FOG"))
    {
        index_channels.push_back(-1);    shaders.push_back( make_pair( "deferred/fsHeightFogF.glsl",                1) );
    }
    // </FS:Trish>
    // <ID:Weather>
    if (attribs.count("ID_WEATHER_FOG"))
    {
        index_channels.push_back(-1);    shaders.push_back( make_pair( "deferred/idWeatherFogF.glsl",               1) );
    }
    // </ID:Weather>
    // <FS:Trish> FSRenderAerialPerspectiveLUT, attached next to waterFogF.glsl (LLShaderMgr::attachShaderFeatures)
    if (attribs.count("FS_AERIAL_LUT"))
    {
        index_channels.push_back(-1);    shaders.push_back( make_pair( "deferred/fsAerialPerspectiveF.glsl",        1) );
    }
    // </FS:Trish>
    index_channels.push_back(-1);    shaders.push_back( make_pair( "deferred/deferredUtil.glsl",                    1) );
    index_channels.push_back(-1);    shaders.push_back( make_pair( "deferred/gbufferUtil.glsl",                    1) );
    index_channels.push_back(-1);    shaders.push_back( make_pair( "deferred/globalF.glsl",                          1));
    index_channels.push_back(-1);    shaders.push_back( make_pair( "deferred/shadowUtil.glsl",                      1) );
    // <FS:Trish> Smooth sun shadow fade, attached next to shadowUtil.glsl (LLShaderMgr::attachShaderFeatures)
    if (attribs.count("FS_SHADOW_EDGE_FADE"))
    {
        index_channels.push_back(-1);    shaders.push_back( make_pair( "deferred/fsShadowFadeF.glsl",               1) );
    }
    // </FS:Trish>
    index_channels.push_back(-1);    shaders.push_back( make_pair( "deferred/idCloudUtil.glsl",                     1) ); // <ID:VolumetricClouds/>
    index_channels.push_back(-1);    shaders.push_back( make_pair( "deferred/idWeatherUtil.glsl",                   1) ); // <ID:Weather/>
    index_channels.push_back(-1);    shaders.push_back( make_pair( "deferred/aoUtil.glsl",                          1) );
    index_channels.push_back(-1);    shaders.push_back( make_pair( "deferred/pbrterrainUtilF.glsl",                 1) );
    index_channels.push_back(-1);    shaders.push_back( make_pair( "deferred/tonemapUtilF.glsl",                    1) );
    index_channels.push_back(-1);    shaders.push_back( make_pair( "deferred/reflectionProbeF.glsl",                has_reflection_probes ? 3 : 2) );
    index_channels.push_back(-1);    shaders.push_back( make_pair( "deferred/screenSpaceReflUtil.glsl",             ssr ? 3 : 1) );
    index_channels.push_back(-1);    shaders.push_back( make_pair( "lighting/lightNonIndexedF.glsl",                    mShaderLevel[SHADER_LIGHTING] ) );
    index_channels.push_back(-1);    shaders.push_back( make_pair( "lighting/lightAlphaMaskNonIndexedF.glsl",                   mShaderLevel[SHADER_LIGHTING] ) );
    index_channels.push_back(ch);    shaders.push_back( make_pair( "lighting/lightF.glsl",                  mShaderLevel[SHADER_LIGHTING] ) );
    index_channels.push_back(ch);    shaders.push_back( make_pair( "lighting/lightAlphaMaskF.glsl",                 mShaderLevel[SHADER_LIGHTING] ) );

    for (U32 i = 0; i < shaders.size(); i++)
    {
        // Note usage of GL_FRAGMENT_SHADER
        if (loadShaderFile(shaders[i].first, shaders[i].second, GL_FRAGMENT_SHADER, &attribs, index_channels[i]) == 0)
        {
            LL_WARNS("Shader") << "Failed to load fragment shader " << shaders[i].first << LL_ENDL;
            return shaders[i].first;
        }
    }

    // <FS:Trish> Vulkanstorm ec84e25cfb9: PCSS: a second build of shadowUtil.glsl with PCSS_SHADOW defined, kept under
    // its own key for the deferred sun program alone (LLShaderMgr::attachShaderFeatures); every
    // other shadow consumer keeps the build above
    if (use_pcss_shadows())
    {
        const std::string util = "deferred/shadowUtil.glsl";
        const GLuint plain = mFragmentShaderObjects[util];
        std::map<std::string, std::string> pcss_attribs = attribs;
        pcss_attribs["PCSS_SHADOW"] = "1";
        if (gGLManager.mGLVersion >= 3.29f)
        {   // sampler objects (GL 3.3): plain depth reads for the blocker search; without
            // them the PCSS build is the fixed-radius rotated PCF
            pcss_attribs["PCSS_SHADOW_FETCH"] = "1";
            // <FS:Trish> FSRenderShadowScreenFilter
            if (fs_shadow_screen_filter_built())
            {
                pcss_attribs["FS_SHADOW_SCREEN_FILTER"] = "1";
            }
            // </FS:Trish>
        }
        S32 level = 1;
        const GLuint pcss = loadShaderFile(util, level, GL_FRAGMENT_SHADER, &pcss_attribs, -1);
        mFragmentShaderObjects[util] = plain;
        if (pcss == 0)
        {
            LL_WARNS("Shader") << "Failed to load fragment shader " << util << " with PCSS_SHADOW" << LL_ENDL;
            return util;
        }
        mFragmentShaderObjects[PCSS_SHADOW_UTIL_KEY] = pcss;
    }
    // </FS:Trish>

    return std::string();
}

bool LLViewerShaderMgr::loadShadersWater()
{
    LL_PROFILE_ZONE_SCOPED;
    bool success = true;
    bool terrainWaterSuccess = true;

    bool use_sun_shadow = mShaderLevel[SHADER_DEFERRED] > 1 &&
        gSavedSettings.getS32("RenderShadowDetail") > 0;

    // <FS:Trish> Shoreline foam needs the scene depth behind the water, so transparent water
    static LLCachedControl<bool> water_foam_setting(gSavedSettings, "FSRenderWaterFoam", false);
    const bool water_foam = water_foam_setting && LLPipeline::sRenderTransparentWater;
    // </FS:Trish>
    static LLCachedControl<bool> water_glints(gSavedSettings, "FSRenderSunGlints", false); // <FS:Trish/> Sun glints
    // <FS:Trish> Interactive ripples, and their churned-water foam, which borrows the shoreline
    // foam's noise from fsWaterFoamF.glsl
    const bool water_ripples = FSWaterRipples::enabled();
    static LLCachedControl<bool> water_ripple_foam_setting(gSavedSettings, "FSRenderWaterRippleFoam", false);
    const bool water_ripple_foam = water_ripples && water_ripple_foam_setting;
    // </FS:Trish>
    static LLCachedControl<bool> shore_swells(gSavedSettings, "FSRenderShoreSwells", false); // <FS:Trish/> Shore swells

    if (mShaderLevel[SHADER_WATER] == 0)
    {
        gWaterProgram.unload();
        gUnderWaterProgram.unload();
        FSWaterRipples::loadShaders(0); // <FS:Trish/> nothing to ripple
        return true;
    }

    if (success)
    {
        // load water shader
        gWaterProgram.mName = "Water Shader";
        gWaterProgram.mFeatures.calculatesAtmospherics = true;
        gWaterProgram.mFeatures.hasAtmospherics = true;
        gWaterProgram.mFeatures.hasGamma = true;
        gWaterProgram.mFeatures.hasSrgb = true;
        gWaterProgram.mFeatures.hasReflectionProbes = true;
        gWaterProgram.mFeatures.hasTonemap = true;
        gWaterProgram.mFeatures.hasShadows = use_sun_shadow;
        gWaterProgram.mShaderFiles.clear();
        gWaterProgram.mShaderFiles.push_back(make_pair("environment/waterV.glsl", GL_VERTEX_SHADER));
        gWaterProgram.mShaderFiles.push_back(make_pair("environment/waterF.glsl", GL_FRAGMENT_SHADER));
        gWaterProgram.clearPermutations();
        if (LLPipeline::sRenderTransparentWater)
        {
            gWaterProgram.addPermutation("TRANSPARENT_WATER", "1");
        }

        if (use_sun_shadow)
        {
            gWaterProgram.addPermutation("HAS_SUN_SHADOW", "1");
        }

        // <FS:Trish> Shoreline foam
        if (water_foam)
        {
            gWaterProgram.mShaderFiles.push_back(make_pair("environment/fsWaterFoamF.glsl", GL_FRAGMENT_SHADER));
            gWaterProgram.addPermutation("FS_WATER_FOAM", "1");
        }
        // </FS:Trish>

        // <FS:Trish> Interactive ripples
        if (water_ripples)
        {
            gWaterProgram.mShaderFiles.push_back(make_pair("environment/fsWaterRipplesF.glsl", GL_FRAGMENT_SHADER));
            gWaterProgram.addPermutation("FS_WATER_RIPPLES", "1");
            if (water_ripple_foam)
            {
                if (!water_foam)
                {
                    gWaterProgram.mShaderFiles.push_back(make_pair("environment/fsWaterFoamF.glsl", GL_FRAGMENT_SHADER));
                }
                gWaterProgram.addPermutation("FS_WATER_RIPPLE_FOAM", "1");
            }
        }
        // </FS:Trish>

        // <FS:Trish> Shore swells, whose breaking foam takes the shoreline foam's look
        if (shore_swells)
        {
            gWaterProgram.mShaderFiles.push_back(make_pair("environment/fsShoreSwellsF.glsl", GL_FRAGMENT_SHADER));
            gWaterProgram.addPermutation("FS_SHORE_SWELLS", "1");
            if (!water_foam && !water_ripple_foam)
            {
                gWaterProgram.mShaderFiles.push_back(make_pair("environment/fsWaterFoamF.glsl", GL_FRAGMENT_SHADER));
            }
        }
        // </FS:Trish>

        // <FS:Trish> Sun glints
        if (water_glints)
        {
            gWaterProgram.mShaderFiles.push_back(make_pair("environment/fsWaterGlintF.glsl", GL_FRAGMENT_SHADER));
            gWaterProgram.addPermutation("FS_WATER_GLINTS", "1");
        }
        // </FS:Trish>

        gWaterProgram.mShaderFiles.push_back(make_pair("deferred/idWeatherUtil.glsl", GL_FRAGMENT_SHADER)); // <ID:Weather/>

        gWaterProgram.mShaderGroup = LLGLSLShader::SG_WATER;
        gWaterProgram.mShaderLevel = mShaderLevel[SHADER_WATER];
        success = gWaterProgram.createShader();
        llassert(success);
    }

    if (success)
    {
        //load under water vertex shader
        gUnderWaterProgram.mName = "Underwater Shader";
        gUnderWaterProgram.mFeatures.calculatesAtmospherics = true;
        gUnderWaterProgram.mFeatures.hasAtmospherics = true;
        gUnderWaterProgram.mShaderFiles.clear();
        gUnderWaterProgram.mShaderFiles.push_back(make_pair("environment/waterV.glsl", GL_VERTEX_SHADER));
        gUnderWaterProgram.mShaderFiles.push_back(make_pair("environment/underWaterF.glsl", GL_FRAGMENT_SHADER));
        gUnderWaterProgram.mShaderLevel = mShaderLevel[SHADER_WATER];
        gUnderWaterProgram.mShaderGroup = LLGLSLShader::SG_WATER;
        gUnderWaterProgram.clearPermutations();
        if (LLPipeline::sRenderTransparentWater)
        {
            gUnderWaterProgram.addPermutation("TRANSPARENT_WATER", "1");
        }
        // <FS:Trish> Shoreline foam
        if (water_foam)
        {
            gUnderWaterProgram.mShaderFiles.push_back(make_pair("environment/fsWaterFoamF.glsl", GL_FRAGMENT_SHADER));
            gUnderWaterProgram.addPermutation("FS_WATER_FOAM", "1");
        }
        // </FS:Trish>
        // <FS:Trish> Interactive ripples
        if (water_ripples)
        {
            gUnderWaterProgram.mShaderFiles.push_back(make_pair("environment/fsWaterRipplesF.glsl", GL_FRAGMENT_SHADER));
            gUnderWaterProgram.addPermutation("FS_WATER_RIPPLES", "1");
            if (water_ripple_foam)
            {
                if (!water_foam)
                {
                    gUnderWaterProgram.mShaderFiles.push_back(make_pair("environment/fsWaterFoamF.glsl", GL_FRAGMENT_SHADER));
                }
                gUnderWaterProgram.addPermutation("FS_WATER_RIPPLE_FOAM", "1");
            }
        }
        // </FS:Trish>
        success = gUnderWaterProgram.createShader();
        llassert(success);
    }

    // <FS:Trish> Interactive ripples: the simulation program, unloaded while they are off
    if (success)
    {
        FSWaterRipples::loadShaders(mShaderLevel[SHADER_WATER]);
    }
    // </FS:Trish>

    /// Keep track of water shader levels
    if (gWaterProgram.mShaderLevel != mShaderLevel[SHADER_WATER]
        || gUnderWaterProgram.mShaderLevel != mShaderLevel[SHADER_WATER])
    {
        mShaderLevel[SHADER_WATER] = llmin(gWaterProgram.mShaderLevel, gUnderWaterProgram.mShaderLevel);
    }

    if (!success)
    {
        mShaderLevel[SHADER_WATER] = 0;
        return false;
    }

    // if we failed to load the terrain water shaders and we need them (using class2 water),
    // then drop down to class1 water.
    if (mShaderLevel[SHADER_WATER] > 1 && !terrainWaterSuccess)
    {
        mShaderLevel[SHADER_WATER]--;
        return loadShadersWater();
    }

    if (LLWorld::instanceExists())
    {
        LLWorld::getInstance()->updateWaterObjects();
    }

    return true;
}

bool LLViewerShaderMgr::loadShadersEffects()
{
    LL_PROFILE_ZONE_SCOPED;
    bool success = true;

    if (mShaderLevel[SHADER_EFFECT] == 0)
    {
        gGlowProgram.unload();
        gGlowExtractProgram.unload();
        gPostVignetteProgram.unload();  // <FS:Ansariel> Import Vignette from Exodus
        gPostSnapshotFrameProgram.unload();  // <FS:Beq/> Add Snapshot framing shader
        return true;
    }

    if (success)
    {
        gGlowProgram.mName = "Glow Shader (Post)";
        gGlowProgram.mShaderFiles.clear();
        gGlowProgram.mShaderFiles.push_back(make_pair("effects/glowV.glsl", GL_VERTEX_SHADER));
        gGlowProgram.mShaderFiles.push_back(make_pair("effects/glowF.glsl", GL_FRAGMENT_SHADER));
        gGlowProgram.mShaderLevel = mShaderLevel[SHADER_EFFECT];
        success = gGlowProgram.createShader();
        if (!success)
        {
            LLPipeline::sRenderGlow = false;
        }
    }

    if (success)
    {
        const bool use_glow_noise = gSavedSettings.getBOOL("RenderGlowNoise");
        const std::string glow_noise_label = use_glow_noise ? " (+Noise)" : "";

        gGlowExtractProgram.mName = llformat("Glow Extract Shader (Post)%s", glow_noise_label.c_str());
        gGlowExtractProgram.mShaderFiles.clear();
        gGlowExtractProgram.mShaderFiles.push_back(make_pair("effects/glowExtractV.glsl", GL_VERTEX_SHADER));
        gGlowExtractProgram.mShaderFiles.push_back(make_pair("effects/glowExtractF.glsl", GL_FRAGMENT_SHADER));
        gGlowExtractProgram.mShaderLevel = mShaderLevel[SHADER_EFFECT];

        if (use_glow_noise)
        {
            gGlowExtractProgram.addPermutation("HAS_NOISE", "1");
        }

        success = gGlowExtractProgram.createShader();
        if (!success)
        {
            LLPipeline::sRenderGlow = false;
        }
    }

// <FS:CR> Import Vignette from Exodus
    if (success)
    {
        gPostVignetteProgram.mName = "Vignette Post";
        gPostVignetteProgram.mShaderFiles.clear();
        gPostVignetteProgram.mShaderFiles.push_back(make_pair("post/exoPostBaseV.glsl", GL_VERTEX_SHADER));
        gPostVignetteProgram.mShaderFiles.push_back(make_pair("post/exoVignetteF.glsl", GL_FRAGMENT_SHADER));
        gPostVignetteProgram.mShaderLevel = mShaderLevel[SHADER_EFFECT];
        success = gPostVignetteProgram.createShader();
    }
// </FS:CR>
// <FS:Beq> Add Snapshot framing shader
    if (success)
    {
        gPostSnapshotFrameProgram.mName = "Snapshot Frame Post";
        gPostSnapshotFrameProgram.mShaderFiles.clear();
        gPostSnapshotFrameProgram.mShaderFiles.push_back(make_pair("post/exoPostBaseV.glsl", GL_VERTEX_SHADER));
        gPostSnapshotFrameProgram.mShaderFiles.push_back(make_pair("post/snapshotFrameF.glsl", GL_FRAGMENT_SHADER));
        gPostSnapshotFrameProgram.mShaderLevel = mShaderLevel[SHADER_EFFECT];
        success = gPostSnapshotFrameProgram.createShader();
    }
// </FS:Beq>

    return success;

}

bool LLViewerShaderMgr::loadShadersDeferred()
{
    LL_PROFILE_ZONE_SCOPED;
    bool use_sun_shadow = mShaderLevel[SHADER_DEFERRED] > 1 &&
        gSavedSettings.getS32("RenderShadowDetail") > 0;

    // <FS:Trish> WBOIT: the non-rigged world alpha shaders get a second, explicitly located
    // output. Explicit fragment output locations need GLSL 3.30.
    // The hybrid OIT needs the same shaders and targets.
    // FSRenderAlphaVBOIT on its own (FSVBOIT::standalone) takes the hybrid's shaders too: its passes without the cores
    const bool fs_vboit_standalone = FSVBOIT::standalone();
    const bool use_wboit = (gSavedSettings.getBOOL("FSRenderAlphaWBOIT") || gSavedSettings.getBOOL("FSRenderAlphaHybridOIT") || fs_vboit_standalone) &&
        (gGLManager.mGLSLVersionMajor > 3 || (gGLManager.mGLSLVersionMajor == 3 && gGLManager.mGLSLVersionMinor >= 30));
    gFSAlphaWBOITShaders = false;
    gFSAlphaHybridOITShaders = use_wboit && (gSavedSettings.getBOOL("FSRenderAlphaHybridOIT") || fs_vboit_standalone);
    // FSRenderAlphaVBOIT on top: the setting, OpenGL 4.3 (the image atomics need GLSL 4.20, which the loader asks
    // for from OpenGL 4.2)
    sFSUseVBOIT = use_wboit && FSVBOIT::wanted();
    gFSAlphaVBOITShaders = false;
    // its splat programs, noted below as their programs are built (FSVBOIT::noteSplatSource)
    sFSVBOITSplatReady = false;
    FSVBOIT::clearSplatPrograms();
    // </FS:Trish>

    // <FS:Trish> Coloured shadows, sun shadows only
    const bool use_colored_shadow = use_sun_shadow && gSavedSettings.getBOOL("FSRenderColoredShadows");
    gFSColoredShadowShaders = false;
    // </FS:Trish>

    if (mShaderLevel[SHADER_DEFERRED] == 0)
    {
        gDeferredTreeProgram.unload();
        gDeferredTreeShadowProgram.unload();
        gDeferredSkinnedTreeShadowProgram.unload();
        gDeferredDiffuseProgram.unload();
        gDeferredSkinnedDiffuseProgram.unload();
        gDeferredDiffuseAlphaMaskProgram.unload();
        gDeferredSkinnedDiffuseAlphaMaskProgram.unload();
        gDeferredNonIndexedDiffuseAlphaMaskProgram.unload();
        gDeferredNonIndexedDiffuseAlphaMaskNoColorProgram.unload();
        gDeferredBumpProgram.unload();
        gDeferredSkinnedBumpProgram.unload();
        gDeferredImpostorProgram.unload();
        gDeferredTerrainProgram.unload();
        gDeferredLightProgram.unload();
        gFSBatchedPointLightProgram.unload(); // <FS:Trish/>
        gFSClusteredLightProgram.unload(); // <FS:Trish/>
        gFSVolumetricFogInjectProgram.unload(); // <FS:Trish/> FSRenderVolumetricFog
        gFSAerialPerspectiveBakeProgram.unload(); // <FS:Trish/> FSRenderAerialPerspectiveLUT
        gFSBatchedSpotLightProgram.unload(); // <FS:Trish/>
        for (U32 i = 0; i < LL_DEFERRED_MULTI_LIGHT_COUNT; ++i)
        {
            gDeferredMultiLightProgram[i].unload();
        }
        gDeferredSpotLightProgram.unload();
        gDeferredMultiSpotLightProgram.unload();
        gDeferredSunProgram.unload();
        gFSGTAOHalfProgram.unload(); // <FS:Trish/> Half-resolution GTAO
        // <FS:Trish> GCP: screen-space reflections
        gScreenSpaceReflTraceProgram.unload();
        gSSRAlphaProgram.unload();
        gSkinnedSSRAlphaProgram.unload();
        gSSRWaterProgram.unload();
        gHiZReduceProgram.unload();
        // </FS:Trish>
        gFSIndirectHalfProgram.unload(); // <FS:Trish/>
        gFSIndirectTemporalProgram.unload(); // <FS:Trish/>
        gDeferredBlurLightProgram.unload();
        gDeferredSoftenProgram.unload();
        gDeferredShadowProgram.unload();
        gDeferredSkinnedShadowProgram.unload();
        gDeferredShadowCubeProgram.unload();
        gDeferredShadowAlphaMaskProgram.unload();
        gDeferredSkinnedShadowAlphaMaskProgram.unload();
        gDeferredShadowGLTFAlphaMaskProgram.unload();
        gDeferredSkinnedShadowGLTFAlphaMaskProgram.unload();
        gDeferredShadowFullbrightAlphaMaskProgram.unload();
        gDeferredSkinnedShadowFullbrightAlphaMaskProgram.unload();
        gDeferredAvatarShadowProgram.unload();
        gDeferredAvatarAlphaShadowProgram.unload();
        gDeferredAvatarAlphaMaskShadowProgram.unload();
        gDeferredAvatarProgram.unload();
        gDeferredAvatarAlphaProgram.unload();
        gDeferredAlphaProgram.unload();
        gHUDAlphaProgram.unload();
        gDeferredSkinnedAlphaProgram.unload();
        gFSDeferredSkinnedAlphaNoDiscardProgram.unload(); // <FS:Trish/>
        gDeferredFullbrightProgram.unload();
        gHUDFullbrightProgram.unload();
        gDeferredFullbrightAlphaMaskProgram.unload();
        gHUDFullbrightAlphaMaskProgram.unload();
        gDeferredFullbrightAlphaMaskAlphaProgram.unload();
        gHUDFullbrightAlphaMaskAlphaProgram.unload();
        gDeferredEmissiveProgram.unload();
        gDeferredSkinnedEmissiveProgram.unload();
        gDeferredAvatarEyesProgram.unload();
        gDeferredPostProgram.unload();
        gDeferredCoFProgram.unload();
        gDeferredDoFCombineProgram.unload();
        gExposureProgram.unload();
        gExposureProgramNoFade.unload();
        gLuminanceProgram.unload();
        gDeferredPostGammaCorrectProgram.unload();
        gLegacyPostGammaCorrectProgram.unload();
        gDeferredPostTonemapProgram.unload();
        gNoPostTonemapProgram.unload();
        gDeferredPostTonemapGammaCorrectProgram.unload();
        gNoPostTonemapGammaCorrectProgram.unload();
        gDeferredPostTonemapLegacyGammaCorrectProgram.unload();
        gNoPostTonemapLegacyGammaCorrectProgram.unload();
        // <FS:Trish> Sun rays, bloom and lens effects
        gFSSunRaysProgram.unload();
        gFSSunRaysCompositeProgram.unload();
        gFSUnderwaterRaysProgram.unload(); // <FS:Trish/> Underwater light rays
        gFSSpotVolumetricProgram.unload();
        gFSSpotVolumetricCompositeProgram.unload();
        gFSVolumetricCompositeProgram.unload(); // <FS:Trish/> FSRenderMergePostPasses
        gFSSpotVolumetricTemporalProgram.unload(); // <FS:Trish/>
        gFSPointLightScatterProgram.unload(); // <FS:Trish/> point lights glowing in fog
        gFSDustMotesProgram.unload(); // <FS:Trish/> Dust motes
        gFSBloomPrefilterProgram.unload();
        gFSBloomDownProgram.unload();
        gFSBloomUpProgram.unload();
        gFSBloomStreakProgram.unload(); // <FS:Trish/> Anamorphic streaks
        gFSDualFilterDownProgram.unload(); // <FS:Trish/> FSRenderDualFilterBlur
        gFSDualFilterUpProgram.unload(); // <FS:Trish/> FSRenderDualFilterBlur
        gFSLensDirtProgram.unload();
        gFSLensEffectsProgram.unload();
        // <FS:Trish> FSRenderLensFlareHQ
        gFSLensFlareStateProgram.unload();
        gFSLensFlarePickProgram.unload();
        gFSLensFlareSelectProgram.unload();
        gFSLensFlarePrepareProgram.unload();
        // </FS:Trish>
        gFSAvatarMatteProgram.unload();
        gFSPointShadowAtlasProgram.unload(); // <FS:Trish/> FSRenderLocalLightShadowDebug
        gFSDynResUpscaleProgram.unload(); // <FS:Trish/> Dynamic resolution
        gFSNISUpscaleProgram.unload(); // <FS:Trish/> NVIDIA Image Scaling
        gFSTAAResolveProgram.unload(); // <FS:Trish/> FSRenderTAA
        // <FS:Trish> FSRenderPhotoShadows
        gFSPhotoShadowAccumProgram.unload();
        gFSPhotoShadowApplyProgram.unload();
        // </FS:Trish>
        gFSTAASharpenProgram.unload(); // <FS:Trish/> FSRenderTAA
        gFSTAAOverlayDepthProgram.unload(); // <FS:Trish/> FSRenderTAA
        gFSTAADepthCopyProgram.unload(); // <FS:Trish/> FSRenderTAA
        // </FS:Trish>
        gFSSkinSSSProgram.unload(); // <FS:Trish/>
        gFSGTAOHalfProgram.unload(); // <FS:Trish/> Half-resolution GTAO
        // <FS:Trish> GCP: screen-space reflections
        gScreenSpaceReflTraceProgram.unload();
        gSSRAlphaProgram.unload();
        gSkinnedSSRAlphaProgram.unload();
        gSSRWaterProgram.unload();
        gHiZReduceProgram.unload();
        // </FS:Trish>
        gFSIndirectHalfProgram.unload(); // <FS:Trish/>
        gFSIndirectTemporalProgram.unload(); // <FS:Trish/>
        // <FS:Trish> WBOIT
        gFSWBOITCompositeProgram.unload();
        gFSWBOITGlassCompositeProgram.unload(); // FSRenderAlphaGlassScattering
        gFSAlphaWBOITShaders = false;
        gFSAlphaHybridOITShaders = false;
        gFSAlphaVBOITShaders = false;
        FSVBOIT::clearSplatPrograms();
        // </FS:Trish>
        FSLowResParticles::unloadShaders(); // <FS:Trish/> FSRenderLowResParticles
        unload_fs_colored_shadow_casters(); // <FS:Trish/>
        fsUnloadShadowSinglePassShaders(); // <FS:Trish/>
        fsGDDUnloadShaders(); // <FS:Trish/> FSPerfGPUDrivenDraws
        // <ID:VolumetricClouds>
        gIDCloudsProgram.unload();
        gIDCloudsFastProgram.unload();
        gIDCloudsCompositeProgram.unload();
        gIDCloudShadowProgram.unload();
        gIDCloudsReprojectProgram.unload();
        gIDCloudsUpsampleProgram.unload();
        gIDCloudsFroxelProgram.unload();
        gIDCloudsFroxelAccumProgram.unload();
        gIDCloudLightCacheProgram.unload();
        // </ID:VolumetricClouds>
        // <ID:Weather>
        gIDShelterProgram.unload();
        gIDShelterDebugProgram.unload();
        gIDWeatherCanopyProgram.unload();
        gIDWeatherFogWallsProgram.unload();
        gIDRainProgram.unload();
        gIDRainSplashProgram.unload();
        gIDRainFarProgram.unload();
        gIDRainWetUpdateProgram.unload();
        gIDRainWetProgram.unload();
        gIDDebrisProgram.unload();
        gIDWeatherTumbleweedProgram.unload();
        gIDWeatherTumbleweedMotionProgram.unload();
        gIDSnowPrintProgram.unload();
        gIDSnowBaseProgram.unload();
        gIDSnowPointsProgram.unload();
        gIDSnowShapeProgram.unload();
        gIDSnowCellsProgram.unload();
        gIDSnowDeepProgram.unload();
        gIDLightningProgram.unload();
        gIDAuroraFieldProgram.unload();
        gIDAuroraLightProgram.unload();
        gIDAuroraSkyProgram.unload();
        // </ID:Weather>

        for (auto i = 0; i < 4; ++i)
        {
            gFXAAProgram[i].unload();
            gSMAAEdgeDetectProgram[i].unload();
            gSMAABlendWeightsProgram[i].unload();
            gSMAANeighborhoodBlendProgram[i].unload();
        }
        gCASProgram.unload();
        gCASLegacyGammaProgram.unload();
        gEnvironmentMapProgram.unload();
        gDeferredWLSkyProgram.unload();
        gDeferredWLCloudProgram.unload();
        gDeferredWLSunProgram.unload();
        gDeferredWLMoonProgram.unload();
        gDeferredStarProgram.unload();
        gDeferredFullbrightShinyProgram.unload();
        gHUDFullbrightShinyProgram.unload();
        gDeferredSkinnedFullbrightShinyProgram.unload();
        gDeferredSkinnedFullbrightProgram.unload();
        gDeferredSkinnedFullbrightAlphaMaskProgram.unload();
        gDeferredSkinnedFullbrightAlphaMaskAlphaProgram.unload();

        gDeferredHighlightProgram.unload();

        gNormalMapGenProgram.unload();
        gDeferredGenBrdfLutProgram.unload();
        gDeferredBufferVisualProgram.unload();

        for (U32 i = 0; i < LLMaterial::SHADER_COUNT*2; ++i)
        {
            gDeferredMaterialProgram[i].unload();
        }

        gHUDPBROpaqueProgram.unload();
        gPBRGlowProgram.unload();
        gDeferredPBROpaqueProgram.unload();
        gGLTFPBRMetallicRoughnessProgram.unload();
        gDeferredSkinnedPBROpaqueProgram.unload();
        gDeferredPBRAlphaProgram.unload();
        gDeferredSkinnedPBRAlphaProgram.unload();
        for (U32 paint_type = 0; paint_type < TERRAIN_PAINT_TYPE_COUNT; ++paint_type)
        {
            gDeferredPBRTerrainProgram[paint_type].unload();
        }

        // [RLVa:KB] - @setsphere
        gRlvSphereProgram.unload();
        // [/RLVa:KB]
        return true;
    }

    bool success = true;

    if (success)
    {
        gDeferredHighlightProgram.mName = "Deferred Highlight Shader";
        gDeferredHighlightProgram.mShaderFiles.clear();
        gDeferredHighlightProgram.mShaderFiles.push_back(make_pair("interface/highlightV.glsl", GL_VERTEX_SHADER));
        gDeferredHighlightProgram.mShaderFiles.push_back(make_pair("deferred/highlightF.glsl", GL_FRAGMENT_SHADER));
        gDeferredHighlightProgram.mShaderLevel = mShaderLevel[SHADER_INTERFACE];
        add_common_permutations(&gDeferredHighlightProgram);
        success = gDeferredHighlightProgram.createShader();
    }

    if (success)
    {
        gDeferredDiffuseProgram.mName = "Deferred Diffuse Shader";
        gDeferredDiffuseProgram.mFeatures.hasSrgb = true;
        gDeferredDiffuseProgram.mShaderFiles.clear();
        gDeferredDiffuseProgram.mShaderFiles.push_back(make_pair("deferred/diffuseV.glsl", GL_VERTEX_SHADER));
        gDeferredDiffuseProgram.mShaderFiles.push_back(make_pair("deferred/diffuseIndexedF.glsl", GL_FRAGMENT_SHADER));
        gDeferredDiffuseProgram.mFeatures.mIndexedTextureChannels = LLGLSLShader::sIndexedTextureChannels;
        gDeferredDiffuseProgram.mShaderLevel = mShaderLevel[SHADER_DEFERRED];
        add_common_permutations(&gDeferredDiffuseProgram);
        add_fade_in(&gDeferredDiffuseProgram); // <FS:Trish/>
        success = make_rigged_variant(gDeferredDiffuseProgram, gDeferredSkinnedDiffuseProgram);
        success = success && gDeferredDiffuseProgram.createShader();
    }

    if (success)
    {
        gDeferredDiffuseAlphaMaskProgram.mName = "Deferred Diffuse Alpha Mask Shader";
        gDeferredDiffuseAlphaMaskProgram.mShaderFiles.clear();
        gDeferredDiffuseAlphaMaskProgram.mShaderFiles.push_back(make_pair("deferred/diffuseV.glsl", GL_VERTEX_SHADER));
        gDeferredDiffuseAlphaMaskProgram.mShaderFiles.push_back(make_pair("deferred/diffuseAlphaMaskIndexedF.glsl", GL_FRAGMENT_SHADER));
        gDeferredDiffuseAlphaMaskProgram.mFeatures.mIndexedTextureChannels = LLGLSLShader::sIndexedTextureChannels;
        gDeferredDiffuseAlphaMaskProgram.mShaderLevel = mShaderLevel[SHADER_DEFERRED];
        add_common_permutations(&gDeferredDiffuseAlphaMaskProgram);
        add_fade_in(&gDeferredDiffuseAlphaMaskProgram); // <FS:Trish/>
        success = make_rigged_variant(gDeferredDiffuseAlphaMaskProgram, gDeferredSkinnedDiffuseAlphaMaskProgram);
        success = success && gDeferredDiffuseAlphaMaskProgram.createShader();
    }

    if (success)
    {
        gDeferredNonIndexedDiffuseAlphaMaskProgram.mName = "Deferred Diffuse Non-Indexed Alpha Mask Shader";
        gDeferredNonIndexedDiffuseAlphaMaskProgram.mShaderFiles.clear();
        gDeferredNonIndexedDiffuseAlphaMaskProgram.mShaderFiles.push_back(make_pair("deferred/diffuseV.glsl", GL_VERTEX_SHADER));
        gDeferredNonIndexedDiffuseAlphaMaskProgram.mShaderFiles.push_back(make_pair("deferred/diffuseAlphaMaskF.glsl", GL_FRAGMENT_SHADER));
        gDeferredNonIndexedDiffuseAlphaMaskProgram.mShaderLevel = mShaderLevel[SHADER_DEFERRED];
        add_common_permutations(&gDeferredNonIndexedDiffuseAlphaMaskProgram);
        add_fade_in(&gDeferredNonIndexedDiffuseAlphaMaskProgram); // <FS:Trish/>
        success = gDeferredNonIndexedDiffuseAlphaMaskProgram.createShader();
        llassert(success);
    }

    if (success)
    {
        gDeferredNonIndexedDiffuseAlphaMaskNoColorProgram.mName = "Deferred Diffuse Non-Indexed Alpha Mask No Color Shader";
        gDeferredNonIndexedDiffuseAlphaMaskNoColorProgram.mShaderFiles.clear();
        gDeferredNonIndexedDiffuseAlphaMaskNoColorProgram.mShaderFiles.push_back(make_pair("deferred/diffuseNoColorV.glsl", GL_VERTEX_SHADER));
        gDeferredNonIndexedDiffuseAlphaMaskNoColorProgram.mShaderFiles.push_back(make_pair("deferred/diffuseAlphaMaskNoColorF.glsl", GL_FRAGMENT_SHADER));
        gDeferredNonIndexedDiffuseAlphaMaskNoColorProgram.mShaderLevel = mShaderLevel[SHADER_DEFERRED];
        add_common_permutations(&gDeferredNonIndexedDiffuseAlphaMaskNoColorProgram);
        add_fade_in(&gDeferredNonIndexedDiffuseAlphaMaskNoColorProgram); // <FS:Trish/>
        success = gDeferredNonIndexedDiffuseAlphaMaskNoColorProgram.createShader();
        llassert(success);
    }

    if (success)
    {
        gDeferredBumpProgram.mName = "Deferred Bump Shader";
        gDeferredBumpProgram.mShaderFiles.clear();
        gDeferredBumpProgram.mShaderFiles.push_back(make_pair("deferred/bumpV.glsl", GL_VERTEX_SHADER));
        gDeferredBumpProgram.mShaderFiles.push_back(make_pair("deferred/bumpF.glsl", GL_FRAGMENT_SHADER));
        gDeferredBumpProgram.mShaderLevel = mShaderLevel[SHADER_DEFERRED];
        add_common_permutations(&gDeferredBumpProgram);
        add_fade_in(&gDeferredBumpProgram); // <FS:Trish/>
        add_specular_aa(&gDeferredBumpProgram); // <FS:Trish/>
        success = make_rigged_variant(gDeferredBumpProgram, gDeferredSkinnedBumpProgram);
        success = success && gDeferredBumpProgram.createShader();
        llassert(success);
    }

    gDeferredMaterialProgram[1].mFeatures.hasLighting = false;
    gDeferredMaterialProgram[5].mFeatures.hasLighting = false;
    gDeferredMaterialProgram[9].mFeatures.hasLighting = false;
    gDeferredMaterialProgram[13].mFeatures.hasLighting = false;
    gDeferredMaterialProgram[1+LLMaterial::SHADER_COUNT].mFeatures.hasLighting = false;
    gDeferredMaterialProgram[5+LLMaterial::SHADER_COUNT].mFeatures.hasLighting = false;
    gDeferredMaterialProgram[9+LLMaterial::SHADER_COUNT].mFeatures.hasLighting = false;
    gDeferredMaterialProgram[13+LLMaterial::SHADER_COUNT].mFeatures.hasLighting = false;

    for (U32 i = 0; i < LLMaterial::SHADER_COUNT*2; ++i)
    {
        if (success)
        {
            bool has_skin = i & 0x10;

            if (!has_skin)
            {
                mShaderList.push_back(&gDeferredMaterialProgram[i]);
                gDeferredMaterialProgram[i].mName = llformat("Material Shader %d", i);
            }
            else
            {
                gDeferredMaterialProgram[i].mName = llformat("Skinned Material Shader %d", i);
            }

            U32 alpha_mode = i & 0x3;

            gDeferredMaterialProgram[i].mShaderFiles.clear();
            gDeferredMaterialProgram[i].mShaderFiles.push_back(make_pair("deferred/materialV.glsl", GL_VERTEX_SHADER));
            gDeferredMaterialProgram[i].mShaderFiles.push_back(make_pair("deferred/materialF.glsl", GL_FRAGMENT_SHADER));
            gDeferredMaterialProgram[i].mShaderLevel = mShaderLevel[SHADER_DEFERRED];

            gDeferredMaterialProgram[i].clearPermutations();

            bool has_normal_map   = (i & 0x8) > 0;
            bool has_specular_map = (i & 0x4) > 0;

            if (has_normal_map)
            {
                gDeferredMaterialProgram[i].addPermutation("HAS_NORMAL_MAP", "1");
            }

            if (has_specular_map)
            {
                gDeferredMaterialProgram[i].addPermutation("HAS_SPECULAR_MAP", "1");
            }

            gDeferredMaterialProgram[i].addPermutation("DIFFUSE_ALPHA_MODE", llformat("%d", alpha_mode));

            if (alpha_mode != 0)
            {
                gDeferredMaterialProgram[i].mFeatures.hasAlphaMask = true;
                gDeferredMaterialProgram[i].addPermutation("HAS_ALPHA_MASK", "1");
            }

            if (use_sun_shadow)
            {
                gDeferredMaterialProgram[i].addPermutation("HAS_SUN_SHADOW", "1");
            }

            add_common_permutations(&gDeferredMaterialProgram[i]);
            add_specular_aa(&gDeferredMaterialProgram[i]); // <FS:Trish/>
            add_fade_in(&gDeferredMaterialProgram[i]); // <FS:Trish/>

            gDeferredMaterialProgram[i].mFeatures.hasSrgb = true;
            gDeferredMaterialProgram[i].mFeatures.calculatesAtmospherics = true;
            gDeferredMaterialProgram[i].mFeatures.hasAtmospherics = true;
            gDeferredMaterialProgram[i].mFeatures.hasGamma = true;
            gDeferredMaterialProgram[i].mFeatures.hasShadows = use_sun_shadow;
            gDeferredMaterialProgram[i].mFeatures.hasReflectionProbes = true;

            if (has_skin)
            {
                gDeferredMaterialProgram[i].addPermutation("HAS_SKIN", "1");
                gDeferredMaterialProgram[i].mFeatures.hasObjectSkinning = true;
                // <FS:Trish> Two-pass rigged alpha, blended alpha mode only
                if (alpha_mode == LLMaterial::DIFFUSE_ALPHA_MODE_BLEND && fs_use_hair_two_pass())
                {
                    gDeferredMaterialProgram[i].addPermutation("FS_HAIR", "1");
                }
                // Hybrid OIT: the rigged fringe accumulates too
                if (alpha_mode == LLMaterial::DIFFUSE_ALPHA_MODE_BLEND && gFSAlphaHybridOITShaders)
                {
                    gDeferredMaterialProgram[i].addPermutation("FS_WBOIT", "1");
                    add_fs_vboit(gDeferredMaterialProgram[i]); // <FS:Trish/> FSRenderAlphaVBOIT
                }
                // </FS:Trish>
            }
            else
            {
                gDeferredMaterialProgram[i].mRiggedVariant = &gDeferredMaterialProgram[i + 0x10];
                // <FS:Trish> WBOIT, blended alpha mode only
                if (use_wboit && alpha_mode == LLMaterial::DIFFUSE_ALPHA_MODE_BLEND)
                {
                    gDeferredMaterialProgram[i].addPermutation("FS_WBOIT", "1");
                    add_fs_vboit(gDeferredMaterialProgram[i]); // <FS:Trish/> FSRenderAlphaVBOIT
                }
                // Hybrid OIT: in-world alpha gets the core and fringe split too
                if (gFSAlphaHybridOITShaders && alpha_mode == LLMaterial::DIFFUSE_ALPHA_MODE_BLEND)
                {
                    gDeferredMaterialProgram[i].addPermutation("FS_HAIR", "1");
                }
                // </FS:Trish>
            // <FS:Trish>
            }
            // </FS:Trish>

            FSVBOIT::noteSplatSource(gDeferredMaterialProgram[i]); // <FS:Trish/> FSRenderAlphaVBOIT: its splat copy, if it has FS_VBOIT
            success = gDeferredMaterialProgram[i].createShader();
            llassert(success);
        }
    }

    gDeferredMaterialProgram[1].mFeatures.hasLighting = true;
    gDeferredMaterialProgram[5].mFeatures.hasLighting = true;
    gDeferredMaterialProgram[9].mFeatures.hasLighting = true;
    gDeferredMaterialProgram[13].mFeatures.hasLighting = true;
    gDeferredMaterialProgram[1+LLMaterial::SHADER_COUNT].mFeatures.hasLighting = true;
    gDeferredMaterialProgram[5+LLMaterial::SHADER_COUNT].mFeatures.hasLighting = true;
    gDeferredMaterialProgram[9+LLMaterial::SHADER_COUNT].mFeatures.hasLighting = true;
    gDeferredMaterialProgram[13+LLMaterial::SHADER_COUNT].mFeatures.hasLighting = true;

    if (success)
    {
        gDeferredPBROpaqueProgram.mName = "Deferred PBR Opaque Shader";
        gDeferredPBROpaqueProgram.mFeatures.hasSrgb = true;

        gDeferredPBROpaqueProgram.mShaderFiles.clear();
        gDeferredPBROpaqueProgram.mShaderFiles.push_back(make_pair("deferred/pbropaqueV.glsl", GL_VERTEX_SHADER));
        gDeferredPBROpaqueProgram.mShaderFiles.push_back(make_pair("deferred/pbropaqueF.glsl", GL_FRAGMENT_SHADER));
        gDeferredPBROpaqueProgram.mShaderLevel = mShaderLevel[SHADER_DEFERRED];
        gDeferredPBROpaqueProgram.clearPermutations();

        add_common_permutations(&gDeferredPBROpaqueProgram);
        add_fade_in(&gDeferredPBROpaqueProgram); // <FS:Trish/>
        add_specular_aa(&gDeferredPBROpaqueProgram); // <FS:Trish/>

        success = make_rigged_variant(gDeferredPBROpaqueProgram, gDeferredSkinnedPBROpaqueProgram);
        if (success)
        {
            success = gDeferredPBROpaqueProgram.createShader();
        }
        llassert(success);
    }

    if (gSavedSettings.getBOOL("GLTFEnabled"))
    {
        if (success)
        {
            gGLTFPBRMetallicRoughnessProgram.mName = "GLTF PBR Metallic Roughness Shader";
            gGLTFPBRMetallicRoughnessProgram.mFeatures.hasSrgb = true;

            gGLTFPBRMetallicRoughnessProgram.mShaderFiles.clear();
            gGLTFPBRMetallicRoughnessProgram.mShaderFiles.push_back(make_pair("gltf/pbrmetallicroughnessV.glsl", GL_VERTEX_SHADER));
            gGLTFPBRMetallicRoughnessProgram.mShaderFiles.push_back(make_pair("gltf/pbrmetallicroughnessF.glsl", GL_FRAGMENT_SHADER));
            gGLTFPBRMetallicRoughnessProgram.mShaderLevel = mShaderLevel[SHADER_DEFERRED];
            gGLTFPBRMetallicRoughnessProgram.clearPermutations();

            add_common_permutations(&gGLTFPBRMetallicRoughnessProgram);

            success = make_gltf_variants(gGLTFPBRMetallicRoughnessProgram, use_sun_shadow);

            //llassert(success);
            if (!success)
            {
                LL_WARNS() << "Failed to create GLTF PBR Metallic Roughness Shader, disabling!" << LL_ENDL;
                gSavedSettings.setBOOL("RenderCanUseGLTFPBROpaqueShaders", false);
                // continue as if this shader never happened
                success = true;
            }
        }
    }

    if (success)
    {
        gPBRGlowProgram.mName = " PBR Glow Shader";
        gPBRGlowProgram.mFeatures.hasSrgb = true;
        gPBRGlowProgram.mShaderFiles.clear();
        gPBRGlowProgram.mShaderFiles.push_back(make_pair("deferred/pbrglowV.glsl", GL_VERTEX_SHADER));
        gPBRGlowProgram.mShaderFiles.push_back(make_pair("deferred/pbrglowF.glsl", GL_FRAGMENT_SHADER));
        gPBRGlowProgram.mShaderLevel = mShaderLevel[SHADER_DEFERRED];

        add_common_permutations(&gPBRGlowProgram);

        success = make_rigged_variant(gPBRGlowProgram, gPBRGlowSkinnedProgram);
        if (success)
        {
            success = gPBRGlowProgram.createShader();
        }
        llassert(success);
    }

    if (success)
    {
        gHUDPBROpaqueProgram.mName = "HUD PBR Opaque Shader";
        gHUDPBROpaqueProgram.mFeatures.hasSrgb = true;
        gHUDPBROpaqueProgram.mShaderFiles.clear();
        gHUDPBROpaqueProgram.mShaderFiles.push_back(make_pair("deferred/pbropaqueV.glsl", GL_VERTEX_SHADER));
        gHUDPBROpaqueProgram.mShaderFiles.push_back(make_pair("deferred/pbropaqueF.glsl", GL_FRAGMENT_SHADER));
        gHUDPBROpaqueProgram.mShaderLevel = mShaderLevel[SHADER_DEFERRED];
        gHUDPBROpaqueProgram.clearPermutations();
        gHUDPBROpaqueProgram.addPermutation("IS_HUD", "1");

        add_common_permutations(&gHUDPBROpaqueProgram);

        success = gHUDPBROpaqueProgram.createShader();

        llassert(success);
    }

    if (success)
    {
        LLGLSLShader* shader = &gDeferredPBRAlphaProgram;
        shader->mName = "Deferred PBR Alpha Shader";

        shader->mFeatures.calculatesLighting = false;
        shader->mFeatures.hasLighting = false;
        shader->mFeatures.isAlphaLighting = true;
        shader->mFeatures.hasSrgb = true;
        shader->mFeatures.calculatesAtmospherics = true;
        shader->mFeatures.hasAtmospherics = true;
        shader->mFeatures.hasGamma = true;
        shader->mFeatures.hasShadows = use_sun_shadow;
        shader->mFeatures.isDeferred = true; // include deferredUtils
        shader->mFeatures.hasReflectionProbes = mShaderLevel[SHADER_DEFERRED];

        shader->mShaderFiles.clear();
        shader->mShaderFiles.push_back(make_pair("deferred/pbralphaV.glsl", GL_VERTEX_SHADER));
        shader->mShaderFiles.push_back(make_pair("deferred/pbralphaF.glsl", GL_FRAGMENT_SHADER));

        shader->clearPermutations();

        U32 alpha_mode = LLMaterial::DIFFUSE_ALPHA_MODE_BLEND;
        shader->addPermutation("DIFFUSE_ALPHA_MODE", llformat("%d", alpha_mode));
        shader->addPermutation("HAS_NORMAL_MAP", "1");
        shader->addPermutation("HAS_SPECULAR_MAP", "1"); // PBR: Packed: Occlusion, Metal, Roughness
        shader->addPermutation("HAS_EMISSIVE_MAP", "1");
        shader->addPermutation("USE_VERTEX_COLOR", "1");

        add_common_permutations(shader);

        if (use_sun_shadow)
        {
            shader->addPermutation("HAS_SUN_SHADOW", "1");
        }

        shader->mShaderLevel = mShaderLevel[SHADER_DEFERRED];
        add_specular_aa(shader); // <FS:Trish/>
        add_fade_in(shader); // <FS:Trish/>
        // <FS:Trish> Two-pass rigged alpha
        //success = make_rigged_variant(*shader, gDeferredSkinnedPBRAlphaProgram);
        success = make_rigged_variant_fs_hair(*shader, gDeferredSkinnedPBRAlphaProgram);
        // </FS:Trish>
        // <FS:Trish> WBOIT, after the rigged variant copied the defines: rigged alpha stays sorted
        if (use_wboit)
        {
            shader->addPermutation("FS_WBOIT", "1");
            add_fs_vboit(*shader); // <FS:Trish/> FSRenderAlphaVBOIT
        }
        // </FS:Trish>
        FSVBOIT::noteSplatSource(*shader); // <FS:Trish/> FSRenderAlphaVBOIT: its splat copy
        if (success)
        {
            success = shader->createShader();
        }
        llassert(success);

        // Alpha Shader Hack
        // See: LLRender::syncMatrices()
        shader->mFeatures.calculatesLighting = true;
        shader->mFeatures.hasLighting = true;

        shader->mRiggedVariant->mFeatures.calculatesLighting = true;
        shader->mRiggedVariant->mFeatures.hasLighting = true;
    }

    if (success)
    {
        LLGLSLShader* shader = &gHUDPBRAlphaProgram;
        shader->mName = "HUD PBR Alpha Shader";

        shader->mFeatures.hasSrgb = true;

        shader->mShaderFiles.clear();
        shader->mShaderFiles.push_back(make_pair("deferred/pbralphaV.glsl", GL_VERTEX_SHADER));
        shader->mShaderFiles.push_back(make_pair("deferred/pbralphaF.glsl", GL_FRAGMENT_SHADER));

        shader->clearPermutations();

        shader->addPermutation("IS_HUD", "1");

        add_common_permutations(shader);

        shader->mShaderLevel = mShaderLevel[SHADER_DEFERRED];
        success = shader->createShader();
        llassert(success);
    }

    if (success)
    {
        S32 detail = gSavedSettings.getS32("RenderTerrainPBRDetail");
        detail = llclamp(detail, TERRAIN_PBR_DETAIL_MIN, TERRAIN_PBR_DETAIL_MAX);
        const S32 mapping = clamp_terrain_mapping(gSavedSettings.getS32("RenderTerrainPBRPlanarSampleCount"));
        // <FS:Trish>
        // Faceted terrain shading is a fragment-stage choice, not a surface-data one: a
        // per-triangle normal has no per-vertex representation on a mesh whose vertices are
        // shared, so pbrterrainF derives it from position derivatives instead. See
        // terrain_geometric_normal().
        const bool flat_normals = gSavedSettings.getBOOL("RenderTerrainPBRNormalsEnabled");
        // </FS:Trish>
        for (U32 paint_type = 0; paint_type < TERRAIN_PAINT_TYPE_COUNT; ++paint_type)
        {
            LLGLSLShader* shader = &gDeferredPBRTerrainProgram[paint_type];
            // <FS:Trish>
            // shader->mName = llformat("Deferred PBR Terrain Shader %d %s %s",
            //         detail,
            //         (paint_type == TERRAIN_PAINT_TYPE_PBR_PAINTMAP ? "paintmap" : "heightmap-with-noise"),
            //         (mapping == 1 ? "flat" : "triplanar"));
            shader->mName = llformat("Deferred PBR Terrain Shader %d %s %s %s",
            // </FS:Trish>
                    detail,
                    (paint_type == TERRAIN_PAINT_TYPE_PBR_PAINTMAP ? "paintmap" : "heightmap-with-noise"),
                    // <FS:Trish>
                    (mapping == 1 ? "flat" : "triplanar"),
                    (flat_normals ? "faceted" : "smooth"));
                    // </FS:Trish>
            shader->mFeatures.hasSrgb = true;
            shader->mFeatures.isAlphaLighting = true;
            shader->mFeatures.calculatesAtmospherics = true;
            shader->mFeatures.hasAtmospherics = true;
            shader->mFeatures.hasGamma = true;
            shader->mFeatures.hasTransport = true;
            shader->mFeatures.isPBRTerrain = true;

            shader->mShaderFiles.clear();
            shader->mShaderFiles.push_back(make_pair("deferred/pbrterrainV.glsl", GL_VERTEX_SHADER));
            shader->mShaderFiles.push_back(make_pair("deferred/pbrterrainF.glsl", GL_FRAGMENT_SHADER));
            shader->mShaderLevel = mShaderLevel[SHADER_DEFERRED];
            shader->addPermutation("TERRAIN_PBR_DETAIL", llformat("%d", detail));
            shader->addPermutation("TERRAIN_PAINT_TYPE", llformat("%d", paint_type));
            shader->addPermutation("TERRAIN_PLANAR_TEXTURE_SAMPLE_COUNT", llformat("%d", mapping));
            // <FS:Trish>
            if (flat_normals)
            {
                shader->addPermutation("TERRAIN_FLAT_NORMALS", "1");
            }
            // </FS:Trish>

            add_common_permutations(shader);
            add_specular_aa(shader); // <FS:Trish/>
            add_terrain_anti_tiling(shader); // <FS:Trish/>

            success = success && shader->createShader();
            llassert(success);
        }
    }

    if (success)
    {
        gDeferredTreeProgram.mName = "Deferred Tree Shader";
        gDeferredTreeProgram.mShaderFiles.clear();
        gDeferredTreeProgram.mShaderFiles.push_back(make_pair("deferred/treeV.glsl", GL_VERTEX_SHADER));
        gDeferredTreeProgram.mShaderFiles.push_back(make_pair("deferred/treeF.glsl", GL_FRAGMENT_SHADER));
        gDeferredTreeProgram.mShaderLevel = mShaderLevel[SHADER_DEFERRED];

        add_common_permutations(&gDeferredTreeProgram);

        success = gDeferredTreeProgram.createShader();
    }

    if (success)
    {
        gDeferredTreeShadowProgram.mName = "Deferred Tree Shadow Shader";
        gDeferredTreeShadowProgram.mShaderFiles.clear();
        gDeferredTreeShadowProgram.mShaderFiles.push_back(make_pair("deferred/treeShadowV.glsl", GL_VERTEX_SHADER));
        gDeferredTreeShadowProgram.mShaderFiles.push_back(make_pair("deferred/treeShadowF.glsl", GL_FRAGMENT_SHADER));
        gDeferredTreeShadowProgram.mShaderLevel = mShaderLevel[SHADER_DEFERRED];
        gDeferredTreeShadowProgram.mRiggedVariant = &gDeferredSkinnedTreeShadowProgram;
        success = gDeferredTreeShadowProgram.createShader();
        llassert(success);
    }

    if (success)
    {
        gDeferredSkinnedTreeShadowProgram.mName = "Deferred Skinned Tree Shadow Shader";
        gDeferredSkinnedTreeShadowProgram.mShaderFiles.clear();
        gDeferredSkinnedTreeShadowProgram.mFeatures.hasObjectSkinning = true;
        gDeferredSkinnedTreeShadowProgram.mShaderFiles.push_back(make_pair("deferred/treeShadowSkinnedV.glsl", GL_VERTEX_SHADER));
        gDeferredSkinnedTreeShadowProgram.mShaderFiles.push_back(make_pair("deferred/treeShadowF.glsl", GL_FRAGMENT_SHADER));
        gDeferredSkinnedTreeShadowProgram.mShaderLevel = mShaderLevel[SHADER_DEFERRED];
        success = gDeferredSkinnedTreeShadowProgram.createShader();
        llassert(success);
    }

    if (success)
    {
        gDeferredImpostorProgram.mName = "Deferred Impostor Shader";
        gDeferredImpostorProgram.mFeatures.hasSrgb = true;
        gDeferredImpostorProgram.mShaderFiles.clear();
        gDeferredImpostorProgram.mShaderFiles.push_back(make_pair("deferred/impostorV.glsl", GL_VERTEX_SHADER));
        gDeferredImpostorProgram.mShaderFiles.push_back(make_pair("deferred/impostorF.glsl", GL_FRAGMENT_SHADER));
        gDeferredImpostorProgram.mShaderLevel = mShaderLevel[SHADER_DEFERRED];

        add_common_permutations(&gDeferredImpostorProgram);

        success = gDeferredImpostorProgram.createShader();
        llassert(success);
    }

    // <FS:Trish> FSRenderLocalLightShadows: a local light program with the shadow map lookup is built
    // outside the parallel compile batch, so a failure shows at once. It is then built again without
    // the lookup, and its lights stay unshadowed instead of the deferred shaders failing.
    auto fs_create_light_program = [this](LLGLSLShader& shader) -> bool
    {
        if (!shader.mDefines.count("FS_POINT_SHADOW_MAP"))
        {
            return shader.createShader();
        }
        const bool fs_batching = mFSBatching;
        mFSBatching = false;
        bool built = shader.createShader();
        if (!built)
        {
            LL_WARNS("Shader") << shader.mName << " failed with the local light shadow maps, built without them" << LL_ENDL;
            fs_remove_local_light_shadows(shader);
            built = shader.createShader();
        }
        mFSBatching = fs_batching;
        return built;
    };
    // </FS:Trish>

    if (success)
    {
        gDeferredLightProgram.mName = "Deferred Light Shader";
        gDeferredLightProgram.mFeatures.isDeferred = true;
        gDeferredLightProgram.mFeatures.hasFullGBuffer = true;
        gDeferredLightProgram.mFeatures.hasShadows = true;
        gDeferredLightProgram.mFeatures.hasSrgb = true;

        gDeferredLightProgram.mShaderFiles.clear();
        gDeferredLightProgram.mShaderFiles.push_back(make_pair("deferred/pointLightV.glsl", GL_VERTEX_SHADER));
        gDeferredLightProgram.mShaderFiles.push_back(make_pair("deferred/pointLightF.glsl", GL_FRAGMENT_SHADER));
        gDeferredLightProgram.mShaderLevel = mShaderLevel[SHADER_DEFERRED];

        gDeferredLightProgram.clearPermutations();

        add_common_permutations(&gDeferredLightProgram);
        fs_add_skin_lighting(gDeferredLightProgram, false); // <FS:Trish/>
        fs_add_local_light_shadows(gDeferredLightProgram); // <FS:Trish/>

        //success = gDeferredLightProgram.createShader();
        success = fs_create_light_program(gDeferredLightProgram); // <FS:Trish/>
        llassert(success);
    }

    // <FS:Trish> Instanced point lights, built only while FSPerfBatchedLocalLights is on.
    // A failed build is not fatal: the pipeline keeps the stock per-light path.
    static LLCachedControl<bool> fs_batched_lights(gSavedSettings, "FSPerfBatchedLocalLights", false);
    if (success && fs_batched_lights)
    {
        gFSBatchedPointLightProgram.mName = "FS Batched Point Light Shader";
        gFSBatchedPointLightProgram.mFeatures.isDeferred = true;
        gFSBatchedPointLightProgram.mFeatures.hasFullGBuffer = true;
        gFSBatchedPointLightProgram.mFeatures.hasShadows = true;
        gFSBatchedPointLightProgram.mFeatures.hasSrgb = true;

        gFSBatchedPointLightProgram.mShaderFiles.clear();
        gFSBatchedPointLightProgram.mShaderFiles.push_back(make_pair("deferred/fsBatchedPointLightV.glsl", GL_VERTEX_SHADER));
        gFSBatchedPointLightProgram.mShaderFiles.push_back(make_pair("deferred/pointLightF.glsl", GL_FRAGMENT_SHADER));
        gFSBatchedPointLightProgram.mShaderLevel = mShaderLevel[SHADER_DEFERRED];

        gFSBatchedPointLightProgram.clearPermutations();
        gFSBatchedPointLightProgram.addPermutation("FS_BATCHED_LIGHTS", "1");

        add_common_permutations(&gFSBatchedPointLightProgram);
        fs_add_skin_lighting(gFSBatchedPointLightProgram, false);

        // Built outside the parallel compile batch: a failure there loads the whole deferred
        // phase again (about 30 s on AMD), and setupProgram needs the linked program
        const bool fs_batching = mFSBatching;
        mFSBatching = false;
        const bool fs_built = gFSBatchedPointLightProgram.createShader();
        mFSBatching = fs_batching;
        if (fs_built)
        {
            FSPointLightBatch::setupProgram(gFSBatchedPointLightProgram);
        }
        else
        {
            LL_WARNS("Shader") << "Batched point light shader failed, using per-light drawing" << LL_ENDL;
            gFSBatchedPointLightProgram.unload();
        }
    }
    // </FS:Trish>

    for (U32 i = 0; i < LL_DEFERRED_MULTI_LIGHT_COUNT; i++)
    {
        if (success)
        {
            gDeferredMultiLightProgram[i].mName = llformat("Deferred MultiLight Shader %d", i);
            gDeferredMultiLightProgram[i].mFeatures.isDeferred = true;
            gDeferredMultiLightProgram[i].mFeatures.hasFullGBuffer = true;
            gDeferredMultiLightProgram[i].mFeatures.hasShadows = true;
            gDeferredMultiLightProgram[i].mFeatures.hasSrgb = true;

            gDeferredMultiLightProgram[i].clearPermutations();
            gDeferredMultiLightProgram[i].mShaderFiles.clear();
            gDeferredMultiLightProgram[i].mShaderFiles.push_back(make_pair("deferred/multiPointLightV.glsl", GL_VERTEX_SHADER));
            gDeferredMultiLightProgram[i].mShaderFiles.push_back(make_pair("deferred/multiPointLightF.glsl", GL_FRAGMENT_SHADER));
            gDeferredMultiLightProgram[i].mShaderLevel = mShaderLevel[SHADER_DEFERRED];
            gDeferredMultiLightProgram[i].addPermutation("LIGHT_COUNT", llformat("%d", i+1));

            add_common_permutations(&gDeferredMultiLightProgram[i]);
            fs_add_skin_lighting(gDeferredMultiLightProgram[i], false); // <FS:Trish/>
            fs_add_local_light_shadows(gDeferredMultiLightProgram[i]); // <FS:Trish/>

            //success = gDeferredMultiLightProgram[i].createShader();
            success = fs_create_light_program(gDeferredMultiLightProgram[i]); // <FS:Trish/>
            llassert(success);
        }
    }

    // <FS:Trish> Clustered point lights (FSRenderClusteredLights): the multi light program's maths
    // over each pixel's cluster of lights. Optional: if it fails to build, the stock passes stay.
    if (success)
    {
        gFSClusteredLightProgram.mName = "FS Clustered Light Shader";
        gFSClusteredLightProgram.mFeatures.isDeferred = true;
        gFSClusteredLightProgram.mFeatures.hasFullGBuffer = true;
        gFSClusteredLightProgram.mFeatures.hasShadows = true;
        gFSClusteredLightProgram.mFeatures.hasSrgb = true;

        gFSClusteredLightProgram.clearPermutations();
        gFSClusteredLightProgram.mShaderFiles.clear();
        gFSClusteredLightProgram.mShaderFiles.push_back(make_pair("deferred/multiPointLightV.glsl", GL_VERTEX_SHADER));
        gFSClusteredLightProgram.mShaderFiles.push_back(make_pair("deferred/fsClusteredLightF.glsl", GL_FRAGMENT_SHADER));
        // the light loop, shared with the tiled sun light pass (FSPerfTiledClusteredLights)
        gFSClusteredLightProgram.mShaderFiles.push_back(make_pair("deferred/fsClusteredLightUtilF.glsl", GL_FRAGMENT_SHADER));
        gFSClusteredLightProgram.mShaderLevel = mShaderLevel[SHADER_DEFERRED];

        add_common_permutations(&gFSClusteredLightProgram);
        fs_add_skin_lighting(gFSClusteredLightProgram, false);
        fs_add_local_light_shadows(gFSClusteredLightProgram); // the local light shadow maps

        // Built outside the parallel compile batch, like the batched point lights: a failure
        // there would load the whole deferred phase again
        const bool fs_batching = mFSBatching;
        mFSBatching = false;
        const bool fs_built = fs_create_light_program(gFSClusteredLightProgram);
        mFSBatching = fs_batching;
        if (!fs_built)
        {
            LL_WARNS("Shader") << "Clustered light shader failed, using the stock point light passes" << LL_ENDL;
            gFSClusteredLightProgram.unload();
        }
    }
    // </FS:Trish>

    if (success)
    {
        gDeferredSpotLightProgram.mName = "Deferred SpotLight Shader";
        gDeferredSpotLightProgram.mShaderFiles.clear();
        gDeferredSpotLightProgram.mFeatures.hasSrgb = true;
        gDeferredSpotLightProgram.mFeatures.isDeferred = true;
        gDeferredSpotLightProgram.mFeatures.hasFullGBuffer = true;
        gDeferredSpotLightProgram.mFeatures.hasShadows = true;

        gDeferredSpotLightProgram.clearPermutations();
        gDeferredSpotLightProgram.mShaderFiles.push_back(make_pair("deferred/pointLightV.glsl", GL_VERTEX_SHADER));
        gDeferredSpotLightProgram.mShaderFiles.push_back(make_pair("deferred/spotLightF.glsl", GL_FRAGMENT_SHADER));
        gDeferredSpotLightProgram.mShaderLevel = mShaderLevel[SHADER_DEFERRED];

        add_common_permutations(&gDeferredSpotLightProgram);
        fs_add_spot_shadow_extra(gDeferredSpotLightProgram); // <FS:Trish/>
        fs_add_skin_lighting(gDeferredSpotLightProgram, false); // <FS:Trish/>

        success = gDeferredSpotLightProgram.createShader();
        llassert(success);
    }

    if (success)
    {
        gDeferredMultiSpotLightProgram.mName = "Deferred MultiSpotLight Shader";
        gDeferredMultiSpotLightProgram.mFeatures.hasSrgb = true;
        gDeferredMultiSpotLightProgram.mFeatures.isDeferred = true;
        gDeferredMultiSpotLightProgram.mFeatures.hasFullGBuffer = true;
        gDeferredMultiSpotLightProgram.mFeatures.hasShadows = true;

        gDeferredMultiSpotLightProgram.clearPermutations();
        gDeferredMultiSpotLightProgram.addPermutation("MULTI_SPOTLIGHT", "1");
        gDeferredMultiSpotLightProgram.mShaderFiles.clear();
        gDeferredMultiSpotLightProgram.mShaderFiles.push_back(make_pair("deferred/multiPointLightV.glsl", GL_VERTEX_SHADER));
        gDeferredMultiSpotLightProgram.mShaderFiles.push_back(make_pair("deferred/spotLightF.glsl", GL_FRAGMENT_SHADER));
        gDeferredMultiSpotLightProgram.mShaderLevel = mShaderLevel[SHADER_DEFERRED];

        add_common_permutations(&gDeferredMultiSpotLightProgram);
        fs_add_spot_shadow_extra(gDeferredMultiSpotLightProgram); // <FS:Trish/>
        fs_add_skin_lighting(gDeferredMultiSpotLightProgram, false); // <FS:Trish/>

        success = gDeferredMultiSpotLightProgram.createShader();
        llassert(success);
    }

    // <FS:Trish> Instanced unshadowed spotlights, built only while FSPerfBatchedSpotLights is on.
    // Shadowed projectors stay with the two programs above, so this one takes none of their
    // shadow permutations. A failed build is not fatal: the pipeline keeps the stock path.
    static LLCachedControl<bool> fs_batched_spots(gSavedSettings, "FSPerfBatchedSpotLights", false);
    if (success && fs_batched_spots)
    {
        gFSBatchedSpotLightProgram.mName = "FS Batched SpotLight Shader";
        gFSBatchedSpotLightProgram.mFeatures.hasSrgb = true;
        gFSBatchedSpotLightProgram.mFeatures.isDeferred = true;
        gFSBatchedSpotLightProgram.mFeatures.hasFullGBuffer = true;
        gFSBatchedSpotLightProgram.mFeatures.hasShadows = true;

        gFSBatchedSpotLightProgram.clearPermutations();
        gFSBatchedSpotLightProgram.mShaderFiles.clear();
        gFSBatchedSpotLightProgram.mShaderFiles.push_back(make_pair("deferred/fsBatchedSpotLightV.glsl", GL_VERTEX_SHADER));
        gFSBatchedSpotLightProgram.mShaderFiles.push_back(make_pair("deferred/fsBatchedSpotLightF.glsl", GL_FRAGMENT_SHADER));
        gFSBatchedSpotLightProgram.mShaderLevel = mShaderLevel[SHADER_DEFERRED];

        add_common_permutations(&gFSBatchedSpotLightProgram);
        fs_add_skin_lighting(gFSBatchedSpotLightProgram, false);

        // Outside the parallel compile batch, as the batched point lights: setupProgram needs
        // the linked program, and a failure there would load the whole phase again
        const bool fs_batching = mFSBatching;
        mFSBatching = false;
        const bool fs_built = gFSBatchedSpotLightProgram.createShader();
        mFSBatching = fs_batching;
        if (fs_built)
        {
            FSSpotLightBatch::setupProgram(gFSBatchedSpotLightProgram);
        }
        else
        {
            LL_WARNS("Shader") << "Batched spotlight shader failed, using per-light drawing" << LL_ENDL;
            gFSBatchedSpotLightProgram.unload();
        }
    }
    // </FS:Trish>

    if (success)
    {
        std::string fragment;
        bool use_ao = gSavedSettings.getBOOL("RenderDeferredSSAO");
        if (use_ao)
        {
            fragment = "deferred/sunLightSSAOF.glsl";
        }
        else
        {
            fragment = "deferred/sunLightF.glsl";
        }

        gDeferredSunProgram.mName = "Deferred Sun Shader";
        gDeferredSunProgram.mFeatures.isDeferred    = true;
        gDeferredSunProgram.mFeatures.hasShadows    = true;
        gDeferredSunProgram.mFeatures.hasAmbientOcclusion = use_ao;

        gDeferredSunProgram.mShaderFiles.clear();
        gDeferredSunProgram.mShaderFiles.push_back(make_pair("deferred/sunLightV.glsl", GL_VERTEX_SHADER));
        gDeferredSunProgram.mShaderFiles.push_back(make_pair(fragment, GL_FRAGMENT_SHADER));
        gDeferredSunProgram.mShaderLevel = mShaderLevel[SHADER_DEFERRED];

        add_common_permutations(&gDeferredSunProgram);
        add_sun_shadow_extras(gDeferredSunProgram); // <FS:Trish/> cloud shadows
        fs_add_shadow_slope_bias(gDeferredSunProgram); // <FS:Trish/>

        // <FS:Trish> GTAO in place of the SSAO estimator, slice count compiled in
        static LLCachedControl<bool> fs_gtao(gSavedSettings, "FSRenderGTAO", false);
        static LLCachedControl<S32> fs_gtao_slices(gSavedSettings, "FSRenderGTAOSlices", 2);
        if (use_ao && fs_gtao)
        {
            gDeferredSunProgram.addPermutation("FS_GTAO", "1");
            gDeferredSunProgram.addPermutation("FS_GTAO_SLICES", llformat("%d", llclamp((S32)fs_gtao_slices, 1, 4)));
            // the full-resolution GTAO, or the upsample of the half-resolution pass
            gDeferredSunProgram.mShaderFiles.push_back(make_pair(fs_load_gtao_half(mShaderLevel[SHADER_DEFERRED], llclamp((S32)fs_gtao_slices, 1, 4)), GL_FRAGMENT_SHADER));
        }
        else
        {
            gFSGTAOHalfProgram.unload();
        }
        // </FS:Trish>
        // <FS:Trish> FSRenderCreaseAO: short range occlusion of corners and creases, on top of GTAO or SSAO
        static LLCachedControl<bool> fs_crease_ao(gSavedSettings, "FSRenderCreaseAO", false);
        if (use_ao && fs_crease_ao)
        {
            gDeferredSunProgram.mShaderFiles.push_back(make_pair("deferred/fsCreaseAOF.glsl", GL_FRAGMENT_SHADER));
            gDeferredSunProgram.addPermutation("FS_CREASE_AO", "1");
        }
        // </FS:Trish>

        // <FS:Trish> Vulkanstorm ec84e25cfb9: PCSS: the sun program alone (not the probe variant) filters with
        // the PCSS build of shadowUtil.glsl
        if (use_pcss_shadows())
        {
            gDeferredSunProgram.addPermutation("PCSS_SHADOW", "1");
        }
        // </FS:Trish>
        // <FS:Trish> FSRenderShadowScreenFilter: writes the penumbra radius as a second output
        if (fs_shadow_screen_filter_built())
        {
            gDeferredSunProgram.addPermutation("FS_SHADOW_SCREEN_FILTER", "1");
        }
        // </FS:Trish>

        success = gDeferredSunProgram.createShader();
        llassert(success);
    }

    if (success)
    {
        gDeferredSunProbeProgram.mName = "Deferred Sun Probe Shader";
        gDeferredSunProbeProgram.mFeatures.isDeferred = true;
        gDeferredSunProbeProgram.mFeatures.hasShadows = true;

        gDeferredSunProbeProgram.mShaderFiles.clear();
        gDeferredSunProbeProgram.mShaderFiles.push_back(make_pair("deferred/sunLightV.glsl", GL_VERTEX_SHADER));
        gDeferredSunProbeProgram.mShaderFiles.push_back(make_pair("deferred/sunLightF.glsl", GL_FRAGMENT_SHADER));
        gDeferredSunProbeProgram.mShaderLevel = mShaderLevel[SHADER_DEFERRED];

        add_common_permutations(&gDeferredSunProbeProgram);
        add_sun_shadow_extras(gDeferredSunProbeProgram); // <FS:Trish/> cloud shadows
        fs_add_shadow_slope_bias(gDeferredSunProbeProgram); // <FS:Trish/> also draws the main view (SSAO at 0)

        success = gDeferredSunProbeProgram.createShader();
        llassert(success);
    }

    if (success)
    {
        gDeferredBlurLightProgram.mName = "Deferred Blur Light Shader";
        gDeferredBlurLightProgram.mFeatures.isDeferred = true;

        gDeferredBlurLightProgram.mShaderFiles.clear();
        gDeferredBlurLightProgram.mShaderFiles.push_back(make_pair("deferred/blurLightV.glsl", GL_VERTEX_SHADER));
        gDeferredBlurLightProgram.mShaderFiles.push_back(make_pair("deferred/blurLightF.glsl", GL_FRAGMENT_SHADER));
        gDeferredBlurLightProgram.mShaderLevel = mShaderLevel[SHADER_DEFERRED];

        add_common_permutations(&gDeferredBlurLightProgram);
        // <FS:Trish> FSRenderShadowScreenFilter: the sun shadow blurred over its penumbra, and its history
        if (fs_shadow_screen_filter_built())
        {
            gDeferredBlurLightProgram.mShaderFiles.push_back(make_pair("deferred/fsShadowScreenFilterF.glsl", GL_FRAGMENT_SHADER));
            gDeferredBlurLightProgram.addPermutation("FS_SHADOW_SCREEN_FILTER", "1");
            add_bicubic(&gDeferredBlurLightProgram); // its history fetch
        }
        // </FS:Trish>

        success = gDeferredBlurLightProgram.createShader();
        llassert(success);
    }

    if (success)
    {
        // <FS:Trish> FSRenderAlphaRiggedNoDiscard: a fourth program, the rigged one without the alpha test discards,
        // for rigged draws that could never fail them (LLDrawPoolAlpha::renderAlpha, FSAvatarAlpha::noDiscardDraw)
        static LLCachedControl<bool> fs_rigged_no_discard(gSavedSettings, "FSRenderAlphaRiggedNoDiscard", true);
        gFSDeferredSkinnedAlphaNoDiscardProgram.unload();
        //for (int i = 0; i < 3 && success; ++i)
        for (int i = 0; i < 4 && success; ++i)
        {
            LLGLSLShader* shader = nullptr;
            //bool rigged = (i == 1);
            bool rigged = (i == 1 || i == 3);
            bool hud = (i == 2);
            const bool no_discard = (i == 3);
            if (no_discard && !fs_rigged_no_discard)
            {
                continue;
            }
        // </FS:Trish>

            if (hud)
            {
                shader = &gHUDAlphaProgram;
                shader->mName = "HUD Alpha Shader";
            }
            // <FS:Trish>
            else if (no_discard)
            {
                shader = &gFSDeferredSkinnedAlphaNoDiscardProgram;
                shader->mName = "FS Skinned Deferred Alpha No Discard Shader";
                shader->mFeatures.hasObjectSkinning = true;
            }
            // </FS:Trish>
            else if (!rigged)
            {
                shader = &gDeferredAlphaProgram;
                shader->mName = "Deferred Alpha Shader";
                shader->mRiggedVariant = &gDeferredSkinnedAlphaProgram;
            }
            else
            {
                shader = &gDeferredSkinnedAlphaProgram;
                shader->mName = "Skinned Deferred Alpha Shader";
                shader->mFeatures.hasObjectSkinning = true;
            }

            shader->mFeatures.calculatesLighting = false;
            shader->mFeatures.hasLighting = false;
            shader->mFeatures.isAlphaLighting = true;
            shader->mFeatures.hasSrgb = true;
            shader->mFeatures.calculatesAtmospherics = true;
            shader->mFeatures.hasAtmospherics = true;
            shader->mFeatures.hasGamma = true;
            shader->mFeatures.hasShadows = use_sun_shadow;
            shader->mFeatures.hasReflectionProbes = true;
            shader->mFeatures.mIndexedTextureChannels = LLGLSLShader::sIndexedTextureChannels;

            shader->mShaderFiles.clear();
            shader->mShaderFiles.push_back(make_pair("deferred/alphaV.glsl", GL_VERTEX_SHADER));
            shader->mShaderFiles.push_back(make_pair("deferred/alphaF.glsl", GL_FRAGMENT_SHADER));

            shader->clearPermutations();
            shader->addPermutation("USE_VERTEX_COLOR", "1");
            shader->addPermutation("HAS_ALPHA_MASK", "1");
            shader->addPermutation("USE_INDEXED_TEX", "1");
            if (use_sun_shadow)
            {
                shader->addPermutation("HAS_SUN_SHADOW", "1");
            }

            add_common_permutations(shader);

            if (rigged)
            {
                shader->addPermutation("HAS_SKIN", "1");
                // <FS:Trish> Two-pass rigged alpha. The no discard program is never bound in the hair passes (nor the
                // hybrid OIT or WBOIT ones): it has no FS_HAIR or FS_WBOIT, and no discards at all
                if (no_discard)
                {
                    shader->addPermutation("FS_NO_DISCARD", "1");
                }
                else if (fs_use_hair_two_pass())
                {
                    shader->addPermutation("FS_HAIR", "1");
                }
                // </FS:Trish>
            // <FS:Trish>
            }
            // </FS:Trish>
            // <FS:Trish> Hybrid OIT: in-world alpha gets the core and fringe split too
            else if (gFSAlphaHybridOITShaders && !hud)
            {
                shader->addPermutation("FS_HAIR", "1");
            }
            // </FS:Trish>

            if (hud)
            {
                shader->addPermutation("IS_HUD", "1");
            }

            // <FS:Trish> WBOIT
            if (use_wboit && !hud && !no_discard && (!rigged || gFSAlphaHybridOITShaders)) // rigged too for the hybrid OIT
            {
                shader->addPermutation("FS_WBOIT", "1");
                add_fs_vboit(*shader); // <FS:Trish/> FSRenderAlphaVBOIT
            }
            // </FS:Trish>
            // <FS:Trish> Fade-in
            if (!hud)
            {
                add_fade_in(shader);
            }
            // </FS:Trish>
            // <FS:Trish> Soft particles
            if (!hud && !rigged)
            {
                add_soft_particles(shader);
            }
            // </FS:Trish>

            shader->mShaderLevel = mShaderLevel[SHADER_DEFERRED];

            // <FS:Trish> The no discard program is optional: without it its draws take the stock rigged program
            //success = shader->createShader();
            //llassert(success);
            if (no_discard)
            {
                if (!shader->createShader())
                {
                    LL_WARNS("Shader") << "FSRenderAlphaRiggedNoDiscard: the no discard rigged alpha program failed to build; "
                                       << "its draws take the stock rigged alpha program" << LL_ENDL;
                    shader->unload();
                    continue;
                }
            }
            else
            {
            FSVBOIT::noteSplatSource(*shader); // FSRenderAlphaVBOIT: its splat copy, if it has FS_VBOIT
            success = shader->createShader();
            llassert(success);
            }
            // </FS:Trish>

            // Hack
            shader->mFeatures.calculatesLighting = true;
            shader->mFeatures.hasLighting = true;
        }
    }

    if (success)
    {
        LLGLSLShader* shaders[] = {
            &gDeferredAlphaImpostorProgram,
            &gDeferredSkinnedAlphaImpostorProgram
        };

        for (int i = 0; i < 2 && success; ++i)
        {
            bool rigged = i == 1;
            LLGLSLShader* shader = shaders[i];

            shader->mName = rigged ? "Skinned Deferred Alpha Impostor Shader" : "Deferred Alpha Impostor Shader";

            // Begin Hack
            shader->mFeatures.calculatesLighting = false;
            shader->mFeatures.hasLighting = false;

            shader->mFeatures.hasSrgb = true;
            shader->mFeatures.isAlphaLighting = true;
            shader->mFeatures.hasShadows = use_sun_shadow;
            shader->mFeatures.hasReflectionProbes = true;
            shader->mFeatures.mIndexedTextureChannels = LLGLSLShader::sIndexedTextureChannels;

            shader->mShaderFiles.clear();
            shader->mShaderFiles.push_back(make_pair("deferred/alphaV.glsl", GL_VERTEX_SHADER));
            shader->mShaderFiles.push_back(make_pair("deferred/alphaF.glsl", GL_FRAGMENT_SHADER));

            shader->clearPermutations();
            shader->addPermutation("USE_INDEXED_TEX", "1");
            shader->addPermutation("FOR_IMPOSTOR", "1");
            shader->addPermutation("HAS_ALPHA_MASK", "1");
            shader->addPermutation("USE_VERTEX_COLOR", "1");
            if (rigged)
            {
                shader->mFeatures.hasObjectSkinning = true;
                shader->addPermutation("HAS_SKIN", "1");
            }

            if (use_sun_shadow)
            {
                shader->addPermutation("HAS_SUN_SHADOW", "1");
            }

            add_common_permutations(shader);

            shader->mRiggedVariant = &gDeferredSkinnedAlphaImpostorProgram;
            shader->mShaderLevel = mShaderLevel[SHADER_DEFERRED];
            if (!rigged)
            {
                shader->mRiggedVariant = shaders[1];
            }
            success = shader->createShader();
            llassert(success);

            // End Hack
            shader->mFeatures.calculatesLighting = true;
            shader->mFeatures.hasLighting = true;
        }
    }

    // <FS:Trish> Never bound: nothing outside this file uses gDeferredAvatarEyesProgram (avatar eyes
    // draw with the avatar programs). Not compiled, which shortens every shader reload.
    //if (success)
    //{
    //    gDeferredAvatarEyesProgram.mName = "Deferred Avatar Eyes Shader";
    //    gDeferredAvatarEyesProgram.mFeatures.calculatesAtmospherics = true;
    //    gDeferredAvatarEyesProgram.mFeatures.hasGamma = true;
    //    gDeferredAvatarEyesProgram.mFeatures.hasAtmospherics = true;
    //    gDeferredAvatarEyesProgram.mFeatures.hasSrgb = true;
    //    gDeferredAvatarEyesProgram.mFeatures.hasShadows = true;
    //
    //    gDeferredAvatarEyesProgram.mShaderFiles.clear();
    //    gDeferredAvatarEyesProgram.mShaderFiles.push_back(make_pair("deferred/avatarEyesV.glsl", GL_VERTEX_SHADER));
    //    gDeferredAvatarEyesProgram.mShaderFiles.push_back(make_pair("deferred/diffuseF.glsl", GL_FRAGMENT_SHADER));
    //    gDeferredAvatarEyesProgram.mShaderLevel = mShaderLevel[SHADER_DEFERRED];
    //
    //    add_common_permutations(&gDeferredAvatarEyesProgram);
    //
    //    success = gDeferredAvatarEyesProgram.createShader();
    //    llassert(success);
    //}
    // </FS:Trish>

    if (success)
    {
        gDeferredFullbrightProgram.mName = "Deferred Fullbright Shader";
        gDeferredFullbrightProgram.mFeatures.calculatesAtmospherics = true;
        gDeferredFullbrightProgram.mFeatures.hasGamma = true;
        gDeferredFullbrightProgram.mFeatures.hasAtmospherics = true;
        gDeferredFullbrightProgram.mFeatures.hasSrgb = true;
        gDeferredFullbrightProgram.mFeatures.mIndexedTextureChannels = LLGLSLShader::sIndexedTextureChannels;
        gDeferredFullbrightProgram.mShaderFiles.clear();
        gDeferredFullbrightProgram.mShaderFiles.push_back(make_pair("deferred/fullbrightV.glsl", GL_VERTEX_SHADER));
        gDeferredFullbrightProgram.mShaderFiles.push_back(make_pair("deferred/fullbrightF.glsl", GL_FRAGMENT_SHADER));
        gDeferredFullbrightProgram.mShaderLevel = mShaderLevel[SHADER_DEFERRED];

        add_common_permutations(&gDeferredFullbrightProgram);
        add_fade_in(&gDeferredFullbrightProgram); // <FS:Trish/>

        success = make_rigged_variant(gDeferredFullbrightProgram, gDeferredSkinnedFullbrightProgram);
        success = gDeferredFullbrightProgram.createShader();
        llassert(success);
    }

    if (success)
    {
        gHUDFullbrightProgram.mName = "HUD Fullbright Shader";
        gHUDFullbrightProgram.mFeatures.calculatesAtmospherics = true;
        gHUDFullbrightProgram.mFeatures.hasGamma = true;
        gHUDFullbrightProgram.mFeatures.hasAtmospherics = true;
        gHUDFullbrightProgram.mFeatures.hasSrgb = true;
        gHUDFullbrightProgram.mFeatures.mIndexedTextureChannels = LLGLSLShader::sIndexedTextureChannels;
        gHUDFullbrightProgram.mShaderFiles.clear();
        gHUDFullbrightProgram.mShaderFiles.push_back(make_pair("deferred/fullbrightV.glsl", GL_VERTEX_SHADER));
        gHUDFullbrightProgram.mShaderFiles.push_back(make_pair("deferred/fullbrightF.glsl", GL_FRAGMENT_SHADER));
        gHUDFullbrightProgram.mShaderLevel = mShaderLevel[SHADER_DEFERRED];
        gHUDFullbrightProgram.clearPermutations();
        gHUDFullbrightProgram.addPermutation("IS_HUD", "1");

        add_common_permutations(&gHUDFullbrightProgram);

        success = gHUDFullbrightProgram.createShader();
        llassert(success);
    }

    if (success)
    {
        gDeferredFullbrightAlphaMaskProgram.mName = "Deferred Fullbright Alpha Masking Shader";
        gDeferredFullbrightAlphaMaskProgram.mFeatures.calculatesAtmospherics = true;
        gDeferredFullbrightAlphaMaskProgram.mFeatures.hasGamma = true;
        gDeferredFullbrightAlphaMaskProgram.mFeatures.hasAtmospherics = true;
        gDeferredFullbrightAlphaMaskProgram.mFeatures.hasSrgb = true;
        gDeferredFullbrightAlphaMaskProgram.mFeatures.mIndexedTextureChannels = LLGLSLShader::sIndexedTextureChannels;
        gDeferredFullbrightAlphaMaskProgram.mShaderFiles.clear();
        gDeferredFullbrightAlphaMaskProgram.mShaderFiles.push_back(make_pair("deferred/fullbrightV.glsl", GL_VERTEX_SHADER));
        gDeferredFullbrightAlphaMaskProgram.mShaderFiles.push_back(make_pair("deferred/fullbrightF.glsl", GL_FRAGMENT_SHADER));
        gDeferredFullbrightAlphaMaskProgram.clearPermutations();
        gDeferredFullbrightAlphaMaskProgram.addPermutation("HAS_ALPHA_MASK","1");
        gDeferredFullbrightAlphaMaskProgram.mShaderLevel = mShaderLevel[SHADER_DEFERRED];

        add_common_permutations(&gDeferredFullbrightAlphaMaskProgram);
        add_fade_in(&gDeferredFullbrightAlphaMaskProgram); // <FS:Trish/>

        success = make_rigged_variant(gDeferredFullbrightAlphaMaskProgram, gDeferredSkinnedFullbrightAlphaMaskProgram);
        success = success && gDeferredFullbrightAlphaMaskProgram.createShader();
        llassert(success);
    }

    if (success)
    {
        gHUDFullbrightAlphaMaskProgram.mName = "HUD Fullbright Alpha Masking Shader";
        gHUDFullbrightAlphaMaskProgram.mFeatures.calculatesAtmospherics = true;
        gHUDFullbrightAlphaMaskProgram.mFeatures.hasGamma = true;
        gHUDFullbrightAlphaMaskProgram.mFeatures.hasAtmospherics = true;
        gHUDFullbrightAlphaMaskProgram.mFeatures.hasSrgb = true;
        gHUDFullbrightAlphaMaskProgram.mFeatures.mIndexedTextureChannels = LLGLSLShader::sIndexedTextureChannels;
        gHUDFullbrightAlphaMaskProgram.mShaderFiles.clear();
        gHUDFullbrightAlphaMaskProgram.mShaderFiles.push_back(make_pair("deferred/fullbrightV.glsl", GL_VERTEX_SHADER));
        gHUDFullbrightAlphaMaskProgram.mShaderFiles.push_back(make_pair("deferred/fullbrightF.glsl", GL_FRAGMENT_SHADER));
        gHUDFullbrightAlphaMaskProgram.clearPermutations();
        gHUDFullbrightAlphaMaskProgram.addPermutation("HAS_ALPHA_MASK", "1");
        gHUDFullbrightAlphaMaskProgram.addPermutation("IS_HUD", "1");

        add_common_permutations(&gHUDFullbrightAlphaMaskProgram);

        gHUDFullbrightAlphaMaskProgram.mShaderLevel = mShaderLevel[SHADER_DEFERRED];
        success = gHUDFullbrightAlphaMaskProgram.createShader();
        llassert(success);
    }

    if (success)
    {
        gDeferredFullbrightAlphaMaskAlphaProgram.mName = "Deferred Fullbright Alpha Masking Alpha Shader";
        gDeferredFullbrightAlphaMaskAlphaProgram.mFeatures.calculatesAtmospherics = true;
        gDeferredFullbrightAlphaMaskAlphaProgram.mFeatures.hasGamma = true;
        gDeferredFullbrightAlphaMaskAlphaProgram.mFeatures.hasAtmospherics = true;
        gDeferredFullbrightAlphaMaskAlphaProgram.mFeatures.hasSrgb = true;
        gDeferredFullbrightAlphaMaskAlphaProgram.mFeatures.isDeferred = true;
        gDeferredFullbrightAlphaMaskAlphaProgram.mFeatures.mIndexedTextureChannels = LLGLSLShader::sIndexedTextureChannels;
        gDeferredFullbrightAlphaMaskAlphaProgram.mShaderFiles.clear();
        gDeferredFullbrightAlphaMaskAlphaProgram.mShaderFiles.push_back(make_pair("deferred/fullbrightV.glsl", GL_VERTEX_SHADER));
        gDeferredFullbrightAlphaMaskAlphaProgram.mShaderFiles.push_back(make_pair("deferred/fullbrightF.glsl", GL_FRAGMENT_SHADER));
        gDeferredFullbrightAlphaMaskAlphaProgram.clearPermutations();
        gDeferredFullbrightAlphaMaskAlphaProgram.addPermutation("HAS_ALPHA_MASK", "1");
        gDeferredFullbrightAlphaMaskAlphaProgram.addPermutation("IS_ALPHA", "1");

        add_common_permutations(&gDeferredFullbrightAlphaMaskAlphaProgram);
        add_fade_in(&gDeferredFullbrightAlphaMaskAlphaProgram); // <FS:Trish/>

        gDeferredFullbrightAlphaMaskAlphaProgram.mShaderLevel = mShaderLevel[SHADER_DEFERRED];
        // <FS:Trish> Two-pass rigged alpha
        //success = make_rigged_variant(gDeferredFullbrightAlphaMaskAlphaProgram, gDeferredSkinnedFullbrightAlphaMaskAlphaProgram);
        success = make_rigged_variant_fs_hair(gDeferredFullbrightAlphaMaskAlphaProgram, gDeferredSkinnedFullbrightAlphaMaskAlphaProgram);
        // </FS:Trish>
        // <FS:Trish> WBOIT, after the rigged variant copied the defines: rigged alpha stays sorted
        if (use_wboit)
        {
            gDeferredFullbrightAlphaMaskAlphaProgram.addPermutation("FS_WBOIT", "1");
            add_fs_vboit(gDeferredFullbrightAlphaMaskAlphaProgram); // <FS:Trish/> FSRenderAlphaVBOIT
        }
        // </FS:Trish>
        add_soft_particles(&gDeferredFullbrightAlphaMaskAlphaProgram); // <FS:Trish/>
        FSVBOIT::noteSplatSource(gDeferredFullbrightAlphaMaskAlphaProgram); // <FS:Trish/> FSRenderAlphaVBOIT: its splat copy
        success = success && gDeferredFullbrightAlphaMaskAlphaProgram.createShader();
        llassert(success);
    }

    if (success)
    {
        gHUDFullbrightAlphaMaskAlphaProgram.mName = "HUD Fullbright Alpha Masking Alpha Shader";
        gHUDFullbrightAlphaMaskAlphaProgram.mFeatures.calculatesAtmospherics = true;
        gHUDFullbrightAlphaMaskAlphaProgram.mFeatures.hasGamma = true;
        gHUDFullbrightAlphaMaskAlphaProgram.mFeatures.hasAtmospherics = true;
        gHUDFullbrightAlphaMaskAlphaProgram.mFeatures.hasSrgb = true;
        gHUDFullbrightAlphaMaskAlphaProgram.mFeatures.isDeferred = true;
        gHUDFullbrightAlphaMaskAlphaProgram.mFeatures.mIndexedTextureChannels = LLGLSLShader::sIndexedTextureChannels;
        gHUDFullbrightAlphaMaskAlphaProgram.mShaderFiles.clear();
        gHUDFullbrightAlphaMaskAlphaProgram.mShaderFiles.push_back(make_pair("deferred/fullbrightV.glsl", GL_VERTEX_SHADER));
        gHUDFullbrightAlphaMaskAlphaProgram.mShaderFiles.push_back(make_pair("deferred/fullbrightF.glsl", GL_FRAGMENT_SHADER));
        gHUDFullbrightAlphaMaskAlphaProgram.clearPermutations();
        gHUDFullbrightAlphaMaskAlphaProgram.addPermutation("HAS_ALPHA_MASK", "1");
        gHUDFullbrightAlphaMaskAlphaProgram.addPermutation("IS_ALPHA", "1");
        gHUDFullbrightAlphaMaskAlphaProgram.addPermutation("IS_HUD", "1");

        add_common_permutations(&gHUDFullbrightAlphaMaskAlphaProgram);

        gHUDFullbrightAlphaMaskAlphaProgram.mShaderLevel = mShaderLevel[SHADER_DEFERRED];
        success = success && gHUDFullbrightAlphaMaskAlphaProgram.createShader();
        llassert(success);
    }

    if (success)
    {
        gDeferredFullbrightShinyProgram.mName = "Deferred FullbrightShiny Shader";
        gDeferredFullbrightShinyProgram.mFeatures.calculatesAtmospherics = true;
        gDeferredFullbrightShinyProgram.mFeatures.hasAtmospherics = true;
        gDeferredFullbrightShinyProgram.mFeatures.hasGamma = true;
        gDeferredFullbrightShinyProgram.mFeatures.hasSrgb = true;
        gDeferredFullbrightShinyProgram.mFeatures.mIndexedTextureChannels = LLGLSLShader::sIndexedTextureChannels;
        gDeferredFullbrightShinyProgram.mShaderFiles.clear();
        gDeferredFullbrightShinyProgram.mShaderFiles.push_back(make_pair("deferred/fullbrightShinyV.glsl", GL_VERTEX_SHADER));
        gDeferredFullbrightShinyProgram.mShaderFiles.push_back(make_pair("deferred/fullbrightShinyF.glsl", GL_FRAGMENT_SHADER));
        gDeferredFullbrightShinyProgram.mShaderLevel = mShaderLevel[SHADER_DEFERRED];
        gDeferredFullbrightShinyProgram.mFeatures.hasReflectionProbes = true;

        add_common_permutations(&gDeferredFullbrightShinyProgram);
        add_fade_in(&gDeferredFullbrightShinyProgram); // <FS:Trish/>

        success = make_rigged_variant(gDeferredFullbrightShinyProgram, gDeferredSkinnedFullbrightShinyProgram);
        success = success && gDeferredFullbrightShinyProgram.createShader();
        llassert(success);
    }

    if (success)
    {
        gHUDFullbrightShinyProgram.mName = "HUD FullbrightShiny Shader";
        gHUDFullbrightShinyProgram.mFeatures.calculatesAtmospherics = true;
        gHUDFullbrightShinyProgram.mFeatures.hasAtmospherics = true;
        gHUDFullbrightShinyProgram.mFeatures.hasGamma = true;
        gHUDFullbrightShinyProgram.mFeatures.hasSrgb = true;
        gHUDFullbrightShinyProgram.mFeatures.mIndexedTextureChannels = LLGLSLShader::sIndexedTextureChannels;
        gHUDFullbrightShinyProgram.mShaderFiles.clear();
        gHUDFullbrightShinyProgram.mShaderFiles.push_back(make_pair("deferred/fullbrightShinyV.glsl", GL_VERTEX_SHADER));
        gHUDFullbrightShinyProgram.mShaderFiles.push_back(make_pair("deferred/fullbrightShinyF.glsl", GL_FRAGMENT_SHADER));
        gHUDFullbrightShinyProgram.mShaderLevel = mShaderLevel[SHADER_DEFERRED];
        gHUDFullbrightShinyProgram.mFeatures.hasReflectionProbes = true;
        gHUDFullbrightShinyProgram.clearPermutations();
        gHUDFullbrightShinyProgram.addPermutation("IS_HUD", "1");

        add_common_permutations(&gHUDFullbrightShinyProgram);

        success = gHUDFullbrightShinyProgram.createShader();
        llassert(success);
    }

    if (success)
    {
        gDeferredEmissiveProgram.mName = "Deferred Emissive Shader";
        gDeferredEmissiveProgram.mFeatures.calculatesAtmospherics = true;
        gDeferredEmissiveProgram.mFeatures.hasGamma = true;
        gDeferredEmissiveProgram.mFeatures.hasAtmospherics = true;
        gDeferredEmissiveProgram.mFeatures.mIndexedTextureChannels = LLGLSLShader::sIndexedTextureChannels;
        gDeferredEmissiveProgram.mShaderFiles.clear();
        gDeferredEmissiveProgram.mShaderFiles.push_back(make_pair("deferred/emissiveV.glsl", GL_VERTEX_SHADER));
        gDeferredEmissiveProgram.mShaderFiles.push_back(make_pair("deferred/emissiveF.glsl", GL_FRAGMENT_SHADER));
        gDeferredEmissiveProgram.mShaderLevel = mShaderLevel[SHADER_DEFERRED];

        add_common_permutations(&gDeferredEmissiveProgram);

        success = make_rigged_variant(gDeferredEmissiveProgram, gDeferredSkinnedEmissiveProgram);
        add_soft_particles(&gDeferredEmissiveProgram); // <FS:Trish/>
        success = success && gDeferredEmissiveProgram.createShader();
        llassert(success);
    }

    // <FS:Trish> Coloured shadows: the caster programs first, the soften program samples their maps
    unload_fs_colored_shadow_casters();
    if (success && use_colored_shadow)
    {
        gFSColoredShadowShaders = load_fs_colored_shadow_casters(mShaderLevel[SHADER_DEFERRED]);
    }
    // </FS:Trish>

    if (success)
    {
        gDeferredSoftenProgram.mName = "Deferred Soften Shader";
        gDeferredSoftenProgram.mShaderFiles.clear();
        gDeferredSoftenProgram.mFeatures.hasSrgb = true;
        gDeferredSoftenProgram.mFeatures.calculatesAtmospherics = true;
        gDeferredSoftenProgram.mFeatures.hasAtmospherics = true;
        gDeferredSoftenProgram.mFeatures.hasGamma = true;
        gDeferredSoftenProgram.mFeatures.isDeferred = true;
        gDeferredSoftenProgram.mFeatures.hasFullGBuffer = true;
        gDeferredSoftenProgram.mFeatures.hasShadows = use_sun_shadow;
        gDeferredSoftenProgram.mFeatures.hasReflectionProbes = mShaderLevel[SHADER_DEFERRED] > 2;

        gDeferredSoftenProgram.clearPermutations();
        add_common_permutations(&gDeferredSoftenProgram);
        gDeferredSoftenProgram.mShaderFiles.push_back(make_pair("deferred/softenLightV.glsl", GL_VERTEX_SHADER));
        gDeferredSoftenProgram.mShaderFiles.push_back(make_pair("deferred/softenLightF.glsl", GL_FRAGMENT_SHADER));
        gDeferredSoftenProgram.mShaderFiles.push_back(make_pair("deferred/idWeatherUtil.glsl", GL_FRAGMENT_SHADER)); // <ID:Weather/> lightning shelter

        gDeferredSoftenProgram.mShaderLevel = mShaderLevel[SHADER_DEFERRED];

        if (use_sun_shadow)
        {
            gDeferredSoftenProgram.addPermutation("HAS_SUN_SHADOW", "1");
        }

        if (gSavedSettings.getBOOL("RenderDeferredSSAO"))
        { //if using SSAO, take screen space light map into account as if shadows are enabled
            gDeferredSoftenProgram.mShaderLevel = llmax(gDeferredSoftenProgram.mShaderLevel, 2);
            gDeferredSoftenProgram.addPermutation("HAS_SSAO", "1");
        }

        // <FS:Trish> Water caustics, linked in only when enabled
        static LLCachedControl<bool> water_caustics(gSavedSettings, "FSRenderWaterCaustics", false);
        if (water_caustics)
        {
            gDeferredSoftenProgram.mShaderFiles.push_back(make_pair("deferred/fsCausticsF.glsl", GL_FRAGMENT_SHADER));
            gDeferredSoftenProgram.addPermutation("FS_WATER_CAUSTICS", "1");
        }
        // FSRenderLightCaustics: sunlight reflected by smooth surfaces (fslightcaustics.cpp)
        if (FSLightCaustics::enabled())
        {
            gDeferredSoftenProgram.addPermutation("FS_LIGHT_CAUSTICS", "1");
        }
        // Wet shoreline band, likewise
        static LLCachedControl<bool> wet_shore(gSavedSettings, "FSRenderWetShore", false);
        if (wet_shore)
        {
            gDeferredSoftenProgram.mShaderFiles.push_back(make_pair("deferred/fsWetShoreF.glsl", GL_FRAGMENT_SHADER));
            gDeferredSoftenProgram.addPermutation("FS_WET_SHORE", "1");
        }
        // </FS:Trish>

        // <FS:Trish> Bent normals and screen-space indirect light: found at half resolution
        // beforehand (fsIndirectHalfF.glsl), blended with the last frames (fsIndirectTemporalF.glsl),
        // and upsampled by the soften pass (FS_INDIRECT)
        gFSIndirectHalfProgram.unload();
        gFSIndirectTemporalProgram.unload();
        static LLCachedControl<bool> bent_normals(gSavedSettings, "FSRenderBentNormals", false);
        static LLCachedControl<bool> ssgi_setting(gSavedSettings, "FSRenderSSGI", false);
        // The bounced light is read from the last frame's image (mSceneMap), which is only kept
        // with screen-space reflections on; without it the pass would read an empty texture
        const bool ssgi = ssgi_setting && gSavedSettings.getBOOL("RenderScreenSpaceReflections");
        if ((bent_normals || ssgi) && gDeferredSoftenProgram.mFeatures.hasReflectionProbes)
        {
            gFSIndirectHalfProgram.mName = "FS Indirect Half Resolution";
            gFSIndirectHalfProgram.mFeatures = gDeferredSoftenProgram.mFeatures;
            gFSIndirectHalfProgram.mShaderFiles.clear();
            gFSIndirectHalfProgram.clearPermutations();
            add_common_permutations(&gFSIndirectHalfProgram);
            gFSIndirectHalfProgram.mShaderFiles.push_back(make_pair("deferred/postDeferredNoTCV.glsl", GL_VERTEX_SHADER));
            gFSIndirectHalfProgram.mShaderFiles.push_back(make_pair("deferred/fsIndirectHalfF.glsl", GL_FRAGMENT_SHADER));
            if (ssgi)
            {
                gFSIndirectHalfProgram.addPermutation("FS_SSGI", "1");
            }
            // <FS:Trish> FSRenderVisibilityBitmask: occlusion by sectors filled between each sample's front and back face
            static LLCachedControl<bool> vis_bitmask(gSavedSettings, "FSRenderVisibilityBitmask", false);
            if (vis_bitmask)
            {
                gFSIndirectHalfProgram.addPermutation("FS_IND_VISBITS", "1");
            }
            // </FS:Trish>
            // FSRenderGTAOFromSSGI: the walk also writes the half-resolution GTAO the sun program's upsample reads, in
            // place of the separate pass (fs_render_gtao_from_indirect). Only when the sun program was built with that
            // upsample (FSRenderGTAO, FSRenderGTAOHalfRes), whose pass then stays built as the fallback. The walk takes
            // at least GTAO's slice count.
            static LLCachedControl<bool> gtao_from_ssgi(gSavedSettings, "FSRenderGTAOFromSSGI", true);
            static LLCachedControl<S32> gtao_slices(gSavedSettings, "FSRenderGTAOSlices", 2);
            const bool gtao_fold = gtao_from_ssgi && gDeferredSunProgram.isComplete() && gDeferredSunProgram.mDefines.count("FS_GTAO") &&
                                   gFSGTAOHalfProgram.isComplete();
            if (gtao_fold)
            {
                gFSIndirectHalfProgram.addPermutation("FS_IND_AO", "1");
                gFSIndirectHalfProgram.addPermutation("FS_IND_SLICES", llformat("%d", llclamp((S32)gtao_slices, 2, 4)));
            }
            gFSIndirectHalfProgram.mShaderLevel = gDeferredSoftenProgram.mShaderLevel;

            gFSIndirectTemporalProgram.mName = "FS Indirect Temporal";
            gFSIndirectTemporalProgram.mFeatures.isDeferred = false;
            gFSIndirectTemporalProgram.mShaderFiles.clear();
            gFSIndirectTemporalProgram.clearPermutations();
            gFSIndirectTemporalProgram.mShaderFiles.push_back(make_pair("deferred/postDeferredNoTCV.glsl", GL_VERTEX_SHADER));
            gFSIndirectTemporalProgram.mShaderFiles.push_back(make_pair("deferred/fsIndirectTemporalF.glsl", GL_FRAGMENT_SHADER));
            gFSIndirectTemporalProgram.mShaderLevel = mShaderLevel[SHADER_DEFERRED];

            add_bicubic(&gFSIndirectTemporalProgram);
            // unload() clears the files, defines and features, so the retry below puts them back
            const auto indirect_files = gFSIndirectHalfProgram.mShaderFiles;
            const auto indirect_defines = gFSIndirectHalfProgram.mDefines;
            const LLShaderFeatures indirect_features = gFSIndirectHalfProgram.mFeatures;
            bool indirect_built = gFSIndirectHalfProgram.createShader();
            if (!indirect_built && gtao_fold)
            {
                // without the GTAO output, which the separate GTAO pass then makes
                LL_WARNS("ShaderLoading") << "FS indirect half resolution failed to build with GTAO, retrying without it" << LL_ENDL;
                gFSIndirectHalfProgram.unload();
                gFSIndirectHalfProgram.mShaderFiles = indirect_files;
                gFSIndirectHalfProgram.mDefines = indirect_defines;
                gFSIndirectHalfProgram.mFeatures = indirect_features;
                gFSIndirectHalfProgram.removePermutation("FS_IND_AO");
                gFSIndirectHalfProgram.removePermutation("FS_IND_SLICES");
                indirect_built = gFSIndirectHalfProgram.createShader();
            }
            if (indirect_built && gFSIndirectTemporalProgram.createShader())
            {
                gDeferredSoftenProgram.addPermutation("FS_INDIRECT", "1");
            }
            else
            {
                LL_WARNS("ShaderLoading") << "FS bent normals and indirect light failed to build, turned off" << LL_ENDL;
                gFSIndirectHalfProgram.unload();
                gFSIndirectTemporalProgram.unload();
            }
        }
        // </FS:Trish>

        // <FS:Trish> Avatar skin lighting, before the coloured shadow file, which the fallback below pops
        fs_add_skin_lighting(gDeferredSoftenProgram, true);
        // Soft occlusion around avatars (FSRenderAvatarOcclusion), likewise before it. Its values
        // and capsules are uniforms (FSAvatarOcclusion::bind).
        if (FSAvatarOcclusion::enabled())
        {
            gDeferredSoftenProgram.mShaderFiles.push_back(make_pair("deferred/fsAvatarOcclusionF.glsl", GL_FRAGMENT_SHADER));
            gDeferredSoftenProgram.addPermutation("FS_AVATAR_OCCLUSION", "1");
        }
        // </FS:Trish>

        // <FS:Trish> Coloured shadows: sunlight through translucent casters
        //success = gDeferredSoftenProgram.createShader();
        if (gFSColoredShadowShaders)
        {
            gDeferredSoftenProgram.addPermutation("FS_COLORED_SHADOW", "1");
            gDeferredSoftenProgram.mShaderFiles.push_back(make_pair("deferred/fsColoredShadowF.glsl", GL_FRAGMENT_SHADER));
        }
        // unload() below clears the files, permutations and features: keep them to rebuild from
        const auto soften_files = gDeferredSoftenProgram.mShaderFiles;
        const auto soften_defines = gDeferredSoftenProgram.mDefines;
        const LLShaderFeatures soften_features = gDeferredSoftenProgram.mFeatures;
        const S32 soften_level = gDeferredSoftenProgram.mShaderLevel;
        success = gDeferredSoftenProgram.createShader();
        if (!success && gFSColoredShadowShaders)
        {   // e.g. out of texture units: build it as before and leave coloured shadows off
            LL_WARNS("ShaderLoading") << "Deferred Soften Shader failed to build with coloured shadows, building it without" << LL_ENDL;
            unload_fs_colored_shadow_casters();
            gDeferredSoftenProgram.unload();
            // It used to remove the permutation and pop the last file after unload() had already
            // emptied both: pop_back() on an empty list, and a rebuild with no files or features.
            gDeferredSoftenProgram.mShaderFiles = soften_files;
            gDeferredSoftenProgram.mDefines = soften_defines;
            gDeferredSoftenProgram.mFeatures = soften_features;
            gDeferredSoftenProgram.mShaderLevel = soften_level;
            gDeferredSoftenProgram.removePermutation("FS_COLORED_SHADOW");
            gDeferredSoftenProgram.mShaderFiles.pop_back(); // fsColoredShadowF.glsl, pushed last above
            success = gDeferredSoftenProgram.createShader();
        }
        // </FS:Trish>
        llassert(success);
    }

    if (success)
    {
        gHazeProgram.mName = "Haze Shader";
        gHazeProgram.mShaderFiles.clear();
        gHazeProgram.mFeatures.hasSrgb                = true;
        gHazeProgram.mFeatures.calculatesAtmospherics = true;
        gHazeProgram.mFeatures.hasAtmospherics        = true;
        gHazeProgram.mFeatures.hasGamma               = true;
        gHazeProgram.mFeatures.isDeferred             = true;
        gHazeProgram.mFeatures.hasShadows             = use_sun_shadow;
        gHazeProgram.mFeatures.hasReflectionProbes    = mShaderLevel[SHADER_DEFERRED] > 2;

        gHazeProgram.clearPermutations();
        gHazeProgram.mShaderFiles.push_back(make_pair("deferred/softenLightV.glsl", GL_VERTEX_SHADER));
        gHazeProgram.mShaderFiles.push_back(make_pair("deferred/hazeF.glsl", GL_FRAGMENT_SHADER));

        add_common_permutations(&gHazeProgram);
        // <FS:Trish> Height fog over opaque pixels and the sky (fsHeightFogF.glsl, linked by the global define)
        if (LLGLSLShader::sGlobalDefines.count("FS_HEIGHT_FOG"))
        {
            gHazeProgram.addPermutation("FS_HEIGHT_FOG", "1");
        }
        // </FS:Trish>
        // <FS:Trish> FSRenderAerialPerspectiveLUT: the haze from the main view's table (fsAerialPerspectiveF.glsl)
        if (LLGLSLShader::sGlobalDefines.count("FS_AERIAL_LUT"))
        {
            gHazeProgram.addPermutation("FS_AERIAL_LUT", "1");
        }
        // </FS:Trish>

        gHazeProgram.mShaderLevel = mShaderLevel[SHADER_DEFERRED];

        success = gHazeProgram.createShader();
        llassert(success);
    }

    // <FS:Trish> FSRenderVolumetricFog: the froxel grid's inject pass (fsVolumetricFogInjectF.glsl), with the
    // haze's atmospherics and height fog so the grid is lit by the same code. Optional: one that fails to build
    // leaves the plain height fog.
    gFSVolumetricFogInjectProgram.unload();
    if (success && LLGLSLShader::sGlobalDefines.count("FS_VOLUMETRIC_FOG"))
    {
        gFSVolumetricFogInjectProgram.mName = "FS Volumetric Fog Inject";
        gFSVolumetricFogInjectProgram.mShaderFiles.clear();
        gFSVolumetricFogInjectProgram.mFeatures.hasSrgb                = true;
        gFSVolumetricFogInjectProgram.mFeatures.calculatesAtmospherics = true;
        gFSVolumetricFogInjectProgram.mFeatures.hasAtmospherics        = true;
        gFSVolumetricFogInjectProgram.mFeatures.hasGamma               = true;
        gFSVolumetricFogInjectProgram.mFeatures.isDeferred             = true;
        gFSVolumetricFogInjectProgram.clearPermutations();
        gFSVolumetricFogInjectProgram.mShaderFiles.push_back(make_pair("deferred/softenLightV.glsl", GL_VERTEX_SHADER));
        gFSVolumetricFogInjectProgram.mShaderFiles.push_back(make_pair("deferred/fsVolumetricFogInjectF.glsl", GL_FRAGMENT_SHADER));
        add_common_permutations(&gFSVolumetricFogInjectProgram);
        gFSVolumetricFogInjectProgram.addPermutation("FS_HEIGHT_FOG", "1");
        gFSVolumetricFogInjectProgram.mShaderLevel = mShaderLevel[SHADER_DEFERRED];
        if (!gFSVolumetricFogInjectProgram.createShader())
        {
            LL_WARNS("ShaderLoading") << "FS Volumetric Fog Inject failed to build, the height fog stays plain" << LL_ENDL;
            gFSVolumetricFogInjectProgram.unload();
        }
    }
    // </FS:Trish>

    // <FS:Trish> FSRenderAerialPerspectiveLUT: the bake pass of the haze's table (fsAerialPerspectiveBakeF.glsl),
    // with the haze's atmospherics so the table holds exactly what the haze pass computes. Optional: one that fails
    // to build leaves the haze per pixel.
    gFSAerialPerspectiveBakeProgram.unload();
    if (success && LLGLSLShader::sGlobalDefines.count("FS_AERIAL_LUT"))
    {
        gFSAerialPerspectiveBakeProgram.mName = "FS Aerial Perspective Bake";
        gFSAerialPerspectiveBakeProgram.mShaderFiles.clear();
        gFSAerialPerspectiveBakeProgram.mFeatures.hasSrgb                = true;
        gFSAerialPerspectiveBakeProgram.mFeatures.calculatesAtmospherics = true;
        gFSAerialPerspectiveBakeProgram.mFeatures.hasAtmospherics        = true;
        gFSAerialPerspectiveBakeProgram.mFeatures.hasGamma               = true;
        gFSAerialPerspectiveBakeProgram.mFeatures.isDeferred             = true;
        gFSAerialPerspectiveBakeProgram.clearPermutations();
        gFSAerialPerspectiveBakeProgram.mShaderFiles.push_back(make_pair("deferred/softenLightV.glsl", GL_VERTEX_SHADER));
        gFSAerialPerspectiveBakeProgram.mShaderFiles.push_back(make_pair("deferred/fsAerialPerspectiveBakeF.glsl", GL_FRAGMENT_SHADER));
        add_common_permutations(&gFSAerialPerspectiveBakeProgram);
        gFSAerialPerspectiveBakeProgram.mShaderLevel = mShaderLevel[SHADER_DEFERRED];
        if (!gFSAerialPerspectiveBakeProgram.createShader())
        {
            LL_WARNS("ShaderLoading") << "FS Aerial Perspective Bake failed to build, the haze stays per pixel" << LL_ENDL;
            gFSAerialPerspectiveBakeProgram.unload();
        }
    }
    // </FS:Trish>


    if (success)
    {
        gHazeWaterProgram.mName = "Water Haze Shader";
        gHazeWaterProgram.mShaderFiles.clear();
        gHazeWaterProgram.mShaderGroup           = LLGLSLShader::SG_WATER;
        gHazeWaterProgram.mFeatures.hasSrgb                = true;
        gHazeWaterProgram.mFeatures.calculatesAtmospherics = true;
        gHazeWaterProgram.mFeatures.hasAtmospherics        = true;
        gHazeWaterProgram.mFeatures.hasGamma               = true;
        gHazeWaterProgram.mFeatures.isDeferred             = true;
        gHazeWaterProgram.mFeatures.hasShadows             = use_sun_shadow;
        gHazeWaterProgram.mFeatures.hasReflectionProbes    = mShaderLevel[SHADER_DEFERRED] > 2;

        gHazeWaterProgram.clearPermutations();
        gHazeWaterProgram.mShaderFiles.push_back(make_pair("deferred/waterHazeV.glsl", GL_VERTEX_SHADER));
        gHazeWaterProgram.mShaderFiles.push_back(make_pair("deferred/waterHazeF.glsl", GL_FRAGMENT_SHADER));

        add_common_permutations(&gHazeWaterProgram);

        gHazeWaterProgram.mShaderLevel = mShaderLevel[SHADER_DEFERRED];

        success = gHazeWaterProgram.createShader();
        llassert(success);
    }


    if (success)
    {
        gDeferredShadowProgram.mName = "Deferred Shadow Shader";
        gDeferredShadowProgram.mShaderFiles.clear();
        gDeferredShadowProgram.mShaderFiles.push_back(make_pair("deferred/shadowV.glsl", GL_VERTEX_SHADER));
        gDeferredShadowProgram.mShaderFiles.push_back(make_pair("deferred/shadowF.glsl", GL_FRAGMENT_SHADER));
        gDeferredShadowProgram.mShaderLevel = mShaderLevel[SHADER_DEFERRED];
        gDeferredShadowProgram.mRiggedVariant = &gDeferredSkinnedShadowProgram;
        success = gDeferredShadowProgram.createShader();
        llassert(success);
    }

    if (success)
    {
        gDeferredSkinnedShadowProgram.mName = "Deferred Skinned Shadow Shader";
        gDeferredSkinnedShadowProgram.mFeatures.isDeferred = true;
        gDeferredSkinnedShadowProgram.mFeatures.hasShadows = true;
        gDeferredSkinnedShadowProgram.mFeatures.hasObjectSkinning = true;
        gDeferredSkinnedShadowProgram.mShaderFiles.clear();
        gDeferredSkinnedShadowProgram.mShaderFiles.push_back(make_pair("deferred/shadowSkinnedV.glsl", GL_VERTEX_SHADER));
        gDeferredSkinnedShadowProgram.mShaderFiles.push_back(make_pair("deferred/shadowF.glsl", GL_FRAGMENT_SHADER));
        gDeferredSkinnedShadowProgram.mShaderLevel = mShaderLevel[SHADER_DEFERRED];

        add_common_permutations(&gDeferredSkinnedShadowProgram);

        // gDeferredSkinnedShadowProgram.addPermutation("DEPTH_CLAMP", "1"); // disable depth clamp for now
        success = gDeferredSkinnedShadowProgram.createShader();
        llassert(success);
    }

    if (success)
    {
        gDeferredShadowCubeProgram.mName = "Deferred Shadow Cube Shader";
        gDeferredShadowCubeProgram.mFeatures.isDeferred = true;
        gDeferredShadowCubeProgram.mFeatures.hasShadows = true;
        gDeferredShadowCubeProgram.mShaderFiles.clear();
        gDeferredShadowCubeProgram.mShaderFiles.push_back(make_pair("deferred/shadowCubeV.glsl", GL_VERTEX_SHADER));
        gDeferredShadowCubeProgram.mShaderFiles.push_back(make_pair("deferred/shadowF.glsl", GL_FRAGMENT_SHADER));
        // gDeferredShadowCubeProgram.addPermutation("DEPTH_CLAMP", "1");
        gDeferredShadowCubeProgram.mShaderLevel = mShaderLevel[SHADER_DEFERRED];
        success = gDeferredShadowCubeProgram.createShader();
        llassert(success);
    }

    if (success)
    {
        gDeferredShadowFullbrightAlphaMaskProgram.mName = "Deferred Shadow Fullbright Alpha Mask Shader";
        gDeferredShadowFullbrightAlphaMaskProgram.mFeatures.mIndexedTextureChannels = LLGLSLShader::sIndexedTextureChannels;

        gDeferredShadowFullbrightAlphaMaskProgram.mShaderFiles.clear();
        gDeferredShadowFullbrightAlphaMaskProgram.mShaderFiles.push_back(make_pair("deferred/shadowAlphaMaskV.glsl", GL_VERTEX_SHADER));
        gDeferredShadowFullbrightAlphaMaskProgram.mShaderFiles.push_back(make_pair("deferred/shadowAlphaMaskF.glsl", GL_FRAGMENT_SHADER));

        gDeferredShadowFullbrightAlphaMaskProgram.clearPermutations();
        gDeferredShadowFullbrightAlphaMaskProgram.addPermutation("DEPTH_CLAMP", "1");
        gDeferredShadowFullbrightAlphaMaskProgram.addPermutation("IS_FULLBRIGHT", "1");

        add_common_permutations(&gDeferredShadowFullbrightAlphaMaskProgram);

        gDeferredShadowFullbrightAlphaMaskProgram.mShaderLevel = mShaderLevel[SHADER_DEFERRED];
        success = make_rigged_variant(gDeferredShadowFullbrightAlphaMaskProgram, gDeferredSkinnedShadowFullbrightAlphaMaskProgram);
        success = success && gDeferredShadowFullbrightAlphaMaskProgram.createShader();
        llassert(success);
    }

    if (success)
    {
        gDeferredShadowAlphaMaskProgram.mName = "Deferred Shadow Alpha Mask Shader";
        gDeferredShadowAlphaMaskProgram.mFeatures.mIndexedTextureChannels = LLGLSLShader::sIndexedTextureChannels;

        gDeferredShadowAlphaMaskProgram.mShaderFiles.clear();
        gDeferredShadowAlphaMaskProgram.mShaderFiles.push_back(make_pair("deferred/shadowAlphaMaskV.glsl", GL_VERTEX_SHADER));
        gDeferredShadowAlphaMaskProgram.mShaderFiles.push_back(make_pair("deferred/shadowAlphaMaskF.glsl", GL_FRAGMENT_SHADER));
        gDeferredShadowAlphaMaskProgram.mShaderLevel = mShaderLevel[SHADER_DEFERRED];
        success = make_rigged_variant(gDeferredShadowAlphaMaskProgram, gDeferredSkinnedShadowAlphaMaskProgram);
        success = success && gDeferredShadowAlphaMaskProgram.createShader();
        llassert(success);
    }


    if (success)
    {
        gDeferredShadowGLTFAlphaMaskProgram.mName = "Deferred GLTF Shadow Alpha Mask Shader";
        gDeferredShadowGLTFAlphaMaskProgram.mShaderFiles.clear();
        gDeferredShadowGLTFAlphaMaskProgram.mShaderFiles.push_back(make_pair("deferred/pbrShadowAlphaMaskV.glsl", GL_VERTEX_SHADER));
        gDeferredShadowGLTFAlphaMaskProgram.mShaderFiles.push_back(make_pair("deferred/pbrShadowAlphaMaskF.glsl", GL_FRAGMENT_SHADER));
        gDeferredShadowGLTFAlphaMaskProgram.mShaderLevel = mShaderLevel[SHADER_DEFERRED];
        gDeferredShadowGLTFAlphaMaskProgram.clearPermutations();

        add_common_permutations(&gDeferredShadowGLTFAlphaMaskProgram);

        success = make_rigged_variant(gDeferredShadowGLTFAlphaMaskProgram, gDeferredSkinnedShadowGLTFAlphaMaskProgram);
        success = success && gDeferredShadowGLTFAlphaMaskProgram.createShader();
        llassert(success);
    }

    if (success)
    {
        gDeferredShadowGLTFAlphaBlendProgram.mName = "Deferred GLTF Shadow Alpha Blend Shader";
        gDeferredShadowGLTFAlphaBlendProgram.mShaderFiles.clear();
        gDeferredShadowGLTFAlphaBlendProgram.mShaderFiles.push_back(make_pair("deferred/pbrShadowAlphaMaskV.glsl", GL_VERTEX_SHADER));
        gDeferredShadowGLTFAlphaBlendProgram.mShaderFiles.push_back(make_pair("deferred/pbrShadowAlphaBlendF.glsl", GL_FRAGMENT_SHADER));
        gDeferredShadowGLTFAlphaBlendProgram.mShaderLevel = mShaderLevel[SHADER_DEFERRED];
        gDeferredShadowGLTFAlphaBlendProgram.clearPermutations();

        add_common_permutations(&gDeferredShadowGLTFAlphaBlendProgram);

        success = make_rigged_variant(gDeferredShadowGLTFAlphaBlendProgram, gDeferredSkinnedShadowGLTFAlphaBlendProgram);
        success = success && gDeferredShadowGLTFAlphaBlendProgram.createShader();
        llassert(success);
    }

    // <FS:Trish> FSPerfShadowSinglePass: single pass copies of the sun shadow caster programs. Optional,
    // a failure leaves the cascades on their own passes.
    fsUnloadShadowSinglePassShaders();
    if (success)
    {
        fsLoadShadowSinglePassShaders(mShaderLevel[SHADER_DEFERRED], use_sun_shadow);
    }
    // </FS:Trish>
    // <FS:Trish> FSPerfGPUDrivenDraws: multi-draw opaque shadow casters, after the single pass programs it pairs with.
    // Optional, a failure leaves the casters on the stock path.
    // fsGDDLoadShaders unloads first, so unload here only when it won't run
    // FSRenderAlphaVBOIT: the splat programs first, as FSPerfGPUDrivenAlpha makes copies of them too. Optional: a
    // failure leaves the accumulation plain WBOIT (gFSAlphaVBOITShaders, set with the composite below).
    sFSVBOITSplatReady = success && sFSUseVBOIT && FSVBOIT::buildSplatPrograms();
    if (!sFSVBOITSplatReady)
    {
        FSVBOIT::clearSplatPrograms();
    }
    if (success)
    {
        fsGDDLoadShaders(mShaderLevel[SHADER_DEFERRED], use_sun_shadow);
    }
    else
    {
        fsGDDUnloadShaders();
    }
    // </FS:Trish>

    if (success)
    {
        gDeferredAvatarShadowProgram.mName = "Deferred Avatar Shadow Shader";
        gDeferredAvatarShadowProgram.mFeatures.hasSkinning = true;

        gDeferredAvatarShadowProgram.mShaderFiles.clear();
        gDeferredAvatarShadowProgram.mShaderFiles.push_back(make_pair("deferred/avatarShadowV.glsl", GL_VERTEX_SHADER));
        gDeferredAvatarShadowProgram.mShaderFiles.push_back(make_pair("deferred/avatarShadowF.glsl", GL_FRAGMENT_SHADER));
        gDeferredAvatarShadowProgram.mShaderLevel = mShaderLevel[SHADER_DEFERRED];
        success = gDeferredAvatarShadowProgram.createShader();
        llassert(success);
    }

    if (success)
    {
        gDeferredAvatarAlphaShadowProgram.mName = "Deferred Avatar Alpha Shadow Shader";
        gDeferredAvatarAlphaShadowProgram.mFeatures.hasSkinning = true;
        gDeferredAvatarAlphaShadowProgram.mShaderFiles.clear();
        gDeferredAvatarAlphaShadowProgram.mShaderFiles.push_back(make_pair("deferred/avatarAlphaShadowV.glsl", GL_VERTEX_SHADER));
        gDeferredAvatarAlphaShadowProgram.mShaderFiles.push_back(make_pair("deferred/avatarAlphaShadowF.glsl", GL_FRAGMENT_SHADER));
        gDeferredAvatarAlphaShadowProgram.mShaderLevel = mShaderLevel[SHADER_DEFERRED];
        success = gDeferredAvatarAlphaShadowProgram.createShader();
        llassert(success);
    }
    if (success)
    {
        gDeferredAvatarAlphaMaskShadowProgram.mName = "Deferred Avatar Alpha Mask Shadow Shader";
        gDeferredAvatarAlphaMaskShadowProgram.mFeatures.hasSkinning  = true;
        gDeferredAvatarAlphaMaskShadowProgram.mShaderFiles.clear();
        gDeferredAvatarAlphaMaskShadowProgram.mShaderFiles.push_back(make_pair("deferred/avatarAlphaShadowV.glsl", GL_VERTEX_SHADER));
        gDeferredAvatarAlphaMaskShadowProgram.mShaderFiles.push_back(make_pair("deferred/avatarAlphaMaskShadowF.glsl", GL_FRAGMENT_SHADER));
        gDeferredAvatarAlphaMaskShadowProgram.mShaderLevel = mShaderLevel[SHADER_DEFERRED];
        success = gDeferredAvatarAlphaMaskShadowProgram.createShader();
        llassert(success);
    }

    if (success)
    {
        gDeferredTerrainProgram.mName = "Deferred Terrain Shader";
        gDeferredTerrainProgram.mFeatures.hasSrgb = true;
        gDeferredTerrainProgram.mFeatures.isAlphaLighting = true;
        gDeferredTerrainProgram.mFeatures.calculatesAtmospherics = true;
        gDeferredTerrainProgram.mFeatures.hasAtmospherics = true;
        gDeferredTerrainProgram.mFeatures.hasGamma = true;

        gDeferredTerrainProgram.mShaderFiles.clear();
        gDeferredTerrainProgram.mShaderFiles.push_back(make_pair("deferred/terrainV.glsl", GL_VERTEX_SHADER));
        gDeferredTerrainProgram.mShaderFiles.push_back(make_pair("deferred/terrainF.glsl", GL_FRAGMENT_SHADER));

        add_common_permutations(&gDeferredTerrainProgram);
        add_terrain_anti_tiling(&gDeferredTerrainProgram); // <FS:Trish/>

        gDeferredTerrainProgram.mShaderLevel = mShaderLevel[SHADER_DEFERRED];
        success = gDeferredTerrainProgram.createShader();
        llassert(success);
    }

    if (success)
    {
        gDeferredAvatarProgram.mName = "Deferred Avatar Shader";
        gDeferredAvatarProgram.mFeatures.hasSkinning = true;
        gDeferredAvatarProgram.mShaderFiles.clear();
        gDeferredAvatarProgram.mShaderFiles.push_back(make_pair("deferred/avatarV.glsl", GL_VERTEX_SHADER));
        gDeferredAvatarProgram.mShaderFiles.push_back(make_pair("deferred/avatarF.glsl", GL_FRAGMENT_SHADER));
        gDeferredAvatarProgram.mShaderLevel = mShaderLevel[SHADER_DEFERRED];

        gDeferredAvatarProgram.clearPermutations();
        add_common_permutations(&gDeferredAvatarProgram);
        gDeferredAvatarProgram.addPermutation("AVATAR_CLOTH", LLPipeline::RenderAvatarCloth ? "1" : "0");

        success = gDeferredAvatarProgram.createShader();
        llassert(success);
    }

    if (success)
    {
        gDeferredAvatarAlphaProgram.mName = "Deferred Avatar Alpha Shader";
        gDeferredAvatarAlphaProgram.mFeatures.hasSkinning = true;
        gDeferredAvatarAlphaProgram.mFeatures.calculatesLighting = false;
        gDeferredAvatarAlphaProgram.mFeatures.hasLighting = false;
        gDeferredAvatarAlphaProgram.mFeatures.isAlphaLighting = true;
        gDeferredAvatarAlphaProgram.mFeatures.hasSrgb = true;
        gDeferredAvatarAlphaProgram.mFeatures.calculatesAtmospherics = true;
        gDeferredAvatarAlphaProgram.mFeatures.hasAtmospherics = true;
        gDeferredAvatarAlphaProgram.mFeatures.hasGamma = true;
        gDeferredAvatarAlphaProgram.mFeatures.isDeferred = true;
        gDeferredAvatarAlphaProgram.mFeatures.hasShadows = true;
        gDeferredAvatarAlphaProgram.mFeatures.hasReflectionProbes = true;

        gDeferredAvatarAlphaProgram.mShaderFiles.clear();
        gDeferredAvatarAlphaProgram.mShaderFiles.push_back(make_pair("deferred/alphaV.glsl", GL_VERTEX_SHADER));
        gDeferredAvatarAlphaProgram.mShaderFiles.push_back(make_pair("deferred/alphaF.glsl", GL_FRAGMENT_SHADER));

        gDeferredAvatarAlphaProgram.clearPermutations();
        gDeferredAvatarAlphaProgram.addPermutation("USE_DIFFUSE_TEX", "1");
        gDeferredAvatarAlphaProgram.addPermutation("IS_AVATAR_SKIN", "1");
        if (use_sun_shadow)
        {
            gDeferredAvatarAlphaProgram.addPermutation("HAS_SUN_SHADOW", "1");
        }

        gDeferredAvatarAlphaProgram.mShaderLevel = mShaderLevel[SHADER_DEFERRED];

        add_common_permutations(&gDeferredAvatarAlphaProgram);

        success = gDeferredAvatarAlphaProgram.createShader();
        llassert(success);

        gDeferredAvatarAlphaProgram.mFeatures.calculatesLighting = true;
        gDeferredAvatarAlphaProgram.mFeatures.hasLighting = true;
    }

    if (success)
    {
        gExposureProgram.mName = "Exposure";
        gExposureProgram.mFeatures.hasSrgb = true;
        gExposureProgram.mFeatures.isDeferred = true;
        gExposureProgram.mShaderFiles.clear();
        gExposureProgram.clearPermutations();
        gExposureProgram.addPermutation("USE_LAST_EXPOSURE", "1");
        gExposureProgram.mShaderFiles.push_back(make_pair("deferred/postDeferredNoTCV.glsl", GL_VERTEX_SHADER));
        gExposureProgram.mShaderFiles.push_back(make_pair("deferred/exposureF.glsl", GL_FRAGMENT_SHADER));
        gExposureProgram.mShaderLevel = mShaderLevel[SHADER_DEFERRED];
        success = gExposureProgram.createShader();
        llassert(success);
    }

    if (success)
    {
        gExposureProgramNoFade.mName = "Exposure (no fade)";
        gExposureProgramNoFade.mFeatures.hasSrgb = true;
        gExposureProgramNoFade.mFeatures.isDeferred = true;
        gExposureProgramNoFade.mShaderFiles.clear();
        gExposureProgramNoFade.clearPermutations();
        gExposureProgramNoFade.mShaderFiles.push_back(make_pair("deferred/postDeferredNoTCV.glsl", GL_VERTEX_SHADER));
        gExposureProgramNoFade.mShaderFiles.push_back(make_pair("deferred/exposureF.glsl", GL_FRAGMENT_SHADER));
        gExposureProgramNoFade.mShaderLevel = mShaderLevel[SHADER_DEFERRED];
        success = gExposureProgramNoFade.createShader();
        llassert(success);
    }

    if (success)
    {
        gLuminanceProgram.mName = "Luminance";
        gLuminanceProgram.mShaderFiles.clear();
        gLuminanceProgram.clearPermutations();
        gLuminanceProgram.mShaderFiles.push_back(make_pair("deferred/postDeferredNoTCV.glsl", GL_VERTEX_SHADER));
        gLuminanceProgram.mShaderFiles.push_back(make_pair("deferred/luminanceF.glsl", GL_FRAGMENT_SHADER));
        gLuminanceProgram.mShaderLevel = mShaderLevel[SHADER_DEFERRED];
        success = gLuminanceProgram.createShader();
        llassert(success);
    }

    if (success)
    {
        gDeferredPostGammaCorrectProgram.mName = "Deferred Gamma Correction Post Process";
        gDeferredPostGammaCorrectProgram.mFeatures.hasSrgb = true;
        gDeferredPostGammaCorrectProgram.mFeatures.isDeferred = true;
        gDeferredPostGammaCorrectProgram.mShaderFiles.clear();
        gDeferredPostGammaCorrectProgram.clearPermutations();
        gDeferredPostGammaCorrectProgram.mShaderFiles.push_back(make_pair("deferred/postDeferredNoTCV.glsl", GL_VERTEX_SHADER));
        gDeferredPostGammaCorrectProgram.mShaderFiles.push_back(make_pair("deferred/postDeferredGammaCorrect.glsl", GL_FRAGMENT_SHADER));
        gDeferredPostGammaCorrectProgram.mShaderFiles.push_back(make_pair("deferred/fsDebandF.glsl", GL_FRAGMENT_SHADER)); // <FS:Trish/> Debanding dither
        gDeferredPostGammaCorrectProgram.mShaderLevel = mShaderLevel[SHADER_DEFERRED];
        success = gDeferredPostGammaCorrectProgram.createShader();
        llassert(success);
    }

    if (success)
    {
        gLegacyPostGammaCorrectProgram.mName = "Legacy Gamma Correction Post Process";
        gLegacyPostGammaCorrectProgram.mFeatures.hasSrgb = true;
        gLegacyPostGammaCorrectProgram.mFeatures.isDeferred = true;
        gLegacyPostGammaCorrectProgram.mShaderFiles.clear();
        gLegacyPostGammaCorrectProgram.clearPermutations();
        gLegacyPostGammaCorrectProgram.addPermutation("LEGACY_GAMMA", "1");
        gLegacyPostGammaCorrectProgram.mShaderFiles.push_back(make_pair("deferred/postDeferredNoTCV.glsl", GL_VERTEX_SHADER));
        gLegacyPostGammaCorrectProgram.mShaderFiles.push_back(make_pair("deferred/postDeferredGammaCorrect.glsl", GL_FRAGMENT_SHADER));
        gLegacyPostGammaCorrectProgram.mShaderFiles.push_back(make_pair("deferred/fsDebandF.glsl", GL_FRAGMENT_SHADER)); // <FS:Trish/> Debanding dither
        gLegacyPostGammaCorrectProgram.mShaderLevel = mShaderLevel[SHADER_DEFERRED];
        success = gLegacyPostGammaCorrectProgram.createShader();
        llassert(success);
    }

    if (success)
    {
        gDeferredPostTonemapProgram.mName = "Deferred Tonemap Post Process";
        gDeferredPostTonemapProgram.mFeatures.hasSrgb = true;
        gDeferredPostTonemapProgram.mFeatures.isDeferred = true;
        gDeferredPostTonemapProgram.mFeatures.hasTonemap = true;
        gDeferredPostTonemapProgram.mShaderFiles.clear();
        gDeferredPostTonemapProgram.clearPermutations();
        gDeferredPostTonemapProgram.mShaderFiles.push_back(make_pair("deferred/postDeferredNoTCV.glsl", GL_VERTEX_SHADER));
        gDeferredPostTonemapProgram.mShaderFiles.push_back(make_pair("deferred/postDeferredTonemap.glsl", GL_FRAGMENT_SHADER));
        gDeferredPostTonemapProgram.mShaderLevel = mShaderLevel[SHADER_DEFERRED];
        add_bicubic(&gDeferredPostTonemapProgram); // <FS:Trish/> the bloom fetch
        success = gDeferredPostTonemapProgram.createShader();
        llassert(success);
    }

    if (success)
    {
        gNoPostTonemapProgram.mName = "No Post Tonemap Post Process";
        gNoPostTonemapProgram.mFeatures.hasSrgb = true;
        gNoPostTonemapProgram.mFeatures.isDeferred = true;
        gNoPostTonemapProgram.mFeatures.hasTonemap = true;
        gNoPostTonemapProgram.mShaderFiles.clear();
        gNoPostTonemapProgram.clearPermutations();
        gNoPostTonemapProgram.addPermutation("NO_POST", "1");
        gNoPostTonemapProgram.mShaderFiles.push_back(make_pair("deferred/postDeferredNoTCV.glsl", GL_VERTEX_SHADER));
        gNoPostTonemapProgram.mShaderFiles.push_back(make_pair("deferred/postDeferredTonemap.glsl", GL_FRAGMENT_SHADER));
        gNoPostTonemapProgram.mShaderLevel = mShaderLevel[SHADER_DEFERRED];
        success = gNoPostTonemapProgram.createShader();
        llassert(success);
    }

    if (success)
    {
        gDeferredPostTonemapGammaCorrectProgram.mName = "Deferred Tonemap Gamma Post Process";
        gDeferredPostTonemapGammaCorrectProgram.mFeatures.hasSrgb = true;
        gDeferredPostTonemapGammaCorrectProgram.mFeatures.isDeferred = true;
        gDeferredPostTonemapGammaCorrectProgram.mFeatures.hasTonemap = true;
        gDeferredPostTonemapGammaCorrectProgram.mShaderFiles.clear();
        gDeferredPostTonemapGammaCorrectProgram.clearPermutations();
        gDeferredPostTonemapGammaCorrectProgram.addPermutation("GAMMA_CORRECT", "1");
        gDeferredPostTonemapGammaCorrectProgram.mShaderFiles.push_back(make_pair("deferred/postDeferredNoTCV.glsl", GL_VERTEX_SHADER));
        gDeferredPostTonemapGammaCorrectProgram.mShaderFiles.push_back(make_pair("deferred/postDeferredTonemap.glsl", GL_FRAGMENT_SHADER));
        gDeferredPostTonemapGammaCorrectProgram.mShaderFiles.push_back(make_pair("deferred/fsDebandF.glsl", GL_FRAGMENT_SHADER)); // <FS:Trish/> Debanding dither
        gDeferredPostTonemapGammaCorrectProgram.mShaderLevel = mShaderLevel[SHADER_DEFERRED];
        add_bicubic(&gDeferredPostTonemapGammaCorrectProgram); // <FS:Trish/> the bloom fetch
        success = gDeferredPostTonemapGammaCorrectProgram.createShader();
        llassert(success);
    }

    if (success)
    {
        gNoPostTonemapGammaCorrectProgram.mName = "No Post Tonemap Gamma Post Process";
        gNoPostTonemapGammaCorrectProgram.mFeatures.hasSrgb = true;
        gNoPostTonemapGammaCorrectProgram.mFeatures.isDeferred = true;
        gNoPostTonemapGammaCorrectProgram.mFeatures.hasTonemap = true;
        gNoPostTonemapGammaCorrectProgram.mShaderFiles.clear();
        gNoPostTonemapGammaCorrectProgram.clearPermutations();
        gNoPostTonemapGammaCorrectProgram.addPermutation("GAMMA_CORRECT", "1");
        gNoPostTonemapGammaCorrectProgram.addPermutation("NO_POST", "1");
        gNoPostTonemapGammaCorrectProgram.mShaderFiles.push_back(make_pair("deferred/postDeferredNoTCV.glsl", GL_VERTEX_SHADER));
        gNoPostTonemapGammaCorrectProgram.mShaderFiles.push_back(make_pair("deferred/postDeferredTonemap.glsl", GL_FRAGMENT_SHADER));
        gNoPostTonemapGammaCorrectProgram.mShaderFiles.push_back(make_pair("deferred/fsDebandF.glsl", GL_FRAGMENT_SHADER)); // <FS:Trish/> Debanding dither
        gNoPostTonemapGammaCorrectProgram.mShaderLevel = mShaderLevel[SHADER_DEFERRED];
        success = gNoPostTonemapGammaCorrectProgram.createShader();
        llassert(success);
    }

    if (success)
    {
        gDeferredPostTonemapLegacyGammaCorrectProgram.mName = "Deferred Tonemap Legacy Gamma Post Process";
        gDeferredPostTonemapLegacyGammaCorrectProgram.mFeatures.hasSrgb = true;
        gDeferredPostTonemapProgram.mFeatures.isDeferred = true;
        gDeferredPostTonemapLegacyGammaCorrectProgram.mFeatures.hasTonemap = true;
        gDeferredPostTonemapLegacyGammaCorrectProgram.mShaderFiles.clear();
        gDeferredPostTonemapLegacyGammaCorrectProgram.clearPermutations();
        gDeferredPostTonemapLegacyGammaCorrectProgram.addPermutation("GAMMA_CORRECT", "1");
        gDeferredPostTonemapLegacyGammaCorrectProgram.addPermutation("LEGACY_GAMMA", "1");
        gDeferredPostTonemapLegacyGammaCorrectProgram.mShaderFiles.push_back(make_pair("deferred/postDeferredNoTCV.glsl", GL_VERTEX_SHADER));
        gDeferredPostTonemapLegacyGammaCorrectProgram.mShaderFiles.push_back(make_pair("deferred/postDeferredTonemap.glsl", GL_FRAGMENT_SHADER));
        gDeferredPostTonemapLegacyGammaCorrectProgram.mShaderFiles.push_back(make_pair("deferred/fsDebandF.glsl", GL_FRAGMENT_SHADER)); // <FS:Trish/> Debanding dither
        gDeferredPostTonemapLegacyGammaCorrectProgram.mShaderLevel = mShaderLevel[SHADER_DEFERRED];
        add_bicubic(&gDeferredPostTonemapLegacyGammaCorrectProgram); // <FS:Trish/> the bloom fetch
        success = gDeferredPostTonemapLegacyGammaCorrectProgram.createShader();
        llassert(success);
    }

    if (success)
    {
        gNoPostTonemapLegacyGammaCorrectProgram.mName = "No Post Tonemap Legacy Gamma Post Process";
        gNoPostTonemapLegacyGammaCorrectProgram.mFeatures.hasSrgb = true;
        gNoPostTonemapLegacyGammaCorrectProgram.mFeatures.isDeferred = true;
        gNoPostTonemapLegacyGammaCorrectProgram.mFeatures.hasTonemap = true;
        gNoPostTonemapLegacyGammaCorrectProgram.mShaderFiles.clear();
        gNoPostTonemapLegacyGammaCorrectProgram.clearPermutations();
        gNoPostTonemapLegacyGammaCorrectProgram.addPermutation("NO_POST", "1");
        gNoPostTonemapLegacyGammaCorrectProgram.addPermutation("GAMMA_CORRECT", "1");
        gNoPostTonemapLegacyGammaCorrectProgram.addPermutation("LEGACY_GAMMA", "1");
        gNoPostTonemapLegacyGammaCorrectProgram.mShaderFiles.push_back(make_pair("deferred/postDeferredNoTCV.glsl", GL_VERTEX_SHADER));
        gNoPostTonemapLegacyGammaCorrectProgram.mShaderFiles.push_back(make_pair("deferred/postDeferredTonemap.glsl", GL_FRAGMENT_SHADER));
        gNoPostTonemapLegacyGammaCorrectProgram.mShaderFiles.push_back(make_pair("deferred/fsDebandF.glsl", GL_FRAGMENT_SHADER)); // <FS:Trish/> Debanding dither
        gNoPostTonemapLegacyGammaCorrectProgram.mShaderLevel = mShaderLevel[SHADER_DEFERRED];
        success = gNoPostTonemapLegacyGammaCorrectProgram.createShader();
        llassert(success);
    }

    // <FS:Trish> Sun rays, bloom and lens effects. Each is optional: one that fails to build
    // leaves its effect off (the pipeline checks isComplete()) instead of failing the deferred
    // renderer.
    if (success)
    {
        struct FSPostShader
        {
            LLGLSLShader* mShader;
            const char* mName;
            const char* mFile;
            bool mDeferred;
        };
        const FSPostShader fs_post_shaders[] = {
            { &gFSSunRaysProgram,          "FS Sun Rays",           "deferred/fsSunRaysF.glsl",          true },
            { &gFSSunRaysCompositeProgram, "FS Sun Rays Composite", "deferred/fsSunRaysCompositeF.glsl", true },
            { &gFSUnderwaterRaysProgram,   "FS Underwater Rays",    "deferred/fsUnderwaterRaysF.glsl",   true }, // <FS:Trish/> Underwater light rays
            { &gFSSpotVolumetricProgram,   "FS Spot Volumetric",    "deferred/fsSpotVolumetricF.glsl",   true },
            { &gFSSpotVolumetricCompositeProgram, "FS Spot Volumetric Composite", "deferred/fsSpotVolumetricCompositeF.glsl", true },
            { &gFSVolumetricCompositeProgram, "FS Volumetric Composite", "deferred/fsVolumetricCompositeF.glsl", true }, // <FS:Trish/> FSRenderMergePostPasses
            { &gFSSpotVolumetricTemporalProgram, "FS Spot Volumetric Temporal", "deferred/fsSpotVolumetricTemporalF.glsl", false }, // <FS:Trish/>
            { &gFSPointLightScatterProgram, "FS Point Light Scatter", "deferred/fsPointLightScatterF.glsl", true }, // <FS:Trish/> point lights glowing in fog
            { &gFSDustMotesProgram,        "FS Dust Motes",         "deferred/fsDustMotesF.glsl",        true }, // <FS:Trish/> Dust motes
            { &gFSBloomPrefilterProgram,   "FS Bloom Prefilter",    "deferred/fsBloomPrefilterF.glsl",   false },
            { &gFSBloomDownProgram,        "FS Bloom Downsample",   "deferred/fsBloomDownF.glsl",        false },
            { &gFSBloomUpProgram,          "FS Bloom Upsample",     "deferred/fsBloomUpF.glsl",          false },
            { &gFSBloomStreakProgram,      "FS Bloom Streak",       "deferred/fsBloomStreakF.glsl",      false }, // <FS:Trish/> Anamorphic streaks
            // <FS:Trish> FSRenderDualFilterBlur: the bloom chain and the SSR mip chain
            { &gFSDualFilterDownProgram,   "FS Dual Filter Downsample", "deferred/fsDualFilterDownF.glsl", false },
            { &gFSDualFilterUpProgram,     "FS Dual Filter Upsample",   "deferred/fsDualFilterUpF.glsl",   false },
            // </FS:Trish>
            { &gFSLensDirtProgram,         "FS Lens Dirt",          "deferred/fsLensDirtF.glsl",         false },
            { &gFSLensEffectsProgram,      "FS Lens Effects",       "deferred/fsLensEffectsF.glsl",      false },
            // <FS:Trish> FSRenderLensFlareHQ
            { &gFSLensFlareStateProgram,   "FS Lens Flare State",   "deferred/fsLensFlareStateF.glsl",   false },
            { &gFSLensFlarePickProgram,    "FS Lens Flare Pick",    "deferred/fsLensFlarePickF.glsl",    false },
            { &gFSLensFlareSelectProgram,  "FS Lens Flare Select",  "deferred/fsLensFlareSelectF.glsl",  false },
            { &gFSLensFlarePrepareProgram, "FS Lens Flare Prepare", "deferred/fsLensFlarePrepareF.glsl", false },
            // </FS:Trish>
            { &gFSAvatarMatteProgram,      "FS Avatar Matte",       "deferred/fsAvatarMatteF.glsl",      false },
            { &gFSPointShadowAtlasProgram, "FS Point Shadow Atlas", "deferred/fsPointShadowAtlasF.glsl", false }, // <FS:Trish/> FSRenderLocalLightShadowDebug
            { &gFSDynResUpscaleProgram,    "FS Dynamic Resolution Upscale", "deferred/fsDynResUpscaleF.glsl", false }, // <FS:Trish/>
            { &gFSTAAResolveProgram,       "FS TAA Resolve",        "deferred/fsTAAResolveF.glsl",       false }, // <FS:Trish/> FSRenderTAA
            // <FS:Trish> FSRenderPhotoShadows: the blend of the sun shadow over frames, and its write back
            { &gFSPhotoShadowAccumProgram, "FS Photo Shadow Blend", "deferred/fsPhotoShadowAccumF.glsl", true },
            { &gFSPhotoShadowApplyProgram, "FS Photo Shadow Apply", "deferred/fsPhotoShadowApplyF.glsl", false },
            // </FS:Trish>
            { &gFSTAASharpenProgram,       "FS TAA Sharpen",        "deferred/fsTAASharpenF.glsl",       false }, // <FS:Trish/> FSRenderTAA
            { &gFSTAAOverlayDepthProgram,  "FS TAA Overlay Depth",  "deferred/fsTAAOverlayDepthF.glsl",  false }, // <FS:Trish/> FSRenderTAA: depth for the overlays after the resolve
            { &gFSTAADepthCopyProgram,     "FS TAA Depth Copy",     "deferred/fsTAADepthCopyF.glsl",     false }, // <FS:Trish/> FSRenderTAA: that depth for the outlines after the present
        };
        for (const FSPostShader& post : fs_post_shaders)
        {
            post.mShader->mName = post.mName;
            post.mShader->mFeatures.isDeferred = post.mDeferred;
            post.mShader->mShaderFiles.clear();
            post.mShader->clearPermutations();
            // Dust motes are points, one per grid cell, with their own vertex shader. The lens effects'
            // vertex shader takes the lens flare's sun visibility once instead of per pixel.
            const char* vertex_file = "deferred/postDeferredNoTCV.glsl";
            if (post.mShader == &gFSDustMotesProgram)
            {
                vertex_file = "deferred/fsDustMotesV.glsl";
            }
            else if (post.mShader == &gFSLensEffectsProgram)
            {
                vertex_file = "deferred/fsLensEffectsV.glsl";
            }
            post.mShader->mShaderFiles.push_back(make_pair(vertex_file, GL_VERTEX_SHADER));
            post.mShader->mShaderFiles.push_back(make_pair(post.mFile, GL_FRAGMENT_SHADER));
            if (post.mShader == &gFSDynResUpscaleProgram)
            {
                post.mShader->mShaderFiles.push_back(make_pair("deferred/fsDebandF.glsl", GL_FRAGMENT_SHADER)); // Debanding dither
            }
            if (post.mShader == &gFSUnderwaterRaysProgram)
            {
                post.mShader->mShaderFiles.push_back(make_pair("deferred/fsCausticsF.glsl", GL_FRAGMENT_SHADER)); // the caustic pattern
            }
            if (post.mShader == &gFSSunRaysCompositeProgram || post.mShader == &gFSSpotVolumetricCompositeProgram ||
                post.mShader == &gFSVolumetricCompositeProgram || post.mShader == &gFSSpotVolumetricTemporalProgram)
            {
                add_bicubic(post.mShader); // reduced resolution upsample, history fetch
            }
            post.mShader->mShaderLevel = mShaderLevel[SHADER_DEFERRED];
            if (!post.mShader->createShader())
            {
                LL_WARNS("ShaderLoading") << post.mName << " failed to build, that effect stays off" << LL_ENDL;
                post.mShader->unload();
            }
        }
    }
    // </FS:Trish>

    // <FS:Trish> NVIDIA Image Scaling upscaler, built only while FSRenderUpscaler selects it.
    // Optional: without it the present falls back to the stock upscale.
    gFSNISUpscaleProgram.unload();
    static LLCachedControl<S32> fs_upscaler(gSavedSettings, "FSRenderUpscaler", 0);
    if (success && fs_upscaler == 1)
    {
        gFSNISUpscaleProgram.mName = "FS NIS Upscale";
        gFSNISUpscaleProgram.mFeatures.isDeferred = false;
        gFSNISUpscaleProgram.mShaderFiles.clear();
        gFSNISUpscaleProgram.clearPermutations();
        gFSNISUpscaleProgram.mShaderFiles.push_back(make_pair("deferred/postDeferredNoTCV.glsl", GL_VERTEX_SHADER));
        gFSNISUpscaleProgram.mShaderFiles.push_back(make_pair("deferred/fsNISUpscaleF.glsl", GL_FRAGMENT_SHADER));
        gFSNISUpscaleProgram.mShaderFiles.push_back(make_pair("deferred/fsDebandF.glsl", GL_FRAGMENT_SHADER)); // Debanding dither
        gFSNISUpscaleProgram.mShaderLevel = mShaderLevel[SHADER_DEFERRED];
        if (!gFSNISUpscaleProgram.createShader())
        {
            LL_WARNS("ShaderLoading") << "FS NIS Upscale failed to build, the stock upscale is used" << LL_ENDL;
            gFSNISUpscaleProgram.unload();
        }
    }
    // </FS:Trish>

    // <FS:Trish> Skin SSS blur, built only with the avatar g-buffer marking (FS_SKIN_SSS) on.
    // Optional: without it the effect stays off.
    gFSSkinSSSProgram.unload();
    if (success && LLGLSLShader::sGlobalDefines.count("FS_SKIN_SSS"))
    {
        gFSSkinSSSProgram.mName = "FS Skin SSS";
        gFSSkinSSSProgram.mFeatures.isDeferred = true;
        gFSSkinSSSProgram.mShaderFiles.clear();
        gFSSkinSSSProgram.clearPermutations();
        gFSSkinSSSProgram.mShaderFiles.push_back(make_pair("deferred/postDeferredNoTCV.glsl", GL_VERTEX_SHADER));
        gFSSkinSSSProgram.mShaderFiles.push_back(make_pair("deferred/fsSkinSSSF.glsl", GL_FRAGMENT_SHADER));
        gFSSkinSSSProgram.mShaderFiles.push_back(make_pair("deferred/fsSkinUtil.glsl", GL_FRAGMENT_SHADER)); // which pixels are skin
        gFSSkinSSSProgram.mShaderLevel = mShaderLevel[SHADER_DEFERRED];
        static LLCachedControl<bool> detect_material(gSavedSettings, "FSRenderSkinDetectMaterial", false);
        if (detect_material)
        {
            gFSSkinSSSProgram.addPermutation("FS_SKIN_DETECT_MATERIAL", "1"); // material score, fsSkinUtil.glsl
        }
        // Skin polish (GPU Gems 3 ch. 14), see fsSkinSSSF.glsl. The colour bleed amount is the
        // uniform fs_skin_albedo_split (fs_render_skin_sss).
        static LLCachedControl<bool> albedo_split(gSavedSettings, "FSRenderSkinAlbedoSplit", false);
        static LLCachedControl<bool> energy(gSavedSettings, "FSRenderSkinEnergy", false);
        static LLCachedControl<bool> tap_lod(gSavedSettings, "FSRenderSkinTapLOD", false);
        if (albedo_split)
        {
            gFSSkinSSSProgram.addPermutation("FS_SKIN_ALBEDO_SPLIT", "1");
        }
        if (energy)
        {
            gFSSkinSSSProgram.addPermutation("FS_SKIN_ENERGY", "1");
        }
        if (tap_lod)
        {
            gFSSkinSSSProgram.addPermutation("FS_SKIN_TAP_LOD", "1");
        }
        if (!gFSSkinSSSProgram.createShader())
        {
            LL_WARNS("ShaderLoading") << "FS Skin SSS failed to build, that effect stays off" << LL_ENDL;
            gFSSkinSSSProgram.unload();
        }
    }
    // </FS:Trish>

    // <FS:Trish> WBOIT composite. Optional like the post effects: without it, alpha stays sorted.
    gFSWBOITCompositeProgram.unload();
    if (success && use_wboit)
    {
        gFSWBOITCompositeProgram.mName = "FS WBOIT Composite";
        gFSWBOITCompositeProgram.mShaderFiles.clear();
        gFSWBOITCompositeProgram.clearPermutations();
        gFSWBOITCompositeProgram.mShaderFiles.push_back(make_pair("deferred/postDeferredNoTCV.glsl", GL_VERTEX_SHADER));
        gFSWBOITCompositeProgram.mShaderFiles.push_back(make_pair("deferred/fsWBOITCompositeF.glsl", GL_FRAGMENT_SHADER));
        gFSWBOITCompositeProgram.mShaderLevel = mShaderLevel[SHADER_DEFERRED];
        if (gFSWBOITCompositeProgram.createShader())
        {
            gFSAlphaWBOITShaders = true;
            gFSAlphaVBOITShaders = sFSUseVBOIT && sFSVBOITSplatReady; // <FS:Trish/> FSRenderAlphaVBOIT, with its splat programs
        }
        else
        {
            LL_WARNS("ShaderLoading") << "FS WBOIT Composite failed to build, transparency stays sorted" << LL_ENDL;
            gFSWBOITCompositeProgram.unload();
        }
    }
    // </FS:Trish>

    // <FS:Trish> FSRenderLowResParticles: its depth, mask and composite programs. Optional: without them
    // particles stay at full resolution.
    FSLowResParticles::loadShaders(success, mShaderLevel[SHADER_DEFERRED]);
    // </FS:Trish>

    // <FS:Trish> FSRenderAlphaGlassScattering: the composite that also tints, refracts and blurs the scene behind
    // glass. Built with the plain one whatever the setting, so toggling it needs no rebuild; without it, the
    // glass is accumulated as plain WBOIT.
    gFSWBOITGlassCompositeProgram.unload();
    if (success && gFSAlphaWBOITShaders)
    {
        gFSWBOITGlassCompositeProgram.mName = "FS WBOIT Glass Composite";
        gFSWBOITGlassCompositeProgram.mShaderFiles.clear();
        gFSWBOITGlassCompositeProgram.clearPermutations();
        gFSWBOITGlassCompositeProgram.mShaderFiles.push_back(make_pair("deferred/postDeferredNoTCV.glsl", GL_VERTEX_SHADER));
        gFSWBOITGlassCompositeProgram.mShaderFiles.push_back(make_pair("deferred/fsWBOITCompositeF.glsl", GL_FRAGMENT_SHADER));
        gFSWBOITGlassCompositeProgram.mShaderLevel = mShaderLevel[SHADER_DEFERRED];
        gFSWBOITGlassCompositeProgram.addPermutation("FS_GLASS", "1");
        if (!gFSWBOITGlassCompositeProgram.createShader())
        {
            LL_WARNS("ShaderLoading") << "FS WBOIT Glass Composite failed to build, glass stays plain WBOIT" << LL_ENDL;
            gFSWBOITGlassCompositeProgram.unload();
        }
    }
    // </FS:Trish>
    // <ID:VolumetricClouds> Optional like the post shaders above: if one fails to build, the clouds stay off.
    if (success && IDVolumetricClouds::isSupported())
    {
        const std::pair<LLGLSLShader*, const char*> cloud_shaders[] = {
            { &gIDCloudsProgram,          "deferred/idCloudsF.glsl" },
            { &gIDCloudsFastProgram,      "deferred/idCloudsF.glsl" },
            { &gIDCloudsCompositeProgram, "deferred/idCloudsCompositeF.glsl" },
            { &gIDCloudShadowProgram,     "deferred/idCloudShadowF.glsl" },
            { &gIDCloudsReprojectProgram, "deferred/idCloudsReprojectF.glsl" },
            { &gIDCloudsUpsampleProgram,  "deferred/idCloudsUpsampleF.glsl" },
            { &gIDCloudsFroxelProgram,      "deferred/idCloudsFroxelF.glsl" },
            { &gIDCloudsFroxelAccumProgram, "deferred/idCloudsFroxelF.glsl" },
            { &gIDCloudLightCacheProgram, "deferred/idCloudLightCacheF.glsl" },
        };
        for (const auto& [shader, file] : cloud_shaders)
        {
            shader->mName = file;
            shader->mFeatures.isDeferred = true;
            shader->mShaderFiles.clear();
            shader->clearPermutations();
            shader->mShaderFiles.push_back(make_pair("deferred/postDeferredNoTCV.glsl", GL_VERTEX_SHADER));
            shader->mShaderFiles.push_back(make_pair(file, GL_FRAGMENT_SHADER));
            shader->mShaderLevel = mShaderLevel[SHADER_DEFERRED];
            if (shader == &gIDCloudsFastProgram)
            {
                shader->mName = "deferred/idCloudsF.glsl (fast)";
                shader->mShaderFiles.push_back(make_pair("deferred/idCloudMarchUtil.glsl", GL_FRAGMENT_SHADER));
                shader->addPermutation("ID_CLOUD_FAST", "1");
            }
            if (shader == &gIDCloudsFroxelAccumProgram)
            {
                shader->mName = "deferred/idCloudsFroxelF.glsl (accumulate)";
                shader->addPermutation("ID_FROXEL_ACCUM", "1");
                if (IDVolumetricClouds::usesFroxelImage())
                {
                    shader->addPermutation("ID_FROXEL_IMAGE", "1");
                }
            }
            if (shader == &gIDCloudsProgram || shader == &gIDCloudsFroxelProgram)
            {
                shader->mShaderFiles.push_back(make_pair("deferred/idCloudMarchUtil.glsl", GL_FRAGMENT_SHADER));
                shader->mFeatures.hasShadows = use_sun_shadow;
                if (use_sun_shadow)
                {
                    shader->addPermutation("HAS_SUN_SHADOW", "1");
                }
            }
            if (!shader->createShader())
            {
                const bool froxel = shader == &gIDCloudsFroxelProgram || shader == &gIDCloudsFroxelAccumProgram;
                const bool cache = shader == &gIDCloudLightCacheProgram;
                const bool fast = shader == &gIDCloudsFastProgram;
                LL_WARNS("ShaderLoading") << shader->mName << " failed to build, "
                                          << (froxel ? "the fog fade on see-through surfaces stays off"
                                              : (cache ? "clouds march their lighting in full"
                                                  : (fast ? "using the full cloud march shader" : "volumetric clouds stay off"))) << LL_ENDL;
                shader->unload();
            }
        }
    }
    // </ID:VolumetricClouds>

    // <ID:Weather> Optional: without them nothing counts as sheltered and the debug view stays off.
    if (success)
    {
        gIDShelterProgram.mName = "deferred/idShelterF.glsl";
        gIDShelterProgram.mShaderFiles.clear();
        gIDShelterProgram.clearPermutations();
        gIDShelterProgram.mShaderFiles.push_back(make_pair("deferred/idShelterV.glsl", GL_VERTEX_SHADER));
        gIDShelterProgram.mShaderFiles.push_back(make_pair("deferred/idShelterF.glsl", GL_FRAGMENT_SHADER));
        gIDShelterProgram.mShaderLevel = mShaderLevel[SHADER_DEFERRED];
        if (!gIDShelterProgram.createShader())
        {
            LL_WARNS("ShaderLoading") << gIDShelterProgram.mName << " failed to build, weather ignores cover" << LL_ENDL;
            gIDShelterProgram.unload();
        }

        gIDShelterDebugProgram.mName = "deferred/idShelterDebugF.glsl";
        gIDShelterDebugProgram.mShaderFiles.clear();
        gIDShelterDebugProgram.clearPermutations();
        gIDShelterDebugProgram.mShaderFiles.push_back(make_pair("deferred/postDeferredNoTCV.glsl", GL_VERTEX_SHADER));
        gIDShelterDebugProgram.mShaderFiles.push_back(make_pair("deferred/idShelterDebugF.glsl", GL_FRAGMENT_SHADER));
        gIDShelterDebugProgram.mShaderFiles.push_back(make_pair("deferred/idWeatherUtil.glsl", GL_FRAGMENT_SHADER));
        gIDShelterDebugProgram.mShaderLevel = mShaderLevel[SHADER_DEFERRED];
        if (!gIDShelterDebugProgram.createShader())
        {
            LL_WARNS("ShaderLoading") << gIDShelterDebugProgram.mName << " failed to build, the shelter debug view stays off" << LL_ENDL;
            gIDShelterDebugProgram.unload();
        }

        if (gGLManager.mGLVersion >= 4.3f)
        {
            gIDWeatherCanopyProgram.mName = "deferred/idWeatherCanopyF.glsl";
            gIDWeatherCanopyProgram.mShaderFiles.clear();
            gIDWeatherCanopyProgram.clearPermutations();
            gIDWeatherCanopyProgram.mShaderFiles.push_back(make_pair("deferred/idShelterV.glsl", GL_VERTEX_SHADER));
            gIDWeatherCanopyProgram.mShaderFiles.push_back(make_pair("deferred/idWeatherCanopyF.glsl", GL_FRAGMENT_SHADER));
            gIDWeatherCanopyProgram.mShaderLevel = mShaderLevel[SHADER_DEFERRED];
            if (!gIDWeatherCanopyProgram.createShader())
            {
                LL_WARNS("ShaderLoading") << gIDWeatherCanopyProgram.mName << " failed to build, leaves don't fall from trees" << LL_ENDL;
                gIDWeatherCanopyProgram.unload();
            }

            gIDWeatherFogWallsProgram.mName = "deferred/idWeatherFogWallsF.glsl";
            gIDWeatherFogWallsProgram.mShaderFiles.clear();
            gIDWeatherFogWallsProgram.clearPermutations();
            gIDWeatherFogWallsProgram.mShaderFiles.push_back(make_pair("deferred/idWeatherFogWallsV.glsl", GL_VERTEX_SHADER));
            gIDWeatherFogWallsProgram.mShaderFiles.push_back(make_pair("deferred/idWeatherFogWallsF.glsl", GL_FRAGMENT_SHADER));
            gIDWeatherFogWallsProgram.mShaderLevel = mShaderLevel[SHADER_DEFERRED];
            if (!gIDWeatherFogWallsProgram.createShader())
            {
                LL_WARNS("ShaderLoading") << gIDWeatherFogWallsProgram.mName << " failed to build, the weather fog ignores walls" << LL_ENDL;
                gIDWeatherFogWallsProgram.unload();
            }
        }

        LLGLSLShader* rain_programs[] = { &gIDRainProgram, &gIDRainSplashProgram };
        const char* rain_vertex[] = { "deferred/idRainV.glsl", "deferred/idRainSplashV.glsl" };
        for (U32 i = 0; i < 2; ++i)
        {
            LLGLSLShader& shader = *rain_programs[i];
            shader.mName = rain_vertex[i];
            shader.mFeatures.calculatesAtmospherics = true;
            shader.mFeatures.hasAtmospherics = true;
            shader.mFeatures.hasGamma = true;
            shader.mFeatures.hasSrgb = true;
            shader.mFeatures.isDeferred = true;
            shader.mFeatures.isAlphaLighting = true;
            shader.mShaderFiles.clear();
            shader.clearPermutations();
            shader.mShaderFiles.push_back(make_pair(rain_vertex[i], GL_VERTEX_SHADER));
            shader.mShaderFiles.push_back(make_pair("deferred/idWeatherUtil.glsl", GL_VERTEX_SHADER));
            shader.mShaderFiles.push_back(make_pair("deferred/idRainF.glsl", GL_FRAGMENT_SHADER));
            shader.mShaderFiles.push_back(make_pair("deferred/idRainSkyF.glsl", GL_FRAGMENT_SHADER));
            shader.mShaderFiles.push_back(make_pair("deferred/idWeatherUtil.glsl", GL_FRAGMENT_SHADER));
            shader.mShaderLevel = mShaderLevel[SHADER_DEFERRED];
            if (!shader.createShader())
            {
                LL_WARNS("ShaderLoading") << shader.mName << " failed to build, no rain or snow falls" << LL_ENDL;
                shader.unload();
            }
        }

        if (gGLManager.mGLVersion >= 4.3f)
        {
            gIDDebrisProgram.mName = "deferred/idWeatherDebrisF.glsl";
            gIDDebrisProgram.mFeatures.calculatesAtmospherics = true;
            gIDDebrisProgram.mFeatures.hasAtmospherics = true;
            gIDDebrisProgram.mFeatures.hasGamma = true;
            gIDDebrisProgram.mFeatures.hasSrgb = true;
            gIDDebrisProgram.mFeatures.isDeferred = true;
            gIDDebrisProgram.mFeatures.isAlphaLighting = true;
            gIDDebrisProgram.mShaderFiles.clear();
            gIDDebrisProgram.clearPermutations();
            if (use_sun_shadow)
            {
                gIDDebrisProgram.addPermutation("HAS_SUN_SHADOW", "1");
            }
            gIDDebrisProgram.mShaderFiles.push_back(make_pair("deferred/idWeatherDebrisV.glsl", GL_VERTEX_SHADER));
            gIDDebrisProgram.mShaderFiles.push_back(make_pair("deferred/idWeatherDebrisF.glsl", GL_FRAGMENT_SHADER));
            gIDDebrisProgram.mShaderFiles.push_back(make_pair("deferred/idRainSkyF.glsl", GL_FRAGMENT_SHADER));
            gIDDebrisProgram.mShaderFiles.push_back(make_pair("deferred/idWeatherUtil.glsl", GL_FRAGMENT_SHADER));
            gIDDebrisProgram.mShaderLevel = mShaderLevel[SHADER_DEFERRED];
            if (!gIDDebrisProgram.createShader())
            {
                LL_WARNS("ShaderLoading") << gIDDebrisProgram.mName << " failed to build, no debris shows" << LL_ENDL;
                gIDDebrisProgram.unload();
            }
        }

        gIDWeatherTumbleweedProgram.mName = "deferred/idWeatherTumbleweedF.glsl";
        gIDWeatherTumbleweedProgram.mFeatures.hasSrgb = true;
        gIDWeatherTumbleweedProgram.mShaderFiles.clear();
        gIDWeatherTumbleweedProgram.clearPermutations();
        gIDWeatherTumbleweedProgram.mShaderFiles.push_back(make_pair("deferred/idWeatherTumbleweedV.glsl", GL_VERTEX_SHADER));
        gIDWeatherTumbleweedProgram.mShaderFiles.push_back(make_pair("deferred/idWeatherTumbleweedF.glsl", GL_FRAGMENT_SHADER));
        gIDWeatherTumbleweedProgram.mShaderLevel = mShaderLevel[SHADER_DEFERRED];
        if (!gIDWeatherTumbleweedProgram.createShader())
        {
            LL_WARNS("ShaderLoading") << gIDWeatherTumbleweedProgram.mName << " failed to build, no tumbleweeds roll" << LL_ENDL;
            gIDWeatherTumbleweedProgram.unload();
        }

        gIDWeatherTumbleweedMotionProgram.mName = "deferred/idWeatherTumbleweedF.glsl (motion)";
        gIDWeatherTumbleweedMotionProgram.mShaderFiles.clear();
        gIDWeatherTumbleweedMotionProgram.clearPermutations();
        gIDWeatherTumbleweedMotionProgram.addPermutation("ID_TW_MOTION", "1");
        gIDWeatherTumbleweedMotionProgram.mShaderFiles.push_back(make_pair("deferred/idWeatherTumbleweedV.glsl", GL_VERTEX_SHADER));
        gIDWeatherTumbleweedMotionProgram.mShaderFiles.push_back(make_pair("deferred/idWeatherTumbleweedF.glsl", GL_FRAGMENT_SHADER));
        gIDWeatherTumbleweedMotionProgram.mShaderLevel = mShaderLevel[SHADER_DEFERRED];
        if (!gIDWeatherTumbleweedMotionProgram.createShader())
        {
            LL_WARNS("ShaderLoading") << gIDWeatherTumbleweedMotionProgram.mName << " failed to build, tumbleweeds keep the camera motion"
                                      << LL_ENDL;
            gIDWeatherTumbleweedMotionProgram.unload();
        }

        gIDRainFarProgram.mName = "deferred/idRainFarF.glsl";
        gIDRainFarProgram.mFeatures.calculatesAtmospherics = true;
        gIDRainFarProgram.mFeatures.hasAtmospherics = true;
        gIDRainFarProgram.mFeatures.hasGamma = true;
        gIDRainFarProgram.mFeatures.hasSrgb = true;
        gIDRainFarProgram.mFeatures.isDeferred = true;
        gIDRainFarProgram.mFeatures.isAlphaLighting = true;
        gIDRainFarProgram.mShaderFiles.clear();
        gIDRainFarProgram.clearPermutations();
        gIDRainFarProgram.mShaderFiles.push_back(make_pair("deferred/postDeferredNoTCV.glsl", GL_VERTEX_SHADER));
        gIDRainFarProgram.mShaderFiles.push_back(make_pair("deferred/idRainFarF.glsl", GL_FRAGMENT_SHADER));
        gIDRainFarProgram.mShaderFiles.push_back(make_pair("deferred/idRainSkyF.glsl", GL_FRAGMENT_SHADER));
        gIDRainFarProgram.mShaderFiles.push_back(make_pair("deferred/idWeatherUtil.glsl", GL_FRAGMENT_SHADER));
        gIDRainFarProgram.mShaderLevel = mShaderLevel[SHADER_DEFERRED];
        if (!gIDRainFarProgram.createShader())
        {
            LL_WARNS("ShaderLoading") << gIDRainFarProgram.mName << " failed to build, no rain or snow in the distance" << LL_ENDL;
            gIDRainFarProgram.unload();
        }

        gIDRainWetUpdateProgram.mName = "deferred/idRainWetUpdateF.glsl";
        gIDRainWetUpdateProgram.mShaderFiles.clear();
        gIDRainWetUpdateProgram.clearPermutations();
        gIDRainWetUpdateProgram.mShaderFiles.push_back(make_pair("deferred/postDeferredNoTCV.glsl", GL_VERTEX_SHADER));
        gIDRainWetUpdateProgram.mShaderFiles.push_back(make_pair("deferred/idRainWetUpdateF.glsl", GL_FRAGMENT_SHADER));
        gIDRainWetUpdateProgram.mShaderFiles.push_back(make_pair("deferred/idWeatherUtil.glsl", GL_FRAGMENT_SHADER));
        gIDRainWetUpdateProgram.mShaderLevel = mShaderLevel[SHADER_DEFERRED];
        if (!gIDRainWetUpdateProgram.createShader())
        {
            LL_WARNS("ShaderLoading") << gIDRainWetUpdateProgram.mName << " failed to build, the ground stays dry" << LL_ENDL;
            gIDRainWetUpdateProgram.unload();
        }

        gIDRainWetProgram.mName = "deferred/idRainWetF.glsl";
        gIDRainWetProgram.mFeatures.hasSrgb = true;
        gIDRainWetProgram.mFeatures.isDeferred = true;
        gIDRainWetProgram.mShaderFiles.clear();
        gIDRainWetProgram.clearPermutations();
        gIDRainWetProgram.mShaderFiles.push_back(make_pair("deferred/postDeferredNoTCV.glsl", GL_VERTEX_SHADER));
        gIDRainWetProgram.mShaderFiles.push_back(make_pair("deferred/idRainWetF.glsl", GL_FRAGMENT_SHADER));
        gIDRainWetProgram.mShaderFiles.push_back(make_pair("deferred/idWeatherUtil.glsl", GL_FRAGMENT_SHADER));
        gIDRainWetProgram.mShaderFiles.push_back(make_pair("deferred/idSnowUtil.glsl", GL_FRAGMENT_SHADER));
        gIDRainWetProgram.mShaderFiles.push_back(make_pair("deferred/idSnowCoverF.glsl", GL_FRAGMENT_SHADER));
        gIDRainWetProgram.mShaderLevel = mShaderLevel[SHADER_DEFERRED];
        if (!gIDRainWetProgram.createShader())
        {
            LL_WARNS("ShaderLoading") << gIDRainWetProgram.mName << " failed to build, the ground never looks wet" << LL_ENDL;
            gIDRainWetProgram.unload();
        }

        gIDSnowPrintProgram.mName = "deferred/idSnowPrintV.glsl";
        gIDSnowPrintProgram.mShaderFiles.clear();
        gIDSnowPrintProgram.clearPermutations();
        gIDSnowPrintProgram.mShaderFiles.push_back(make_pair("deferred/idSnowPrintV.glsl", GL_VERTEX_SHADER));
        gIDSnowPrintProgram.mShaderFiles.push_back(make_pair("deferred/idWeatherUtil.glsl", GL_VERTEX_SHADER));
        gIDSnowPrintProgram.mShaderFiles.push_back(make_pair("deferred/idSnowPrintF.glsl", GL_FRAGMENT_SHADER));
        gIDSnowPrintProgram.mShaderFiles.push_back(make_pair("deferred/idWeatherUtil.glsl", GL_FRAGMENT_SHADER));
        gIDSnowPrintProgram.mShaderLevel = mShaderLevel[SHADER_DEFERRED];
        if (!gIDSnowPrintProgram.createShader())
        {
            LL_WARNS("ShaderLoading") << gIDSnowPrintProgram.mName << " failed to build, the snow takes no prints" << LL_ENDL;
            gIDSnowPrintProgram.unload();
        }

        gIDSnowBaseProgram.mName = "deferred/idSnowBaseF.glsl";
        gIDSnowBaseProgram.mShaderFiles.clear();
        gIDSnowBaseProgram.clearPermutations();
        gIDSnowBaseProgram.mShaderFiles.push_back(make_pair("deferred/postDeferredNoTCV.glsl", GL_VERTEX_SHADER));
        gIDSnowBaseProgram.mShaderFiles.push_back(make_pair("deferred/idSnowBaseF.glsl", GL_FRAGMENT_SHADER));
        gIDSnowBaseProgram.mShaderFiles.push_back(make_pair("deferred/idWeatherUtil.glsl", GL_FRAGMENT_SHADER));
        gIDSnowBaseProgram.mShaderFiles.push_back(make_pair("deferred/idSnowUtil.glsl", GL_FRAGMENT_SHADER));
        gIDSnowBaseProgram.mShaderLevel = mShaderLevel[SHADER_DEFERRED];
        if (!gIDSnowBaseProgram.createShader())
        {
            LL_WARNS("ShaderLoading") << gIDSnowBaseProgram.mName << " failed to build, the snow never lies deep" << LL_ENDL;
            gIDSnowBaseProgram.unload();
        }

        gIDSnowPointsProgram.mName = "deferred/idSnowGridF.glsl (points)";
        gIDSnowPointsProgram.mShaderFiles.clear();
        gIDSnowPointsProgram.clearPermutations();
        gIDSnowPointsProgram.addPermutation("ID_SNOW_POINTS", "1");
        gIDSnowPointsProgram.mShaderFiles.push_back(make_pair("deferred/postDeferredNoTCV.glsl", GL_VERTEX_SHADER));
        gIDSnowPointsProgram.mShaderFiles.push_back(make_pair("deferred/idSnowGridF.glsl", GL_FRAGMENT_SHADER));
        gIDSnowPointsProgram.mShaderFiles.push_back(make_pair("deferred/idWeatherUtil.glsl", GL_FRAGMENT_SHADER));
        gIDSnowPointsProgram.mShaderFiles.push_back(make_pair("deferred/idSnowUtil.glsl", GL_FRAGMENT_SHADER));
        gIDSnowPointsProgram.mShaderLevel = mShaderLevel[SHADER_DEFERRED];
        if (!gIDSnowPointsProgram.createShader())
        {
            LL_WARNS("ShaderLoading") << gIDSnowPointsProgram.mName << " failed to build, the snow never lies deep" << LL_ENDL;
            gIDSnowPointsProgram.unload();
        }

        gIDSnowShapeProgram.mName = "deferred/idSnowGridF.glsl (shape)";
        gIDSnowShapeProgram.mShaderFiles.clear();
        gIDSnowShapeProgram.clearPermutations();
        gIDSnowShapeProgram.addPermutation("ID_SNOW_SHAPE", "1");
        gIDSnowShapeProgram.mShaderFiles.push_back(make_pair("deferred/postDeferredNoTCV.glsl", GL_VERTEX_SHADER));
        gIDSnowShapeProgram.mShaderFiles.push_back(make_pair("deferred/idSnowGridF.glsl", GL_FRAGMENT_SHADER));
        gIDSnowShapeProgram.mShaderFiles.push_back(make_pair("deferred/idWeatherUtil.glsl", GL_FRAGMENT_SHADER));
        gIDSnowShapeProgram.mShaderFiles.push_back(make_pair("deferred/idSnowUtil.glsl", GL_FRAGMENT_SHADER));
        gIDSnowShapeProgram.mShaderLevel = mShaderLevel[SHADER_DEFERRED];
        if (!gIDSnowShapeProgram.createShader())
        {
            LL_WARNS("ShaderLoading") << gIDSnowShapeProgram.mName << " failed to build, the snow never lies deep" << LL_ENDL;
            gIDSnowShapeProgram.unload();
        }

        gIDSnowCellsProgram.mName = "deferred/idSnowGridF.glsl";
        gIDSnowCellsProgram.mShaderFiles.clear();
        gIDSnowCellsProgram.clearPermutations();
        gIDSnowCellsProgram.mShaderFiles.push_back(make_pair("deferred/postDeferredNoTCV.glsl", GL_VERTEX_SHADER));
        gIDSnowCellsProgram.mShaderFiles.push_back(make_pair("deferred/idSnowGridF.glsl", GL_FRAGMENT_SHADER));
        gIDSnowCellsProgram.mShaderFiles.push_back(make_pair("deferred/idWeatherUtil.glsl", GL_FRAGMENT_SHADER));
        gIDSnowCellsProgram.mShaderFiles.push_back(make_pair("deferred/idSnowUtil.glsl", GL_FRAGMENT_SHADER));
        gIDSnowCellsProgram.mShaderLevel = mShaderLevel[SHADER_DEFERRED];
        if (!gIDSnowCellsProgram.createShader())
        {
            LL_WARNS("ShaderLoading") << gIDSnowCellsProgram.mName << " failed to build, the snow never lies deep" << LL_ENDL;
            gIDSnowCellsProgram.unload();
        }

        gIDSnowDeepProgram.mName = "deferred/idSnowDeepF.glsl";
        gIDSnowDeepProgram.mFeatures.hasSrgb = true;
        gIDSnowDeepProgram.mShaderFiles.clear();
        gIDSnowDeepProgram.clearPermutations();
        gIDSnowDeepProgram.mShaderFiles.push_back(make_pair("deferred/idSnowDeepV.glsl", GL_VERTEX_SHADER));
        gIDSnowDeepProgram.mShaderFiles.push_back(make_pair("deferred/idWeatherUtil.glsl", GL_VERTEX_SHADER));
        gIDSnowDeepProgram.mShaderFiles.push_back(make_pair("deferred/idSnowUtil.glsl", GL_VERTEX_SHADER));
        gIDSnowDeepProgram.mShaderFiles.push_back(make_pair("deferred/idSnowDeepF.glsl", GL_FRAGMENT_SHADER));
        gIDSnowDeepProgram.mShaderFiles.push_back(make_pair("deferred/idWeatherUtil.glsl", GL_FRAGMENT_SHADER));
        gIDSnowDeepProgram.mShaderFiles.push_back(make_pair("deferred/idSnowUtil.glsl", GL_FRAGMENT_SHADER));
        gIDSnowDeepProgram.mShaderFiles.push_back(make_pair("deferred/idSnowCoverF.glsl", GL_FRAGMENT_SHADER));
        gIDSnowDeepProgram.mShaderLevel = mShaderLevel[SHADER_DEFERRED];
        if (!gIDSnowDeepProgram.createShader())
        {
            LL_WARNS("ShaderLoading") << gIDSnowDeepProgram.mName << " failed to build, the snow never lies deep" << LL_ENDL;
            gIDSnowDeepProgram.unload();
        }

        gIDLightningProgram.mName = "deferred/idLightningV.glsl";
        gIDLightningProgram.mFeatures.calculatesAtmospherics = true;
        gIDLightningProgram.mFeatures.hasAtmospherics = true;
        gIDLightningProgram.mFeatures.hasGamma = true;
        gIDLightningProgram.mFeatures.hasSrgb = true;
        gIDLightningProgram.mFeatures.isDeferred = true;
        gIDLightningProgram.mFeatures.isAlphaLighting = true;
        gIDLightningProgram.mShaderFiles.clear();
        gIDLightningProgram.clearPermutations();
        gIDLightningProgram.mShaderFiles.push_back(make_pair("deferred/idLightningV.glsl", GL_VERTEX_SHADER));
        gIDLightningProgram.mShaderFiles.push_back(make_pair("deferred/idLightningF.glsl", GL_FRAGMENT_SHADER));
        gIDLightningProgram.mShaderLevel = mShaderLevel[SHADER_DEFERRED];
        if (!gIDLightningProgram.createShader())
        {
            LL_WARNS("ShaderLoading") << gIDLightningProgram.mName << " failed to build, no lightning bolts show" << LL_ENDL;
            gIDLightningProgram.unload();
        }

        LLGLSLShader* aurora_programs[] = { &gIDAuroraFieldProgram, &gIDAuroraLightProgram, &gIDAuroraSkyProgram };
        const char* aurora_fragment[] = { "deferred/idAuroraFieldF.glsl", "deferred/idAuroraLightF.glsl", "deferred/idAuroraSkyF.glsl" };
        for (U32 i = 0; i < 3; ++i)
        {
            LLGLSLShader& shader = *aurora_programs[i];
            shader.mName = aurora_fragment[i];
            shader.mShaderFiles.clear();
            shader.clearPermutations();
            shader.mShaderFiles.push_back(make_pair("deferred/postDeferredNoTCV.glsl", GL_VERTEX_SHADER));
            shader.mShaderFiles.push_back(make_pair(aurora_fragment[i], GL_FRAGMENT_SHADER));
            shader.mShaderLevel = mShaderLevel[SHADER_DEFERRED];
            if (!shader.createShader())
            {
                LL_WARNS("ShaderLoading") << shader.mName << " failed to build, no northern lights show" << LL_ENDL;
                shader.unload();
            }
        }
    }
    // </ID:Weather>

    if (success && gGLManager.mGLVersion > 3.9f)
    {
        std::vector<std::pair<std::string, std::string>> quality_levels = { {"12", "Low"},
                                                                             {"23", "Medium"},
                                                                             {"28", "High"},
                                                                             {"39", "Ultra"} };
        int i = 0;
        bool failed = false;
        for (const auto& quality_pair : quality_levels)
        {
            if (success)
            {
                gFXAAProgram[i].mName = llformat("FXAA Shader (%s)", quality_pair.second.c_str());
                gFXAAProgram[i].mFeatures.isDeferred = true;
                gFXAAProgram[i].mShaderFiles.clear();
                gFXAAProgram[i].mShaderFiles.push_back(make_pair("deferred/postDeferredV.glsl", GL_VERTEX_SHADER));
                gFXAAProgram[i].mShaderFiles.push_back(make_pair("deferred/fxaaF.glsl", GL_FRAGMENT_SHADER));

                gFXAAProgram[i].clearPermutations();
                gFXAAProgram[i].addPermutation("FXAA_QUALITY__PRESET", quality_pair.first);
                if (gGLManager.mGLVersion > 3.9)
                {
                    gFXAAProgram[i].addPermutation("FXAA_GLSL_400", "1");
                }
                else
                {
                    gFXAAProgram[i].addPermutation("FXAA_GLSL_130", "1");
                }

                gFXAAProgram[i].mShaderLevel = mShaderLevel[SHADER_DEFERRED];
                success = gFXAAProgram[i].createShader();
                // llassert(success);
                if (!success)
                {
                    LL_WARNS() << "Failed to create shader '" << gFXAAProgram[i].mName << "', disabling!" << LL_ENDL;
                    // continue as if this shader never happened
                    failed = true;
                    success = true;
                    break;
                }
            }
            ++i;
        }

        if (failed)
        {
            for (auto i = 0; i < 4; ++i)
            {
                gFXAAProgram[i].unload();
            }
        }
    }

    if (gGLManager.mGLVersion > 3.15f && success)
    {
        std::vector<std::pair<std::string, std::string>> quality_levels = { {"SMAA_PRESET_LOW", "Low"},
                                                                             {"SMAA_PRESET_MEDIUM", "Medium"},
                                                                             {"SMAA_PRESET_HIGH", "High"},
                                                                          {"SMAA_PRESET_ULTRA", "Ultra"} };
        int i = 0;
        bool failed = false;
        for (const auto& smaa_pair : quality_levels)
        {
            std::map<std::string, std::string> defines;
            if (gGLManager.mGLVersion >= 4.f)
                defines.emplace("SMAA_GLSL_4", "1");
            else if (gGLManager.mGLVersion >= 3.1f)
                defines.emplace("SMAA_GLSL_3", "1");
            else
                defines.emplace("SMAA_GLSL_2", "1");
            defines.emplace("SMAA_PREDICATION", "0");
            defines.emplace("SMAA_REPROJECTION", "0");
            defines.emplace(smaa_pair.first, "1");

            if (success)
            {
                gSMAAEdgeDetectProgram[i].mName = llformat("SMAA Edge Detection (%s)", smaa_pair.second.c_str());
                gSMAAEdgeDetectProgram[i].mFeatures.isDeferred = true;

                gSMAAEdgeDetectProgram[i].clearPermutations();
                gSMAAEdgeDetectProgram[i].addPermutations(defines);

                gSMAAEdgeDetectProgram[i].mShaderFiles.clear();
                gSMAAEdgeDetectProgram[i].mShaderFiles.push_back(make_pair("deferred/SMAAEdgeDetectF.glsl", GL_FRAGMENT_SHADER));
                gSMAAEdgeDetectProgram[i].mShaderFiles.push_back(make_pair("deferred/SMAAEdgeDetectV.glsl", GL_VERTEX_SHADER));
                gSMAAEdgeDetectProgram[i].mShaderFiles.push_back(make_pair("deferred/SMAA.glsl", GL_FRAGMENT_SHADER));
                gSMAAEdgeDetectProgram[i].mShaderFiles.push_back(make_pair("deferred/SMAA.glsl", GL_VERTEX_SHADER));
                gSMAAEdgeDetectProgram[i].mShaderLevel = mShaderLevel[SHADER_DEFERRED];
                success = gSMAAEdgeDetectProgram[i].createShader();
                // llassert(success);
                if (!success)
                {
                    LL_WARNS() << "Failed to create shader '" << gSMAAEdgeDetectProgram[i].mName << "', disabling!" << LL_ENDL;
                    // continue as if this shader never happened
                    failed = true;
                    success = true;
                    break;
                }
            }

            if (success)
            {
                gSMAABlendWeightsProgram[i].mName = llformat("SMAA Blending Weights (%s)", smaa_pair.second.c_str());
                gSMAABlendWeightsProgram[i].mFeatures.isDeferred = true;

                gSMAABlendWeightsProgram[i].clearPermutations();
                gSMAABlendWeightsProgram[i].addPermutations(defines);

                gSMAABlendWeightsProgram[i].mShaderFiles.clear();
                gSMAABlendWeightsProgram[i].mShaderFiles.push_back(make_pair("deferred/SMAABlendWeightsF.glsl", GL_FRAGMENT_SHADER));
                gSMAABlendWeightsProgram[i].mShaderFiles.push_back(make_pair("deferred/SMAABlendWeightsV.glsl", GL_VERTEX_SHADER));
                gSMAABlendWeightsProgram[i].mShaderFiles.push_back(make_pair("deferred/SMAA.glsl", GL_FRAGMENT_SHADER));
                gSMAABlendWeightsProgram[i].mShaderFiles.push_back(make_pair("deferred/SMAA.glsl", GL_VERTEX_SHADER));
                gSMAABlendWeightsProgram[i].mShaderLevel = mShaderLevel[SHADER_DEFERRED];
                success = gSMAABlendWeightsProgram[i].createShader();
                // llassert(success);
                if (!success)
                {
                    LL_WARNS() << "Failed to create shader '" << gSMAABlendWeightsProgram[i].mName << "', disabling!" << LL_ENDL;
                    // continue as if this shader never happened
                    failed = true;
                    success = true;
                    break;
                }
            }

            if (success)
            {
                gSMAANeighborhoodBlendProgram[i].mName = llformat("SMAA Neighborhood Blending (%s)", smaa_pair.second.c_str());
                gSMAANeighborhoodBlendProgram[i].mFeatures.isDeferred = true;

                gSMAANeighborhoodBlendProgram[i].clearPermutations();
                gSMAANeighborhoodBlendProgram[i].addPermutations(defines);

                gSMAANeighborhoodBlendProgram[i].mShaderFiles.clear();
                gSMAANeighborhoodBlendProgram[i].mShaderFiles.push_back(make_pair("deferred/SMAANeighborhoodBlendF.glsl", GL_FRAGMENT_SHADER));
                gSMAANeighborhoodBlendProgram[i].mShaderFiles.push_back(make_pair("deferred/SMAANeighborhoodBlendV.glsl", GL_VERTEX_SHADER));
                gSMAANeighborhoodBlendProgram[i].mShaderFiles.push_back(make_pair("deferred/SMAA.glsl", GL_FRAGMENT_SHADER));
                gSMAANeighborhoodBlendProgram[i].mShaderFiles.push_back(make_pair("deferred/SMAA.glsl", GL_VERTEX_SHADER));
                gSMAANeighborhoodBlendProgram[i].mShaderLevel = mShaderLevel[SHADER_DEFERRED];
                success = gSMAANeighborhoodBlendProgram[i].createShader();
                // llassert(success);
                if (!success)
                {
                    LL_WARNS() << "Failed to create shader '" << gSMAANeighborhoodBlendProgram[i].mName << "', disabling!" << LL_ENDL;
                    // continue as if this shader never happened
                    failed = true;
                    success = true;
                    break;
                }
            }
            ++i;
        }

        if (failed)
        {
            for (auto i = 0; i < 4; ++i)
            {
                gSMAAEdgeDetectProgram[i].unload();
                gSMAABlendWeightsProgram[i].unload();
                gSMAANeighborhoodBlendProgram[i].unload();
            }
        }
    }

    if (success && gGLManager.mGLVersion > 4.05f)
    {
        gCASProgram.mName = "Contrast Adaptive Sharpening Shader";
        gCASProgram.mFeatures.hasSrgb = true;
        gCASProgram.mShaderFiles.clear();
        gCASProgram.mShaderFiles.push_back(make_pair("deferred/postDeferredNoTCV.glsl", GL_VERTEX_SHADER));
        gCASProgram.mShaderFiles.push_back(make_pair("deferred/CASF.glsl", GL_FRAGMENT_SHADER));
        gCASProgram.mShaderFiles.push_back(make_pair("deferred/fsDebandF.glsl", GL_FRAGMENT_SHADER)); // <FS:Trish/> Debanding dither
        gCASProgram.mShaderLevel = mShaderLevel[SHADER_DEFERRED];
        success = gCASProgram.createShader();
        // llassert(success);
        if (!success)
        {
            LL_WARNS() << "Failed to create shader '" << gCASProgram.mName << "', disabling!" << LL_ENDL;
            // continue as if this shader never happened
            success = true;
        }
    }

    if (success && gGLManager.mGLVersion > 4.05f)
    {
        gCASLegacyGammaProgram.mName = "Contrast Adaptive Sharpening Legacy Gamma Shader";
        gCASLegacyGammaProgram.mFeatures.hasSrgb = true;
        gCASLegacyGammaProgram.mShaderFiles.clear();
        gCASLegacyGammaProgram.mShaderFiles.push_back(make_pair("deferred/postDeferredNoTCV.glsl", GL_VERTEX_SHADER));
        gCASLegacyGammaProgram.mShaderFiles.push_back(make_pair("deferred/CASF.glsl", GL_FRAGMENT_SHADER));
        gCASLegacyGammaProgram.mShaderFiles.push_back(make_pair("deferred/fsDebandF.glsl", GL_FRAGMENT_SHADER)); // <FS:Trish/> Debanding dither
        gCASLegacyGammaProgram.mShaderLevel = mShaderLevel[SHADER_DEFERRED];
        gCASLegacyGammaProgram.clearPermutations();
        gCASLegacyGammaProgram.addPermutation("GAMMA_CORRECT", "1");
        gCASLegacyGammaProgram.addPermutation("LEGACY_GAMMA", "1");
        success = gCASLegacyGammaProgram.createShader();
        // llassert(success);
        if (!success)
        {
            LL_WARNS() << "Failed to create shader '" << gCASProgram.mName << "', disabling!" << LL_ENDL;
            // continue as if this shader never happened
            success = true;
        }
    }

    if (success)
    {
        gDeferredPostProgram.mName = "Deferred Post Shader";
        gDeferredPostProgram.mFeatures.isDeferred = true;
        gDeferredPostProgram.mShaderFiles.clear();
        gDeferredPostProgram.mShaderFiles.push_back(make_pair("deferred/postDeferredNoTCV.glsl", GL_VERTEX_SHADER));
        gDeferredPostProgram.mShaderFiles.push_back(make_pair("deferred/postDeferredF.glsl", GL_FRAGMENT_SHADER));
        gDeferredPostProgram.mShaderLevel = mShaderLevel[SHADER_DEFERRED];
        success = gDeferredPostProgram.createShader();
        llassert(success);
    }

    if (success)
    {
        gDeferredCoFProgram.mName = "Deferred CoF Shader";
        gDeferredCoFProgram.mShaderFiles.clear();
        gDeferredCoFProgram.mFeatures.isDeferred = true;
        gDeferredCoFProgram.mShaderFiles.push_back(make_pair("deferred/postDeferredNoTCV.glsl", GL_VERTEX_SHADER));
        gDeferredCoFProgram.mShaderFiles.push_back(make_pair("deferred/cofF.glsl", GL_FRAGMENT_SHADER));
        gDeferredCoFProgram.mShaderLevel = mShaderLevel[SHADER_DEFERRED];
        success = gDeferredCoFProgram.createShader();
        llassert(success);
    }

    if (success)
    {
        gDeferredDoFCombineProgram.mName = "Deferred DoFCombine Shader";
        gDeferredDoFCombineProgram.mFeatures.isDeferred = true;
        gDeferredDoFCombineProgram.mShaderFiles.clear();
        gDeferredDoFCombineProgram.mShaderFiles.push_back(make_pair("deferred/postDeferredNoTCV.glsl", GL_VERTEX_SHADER));
        gDeferredDoFCombineProgram.mShaderFiles.push_back(make_pair("deferred/dofCombineF.glsl", GL_FRAGMENT_SHADER));
        gDeferredDoFCombineProgram.mShaderLevel = mShaderLevel[SHADER_DEFERRED];
        success = gDeferredDoFCombineProgram.createShader();
        llassert(success);
    }

    if (success)
    {
        gDeferredPostNoDoFProgram.mName = "Deferred Post NoDoF Shader";
        gDeferredPostNoDoFProgram.mFeatures.isDeferred = true;
        gDeferredPostNoDoFProgram.mShaderFiles.clear();
        gDeferredPostNoDoFProgram.mShaderFiles.push_back(make_pair("deferred/postDeferredNoTCV.glsl", GL_VERTEX_SHADER));
        gDeferredPostNoDoFProgram.mShaderFiles.push_back(make_pair("deferred/postDeferredNoDoFF.glsl", GL_FRAGMENT_SHADER));
        gDeferredPostNoDoFProgram.mShaderLevel = mShaderLevel[SHADER_DEFERRED];
        success = gDeferredPostNoDoFProgram.createShader();
        llassert(success);
    }

    if (success)
    {
        gDeferredPostNoDoFNoiseProgram.mName = "Deferred Post NoDoF Noise Shader";
        gDeferredPostNoDoFNoiseProgram.mFeatures.isDeferred = true;
        gDeferredPostNoDoFNoiseProgram.mShaderFiles.clear();
        gDeferredPostNoDoFNoiseProgram.mShaderFiles.push_back(make_pair("deferred/postDeferredNoTCV.glsl", GL_VERTEX_SHADER));
        gDeferredPostNoDoFNoiseProgram.mShaderFiles.push_back(make_pair("deferred/postDeferredNoDoFF.glsl", GL_FRAGMENT_SHADER));
        gDeferredPostNoDoFNoiseProgram.mShaderFiles.push_back(make_pair("deferred/fsDebandF.glsl", GL_FRAGMENT_SHADER)); // <FS:Trish/> Debanding dither

        gDeferredPostNoDoFNoiseProgram.clearPermutations();
        gDeferredPostNoDoFNoiseProgram.addPermutation("HAS_NOISE", "1");

        gDeferredPostNoDoFNoiseProgram.mShaderLevel = mShaderLevel[SHADER_DEFERRED];
        success = gDeferredPostNoDoFNoiseProgram.createShader();
        llassert(success);
    }

    if (success)
    {
        gEnvironmentMapProgram.mName = "Environment Map Program";
        gEnvironmentMapProgram.mShaderFiles.clear();
        gEnvironmentMapProgram.mFeatures.calculatesAtmospherics = true;
        gEnvironmentMapProgram.mFeatures.hasAtmospherics = true;
        gEnvironmentMapProgram.mFeatures.hasGamma = true;
        gEnvironmentMapProgram.mFeatures.hasSrgb = true;

        gEnvironmentMapProgram.clearPermutations();
        gEnvironmentMapProgram.addPermutation("HAS_HDRI", "1");
        add_common_permutations(&gEnvironmentMapProgram);
        gEnvironmentMapProgram.mShaderFiles.push_back(make_pair("deferred/skyV.glsl", GL_VERTEX_SHADER));
        gEnvironmentMapProgram.mShaderFiles.push_back(make_pair("deferred/skyF.glsl", GL_FRAGMENT_SHADER));
        gEnvironmentMapProgram.mShaderLevel = mShaderLevel[SHADER_DEFERRED];
        gEnvironmentMapProgram.mShaderGroup = LLGLSLShader::SG_SKY;

        success = gEnvironmentMapProgram.createShader();
        llassert(success);
    }

    if (success)
    {
        gDeferredWLSkyProgram.mName = "Deferred Windlight Sky Shader";
        gDeferredWLSkyProgram.mShaderFiles.clear();
        gDeferredWLSkyProgram.mFeatures.calculatesAtmospherics = true;
        gDeferredWLSkyProgram.mFeatures.hasAtmospherics = true;
        gDeferredWLSkyProgram.mFeatures.hasGamma = true;
        gDeferredWLSkyProgram.mFeatures.hasSrgb = true;

        gDeferredWLSkyProgram.mShaderFiles.push_back(make_pair("deferred/skyV.glsl", GL_VERTEX_SHADER));
        gDeferredWLSkyProgram.mShaderFiles.push_back(make_pair("deferred/skyF.glsl", GL_FRAGMENT_SHADER));
        gDeferredWLSkyProgram.mShaderLevel = mShaderLevel[SHADER_DEFERRED];
        gDeferredWLSkyProgram.mShaderGroup = LLGLSLShader::SG_SKY;

        add_common_permutations(&gDeferredWLSkyProgram);

        success = gDeferredWLSkyProgram.createShader();
        llassert(success);
    }

    if (success)
    {
        gDeferredWLCloudProgram.mName = "Deferred Windlight Cloud Program";
        gDeferredWLCloudProgram.mShaderFiles.clear();
        gDeferredWLCloudProgram.mFeatures.calculatesAtmospherics = true;
        gDeferredWLCloudProgram.mFeatures.hasAtmospherics = true;
        gDeferredWLCloudProgram.mFeatures.hasGamma = true;
        gDeferredWLCloudProgram.mFeatures.hasSrgb = true;

        gDeferredWLCloudProgram.mShaderFiles.push_back(make_pair("deferred/cloudsV.glsl", GL_VERTEX_SHADER));
        gDeferredWLCloudProgram.mShaderFiles.push_back(make_pair("deferred/cloudsF.glsl", GL_FRAGMENT_SHADER));
        gDeferredWLCloudProgram.mShaderLevel = mShaderLevel[SHADER_DEFERRED];
        gDeferredWLCloudProgram.mShaderGroup = LLGLSLShader::SG_SKY;
        gDeferredWLCloudProgram.addConstant( LLGLSLShader::SHADER_CONST_CLOUD_MOON_DEPTH ); // SL-14113

        add_common_permutations(&gDeferredWLCloudProgram);

        success = gDeferredWLCloudProgram.createShader();
        llassert(success);
    }

    if (success)
    {
        gDeferredWLSunProgram.mName = "Deferred Windlight Sun Program";
        gDeferredWLSunProgram.mFeatures.calculatesAtmospherics = true;
        gDeferredWLSunProgram.mFeatures.hasAtmospherics = true;
        gDeferredWLSunProgram.mFeatures.hasGamma = true;
        gDeferredWLSunProgram.mFeatures.hasAtmospherics = true;
        gDeferredWLSunProgram.mFeatures.hasSrgb = true;
        gDeferredWLSunProgram.mShaderFiles.clear();
        gDeferredWLSunProgram.mShaderFiles.push_back(make_pair("deferred/sunDiscV.glsl", GL_VERTEX_SHADER));
        gDeferredWLSunProgram.mShaderFiles.push_back(make_pair("deferred/sunDiscF.glsl", GL_FRAGMENT_SHADER));
        gDeferredWLSunProgram.mShaderLevel = mShaderLevel[SHADER_DEFERRED];
        gDeferredWLSunProgram.mShaderGroup = LLGLSLShader::SG_SKY;

        add_common_permutations(&gDeferredWLSunProgram);

        success = gDeferredWLSunProgram.createShader();
        llassert(success);
    }

    if (success)
    {
        gDeferredWLMoonProgram.mName = "Deferred Windlight Moon Program";
        gDeferredWLMoonProgram.mFeatures.calculatesAtmospherics = true;
        gDeferredWLMoonProgram.mFeatures.hasAtmospherics = true;
        gDeferredWLMoonProgram.mFeatures.hasGamma = true;
        gDeferredWLMoonProgram.mFeatures.hasAtmospherics = true;
        gDeferredWLMoonProgram.mFeatures.hasSrgb = true;

        gDeferredWLMoonProgram.mShaderFiles.clear();
        gDeferredWLMoonProgram.mShaderFiles.push_back(make_pair("deferred/moonV.glsl", GL_VERTEX_SHADER));
        gDeferredWLMoonProgram.mShaderFiles.push_back(make_pair("deferred/moonF.glsl", GL_FRAGMENT_SHADER));
        gDeferredWLMoonProgram.mShaderLevel = mShaderLevel[SHADER_DEFERRED];
        gDeferredWLMoonProgram.mShaderGroup = LLGLSLShader::SG_SKY;
        gDeferredWLMoonProgram.addConstant( LLGLSLShader::SHADER_CONST_CLOUD_MOON_DEPTH ); // SL-14113

        add_common_permutations(&gDeferredWLMoonProgram);

        success = gDeferredWLMoonProgram.createShader();
        llassert(success);
    }

    if (success)
    {
        gDeferredStarProgram.mName = "Deferred Star Program";
        gDeferredStarProgram.mShaderFiles.clear();
        gDeferredStarProgram.mShaderFiles.push_back(make_pair("deferred/starsV.glsl", GL_VERTEX_SHADER));
        gDeferredStarProgram.mShaderFiles.push_back(make_pair("deferred/starsF.glsl", GL_FRAGMENT_SHADER));
        gDeferredStarProgram.mShaderLevel = mShaderLevel[SHADER_DEFERRED];
        gDeferredStarProgram.mShaderGroup = LLGLSLShader::SG_SKY;
        gDeferredStarProgram.addConstant( LLGLSLShader::SHADER_CONST_STAR_DEPTH ); // SL-14113

        add_common_permutations(&gDeferredStarProgram);

        success = gDeferredStarProgram.createShader();
        llassert(success);
    }

    if (success)
    {
        gNormalMapGenProgram.mName = "Normal Map Generation Program";
        gNormalMapGenProgram.mShaderFiles.clear();
        gNormalMapGenProgram.mShaderFiles.push_back(make_pair("deferred/normgenV.glsl", GL_VERTEX_SHADER));
        gNormalMapGenProgram.mShaderFiles.push_back(make_pair("deferred/normgenF.glsl", GL_FRAGMENT_SHADER));
        gNormalMapGenProgram.mShaderLevel = mShaderLevel[SHADER_DEFERRED];
        gNormalMapGenProgram.mShaderGroup = LLGLSLShader::SG_SKY;
        success = gNormalMapGenProgram.createShader();
    }

    if (success)
    {
        gDeferredGenBrdfLutProgram.mName = "Brdf Gen Shader";
        gDeferredGenBrdfLutProgram.mShaderFiles.clear();
        gDeferredGenBrdfLutProgram.mShaderFiles.push_back(make_pair("deferred/genbrdflutV.glsl", GL_VERTEX_SHADER));
        gDeferredGenBrdfLutProgram.mShaderFiles.push_back(make_pair("deferred/genbrdflutF.glsl", GL_FRAGMENT_SHADER));
        gDeferredGenBrdfLutProgram.mShaderLevel = mShaderLevel[SHADER_DEFERRED];
        success = gDeferredGenBrdfLutProgram.createShader();
    }

    // <FS:Trish> Never bound anywhere (screen-space reflections are traced in the lighting passes),
    // and its maths is stale. Not compiled, which shortens every shader reload.
    //if (success) {
    //    gPostScreenSpaceReflectionProgram.mName = "Screen Space Reflection Post";
    //    gPostScreenSpaceReflectionProgram.mShaderFiles.clear();
    //    gPostScreenSpaceReflectionProgram.mShaderFiles.push_back(make_pair("deferred/screenSpaceReflPostV.glsl", GL_VERTEX_SHADER));
    //    gPostScreenSpaceReflectionProgram.mShaderFiles.push_back(make_pair("deferred/screenSpaceReflPostF.glsl", GL_FRAGMENT_SHADER));
    //    gPostScreenSpaceReflectionProgram.mFeatures.hasScreenSpaceReflections = true;
    //    gPostScreenSpaceReflectionProgram.mFeatures.isDeferred                = true;
    //    gPostScreenSpaceReflectionProgram.mShaderLevel = 3;
    //    success = gPostScreenSpaceReflectionProgram.createShader();
    //}
    // </FS:Trish>

    // <FS:Trish> GCP: the screen-space reflection programs. Built only with screen-space reflections
    // on, which rebuilds the shaders when it changes. Not fatal: if one fails, the pipeline skips
    // the passes that need it and the reflection probes show alone.
    gScreenSpaceReflTraceProgram.unload();
    gSSRAlphaProgram.unload();
    gSkinnedSSRAlphaProgram.unload();
    gSSRWaterProgram.unload();
    gHiZReduceProgram.unload();
    if (success && gSavedSettings.getBOOL("RenderScreenSpaceReflections"))
    {
        bool ssr_ok = true;
        {
            gScreenSpaceReflTraceProgram.mName = "Screen Space Reflection Trace";
            gScreenSpaceReflTraceProgram.mShaderFiles.clear();
            gScreenSpaceReflTraceProgram.mShaderFiles.push_back(make_pair("deferred/screenSpaceReflPostV.glsl", GL_VERTEX_SHADER));
            gScreenSpaceReflTraceProgram.mShaderFiles.push_back(make_pair("deferred/screenSpaceReflTraceF.glsl", GL_FRAGMENT_SHADER));
            gScreenSpaceReflTraceProgram.mFeatures.hasScreenSpaceReflections = true;
            gScreenSpaceReflTraceProgram.mFeatures.isDeferred                = true;
            gScreenSpaceReflTraceProgram.mFeatures.hasFullGBuffer            = true;
            gScreenSpaceReflTraceProgram.mShaderLevel = 3;
            ssr_ok = gScreenSpaceReflTraceProgram.createShader();
        }

        if (ssr_ok)
        {
            gSSRAlphaProgram.mName = "SSR Alpha";
            gSSRAlphaProgram.mShaderFiles.clear();
            gSSRAlphaProgram.mShaderFiles.push_back(make_pair("deferred/screenSpaceReflAlphaV.glsl", GL_VERTEX_SHADER));
            gSSRAlphaProgram.mShaderFiles.push_back(make_pair("deferred/screenSpaceReflAlphaF.glsl", GL_FRAGMENT_SHADER));
            gSSRAlphaProgram.mFeatures.hasScreenSpaceReflections = true;
            gSSRAlphaProgram.mFeatures.isDeferred                = true;
            gSSRAlphaProgram.mShaderLevel = 3;
            ssr_ok = gSSRAlphaProgram.createShader();
        }

        if (ssr_ok)
        {
            ssr_ok = make_rigged_variant(gSSRAlphaProgram, gSkinnedSSRAlphaProgram);
        }

        if (ssr_ok)
        {
            gSSRWaterProgram.mName = "SSR Water";
            gSSRWaterProgram.mShaderFiles.clear();
            gSSRWaterProgram.mShaderFiles.push_back(make_pair("environment/waterV.glsl", GL_VERTEX_SHADER));
            gSSRWaterProgram.mShaderFiles.push_back(make_pair("deferred/screenSpaceReflWaterF.glsl", GL_FRAGMENT_SHADER));
            gSSRWaterProgram.mShaderFiles.push_back(make_pair("deferred/idWeatherUtil.glsl", GL_FRAGMENT_SHADER)); // <ID:Weather/>
            gSSRWaterProgram.mFeatures.calculatesAtmospherics  = true;
            gSSRWaterProgram.mFeatures.hasAtmospherics         = true;
            gSSRWaterProgram.mFeatures.hasScreenSpaceReflections = true;
            gSSRWaterProgram.mFeatures.isDeferred              = true;
            gSSRWaterProgram.mShaderLevel = 3;
            gSSRWaterProgram.mShaderGroup = LLGLSLShader::SG_WATER;
            ssr_ok = gSSRWaterProgram.createShader();
        }

        if (ssr_ok)
        {
            gHiZReduceProgram.mName = "Hi-Z Reduce Shader";
            gHiZReduceProgram.mShaderFiles.clear();
            gHiZReduceProgram.mShaderFiles.push_back(make_pair("interface/copyV.glsl", GL_VERTEX_SHADER));
            gHiZReduceProgram.mShaderFiles.push_back(make_pair("deferred/hiZReduceF.glsl", GL_FRAGMENT_SHADER));
            gHiZReduceProgram.mShaderLevel = mShaderLevel[SHADER_INTERFACE];
            ssr_ok = gHiZReduceProgram.createShader();
        }

        if (!ssr_ok)
        {
            LL_WARNS("ShaderLoading") << "Screen-space reflection programs failed to build; screen-space reflections are off" << LL_ENDL;
            gScreenSpaceReflTraceProgram.unload();
            gSSRAlphaProgram.unload();
            gSkinnedSSRAlphaProgram.unload();
            gSSRWaterProgram.unload();
            gHiZReduceProgram.unload();
        }
    }
    // </FS:Trish>

    // <FS:Trish> Optional programs, built on first use
    if (success)
    {
        FSShadowDepthFit::loadShaders(); // built on first use
        FSScreenSpaceShadows::loadShaders(); // built on first use (FSRenderScreenSpaceShadows)
        FSTiledSoften::loadShaders(); // built on first use from the soften program (FSPerfTiledSoftenLight)
        FSProbeBlend::loadShaders(); // built on first use (FSRenderProbeRefreshBlend)
        FSProbeRelight::loadShaders(); // built on first use (FSPerfProbeRelight)
        FSRenderLifecycle::shadersLoaded(); // registered modules: built on first use
    }
    // </FS:Trish>

    if (success) {
        gDeferredBufferVisualProgram.mName = "Deferred Buffer Visualization Shader";
        gDeferredBufferVisualProgram.mShaderFiles.clear();
        gDeferredBufferVisualProgram.mShaderFiles.push_back(make_pair("deferred/postDeferredNoTCV.glsl", GL_VERTEX_SHADER));
        gDeferredBufferVisualProgram.mShaderFiles.push_back(make_pair("deferred/postDeferredVisualizeBuffers.glsl", GL_FRAGMENT_SHADER));
        gDeferredBufferVisualProgram.mShaderLevel = mShaderLevel[SHADER_DEFERRED];

        add_common_permutations(&gDeferredBufferVisualProgram);

        success = gDeferredBufferVisualProgram.createShader();
    }
    // [RLVa:KB] - @setsphere
    if(success)
    {
        gRlvSphereProgram.mName = "RLVa Sphere Post Processing Shader";
        gRlvSphereProgram.mFeatures.isDeferred = true;
        gRlvSphereProgram.mShaderFiles.clear();
        gRlvSphereProgram.mShaderFiles.push_back(make_pair("deferred/rlvV.glsl", GL_VERTEX_SHADER));
        gRlvSphereProgram.mShaderFiles.push_back(make_pair("deferred/rlvF.glsl", GL_FRAGMENT_SHADER));
        gRlvSphereProgram.mShaderLevel = mShaderLevel[SHADER_DEFERRED];
        success = gRlvSphereProgram.createShader();
    }
    // [/RLV:KB]
    return success;
}

bool LLViewerShaderMgr::loadShadersObject()
{
    LL_PROFILE_ZONE_SCOPED;
    bool success = true;

    if (success)
    {
        gObjectBumpProgram.mName = "Bump Shader";
        gObjectBumpProgram.mShaderFiles.clear();
        gObjectBumpProgram.mShaderFiles.push_back(make_pair("objects/bumpV.glsl", GL_VERTEX_SHADER));
        gObjectBumpProgram.mShaderFiles.push_back(make_pair("objects/bumpF.glsl", GL_FRAGMENT_SHADER));
        gObjectBumpProgram.mShaderLevel = mShaderLevel[SHADER_OBJECT];
        success = make_rigged_variant(gObjectBumpProgram, gSkinnedObjectBumpProgram);
        success = success && gObjectBumpProgram.createShader();
        if (success)
        { //lldrawpoolbump assumes "texture0" has channel 0 and "texture1" has channel 1
            LLGLSLShader* shader[] = { &gObjectBumpProgram, &gSkinnedObjectBumpProgram };
            for (int i = 0; i < 2; ++i)
            {
                shader[i]->bind();
                shader[i]->uniform1i(sTexture0, 0);
                shader[i]->uniform1i(sTexture1, 1);
                shader[i]->unbind();
            }
        }
    }

    if (success)
    {
        gObjectAlphaMaskNoColorProgram.mName = "No color alpha mask Shader";
        gObjectAlphaMaskNoColorProgram.mFeatures.calculatesLighting = true;
        gObjectAlphaMaskNoColorProgram.mFeatures.calculatesAtmospherics = true;
        gObjectAlphaMaskNoColorProgram.mFeatures.hasGamma = true;
        gObjectAlphaMaskNoColorProgram.mFeatures.hasAtmospherics = true;
        gObjectAlphaMaskNoColorProgram.mFeatures.hasLighting = true;
        gObjectAlphaMaskNoColorProgram.mFeatures.hasAlphaMask = true;
        gObjectAlphaMaskNoColorProgram.mShaderFiles.clear();
        gObjectAlphaMaskNoColorProgram.mShaderFiles.push_back(make_pair("objects/simpleNoColorV.glsl", GL_VERTEX_SHADER));
        gObjectAlphaMaskNoColorProgram.mShaderFiles.push_back(make_pair("objects/simpleF.glsl", GL_FRAGMENT_SHADER));
        gObjectAlphaMaskNoColorProgram.mShaderLevel = mShaderLevel[SHADER_OBJECT];
        success = gObjectAlphaMaskNoColorProgram.createShader();
    }

    if (success)
    {
        gImpostorProgram.mName = "Impostor Shader";
        gImpostorProgram.mFeatures.hasSrgb = true;
        gImpostorProgram.mShaderFiles.clear();
        gImpostorProgram.mShaderFiles.push_back(make_pair("objects/impostorV.glsl", GL_VERTEX_SHADER));
        gImpostorProgram.mShaderFiles.push_back(make_pair("objects/impostorF.glsl", GL_FRAGMENT_SHADER));
        gImpostorProgram.mShaderLevel = mShaderLevel[SHADER_OBJECT];
        success = gImpostorProgram.createShader();
    }

    if (success)
    {
        gObjectPreviewProgram.mName = "Object Preview Shader";
        gObjectPreviewProgram.mShaderFiles.clear();
        gObjectPreviewProgram.mShaderFiles.push_back(make_pair("objects/previewV.glsl", GL_VERTEX_SHADER));
        gObjectPreviewProgram.mShaderFiles.push_back(make_pair("objects/previewF.glsl", GL_FRAGMENT_SHADER));
        gObjectPreviewProgram.mShaderLevel = mShaderLevel[SHADER_OBJECT];
        success = make_rigged_variant(gObjectPreviewProgram, gSkinnedObjectPreviewProgram);
        success = gObjectPreviewProgram.createShader();
        gObjectPreviewProgram.mFeatures.hasLighting = true;
        gSkinnedObjectPreviewProgram.mFeatures.hasLighting = true;
    }

    if (success)
    {
        gPhysicsPreviewProgram.mName = "Preview Physics Shader";
        gPhysicsPreviewProgram.mFeatures.calculatesLighting = false;
        gPhysicsPreviewProgram.mFeatures.calculatesAtmospherics = false;
        gPhysicsPreviewProgram.mFeatures.hasGamma = false;
        gPhysicsPreviewProgram.mFeatures.hasAtmospherics = false;
        gPhysicsPreviewProgram.mFeatures.hasLighting = false;
        gPhysicsPreviewProgram.mShaderFiles.clear();
        gPhysicsPreviewProgram.mShaderFiles.push_back(make_pair("objects/previewPhysicsV.glsl", GL_VERTEX_SHADER));
        gPhysicsPreviewProgram.mShaderFiles.push_back(make_pair("objects/previewPhysicsF.glsl", GL_FRAGMENT_SHADER));
        gPhysicsPreviewProgram.mShaderLevel = mShaderLevel[SHADER_OBJECT];
        success = gPhysicsPreviewProgram.createShader();
        gPhysicsPreviewProgram.mFeatures.hasLighting = false;
    }

    if (!success)
    {
        mShaderLevel[SHADER_OBJECT] = 0;
        return false;
    }

    return true;
}

bool LLViewerShaderMgr::loadShadersAvatar()
{
    LL_PROFILE_ZONE_SCOPED;
#if 1 // DEPRECATED -- forward rendering is deprecated
    bool success = true;
    if (success)
    {
        gAvatarProgram.mName = "Avatar Shader";
        gAvatarProgram.mFeatures.hasSkinning = true;
        gAvatarProgram.mFeatures.calculatesAtmospherics = true;
        gAvatarProgram.mFeatures.calculatesLighting = true;
        gAvatarProgram.mFeatures.hasGamma = true;
        gAvatarProgram.mFeatures.hasAtmospherics = true;
        gAvatarProgram.mFeatures.hasLighting = true;
        gAvatarProgram.mFeatures.hasAlphaMask = true;
        gAvatarProgram.mShaderFiles.clear();
        gAvatarProgram.mShaderFiles.push_back(make_pair("avatar/avatarV.glsl", GL_VERTEX_SHADER));
        gAvatarProgram.mShaderFiles.push_back(make_pair("avatar/avatarF.glsl", GL_FRAGMENT_SHADER));
        gAvatarProgram.mShaderLevel = mShaderLevel[SHADER_AVATAR];
        success = gAvatarProgram.createShader();

        /// Keep track of avatar levels
        if (gAvatarProgram.mShaderLevel != mShaderLevel[SHADER_AVATAR])
        {
            mMaxAvatarShaderLevel = mShaderLevel[SHADER_AVATAR] = gAvatarProgram.mShaderLevel;
        }
    }

    if( !success )
    {
        // This isn't supposed to fail, otherwise defferred shaders would have failed.
        // Is only used for avatar previews (like LLVisualParamHint)
        mShaderLevel[SHADER_AVATAR] = 0;
        mMaxAvatarShaderLevel = 0;
        LL_WARNS() << "Failed to create avatar shader!" << LL_ENDL;
        return false;
    }
#endif
    return true;
}

bool LLViewerShaderMgr::loadShadersInterface()
{
    LL_PROFILE_ZONE_SCOPED;
    bool success = true;

    if (success)
    {
        gHighlightProgram.mName = "Highlight Shader";
        gHighlightProgram.mShaderFiles.clear();
        gHighlightProgram.mShaderFiles.push_back(make_pair("interface/highlightV.glsl", GL_VERTEX_SHADER));
        gHighlightProgram.mShaderFiles.push_back(make_pair("interface/highlightF.glsl", GL_FRAGMENT_SHADER));
        gHighlightProgram.mShaderLevel = mShaderLevel[SHADER_INTERFACE];
        success = make_rigged_variant(gHighlightProgram, gSkinnedHighlightProgram);
        success = success && gHighlightProgram.createShader();
    }

    if (success)
    {
        gHighlightNormalProgram.mName = "Highlight Normals Shader";
        gHighlightNormalProgram.mShaderFiles.clear();
        gHighlightNormalProgram.mShaderFiles.push_back(make_pair("interface/highlightNormV.glsl", GL_VERTEX_SHADER));
        gHighlightNormalProgram.mShaderFiles.push_back(make_pair("interface/highlightF.glsl", GL_FRAGMENT_SHADER));
        gHighlightNormalProgram.mShaderLevel = mShaderLevel[SHADER_INTERFACE];
        success = gHighlightNormalProgram.createShader();
    }

    if (success)
    {
        gHighlightSpecularProgram.mName = "Highlight Spec Shader";
        gHighlightSpecularProgram.mShaderFiles.clear();
        gHighlightSpecularProgram.mShaderFiles.push_back(make_pair("interface/highlightSpecV.glsl", GL_VERTEX_SHADER));
        gHighlightSpecularProgram.mShaderFiles.push_back(make_pair("interface/highlightF.glsl", GL_FRAGMENT_SHADER));
        gHighlightSpecularProgram.mShaderLevel = mShaderLevel[SHADER_INTERFACE];
        success = gHighlightSpecularProgram.createShader();
    }

    if (success)
    {
        gUIProgram.mName = "UI Shader";
        gUIProgram.mShaderFiles.clear();
        gUIProgram.mShaderFiles.push_back(make_pair("interface/uiV.glsl", GL_VERTEX_SHADER));
        gUIProgram.mShaderFiles.push_back(make_pair("interface/uiF.glsl", GL_FRAGMENT_SHADER));
        gUIProgram.mShaderLevel = mShaderLevel[SHADER_INTERFACE];
        success = gUIProgram.createShader();
    }

    if (success)
    {
        gPathfindingProgram.mName = "Pathfinding Shader";
        gPathfindingProgram.mShaderFiles.clear();
        gPathfindingProgram.mShaderFiles.push_back(make_pair("interface/pathfindingV.glsl", GL_VERTEX_SHADER));
        gPathfindingProgram.mShaderFiles.push_back(make_pair("interface/pathfindingF.glsl", GL_FRAGMENT_SHADER));
        gPathfindingProgram.mShaderLevel = mShaderLevel[SHADER_INTERFACE];
        success = gPathfindingProgram.createShader();
    }

    if (success)
    {
        gPathfindingNoNormalsProgram.mName = "PathfindingNoNormals Shader";
        gPathfindingNoNormalsProgram.mShaderFiles.clear();
        gPathfindingNoNormalsProgram.mShaderFiles.push_back(make_pair("interface/pathfindingNoNormalV.glsl", GL_VERTEX_SHADER));
        gPathfindingNoNormalsProgram.mShaderFiles.push_back(make_pair("interface/pathfindingF.glsl", GL_FRAGMENT_SHADER));
        gPathfindingNoNormalsProgram.mShaderLevel = mShaderLevel[SHADER_INTERFACE];
        success = gPathfindingNoNormalsProgram.createShader();
    }

    if (success)
    {
        gGlowCombineProgram.mName = "Glow Combine Shader";
        gGlowCombineProgram.mShaderFiles.clear();
        gGlowCombineProgram.mShaderFiles.push_back(make_pair("interface/glowcombineV.glsl", GL_VERTEX_SHADER));
        gGlowCombineProgram.mShaderFiles.push_back(make_pair("interface/glowcombineF.glsl", GL_FRAGMENT_SHADER));
        gGlowCombineProgram.mShaderLevel = mShaderLevel[SHADER_INTERFACE];
        success = gGlowCombineProgram.createShader();
        if (success)
        {
            gGlowCombineProgram.bind();
            gGlowCombineProgram.uniform1i(sGlowMap, 0);
            gGlowCombineProgram.uniform1i(sScreenMap, 1);
            gGlowCombineProgram.unbind();
        }
    }

    if (success)
    {
        gGlowCombineFXAAProgram.mName = "Glow CombineFXAA Shader";
        gGlowCombineFXAAProgram.mShaderFiles.clear();
        gGlowCombineFXAAProgram.mShaderFiles.push_back(make_pair("interface/glowcombineFXAAV.glsl", GL_VERTEX_SHADER));
        gGlowCombineFXAAProgram.mShaderFiles.push_back(make_pair("interface/glowcombineFXAAF.glsl", GL_FRAGMENT_SHADER));
        gGlowCombineFXAAProgram.mShaderLevel = mShaderLevel[SHADER_INTERFACE];
        success = gGlowCombineFXAAProgram.createShader();
        if (success)
        {
            gGlowCombineFXAAProgram.bind();
            gGlowCombineFXAAProgram.uniform1i(sGlowMap, 0);
            gGlowCombineFXAAProgram.uniform1i(sScreenMap, 1);
            gGlowCombineFXAAProgram.unbind();
        }
    }

#ifdef LL_WINDOWS
    if (success)
    {
        gTwoTextureCompareProgram.mName = "Two Texture Compare Shader";
        gTwoTextureCompareProgram.mShaderFiles.clear();
        gTwoTextureCompareProgram.mShaderFiles.push_back(make_pair("interface/twotexturecompareV.glsl", GL_VERTEX_SHADER));
        gTwoTextureCompareProgram.mShaderFiles.push_back(make_pair("interface/twotexturecompareF.glsl", GL_FRAGMENT_SHADER));
        gTwoTextureCompareProgram.mShaderLevel = mShaderLevel[SHADER_INTERFACE];
        success = gTwoTextureCompareProgram.createShader();
        if (success)
        {
            gTwoTextureCompareProgram.bind();
            gTwoTextureCompareProgram.uniform1i(sTex0, 0);
            gTwoTextureCompareProgram.uniform1i(sTex1, 1);
            gTwoTextureCompareProgram.uniform1i(sDitherTex, 2);
        }
    }

    if (success)
    {
        gOneTextureFilterProgram.mName = "One Texture Filter Shader";
        gOneTextureFilterProgram.mShaderFiles.clear();
        gOneTextureFilterProgram.mShaderFiles.push_back(make_pair("interface/onetexturefilterV.glsl", GL_VERTEX_SHADER));
        gOneTextureFilterProgram.mShaderFiles.push_back(make_pair("interface/onetexturefilterF.glsl", GL_FRAGMENT_SHADER));
        gOneTextureFilterProgram.mShaderLevel = mShaderLevel[SHADER_INTERFACE];
        success = gOneTextureFilterProgram.createShader();
        if (success)
        {
            gOneTextureFilterProgram.bind();
            gOneTextureFilterProgram.uniform1i(sTex0, 0);
        }
    }
#endif

    if (success)
    {
        gSolidColorProgram.mName = "Solid Color Shader";
        gSolidColorProgram.mShaderFiles.clear();
        gSolidColorProgram.mShaderFiles.push_back(make_pair("interface/solidcolorV.glsl", GL_VERTEX_SHADER));
        gSolidColorProgram.mShaderFiles.push_back(make_pair("interface/solidcolorF.glsl", GL_FRAGMENT_SHADER));
        gSolidColorProgram.mShaderLevel = mShaderLevel[SHADER_INTERFACE];
        success = gSolidColorProgram.createShader();
        if (success)
        {
            gSolidColorProgram.bind();
            gSolidColorProgram.uniform1i(sTex0, 0);
            gSolidColorProgram.unbind();
        }
    }

    if (success)
    {
        gOcclusionProgram.mName = "Occlusion Shader";
        gOcclusionProgram.mShaderFiles.clear();
        gOcclusionProgram.mShaderFiles.push_back(make_pair("interface/occlusionV.glsl", GL_VERTEX_SHADER));
        gOcclusionProgram.mShaderFiles.push_back(make_pair("interface/occlusionF.glsl", GL_FRAGMENT_SHADER));
        gOcclusionProgram.mShaderLevel = mShaderLevel[SHADER_INTERFACE];
        gOcclusionProgram.mRiggedVariant = &gSkinnedOcclusionProgram;
        success = gOcclusionProgram.createShader();
    }

    if (success)
    {
        gSkinnedOcclusionProgram.mName = "Skinned Occlusion Shader";
        gSkinnedOcclusionProgram.mFeatures.hasObjectSkinning = true;
        gSkinnedOcclusionProgram.mShaderFiles.clear();
        gSkinnedOcclusionProgram.mShaderFiles.push_back(make_pair("interface/occlusionSkinnedV.glsl", GL_VERTEX_SHADER));
        gSkinnedOcclusionProgram.mShaderFiles.push_back(make_pair("interface/occlusionF.glsl", GL_FRAGMENT_SHADER));
        gSkinnedOcclusionProgram.mShaderLevel = mShaderLevel[SHADER_INTERFACE];
        success = gSkinnedOcclusionProgram.createShader();
    }

    if (success)
    {
        gOcclusionCubeProgram.mName = "Occlusion Cube Shader";
        gOcclusionCubeProgram.mShaderFiles.clear();
        gOcclusionCubeProgram.mShaderFiles.push_back(make_pair("interface/occlusionCubeV.glsl", GL_VERTEX_SHADER));
        gOcclusionCubeProgram.mShaderFiles.push_back(make_pair("interface/occlusionF.glsl", GL_FRAGMENT_SHADER));
        gOcclusionCubeProgram.mShaderLevel = mShaderLevel[SHADER_INTERFACE];
        success = gOcclusionCubeProgram.createShader();
    }

    if (success)
    {
        gDebugProgram.mName = "Debug Shader";
        gDebugProgram.mShaderFiles.clear();
        gDebugProgram.mShaderFiles.push_back(make_pair("interface/debugV.glsl", GL_VERTEX_SHADER));
        gDebugProgram.mShaderFiles.push_back(make_pair("interface/debugF.glsl", GL_FRAGMENT_SHADER));
        gDebugProgram.mRiggedVariant = &gSkinnedDebugProgram;
        gDebugProgram.mShaderLevel = mShaderLevel[SHADER_INTERFACE];
        success = make_rigged_variant(gDebugProgram, gSkinnedDebugProgram);
        success = success && gDebugProgram.createShader();
    }

    if (success)
    {
        for (S32 variant = 0; variant < NORMAL_DEBUG_SHADER_COUNT; ++variant)
        {
            LLGLSLShader& shader = gNormalDebugProgram[variant];
            LLGLSLShader& skinned_shader = gSkinnedNormalDebugProgram[variant];
            shader.mName = "Normal Debug Shader";
            shader.mShaderFiles.clear();
            shader.mShaderFiles.push_back(make_pair("interface/normaldebugV.glsl", GL_VERTEX_SHADER));
            // *NOTE: Geometry shaders have a reputation for being slow.
            // Consider using compute shaders instead, which have a reputation
            // for being fast. This geometry shader in particular seems to run
            // fine on my machine, but I won't vouch for this in
            // performance-critical areas.  -Cosmic,2023-09-28
            shader.mShaderFiles.push_back(make_pair("interface/normaldebugG.glsl", GL_GEOMETRY_SHADER));
            shader.mShaderFiles.push_back(make_pair("interface/normaldebugF.glsl", GL_FRAGMENT_SHADER));
            shader.mRiggedVariant = &skinned_shader;
            shader.mShaderLevel = mShaderLevel[SHADER_INTERFACE];
            if (variant == NORMAL_DEBUG_SHADER_WITH_TANGENTS)
            {
                shader.addPermutation("HAS_ATTRIBUTE_TANGENT", "1");
            }
            success = make_rigged_variant(shader, skinned_shader);
            success = success && shader.createShader();
        }
    }

    if (success)
    {
        gClipProgram.mName = "Clip Shader";
        gClipProgram.mShaderFiles.clear();
        gClipProgram.mShaderFiles.push_back(make_pair("interface/clipV.glsl", GL_VERTEX_SHADER));
        gClipProgram.mShaderFiles.push_back(make_pair("interface/clipF.glsl", GL_FRAGMENT_SHADER));
        gClipProgram.mShaderLevel = mShaderLevel[SHADER_INTERFACE];
        success = gClipProgram.createShader();
    }

    if (success)
    {
        gBenchmarkProgram.mName = "Benchmark Shader";
        gBenchmarkProgram.mShaderFiles.clear();
        gBenchmarkProgram.mShaderFiles.push_back(make_pair("interface/benchmarkV.glsl", GL_VERTEX_SHADER));
        gBenchmarkProgram.mShaderFiles.push_back(make_pair("interface/benchmarkF.glsl", GL_FRAGMENT_SHADER));
        gBenchmarkProgram.mShaderLevel = mShaderLevel[SHADER_INTERFACE];
        success = gBenchmarkProgram.createShader();
    }

    if (success)
    {
        gReflectionProbeDisplayProgram.mName = "Reflection Probe Display Shader";
        gReflectionProbeDisplayProgram.mFeatures.hasReflectionProbes = true;
        gReflectionProbeDisplayProgram.mFeatures.hasSrgb = true;
        gReflectionProbeDisplayProgram.mFeatures.calculatesAtmospherics = true;
        gReflectionProbeDisplayProgram.mFeatures.hasAtmospherics = true;
        gReflectionProbeDisplayProgram.mFeatures.hasGamma = true;
        gReflectionProbeDisplayProgram.mFeatures.isDeferred = true;
        gReflectionProbeDisplayProgram.mShaderFiles.clear();
        gReflectionProbeDisplayProgram.mShaderFiles.push_back(make_pair("interface/reflectionprobeV.glsl", GL_VERTEX_SHADER));
        gReflectionProbeDisplayProgram.mShaderFiles.push_back(make_pair("interface/reflectionprobeF.glsl", GL_FRAGMENT_SHADER));
        gReflectionProbeDisplayProgram.mShaderLevel = mShaderLevel[SHADER_INTERFACE];
        success = gReflectionProbeDisplayProgram.createShader();
    }

    if (success)
    {
        gCopyProgram.mName = "Copy Shader";
        gCopyProgram.mShaderFiles.clear();
        gCopyProgram.mShaderFiles.push_back(make_pair("interface/copyV.glsl", GL_VERTEX_SHADER));
        gCopyProgram.mShaderFiles.push_back(make_pair("interface/copyF.glsl", GL_FRAGMENT_SHADER));
        gCopyProgram.mShaderLevel = mShaderLevel[SHADER_INTERFACE];
        success = gCopyProgram.createShader();
    }

    // <FS:Trish>
    // if (success)
    // {
    //     gCopyDepthProgram.mName = "Copy Depth Shader";
    //     gCopyDepthProgram.mShaderFiles.clear();
    //     gCopyDepthProgram.mShaderFiles.push_back(make_pair("interface/copyV.glsl", GL_VERTEX_SHADER));
    //     gCopyDepthProgram.mShaderFiles.push_back(make_pair("interface/copyF.glsl", GL_FRAGMENT_SHADER));
    //     gCopyDepthProgram.clearPermutations();
    //     gCopyDepthProgram.addPermutation("COPY_DEPTH", "1");
    //     gCopyDepthProgram.mShaderLevel = mShaderLevel[SHADER_INTERFACE];
    //     success = gCopyDepthProgram.createShader();
    // }
    // </FS:Trish>
    if (success)
    {
        gDrawColorProgram.mName = "Draw Color Shader";
        gDrawColorProgram.mShaderFiles.clear();
        gDrawColorProgram.mShaderFiles.push_back(make_pair("objects/simpleNoAtmosV.glsl", GL_VERTEX_SHADER));
        gDrawColorProgram.mShaderFiles.push_back(make_pair("objects/simpleColorF.glsl", GL_FRAGMENT_SHADER));
        gDrawColorProgram.clearPermutations();
        gDrawColorProgram.mShaderLevel = mShaderLevel[SHADER_OBJECT];
        success = gDrawColorProgram.createShader();
    }

    if (gSavedSettings.getBOOL("LocalTerrainPaintEnabled"))
    {
        if (success)
        {
            LLGLSLShader* shader = &gPBRTerrainBakeProgram;
            U32 bit_depth = gSavedSettings.getU32("TerrainPaintBitDepth");
            // LLTerrainPaintMap currently uses an RGB8 texture internally
            bit_depth = llclamp(bit_depth, 1, 8);
            shader->mName = llformat("Terrain Bake Shader RGB%o", bit_depth);
            shader->mFeatures.isPBRTerrain = true;

            shader->mShaderFiles.clear();
            shader->mShaderFiles.push_back(make_pair("interface/pbrTerrainBakeV.glsl", GL_VERTEX_SHADER));
            shader->mShaderFiles.push_back(make_pair("interface/pbrTerrainBakeF.glsl", GL_FRAGMENT_SHADER));
            shader->mShaderLevel = mShaderLevel[SHADER_INTERFACE];
            const U32 value_range = (1 << bit_depth) - 1;
            shader->addPermutation("TERRAIN_PAINT_PRECISION", llformat("%d", value_range));
            add_terrain_anti_tiling(shader); // <FS:Trish/>
            success = success && shader->createShader();
            //llassert(success);
            if (!success)
            {
                LL_WARNS() << "Failed to create shader '" << shader->mName << "', disabling!" << LL_ENDL;
                gSavedSettings.setBOOL("RenderCanUseTerrainBakeShaders", false);
                // continue as if this shader never happened
                success = true;
            }
        }
    }

    if (success)
    {
        gAlphaMaskProgram.mName = "Alpha Mask Shader";
        gAlphaMaskProgram.mShaderFiles.clear();
        gAlphaMaskProgram.mShaderFiles.push_back(make_pair("interface/alphamaskV.glsl", GL_VERTEX_SHADER));
        gAlphaMaskProgram.mShaderFiles.push_back(make_pair("interface/alphamaskF.glsl", GL_FRAGMENT_SHADER));
        gAlphaMaskProgram.mShaderLevel = mShaderLevel[SHADER_INTERFACE];
        success = gAlphaMaskProgram.createShader();
    }

    if (success)
    {
        gReflectionMipProgram.mName = "Reflection Mip Shader";
        gReflectionMipProgram.mFeatures.isDeferred = true;
        gReflectionMipProgram.mFeatures.hasGamma = true;
        gReflectionMipProgram.mFeatures.hasAtmospherics = true;
        gReflectionMipProgram.mFeatures.calculatesAtmospherics = true;
        gReflectionMipProgram.mShaderFiles.clear();
        gReflectionMipProgram.mShaderFiles.push_back(make_pair("interface/splattexturerectV.glsl", GL_VERTEX_SHADER));
        gReflectionMipProgram.mShaderFiles.push_back(make_pair("interface/reflectionmipF.glsl", GL_FRAGMENT_SHADER));
        gReflectionMipProgram.mShaderLevel = mShaderLevel[SHADER_INTERFACE];
        success = gReflectionMipProgram.createShader();
    }

    if (success)
    {
        gGaussianProgram.mName = "Reflection Mip Shader";
        gGaussianProgram.mFeatures.isDeferred = true;
        gGaussianProgram.mFeatures.hasGamma = true;
        gGaussianProgram.mFeatures.hasAtmospherics = true;
        gGaussianProgram.mFeatures.calculatesAtmospherics = true;
        gGaussianProgram.mShaderFiles.clear();
        gGaussianProgram.mShaderFiles.push_back(make_pair("interface/splattexturerectV.glsl", GL_VERTEX_SHADER));
        gGaussianProgram.mShaderFiles.push_back(make_pair("interface/gaussianF.glsl", GL_FRAGMENT_SHADER));
        gGaussianProgram.mShaderLevel = mShaderLevel[SHADER_INTERFACE];
        success = gGaussianProgram.createShader();
    }

    if (success && gGLManager.mHasCubeMapArray)
    {
        gRadianceGenProgram.mName = "Radiance Gen Shader";
        gRadianceGenProgram.mShaderFiles.clear();
        gRadianceGenProgram.mShaderFiles.push_back(make_pair("interface/radianceGenV.glsl", GL_VERTEX_SHADER));
        gRadianceGenProgram.mShaderFiles.push_back(make_pair("interface/radianceGenF.glsl", GL_FRAGMENT_SHADER));
        gRadianceGenProgram.mShaderLevel = mShaderLevel[SHADER_INTERFACE];
        gRadianceGenProgram.addPermutation("PROBE_FILTER_SAMPLES", "32");
        success = gRadianceGenProgram.createShader();
    }

    if (success && gGLManager.mHasCubeMapArray)
    {
        gHeroRadianceGenProgram.mName = "Hero Radiance Gen Shader";
        gHeroRadianceGenProgram.mShaderFiles.clear();
        gHeroRadianceGenProgram.mShaderFiles.push_back(make_pair("interface/radianceGenV.glsl", GL_VERTEX_SHADER));
        gHeroRadianceGenProgram.mShaderFiles.push_back(make_pair("interface/radianceGenF.glsl", GL_FRAGMENT_SHADER));
        gHeroRadianceGenProgram.mShaderLevel = mShaderLevel[SHADER_INTERFACE];
        gHeroRadianceGenProgram.addPermutation("HERO_PROBES", "1");
        gHeroRadianceGenProgram.addPermutation("PROBE_FILTER_SAMPLES", "4");
        success                              = gHeroRadianceGenProgram.createShader();
    }

    if (success && gGLManager.mHasCubeMapArray)
    {
        // <FS:Trish>
        // gIrradianceGenProgram.mName = "Irradiance Gen Shader";
        // gIrradianceGenProgram.mShaderFiles.clear();
        // gIrradianceGenProgram.mShaderFiles.push_back(make_pair("interface/irradianceGenV.glsl", GL_VERTEX_SHADER));
        // gIrradianceGenProgram.mShaderFiles.push_back(make_pair("interface/irradianceGenF.glsl", GL_FRAGMENT_SHADER));
        // gIrradianceGenProgram.mShaderLevel = mShaderLevel[SHADER_INTERFACE];
        // success = gIrradianceGenProgram.createShader();
        gSHProjectionProgram.mName = "SH Irradiance Projection Shader";
        gSHProjectionProgram.mShaderFiles.clear();
        // Shares the radiance pass's vertex stage: it emits the same fullscreen quad, and the
        // sample direction it also computes is simply unused here.
        gSHProjectionProgram.mShaderFiles.push_back(make_pair("interface/irradianceGenV.glsl", GL_VERTEX_SHADER));
        gSHProjectionProgram.mShaderFiles.push_back(make_pair("interface/shProjectF.glsl", GL_FRAGMENT_SHADER));
        gSHProjectionProgram.mShaderLevel = mShaderLevel[SHADER_INTERFACE];
        success = gSHProjectionProgram.createShader();
        // </FS:Trish>
    }

    if( !success )
    {
        mShaderLevel[SHADER_INTERFACE] = 0;
        return false;
    }

    return true;
}


std::string LLViewerShaderMgr::getShaderDirPrefix(void)
{
    return gDirUtilp->getExpandedFilename(LL_PATH_APP_SETTINGS, "shaders", "class");
}

void LLViewerShaderMgr::updateShaderUniforms(LLGLSLShader * shader)
{
    LLEnvironment::instance().updateShaderUniforms(shader);

    // <FS:Trish> Specular AA strength and threshold. LLEnvironment marks every listed program and
    // its rigged variant dirty each frame, so a slider change reaches the next bind without a
    // shader rebuild.
    if (shader->mFSSpecularAA) // set from mDefines by createShader
    {
        static LLCachedControl<F32> strength(gSavedSettings, "FSRenderSpecularAAStrength", 0.25f);
        static LLCachedControl<F32> threshold(gSavedSettings, "FSRenderSpecularAAThreshold", 0.18f);
        static LLStaticHashedString sVariance("fs_specular_aa_variance");
        static LLStaticHashedString sThreshold("fs_specular_aa_threshold");
        shader->uniform1f(sVariance, llclamp((F32)strength, 0.f, 1.f));
        shader->uniform1f(sThreshold, llclamp((F32)threshold, 0.f, 1.f));
    }
    // </FS:Trish>

    uploadValueUniforms(*shader); // <FS:Trish/>
// <FS:Trish>
}
// </FS:Trish>

// <FS:Trish> Specular occlusion and normal-map micro-shadow strengths for deferredUtil.glsl
// (fsSpecularOcclusion, fsMicroShadow). 0 is off, and at 0 both helpers return their inputs
// unchanged, so the image is exactly as before. Uniforms, so the strength spinners never
// rebuild shaders.
static void fs_upload_shading_occlusion(LLGLSLShader& shader)
{
    static LLCachedControl<bool> spec_occ(gSavedSettings, "FSRenderSpecularOcclusion", false);
    static LLCachedControl<F32> spec_occ_strength(gSavedSettings, "FSRenderSpecularOcclusionStrength", 1.f);
    static LLCachedControl<bool> micro(gSavedSettings, "FSRenderMicroShadows", false);
    static LLCachedControl<F32> micro_strength(gSavedSettings, "FSRenderMicroShadowsStrength", 1.f);
    static LLStaticHashedString sSpecularOcclusion("fs_specular_occlusion");
    static LLStaticHashedString sMicroShadow("fs_micro_shadow");

    shader.uniform1f(sSpecularOcclusion, spec_occ ? llclamp((F32)spec_occ_strength, 0.f, 1.f) : 0.f);
    shader.uniform1f(sMicroShadow, micro ? llclamp((F32)micro_strength, 0.f, 1.f) : 0.f);

    // <FS:Trish> Chan 2018 material models (deferredUtil.glsl, pbropaqueF.glsl): the multiple-scattering diffuse
    // BRDF, cone-based specular occlusion and occlusion from the normal map. 0 is off, and each is then exactly
    // the stock path.
    static LLCachedControl<bool> ms_diffuse(gSavedSettings, "FSRenderMultiscatterDiffuse", false);
    static LLCachedControl<F32> ms_diffuse_strength(gSavedSettings, "FSRenderMultiscatterDiffuseStrength", 1.f);
    static LLCachedControl<bool> cone_so(gSavedSettings, "FSRenderConeSpecularOcclusion", false);
    static LLCachedControl<F32> cone_so_strength(gSavedSettings, "FSRenderConeSpecularOcclusionStrength", 1.f);
    static LLCachedControl<bool> nm_ao(gSavedSettings, "FSRenderNormalMapAO", false);
    static LLCachedControl<F32> nm_ao_strength(gSavedSettings, "FSRenderNormalMapAOStrength", 1.f);
    static LLStaticHashedString sMsDiffuse("fs_ms_diffuse");
    static LLStaticHashedString sConeSO("fs_cone_spec_occ");
    static LLStaticHashedString sNormalMapAO("fs_normal_map_ao");
    shader.uniform1f(sMsDiffuse, ms_diffuse ? llclamp((F32)ms_diffuse_strength, 0.f, 1.f) : 0.f);
    shader.uniform1f(sConeSO, cone_so ? llclamp((F32)cone_so_strength, 0.f, 1.f) : 0.f);
    shader.uniform1f(sNormalMapAO, nm_ao ? llclamp((F32)nm_ao_strength, 0.f, 1.f) : 0.f);
    // </FS:Trish>

    // <FS:Trish> Jimenez and Petersen 2023 (deferredUtil.glsl): the smooth terminator (strength, length) and the
    // Proxima diffuse. Strength 0 is off, and each is then exactly the stock path.
    static LLCachedControl<bool> smooth_terminator(gSavedSettings, "FSRenderSmoothTerminator", false);
    static LLCachedControl<F32> smooth_terminator_strength(gSavedSettings, "FSRenderSmoothTerminatorStrength", 0.5f);
    static LLCachedControl<F32> smooth_terminator_length(gSavedSettings, "FSRenderSmoothTerminatorLength", 0.5f);
    static LLCachedControl<bool> diffuse_aa(gSavedSettings, "FSRenderDiffuseAA", false);
    static LLCachedControl<F32> diffuse_aa_strength(gSavedSettings, "FSRenderDiffuseAAStrength", 1.f);
    static LLStaticHashedString sSmoothTerminator("fs_smooth_terminator");
    static LLStaticHashedString sDiffuseAA("fs_diffuse_aa");
    shader.uniform2f(sSmoothTerminator, smooth_terminator ? llclamp((F32)smooth_terminator_strength, -1.f, 1.f) : 0.f,
                     llclamp((F32)smooth_terminator_length, 0.01f, 1.f));
    shader.uniform1f(sDiffuseAA, diffuse_aa ? llclamp((F32)diffuse_aa_strength, 0.f, 1.f) : 0.f);
    // </FS:Trish>

    // <FS:Trish> FSRenderEONDiffuse (deferredUtil.glsl fsDiffuseBase, fsEONAmbient): the energy-preserving
    // Oren-Nayar diffuse of Portsmouth, Kutz and Hill 2025. 0 is off, and the diffuse is then exactly as before.
    static LLCachedControl<bool> eon_diffuse(gSavedSettings, "FSRenderEONDiffuse", false);
    static LLCachedControl<F32> eon_diffuse_strength(gSavedSettings, "FSRenderEONDiffuseStrength", 1.f);
    static LLStaticHashedString sEONDiffuse("fs_eon_diffuse");
    shader.uniform1f(sEONDiffuse, eon_diffuse ? llclamp((F32)eon_diffuse_strength, 0.f, 1.f) : 0.f);
    // </FS:Trish>

    // FSRenderAOFullRange (softenLightF.glsl): how far the ambient occlusion may darken, 0 as standard
    static LLCachedControl<F32> ao_full_range(gSavedSettings, "FSRenderAOFullRange", 0.f);
    static LLStaticHashedString sAOFullRange("fs_ao_full_range");
    shader.uniform1f(sAOFullRange, llclamp((F32)ao_full_range, 0.f, 1.f));

    // FSRenderCreaseAO (fsCreaseAOF.glsl, only in the sun program built with it): radius (m), strength,
    // largest radius in pixels, and a noise offset that moves on every frame only while TAA blends them
    if (shader.mDefines.count("FS_CREASE_AO"))
    {
        static LLCachedControl<F32> crease_radius(gSavedSettings, "FSRenderCreaseAORadius", 0.2f);
        static LLCachedControl<F32> crease_strength(gSavedSettings, "FSRenderCreaseAOStrength", 1.f);
        static LLStaticHashedString sCreaseAO("fs_crease_ao");
        const F32 noise_offset = FSTAA::frameActive() ? (F32)fmod((F64)gFrameCount * 0.6180339887, 1.0) : 0.f;
        shader.uniform4f(sCreaseAO, llclamp((F32)crease_radius, 0.02f, 1.f), llclamp((F32)crease_strength, 0.f, 1.f), 24.f, noise_offset);
    }
}
// </FS:Trish>

// <FS:Trish> Exponential height fog (FSRenderHeightFog, fsHeightFogF.glsl). Every value is a
// uniform, so dragging a spinner does not rebuild the shaders; only the switch itself does. Reaches
// the haze program through LLPipeline::bindDeferredShader and the forward alpha programs through
// updateShaderUniforms. Conventions follow the sun rays: density per meter (optionally following
// the sky's haze, sqrt, half to twice), anisotropy 0-0.95, falloff per meter of height.
static void fs_upload_height_fog_uniforms(LLGLSLShader& shader)
{
    if (!LLGLSLShader::sGlobalDefines.count("FS_HEIGHT_FOG"))
    {
        return;
    }
    // <ID:Weather>
    if (idWeatherFogUploadHeightFog(&shader))
    {
        return;
    }
    // </ID:Weather>

    static LLCachedControl<F32> density(gSavedSettings, "FSRenderHeightFogDensity", 0.003f);
    static LLCachedControl<F32> falloff(gSavedSettings, "FSRenderHeightFogFalloff", 0.02f);
    static LLCachedControl<F32> base_height(gSavedSettings, "FSRenderHeightFogBaseHeight", 0.f);
    static LLCachedControl<bool> base_absolute(gSavedSettings, "FSRenderHeightFogBaseAbsolute", false);
    static LLCachedControl<F32> max_opacity(gSavedSettings, "FSRenderHeightFogMaxOpacity", 0.85f);
    static LLCachedControl<F32> anisotropy(gSavedSettings, "FSRenderHeightFogAnisotropy", 0.6f);
    static LLCachedControl<bool> sky_color(gSavedSettings, "FSRenderHeightFogSkyColor", true);
    static LLCachedControl<LLColor3> tint(gSavedSettings, "FSRenderHeightFogTint", LLColor3::white);
    static LLCachedControl<bool> sky_haze(gSavedSettings, "FSRenderHeightFogSkyHaze", true);
    static LLStaticHashedString sHeightFog("fs_height_fog");
    static LLStaticHashedString sHeightFogColor("fs_height_fog_color");
    static LLStaticHashedString sHeightFogScatter("fs_height_fog_scatter");

    LLEnvironment& environment = LLEnvironment::instance();
    // Before login there is no environment yet (getCurrentSky and getWaterHeight would dereference
    // null): programs bound at the login screen, such as the UI, can come through here when every
    // program is marked to take the value uniforms. The fog programs get them again once in world.
    if (!environment.getCurrentEnvironmentInstance())
    {
        return;
    }

    F32 fog_density = llclamp((F32)density, 0.f, 0.1f);
    LLSettingsSky::ptr_t psky = environment.getCurrentSky();
    if (sky_haze && psky)
    {
        fog_density *= llclamp(sqrtf(llmax(psky->getHazeDensity(), 0.f) / 0.7f), 0.5f, 2.f);
    }
    fog_density *= FSWindField::fogDensityScale(); // the wind's gusts (FSRenderWindEffects), 1 without

    // The shader measures heights from the water (waterPlane)
    F32 base = llclamp((F32)base_height, -4096.f, 8192.f);
    if (base_absolute)
    {
        base -= environment.getWaterHeight();
    }

    const LLColor3 tint_color = tint;
    const LLColor3 tint_linear = linearColor3(tint_color);
    const F32 sky_dist = llmax(LLViewerCamera::getInstance()->getFar(), 64.f);

    shader.uniform4f(sHeightFog, fog_density, llclamp((F32)falloff, 0.f, 1.f), base, llclamp((F32)max_opacity, 0.f, 1.f));
    shader.uniform4f(sHeightFogColor, tint_linear.mV[VRED], tint_linear.mV[VGREEN], tint_linear.mV[VBLUE], sky_color ? 1.f : 0.f);
    shader.uniform2f(sHeightFogScatter, llclamp((F32)anisotropy, 0.f, 0.95f), sky_dist);
}
// </FS:Trish>

// <FS:Trish> Setting values the shared shader objects read as uniforms rather than global
// defines, so that changing one does not change every program's binary cache key. Called from
// updateShaderUniforms, which reaches the listed programs and their rigged variants (materials,
// PBR terrain) on the first bind of each frame, and from LLPipeline::bindDeferredShader for the
// deferred light and soften programs, which are not listed. Programs without a uniform have no
// location for it, which makes its upload a no-op; uniform1f skips unchanged values.
// The values are rounded as the defines' text was (%.1f and %.2f), so rendering is unchanged.
// static
void LLViewerShaderMgr::uploadValueUniforms(LLGLSLShader& shader)
{
    static LLCachedControl<F32> specular_exponent(gSavedSettings, "RenderSpecularExponent", 368.f);
    static LLCachedControl<F32> triplanar_factor(gSavedSettings, "RenderTerrainPBRTriplanarBlendFactor", 8.f);
    static LLStaticHashedString sSpecularExponent("specular_exponent");
    static LLStaticHashedString sTriplanarFactor("terrain_triplanar_blend_factor");

    shader.uniform1f(sSpecularExponent, (F32)ll_round((F32)specular_exponent * 10.f) / 10.f);
    shader.uniform1f(sTriplanarFactor, (F32)ll_round((F32)triplanar_factor * 100.f) / 100.f);
    fs_upload_shading_occlusion(shader);

    // FSRenderSunDiscSpecular: the sun's specular lobe from its disc (fsSunDiscPunctual in deferredUtil.glsl)
    static LLCachedControl<bool> sun_disc_spec(gSavedSettings, "FSRenderSunDiscSpecular", false);
    static LLStaticHashedString sSunDiscSpec("fs_sun_disc_spec");
    shader.uniform1f(sSunDiscSpec, sun_disc_spec ? 1.f : 0.f);

    // FSRenderAlphaCoverage: alpha gained per mip level in the alpha masked shaders
    if (LLGLSLShader::sGlobalDefines.count("FS_ALPHA_COVERAGE"))
    {
        static LLCachedControl<F32> coverage(gSavedSettings, "FSRenderAlphaCoverageStrength", 0.25f);
        static LLStaticHashedString sAlphaCoverage("fs_alpha_coverage");
        shader.uniform1f(sAlphaCoverage, llclamp((F32)coverage, 0.f, 1.f));
    }

    fs_upload_height_fog_uniforms(shader);

    // FSRenderTerrainAntiTiling: strength, hex tiling distance, cell rotation
    if (LLGLSLShader::sGlobalDefines.count("FS_TERRAIN_ANTI_TILING"))
    {
        static LLCachedControl<F32> strength(gSavedSettings, "FSRenderTerrainAntiTilingStrength", 0.75f);
        static LLCachedControl<F32> distance(gSavedSettings, "FSRenderTerrainAntiTilingHexDistance", 48.f);
        static LLCachedControl<bool> no_rotation(gSavedSettings, "FSRenderTerrainAntiTilingNoRotation", false);
        static LLStaticHashedString sAntiTiling("fs_terrain_anti_tiling");
        shader.uniform4f(sAntiTiling, llclamp((F32)strength, 0.f, 1.f), llclamp((F32)distance, 4.f, 512.f), no_rotation ? 0.f : 1.f, 0.f);
    }
}
// </FS:Trish>

// <FS:Trish> The shadow, GPU-driven and other programs outside mShaderList only take the value
// uniforms when something marks them dirty. Marks every program, so each one runs
// updateShaderUniforms (and with it uploadValueUniforms) once at its next bind: after a shader load
// that needs them, and when such a value changes.
// static
void LLViewerShaderMgr::fsMarkAllUniformsDirty()
{
    for (LLGLSLShader* shader : LLGLSLShader::sInstances)
    {
        shader->mUniformsDirty = true;
    }
}
// </FS:Trish>

LLViewerShaderMgr::shader_iter LLViewerShaderMgr::beginShaders() const
{
    return mShaderList.begin();
}

LLViewerShaderMgr::shader_iter LLViewerShaderMgr::endShaders() const
{
    return mShaderList.end();
}
