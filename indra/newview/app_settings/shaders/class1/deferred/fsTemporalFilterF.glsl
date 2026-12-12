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
// <FS:Trish> The history is read as the 2x2 texels around that point, each kept only where it saw the same surface,
// with a depth tolerance that grows with the surface's slope across a texel: a single blended texel at a grazing
// angle or far away came back with a depth a few percent off and the whole history was dropped, so the effect's
// frame-to-frame changes (caustics' landing spots, reflections' rays) showed as jitter there. </FS:Trish>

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
    vec4 cur = texelFetch(fs_tf_current, texel, 0);
    if (!fs_finite(cur))
    {
        cur = vec4(0.0);
    }
    vec3 pos = getPositionWithDepth(tc, getDepth(tc)).xyz;
    float z = -pos.z;

    vec4 lo = cur;
    vec4 hi = cur;
    for (int i = 0; i < 9; ++i)
    {
        if (i == 4)
        {
            continue;
        }
        vec4 n = texelFetch(fs_tf_current, clamp(texel + ivec2(i % 3, i / 3) - 1, ivec2(0), size - 1), 0);
        if (fs_finite(n))
        {
            lo = min(lo, n);
            hi = max(hi, n);
        }
    }

    vec4 result = cur;
    // <FS:Trish> how much the view depth changes across one of this target's texels here (the surface's slope)
    float fs_dz = max(abs(dFdx(z)), abs(dFdy(z)));
    // </FS:Trish>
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
        prev_tc += fs_tf_prev_jitter;
        if (all(greaterThanEqual(prev_tc, vec2(0.0))) && all(lessThanEqual(prev_tc, vec2(1.0))))
        {
            // <FS:Trish> the four texels around it, by their bilinear share and whether they saw this surface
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
            // </FS:Trish>
            if (hist_z > 0.0 && w > 0.0 && fs_finite(hist))
            {
                vec4 margin = (hi - lo) * fs_tf_clamp + vec4(0.002);
                hist = clamp(hist, lo - margin, hi + margin);
                result = mix(cur, hist, w);
            }
        }
    }
    frag_data[0] = max(result, vec4(0.0));
    frag_data[1] = vec4(z, 0.0, 0.0, 1.0);
}
