/**
 * @file class3/deferred/screenSpaceReflWaterF.glsl
 *
 * $LicenseInfo:firstyear=2007&license=viewerlgpl$
 * Second Life Viewer Source Code
 * Copyright (C) 2007, Linden Research, Inc.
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
 * Linden Research, Inc., 945 Battery Street, San Francisco, CA  94111  USA
 * $/LicenseInfo$
 */

/*[EXTRA_CODE_HERE]*/

out vec4 frag_color;

uniform sampler2D bumpMap;
uniform sampler2D bumpMap2;
uniform float     blend_factor;
uniform vec3      normScale;
uniform float     blurMultiplier;
uniform vec2      screen_res;
uniform mat4      projection_matrix;

in vec4 refCoord;
in vec4 littleWave;
in vec4 view;
in vec3 vary_position;
in vec3 vary_normal;
in vec3 vary_tangent;

float tapScreenSpaceReflection(int totalSamples, vec2 tc, vec3 viewPos, vec3 n, inout vec4 collectedColor, sampler2D source, float glossiness);

uniform sampler2D sceneMap;

// <FS:Trish> FSRenderWaterPPR (fswaterppr.cpp, fsWaterPPRC.glsl): pixel-projected reflections, after Cichocki,
// "Optimized pixel-projected reflections for planar reflectors" (SIGGRAPH 2017 Advances). A table built this
// frame names, for every pixel of the staged scene, the staged pixel it sees mirrored in the water plane, so the
// reflection is one lookup instead of a march. Everything here is in the staged scene's space (last frame's view,
// colour and depth), as the march's is.
uniform float fs_water_ppr;         // 1 when this frame's table is bound
uniform vec4 fs_ppr_plane;          // the water plane in the staged view's space, n . x + d = 0
uniform vec2 fs_ppr_size;           // the table's (and the staged scene's) size in pixels
uniform sampler2D sceneDepth;
uniform mat4 inv_modelview_delta;
uniform float maxZDepth;
vec4 getPositionWithDepth(vec2 pos_screen, float depth);
float calculateEdgeFade(vec2 screenPos);
// screenSpaceReflUtil.glsl: last frame's projection, which the staged scene and the table were made with
vec4 fsSSRProject(vec3 pos);
vec4 fsSSRScenePosition(vec2 tc, float depth);
uniform vec2 ssrJitterOffset;       // screenSpaceReflUtil.glsl's: to where the staged scene's jitter put the point
#if __VERSION__ >= 420
layout(binding = 46) uniform usampler2D fs_ppr_source;     // the unit fswaterppr.cpp binds it on

const uint FS_PPR_NONE = 0xFFFFFFFFu;

// The offset from pixel p to the staged pixel it sees reflected, false for none
bool fsPPRFetch(ivec2 p, ivec2 size, out ivec2 offset)
{
    if (any(lessThan(p, ivec2(0))) || any(greaterThanEqual(p, size)))
    {
        return false;
    }
    uint v = texelFetch(fs_ppr_source, p, 0).r;
    if (v == FS_PPR_NONE)
    {
        return false;
    }
    offset = ivec2(int(v & 0xFFFFu), int(v >> 16)) - p;
    return true;
}

// pos in the staged view's space; false behind or at the staged camera, where the division turns the point around
bool fsPPRProject(vec3 pos, out vec2 uv)
{
    vec4 clip = fsSSRProject(pos);
    uv = vec2(-1.0);
    if (clip.w <= 1e-4)
    {
        return false;
    }
    uv = clip.xy / clip.w * 0.5 + 0.5 + ssrJitterOffset;
    return true;
}

