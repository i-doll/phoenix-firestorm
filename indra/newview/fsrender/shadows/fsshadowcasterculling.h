/**
 * @file fsshadowcasterculling.h
 * @brief Sun shadow caster culling with a receiver mask (FSPerfShadowCasterCulling)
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

#ifndef FS_SHADOWCASTERCULLING_H
#define FS_SHADOWCASTERCULLING_H

#include "stdtypes.h"

#include <glm/mat4x4.hpp>

class LLCullResult;
class LLSpatialGroup;
class LLVector3;

// A sun shadow caster only matters if its shadow can fall on something the camera sees. After
// Bittner, Mattausch, Silvennoinen and Wimmer, "Shadow Caster Culling for Efficient Shadow Mapping"
// (I3D 2011), bounding volume receiver mask variant, on the CPU:
//
//  - beginUpdate takes the camera cull that ran right before generateSunShadow (every non-empty group
//    the main view draws this frame: objects, terrain, water, trees, grass, particles, and with a
//    margin avatars, animesh and spatial bridges, whose rigged meshes can reach past their bounds);
//  - buildCascade, for each sun cascade it is allowed for, clips those receivers to the cascade's slice
//    of the view and draws their light space rectangles into a 64x64 grid over the slice, each cell
//    keeping the depth of the receiver furthest from the light. The rectangles are widened by the reach
//    of the shadow filters (as the near cascade cull footprint in generateSunShadow is) and by a cell;
//  - culls (from LLOctreeCullShadow::processGroup, the parallel cascade cull jobs, and with the shared
//    union cull (RenderShadowCullMode 1) each cascade's bucketing of it) drops a static
//    object group whose light space box covers no cell with a receiver beyond the group's side nearest
//    the light: nothing it can shadow is in view.
//
// Only static object partitions are tested (volumes, trees and grass in the region octrees); terrain,
// avatars, animesh, attachments and moving objects always cast. The mask is only used for the main
// view's sun cascades and never where a map outlives the view it was culled for: not for reflection
// probes, snapshots and the avatar only passes, nor for
// the far cascades while the static far shadow cache or the far cascade throttle can keep their maps.
// Nor while sun rays, underwater rays or volumetric fog march the shadow maps through the air, or
// while GLTF scenes are drawn (they aren't in the octree).
namespace FSShadowCasterCulling
{
    // generateSunShadow, before the cascade loop. Gathers the receivers from main_cull; returns whether
    // the masks are used this update. far_cascades: whether cascades 2 and 3 may use them.
    bool beginUpdate(LLCullResult* main_cull, bool far_cascades);

    // generateSunShadow, once the cascade's light space view is final and before it is culled.
    // slice: the 8 agent space corners of the cascade's slice of the view; eye: the camera position
    // (cascade 0 also covers what is nearer than its slice); texel_size: the smallest texel of the
    // cascade's map; map_size: its larger side in texels; ortho_snapped: its texels are all that size.
    void buildCascade(S32 cascade, const glm::mat4& view, const LLVector3* slice, const LLVector3& eye,
                      F32 texel_size, U32 map_size, bool ortho_snapped);

    // The cascade the serial cull (LLOctreeCullShadow) tests against, -1 for none
    void setSerialCascade(S32 cascade);

    // True when the group's shadow can't reach a receiver in view and it is left out of the cascade.
    // Read only, safe on the cull worker threads while the main thread waits for them.
    bool culls(S32 cascade, LLSpatialGroup* group);
    bool cullsSerial(LLSpatialGroup* group);

    // generateSunShadow, after the cascades are drawn: drops the masks, logs the stats every 10 seconds
    void endUpdate();
}

#endif // FS_SHADOWCASTERCULLING_H
