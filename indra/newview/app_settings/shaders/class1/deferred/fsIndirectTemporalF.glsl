/**
 * @file fsIndirectTemporalF.glsl
 * @brief Blends the half-resolution bent normals and indirect light with the last frames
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

// fsIndirectHalfF.glsl takes two slices with a new rotation every frame, so a single frame is
// noisy. Here each texel first averages its 3x3 neighbours on the same surface (by depth), then
// finds where its point was last frame and blends with the history there, kept within the range
// of this frame's neighbourhood (so a light switched off doesn't linger) and dropped where the
// history saw another surface. The result is the next frame's history and what the lighting pass
// upsamples.
//
// The bent normal offsets are view-space vectors: the history's are turned from last frame's
// camera to this one's before blending.
//
// Less flicker: the history is read as the 2x2 texels around the point's last position, each kept only
// where it saw the same surface (bilateral), so a silhouette or a sloped surface no longer resets the whole texel
// whenever its blended depth drifts. Each texel also counts the frames it has held still (the bent target's alpha,
// which nothing else reads): a fresh one takes the new frame at 1/n, a settled one at 1/FS_IND_MAX_FRAMES, so
// disocclusions converge quickly and stable areas average longer than a fixed weight did. A history the clamp
// pulled far is counted as nearly new, so a light switched on or off still follows within a few frames.

/*[EXTRA_CODE_HERE]*/

out vec4 frag_data[2];

in vec2 vary_fragcoord;

uniform sampler2D fs_indirect_gi;           // this frame: rgb light, a view depth
uniform sampler2D fs_indirect_bent;         // this frame: xyz bend, a view depth
uniform sampler2D fs_indirect_gi_history;   // the last frame's result, same layout
uniform sampler2D fs_indirect_bent_history;
uniform mat4 fs_ind_inv_proj;               // this frame's inverse projection
uniform mat4 fs_ind_to_prev_view;           // this frame's camera space to last frame's
uniform mat4 fs_ind_proj;                   // last frame's projection (a zoom changes it)
uniform vec2 fs_ind_full_res;               // the full-resolution screen this half-resolution grid was taken from
uniform float fs_ind_history;               // the largest weight of the history, 0 when there is none
uniform int fs_ind_fixed;                   // 1: the walk's fixed 4x4 pattern (no TAA or FSR), filtered 5x5
// FSRenderTemporalFilter: the motion vectors (RG16F, last frame's UV - this frame's), where they were made
// this frame: a moving avatar or vehicle finds its own history instead of what stood behind it
uniform sampler2D fs_ind_motion;
uniform int fs_ind_use_motion;
uniform vec2 fs_ind_prev_jitter;            // last frame's jitter less this frame's, in texture coordinates (TAA, FSR)

#define FS_IND_MAX_FRAMES 16.0

// A value that isn't a finite number (a zero-length normalize upstream, or garbage read from a
// texture) would stay in the history for good, mix(x, NaN, 0) being NaN still, and spread through
// the neighbourhood averages. Such values are left out instead.
bool fsFinite4(vec4 v)
{
    return !(any(isnan(v)) || any(isinf(v)));
}

