/**
 * @file class1/deferred/fsVolumetricFogInjectF.glsl
 * @brief FSRenderVolumetricFog: lights the height fog in a froxel grid around the camera (fsvolumetricfog.cpp)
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

// Froxel volumetric fog after Wronski, "Volumetric Fog: Unified compute shader based solution to atmospheric
// scattering" (SIGGRAPH 2014 Advances in Real-Time Rendering,
// https://advances.realtimerendering.com/s2014/wronski/bwronski_volumetric_fog_siggraph2014.pdf).
//
// Drawn over a grid of fs_vfog_grid.x by fs_vfog_grid.y pixels, one fragment per froxel column. Each fragment
// walks its column's depth slices front to back (inject and integrate in one loop) and stores per froxel, into
// the RGBA16F 3D image fs_vfog_out:
//  rgb: the light the fog scattered toward the camera between it and the far edge of the slice, divided by the
//       fog's opacity over that stretch (Patry, "Real-Time Samurai Cinema: Lighting, Atmosphere, and Tonemapping
//       in Ghost of Tsushima", SIGGRAPH 2021 Advances, slide 105,
//       https://advances.realtimerendering.com/s2021/jpatry_advances2021.pdf). The fog's colour, not its amount:
//       fsHeightFogF.glsl multiplies it back by the exact analytic opacity of each pixel, so the fog's density and
//       its edges stay per pixel and only the lighting comes from this coarse grid;
//  a:   that opacity (informational).
//
// The light at a froxel is the height fog's own (fsHeightFogLight and fsHeightFogColor of fsHeightFogF.glsl), so
// with nothing in shadow, no local light and an even sky the result is the plain fog's colour exactly. On top:
//  - the sun or moon light is multiplied by its shadow (the sun shadow cascades, 4 comparison taps spread over
//    the froxel, each a hardware 2x2 PCF);
//  - the ambient takes its direction from the sky probe: its SH convolved with the Henyey-Greenstein lobe of the
//    fog's anisotropy (a zonal harmonic, band l scaled by g^l; Wronski slide 55), in the view direction, over
//    the sky's average, so on average it is the plain fog's ambient (fs_vfog_inject.y blends it in);
//  - air sheltered by a roof around the camera (fsfoginterior.cpp) gets less ambient and sun light, and the
//    air of the room itself none (the fog starts at the room's radius), as in fsHeightFog;
//  - local point lights and projectors whose range reaches the column add their light, unshadowed, through the
//    same phase function.
// Over the last part of the grid's range the light eases to the plain fog's, so the far end of the grid does
// not show where the analytic fog takes over.
//
// The slices integrate with Hillaire's energy conserving step (Hillaire, "Physically Based and Unified
// Volumetric Rendering in Frostbite", SIGGRAPH 2015 Advances in Real-Time Rendering): a slice of thickness d,
// extinction sigma and in-scattered light S = sigma L adds T (S - S exp(-sigma d)) / sigma (S d for a tiny
// sigma) and dims T by exp(-sigma d). Summing S d instead would make the brightness depend on the slices'
// thickness, which grows with the distance here.
//
// Per slice the loop takes at most two exponentials: the density at the slice's middle and the slice's own
// transmittance (none for that when the slice is thin, where a series is exact to float precision). Each slice
// boundary is the one before times a constant ratio (fs_vfog_depth.w), the transmittance in front is the running
// product of the slices' own, and a shadow tap's light-space position is its view depth times a per tap direction
// plus the cascade's translation, the direction rebuilt only when the tap crosses into the next cascade.
//
// With FS_VFOG_FROXEL (the usual path, see fsvolumetricfog.cpp) the same lighting runs one fragment per froxel
// instead: the grid is drawn as an atlas where each column owns a block of fs_vfog_atlas.x by fs_vfog_atlas.y
// texels, one per slice, and each fragment lights its own froxel and writes the light and the slice's optical
// depth (times FS_VFOG_OPTICAL_SCALE) as its colour. The integration then runs in fsVolumetricFogC.glsl. The
// column's local lights (the same choice as below) and the last slice anything reads (the scene's depth) come
// from fs_vfog_columns, worked out once per column by fsVolumetricFogC.glsl. A column walked by one fragment had
// 128 slices of shadow taps and lights in a row for each of only about 30 000 fragments, too few to hide the
// texture latency; a fragment per froxel gives the GPU millions of short ones.

/*[EXTRA_CODE_HERE]*/

out vec4 frag_color;

#ifndef FS_VFOG_FROXEL
layout(binding = 6, rgba16f) uniform writeonly image3D fs_vfog_out;
#endif

