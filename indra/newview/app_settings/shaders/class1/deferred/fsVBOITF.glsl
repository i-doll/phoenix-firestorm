/**
 * @file fsVBOITF.glsl
 * @brief FSRenderAlphaVBOIT: the alpha shaders' side of adaptive voxel-based order-independent transparency (fsvboit.cpp)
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

// After Drobot, "Adaptive Voxel-Based Order Independent Transparency" (SIGGRAPH 2025 Advances in Real-Time
// Rendering). Linked into the world alpha programs built with FS_WBOIT and FS_VBOIT (class2 alphaF, class1
// fullbrightF, class3 materialF, class2 pbralphaF), which read the transmittance in their fs_wboit 3 mode.
// The splat (fsVBOITSplat, its images and atomics) is only compiled with FS_VBOIT_SPLAT, into the splat copies
// of those programs (FSVBOIT::splatProgram, drawn only in the splat pass): a fragment shader that holds image
// stores or atomics loses early depth testing, which every other alpha pass needs.
//
// The view is cut into slices of depth over a low resolution grid of the screen. The splat pass (the splat
// programs, rasterised at that low resolution) adds each fragment's extinction, -ln(1 - alpha), to the slices at its
// depth; fsVBOITIntegrateC.glsl sums them front to back into the transmittance in front of every slice; the
// accumulation (mode 3, full resolution) weighs each fragment by the transmittance in front of it instead of
// WBOIT's guess from its distance, so layers further apart than a slice hide each other as sorted blending
// would, in any draw order.
//
// Depth to slice: the view depth goes on a log scale over the camera's near to far range in "virtual" slices,
// and a 1D table (fs_vboit_warp, built on the CPU from the depth ranges of the frame's alpha groups) maps a
// virtual slice to the physical ones, skipping the depths no alpha group covers. Entry v: r = how many
// occupied virtual slices lie before v, so r rises by 1 over an occupied virtual slice and stays flat over an
// empty one; g = the physical slice where the run of occupied slices holding v begins.
//
// Extinction: 16 bit fixed point per slice, two slices per 32 bit word (the nearer in the low half), added
// with one atomic. A slice that overflows (its transmittance under e^-16) carries into the half behind it and
// records itself in fs_vboit_overflow; the integration stops there, as nothing behind it shows anyway.
//
// Only compiled where the image atomics are (GLSL 4.20, the loader asks for OpenGL 4.3); the stubs below keep
// the link whole otherwise, though no such program is built.

uniform vec4 fs_vboit_depth;    // ln(near), virtual slices per unit of ln(depth), virtual slices, physical slices
uniform vec4 fs_vboit_sample;   // 1 / screen width, 1 / screen height, look-back in physical slices,
                                // transmittance under which a layer takes the cheap lighting (0 = never)
uniform vec2 fs_vboit_grid_scale; // screen pixels per grid texel (imageSize needs GLSL 4.30; these compile as 4.20)

// FSPerfAlphaVBOITCheapHidden
float fsVBOITCheapBelow()
{
    return fs_vboit_sample.w;
}

#if __VERSION__ >= 420
// The units are fixed (fsvboit.cpp binds them the same way); the shader manager never assigns these names
#ifdef FS_VBOIT_SPLAT
layout(binding = 4, r32ui) uniform coherent uimage3D fs_vboit_extinction;
layout(binding = 5, r32ui) uniform coherent uimage2D fs_vboit_overflow;
#endif
layout(binding = 40) uniform sampler3D fs_vboit_transmittance;
layout(binding = 41) uniform sampler1D fs_vboit_warp;

#ifdef FS_VBOIT_SPLAT
const float FS_VBOIT_UNITS = 4095.9375; // fixed point units per unit of extinction: 65535 / 16
#endif

// The fragment's place in the physical slices (x, continuous) and where its occupied run begins (y)
vec2 fsVBOITSlice(float view_depth)
{
    float u = (log(max(view_depth, 1e-4)) - fs_vboit_depth.x) * fs_vboit_depth.y;
    u = clamp(u, 0.0, fs_vboit_depth.z - 0.001);
    int i = int(u);
    vec2 e0 = texelFetch(fs_vboit_warp, i, 0).rg;
    float e1 = texelFetch(fs_vboit_warp, i + 1, 0).r;
    return vec2(mix(e0.x, e1, u - float(i)), e0.y);
}

#ifdef FS_VBOIT_SPLAT
// The splat draws at the grid's resolution: the screen pixel in the middle of this fragment's grid cell, for
// reads of screen sized textures (the soft particle depth)
ivec2 fsVBOITScreenPixel()
{
    vec2 screen = 1.0 / fs_vboit_sample.xy;
    return ivec2(clamp(gl_FragCoord.xy * fs_vboit_grid_scale, vec2(0.0), screen - 1.0));
}

void fsVBOITOverflow(ivec2 xy, int slice)
{
    imageAtomicMin(fs_vboit_overflow, xy, uint(slice));
}

// The splat programs: add this fragment's extinction, split between the two slices around it so a surface
// moving through depth fades from one to the next instead of stepping
void fsVBOITSplat(float alpha)
{
    float a = clamp(alpha, 0.0, 0.9999);
    if (!(a > 0.0))
    {
        return;
    }
    float ext = -log(1.0 - a) * FS_VBOIT_UNITS;
    vec2 s = fsVBOITSlice(1.0 / gl_FragCoord.w);
    float p = clamp(s.x, 0.0, fs_vboit_depth.w - 1.0);
    int k = int(p);
    float f = p - float(k);
    uint u0 = uint(ext * (1.0 - f) + 0.5);
    uint u1 = uint(ext * f + 0.5);
    ivec2 xy = ivec2(gl_FragCoord.xy);

    if ((k & 1) == 0)
    {   // both halves of one word
        if ((u0 | u1) == 0u)
        {
            return;
        }
        uint prev = imageAtomicAdd(fs_vboit_extinction, ivec3(xy, k >> 1), u0 | (u1 << 16));
        if ((prev & 0xFFFFu) + u0 > 0xFFFFu)
        {
            fsVBOITOverflow(xy, k);         // its carry went into slice k + 1, which is behind it anyway
        }
        else if ((prev >> 16) + u1 > 0xFFFFu)
        {
            fsVBOITOverflow(xy, k + 1);
        }
    }
    else
    {   // the high half of one word, the low half of the next (past the last slice: dropped by the image)
        if (u0 != 0u)
        {
            uint prev = imageAtomicAdd(fs_vboit_extinction, ivec3(xy, k >> 1), u0 << 16);
            if ((prev >> 16) + u0 > 0xFFFFu)
            {
                fsVBOITOverflow(xy, k);
            }
        }
        if (u1 != 0u)
        {
            uint prev = imageAtomicAdd(fs_vboit_extinction, ivec3(xy, (k + 1) >> 1), u1);
            if ((prev & 0xFFFFu) + u1 > 0xFFFFu)
            {
                fsVBOITOverflow(xy, k + 1);
            }
        }
    }
}
#endif // FS_VBOIT_SPLAT

// Mode 3: the transmittance in front of this fragment. The table's texel k holds the transmittance in front
// of slice k. The fragment's own extinction went into the slices at and just behind it, so it looks a few
// slices nearer (fs_vboit_sample.z), but never further back than just before its occupied run: the depths
// between runs hold nothing, so whatever lies in front of the run is all in front of it. Linear across the
// screen grid, a cubic B-spline along depth from two linear taps (Sigg and Hadwiger, GPU Gems 2 ch. 20).
float fsVBOITTransmittance()
{
    vec2 s = fsVBOITSlice(1.0 / gl_FragCoord.w);
    float c = max(s.x - fs_vboit_sample.z, s.y - 1.0);
    if (c <= -1.0)
    {
        return 1.0;     // in front of the first slice
    }
    vec2 uv = gl_FragCoord.xy * fs_vboit_sample.xy;
    float n = fs_vboit_depth.w;

    float i = floor(c);
    float f = c - i;
    float f2 = f * f;
    float f3 = f2 * f;
    float w0 = (1.0 - 3.0 * f + 3.0 * f2 - f3) / 6.0;
    float w1 = (4.0 - 6.0 * f2 + 3.0 * f3) / 6.0;
    float w2 = (1.0 + 3.0 * f + 3.0 * f2 - 3.0 * f3) / 6.0;
    float w3 = f3 / 6.0;
    float g0 = w0 + w1;
    float g1 = w2 + w3;
    float h0 = i - 1.0 + w1 / g0;
    float h1 = i + 1.0 + w3 / g1;
    float t0 = texture(fs_vboit_transmittance, vec3(uv, (h0 + 0.5) / n)).r;
    float t1 = texture(fs_vboit_transmittance, vec3(uv, (h1 + 0.5) / n)).r;
    return clamp(g0 * t0 + g1 * t1, 0.0, 1.0);
}
#else
#ifdef FS_VBOIT_SPLAT
void fsVBOITSplat(float alpha)
{
}

ivec2 fsVBOITScreenPixel()
{
    return ivec2(gl_FragCoord.xy);
}
#endif

float fsVBOITTransmittance()
{
    return 1.0;
}
#endif
