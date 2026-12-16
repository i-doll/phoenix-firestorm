/**
 * @file fsLensFlarePrepareF.glsl
 * @brief High quality lens flare (FSRenderLensFlareHQ): the lights' flare parameters, once per frame
 *
 * $LicenseInfo:firstyear=2026&license=fsviewerlgpl$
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

// Every pixel of the lens effects pass took the same light records, the same exposure and worked
// out the same positions and strengths from them. This pass does that once, into an 8 x 2 float
// target the lens effects pass reads in place of the selected lights (fsLensFlareSelectF):
//   row 0: xy the light's place in screen heights around the frame centre, z its eased strength
//          after exposure, w 1 for a light, 0 for an empty slot
//   row 1: the light's colour, as the select pass kept it
// The expressions are those fsLensEffectsF.glsl used per pixel, so the values match it exactly.

/*[EXTRA_CODE_HERE]*/

out vec4 frag_color;

uniform sampler2D bloomMap;     // the lights kept, 8 x 2: row 0 uv, strength; row 1 colour
uniform sampler2D exposureMap;
uniform float exposure;         // RenderExposure, as the tone mapper clamps it
uniform vec2 screen_res;        // the lens effects pass's target

// Under a sub-pixel camera jitter (FSR, TAA) a small light, a glint of the sun on a surface most of all, was
// found a pixel off and brighter or dimmer every frame, so its flare and spikes shook. With fs_flare_history.x
// set, each light is matched to the nearest light of last frame's output (sceneMap, this pass's own): a move
// of up to about a pixel is eased, a larger one followed at once; a new light fades in, and a light missing
// this frame fades out where it was, in a slot no light took. x: how much of last frame's strength a light
// keeps (0 turns history off); y and z: where the easing of the place starts and ends (screen heights); w how
// much of last frame's place a still light keeps. Strength is smoothed harder than place: a glint smaller than
// a pixel lights more or fewer pixels, or none, from one jitter step to the next.
uniform sampler2D sceneMap;
uniform vec4 fs_flare_history;
// How far a light may have moved and still be last frame's (screen heights): past the easing's end its place is
// followed at once, but its strength carries on. Matched only within 4 pixels, a lamp moving faster came back as a
// new light every frame, at a tenth of its strength, while its last place faded out in a spare slot: a trail of
// still flares behind it. Each of last frame's lights goes to one light at most.
uniform float fs_flare_match;

const int KEEP = 8;

vec4 currentLight(int i, float aspect, float scale)
{
    vec4 light = texelFetch(bloomMap, ivec2(i, 0), 0);
    if (light.z <= 0.0)
    {
        return vec4(0.0);
    }
    // Strength after exposure, eased so a huge neon sign is not a hundred times a lamp
    float e = light.z * scale;
    float a = e / (e + 2000.0);
    return vec4((light.xy - 0.5) * vec2(aspect, 1.0), a, 1.0);
}

void main()
{
    ivec2 texel = ivec2(gl_FragCoord.xy);
    int k = texel.x;
    float aspect = screen_res.x / max(screen_res.y, 1.0);
    // The exposure map is 1 x 1, so the explicit level reads what the lens pass's texture() did
    float scale = max(exposure * textureLod(exposureMap, vec2(0.5), 0.0).r, 1e-4);

    if (fs_flare_history.x <= 0.0)
    {
        frag_color = texel.y != 0 ? texelFetch(bloomMap, ivec2(k, 1), 0) : currentLight(k, aspect, scale);
        return;
    }

    // Every slot works out the whole matching, so the colour row agrees with the light row
    vec4 cur[KEEP];
    vec4 prev[KEEP];
    int match[KEEP];
    bool used[KEEP];
    for (int i = 0; i < KEEP; ++i)
    {
        cur[i] = currentLight(i, aspect, scale);
        prev[i] = texelFetch(sceneMap, ivec2(i, 0), 0);
        used[i] = false;
    }
    for (int i = 0; i < KEEP; ++i)
    {
        match[i] = -1;
    }
    // Twice: first only the lights within the easing's reach (still or barely moving, the same light for certain),
    // then the rest by the wide search. In one pass a brighter new light ranked first took a still lamp's slot from
    // under it, and the lamp started over at a tenth of its strength.
    for (int pass = 0; pass < 2; ++pass)
    {
        float reach = pass == 0 ? fs_flare_history.z : max(fs_flare_match, fs_flare_history.z);
        for (int i = 0; i < KEEP; ++i)
        {
            if (cur[i].w <= 0.0 || match[i] >= 0)
            {
                continue;
            }
            float best = reach;
            vec3 cur_colour = texelFetch(bloomMap, ivec2(i, 1), 0).rgb;
            for (int j = 0; j < KEEP; ++j)
            {
                float d = distance(cur[i].xy, prev[j].xy);
                // the wide search only between lights of about the same colour (each scaled to its brightest channel)
                bool same_colour = pass == 0 || distance(cur_colour, texelFetch(sceneMap, ivec2(j, 1), 0).rgb) < 0.5;
                if (prev[j].w > 0.0 && !used[j] && d < best && same_colour)
                {
                    best = d;
                    match[i] = j;
                }
            }
            if (match[i] >= 0)
            {
                used[match[i]] = true;
            }
        }
    }

    if (cur[k].w > 0.0)
    {
        if (texel.y != 0)
        {
            frag_color = texelFetch(bloomMap, ivec2(k, 1), 0);
            return;
        }
        vec4 result = cur[k];
        int j = match[k];
        if (j >= 0)
        {
            float d = distance(cur[k].xy, prev[j].xy);
            float keep = fs_flare_history.w * (1.0 - smoothstep(fs_flare_history.y, fs_flare_history.z, d));
            result.xy = mix(cur[k].xy, prev[j].xy, keep);
            result.z = mix(cur[k].z, prev[j].z, fs_flare_history.x);
        }
        else
        {
            result.z *= 1.0 - fs_flare_history.x; // new: fades in
        }
        frag_color = result;
        return;
    }

    // An empty slot: the n-th last frame light no light matched, n this slot's place among the empty ones
    int n = 0;
    for (int i = 0; i < k; ++i)
    {
        n += cur[i].w > 0.0 ? 0 : 1;
    }
    vec4 result = vec4(0.0);
    int colour_slot = -1;
    for (int j = 0; j < KEEP; ++j)
    {
        if (prev[j].w > 0.0 && !used[j])
        {
            if (n == 0)
            {
                float a = prev[j].z * fs_flare_history.x; // fades out
                if (a > 0.002)
                {
                    result = vec4(prev[j].xy, a, 1.0);
                    colour_slot = j;
                }
                break;
            }
            --n;
        }
    }
    if (texel.y != 0)
    {
        frag_color = colour_slot >= 0 ? texelFetch(sceneMap, ivec2(colour_slot, 1), 0) : vec4(0.0);
        return;
    }
    frag_color = result;
}
