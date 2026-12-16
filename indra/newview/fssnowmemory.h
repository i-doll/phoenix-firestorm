/**
 * @file fssnowmemory.h
 * @brief Weather: lying snow, the memory of how deep the snow lies around the camera
 *
 * $LicenseInfo:firstyear=2026:license=fsviewerlgpl$
 * Phoenix Firestorm Viewer Source Code
 * Copyright (C) 2026, Trish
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

#ifndef FS_SNOWMEMORY_H
#define FS_SNOWMEMORY_H

#include "llrendertarget.h"
#include "llsingleton.h"

#include <boost/signals2.hpp>

class LLGLSLShader;

// A square around the camera, the roof map's own (FSShelterMap: 80 m), of 256 x 256 cells that
// remember how deep the snow lies on each place (fsSnowMemoryF.glsl). Two RG32F targets used in
// turn: r the depth (0..1), g the surface height (agent z) it lies on, or -1e9 for none yet. The
// heights are 32 bit floats: a half float would round them to 0.5 m above 512 m, past the 0.3 m test.
//
// The corner sits on a grid of whole cells in global coordinates and moves when the roof map
// re-centres, so a region crossing only shifts it. A teleport clears it. It is drawn once a frame
// for the main view, after the roof map, while lying snow is on and there is snow or it snows;
// otherwise it is released. Without a roof map it is not drawn and holds.
//
// In a shader (after bindUniforms):
//   uniform sampler2D fs_snow_mem;    // r depth, g surface height; bilinear, clamped
//   uniform vec4 fs_snow_mem_xform;   // xy: the corner (agent space), z: the side (m), w: 1 when valid
//   // Only r may be taken from a filtered sample: g holds -1e9 where a cell has no surface, which
//   // bilinear filtering blends into its neighbours. Read g with texelFetch.
//   // w stays 1 while the roof map is gone (the memory holds): also gate on fs_shelter_range.y > 0.
//   uniform float fs_snow_general;    // the general level (beyond the memory)
//   vec2 uv = (pos_agent.xy - fs_snow_mem_xform.xy) / fs_snow_mem_xform.z;
class FSSnowMemory : public LLSingleton<FSSnowMemory>
{
    LLSINGLETON_EMPTY_CTOR(FSSnowMemory);

public:
    static constexpr S32 RES = 256; // cells across
    // Once a frame, right after FSShelterMap::render. Not in cube snapshots.
    void update(F32 dt);

    // The latest memory, nullptr when there is none
    LLRenderTarget* current();

    // fs_snow_mem on unit (its own: the roof map takes another, so the caller picks both), fs_snow_mem_xform and
    // fs_snow_general. Without a memory, or with no unit left (logged once), the valid flag is 0.
    void bindUniforms(LLGLSLShader& shader, S32 unit);

    // The GL buffers (weather off, context loss, shader reload); new cells when next drawn.
    void release();

    // Forget every cell (a teleport, "Fill snow now"): next drawn, each starts over from the general level x its share
    void clearCells() { mValid = false; }

private:
    LLRenderTarget mMaps[2];
    S32 mCurrent = 0;    // the map holding the latest state
    bool mValid = false; // mMaps[mCurrent] holds a state for the corner below
    bool mFailed = false; // allocation failed: not tried again until released
    F64 mCell = 0.0;     // cell size, metres
    S64 mCornerX = 0;    // corner, in whole cells of global coordinates
    S64 mCornerY = 0;
    boost::signals2::scoped_connection mTeleport;
};

#endif // FS_SNOWMEMORY_H
