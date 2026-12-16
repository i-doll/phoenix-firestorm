/**
 * @file fsTemporalFilterF.glsl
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

/*[EXTRA_CODE_HERE]*/

// One effect's result this frame (fs_tf_current) blended with what this pass wrote last frame, found where this
// pixel's point was then: through the motion vectors where they were made this frame (moving objects and avatars
// included), else through the camera alone. The history is kept within this frame's 3x3 neighbourhood (widened a
// little, so noise doesn't throw it away), and dropped where it saw another surface (its stored view depth against
// the depth this point had last frame) or lies off screen. Writes the result and this pixel's view depth: the next
// frame's history.
// The history is read as the 2x2 texels around that point, each kept only where it saw the same surface,
// with a depth tolerance that grows with the surface's slope across a texel: a single blended texel at a grazing
// angle or far away came back with a depth a few percent off and the whole history was dropped, so the effect's
// frame-to-frame changes (caustics' landing spots, reflections' rays) showed as jitter there.

out vec4 frag_data[2];

in vec2 vary_fragcoord;

uniform sampler2D fs_tf_current;
uniform sampler2D fs_tf_history;
uniform sampler2D fs_tf_history_z;      // view depth (metres) the history was written for
uniform sampler2D fs_tf_motion;         // RG16F, last frame's UV - this frame's
uniform int fs_tf_use_motion;
uniform mat4 fs_tf_eye_to_prev_clip;    // this frame's eye space -> last frame's clip space, unjittered
uniform float fs_tf_weight;             // the history's weight, 0 without one
uniform float fs_tf_clamp;              // how far past the neighbourhood's range the history may go, as a fraction of it
uniform vec2 fs_tf_prev_jitter;         // last frame's jitter in texture coordinates: where its jittered grid had a point
uniform vec2 fs_tf_cur_jitter;          // this frame's, 0 when it isn't jittered: the point at tc sits at tc - it unjittered
// FSTemporalFilter::MODE_ bits.
// 1: fs_tf_current is at half the depth buffer's size, each texel made from the nearest depth of its 2x2 block of
// pixels (the half size contact shadows): the point and its motion vector come from that pixel, not whichever pixel
// tc lands on, which at an edge was the background behind the thing the texel was traced for. Its move is then
// applied to the texel's own centre, where the history texels sit.
// 2: rgb is a colour times alpha (the reflections: compressed colour times confidence, divided back out by the
// reader). Clamping the four numbers apart broke that ratio: a reflection leaving the screen clamped its confidence
// toward zero while its colour stayed, and the reader's division made a flash several times brighter than the hit.
uniform int fs_tf_mode;
uniform sampler2D depthMap;             // the depth getDepth reads, for the block's pixels

float getDepth(vec2 pos_screen);
vec4 getPositionWithDepth(vec2 pos_screen, float depth);

bool fs_finite(vec4 v)
{
    return !(any(isnan(v)) || any(isinf(v)));
}