void main()
{
    ivec2 size = textureSize(fs_indirect_gi, 0);
    ivec2 texel = ivec2(gl_FragCoord.xy);
    vec4 gi_c = texelFetch(fs_indirect_gi, texel, 0);
    vec4 bend_c = texelFetch(fs_indirect_bent, texel, 0);
    float z = gi_c.a;
    // The view depth's change across a texel is taken below from the axis neighbours on the same side as the
    // smallest step: a quad derivative across a silhouette took the whole jump, and the tolerance it set let the
    // background's history in at full weight (bent normals and light trailing along edges)
    //float fs_dz = max(abs(dFdx(z)), abs(dFdy(z)));
    float fs_dzx = 1e9;
    float fs_dzy = 1e9;

    if (z <= 0.0 || !fsFinite4(gi_c))
    {
        frag_data[0] = vec4(0);
        frag_data[1] = vec4(0);
        return;
    }

    // 3x3 average over the same surface, and the range of the neighbourhood's light
    float inv_tol = 1.0 / (0.02 + 0.02 * z);
    vec3 gi_sum = vec3(0);
    vec3 bend_sum = vec3(0);
    float w_sum = 0.0;
    vec3 lo = gi_c.rgb;
    vec3 hi = gi_c.rgb;
    // 3x3, or 5x5 over the walk's fixed 4x4 pattern; the centre (i == centre) counts twice
    int span = fs_ind_fixed != 0 ? 5 : 3;
    int centre = (span * span) / 2;
    for (int i = 0; i < span * span; ++i)
    {
        ivec2 o = ivec2(i % span, i / span) - ivec2(span / 2);
        ivec2 t = clamp(texel + o, ivec2(0), size - ivec2(1));
        vec4 g = texelFetch(fs_indirect_gi, t, 0);
        if (g.a <= 0.0)
        {
            continue;
        }
        vec4 b = texelFetch(fs_indirect_bent, t, 0);
        if (!fsFinite4(g) || !fsFinite4(b))
        {
            continue;
        }
        // A neighbour more than a quarter of the depth away is another surface, not this one's slope: on a thin
        // pole or strand with the background on both sides it set a tolerance that let the background's history in
        float fs_step = abs(g.a - z);
        if (fs_step < 0.25 * z)
        {
            if (o.y == 0 && abs(o.x) == 1)
            {
                fs_dzx = min(fs_dzx, fs_step);
            }
            else if (o.x == 0 && abs(o.y) == 1)
            {
                fs_dzy = min(fs_dzy, fs_step);
            }
        }
        float rel = abs(g.a - z) * inv_tol;
        float w = (i == centre ? 2.0 : 1.0) / (1.0 + rel * rel * 4.0);
        gi_sum += w * g.rgb;
        bend_sum += w * b.xyz;
        w_sum += w;
        if (rel < 1.0)
        {
            lo = min(lo, g.rgb);
            hi = max(hi, g.rgb);
        }
    }
    float fs_dz = max(fs_dzx < 1e8 ? fs_dzx : 0.0, fs_dzy < 1e8 ? fs_dzy : 0.0);
    vec3 gi = gi_sum / max(w_sum, 1e-4);
    vec3 bend = bend_sum / max(w_sum, 1e-4);

    float w_hist = 0.0;
    vec4 gi_h = vec4(0);
    vec3 bend_h = vec3(0);
    float frames_h = 0.0;   // how many frames the history had held still
    if (fs_ind_history > 0.0)
    {
        // this texel's point, then where it was last frame
        // The full-resolution pixel the walk took this texel from (fsIndirectHalfF.glsl: texel * 2), not the
        // middle of the 2x2 block: the point, and the motion vector read below, are that pixel's
        //vec2 tc = vary_fragcoord.xy;
        vec2 tc = (vec2(min(texel * 2, ivec2(fs_ind_full_res) - 1)) + 0.5) / fs_ind_full_res;
        vec4 r = fs_ind_inv_proj * vec4(tc * 2.0 - 1.0, 1.0, 1.0);
        vec3 ray = r.xyz / r.w;
        vec3 pos = ray * (z / max(-ray.z, 1e-6));
        vec4 prev_view = fs_ind_to_prev_view * vec4(pos, 1.0);
        vec4 prev = fs_ind_proj * prev_view;
        if (prev.w > 0.0)
        {
            vec2 prev_tc = prev.xy / prev.w * 0.5 + 0.5;
            // FSRenderTemporalFilter: through the motion vectors where they differ from the camera's motion
            // (the object moved on its own); its depth then isn't known, so this frame's stands in for the test below
            float fs_prev_z = -prev_view.z;
            if (fs_ind_use_motion != 0)
            {
                // nearest texel: a filtered read blends an edge's vector with the background's
                ivec2 msize = textureSize(fs_ind_motion, 0);
                vec2 by_motion = tc + texelFetch(fs_ind_motion, clamp(ivec2(tc * vec2(msize)), ivec2(0), msize - 1), 0).rg;
                if (length((by_motion - prev_tc) * vec2(size)) > 0.25) // in texels on both axes
                {
                    prev_tc = by_motion;
                    fs_prev_z = z;
                }
            }
            prev_tc += fs_ind_prev_jitter;  // this frame's jitter off, last frame's grid on
            if (all(greaterThanEqual(prev_tc, vec2(0.0))) && all(lessThanEqual(prev_tc, vec2(1.0))))
            {
                // the four texels around it, each by its bilinear share and by whether it saw this surface
                // (a texel of another surface, a disocclusion, adds nothing; with none left the history starts over)
                float prev_z = fs_prev_z; // FSRenderTemporalFilter
                // the tolerance grows with the surface's slope across a texel (grazing and far surfaces)
                float tol = 0.03 + 2.0 * fs_dz / max(prev_z, 0.1);
                // each history texel's point is its full-resolution pixel's (above), half a full pixel past the
                // half-resolution texel's corner
                //vec2 p = prev_tc * vec2(size) - 0.5;
                vec2 p = (prev_tc * fs_ind_full_res - 0.5) * 0.5;
                vec2 p0 = floor(p);
                vec2 f = p - p0;
                ivec2 hmax = textureSize(fs_indirect_gi_history, 0) - ivec2(1);
                vec4 gi_sum = vec4(0);
                vec4 bend_sum = vec4(0);
                float sum_w = 0.0;
                for (int i = 0; i < 4; ++i)
                {
                    ivec2 o = ivec2(i & 1, i >> 1);
                    ivec2 t = clamp(ivec2(p0) + o, ivec2(0), hmax);
                    vec4 g = texelFetch(fs_indirect_gi_history, t, 0);
                    vec4 b = texelFetch(fs_indirect_bent_history, t, 0);
                    if (g.a <= 0.0 || !fsFinite4(g) || !fsFinite4(b))
                    {
                        continue;
                    }
                    vec2 tent = mix(vec2(1.0) - f, f, vec2(o));
                    float rel = abs(g.a - prev_z) / max(prev_z, 0.1);
                    float w = tent.x * tent.y * (1.0 - smoothstep(tol, tol * 4.0, rel));
                    gi_sum += w * g;
                    bend_sum += w * b;
                    sum_w += w;
                }
                if (sum_w > 0.05)
                {
                    gi_h = gi_sum / sum_w;
                    vec4 b = bend_sum / sum_w;
                    // last frame's camera space to this one's: the inverse of the rotation above
                    bend_h = transpose(mat3(fs_ind_to_prev_view)) * b.xyz;
                    // a history only partly of this surface counts as younger
                    frames_h = b.a * smoothstep(0.05, 0.5, sum_w);
                    w_hist = 1.0;
                }
            }
        }
    }

    // the neighbourhood range widened a little: with this much noise a strict clamp throws away
    // most of the history
    vec3 margin = (hi - lo) * 0.25 + vec3(0.002);
    vec3 gi_hist = clamp(gi_h.rgb, lo - margin, hi + margin);

    // the history's weight from its age: 1 - 1/n, n the frames it held still counting this one, at most
    // FS_IND_MAX_FRAMES and fs_ind_history. A history the clamp moved a lot (the light changed) counts as young again.
    float frames = 1.0;
    if (w_hist > 0.0)
    {
        float moved = length(gi_hist - gi_h.rgb) / (length(gi_h.rgb) + 0.01);
        frames_h = mix(frames_h, min(frames_h, 2.0), smoothstep(0.1, 0.5, moved));
        frames = min(frames_h + 1.0, FS_IND_MAX_FRAMES);
        w_hist = min(1.0 - 1.0 / frames, fs_ind_history);
    }

    // Without history weight the history isn't touched at all, whatever it holds
    frag_data[0] = vec4(max(w_hist > 0.0 ? mix(gi, gi_hist, w_hist) : gi, vec3(0.0)), z);
    frag_data[1] = vec4(w_hist > 0.0 ? mix(bend, bend_h, w_hist) : bend, frames); // a: frames held still
}
