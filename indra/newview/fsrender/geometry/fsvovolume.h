/**
 * @file fsvovolume.h
 * @brief LLVOVolume's and LLVolumeGeometryManager's Firestorm code (fsvovolume.cpp), called from llvovolume.cpp
 *
 * $LicenseInfo:firstyear=2026&license=viewerlgpl$
 * Phoenix Firestorm Viewer Source Code
 * Copyright (C) 2010, Linden Research, Inc.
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

#ifndef FS_VOVOLUME_H
#define FS_VOVOLUME_H

#include "stdtypes.h"
#include "llpointer.h"
#include <string>

// The fork headers llvovolume.cpp uses
#include "fsrender/geometry/fsparallelgeometry.h" // parallel geometry fill
#include "fsobjectupdatedecoder.h" // FSPerfThreadedObjectUpdates
#include "fsrender/geometry/fsvolumeprebuild.h" // FSPerfThreadedGeometry
#include "fsrender/geometry/fsgpuocclusion.h" // FSRenderGPUOcclusionCulling
#include "fsrender/budget/fslighterwhilemoving.h" // FSRenderLighterWhileMoving
#include "fsrender/transparency/fsavataralpha.h" // FSRenderAvatarTintOpaqueAlpha, FSRenderAlphaRiggedNoDiscard
#include "fsriggedpick.h" // FSPerfFastRiggedPick
#include "fsrender/geometry/fslodfade.h" // FSRenderFadeLOD
#include "fsrender/shadows/fspointlightshadows.h" // FSRenderLocalLightShadows: detail of the casters

class LLDrawable;
class LLGLTFMaterial;
class LLMeshSkinInfo;
class LLTextureEntry;
class LLUUID;
class LLViewerObject;
class LLVOVolume;

// Whether a blended or masked GLTF material can show any transparency
bool gltf_blend_has_transparency(const LLGLTFMaterial* mat);

// Whether a media URL is one of the browser's own pages, never broadcast
bool fs_is_internal_media_url(const std::string& url);

// LLVolumeGeometryManager::registerFace: the fade-in start a face's batch carries (FSRenderFadeIn, FSRenderFadeLOD),
// -1 for none
F32 fs_face_fade_start(LLDrawable* drawable, const LLViewerObject* pObj, U32 type);

// LLVolumeGeometryManager::registerFace: whether a rigged face shows one of the avatar's bakes (skin SSS)
bool fs_face_skin_bake(bool rigged, const LLGLTFMaterial* gltf_mat, const LLTextureEntry* te);

// LLVolumeGeometryManager::registerFace: the avatar whose weather a face shows (FSWeatherOnAvatars), null for the world
// and HUDs; face: a rigged face showing the head bake, where no snow settles
class LLFace;
class LLVOAvatar;
LLVOAvatar* fs_face_weather_avatar(bool rigged, const LLGLTFMaterial* gltf_mat, const LLTextureEntry* te, LLFace* facep,
                                   const LLViewerObject* pObj, bool& face);

// LLVOVolume::animateTextures: true when this call animates nothing (no faces or animation, or off-screen once
// prepared); the object's mTextureAnimWasVisible and mTextureAnimPrepared kept up to date
bool fs_texture_anim_skipped(LLVOVolume* vol, bool& mTextureAnimWasVisible, bool& mTextureAnimPrepared);

// LLVOVolume::notifyMeshLoaded: a skin given up on is taken when the mesh turns out to have one
void fs_retake_skin_info(LLVOVolume* vol, const LLUUID& mesh_id, LLConstPointer<LLMeshSkinInfo>& mSkinInfo, bool& mSkinInfoUnavaliable);

// FSRenderEffectiveDrawDistance: past the effective draw distance, an object shows only as far as its linkset's size
// earns it (FSRenderEffectiveDrawDistanceScale metres per metre of radius, up to the draw distance). A linkset past
// its distance is left out of its groups' batches (LLVolumeGeometryManager::rebuildGeom skips mFSDistanceHidden), so
// no pass draws it, shadows included, and its textures are not requested. With FSRenderFadeIn it dissolves in as it
// comes back, and with FSRenderFadeLOD out as it goes.
// LLVOVolume::updateLOD: works out whether vol is past its distance; a change is queued for fs_flush_distance_cull
void fs_update_distance_cull(LLVOVolume* vol);
// LLPipeline::updateGeom: the groups of the objects whose verdict changed are marked for a rebuild
void fs_flush_distance_cull();

#endif // FS_VOVOLUME_H
