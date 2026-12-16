/**
 * @file fspuddleripples.h
 * @brief Weather: puddle trails, ripples on the rain's puddles where avatars step and objects pass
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

#ifndef FS_PUDDLERIPPLES_H
#define FS_PUDDLERIPPLES_H

#include "stdtypes.h"

class LLGLSLShader;
class LLRenderTarget;
class LLVertexBuffer;

// Weather: ripples on the rain's puddles (FSWeatherPuddleTrails). A second copy of the water ripple
// simulation (fsWaterRippleSimF.glsl built with FS_WATER_RIPPLE_PUDDLE) on a fine grid around the
// camera, where non-puddle cells and steps in the surface are walls.
namespace FSPuddleRipples
{
    // The simulation program is built: FSWeather::loaded() and FSWeatherPuddleTrails
    // (FSWeatherPuddles is checked each frame, so the puddles coming and going never rebuild it)
    bool wanted();

    // Builds the simulation program while wanted() at a shader level of 3 or more (the roof map's
    // helpers are class3 only), otherwise unloads it. 0: unload.
    void loadShaders(S32 shader_level);

    // Once a frame for the main view, after the roof map is drawn and the avatars are posed: gathers the
    // feet and moving objects in puddles, steps the simulation, and releases the maps 6 s after the last
    // source or at once when the weather, the puddles or the option stop. Two RGBA32F maps of 512 x 512
    // cells of 5 cm, allocated at the first source.
    void update(LLVertexBuffer* screen_triangle);

    // The map holding the latest state (r height, g height a step earlier, a the cell's surface agent z,
    // -1e9 for a wall), or nullptr while idle
    LLRenderTarget* map();

    // fs_puddle_ripple_map on unit, fs_puddle_ripple_rect: xy the grid's corner (agent space), z its side
    // (25.6 m), w 1. Without a map w is 0 and the sampler names the depth map's unit.
    void bind(LLGLSLShader& shader, S32 unit);

    // The GL buffers and every track (context loss, shader reload, the feature off)
    void release();
}

#endif // FS_PUDDLERIPPLES_H
