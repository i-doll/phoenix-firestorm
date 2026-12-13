/**
 * @file fsframedata.cpp
 * @brief What one frame of the main view is rendered with (see fsframedata.h).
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

#include "llviewerprecompiledheaders.h"

#include "fsrender/core/fsframedata.h"

#include "fsrender/budget/fsdynamicresolution.h"
#include "llrender.h"
#include "llrendertarget.h"
#include "llviewercamera.h"
#include "llviewerdisplay.h"    // gTeleportDisplay
#include "llviewerwindow.h"
#include "pipeline.h"

#include "glm/gtc/matrix_inverse.hpp"

extern bool gShiftFrame;
extern bool gSnapshot;
extern bool gCubeSnapshot;

namespace
{
    FSFrameData sFrame;
}

// static
const FSFrameData& FSFrameData::get()
{
    return sFrame;
}

// static
void FSFrameData::beginFrame(const LLRenderTarget& screen, bool for_snapshot)
{
    FSFrameData& f = sFrame;
    if (for_snapshot || gSnapshot)
    {
        // a snapshot leaves the main view's history as it was: the next frame goes on from the last one
        f.mActive = false;
        // <ID:Weather>
        f.mSnapshot = true;
        f.mSnapshotCameraTaken = false;
        f.mSnapshotCamera.mOrigin = LLViewerCamera::getInstance()->getOrigin();
        // </ID:Weather>
        return;
    }
    f.mSnapshot = false; // <ID:Weather/>

    // last frame's camera becomes the previous one (only if last frame drew the main view)
    if (f.mCameraTaken)
    {
        f.mPrevCamera = f.mCamera;
        f.mHasPrevCamera = true;
    }
    f.mPrevJitterX = f.mJitterX;
    f.mPrevJitterY = f.mJitterY;
    f.mJitterX = f.mJitterY = 0.f;
    f.mCameraTaken = false;
    f.mActive = true;
    ++f.mFrame;

    // Teleports, region crossings (the agent origin the matrices are relative to moves) and camera cuts:
    // last frame's picture is of somewhere else. The origin is read here, before culling, as FSTAA did.
    const LLVector3 origin = LLViewerCamera::getInstance()->getOrigin();
    f.mOriginShifted = gShiftFrame;
    f.mCameraCut = gTeleportDisplay || dist_vec(origin, f.mPrevCamera.mOrigin) > CAMERA_CUT_METRES;
    f.mCamera.mOrigin = origin;

    const U32 width = screen.getWidth();
    const U32 height = screen.getHeight();
    f.mResized = width != f.mRenderWidth || height != f.mRenderHeight;
    f.mRenderWidth = width;
    f.mRenderHeight = height;
    f.mOutputWidth = gViewerWindow ? (U32)gViewerWindow->getWorldViewWidthRaw() : width;
    f.mOutputHeight = gViewerWindow ? (U32)gViewerWindow->getWorldViewHeightRaw() : height;
    f.mRenderScale = FSDynamicResolution::getScale();

    f.mHistoryValid = f.mHasPrevCamera && !f.mOriginShifted && !f.mCameraCut && !f.mResized;
}

// static
void FSFrameData::setJitter(F32 ndc_x, F32 ndc_y)
{
    sFrame.mJitterX = ndc_x;
    sFrame.mJitterY = ndc_y;
}

// static
void FSFrameData::captureCamera()
{
    FSFrameData& f = sFrame;
    // <ID:Weather>
    if (!f.mActive && f.mSnapshot && !f.mSnapshotCameraTaken)
    {
        f.mSnapshotCamera.mView = get_current_modelview();
        f.mSnapshotCamera.mProj = get_current_projection();
        f.mSnapshotCameraTaken = true;
        return;
    }
    // </ID:Weather>
    if (!f.mActive || f.mCameraTaken)
    {
        return;
    }
    // the C++ side's matrices stay unjittered: this is the camera as culling saw it
    f.mCamera.mView = get_current_modelview();
    f.mCamera.mProj = get_current_projection();
    f.mCameraTaken = true;
}

// static
bool FSFrameData::isScenePass()
{
    return !gCubeSnapshot && !LLPipeline::sShadowRender && !LLPipeline::sReflectionRender
        && !LLPipeline::sImpostorRender && !LLPipeline::sRenderingHUDs;
}

// static
bool FSFrameData::isMainView(const LLPipeline& pipe, const LLCamera& camera)
{
    return &camera == LLViewerCamera::getInstance() && pipe.mRT == &pipe.mMainRT && isScenePass() &&
           !LLPipeline::isAvatarOnlyRender();
}

// <ID:Weather>
// static
bool FSFrameData::isSnapshotView(const LLPipeline& pipe)
{
    return sFrame.mSnapshot && gSnapshot && pipe.mRT == &pipe.mMainRT && isScenePass() && !LLPipeline::isAvatarOnlyRender();
}

// static
const FSFrameData::Camera* FSFrameData::viewCamera()
{
    const FSFrameData& f = sFrame;
    if (f.mActive)
    {
        return f.mCameraTaken ? &f.mCamera : nullptr;
    }
    return f.mSnapshot && f.mSnapshotCameraTaken ? &f.mSnapshotCamera : nullptr;
}

// static
void FSFrameData::viewJitter(F32& ndc_x, F32& ndc_y)
{
    ndc_x = sFrame.mActive ? sFrame.mJitterX : 0.f;
    ndc_y = sFrame.mActive ? sFrame.mJitterY : 0.f;
}
// </ID:Weather>

// static
glm::dmat4 FSFrameData::jittered(const glm::dmat4& proj, F64 ndc_x, F64 ndc_y)
{
    glm::dmat4 j = proj;
    for (int c = 0; c < 4; ++c)
    {
        j[c][0] += ndc_x * proj[c][3];
        j[c][1] += ndc_y * proj[c][3];
    }
    return j;
}

glm::dmat4 FSFrameData::eyeToPrevClip() const
{
    return glm::dmat4(mPrevCamera.mProj) * glm::dmat4(mPrevCamera.mView) * glm::inverse(glm::dmat4(mCamera.mView));
}