uniform sampler2DShadow shadowMap0;
uniform sampler2DShadow shadowMap1;
uniform sampler2DShadow shadowMap2;
uniform sampler2DShadow shadowMap3;

uniform mat4 shadow_matrix[6];
uniform vec4 shadow_clip;
uniform float shadow_bias;

uniform sampler2D shCoeffs;     // the probes' SH, row 0 the default sky probe (reflectionProbeF.glsl)
uniform mat3 env_mat;           // view space to the probes' space

uniform vec4 waterPlane;
uniform vec4 fs_height_fog;
uniform vec2 fs_height_fog_scatter;
uniform vec4 fs_height_fog_interior;

uniform vec4 fs_vfog_grid;      // columns, rows, slices, 1 / slices
uniform vec4 fs_vfog_proj;      // the main camera's projection: P[0][0], P[1][1], P[2][0], P[2][1]
uniform vec4 fs_vfog_depth;     // view depth of the first slice boundary (m), range (m), log(range / near),
                                // ratio of a slice boundary's view depth to the one before, exp(log(range / near) / slices)
// x: 1 to sample the sun shadow, y: share of the sky probe's direction in the ambient (0 the plain fog's even
// ambient), z: where the ease to the plain fog's light starts (share of the range), w: local light strength
uniform vec4 fs_vfog_inject;

#define FS_VFOG_MAX_LIGHTS 32
#define FS_VFOG_COLUMN_LIGHTS 16
// Per light, view space: centre and size (the stock light volume's half size, the radius x 1.5), linear colour
// and falloff, then the projector's axis and the cosine of its half angle (below -1 for a point light)
uniform vec4 fs_vfog_lights[FS_VFOG_MAX_LIGHTS * 3];
uniform int fs_vfog_light_count;

// fsHeightFogF.glsl
void fsHeightFogLight(vec3 view_dir, out vec3 blue_light, out vec3 haze_light, out vec3 cs, out vec3 amb, out float lobe);
vec3 fsHeightFogColor(vec3 blue_light, vec3 haze_light, vec3 cs, vec3 amb, float lobe, float amb_scale, float sun_scale);
float fsHeightFogPhase(float cos_theta, float g);
// <ID:Weather>
#ifdef ID_WEATHER_FOG
float idWeatherFogDensity(vec3 view_pos, float footprint, float plain, out float open); // idWeatherFogF.glsl
#endif
// </ID:Weather>

// The view space point at view depth 1 through screen coordinate uv (0 to 1) of the main camera
vec3 fsVFogRay(vec2 uv)
{
    vec2 ndc = uv * 2.0 - 1.0;
    return vec3((ndc.x + fs_vfog_proj.z) / fs_vfog_proj.x, (ndc.y + fs_vfog_proj.w) / fs_vfog_proj.y, -1.0);
}

// The nearest cascade that covers view depth dist, as fsSunRaysF.glsl picks it; 4 beyond the last
int fsVFogCascade(float dist)
{
    return (dist < shadow_clip.x) ? 0 : (dist < shadow_clip.y) ? 1 : (dist < shadow_clip.z) ? 2 : (dist < shadow_clip.w) ? 3 : 4;
}

// Comparison tap at lpos (shadow_matrix[cascade] times the view space point) in that cascade. Beyond the last
// cascade counts as lit. The divide stays: a cascade may have a perspective projection (generateSunShadow).
float fsVFogShadowSample(int cascade, vec4 lpos)
{
    vec3 tc = vec3(lpos.xy / lpos.w, lpos.z / lpos.w + shadow_bias);
    if (cascade == 0)
    {
        return texture(shadowMap0, tc);
    }
    if (cascade == 1)
    {
        return texture(shadowMap1, tc);
    }
    if (cascade == 2)
    {
        return texture(shadowMap2, tc);
    }
    if (cascade == 3)
    {
        return texture(shadowMap3, tc);
    }
    return 1.0;
}

