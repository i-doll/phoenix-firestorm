/**
 * @file fstemporalfilter.h
 * @brief FSTemporalFilter: a screen-space effect blended with its own reprojected history.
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

#ifndef FS_TEMPORALFILTER_H
#define FS_TEMPORALFILTER_H

#include "llrendertarget.h"

class LLPipeline;

// One per effect, main view only. apply() blends the effect's result this frame with its own history
// (fsTemporalFilterF.glsl): reprojected through the motion vectors when they were made this frame, else through
// the camera; clamped to this frame's neighbourhood; dropped where the history saw another surface. The result
// stays in the filter (texture()) as the next frame's history. A frame without a usable history (the first, a
// teleport or cut, a resize, a frame the effect skipped) starts it over from the current result.
// Every user registers a lifecycle (FSRenderLifecycle) that calls release() and unloadProgram().
class FSTemporalFilter
{
public:
    explicit FSTemporalFilter(const char* name) : mName(name) {}

    // current: the effect's texture this frame, sampled at level 0, of size width x height. weight: how much
    // of the history to keep (0.9 is about ten frames). clamp: how far past the neighbourhood's range the
    // history may go (0.25 suits noisy effects). flags: the MODE_ bits below. False when it couldn't run: the
    // caller keeps current.
    enum : U32
    {
        // current is at half the depth buffer's size and each of its texels was made from the nearest depth of its
        // 2x2 block of pixels (the half size contact shadows): the point and its motion vector are taken from that
        // same pixel, and its move applied to the texel's own centre in the history
        MODE_NEAREST_OF_BLOCK = 1,
        // rgb is a colour multiplied by alpha (the reflections: compressed colour times confidence). The history is
        // clamped as a confidence and a colour, not as four separate numbers, so their ratio stays a colour the
        // reader can divide back out
        MODE_PREMULTIPLIED = 2,
    };
    bool apply(LLPipeline& pipe, U32 current, U32 width, U32 height, U32 format, F32 weight, F32 clamp = 0.25f,
               U32 flags = 0);

    // The result of the last apply() (this frame's when it returned true)
    U32 texture() const;
    U32 width() const { return mWidth; }
    U32 height() const { return mHeight; }

    void release();
    static void unloadProgram();    // shaders reloaded: built again on the next apply()
    static bool enabled();          // FSRenderTemporalFilter

private:
    const char* mName;
    LLRenderTarget mHistory[2];     // colour, view depth
    U32 mIndex = 0;                 // the one written last
    U32 mWidth = 0;
    U32 mHeight = 0;
    U32 mFormat = 0;
    U32 mFrame = 0;                 // FSFrameData::mFrame of the last apply
};

#endif // FS_TEMPORALFILTER_H
