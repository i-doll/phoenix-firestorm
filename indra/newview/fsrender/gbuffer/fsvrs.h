/**
 * @file fsvrs.h
 * @brief Variable rate shading of the main view's G-buffer pass (FSRenderVRS)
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

#ifndef FS_VRS_H
#define FS_VRS_H

#include "stdtypes.h"

class LLRenderTarget;

// Variable rate shading through GL_NV_shading_rate_image (NVIDIA Turing and newer).
//
// At the end of each main view frame, renderFinalize() calls buildRateImage() with the
// post-processed colour and the depth of that frame. Two small passes turn them into an R8UI
// image with one texel per shading rate tile (16x16 pixels on current hardware): low contrast
// tiles, the sky and tiles blurred by depth of field get coarse rates (2x1, 1x2, 2x2, and for
// the sky and strong blur up to 4x4), anything with an edge stays at 1x1. The next frame's
// G-buffer pass is shaded with it: display() wraps the main camera's renderGeomDeferred() in
// beginGBuffer() / endGBuffer(). With FSRenderVRSLighting the full screen lighting passes follow,
// with the image lowered to full rate wherever a coarse block would span two surfaces.
//
// Never used for snapshots, reflection probes, mirrors, shadows, post passes, the UI or HUDs,
// nor when the G-buffer is not the size the image was built for (dynamic resolution steps,
// window resizes): such frames render at full rate.
//
// With FSRenderVRS off, or without the extension, every entry point returns after a cached
// bool read.
class FSVRS
{
public:
    // display(), around the main camera's renderGeomDeferred().
    static void beginGBuffer(bool for_snapshot);
    static void endGBuffer();
    // <FS:Trish> Weather: inside the G-buffer pass, around a draw that must be shaded at full rate (deep snow: its
    // per pixel discards would be taken at a coarse block's centre, outside the triangle, and leave dashed holes along
    // its edges). True when coarse shading was on and is now off; resumeGBuffer() then turns it back on.
    static bool pauseGBuffer();
    static void resumeGBuffer();
    // </FS:Trish>

    // renderFinalize(), after depth of field: builds next frame's shading rate image.
    static void buildRateImage(LLRenderTarget* color, LLRenderTarget* depth);

    // LLPipeline::releaseGLBuffers(): frees the GL objects.
    static void releaseGL();

    // FSRenderVRSRiggedAlpha: LLDrawPoolAlpha::renderAlpha, around a rigged colour pass of the main view. True
    // when the pass is now shaded at one invocation per 2x2 pixels (a uniform rate image, independent of
    // FSRenderVRS and its adaptive image); endRiggedAlpha then restores full rate. Never nested in the G-buffer
    // pass, never for HUDs, impostors, probes, mirrors or snapshots.
    static bool beginRiggedAlpha();
    static void endRiggedAlpha();

    // FSRenderVRSLighting: the main view's full screen lighting passes (sun shadow / AO, sun and sky,
    // haze, batched spotlights) shaded with this frame's rate image, lowered where a coarse block would
    // span two surfaces in the G-buffer (fsVRSLightF.glsl). prepareLighting() builds that image from the
    // current depth and normals: once before the deferred lighting, again before the haze (the forward
    // pools have drawn into the depth by then). It saves and restores the framebuffer and viewport, and
    // must not be called while a program is bound for drawing.
    static void prepareLighting();
    // Around one pass's draws. True when the pass is now shaded coarsely; then endLighting() must follow
    // before anything else draws. False for anything but the main view, or when target, the bound
    // framebuffer and the rate image differ in size (probes, shadows, half resolution targets,
    // dynamic resolution steps), or prepareLighting() did not run this frame.
    static bool beginLighting(const LLRenderTarget& target);
    static void endLighting();
};

// FSVRS::beginLighting() / endLighting() for one scope, so no early return leaves coarse shading on
class FSVRSLightingScope
{
public:
    explicit FSVRSLightingScope(const LLRenderTarget& target) : mOn(FSVRS::beginLighting(target)) {}
    ~FSVRSLightingScope()
    {
        if (mOn)
        {
            FSVRS::endLighting();
        }
    }
    FSVRSLightingScope(const FSVRSLightingScope&) = delete;
    FSVRSLightingScope& operator=(const FSVRSLightingScope&) = delete;

private:
    bool mOn;
};

#endif // FS_VRS_H
