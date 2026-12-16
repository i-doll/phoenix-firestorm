/**
 * @file fsshaderprograms.h
 * @brief The fork's programs and flags built by LLViewerShaderMgr (fsviewershaders.cpp). Included at the end of
 * llviewershadermgr.h, so every file that sees the stock programs sees these too.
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

#ifndef FS_SHADERPROGRAMS_H
#define FS_SHADERPROGRAMS_H

#include "llglslshader.h"

extern LLGLSLShader         gFSBatchedPointLightProgram; // instanced point lights
extern LLGLSLShader         gFSBatchedSpotLightProgram; // instanced unshadowed spotlights
// Sun rays, bloom and lens effects
extern LLGLSLShader         gFSSunRaysProgram;
extern LLGLSLShader         gFSSunRaysCompositeProgram;
extern LLGLSLShader         gFSUnderwaterRaysProgram; // Underwater light rays
extern LLGLSLShader         gFSSpotVolumetricProgram;
extern LLGLSLShader         gFSSpotVolumetricCompositeProgram;
extern LLGLSLShader         gFSVolumetricCompositeProgram; // FSRenderMergePostPasses: rays and projector light in one pass
extern LLGLSLShader         gFSSpotVolumetricTemporalProgram; // FSRenderSpotVolumetricTemporal
extern LLGLSLShader         gFSDustMotesProgram; // Dust motes
extern LLGLSLShader         gFSPrecipitationProgram; // Weather
extern LLGLSLShader         gFSPrecipitationDisplayProgram; // Weather under FSR: the drops after it, tone mapped
extern LLGLSLShader         gFSLightningProgram; // Weather: lightning bolts
extern LLGLSLShader         gFSWhiteoutProgram; // Weather: the haze (rain's and snow's whiteout, fog and dust)
extern LLGLSLShader         gFSLensDropsProgram; // Weather: drops on the camera lens
extern LLGLSLShader         gFSPuddleMaskProgram; // Weather under FSR: the moving puddles, for its media mask
extern LLGLSLShader         gFSSnowMemoryProgram; // Weather: lying snow
extern LLGLSLShader         gFSShelterCombineProgram; // Weather: the roof map's combine pass
extern LLGLSLShader         gFSShelterLeeProgram; // Weather: the roof map's lee pass
extern LLGLSLShader         gFSSnowTrailProgram; // Weather: snow trails
extern LLGLSLShader         gFSDeepSnowNodeProgram; // Weather: deep snow, the node pass
extern LLGLSLShader         gFSDeepSnowProgram; // Weather: deep snow, the grid
extern LLGLSLShader         gFSDeepSnowCarveProgram; // Weather: deep snow, the grid carving the prints per pixel (FSWeatherDeepSnowCarve)
extern LLGLSLShader         gFSSnowPassProgram; // Weather: lying snow, the cover before the lighting
extern LLGLSLShader         gFSBloomPrefilterProgram;
extern LLGLSLShader         gFSBloomDownProgram;
extern LLGLSLShader         gFSBloomUpProgram;
extern LLGLSLShader         gFSBloomStreakProgram; // Anamorphic streaks
extern LLGLSLShader         gFSDualFilterDownProgram; // FSRenderDualFilterBlur
extern LLGLSLShader         gFSDualFilterUpProgram; // FSRenderDualFilterBlur
extern LLGLSLShader         gFSLensDirtProgram;
extern LLGLSLShader         gFSLensEffectsProgram;
extern LLGLSLShader         gFSAvatarMatteProgram;
extern LLGLSLShader         gFSPointShadowAtlasProgram; // FSRenderLocalLightShadowDebug
extern LLGLSLShader         gFSDynResUpscaleProgram; // Dynamic resolution
extern LLGLSLShader         gFSNISUpscaleProgram; // NVIDIA Image Scaling
extern LLGLSLShader         gFSSkinSSSProgram;
extern LLGLSLShader         gFSGTAOHalfProgram; // Half-resolution GTAO
// GCP: screen-space reflections
extern LLGLSLShader         gScreenSpaceReflTraceProgram;
extern LLGLSLShader         gSSRAlphaProgram;
extern LLGLSLShader         gSkinnedSSRAlphaProgram;
extern LLGLSLShader         gSSRWaterProgram;
extern LLGLSLShader         gHiZReduceProgram;
extern LLGLSLShader         gFSIndirectHalfProgram; // FSRenderBentNormals, FSRenderSSGI
extern LLGLSLShader         gFSIndirectTemporalProgram;
extern LLGLSLShader         gFSDeferredSkinnedAlphaNoDiscardProgram; // FSRenderAlphaRiggedNoDiscard

// Weighted blended order-independent transparency
extern LLGLSLShader         gFSWBOITCompositeProgram;
extern bool                 gFSAlphaWBOITShaders;   // the alpha shaders were built with FS_WBOIT
extern bool                 gFSAlphaHybridOITShaders; // and with FS_HAIR, rigged and not (FSRenderAlphaHybridOIT)
extern bool                 gFSAlphaVBOITShaders;   // and with FS_VBOIT and fsVBOITF.glsl (FSRenderAlphaVBOIT)
extern LLGLSLShader         gFSWBOITGlassCompositeProgram; // FSRenderAlphaGlassScattering: the composite with FS_GLASS

// Coloured shadows (FSRenderColoredShadows)
extern LLGLSLShader         gFSColoredShadowProgram;
extern LLGLSLShader         gFSSkinnedColoredShadowProgram;
extern LLGLSLShader         gFSColoredShadowPBRProgram;
extern LLGLSLShader         gFSSkinnedColoredShadowPBRProgram;
extern bool                 gFSColoredShadowShaders;    // the caster programs are built and the soften program samples the maps
#endif // FS_SHADERPROGRAMS_H