// The ambient's scale along view_dir from the sky probe: the probe's radiance convolved with the scattering
// lobe (zonal harmonics of Henyey-Greenstein: band l times g^l), over the probe's average radiance (band 0).
// Luminance only, so the plain fog's hue is kept. 1 for an even sky or with the probes off.
float fsVFogSkyAmbient(vec3 view_dir, float g)
{
    if (fs_vfog_inject.y <= 0.0)
    {
        return 1.0;
    }
    const vec3 lum = vec3(0.2126, 0.7152, 0.0722);
    float avg = 0.282095 * dot(texelFetch(shCoeffs, ivec2(0, 0), 0).rgb, lum);
    if (avg <= 1e-6)
    {
        return 1.0;
    }
    vec3 n = normalize(env_mat * view_dir);
    float c1 = dot(texelFetch(shCoeffs, ivec2(1, 0), 0).rgb, lum);
    float c2 = dot(texelFetch(shCoeffs, ivec2(2, 0), 0).rgb, lum);
    float c3 = dot(texelFetch(shCoeffs, ivec2(3, 0), 0).rgb, lum);
    float c4 = dot(texelFetch(shCoeffs, ivec2(4, 0), 0).rgb, lum);
    float c5 = dot(texelFetch(shCoeffs, ivec2(5, 0), 0).rgb, lum);
    float c6 = dot(texelFetch(shCoeffs, ivec2(6, 0), 0).rgb, lum);
    float c7 = dot(texelFetch(shCoeffs, ivec2(7, 0), 0).rgb, lum);
    float c8 = dot(texelFetch(shCoeffs, ivec2(8, 0), 0).rgb, lum);
    float e = avg
            + g * 0.488603 * (n.y * c1 + n.z * c2 + n.x * c3)
            + g * g * (1.092548 * (n.x * n.y * c4 + n.y * n.z * c5 + n.x * n.z * c7)
                     + 0.315392 * (3.0 * n.z * n.z - 1.0) * c6
                     + 0.546274 * (n.x * n.x - n.y * n.y) * c8);
    float ratio = clamp(max(e, 0.0) / avg, 0.0, 3.0);
    return mix(1.0, ratio, clamp(fs_vfog_inject.y, 0.0, 1.0));
}

// Stock legacy falloff of the local lights (calcLegacyDistanceAttenuation in deferredUtil.glsl)
float fsVFogLightAtten(float dist, float falloff)
{
    // FSRenderPhysicalLights: the windowed inverse square of fsPhysicalDistanceAttenuation
    // (deferredUtil.glsl, which this shader does not link; keep the two in step), so these
    // lights fall off as they do on the surfaces they light
#ifdef FS_PHYSICAL_LIGHTS
    float legacy_half = 0.5 / ((1.0 + falloff) * (1.0 + falloff));
    float x2 = dist * dist;
    float window = clamp(1.0 - x2 * x2, 0.0, 1.0);
    window *= window;
    return legacy_half * (window / 0.87890625) * 0.25 / max(x2, 0.01);
#else
    float a = 1.0 - clamp((dist + falloff) / (1.0 + falloff), 0.0, 1.0);
    return 2.0 * a * a;
#endif
}

