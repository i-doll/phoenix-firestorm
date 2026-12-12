/**
 * @file fsmotionvectors.h
 * @brief FSRenderMotionVectors: per pixel motion since the last frame, for FSR and other temporal passes.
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

#ifndef FS_MOTIONVECTORS_H
#define FS_MOTIONVECTORS_H

#include "glm/mat4x4.hpp"

class LLRenderTarget;
class LLVertexBuffer;
class LLViewerObject;
class LLVOAvatar;

// The main view's motion vectors, made at the AfterGBuffer frame point (FSFrameHooks) once the G-buffer's
// depth is complete, at the render resolution:
//   RG16F, previous UV - current UV, 0..1 texture units, GL texture space (+y up), unjittered
// (FSR 3.1's convention, see fsr3gl). Zero where there is no previous camera or after an origin shift or a
// camera cut (FSFrameData). The camera's motion for every pixel first (fsMotionVectorsC.glsl), then moving
// objects and avatars draw their own over it (FSRenderMotionVectorsObjects, fsmotionobjects.cpp).
// FSRenderMotionVectorsDebug shows them as colours over the final image (fsMotionVectorsDebugC.glsl).
// Made only for FSR, or for TAA (or the debug view) while FSRenderMotionVectors allows them; otherwise nothing runs
// and nothing is allocated. The other temporal passes use them when present and the camera's motion when not.
namespace FSMotionVectors
{
    // This frame's motion vectors, or null when they weren't made this frame
    LLRenderTarget* current();

    // What this frame's vectors were made with, for the passes that add to them; set when current() isn't null
    struct Matrices
    {
        glm::mat4 mDepthProj{ 1.f };        // the projection the G-buffer was drawn with: depth convention, jitter
        glm::mat4 mInvDepthProj{ 1.f };
        glm::mat4 mProj{ 1.f };             // unjittered
        glm::mat4 mView{ 1.f };
        glm::mat4 mEyeToPrevClip{ 1.f };    // this frame's eye space -> last frame's clip space, unjittered
        bool mValid = false;                // there is a last frame to move from (else all motion is zero)
    };
    const Matrices& matrices();

    // Whether motion vectors are made this frame: FSR, or TAA / the debug view with FSRenderMotionVectors on
    bool enabled();
    // FSRenderMotionVectorsMinPixels squared: avatars smaller on screen than this keep the camera's motion (their own
    // is under a pixel or two; drawing them again for it cost most of the object pass in a crowd)
    F32 minPixelArea();
    // R8 at the motion vectors' size: how much of each pixel rigged alpha (hair, clothing layers) that wrote its own motion
    // this frame covers, its layers together (1 - the product of 1 - alpha); null when there is none this frame. FSR's
    // reactive mask and TAA leave the pixels it covers nearly whole to the history (their motion vectors and depth agree
    // there) instead of the raw jittered frame; its soft edges, part background, stay reactive.
    LLRenderTarget* riggedAlphaMask();
    // Whether an object (an avatar, or the mesh of one) of pixel_area on screen keeps the camera's motion: under
    // minPixelArea and moving (its own velocity, or its vehicle's) by less than about a pixel a frame
    bool tooSmallForMotion(const LLViewerObject* object, F32 pixel_area);

    // The classic avatar body (LLViewerJointMesh::drawShape), recorded while the main view's G-buffer draws it
    // and drawn again by fsmotionobjects.cpp with last frame's palette. palette: the 45 vec4 uploaded to
    // matrixPalette (eye space: the joints times the view). A mesh without weights passes its modelview
    // instead. Cheap no-ops while nothing records.
    void noteAvatarPalette(const F32* palette);
    // avatar: a stable id of the mesh's avatar (LLUUID::getDigest64), so history never crosses to another avatar
    void noteAvatarDraw(const void* mesh, U64 avatar, LLVertexBuffer* vb, U32 start, U32 end, U32 count, U32 offset,
                        const glm::mat4* modelview);
    // An avatar's impostor card, drawn into the main view's G-buffer (LLDrawPoolAvatar::renderAvatars) just now:
    // drawn again by fsmotionobjects.cpp with last frame's card, so the picture moves with the avatar and turns with
    // the camera instead of standing still on screen. with_depth: drawn with its own depth (FSRenderImpostorDepth).
    void noteImpostorDraw(LLVOAvatar* avatar, bool with_depth);
}

#endif // FS_MOTIONVECTORS_H
