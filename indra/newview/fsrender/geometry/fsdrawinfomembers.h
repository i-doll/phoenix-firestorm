/**
 * @file fsdrawinfomembers.h
 * @brief The fork's LLDrawInfo members, kept out of llspatialpartition.h. That header includes this file once, as the last
 * thing in the LLDrawInfo class body, just before its closing brace. No include guard: it is only ever
 * included there, inside the class, so it must not be included anywhere else.
 *
 * $LicenseInfo:firstyear=2026&license=fsviewerlgpl$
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

// Included inside class LLDrawInfo (llspatialpartition.h), once, at the end of the class body: no include guard.

public:
    // Set by LLVolumeGeometryManager::registerFace when every face in this batch has a
    // glow of 0 in its vertex data, so the alpha glow pass has nothing to add (FSPerfAlphaGlowSkip).
    // False means unknown.
    bool mFSGlowFree = false;
    // FSRenderAlphaRiggedNoDiscard: every face of this batch has a face colour alpha of at least 0.01,
    // above the alpha pass's minimum alpha, so with a texture without alpha channel none of its fragments could
    // fail the alpha test (FSAvatarAlpha::noDiscardDraw). Set by registerFace; false means unknown.
    bool mFSTintAboveMin = false;
    // Fade-in (FSRenderFadeIn): while the faces of this batch are fading into view, when
    // their object's fade began (LLDrawable::mFSFadeStart); -1 for a batch that isn't fading
    F32 mFSFadeStart = -1.f;
    // FSRenderFadeLOD (fslodfade.h): a batch of an object's old shape, kept after its group was rebuilt
    // for a new detail level; it fades out from mFSFadeStart as the new batches fade in
    bool mFSFadeOut = false;
    // Skin SSS (FSRenderSkinBakesOnly): the faces of this batch are textured with one of the
    // avatar's bakes (Bakes on Mesh: an IMG_USE_BAKED_* diffuse, or PBR base colour), set by registerFace,
    // which never puts bake and other faces in one batch
    bool mFSSkinBake = false;
    // Weather (FSWeatherOnAvatars): the avatar whose snow and wetness the faces of this batch show, set
    // by registerFace: a worn prim's wearer, a rigged face's mAvatar (for a worn animesh its control avatar), null
    // for the world and HUDs. The pointer keeps the avatar object alive as long as the batch; FSAvatarWeather::slot()
    // checks isDead(), so a batch of an avatar that left draws with slot 0.
    LLPointer<LLVOAvatar> mFSWeatherAvatar;
    // A face: the faces of this batch show the avatar's head or eyes bake (Bakes on Mesh), or are mesh eyes rigged to
    // the eye bones alone (fs_face_weather_avatar), set by registerFace, which keeps them apart; no snow settles there
    // (fsAvatarWeatherF.glsl). The system avatar's head mesh is flagged as it draws.
    bool mFSWeatherFace = false;
    // FSRenderMotionVectorsObjects: the id of the object whose face started this batch (LLUUID::getDigest64),
    // with mModelMatrix the key of its motion history (an address alone can be reused by another object)
    U64 mFSOwner = 0;
    bool mFSFlexi = false;  // a flexible prim's: its vertices are rebuilt on the CPU as it sways
    // FSPerfShadowSinglePass: the sun shadow update that last recorded this batch, the list and
    // the index it went to there, so later cascades add their bit to that entry instead of a duplicate
    U32 mFSShadowSPStamp = 0;
    U32 mFSShadowSPIndex = 0;
    const void* mFSShadowSPList = nullptr;
    // FSRenderGPUOcclusionCulling (fsgpuocclusion.h): the batch's box in the space its vertices are
    // in (what mModelMatrix maps from), valid while mFSHasBounds; the content serial its vertex buffer had when
    // the box was first used; its visibility slot (0: none yet)
    LLVector4a mFSBounds[2];
    U32 mFSBoundsSerial = 0;
    U32 mFSOcclusionSlot = 0;
    bool mFSHasBounds = false;
    // a rigged batch's bounds per joint its faces are weighted to, in that joint's space (null: none reliable);
    // its box is made from them and the joints' world matrices each frame
    std::shared_ptr<const std::vector<F32>> mFSRigBoxes;
