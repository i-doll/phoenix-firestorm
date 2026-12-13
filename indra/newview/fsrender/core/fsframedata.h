/**
 * @file fsframedata.h
 * @brief What one frame of the main view is rendered with: the camera (and last frame's), the jitter,
 * the render and output resolutions, and whether last frame's picture can be reused.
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

#ifndef FS_FRAMEDATA_H
#define FS_FRAMEDATA_H

#include "stdtypes.h"
#include "v3math.h"
#include "glm/mat4x4.hpp"

class LLCamera;
class LLPipeline;
class LLRenderTarget;

// Everything that reuses an earlier frame (TAA today; motion vectors, FSR, ReSTIR and GI probes next)
// needs the same few facts about the main view: the camera it was drawn with and last frame's, the
// sub-pixel jitter, the resolution drawn at and the one presented at, and whether last frame shows the
// same place at all. They are kept here, once, instead of each feature keeping its own copy.
//
// Only frames of the main view count. Snapshots leave everything as it was, so the frame after one
// continues from the frame before it (as TAA always did); reflection probes, mirrors, impostors,
// shadow maps and HUDs never touch it.
//
// Order in a frame (llviewerdisplay.cpp display()):
//   beginFrame()     after the screen targets are sized, before FSTAA::beginFrame: last frame's
//                    camera becomes the previous one; resolution and the history tests
//   setJitter()      by whoever jitters the projection this frame (FSTAA::beginFrame)
//   captureCamera()  at the main view's first G-buffer draw (the depth pre-pass, else
//                    renderGeomDeferred): the camera as culling saw it, unjittered
// Main thread only.
class FSFrameData
{
public:
    struct Camera
    {
        glm::mat4 mView{ 1.f };         // agent space -> eye space
        glm::mat4 mProj{ 1.f };         // unjittered, the C++ side's convention (not reverse-Z)
        LLVector3 mOrigin;              // agent space

        glm::mat4 viewProj() const { return mProj * mView; }
    };

    // ---- per frame (main view) ----
    U32 mFrame = 0;                 // main view frames counted so far (this one included)
    bool mActive = false;           // this frame is a main view frame (false for snapshots)

    Camera mCamera;                 // this frame's, valid once mCameraTaken
    bool mCameraTaken = false;
    Camera mPrevCamera;             // the last main view frame's camera, valid when mHasPrevCamera
    bool mHasPrevCamera = false;

    // Last frame's picture is of the same place, from a camera close enough, at the same render
    // resolution: history may be reprojected. False after a teleport, a region crossing (the agent
    // origin the matrices are relative to moves), a camera move over CAMERA_CUT_METRES or a resize.
    bool mHistoryValid = false;
    bool mOriginShifted = false;    // this frame's matrices are relative to a new agent origin
    bool mCameraCut = false;        // teleport or a move over CAMERA_CUT_METRES
    bool mResized = false;          // the render resolution changed

    // sub-pixel jitter of this frame's projection, NDC (2 / width is one pixel); 0 when none
    F32 mJitterX = 0.f;
    F32 mJitterY = 0.f;
    F32 mPrevJitterX = 0.f;
    F32 mPrevJitterY = 0.f;

    U32 mRenderWidth = 0;           // the main view's screen targets (dynamic resolution sizes them)
    U32 mRenderHeight = 0;
    U32 mOutputWidth = 0;           // what is presented: the window
    U32 mOutputHeight = 0;
    F32 mRenderScale = 1.f;         // mRenderWidth / mOutputWidth as dynamic resolution set it

    // <ID:Weather> A snapshot frame's own camera, so passes can draw in snapshots without touching the history
    bool mSnapshot = false;         // this frame renders a snapshot (mActive is false)
    Camera mSnapshotCamera;         // valid once mSnapshotCameraTaken
    bool mSnapshotCameraTaken = false;
    // </ID:Weather>

    static constexpr F32 CAMERA_CUT_METRES = 32.f;  // a camera move this long in one frame starts over

    // ---- access ----
    static const FSFrameData& get();

    static void beginFrame(const LLRenderTarget& screen, bool for_snapshot);
    static void setJitter(F32 ndc_x, F32 ndc_y);
    static void captureCamera();

    // A scene pass: not a reflection probe (cube snapshot), shadow map, reflection, impostor or HUD render
    static bool isScenePass();
    // The main view: a scene pass of the viewer camera into the main screen targets, not an avatars only render
    static bool isMainView(const LLPipeline& pipe, const LLCamera& camera);

    // <ID:Weather>
    // The scene view of a snapshot frame: its scene pass into the main screen targets, not an avatars only render
    static bool isSnapshotView(const LLPipeline& pipe);
    // The camera of this frame's view, main or snapshot, once taken; null otherwise
    static const Camera* viewCamera();
    // The jitter of viewCamera()'s projection (none in snapshots: TAA doesn't run in them)
    static void viewJitter(F32& ndc_x, F32& ndc_y);
    // </ID:Weather>

    // ---- maths every temporal feature needs ----
    // proj with a jitter added the way FSTAAJitter::apply adds it (clip x and y moved by the offset times w)
    static glm::dmat4 jittered(const glm::dmat4& proj, F64 ndc_x, F64 ndc_y);
    // this frame's eye space -> last frame's clip space (unjittered), in double: the view matrices hold
    // agent space positions, and the difference of two nearly equal cameras is what matters
    glm::dmat4 eyeToPrevClip() const;
};

#endif // FS_FRAMEDATA_H
