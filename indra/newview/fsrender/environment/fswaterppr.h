/**
 * @file fswaterppr.h
 * @brief FSRenderWaterPPR: pixel-projected reflections of the scene in the water plane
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

#ifndef FS_WATERPPR_H
#define FS_WATERPPR_H

#include "llmath.h"

class LLGLSLShader;

// After Cichocki, "Optimized pixel-projected reflections for planar reflectors" (SIGGRAPH 2017 Advances,
// https://advances.realtimerendering.com/s2017/PixelProjectedReflectionsAC_v_1.92_withNotes.pdf).
//
// The water's screen-space reflection (LLPipeline::renderSSRWater, screenSpaceReflWaterF.glsl) normally marches a
// ray through the staged scene from every water pixel. The water is one known plane, so instead a compute pass
// (fsWaterPPRC.glsl) mirrors every pixel of the staged scene across it and records, for every pixel, which staged
// pixel it sees reflected. The water shader then reads its reflection with one lookup, fills small holes from its
// neighbours, and bends it by the waves (the deck's normal map approximation, checked against the depth). Where
// it finds nothing (off screen, the sky, a neighbouring region's water at another height) it falls back to the
// march, and past that to the probes, as before.
//
// Works in the staged scene's space, as the march does: last frame's colour and depth, last frame's view.
// Thin things (poles, railings) and contacts with the water reflect exactly, with no march and no thickness guess.
namespace FSWaterPPR
{
    // Before the water's SSR pass: when the setting is on, the driver can (OpenGL 4.3) and the staged scene is
    // there, builds this frame's table from depth_tex (width x height, the staged scene's depth) and the water
    // plane given in the staged view's space. False leaves the water to the march.
    bool build(U32 depth_tex, U32 width, U32 height, const F32 plane[4], const F32* proj, const F32* inv_proj);
    // While the water's SSR program is bound: its uniforms and the table on its texture unit (or off)
    void bindForWater(LLGLSLShader& shader);
    // After the water's SSR pass
    void unbind();

    // Every frame, before anything can skip the water's SSR pass: the images go once the setting is off (build
    // isn't reached when SSR, the probes or the water's program are off, or no water is in view)
    void releaseIfOff();
    void releaseGL();
}

#endif // FS_WATERPPR_H
