/**
 * @file fsVRSLightF.glsl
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
 * $/LicenseInfo$
 */

/*[EXTRA_CODE_HERE]*/

// Variable rate shading of the full screen lighting passes (FSRenderVRSLighting). One fragment
// per shading rate image tile. Takes this frame's rate image (built from the previous frame's
// colour, fsVRSClassifyF / fsVRSRateF) and lowers each tile's rate wherever a coarse block would
// cover more than one surface in this frame's G-buffer.
//
// Why: a coarse lighting invocation reads the G-buffer once, at one pixel of its block, and
// writes the result to every pixel of the block. Where the G-buffer pass was itself shaded
// coarsely the albedo and normal are already the same across a block of one surface, so nothing
// is lost; but coverage stays per pixel, so a block on a silhouette or a crease holds two
// surfaces and one of them would be lit with the other's position and normal. The colour
// classifier only sees luminance steps, and two surfaces of a similar colour have none.
//
// Per axis, a pair of neighbouring pixels that share a block is split when:
//  - the depth is not continuous: 1/z (affine in screen space over a plane, so a flat surface
//    at any angle has no second difference) jumps against the slope on both sides of the
//    pair, by more than fs_vrs_depth_tol of its value;
//  - or the normals differ by more than acos(fs_vrs_normal_cos);
//  - <FS:Trish> Weather: or exactly one of the pair carries the deep snow mark (G-buffer flag 0.425 or 0.585,
//    fsDeepSnowUtilF.glsl). Deep snow ending flush on a block's top or a kerb has the same depth and normal as the wood
//    beside it and much the same luminance, so a coarse block across its end lit both with one albedo: dashed lines
//    along every end that flickered.
//  - <FS:Trish> Weather: or, where either carries the deep snow mark, the normals differ by more than about 8 degrees
//    (FS_DEEP_NORMAL_COS): a carved print's walls curve gradually, under the general limit pair by pair, and a coarse
//    block across them lit the trench with one normal and one shadow, in squares;
//  - <FS:Trish> Weather: or the weather pass's layer (fs_wx_layer_m, drawn before this check while the ground has
//    weather) differs: the lying cover, the puddles or the wetness by a few percent, or the normal it turns the surface
//    toward by more than about 11 degrees. The lighting reads the layer once per block too, and the cover's edges,
//    the puddles and the prints' relief live there, not in the G-buffer;
//  - <FS:Trish> or the albedo differs: avatars are drawn at full rate in the G-buffer pass while their tiles may be
//    coarse here, so their texture (and the snow on them) was lit one pixel a block.
// A split pair inside a 2 pixel block drops that axis to full rate; one only inside a 4 pixel
// block drops it to 2.

out uvec4 frag_color;

uniform usampler2D fs_vrs_rate;     // this frame's shading rate image, palette indices
uniform sampler2D depthMap;         // this frame's depth
uniform sampler2D normalMap;        // this frame's G-buffer normals

uniform ivec2 fs_vrs_src_size;      // size of both, in pixels
uniform ivec2 fs_vrs_tile;          // shading rate image texel size, in pixels
uniform vec2 fs_vrs_proj;           // projection [2][2] and [3][2], as the depth was written
uniform float fs_vrs_depth_tol;     // relative 1/z step that splits a pair
uniform float fs_vrs_normal_cos;    // normals less alike than this split a pair
// <FS:Trish> Weather and avatars: the albedo, and the weather pass's layer (fsWeatherLayerF.glsl's names, set by
// FSSnowPass::bindLayer; fs_wx_on 0 without a layer)
uniform sampler2D diffuseRect;
uniform sampler2D fs_wx_layer_m;
uniform float fs_wx_on;
const float FS_DEEP_NORMAL_COS = 0.99;
const float FS_ALBEDO_TOL = 0.06;    // per channel (the G-buffer's 8 bit sRGB albedo)
const float FS_WX_AMOUNT_TOL = 0.06; // cover, puddle, wetness
const float FS_WX_NORMAL_COS = 0.98;
// </FS:Trish>

vec4 decodeNormal(vec4 norm);

ivec2 g_last;

// x: 1/distance (0 for the sky with an infinite far plane), y: 1 for the sky
vec2 inv_depth(ivec2 p)
{
    p = clamp(p, ivec2(0), g_last);
    float d = texelFetch(depthMap, p, 0).r;
#ifdef REVERSE_Z
    float ndc_z = d;
    float sky = d <= 0.0 ? 1.0 : 0.0;
#else
    float ndc_z = d * 2.0 - 1.0;
    float sky = d >= 1.0 ? 1.0 : 0.0;
#endif
    // view z = proj.y / (-ndc_z - proj.x), so -1/z is affine in ndc_z
    return vec2((ndc_z + fs_vrs_proj.x) / fs_vrs_proj.y, sky);
}

