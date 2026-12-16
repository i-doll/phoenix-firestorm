/**
 * @file fsdeepsnow.h
 * @brief Weather: deep snow, a raised layer of lying snow around the user's avatar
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

#ifndef FS_DEEPSNOW_H
#define FS_DEEPSNOW_H

#include "fsweathermath.h"
#include "llrendertarget.h"
#include "llsingleton.h"
#include "v3math.h"
#include "v4math.h"

class LLCamera;
class LLGLSLShader;

// Deep snow: real geometry, a square grid around the camera (fsweather::deepSnowGrid: N by FSWeatherQuality; the detail
// range, where the cells are finest, by FSWeatherDeepSnowRange up to 35 m), on out to the far reach (the roof map's edge,
// about 40 m, or with the far roof map the range itself, up to 200 m) on coarser extension rings
// (fsweather::deepSnowExtension), fading to the flat cover before it ends, so no edge shows near the user. Past the near
// roof map the nodes take their surface from the far roof map (FSShelterMap's far map, fsDeepSnowUtilF.glsl
// fs_far_surface) and the general snow level; the edge field and the trails are the near map's only. Raised above the roof map's top surface by the lying snow and
// pressed down by the trail map, drawn into the G-buffer opaque, PBR or legacy as the surface under each pixel is
// written (a copy of the G-buffer's normal target, taken just before the draw, holds that surface's flag). Two passes a
// frame:
//   update(): the edge field (two full-screen draws at the roof map's size into R16F targets, fsDeepSnowNodeF.glsl passes
//     0 and 1: where the layer must end per roof map texel, then the smoothed signed distance to it, world-fixed as the
//     map's texels are), then the node pass, once a frame right after FSSnowTrails::render in display() (its inputs, the roof map,
//     snow memory and trail map, are drawn there; and it runs outside the G-buffer pass, whose shading rate image
//     would coarsen a full-screen pass into a small target). One full-screen draw into an (N+1)^2 RGBA32F target,
//     one texel per grid node (fsDeepSnowNodeF.glsl): r the height above the surface (-1: invalid), g the surface
//     (agent z), b, a the surface's slope dz/dx, dz/dy.
//   render(): the grid, at the end of LLPipeline::renderGeomDeferred, one glDrawArrays of N x N x 6 vertices with
//     no vertex buffer (fsDeepSnowV.glsl, fsDeepSnowF.glsl). Main view only: never in shadows, the roof map, cube
//     snapshots, reflections or impostors. N + 2 x the extension cells per side (at most about 320 at high quality).
//     With carving (FSWeatherDeepSnowCarve, high weather quality only) the grid is drawn by gFSDeepSnowCarveProgram:
//     out to the trails' range (FSSnowTrails::range, both trail levels) its fragments carve the prints per pixel against
//     the trail map and write their depth, and the node pass leaves the prints out there (fs_deep_carve). Ideas from
//     i-doll's weather work (https://github.com/i-doll/phoenix-firestorm, feat/weather), done our own way.
// Runs while weather, lying snow and FSWeatherDeepSnow are on, snow lies, the roof map and snow memory are valid,
// the avatar is in the world and the G-buffer's normals are HDR (the deep snow mark needs their precision).
// Otherwise nothing is drawn, and with a setting off nothing is allocated.
//
// In a shader (after bindUniforms):
//   uniform vec4 fs_deep_rect;  // xy: the grid's centre (agent space), z: its far reach (half side, m), w: 1 when drawn
//                               // this frame, 0 otherwise
//   uniform vec4 fs_deep_maps;  // the square inside both the roof map and the snow memory: xy min, xy max (agent space)
//   uniform vec4 fs_deep_far;   // the far roof map's square: xy min, xy max (agent space); z <= x for none
//   uniform vec4 fs_deep_lattice; // where the nodes lie: N/2, the centre's phase per axis, the fine cell (m)
//   uniform vec2 fs_deep_extent;  // the extension nodes each side past N/2, the far reach (m)
//   The pixels it drew carry the deep snow mark in the G-buffer flag (fs_deep_snow_mark, fsDeepSnowUtilF.glsl).
class FSDeepSnow : public LLSingleton<FSDeepSnow>
{
    LLSINGLETON_EMPTY_CTOR(FSDeepSnow);

public:
    // The node pass, once a frame from display() for the main view
    void update();
    // The grid into the bound G-buffer, from renderGeomDeferred; a no-op unless update() drew the nodes this frame
    void render(LLCamera& camera);
    // The grid was drawn into this frame's G-buffer
    bool active() const;
    // fs_deep_rect, fs_deep_maps, fs_deep_lattice
    void bindUniforms(LLGLSLShader& shader);
    // fs_deep_lattice and fs_deep_extent (fsDeepSnowUtilF.glsl): where the nodes lie (fs_deep_node_xy, fs_deep_metric_cell)
    void bindLattice(LLGLSLShader& shader) const;
    // The GL objects (a setting off, context loss); allocated when next drawn
    void release();

private:
    // Copies the bound G-buffer's normal target (attachment 2) to mBelow; false without a copy this frame
    bool copyBelow();
    // fs_deep_carve (fsDeepSnowUtilF.glsl): the camera and the carving's fade, or w 0 with carving off
    void bindCarve(LLGLSLShader& shader) const;

    LLRenderTarget mNodes;
    LLRenderTarget mEnd;       // the edge field's mask, one texel per roof map texel (R16F, 1 where the layer ends)
    LLRenderTarget mEdge;      // the edge field, the signed distance (m) to the layer's end (R16F, read bilinearly)
    LLRenderTarget mBelow;     // the G-buffer's normal target before the grid draw: each pixel's flag below the layer
    U32 mVAO = 0;              // empty: the grid's vertices come from gl_VertexID
    bool mFailed = false;      // allocation failed: not tried again until released
    fsweather::DeepSnowGrid mGrid { 0, 0.f };
    S32 mExtension = 0;        // nodes each side past N/2 (fsweather::deepSnowExtension)
    F32 mOuter = 0.f;          // the far reach (m): the grid's half side, and the rim fade's scale
    LLVector3 mCentre;         // agent space as of the node pass, snapped to whole fine cells in global coordinates
    S32 mPhase[2] { 0, 0 };    // the centre's global fine cell index mod 256, per axis (fsweather::deepSnowPhase)
    LLVector4 mMaps;           // agent space, as of the node pass
    LLVector4 mFar;            // the far roof map's square (xy min, xy max, agent space) as of the node pass; all 0: none
    U32 mNodesFrame = 0;       // gFrameCount of the last node pass, 0 for none
    U32 mDrawnFrame = 0;       // gFrameCount of the last grid draw, 0 for none
    bool mCarve = false;       // the last node pass left the near prints to the carving grid draw
    // FSPerfDeepSnowNodeRate: what the last bake was placed by (all bytes set: compared whole), and when it ran
    struct NodeKey
    {
        F32 mGeom[16] {};
        U32 mSerial[4] {};
    };
    NodeKey mNodesKey;
    F64 mNodesBaked = 0.0;
};

#endif // FS_DEEPSNOW_H
