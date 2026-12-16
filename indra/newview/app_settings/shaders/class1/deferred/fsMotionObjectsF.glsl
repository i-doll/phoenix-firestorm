/**
 * @file fsMotionObjectsF.glsl
 * @brief FSRenderMotionVectorsObjects: the motion of the visible surface of a moving draw.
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

// Writes motion only where this draw is the surface the G-buffer kept: its eye depth matches the depth
// buffer's within a tolerance (no depth test, no depth attachment). Cut-out pixels of alpha-masked
// surfaces, and anything in front of or behind the draw, keep the camera motion written before.

out vec4 frag_color;
#ifdef FS_MVO_MASK_OUT
// FSMotionVectors::riggedAlphaMask, drawn with the motion: this layer's coverage into the mask target on attachment 1
// when it is attached (blended there only), nowhere otherwise
layout(location = 1) out vec4 fs_mask_out;
#endif

uniform sampler2D depthMap;
uniform vec2 fs_mvo_size;               // the depth's size
uniform mat4 fs_mvo_inv_depth_proj;     // inverse of the projection the depth was written with

in vec4 v_cur;
in vec4 v_prev;
in float v_eye_depth;

#ifdef FS_MVO_ALPHA
uniform sampler2D diffuseMap;
uniform float fs_mvo_alpha_factor;      // the material's base colour alpha (1 for legacy materials)
in vec2 vary_texcoord0;
in float vary_alpha;
#endif

#ifdef FS_MVO_IMPOSTOR
// An impostor card: where the picture is, at the depth the G-buffer gave it (impostorF.glsl): the card's, or with
// FSRenderImpostorDepth (fs_imp_depth.w > 0) the picture's own depth put back in front of or behind the card
uniform sampler2D diffuseMap;
uniform sampler2D fs_impostor_depth;
uniform vec4 fs_imp_depth;
in vec2 vary_texcoord0;
#endif

void main()
{
    float eye_depth = v_eye_depth;
#ifdef FS_MVO_IMPOSTOR
    if (texture(diffuseMap, vary_texcoord0).a < 0.01)
    {
        discard;
    }
    if (fs_imp_depth.w > 0.0)
    {
        float d = texture(fs_impostor_depth, vary_texcoord0).r;
#ifdef REVERSE_Z
        float imp_ndc = d;
#else
        float imp_ndc = 2.0 * d - 1.0;
#endif
        float z_capture = -fs_imp_depth.y / (imp_ndc + fs_imp_depth.x);
        eye_depth += clamp(-z_capture - fs_imp_depth.z, -4.0, 4.0);
    }
#endif
#ifdef FS_MVO_ALPHA
    // blended: where the texture is mostly opaque, the surface the eye sees moves with it. Rigged alpha down to almost
    // no alpha (FS_MVO_ALPHA_CUT, fsmotionobjects.cpp): the pixels it writes depth to
#ifndef FS_MVO_ALPHA_CUT
#define FS_MVO_ALPHA_CUT 0.5
#endif
    float fs_coverage = clamp(texture(diffuseMap, vary_texcoord0).a * vary_alpha * fs_mvo_alpha_factor, 0.0, 1.0);
    if (fs_coverage < FS_MVO_ALPHA_CUT)
    {
        discard;
    }
#endif
    float depth = texelFetch(depthMap, ivec2(gl_FragCoord.xy), 0).r;
#ifdef REVERSE_Z
    bool sky = depth <= 0.0;
    float ndc_z = depth;
#else
    bool sky = depth >= 1.0;
    float ndc_z = depth * 2.0 - 1.0;
#endif
    float stored = 1e30;
    if (!sky)
    {
        vec2 ndc_xy = gl_FragCoord.xy / fs_mvo_size * 2.0 - 1.0;
        vec4 q = fs_mvo_inv_depth_proj * vec4(ndc_xy, ndc_z, 1.0);
        stored = -q.z / q.w;
    }
    float tolerance = 0.01 + 0.002 * v_eye_depth;
#ifdef FS_MVO_ALPHA
    if (v_eye_depth > stored + tolerance)
    {
        discard;    // behind the opaque surface there
    }
#else
    // the G-buffer drew this triangle with other programs: allow for their rounding, not for another surface
    if (sky || abs(stored - eye_depth) > tolerance)
    {
        discard;
    }
#endif
    vec2 motion = vec2(0.0);
    if (v_cur.w > 1e-6 && v_prev.w > 1e-6)
    {
        motion = (v_prev.xy / v_prev.w - v_cur.xy / v_cur.w) * 0.5;
    }
#ifdef FS_MVO_MASK
    // FSMotionVectors::riggedAlphaMask: this layer's coverage, blended (ONE, ONE_MINUS_SRC_COLOR) into the layers' total
    frag_color = vec4(fs_coverage);
#else
    frag_color = vec4(motion, 0.0, 0.0);
#endif
#ifdef FS_MVO_MASK_OUT
    fs_mask_out = vec4(fs_coverage);
#endif
}