#ifndef FS_VFOG_FROXEL
void main()
{
    ivec2 col = ivec2(gl_FragCoord.xy);
    frag_color = vec4(0.0);
    if (any(greaterThanEqual(col, ivec2(fs_vfog_grid.xy))))
    {
        return;
    }
    int slices = int(fs_vfog_grid.z);

    // The column's centre ray, and per meter of view depth the distance along it
    vec2 uv = (vec2(col) + 0.5) / fs_vfog_grid.xy;
    vec3 ray = fsVFogRay(uv);
    float ray_len = length(ray);
    vec3 view_dir = ray / ray_len;

    // Under water the water fog takes over (fsHeightFog has no fog then)
    float eye_height = waterPlane.w;
    if (eye_height <= 0.0)
    {
        for (int z = 0; z < slices; ++z)
        {
            imageStore(fs_vfog_out, ivec3(col, z), vec4(0.0));
        }
        return;
    }

    // The fog's height above its base along the ray, as fsHeightFog measures it
    float h0 = eye_height - fs_height_fog.z;
    float rise = dot(view_dir, waterPlane.xyz);
    float k = max(fs_height_fog.y, 0.0);
    float g = clamp(fs_height_fog_scatter.x, 0.0, 0.95);

    // The sky's light along this column, before shadows: the same terms as the plain fog
    vec3 blue_light, haze_light, cs, amb;
    float lobe;
    fsHeightFogLight(view_dir, blue_light, haze_light, cs, amb, lobe);
    // The plain fog's colour (the even ambient), which the far end of the grid eases to
    vec3 amb_plain = amb;
    vec3 plain_color = fsHeightFogColor(blue_light, haze_light, cs, amb_plain, lobe, 1.0, 1.0);
    amb *= fsVFogSkyAmbient(view_dir, g);

    // Shadow taps: four fixed points spread over the froxel (a rotated grid across the column's footprint and
    // the slice's depth), the same in every frame, so a still view stays still
    const vec3 tap_offset[4] = vec3[4](vec3(-0.375, -0.125, 0.125), vec3(0.125, -0.375, 0.375),
                                       vec3(0.375, 0.125, 0.625), vec3(-0.125, 0.375, 0.875));
    vec3 tap_ray[4];
    // Per tap, its cascade so far and shadow_matrix[that] * vec4(tap_ray, 0): the tap at view depth d is at
    // d * tap_dir + the matrix's translation, as shadow_matrix * vec4(tap_ray * d, 1) has it
    vec4 tap_dir[4];
    int tap_cascade[4];
    for (int i = 0; i < 4; ++i)
    {
        tap_ray[i] = fsVFogRay(uv + tap_offset[i].xy / fs_vfog_grid.xy);
        tap_dir[i] = vec4(0.0);
        tap_cascade[i] = -1;
    }
    bool shadows = fs_vfog_inject.x > 0.5;

    // The open air's colour fully lit and fully in shadow, for the froxels that are either (most of them), so
    // that fsHeightFogColor runs per froxel only for partial shadow and the sheltered air. The values it would give.
    vec3 lit_color = fsHeightFogColor(blue_light, haze_light, cs, amb, lobe, 1.0, 1.0);
    vec3 shadowed_color = shadows ? fsHeightFogColor(blue_light, haze_light, cs, amb, lobe, 1.0, 0.0) : lit_color;

    // The local lights whose range the column's ray crosses, with the stretch of the ray inside it. The ray
    // stands for a column of a froxel's width, so the range is widened by that width at the light's distance.
    int light_index[FS_VFOG_COLUMN_LIGHTS];
    vec2 light_span[FS_VFOG_COLUMN_LIGHTS];
    // How much each listed light can add along this ray: once the list is full, a light replaces the weakest one
    // it outscores. Taking the first FS_VFOG_COLUMN_LIGHTS in list order dropped arbitrary lights where many
    // overlap, and a column next to one that kept a light showed its fog sphere cut off with hard, froxel wide
    // edges. Neighbouring columns now agree on the lights that matter, and what is left out is the faintest.
    float light_score[FS_VFOG_COLUMN_LIGHTS];
    int light_count = 0;
    float froxel_angle = 2.0 / (fs_vfog_grid.x * fs_vfog_proj.x);
    float grid_end = fs_vfog_depth.y * ray_len;
    if (fs_vfog_inject.w > 0.0)
    {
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
                    // brightness times how near the centre the ray passes, times the length of ray inside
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
    }

    float fade_start = fs_vfog_depth.y * clamp(fs_vfog_inject.z, 0.0, 0.99);
    float room = fs_height_fog_interior.x;       // the fog starts here (0 outdoors)
    float shelter = fs_height_fog_interior.y;    // the air under the roof ends here

    float optical_sum = 0.0;    // the fog's optical depth in front of the slice
    float transmittance = 1.0;  // exp(-optical_sum), as the running product of the slices' own
    vec3 scattered = vec3(0.0);
    // Slice boundaries, exponential in view depth (most slices near the camera): the first slice starts at the
    // camera, boundary z + 1 is near * exp((z + 1) / slices * log(range / near)), each the one before times the
    // ratio, and the last exactly the range
    float boundary = fs_vfog_depth.x;
    float slice_ratio = fs_vfog_depth.w;
    float d_near = 0.0;
    for (int z = 0; z < slices; ++z)
    {
        boundary *= slice_ratio;
        float d_far = (z == slices - 1) ? fs_vfog_depth.y : boundary;
        float d_mid = 0.5 * (d_near + d_far);
        float t_near = d_near * ray_len;
        float t_far = d_far * ray_len;
        float t_mid = d_mid * ray_len;

        // The part of the slice the fog fills: none of the room around the camera
        float thickness = max(t_far - max(t_near, room), 0.0);

        // The fog's extinction at the slice's middle, the height fog's density there
        float h = h0 + rise * t_mid;
        float sigma = fs_height_fog.x * exp(-k * max(h, 0.0));
        // <ID:Weather>
#ifdef ID_WEATHER_FOG
        float fog_open;
        sigma = idWeatherFogDensity(view_dir * t_mid, max(d_far - d_near, d_mid * froxel_angle), sigma, fog_open);
#endif
        // </ID:Weather>

        vec3 light = plain_color;
        if (thickness > 0.0 && sigma > 0.0)
        {
            // Sun or moon visibility over the froxel
            float vis = 1.0;
            if (shadows)
            {
                vis = 0.0;
                for (int i = 0; i < 4; ++i)
                {
                    float d = mix(d_near, d_far, tap_offset[i].z);
                    int cascade = fsVFogCascade(d);
                    if (cascade > 3)
                    {
                        vis += 1.0;     // beyond the last cascade: lit
                        continue;
                    }
                    if (cascade != tap_cascade[i])
                    {
                        tap_cascade[i] = cascade;
                        tap_dir[i] = shadow_matrix[cascade] * vec4(tap_ray[i], 0.0);
                    }
                    vis += fsVFogShadowSample(cascade, d * tap_dir[i] + shadow_matrix[cascade][3]);
                }
                vis *= 0.25;
            }

            bool sheltered = t_mid < shelter;
            float amb_scale = sheltered ? 1.0 - fs_height_fog_interior.z : 1.0;
            float sun_scale = sheltered ? 1.0 - fs_height_fog_interior.w : 1.0;
            // <ID:Weather>
#ifdef ID_WEATHER_FOG
            amb_scale *= mix(0.25, 1.0, fog_open);
            sheltered = sheltered || fog_open < 1.0;
#endif
            // </ID:Weather>
            if (!sheltered && vis >= 1.0)
            {
                light = lit_color;
            }
            else if (!sheltered && vis <= 0.0)
            {
                light = shadowed_color;
            }
            else
            {
                light = fsHeightFogColor(blue_light, haze_light, cs, amb, lobe, amb_scale, sun_scale * vis);
            }

            // Ease to the plain fog's light (unshadowed, even ambient) toward the end of the range
            float fade = smoothstep(fade_start, fs_vfog_depth.y, d_mid);
            if (fade > 0.0)
            {
                vec3 unshadowed = sheltered ? fsHeightFogColor(blue_light, haze_light, cs, amb_plain, lobe, amb_scale, sun_scale)
                                            : plain_color;
                light = mix(light, unshadowed, fade);
            }

            // Local lights, through the same phase function, scaled like the stock surface falloff. One point at
            // the column's centre and the slice's middle made small lights and projector cone edges shimmer and pop
            // as the camera moved and the froxels slid across them, so there the light is averaged over the same
            // four points spread through the froxel as the sun shadow taps. Where the light varies smoothly across
            // the froxel (a light much bigger than it, away from a projector's cone edge) one point is the same
            // average, so the four are only taken where they make a difference.
            if (light_count > 0)
            {
                vec3 local_light = vec3(0.0);
                // the froxel's size: its depth and its width at its middle
                float froxel_size = max(d_far - d_near, d_mid * froxel_angle);
                vec3 p_mid = view_dir * t_mid;
                for (int j = 0; j < light_count; ++j)
                {
                    // the slice's stretch of the ray against the light's (both widened by the froxel's width)
                    if (t_far < light_span[j].x || t_near > light_span[j].y)
                    {
                        continue;
                    }
                    int i = light_index[j];
                    vec4 lp = fs_vfog_lights[i * 3];
                    vec4 lc = fs_vfog_lights[i * 3 + 1];
                    vec4 ld = fs_vfog_lights[i * 3 + 2];

                    vec3 lv0 = lp.xyz - p_mid;
                    float r0 = length(lv0);
                    if (r0 >= lp.w + froxel_size)
                    {
                        continue;   // no part of the froxel is in its reach
                    }
                    bool smooth_here = lp.w > 6.0 * froxel_size && r0 < lp.w - froxel_size;
#ifdef FS_PHYSICAL_LIGHTS
                    // The inverse square changes fast near the light: one tap at the middle would miss the peak
                    // of a froxel close to it, so those take the four taps as well
                    smooth_here = smooth_here && r0 > 3.0 * froxel_size;
#endif
                    if (smooth_here && ld.w >= -1.0)
                    {
                        // Projector: the cone's factor is flat (0 or 1) across the froxel unless its edge is near.
                        // The froxel spans about froxel_size / r0 radians seen from the light, which moves the
                        // cosine by at most that much.
                        float c0 = dot(-lv0 / max(r0, 1e-4), ld.xyz);
                        float margin = froxel_size / max(r0, 1e-3);
                        if (c0 < ld.w - margin)
                        {
                            continue;   // wholly outside the cone
                        }
                        smooth_here = c0 > mix(ld.w, 1.0, 0.15) + margin;
                    }
                    int taps = smooth_here ? 1 : 4;
                    vec3 sum = vec3(0.0);
                    for (int k = 0; k < taps; ++k)
                    {
                        vec3 p = p_mid;
                        if (!smooth_here)
                        {
                            p = tap_ray[k] * mix(d_near, d_far, tap_offset[k].z);
                        }
                        vec3 lv = lp.xyz - p;
                        float r = length(lv);
                        if (r >= lp.w)
                        {
                            continue;
                        }
                        vec3 to_light = lv / max(r, 1e-4);
                        float atten = fsVFogLightAtten(r / lp.w, lc.w);
                        if (ld.w >= -1.0)
                        {
                            // Projector: its cone, softened over the outer sixth of its angle
                            float c = dot(-to_light, ld.xyz);
                            atten *= smoothstep(ld.w, mix(ld.w, 1.0, 0.15), c);
                        }
                        vec3 tap_dir = p / max(length(p), 1e-4);
                        sum += lc.rgb * (atten * fsHeightFogPhase(dot(tap_dir, to_light), g));
                    }
                    local_light += smooth_here ? sum : 0.25 * sum;
                }
                light += local_light * (fs_vfog_inject.w * (1.0 - fade));
            }
        }

        // Hillaire's step: the in-scattering S = sigma light over the slice, as seen through the fog in front,
        // T (S - S exp(-sigma d)) / sigma, written S (1 - exp(-sigma d)) / sigma with the bracket taken so that it
        // keeps its precision in thin air; S d where sigma is tiny. The slice's own transmittance exp(-sigma d)
        // once, from the same series in thin air.
        float optical = sigma * thickness;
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
        vec3 S = sigma * light;
        vec3 slice_light = (sigma > 1e-7) ? S * (slice_opacity / sigma) : S * thickness;
        scattered += transmittance * slice_light;
        transmittance *= slice_transmittance;
        optical_sum += optical;

        // The scattered light over the fog's opacity so far: its colour. Where no fog lies in front yet, the
        // colour of this slice's light, so the grid blends smoothly into the fog that follows. The series while
        // the fog in front is thin, for its precision.
        float opacity = (optical_sum < 1e-3) ? optical_sum * (1.0 - 0.5 * optical_sum) : 1.0 - transmittance;
        vec3 ratio = (opacity > 1e-9) ? scattered / opacity : light;
        imageStore(fs_vfog_out, ivec3(col, z), vec4(ratio, opacity));

        d_near = d_far;
    }
}


