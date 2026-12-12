/**
 * @file fsMotionVectorsC.glsl
 * @brief FSRenderMotionVectors: the motion of each pixel's surface since the last frame, from the camera.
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

// Built with "#version 430 core" and REVERSE_Z when reverse-Z is on (fsmotionvectors.cpp).
//
// Output, per pixel: previous UV - current UV, in 0..1 texture units, GL texture space (+y up), unjittered:
// the convention FSR 3.1 takes (fsr3gl), and what TAA-like reprojection wants. The surface is found from this
// frame's depth with the projection it was drawn with (jitter and depth convention included), then projected
// twice: with this frame's unjittered projection (where it is, without the jitter) and with last frame's
// unjittered camera (where it was). Everything here moves only with the camera; moving objects and avatars
// are drawn over this later (their own motion). The sky is a direction: only the camera's rotation moves it.
//
// FS_MV_WATER (a second program, run before the forward passes, fsmotionvectors.cpp): the water is drawn after the
// G-buffer, so it isn't in this depth, and its pixels got the motion of the ground or sky under them. Where the
// water plane lies in front of the surface found (or the pixel is sky) and the pixel still holds that surface's
// camera motion (no moving object or blended draw wrote its own), the point on the water is projected instead.

layout(local_size_x = 8, local_size_y = 8) in;

#ifdef FS_MV_WATER
layout(binding = 0, rg16f) uniform image2D fs_mv_out;
#else
layout(binding = 0, rg16f) uniform writeonly image2D fs_mv_out;
#endif
uniform sampler2D depthMap;

uniform ivec2 fs_mv_size;
uniform mat4 fs_mv_inv_depth_proj;      // inverse of the projection the depth was written with
uniform mat4 fs_mv_proj;                // this frame's projection, unjittered (only x, y and w are used)
uniform mat4 fs_mv_eye_to_prev_clip;    // this frame's eye space -> last frame's clip space, unjittered
uniform int fs_mv_valid;                // 0: no previous camera, all zero
#ifdef FS_MV_WATER
uniform vec4 fs_mv_water_plane;         // the water surface in this frame's eye space: dot(xyz, p) + w = 0
#endif

// previous UV - current UV of an eye space point (w = 0: a direction)
vec2 fsMotionOf(vec4 eye)
{
    vec4 cur = fs_mv_proj * eye;
    vec4 prev = fs_mv_eye_to_prev_clip * eye;
    if (cur.w > 1e-6 && prev.w > 1e-6)  // behind last frame's camera: no motion that means anything
    {
        return (prev.xy / prev.w - cur.xy / cur.w) * 0.5;
    }
    return vec2(0.0);
}

void main()
{
    ivec2 p = ivec2(gl_GlobalInvocationID.xy);
    if (p.x >= fs_mv_size.x || p.y >= fs_mv_size.y)
    {
        return;
    }
    if (fs_mv_valid == 0)
    {
#ifndef FS_MV_WATER
        imageStore(fs_mv_out, p, vec4(0.0));
#endif
        return;
    }

    float depth = texelFetch(depthMap, p, 0).r;
    vec2 ndc_xy = (vec2(p) + 0.5) / vec2(fs_mv_size) * 2.0 - 1.0;
#ifdef REVERSE_Z
    bool sky = depth <= 0.0;
    float ndc_z = depth;
#else
    bool sky = depth >= 1.0;
    float ndc_z = depth * 2.0 - 1.0;
#endif

    vec4 eye;
    if (sky)
    {
        // any point on the pixel's line of sight, as a direction
        vec4 q = fs_mv_inv_depth_proj * vec4(ndc_xy, 0.5, 1.0);
        eye = vec4(q.xyz / q.w, 0.0);
    }
    else
    {
        vec4 q = fs_mv_inv_depth_proj * vec4(ndc_xy, ndc_z, 1.0);
        eye = vec4(q.xyz / q.w, 1.0);
    }

#ifdef FS_MV_WATER
    // the line of sight from the eye (the origin) through eye.xyz meets the water at t: before the surface found
    // (t < 1), or anywhere ahead for the sky
    float facing = dot(fs_mv_water_plane.xyz, eye.xyz);
    if (abs(facing) < 1e-8)
    {
        return;
    }
    float t = -fs_mv_water_plane.w / facing;
    if (t <= 0.0 || (!sky && t >= 1.0))
    {
        return;
    }
    // only where the camera pass's value is still there: RG16F keeps about 11 bits, so compare loosely
    vec2 ground = fsMotionOf(eye);
    vec2 stored = imageLoad(fs_mv_out, p).xy;
    vec2 diff = abs(stored - ground);
    float tolerance = 1e-5 + 2e-3 * max(abs(ground.x), abs(ground.y));
    if (max(diff.x, diff.y) > tolerance)
    {
        return;
    }
    imageStore(fs_mv_out, p, vec4(fsMotionOf(vec4(eye.xyz * t, 1.0)), 0.0, 0.0));
#else
    imageStore(fs_mv_out, p, vec4(fsMotionOf(eye), 0.0, 0.0));
#endif
}
