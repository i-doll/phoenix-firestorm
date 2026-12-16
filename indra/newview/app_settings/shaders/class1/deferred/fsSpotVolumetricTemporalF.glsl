/**
 * @file fsSpotVolumetricTemporalF.glsl
 * @brief Blends the projector volumetric light with the last frames' (FSRenderSpotVolumetricTemporal)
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

// With the temporal option the march takes half the steps and moves their start offset every
// frame, so each frame samples between the last one's steps. Here each texel finds where its
// point along the view ray was last frame, takes the history there, keeps it within the range of
// this frame's neighbourhood (so a moving light or object doesn't leave a trail), and blends.
// The result is next frame's history, and what the composite filters up.

/*[EXTRA_CODE_HERE]*/

out vec4 frag_color;

in vec2 vary_fragcoord;

uniform sampler2D diffuseRect;      // this frame's march: rgb light, a distance marched to
uniform sampler2D specularRect;     // the resolved result of the last frame, same layout
uniform mat4 fs_vol_inv_proj;       // this frame's inverse projection
uniform mat4 fs_vol_reproject;      // this frame's camera space to last frame's clip space
uniform mat4 fs_vol_to_prev_view;   // this frame's camera space to last frame's camera space
uniform float fs_vol_history;       // weight of the history, 0 when there is none

const float SKY_DIST = 65000.0;

#ifdef FS_BICUBIC
vec4 fsCatmullRom(sampler2D tex, vec2 uv); // fsBicubicF.glsl, FSRenderBicubicUpsample
#endif

// A value that isn't a finite number would stay in the history for good (mix(x, NaN, 0) is NaN)
// and spread through the neighbourhood clamp. Such values are left out instead.
bool fsFinite4(vec4 v)
{
    return !(any(isnan(v)) || any(isinf(v)));
}

void main()
{
    ivec2 size = textureSize(diffuseRect, 0);
    ivec2 texel = ivec2(gl_FragCoord.xy);
    vec4 cur = texelFetch(diffuseRect, texel, 0);
    if (!fsFinite4(cur))
    {   // nothing usable this frame: dark, and at a distance no history matches
        frag_color = vec4(0.0);
        return;
    }

    if (fs_vol_history <= 0.0)
    {
        frag_color = cur;
        return;
    }

    // the neighbourhood's range of this frame's light
    vec3 lo = cur.rgb;
    vec3 hi = cur.rgb;
    for (int i = 0; i < 9; ++i)
    {
        if (i == 4)
        {
            continue;
        }
        ivec2 o = ivec2(i % 3, i / 3) - ivec2(1);
        vec3 n = texelFetch(diffuseRect, clamp(texel + o, ivec2(0), size - ivec2(1)), 0).rgb;
        if (!fsFinite4(vec4(n, 0.0)))
        {
            continue;
        }
        lo = min(lo, n);
        hi = max(hi, n);
    }

    // where this texel's point (the view ray at the distance it was marched to) was last frame
    vec2 tc = vary_fragcoord.xy;
    vec4 v = fs_vol_inv_proj * vec4(tc * 2.0 - 1.0, 1.0, 1.0);
    vec3 dir = normalize(v.xyz / v.w);
    float dist = min(cur.a, SKY_DIST);
    vec4 prev = fs_vol_reproject * vec4(dir * dist, 1.0);
    if (prev.w <= 0.0)
    {
        frag_color = cur;
        return;
    }
    vec2 prev_tc = prev.xy / prev.w * 0.5 + 0.5;
    if (any(lessThan(prev_tc, vec2(0.0))) || any(greaterThan(prev_tc, vec2(1.0))))
    {
        frag_color = cur;
        return;
    }

    // The history holds last frame's camera's distance to its surface: compared with that camera's distance to
    // this point, not this camera's, or walking toward a still wall threw its history away
    float prev_dist = dist < SKY_DIST ? length((fs_vol_to_prev_view * vec4(dir * dist, 1.0)).xyz) : cur.a;

    // The four history texels around the point, each tested against that distance on its own and
    // only the matching ones blended (bilinear weights, renormalised). Filtering the distances
    // first made a near and a far surface average to one that was never there, and history from
    // neither was taken at full weight across a depth edge.
    vec2 hp = prev_tc * vec2(size) - 0.5;
    ivec2 h0 = ivec2(floor(hp));
    vec2 f = hp - vec2(h0);
    vec3 sum = vec3(0.0);
    float wsum = 0.0;
    int matched = 0;
    for (int i = 0; i < 4; ++i)
    {
        ivec2 o = ivec2(i & 1, i >> 1);
        vec4 h = texelFetch(specularRect, clamp(h0 + o, ivec2(0), size - ivec2(1)), 0);
        if (!fsFinite4(h))
        {   // a bad history texel is no history
            continue;
        }
        float bw = (o.x == 1 ? f.x : 1.0 - f.x) * (o.y == 1 ? f.y : 1.0 - f.y);
        float rel = abs(h.a - prev_dist) / max(prev_dist, 0.1);
        float m = 1.0 - smoothstep(0.05, 0.2, rel);
        matched += m >= 1.0 ? 1 : 0;
        sum += h.rgb * (bw * m);
        wsum += bw * m;
    }
    if (wsum <= 1e-4)
    {   // the history saw another surface there (disocclusion): start over
        frag_color = cur;
        return;
    }
    vec3 hist_rgb = sum / wsum;
#ifdef FS_BICUBIC
    // a sharp history that doesn't blur a little more every frame, where all four texels are of
    // this surface (a cubic across a depth step would ring and mix the surfaces again)
    if (matched == 4)
    {
        vec3 sharp = fsCatmullRom(specularRect, prev_tc).rgb;
        hist_rgb = fsFinite4(vec4(sharp, 0.0)) ? sharp : hist_rgb;
    }
#endif
    // full weight where the matching texels carry the whole footprint, less where only a part
    // of it is this surface
    float w = fs_vol_history * wsum;

    vec3 clamped = clamp(hist_rgb, lo, hi);
    frag_color = vec4(w > 0.0 ? mix(cur.rgb, clamped, w) : cur.rgb, cur.a);
}