#else // FS_VFOG_FROXEL

// Per column (fsVolumetricFogC.glsl, FS_VFOG_STAGE_COLUMNS): layer 0 the number of its local lights and the
// last slice to light; layers 1 to that number the lights: index into fs_vfog_lights, the stretch of the
// column's ray inside the light's range. Texture unit 51 during this pass only.
layout(binding = 51) uniform sampler3D fs_vfog_columns;
uniform vec4 fs_vfog_atlas;     // a column's block of slices: across, down

// FSRenderAlphaFroxelLighting: the light a surface in the froxel gets, for the cheap tier of the forward alpha
// (fsFroxelSurfaceLight in fsHeightFogF.glsl). Per froxel: rgb the local lights' irradiance without a direction
// (their colour times the stock falloff and projector cone, over the froxel's points as for the fog), a the
// sun's visibility over the froxel (the most lit of the fog's four shadow taps). Unlike the fog's light it has no
// phase function and no sky: the surfaces take the sky and the sun's N.L per pixel with their own normal.
// Image unit 7, this pass only. x: 1 to write it, y: 1 to sample the sun shadow for it (fully lit otherwise).
layout(binding = 7, rgba16f) uniform writeonly image3D fs_vfog_surface_out;
uniform vec4 fs_vfog_surface;