// xyz the normal, w the G-buffer flag (<FS:Trish> Weather)
vec4 normal_at(ivec2 p)
{
    p = clamp(p, ivec2(0), g_last);
    vec4 t = texelFetch(normalMap, p, 0);
    return vec4(decodeNormal(t).xyz, t.a);
}

// <FS:Trish> Weather: the deep snow marks (fsDeepSnowUtilF.glsl fs_deep_snow_mark)
bool deep_snow(float flag)
{
    return abs(flag - 0.425) < 0.01 || abs(flag - 0.585) < 0.01;
}

// <FS:Trish> the albedo (rgb) and the weather layer's raw texel at p (0 without a layer)
struct Extra
{
    vec3 albedo;
    vec4 wx;
};
ivec2 g_wx_last;
Extra extra_at(ivec2 p)
{
    p = clamp(p, ivec2(0), g_last);
    Extra e;
    e.albedo = texelFetch(diffuseRect, p, 0).rgb;
    e.wx = fs_wx_on > 0.0 ? texelFetch(fs_wx_layer_m, min(p, g_wx_last), 0) : vec4(0.0);
    return e;
}
vec2 wx_unpack2(float v) // fs_wx_unpack2
{
    float n = floor(v * 65535.0 + 0.5);
    float hi = floor(n / 256.0);
    return vec2(hi, n - hi * 256.0) / 255.0;
}
vec3 wx_oct_decode(vec2 e) // fs_wx_oct_decode
{
    e = e * 2.0 - 1.0;
    vec3 n = vec3(e, 1.0 - abs(e.x) - abs(e.y));
    float t = max(-n.z, 0.0);
    n.x += n.x >= 0.0 ? -t : t;
    n.y += n.y >= 0.0 ? -t : t;
    return normalize(n);
}
bool split_extra(Extra ep, Extra eq)
{
    vec3 da = abs(ep.albedo - eq.albedo);
    if (max(da.r, max(da.g, da.b)) > FS_ALBEDO_TOL)
    {
        return true;
    }
    if (ep.wx == eq.wx)
    {
        return false; // the same layer texel, both 0 without weather
    }
    vec2 cp_p = wx_unpack2(ep.wx.z);
    vec2 cp_q = wx_unpack2(eq.wx.z);
    vec2 wc_p = wx_unpack2(ep.wx.w);
    vec2 wc_q = wx_unpack2(eq.wx.w);
    if (abs(cp_p.x - cp_q.x) > FS_WX_AMOUNT_TOL || abs(cp_p.y - cp_q.y) > FS_WX_AMOUNT_TOL || abs(wc_p.x - wc_q.x) > FS_WX_AMOUNT_TOL)
    {
        return true;
    }
    // the normal only counts where the layer changes the surface at all
    bool turns_p = cp_p.x + cp_p.y > 0.0;
    bool turns_q = cp_q.x + cp_q.y > 0.0;
    return turns_p && turns_q && dot(wx_oct_decode(ep.wx.xy), wx_oct_decode(eq.wx.xy)) < FS_WX_NORMAL_COS;
}
// </FS:Trish>

// p and q neighbours, a the pixel before p and b the one after q on the same axis
bool split(vec2 a, vec2 p, vec2 q, vec2 b, vec4 np, vec4 nq, Extra ep, Extra eq)
{
    if (p.y != q.y)
    {
        return true; // sky against geometry
    }
    if (p.y > 0.0)
    {
        return false; // both sky: nothing to light differently
    }
    float s = q.x - p.x;
    float tol = fs_vrs_depth_tol * max(p.x, q.x) + 1.0e-7;
    // continuous with either side: one surface, sloped or not
    bool depth_step = abs(s - (p.x - a.x)) > tol && abs(s - (b.x - q.x)) > tol;
    bool dp = deep_snow(np.w);
    bool dq = deep_snow(nq.w);
    float normal_cos = (dp || dq) ? FS_DEEP_NORMAL_COS : fs_vrs_normal_cos; // <FS:Trish/> Weather: carved prints
    return depth_step || dot(np.xyz, nq.xyz) < normal_cos || dp != dq || split_extra(ep, eq);
}

