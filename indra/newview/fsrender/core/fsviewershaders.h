/**
 * @file fsviewershaders.h
 * @brief The fork's shader load steps and permutations, called from llviewershadermgr.cpp (only).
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

#ifndef FS_VIEWERSHADERS_H
#define FS_VIEWERSHADERS_H

#include "fsrender/core/fsshaderprograms.h"

// What the fork lines left in llviewershadermgr.cpp call besides this file
#include "fsglstream.h"
#include "fsrender/debug/fssettingstuner.h"
#include "fsrender/environment/fsaerialperspective.h" // gFSAerialPerspectiveBakeProgram, in finalizeShaderList
#include "fsrender/environment/fsvolumetricfog.h" // gFSVolumetricFogInjectProgram, likewise
#include "fsrender/environment/fspuddleripples.h"
#include "fsrender/environment/fswaterripples.h"
#include "fsrender/geometry/fsskinonce.h"
#include "fsrender/geometry/fsskinpalettebuffer.h"
#include "fsrender/gpudriven/fsgpudrivendraws.h"
#include "fsrender/transparency/fsvboit.h"

#include <map>
#include <string>

class HBXXH128;
class LLShaderMgr;
class LLViewerShaderMgr;

// Defined in llviewershadermgr.cpp: its make_rigged_variant and add_common_permutations, for the programs here
bool fs_make_rigged_variant(LLGLSLShader& shader, LLGLSLShader& riggedShader);
void fs_add_common_permutations(LLGLSLShader* shader);

// Permutations the stock programs take in loadShadersDeferred (each adds its define and file only while its
// setting is on). Those that note it are called before make_rigged_variant, so the skinned copy gets them too.
void add_specular_aa(LLGLSLShader* shader);          // FSRenderSpecularAA, before make_rigged_variant
void add_fade_in(LLGLSLShader* shader);              // FSRenderFadeIn, before make_rigged_variant
void add_terrain_anti_tiling(LLGLSLShader* shader);  // FSRenderTerrainAntiTiling
void add_bicubic(LLGLSLShader* shader);              // FSRenderBicubicUpsample
void add_soft_particles(LLGLSLShader* shader);       // FSRenderSoftParticles, after make_rigged_variant
void add_fs_vboit(LLGLSLShader& shader);             // FSRenderAlphaVBOIT, with FS_WBOIT
bool fs_use_hair_two_pass();                         // FSRenderHairTwoPass, the hybrid OIT or standalone VBOIT
bool make_rigged_variant_fs_hair(LLGLSLShader& shader, LLGLSLShader& riggedShader); // FS_HAIR on the rigged copy
void fs_add_skin_lighting(LLGLSLShader& shader, bool sun);  // FSRenderSkinSSS options in the light passes
void fs_add_spot_shadow_extra(LLGLSLShader& shader);        // FSRenderSpotShadowCount, coloured projector shadows
void fs_add_local_light_shadows(LLGLSLShader& shader);      // FSRenderLocalLightShadows
void add_sun_shadow_extras(LLGLSLShader& shader);           // FSRenderCloudShadows
void fs_add_shadow_slope_bias(LLGLSLShader& shader);        // FSRenderShadowSlopeBias
// Weather: the lying snow's cover, for the snow pass (fsSnowCoverF.glsl and the files it calls)
void fs_add_snow_cover(LLGLSLShader& shader);
// Weather: snow and wetness on avatars (FS_AVATAR_WEATHER), after clearPermutations and before make_rigged_variant
void fs_attach_avatar_weather(LLGLSLShader& shader);

// setShaders: the binary cache key hashes the shader sources, and a failed phase reverts new shader settings
bool hashShaderSources(HBXXH128& hash, const std::string& root, const std::string& relative = "");
bool fsRecoverFromShaderFailure(const char* phase);
// true when the settings were reverted and setShaders ran again (the caller returns)
bool fs_retry_after_failed_load(LLViewerShaderMgr& mgr, const char* phase, bool& reentrance);

// loadBasicShaders
void fsAddSkinningDefines(std::map<std::string, std::string>& attribs);
void fsAddGlobalDefines(std::map<std::string, std::string>& attribs); // also notes sRiggedLocalOrigin and sFSHeightFog
void fsLoadSkinObjectVariants(LLViewerShaderMgr& mgr, std::map<std::string, std::string>& attribs);
std::string fsLoadPCSSShadowUtil(LLViewerShaderMgr& mgr, std::map<std::string, std::string>& attribs); // the failed file

// loadShadersWater
void fs_add_water_features(LLGLSLShader& shader, bool underwater);

// loadShadersDeferred, in the order it calls them
bool fsBeginDeferredShaders(bool use_sun_shadow); // returns whether the alpha programs take FS_WBOIT
void fsUnloadDeferredPrograms();
bool fs_create_light_program(LLShaderMgr& mgr, LLGLSLShader& shader);
void fsLoadBatchedPointLights(LLViewerShaderMgr& mgr, bool success);
void fsLoadClusteredLights(LLViewerShaderMgr& mgr, bool success);
void fsLoadBatchedSpotLights(LLViewerShaderMgr& mgr, bool success);
void fs_add_rigged_material_permutations(LLGLSLShader& shader, U32 alpha_mode); // FSRenderHairTwoPass, hybrid OIT
void fs_add_material_permutations(LLGLSLShader& shader, U32 alpha_mode, bool use_wboit); // WBOIT, hybrid OIT
void fs_add_alpha_split_permutations(LLGLSLShader* shader, bool rigged, bool hud, bool no_discard); // the alpha programs
void fs_add_alpha_pass_permutations(LLGLSLShader* shader, bool rigged, bool hud, bool no_discard, bool use_wboit);
bool fs_no_discard_program_failed(LLGLSLShader* shader, bool no_discard); // FSRenderAlphaRiggedNoDiscard
void fs_add_sun_program_extras(LLViewerShaderMgr& mgr, bool use_ao);
void fs_add_shadow_screen_filter_blur();
void fsLoadColoredShadowCasters(LLViewerShaderMgr& mgr, bool success);
bool fsCreateSoftenProgram(LLViewerShaderMgr& mgr); // builds gDeferredSoftenProgram
void fs_add_haze_extras();
void fsLoadFogPrograms(LLViewerShaderMgr& mgr, bool success);
void fsLoadShadowCasterExtras(LLViewerShaderMgr& mgr, bool success, bool use_sun_shadow);
void fsLoadPostPrograms(LLViewerShaderMgr& mgr, bool success, bool use_wboit);
void fsLoadSSRAndOnDemandPrograms(LLViewerShaderMgr& mgr, bool success);

// updateShaderUniforms: specular AA and LLViewerShaderMgr::uploadValueUniforms
void fsUpdateShaderUniforms(LLGLSLShader* shader);

#endif // FS_VIEWERSHADERS_H