// The water's reflection from the table, as tapScreenSpaceReflection writes it (colour compressed and weighted by
// its fade, the fade in alpha). False sends the pixel to the march: no table, another region's water at another
// height, or nothing reflected here or next to it.
bool fsPPRReflection(vec3 viewPos, vec3 waveNormal, out vec4 result)
{
    result = vec4(0.0);
    if (fs_water_ppr <= 0.0)
    {
        return false;
    }
    vec3 pos = (inv_modelview_delta * vec4(viewPos, 1.0)).xyz;
    if (abs(dot(fs_ppr_plane.xyz, pos) + fs_ppr_plane.w) > 0.25)
    {
        return false;
    }
    if (-pos.z > maxZDepth)
    {
        return false;
    }
    ivec2 size = ivec2(fs_ppr_size);
    // off the staged view (behind its camera, or past its edge as the camera turned): the march decides, the hole
    // filling below would otherwise take a neighbour's offset from outside the table
    vec2 uv;
    if (!fsPPRProject(pos, uv) || any(lessThan(uv, vec2(0.0))) || any(greaterThanEqual(uv, vec2(1.0))))
    {
        return false;
    }
    ivec2 p = ivec2(floor(uv * fs_ppr_size));

    // Holes (Cichocki's hole patching): where no pixel landed, or where a neighbour sees something much nearer
    // the plane (a smaller offset; the far object that landed here shows through a gap of the near one), use
    // the neighbour's offset from this pixel.
    // Lengths compared squared: 0.5625 is 0.75 squared
    ivec2 best = ivec2(0);
    float best_len2 = 1e18;
    bool have = fsPPRFetch(p, size, best);
    if (have)
    {
        vec2 b = vec2(best);
        best_len2 = dot(b, b);
    }
    for (int y = -1; y <= 1; ++y)
    {
        for (int x = -1; x <= 1; ++x)
        {
            ivec2 off;
            if ((x != 0 || y != 0) && fsPPRFetch(p + ivec2(x, y), size, off))
            {
                vec2 o = vec2(off);
                float len2 = dot(o, o);
                if (len2 < (have ? 0.5625 : 1.0) * best_len2)
                {
                    best = off;
                    best_len2 = len2;
                    if (!have)
                    {
                        have = true;
                    }
                }
            }
        }
    }
    if (!have)
    {
        return false;
    }

    // The flat reflection
    vec2 src_uv = (vec2(clamp(p + best, ivec2(0), size - 1)) + 0.5) / fs_ppr_size;
    vec3 src_pos = fsSSRScenePosition(src_uv, textureLod(sceneDepth, src_uv, 0.0).r).xyz;
    float flat_dist = length(src_pos - pos);

    // The waves (the deck's normal map approximation): the reflection bent by the wave normal, as far again as
    // the flat one reached. Kept only where the scene there lies about that far (no nearer object in front of
    // it, no gap behind); the flat reflection otherwise.
    vec2 out_uv = src_uv;
    vec3 n = normalize(mat3(inv_modelview_delta) * waveNormal);
    vec3 bent = pos + reflect(normalize(pos), n) * flat_dist;
    if (bent.z < -1e-3)
    {
        vec2 bent_uv;
        if (fsPPRProject(bent, bent_uv) && all(greaterThan(bent_uv, vec2(0.0))) && all(lessThan(bent_uv, vec2(1.0))))
        {
            vec3 found = fsSSRScenePosition(bent_uv, textureLod(sceneDepth, bent_uv, 0.0).r).xyz;
            if (abs(found.z - bent.z) < 0.1 * max(flat_dist, 1.0))
            {
                out_uv = bent_uv;
            }
        }
    }

    float fade = calculateEdgeFade(out_uv);
    fade *= 1.0 - smoothstep(maxZDepth * 0.8, maxZDepth, -src_pos.z);
    if (fade <= 0.001)
    {
        return false;
    }
    vec3 c = textureLod(sceneMap, out_uv, 0.0).rgb;
    c /= 1.0 + dot(c, vec3(0.2126, 0.7152, 0.0722));   // as the march compresses its hits for the mips
    result = vec4(c * fade, fade);
    return true;
}
#else
bool fsPPRReflection(vec3 viewPos, vec3 waveNormal, out vec4 result)
{
    result = vec4(0.0);
    return false;
}
#endif
// </FS:Trish>

vec3 BlendNormal(vec3 bump1, vec3 bump2)
{
    return mix(bump1, bump2, blend_factor);
}

void main()
{
    vec3 vN = vary_normal;
    vec3 vT = vary_tangent;
    vec3 vB = cross(vN, vT);

    // Generate wave normals (same as waterF.glsl)
    vec2 bigwave = vec2(refCoord.w, view.w);

    vec3 wave1_a = texture(bumpMap, bigwave).xyz * 2.0 - 1.0;
    vec3 wave2_a = texture(bumpMap, littleWave.xy).xyz * 2.0 - 1.0;
    vec3 wave3_a = texture(bumpMap, littleWave.zw).xyz * 2.0 - 1.0;

    vec3 wave1_b = texture(bumpMap2, bigwave).xyz * 2.0 - 1.0;
    vec3 wave2_b = texture(bumpMap2, littleWave.xy).xyz * 2.0 - 1.0;
    vec3 wave3_b = texture(bumpMap2, littleWave.zw).xyz * 2.0 - 1.0;

    vec3 wave1 = BlendNormal(wave1_a, wave1_b);
    vec3 wave2 = BlendNormal(wave2_a, wave2_b);
    vec3 wave3 = BlendNormal(wave3_a, wave3_b);

    vec3 wavef = (wave1 + wave2 * 0.4 + wave3 * 0.6) * 0.5;

    // Same IBL normal computation as waterF.glsl
    vec3 wave_ibl = wavef * normScale;
    wave_ibl.z *= 2.0;
    wave_ibl = normalize(wave_ibl.x * vT + wave_ibl.y * vB + wave_ibl.z * vN);

    // Water glossiness (same as waterF.glsl)
    float perceptualRoughness = blurMultiplier * blurMultiplier;
    float glossiness = 1.0 - perceptualRoughness;

    // Derive tc from view-space position via projection rather than
    // gl_FragCoord / screen_res.  screen_res is the deferred buffer size,
    // but this shader may render into a reduced-resolution SSR buffer whose
    // viewport (and thus gl_FragCoord) is smaller, causing an off-centre
    // vignette and incorrect screen-edge fade.
    vec4 projPos = projection_matrix * vec4(vary_position, 1.0);
    vec2 tc = (projPos.xy / projPos.w) * 0.5 + 0.5;

    vec4 ssrColor = vec4(0.0);
    // <FS:Trish> FSRenderWaterPPR: the projected reflection, the march where it has none
    //tapScreenSpaceReflection(1, tc, vary_position, wave_ibl, ssrColor, sceneMap, glossiness);
    if (!fsPPRReflection(vary_position, wave_ibl, ssrColor))
    {
        tapScreenSpaceReflection(1, tc, vary_position, wave_ibl, ssrColor, sceneMap, glossiness);
    }
    // </FS:Trish>
    frag_color = ssrColor;
}