void main()
{
    ivec2 tile = ivec2(gl_FragCoord.xy);
    uint index = texelFetch(fs_vrs_rate, tile, 0).r;

    // palette (fsvrs.cpp): 0 1x1, 1 1x2, 2 2x1, 3 2x2, 4 2x4, 5 4x2, 6 4x4, as x / y levels
    const ivec2 LEVELS[7] = ivec2[7](ivec2(0, 0), ivec2(0, 1), ivec2(1, 0), ivec2(1, 1),
                                     ivec2(1, 2), ivec2(2, 1), ivec2(2, 2));
    ivec2 level = LEVELS[min(index, 6u)];
    if (level == ivec2(0))
    {
        frag_color = uvec4(0u);
        return; // full rate already, nothing to read
    }

    g_last = fs_vrs_src_size - ivec2(1);
    g_wx_last = textureSize(fs_wx_layer_m, 0) - ivec2(1); // <FS:Trish/> the layer has the G-buffer's size
    ivec2 origin = tile * fs_vrs_tile;

    // Coarse blocks are aligned to multiples of their size from the tile's corner: the pair
    // (i, i + 1) shares a 2 pixel block when i is even, a 4 pixel block unless i % 4 == 3.
    bool split2 = false;
    bool split4 = false;
    if (level.x > 0)
    {
        for (int y = 0; y < fs_vrs_tile.y; ++y)
        {
            ivec2 row = origin + ivec2(0, y);
            vec2 a = inv_depth(row - ivec2(1, 0));
            vec2 p = inv_depth(row);
            vec2 q = inv_depth(row + ivec2(1, 0));
            vec4 np = normal_at(row);
            Extra ep = extra_at(row);
            for (int x = 0; x < fs_vrs_tile.x - 1; ++x)
            {
                ivec2 at = row + ivec2(x, 0);
                vec2 b = inv_depth(at + ivec2(2, 0));
                vec4 nq = normal_at(at + ivec2(1, 0));
                Extra eq = extra_at(at + ivec2(1, 0));
                bool in2 = (x & 1) == 0;
                bool in4 = level.x >= 2 && (x & 3) != 3;
                if (in2 || in4)
                {
                    bool s = split(a, p, q, b, np, nq, ep, eq);
                    split2 = split2 || (in2 && s);
                    split4 = split4 || (in4 && s);
                }
                a = p;
                p = q;
                q = b;
                np = nq;
                ep = eq;
            }
        }
        level.x = split2 ? 0 : ((level.x >= 2 && split4) ? 1 : level.x);
    }

    split2 = false;
    split4 = false;
    if (level.y > 0)
    {
        for (int x = 0; x < fs_vrs_tile.x; ++x)
        {
            ivec2 col = origin + ivec2(x, 0);
            vec2 a = inv_depth(col - ivec2(0, 1));
            vec2 p = inv_depth(col);
            vec2 q = inv_depth(col + ivec2(0, 1));
            vec4 np = normal_at(col);
            Extra ep = extra_at(col);
            for (int y = 0; y < fs_vrs_tile.y - 1; ++y)
            {
                ivec2 at = col + ivec2(0, y);
                vec2 b = inv_depth(at + ivec2(0, 2));
                vec4 nq = normal_at(at + ivec2(0, 1));
                Extra eq = extra_at(at + ivec2(0, 1));
                bool in2 = (y & 1) == 0;
                bool in4 = level.y >= 2 && (y & 3) != 3;
                if (in2 || in4)
                {
                    bool s = split(a, p, q, b, np, nq, ep, eq);
                    split2 = split2 || (in2 && s);
                    split4 = split4 || (in4 && s);
                }
                a = p;
                p = q;
                q = b;
                np = nq;
                ep = eq;
            }
        }
        level.y = split2 ? 0 : ((level.y >= 2 && split4) ? 1 : level.y);
    }

    // There are no 4x1 / 1x4 rates (as fsVRSRateF.glsl)
    if (level.x == 2 && level.y == 0)
    {
        level.x = 1;
    }
    if (level.y == 2 && level.x == 0)
    {
        level.y = 1;
    }

    uint result = 0u;
    if (level.x == 0)
    {
        result = level.y == 0 ? 0u : 1u;
    }
    else if (level.x == 1)
    {
        result = level.y == 0 ? 2u : (level.y == 1 ? 3u : 4u);
    }
    else
    {
        result = level.y == 1 ? 5u : 6u;
    }
    frag_color = uvec4(result, 0u, 0u, 0u);
}