// The alpha holds the slice's optical depth times this, so the thin slices near the camera stay normal half
// floats (fsVolumetricFogC.glsl divides it back out)
const float FS_VFOG_OPTICAL_SCALE = 512.0;

void main()
{
    ivec2 block = ivec2(fs_vfog_atlas.xy);
    ivec2 pixel = ivec2(gl_FragCoord.xy);
    ivec2 col = pixel / block;
    ivec2 sub = pixel - col * block;
    int z = sub.y * block.x + sub.x;
    int slices = int(fs_vfog_grid.z);
    if (z >= slices || any(greaterThanEqual(col, ivec2(fs_vfog_grid.xy))))
    {
        discard;
    }
    // Past the last slice the haze or the alpha can read (the farthest scene depth around the column): never
    // integrated or read, so not lit
    vec4 info = texelFetch(fs_vfog_columns, ivec3(col, 0), 0);
    if (z > int(info.y))
    {
        discard;
    }
    int light_count = min(int(info.x), FS_VFOG_COLUMN_LIGHTS);
    bool surface = fs_vfog_surface.x > 0.5;

    vec2 uv = (vec2(col) + 0.5) / fs_vfog_grid.xy;
    vec3 ray = fsVFogRay(uv);
    float ray_len = length(ray);
    vec3 view_dir = ray / ray_len;

    // The slice's boundaries: the first starts at the camera, boundary z + 1 is near * exp((z + 1) / slices *
    // log(range / near)) and the last exactly the range (the running product of the column walk, in closed form)
    float slice_log = fs_vfog_depth.z * fs_vfog_grid.w;
    float d_near = (z == 0) ? 0.0 : fs_vfog_depth.x * exp(float(z) * slice_log);
    float d_far = (z == slices - 1) ? fs_vfog_depth.y : fs_vfog_depth.x * exp(float(z + 1) * slice_log);
    float d_mid = 0.5 * (d_near + d_far);
    float t_near = d_near * ray_len;
    float t_far = d_far * ray_len;
    float t_mid = d_mid * ray_len;

    // The fog here: none under water (the water fog takes over; no light and no fog integrate to zero as
    // before) and none in the room around the camera
    float eye_height = waterPlane.w;
    bool underwater = eye_height <= 0.0;
    float room = fs_height_fog_interior.x;       // the fog starts here (0 outdoors)
    float shelter = fs_height_fog_interior.y;    // the air under the roof ends here
    float thickness = underwater ? 0.0 : max(t_far - max(t_near, room), 0.0);
    float h0 = eye_height - fs_height_fog.z;
    float rise = dot(view_dir, waterPlane.xyz);
    float k = max(fs_height_fog.y, 0.0);
    float g = clamp(fs_height_fog_scatter.x, 0.0, 0.95);
    float sigma = fs_height_fog.x * exp(-k * max(h0 + rise * t_mid, 0.0));
    // <ID:Weather>
#ifdef ID_WEATHER_FOG
    float fog_open;
    sigma = idWeatherFogDensity(view_dir * t_mid, max(d_far - d_near, d_mid * 2.0 / (fs_vfog_grid.x * fs_vfog_proj.x)), sigma, fog_open);
#endif
    // </ID:Weather>
    bool fog = thickness > 0.0 && sigma > 0.0;

    // The sky's light along this column, before shadows: the same terms as the plain fog
    vec3 blue_light, haze_light, cs, amb;
    float lobe;
    fsHeightFogLight(view_dir, blue_light, haze_light, cs, amb, lobe);
    vec3 amb_plain = amb;

    if (!fog && !surface)
    {
        // No fog here: the plain fog's colour, which the integration shows until fog lies in front
        frag_color = underwater ? vec4(0.0) : vec4(fsHeightFogColor(blue_light, haze_light, cs, amb_plain, lobe, 1.0, 1.0), 0.0);
        return;
    }

    // The four fixed points spread over the froxel, as the column walk takes them
    const vec3 tap_offset[4] = vec3[4](vec3(-0.375, -0.125, 0.125), vec3(0.125, -0.375, 0.375),
                                       vec3(0.375, 0.125, 0.625), vec3(-0.125, 0.375, 0.875));
    vec3 tap_ray[4];
    for (int i = 0; i < 4; ++i)
    {
        tap_ray[i] = fsVFogRay(uv + tap_offset[i].xy / fs_vfog_grid.xy);
    }

    // Sun or moon visibility over the froxel, taken once for the fog and the surfaces
    bool fog_shadow = fog && fs_vfog_inject.x > 0.5;
    bool surface_shadow = surface && fs_vfog_surface.y > 0.5;
    float vis = 1.0;
    // For the surfaces the most lit of the taps, not their average: a surface in the froxel (a head of hair at
    // 20 m sits inside a slice almost a metre deep) shades the taps behind it from the sun, which on its own lit
    // side would read as half in shadow. A caster that shades the whole froxel (a building, a tree) still does.
    float surface_vis = 1.0;
    if (fog_shadow || surface_shadow)
    {
        vis = 0.0;
        surface_vis = 0.0;
        for (int i = 0; i < 4; ++i)
        {
            float d = mix(d_near, d_far, tap_offset[i].z);
            int cascade = fsVFogCascade(d);
            float tap = 1.0;    // beyond the last cascade: lit
            if (cascade <= 3)
            {
                tap = fsVFogShadowSample(cascade, shadow_matrix[cascade] * vec4(tap_ray[i] * d, 1.0));
            }
            vis += tap;
            surface_vis = max(surface_vis, tap);
        }
        vis *= 0.25;
    }

    // Local lights, as the column walk lights them (see there for the one point or four): through the fog's
    // phase function for the fog, without it for the surfaces
    bool fog_lights = fog && fs_vfog_inject.w > 0.0;
    vec3 fog_local = vec3(0.0);
    vec3 surface_local = vec3(0.0);
    if (light_count > 0 && (fog_lights || surface))
    {
        float froxel_angle = 2.0 / (fs_vfog_grid.x * fs_vfog_proj.x);
        float froxel_size = max(d_far - d_near, d_mid * froxel_angle);
        vec3 p_mid = view_dir * t_mid;
        for (int j = 0; j < light_count; ++j)
        {
            vec4 entry = texelFetch(fs_vfog_columns, ivec3(col, j + 1), 0);
            if (t_far < entry.y || t_near > entry.z)
            {
                continue;
            }
            int i = int(entry.x);
            vec4 lp = fs_vfog_lights[i * 3];
            vec4 lc = fs_vfog_lights[i * 3 + 1];
            vec4 ld = fs_vfog_lights[i * 3 + 2];

            vec3 lv0 = lp.xyz - p_mid;
            float r0 = length(lv0);
            if (r0 >= lp.w + froxel_size)
            {
                continue;   // no part of the froxel is in its reach
            }
            bool smooth_here = lp.w > 6.0 * froxel_size && r0 < lp.w - froxel_size;
#ifdef FS_PHYSICAL_LIGHTS
            // The inverse square changes fast near the light: one tap at the middle would miss the peak
            // of a froxel close to it, so those take the four taps as well
            smooth_here = smooth_here && r0 > 3.0 * froxel_size;
#endif
            if (smooth_here && ld.w >= -1.0)
            {
                float c0 = dot(-lv0 / max(r0, 1e-4), ld.xyz);
                float margin = froxel_size / max(r0, 1e-3);
                if (c0 < ld.w - margin)
                {
                    continue;   // wholly outside the cone
                }
                smooth_here = c0 > mix(ld.w, 1.0, 0.15) + margin;
            }
            int taps = smooth_here ? 1 : 4;
            vec3 fog_sum = vec3(0.0);
            vec3 surface_sum = vec3(0.0);
            for (int t = 0; t < taps; ++t)
            {
                vec3 p = smooth_here ? p_mid : tap_ray[t] * mix(d_near, d_far, tap_offset[t].z);
                vec3 lv = lp.xyz - p;
                float r = length(lv);
                if (r >= lp.w)
                {
                    continue;
                }
                vec3 to_light = lv / max(r, 1e-4);
                float atten = fsVFogLightAtten(r / lp.w, lc.w);
                if (ld.w >= -1.0)
                {
                    // Projector: its cone, softened over the outer sixth of its angle
                    float c = dot(-to_light, ld.xyz);
                    atten *= smoothstep(ld.w, mix(ld.w, 1.0, 0.15), c);
                }
                surface_sum += lc.rgb * atten;
                if (fog_lights)
                {
                    vec3 tap_dir = p / max(length(p), 1e-4);
                    fog_sum += lc.rgb * (atten * fsHeightFogPhase(dot(tap_dir, to_light), g));
                }
            }
            float share = smooth_here ? 1.0 : 0.25;
            fog_local += fog_sum * share;
            surface_local += surface_sum * share;
        }
    }

    if (surface)
    {
        imageStore(fs_vfog_surface_out, ivec3(col, z), vec4(surface_local, surface_shadow ? surface_vis : 1.0));
    }

    if (underwater)
    {
        frag_color = vec4(0.0);
        return;
    }
    if (!fog)
    {
        frag_color = vec4(fsHeightFogColor(blue_light, haze_light, cs, amb_plain, lobe, 1.0, 1.0), 0.0);
        return;
    }
    amb *= fsVFogSkyAmbient(view_dir, g);

    float fog_vis = fog_shadow ? vis : 1.0;
    bool sheltered = t_mid < shelter;
    float amb_scale = sheltered ? 1.0 - fs_height_fog_interior.z : 1.0;
    float sun_scale = sheltered ? 1.0 - fs_height_fog_interior.w : 1.0;
    // <ID:Weather>
#ifdef ID_WEATHER_FOG
    amb_scale *= mix(0.25, 1.0, fog_open);
#endif
    // </ID:Weather>
    vec3 light = fsHeightFogColor(blue_light, haze_light, cs, amb, lobe, amb_scale, sun_scale * fog_vis);

    // Ease to the plain fog's light (unshadowed, even ambient) toward the end of the range
    float fade_start = fs_vfog_depth.y * clamp(fs_vfog_inject.z, 0.0, 0.99);
    float fade = smoothstep(fade_start, fs_vfog_depth.y, d_mid);
    if (fade > 0.0)
    {
        vec3 unshadowed = fsHeightFogColor(blue_light, haze_light, cs, amb_plain, lobe, amb_scale, sun_scale);
        light = mix(light, unshadowed, fade);
    }
    if (fog_lights)
    {
        light += fog_local * (fs_vfog_inject.w * (1.0 - fade));
    }

    frag_color = vec4(light, sigma * thickness * FS_VFOG_OPTICAL_SCALE);
}
#endif // FS_VFOG_FROXEL
