/**
 * @file class1/deferred/fsVolumetricFogC.glsl
 * @brief FSRenderVolumetricFog: the froxel grid's per column passes and its integration (fsvolumetricfog.cpp)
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

// fsvolumetricfog.cpp puts "#version 430 core", REVERSE_Z (as the global defines have it) and one of the stages
// in front of this:
//  FS_VFOG_STAGE_DEPTH:     one work group per froxel column: the farthest view depth of the scene's opaque pixels
//                           under the column (sky: FS_VFOG_SKY), into fs_vfog_far;
//  FS_VFOG_STAGE_COLUMNS:   one invocation per column: the last slice anything reads (the farthest depth of the
//                           column and its eight neighbours, as the haze filters between neighbouring columns,
//                           plus a slice) and the column's local lights, chosen exactly as the column walk of
//                           fsVolumetricFogInjectF.glsl chooses them, into fs_vfog_columns for the per froxel
//                           inject (fsVolumetricFogInjectF.glsl with FS_VFOG_FROXEL);
//  FS_VFOG_STAGE_INTEGRATE: one invocation per column: walks the inject's slices front to back with Hillaire's
//                           step, as the column walk does, and writes the grid the fog reads (fs_vfog_out, the same
//                           texels as before). Past the last slice it repeats the last value.

#define FS_VFOG_MAX_LIGHTS 32       // fsVolumetricFogInjectF.glsl
#define FS_VFOG_COLUMN_LIGHTS 16    // fsVolumetricFogInjectF.glsl

const float FS_VFOG_SKY = 1.0e30;           // no opaque pixel under the column
const float FS_VFOG_OPTICAL_SCALE = 512.0;  // fsVolumetricFogInjectF.glsl

#ifdef FS_VFOG_STAGE_DEPTH

layout(local_size_x = 8, local_size_y = 8) in;

layout(binding = 47) uniform sampler2D fs_vfog_depth_map;   // the g-buffer's depth, during the dispatch only
layout(binding = 0, r32f) uniform writeonly image2D fs_vfog_far_out;

uniform ivec4 fs_vfog_size;     // columns, rows, the depth buffer's width and height
uniform vec4 fs_vfog_decode;    // the inverse depth projection's [2][2], [3][2], [2][3] and [3][3]

shared uint s_far;              // the farthest depth so far, as its bits (non-negative floats sort as uints)

void main()
{
    ivec2 col = ivec2(gl_WorkGroupID.xy);
#ifdef REVERSE_Z
    const float none = 2.0;     // reversed: smaller is farther, the sky 0
#else
    const float none = -1.0;    // the sky 1
#endif
    if (gl_LocalInvocationIndex == 0u)
    {
        s_far = floatBitsToUint(max(none, 0.0));
    }
    memoryBarrierShared();  // barrier() alone orders shared memory from GLSL 4.30; explicit for older drivers
    barrier();

    // The column's pixels: the columns split the camera's uv evenly, as the depth buffer does
    ivec2 grid = fs_vfog_size.xy;
    ivec2 res = fs_vfog_size.zw;
    ivec2 lo = min((col * res) / grid, res - 1);
    ivec2 hi = clamp(((col + 1) * res + grid - 1) / grid, lo + 1, res);
    float far_depth = none;
    for (int y = lo.y + int(gl_LocalInvocationID.y); y < hi.y; y += 8)
    {
        for (int x = lo.x + int(gl_LocalInvocationID.x); x < hi.x; x += 8)
        {
            float d = texelFetch(fs_vfog_depth_map, ivec2(x, y), 0).r;
#ifdef REVERSE_Z
            far_depth = min(far_depth, d);
#else
            far_depth = max(far_depth, d);
#endif
        }
    }
    if (far_depth != none)
    {
#ifdef REVERSE_Z
        atomicMin(s_far, floatBitsToUint(max(far_depth, 0.0)));
#else
        atomicMax(s_far, floatBitsToUint(max(far_depth, 0.0)));
#endif
    }
    memoryBarrierShared();
    barrier();

    if (gl_LocalInvocationIndex == 0u)
    {
        float d = uintBitsToFloat(s_far);
#ifdef REVERSE_Z
        bool sky = d <= 0.0;
        float ndc_z = d;
#else
        bool sky = d >= 1.0;
        float ndc_z = d * 2.0 - 1.0;
#endif
        float dist = FS_VFOG_SKY;
        if (!sky)
        {
            float w = fs_vfog_decode.z * ndc_z + fs_vfog_decode.w;
            float z = fs_vfog_decode.x * ndc_z + fs_vfog_decode.y;
            dist = (abs(w) > 1e-20) ? max(-z / w, 0.0) : FS_VFOG_SKY;
        }
        imageStore(fs_vfog_far_out, col, vec4(dist));
    }
}

#endif // FS_VFOG_STAGE_DEPTH

#ifdef FS_VFOG_STAGE_COLUMNS

layout(local_size_x = 8, local_size_y = 8) in;

layout(binding = 0, r32f) uniform readonly image2D fs_vfog_far;
layout(binding = 1, rgba32f) uniform writeonly image3D fs_vfog_columns_out;

uniform vec4 fs_vfog_grid;      // columns, rows, slices, 1 / slices
uniform vec4 fs_vfog_proj;      // the main camera's projection: P[0][0], P[1][1], P[2][0], P[2][1]
uniform vec4 fs_vfog_depth;     // view depth of the first slice boundary (m), range (m), log(range / near), ratio
uniform vec4 fs_vfog_lights[FS_VFOG_MAX_LIGHTS * 3];   // fsVolumetricFogInjectF.glsl
uniform int fs_vfog_light_count;

// fsVolumetricFogInjectF.glsl
vec3 fsVFogRay(vec2 uv)
{
    vec2 ndc = uv * 2.0 - 1.0;
    return vec3((ndc.x + fs_vfog_proj.z) / fs_vfog_proj.x, (ndc.y + fs_vfog_proj.w) / fs_vfog_proj.y, -1.0);
}

void main()
{
    ivec2 col = ivec2(gl_GlobalInvocationID.xy);
    ivec2 grid = ivec2(fs_vfog_grid.xy);
    if (any(greaterThanEqual(col, grid)))
    {
        return;
    }
    int slices = int(fs_vfog_grid.z);

    // The farthest depth the haze can read through this column's texels: its own pixels' and, as the grid is
    // filtered between neighbouring columns, its neighbours'. The fog reads slice floor(s * slices) at most at
    // depth s on the slices' log scale (fsHeightFogF.glsl), so one slice past that one covers it.
    float far_dist = 0.0;
    for (int dy = -1; dy <= 1; ++dy)
    {
        for (int dx = -1; dx <= 1; ++dx)
        {
            ivec2 p = clamp(col + ivec2(dx, dy), ivec2(0), grid - 1);
            far_dist = max(far_dist, imageLoad(fs_vfog_far, p).r);
        }
    }
    int last = slices - 1;
    if (far_dist < fs_vfog_depth.y)
    {
        float s = log(max(far_dist, fs_vfog_depth.x) / fs_vfog_depth.x) / fs_vfog_depth.z;
        last = clamp(int(floor(s * float(slices))) + 1, 0, slices - 1);
    }

    // The local lights whose range the column's ray crosses: exactly the column walk's choice
    // (fsVolumetricFogInjectF.glsl), made once per column here so every froxel of the column agrees on it
    vec2 uv = (vec2(col) + 0.5) / fs_vfog_grid.xy;
    vec3 ray = fsVFogRay(uv);
    float ray_len = length(ray);
    vec3 view_dir = ray / ray_len;

    int light_index[FS_VFOG_COLUMN_LIGHTS];
    vec2 light_span[FS_VFOG_COLUMN_LIGHTS];
    float light_score[FS_VFOG_COLUMN_LIGHTS];
    int light_count = 0;
    float froxel_angle = 2.0 / (fs_vfog_grid.x * fs_vfog_proj.x);
    // Only as far as the last slice injected here (its far boundary, back from the slices' log scale): a bright light
    // wholly behind the wall took one of the column's slots, the injection then skipped it in every slice, and with
    // enough of them a light in front of the wall lost its slot
    float last_depth = min(fs_vfog_depth.x * exp(float(last + 1) / float(slices) * fs_vfog_depth.z), fs_vfog_depth.y);
    float grid_end = last_depth * ray_len;
    int count = min(fs_vfog_light_count, FS_VFOG_MAX_LIGHTS);
    for (int i = 0; i < count; ++i)
    {
        vec4 lp = fs_vfog_lights[i * 3];
        float tc = dot(lp.xyz, view_dir);
        float reach = lp.w + max(tc, 0.0) * froxel_angle;
        float h2 = dot(lp.xyz, lp.xyz) - tc * tc;
        if (h2 < reach * reach)
        {
            float half_chord = sqrt(reach * reach - h2);
            vec2 span = vec2(tc - half_chord, tc + half_chord);
            if (span.y > 0.0 && span.x < grid_end)
            {
                vec3 lc = fs_vfog_lights[i * 3 + 1].rgb;
                float nearness = 1.0 - sqrt(max(h2, 0.0)) / max(reach, 1e-4);
                float score = dot(max(lc, vec3(0.0)), vec3(0.2126, 0.7152, 0.0722)) * nearness * nearness *
                              (min(span.y, grid_end) - max(span.x, 0.0));
                int slot = light_count;
                if (light_count < FS_VFOG_COLUMN_LIGHTS)
                {
                    ++light_count;
                }
                else
                {
                    slot = 0;
                    for (int j = 1; j < FS_VFOG_COLUMN_LIGHTS; ++j)
                    {
                        if (light_score[j] < light_score[slot])
                        {
                            slot = j;
                        }
                    }
                    if (score <= light_score[slot])
                    {
                        continue;
                    }
                }
                light_index[slot] = i;
                light_span[slot] = span;
                light_score[slot] = score;
            }
        }
    }

    imageStore(fs_vfog_columns_out, ivec3(col, 0), vec4(float(light_count), float(last), 0.0, 0.0));
    for (int j = 0; j < light_count; ++j)
    {
        imageStore(fs_vfog_columns_out, ivec3(col, j + 1), vec4(float(light_index[j]), light_span[j], 0.0));
    }
}

#endif // FS_VFOG_STAGE_COLUMNS

#ifdef FS_VFOG_STAGE_INTEGRATE

layout(local_size_x = 8, local_size_y = 8) in;

layout(binding = 47) uniform sampler2D fs_vfog_inject;     // the inject's atlas, during the dispatch only
layout(binding = 0, rgba16f) uniform writeonly image3D fs_vfog_out;
layout(binding = 1, rgba32f) uniform readonly image3D fs_vfog_columns;

// FSRenderAlphaFroxelLighting: the surface light the inject wrote (fsVolumetricFogInjectF.glsl), whose slices past
// the last it didn't write are filled with the last one's, as the fog's are. Only with fs_vfog_size.w 1.
layout(binding = 2, rgba16f) uniform image3D fs_vfog_surface;

uniform ivec4 fs_vfog_size;     // columns, rows, slices, 1 to fill the surface light
uniform ivec2 fs_vfog_block;    // a column's block of slices in the atlas: across, down

ivec2 fsVFogAtlas(ivec2 col, int z)
{
    return col * fs_vfog_block + ivec2(z % fs_vfog_block.x, z / fs_vfog_block.x);
}

void main()
{
    ivec2 col = ivec2(gl_GlobalInvocationID.xy);
    if (any(greaterThanEqual(col, fs_vfog_size.xy)))
    {
        return;
    }
    int slices = fs_vfog_size.z;
    int last = clamp(int(imageLoad(fs_vfog_columns, ivec3(col, 0)).y), 0, slices - 1);

    // The column walk's integration (fsVolumetricFogInjectF.glsl), from the inject's light and optical depth per
    // slice. Its S (1 - exp(-sigma d)) / sigma, with S = sigma light, is light (1 - exp(-sigma d)): the slice's
    // opacity, from the same series in thin air.
    float optical_sum = 0.0;
    float transmittance = 1.0;
    vec3 scattered = vec3(0.0);
    vec4 value = vec4(0.0);
    vec4 next = texelFetch(fs_vfog_inject, fsVFogAtlas(col, 0), 0);
    for (int z = 0; z <= last; ++z)
    {
        vec4 slice = next;
        if (z < last)
        {
            next = texelFetch(fs_vfog_inject, fsVFogAtlas(col, z + 1), 0);  // in flight while this one is summed
        }
        vec3 light = slice.rgb;
        float optical = max(slice.a, 0.0) * (1.0 / FS_VFOG_OPTICAL_SCALE);
        float slice_opacity;
        float slice_transmittance;
        if (optical < 1e-3)
        {
            slice_opacity = optical * (1.0 - 0.5 * optical);
            slice_transmittance = 1.0 - slice_opacity;
        }
        else
        {
            slice_transmittance = exp(-optical);
            slice_opacity = 1.0 - slice_transmittance;
        }
        scattered += transmittance * (light * slice_opacity);
        transmittance *= slice_transmittance;
        optical_sum += optical;

        float opacity = (optical_sum < 1e-3) ? optical_sum * (1.0 - 0.5 * optical_sum) : 1.0 - transmittance;
        vec3 ratio = (opacity > 1e-9) ? scattered / opacity : light;
        value = vec4(ratio, opacity);
        imageStore(fs_vfog_out, ivec3(col, z), value);
    }
    // Nothing reads these past the scene's depth; the last value keeps any filtering into them seamless
    for (int z = last + 1; z < slices; ++z)
    {
        imageStore(fs_vfog_out, ivec3(col, z), value);
    }
    if (fs_vfog_size.w != 0 && last + 1 < slices)
    {
        vec4 surface = imageLoad(fs_vfog_surface, ivec3(col, last));
        for (int z = last + 1; z < slices; ++z)
        {
            imageStore(fs_vfog_surface, ivec3(col, z), surface);
        }
    }
}

#endif // FS_VFOG_STAGE_INTEGRATE