void main()
{
    vec2 tc = vary_fragcoord.xy;
    ivec2 size = textureSize(fs_tf_current, 0);
    ivec2 texel = clamp(ivec2(tc * vec2(size)), ivec2(0), size - 1);
    vec2 fs_tc_shift = vec2(0.0);   // from the point's pixel to the texel's centre, mode 1
    if ((fs_tf_mode & 1) != 0)
    {
        // the pixel of the block the downsample kept (fsScreenSpaceShadowsDownC.glsl: the nearest, edges repeated)
        ivec2 dsize = textureSize(depthMap, 0);
        ivec2 best = min(texel * 2, dsize - 1);
        float best_d = texelFetch(depthMap, best, 0).r;
        for (int k = 1; k < 4; ++k)
        {
            ivec2 q = min(texel * 2 + ivec2(k & 1, k >> 1), dsize - 1);
            float d = texelFetch(depthMap, q, 0).r;
#ifdef REVERSE_Z
            if (d > best_d)     // reversed: larger is nearer
#else
            if (d < best_d)
#endif
            {
                best = q;
                best_d = d;
            }
        }
        vec2 tc_best = (vec2(best) + 0.5) / vec2(dsize);
        fs_tc_shift = (vec2(texel) + 0.5) / vec2(size) - tc_best;
        tc = tc_best;
    }
    vec4 cur = texelFetch(fs_tf_current, texel, 0);
    if (!fs_finite(cur))
    {
        cur = vec4(0.0);
    }
    vec3 pos = getPositionWithDepth(tc, getDepth(tc)).xyz;
    float z = -pos.z;

    vec4 lo = cur;
    vec4 hi = cur;
    // mode 2: the range of the neighbourhood's colours divided by their alpha, where there is some, and the
    // brightest of them (compressed colours stay below a luminance of 1, which the reader divides by 1 - it)
    const vec3 fs_lum = vec3(0.2126, 0.7152, 0.0722);
    bool premul = (fs_tf_mode & 2) != 0;
    vec3 lo_c = vec3(1e9);
    vec3 hi_c = vec3(-1e9);
    float hi_l = 0.0;
    for (int i = 0; i < 9; ++i)
    {
        vec4 n = i == 4 ? cur : texelFetch(fs_tf_current, clamp(texel + ivec2(i % 3, i / 3) - 1, ivec2(0), size - 1), 0);
        if (i != 4 && fs_finite(n))
        {
            lo = min(lo, n);
            hi = max(hi, n);
        }
        if (premul && n.a > 0.01 && fs_finite(n))
        {
            vec3 c = n.rgb / n.a;
            lo_c = min(lo_c, c);
            hi_c = max(hi_c, c);
            hi_l = max(hi_l, dot(c, fs_lum));
        }
    }

    vec4 result = cur;
    // how much the view depth changes across one of this target's texels here (the surface's slope)
    // A step of more than a quarter of the depth is a silhouette, another surface beside this one, not its slope:
    // across a pole or an avatar's edge the jump to the background set a tolerance that let the background's
    // history in at full weight (reflections, caustics and contact shadows trailing moving things)
    float fs_dz = max(abs(dFdx(z)), abs(dFdy(z)));
    fs_dz = fs_dz < 0.25 * z ? fs_dz : 0.0;
    if (fs_tf_weight > 0.0 && z > 0.0)
    {
        vec4 prev_clip = fs_tf_eye_to_prev_clip * vec4(pos, 1.0);
        vec2 prev_tc = prev_clip.w > 0.0 ? prev_clip.xy / prev_clip.w * 0.5 + 0.5 : vec2(-1.0);
        float prev_z = prev_clip.w;     // the camera's view depth of this point last frame
        if (fs_tf_use_motion != 0)
        {
            // Nearest texel: a filtered read blends an edge's vector with the background's, and the blend
            // matches neither surface, which beat the depth check below at moving silhouettes
            ivec2 msize = textureSize(fs_tf_motion, 0);
            vec2 mv = texelFetch(fs_tf_motion, clamp(ivec2(tc * vec2(msize)), ivec2(0), msize - 1), 0).rg;
            vec2 by_motion = tc - fs_tf_cur_jitter + mv;   // motion vectors are between unjittered positions
            // where the object moved on its own, its depth then isn't known: this frame's stands in
            if (length((by_motion - prev_tc) * vec2(size)) > 0.25) // in pixels on both axes
            {
                prev_z = z;
            }
            prev_tc = by_motion;
        }
        prev_tc += fs_tf_prev_jitter + fs_tc_shift;
        if (all(greaterThanEqual(prev_tc, vec2(0.0))) && all(lessThanEqual(prev_tc, vec2(1.0))))
        {
            // the four texels around it, by their bilinear share and whether they saw this surface
            //vec4 hist = texture(fs_tf_history, prev_tc);
            //float hist_z = texture(fs_tf_history_z, prev_tc).r;
            //float rel = abs(hist_z - prev_z) / max(prev_z, 0.1);
            //float w = fs_tf_weight * (1.0 - smoothstep(0.03, 0.12, rel));
            float tol = 0.03 + 2.0 * fs_dz / max(prev_z, 0.1);
            vec2 hp = prev_tc * vec2(size) - 0.5;
            vec2 hp0 = floor(hp);
            vec2 hf = hp - hp0;
            vec4 hsum = vec4(0.0);
            float hw = 0.0;
            for (int k = 0; k < 4; ++k)
            {
                ivec2 o = ivec2(k & 1, k >> 1);
                ivec2 ht = clamp(ivec2(hp0) + o, ivec2(0), size - 1);
                float tz = texelFetch(fs_tf_history_z, ht, 0).r;
                vec4 th = texelFetch(fs_tf_history, ht, 0);
                if (tz <= 0.0 || !fs_finite(th))
                {
                    continue;
                }
                vec2 tent = mix(vec2(1.0) - hf, hf, vec2(o));
                float trel = abs(tz - prev_z) / max(prev_z, 0.1);
                float tw = tent.x * tent.y * (1.0 - smoothstep(tol, tol * 4.0, trel));
                hsum += tw * th;
                hw += tw;
            }
            vec4 hist = hw > 1e-4 ? hsum / hw : vec4(0.0);
            float hist_z = hw > 0.05 ? 1.0 : 0.0;
            float w = fs_tf_weight * smoothstep(0.05, 0.5, hw);
            if (hist_z > 0.0 && w > 0.0 && fs_finite(hist))
            {
                vec4 margin = (hi - lo) * fs_tf_clamp + vec4(0.002);
                if (premul)
                {
                    // the confidence clamped, the colour kept with it: where the neighbourhood has none the
                    // history only fades, as one number
                    float a = max(clamp(hist.a, lo.a - margin.a, hi.a + margin.a), 0.0);
                    vec3 c = hist.a > 1e-4 ? hist.rgb / hist.a : vec3(0.0);
                    if (hi_c.x >= lo_c.x)
                    {
                        vec3 cm = (hi_c - lo_c) * fs_tf_clamp + vec3(0.002);
                        c = clamp(c, lo_c - cm, hi_c + cm);
                        float l = dot(c, fs_lum);
                        float l_max = min(hi_l + 0.02, 0.98);
                        c *= l > l_max ? l_max / l : 1.0;
                    }
                    hist = vec4(max(c, vec3(0.0)) * a, a);
                }
                else
                {
                    hist = clamp(hist, lo - margin, hi + margin);
                }
                result = mix(cur, hist, w);
            }
        }
    }
    frag_data[0] = max(result, vec4(0.0));
    frag_data[1] = vec4(z, 0.0, 0.0, 1.0);
}
