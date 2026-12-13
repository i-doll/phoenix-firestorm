/**
 * @file class1/deferred/fsHeightFogF.glsl
 *
 * $LicenseInfo:firstyear=2026&license=viewerlgpl$
 * Phoenix Firestorm Viewer Source Code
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

// Exponential height fog (FSRenderHeightFog). Compiled with the basic shaders and attached next to
// waterFogF.glsl only while the global define FS_HEIGHT_FOG is set. Used by the deferred haze pass
// (hazeF.glsl) for opaque pixels and the sky, and by applySkyAndWaterFog (waterFogF.glsl) for
// forward rendered alpha above the water.
//
// The air's density is fs_height_fog.x at the fog's base height and below it, and falls off as
// exp(-falloff * h) at h meters above it. Its integral along the straight line from the camera to
// what a pixel sees has a closed form, so the fog costs a handful of instructions per pixel.
// Heights come from waterPlane (view space, normalised), so they follow every camera the viewer
// renders from, reflection probes included, without uniforms of their own.
//
// The fog is lit like the sky's own haze (calcAtmosphericVars): the horizon colours lit by the
// ambient and the sun or moon light the atmosphere lets through, the haze share of it scattered
// toward the camera by a Henyey-Greenstein lobe around the light. Same conventions as the sun rays
// (fsSunRaysF.glsl): density per meter, anisotropy 0 for even scattering, falloff per meter.

uniform vec4 fs_height_fog;         // density per meter at the base height, height falloff per meter,
                                    // base height above the water (m), maximum opacity
uniform vec4 fs_height_fog_color;   // linear tint, then 1 to take the hue from the sky or 0 for the tint's own
uniform vec2 fs_height_fog_scatter; // anisotropy (0 even, toward 1 around the light), distance for the sky (m)

// Rooms around the camera (FSRenderHeightFogInteriors, fsfoginterior.cpp), main view only:
// distance along the ray where the fog starts (the room's radius while indoors), distance where
// the sheltered air around the camera ends, and the share of the ambient and of the sun or moon
// light that sheltered air does not get. All zero: the plain fog.
uniform vec4 fs_height_fog_interior;

// The region's wind (FSRenderWindEffects, fswindfield.cpp), deferred haze pass only: a faint
// patchy density that drifts with the wind. xy: the camera in noise cells, carried back against
// the wind and wrapped where the noise repeats (256 cells); z: noise cells per meter; w: depth,
// 0 for the plain fog (the forward alpha programs never set it). Gusts reach every program
// through fs_height_fog.x.
uniform vec4 fs_fog_wind;
uniform vec3 fs_fog_wind_x;     // the world's east axis in view space
uniform vec3 fs_fog_wind_y;     // the world's north axis in view space

uniform vec4 waterPlane;
uniform vec3 sun_dir;   // view space, toward the light
uniform vec3 moon_dir;

// The sky's settings (atmosphericsFuncs.glsl)
uniform vec3  lightnorm;
uniform vec3  sunlight_color;
uniform vec3  moonlight_color;
uniform int   sun_up_factor;
uniform vec3  ambient_color;
uniform vec3  blue_horizon;
uniform vec3  blue_density;
uniform float haze_horizon;
uniform float haze_density;
uniform float cloud_shadow;
uniform float density_multiplier;
uniform float max_y;
uniform float sky_hdr_scale;

vec3 srgb_to_linear(vec3 col);

// <ID:Weather>
#ifdef ID_WEATHER_FOG
float idWeatherFogOpacity(vec3 view_dir, float dist, float h0, float rise, bool sky, float plain, out float cover); // idWeatherFogF.glsl
float idWeatherFogStretch(vec3 view_dir, float start, float dist, float h0, float rise, bool sky);
float idWeatherFogAirShare(vec3 view_dir, float dist, bool sky);
uniform vec4 id_fog_view;
#endif
// </ID:Weather>

// Integral over height of the density relative to the base: h below the base (even density
// there), (1 - exp(-k h)) / k above it.
float fsHeightFogPrimitive(float h, float k)
{
    if (h <= 0.0)
    {
        return h;
    }
    float x = k * h;
    return (x < 1e-4) ? h * (1.0 - 0.5 * x) : (1.0 - exp(-x)) / k;
}

// Hash of a noise cell, wrapped by mask so the noise repeats, 0 to 1
float fsFogWindHash(ivec2 cell, int mask)
{
    uvec2 c = uvec2(cell & ivec2(mask));
    uint h = (c.x * 0x8da6b343u) ^ (c.y * 0xd8163841u);
    h ^= h >> 16u;
    h *= 0x7feb352du;
    h ^= h >> 15u;
    h *= 0x846ca68bu;
    h ^= h >> 16u;
    return float(h >> 8u) * (1.0 / 16777216.0);
}

// Smooth value noise, 0 to 1, repeating every mask + 1 cells
float fsFogWindValue(vec2 p, int mask)
{
    vec2 i = floor(p);
    vec2 f = p - i;
    vec2 w = f * f * (3.0 - 2.0 * f);
    ivec2 c = ivec2(i);
    float a = fsFogWindHash(c, mask);
    float b = fsFogWindHash(c + ivec2(1, 0), mask);
    float d = fsFogWindHash(c + ivec2(0, 1), mask);
    float e = fsFogWindHash(c + ivec2(1, 1), mask);
    return mix(mix(a, b, w.x), mix(d, e, w.x), w.y);
}

// Two octaves; the second repeats every 512 of its cells, the same 256 of the first
float fsFogWindNoise(vec2 p)
{
    return 0.65 * fsFogWindValue(p, 255) + 0.35 * fsFogWindValue(p * 2.0 + vec2(17.0, 5.0), 511);
}

// Density factor along a ray: the noise at three points of its first six cells. A long ray
// crosses many patches, so it sees their average: the swing shrinks with the distance.
// Exactly 1 for the plain fog.
float fsHeightFogWindScale(vec3 view_dir, float dist)
{
    if (fs_fog_wind.w <= 0.0)
    {
        return 1.0;
    }
    float cells_per_m = fs_fog_wind.z;
    float reach = min(dist, 6.0 / cells_per_m);
    vec2 span = vec2(dot(view_dir, fs_fog_wind_x), dot(view_dir, fs_fog_wind_y)) * (cells_per_m * reach);
    float n = fsFogWindNoise(fs_fog_wind.xy + span * (1.0 / 6.0))
            + fsFogWindNoise(fs_fog_wind.xy + span * 0.5)
            + fsFogWindNoise(fs_fog_wind.xy + span * (5.0 / 6.0));
    float swing = (2.0 / 3.0) * n - 1.0;
    float average = inversesqrt(1.0 + dist * cells_per_m);
    return max(1.0 + 2.0 * fs_fog_wind.w * average * swing, 0.0);
}

// Opacity of the fog between heights h0 (camera) and h1 (end of the ray), dist meters apart,
// with the density scaled by density_scale (the wind's patches, 1 without).
// The relative density averaged along a straight ray is the average over height, the integral
// above divided by the rise. Rays that hardly rise take the density halfway along.
float fsHeightFogOpacity(float h0, float h1, float dist, float density_scale)
{
    float k = max(fs_height_fog.y, 0.0);
    float dh = h1 - h0;
    float mean_density;
    if (abs(dh) < 0.5)
    {
        mean_density = exp(-k * max(0.5 * (h0 + h1), 0.0));
    }
    else
    {
        mean_density = (fsHeightFogPrimitive(h1, k) - fsHeightFogPrimitive(h0, k)) / dh;
    }
    float optical_depth = fs_height_fog.x * density_scale * dist * mean_density;
    return min(1.0 - exp(-optical_depth), fs_height_fog.w);
}

// Henyey-Greenstein, scaled so that even scattering is 1 (as in fsSunRaysF.glsl)
float fsHeightFogPhase(float cos_theta, float g)
{
    float g2 = g * g;
    float denom = 1.0 + g2 - 2.0 * g * cos_theta;
    // Capped: near g = 1 the peak grows without bound and blows out bloom
    return min((1.0 - g2) / (denom * sqrt(denom)), 16.0);
}

// The sky's light the fog scatters toward the camera along view_dir, before the dimming for air
// under a roof: blue_light and haze_light are the sky's blue and haze horizon colours by their
// weights, cs the sun or moon light through the atmosphere, amb the ambient and lobe the
// scattering lobe toward the camera. fsHeightFogColor takes the colour from them, so the fog
// indoors evaluates them once for its near and far stretches.
void fsHeightFogLight(vec3 view_dir, out vec3 blue_light, out vec3 haze_light, out vec3 cs, out vec3 amb, out float lobe)
{
    // The sun or moon light through the atmosphere, as calcAtmosphericVars has it
    vec3 sunlight = (sun_up_factor == 1) ? sunlight_color : moonlight_color;
    vec3 light_atten = (blue_density + vec3(haze_density * 0.25)) * (density_multiplier * max_y);
    sunlight *= exp(-light_atten / max(1e-6, lightnorm.y));

    vec3 combined_haze = max(blue_density + vec3(haze_density), vec3(1e-6));
    vec3 blue_weight = blue_density / combined_haze;
    vec3 haze_weight = vec3(haze_density) / combined_haze;

    amb = ambient_color + (vec3(1.0) - ambient_color) * cloud_shadow * 0.5;
    cs = sunlight * (1.0 - cloud_shadow);

    vec3 light_dir = (sun_up_factor == 1) ? sun_dir : moon_dir;
    float g = clamp(fs_height_fog_scatter.x, 0.0, 0.95);
    lobe = fsHeightFogPhase(dot(view_dir, normalize(light_dir)), g);

    blue_light = blue_horizon * blue_weight;
    haze_light = haze_horizon * haze_weight;
}

// Linear HDR colour of the light the fog scatters toward the camera, from fsHeightFogLight's
// terms. amb_scale and sun_scale (0-1) dim the ambient and the sun or moon light, for air under a
// roof.
vec3 fsHeightFogColor(vec3 blue_light, vec3 haze_light, vec3 cs, vec3 amb, float lobe, float amb_scale, float sun_scale)
{
    amb *= clamp(amb_scale, 0.0, 1.0);
    cs *= clamp(sun_scale, 0.0, 1.0);

    // The sky's haze colour with the sun's share scattered by the lobe, converted the way
    // atmosFragLighting converts the haze
    vec3 col = blue_light * (cs + amb) + haze_light * (cs * lobe + amb);
    // Clamp after the conversion and by the peak channel, so a bright lobe keeps its hue.
    // 1174 is srgb_to_linear(20), the old per channel cap of 10 doubled.
    col = srgb_to_linear(col * 2.0);
    col *= min(1.0, 1174.0 / max(max(col.r, max(col.g, col.b)), 1e-6));
    col *= sky_hdr_scale;

    if (fs_height_fog_color.a > 0.5)
    {
        return col * fs_height_fog_color.rgb;
    }
    // The tint's own hue at the sky's brightness, so it still follows day and night
    return fs_height_fog_color.rgb * dot(col, vec3(0.2126, 0.7152, 0.0722));
}

#ifdef FS_VOLUMETRIC_FOG
// Volumetric fog (FSRenderVolumetricFog, fsvolumetricfog.cpp and fsVolumetricFogInjectF.glsl): near the main
// camera the fog's colour comes from a froxel grid that knows the sun's shadows, the sky probe's direction and
// the local lights. Each texel holds the light scattered between the camera and the far edge of its slice
// divided by the fog's opacity there (Patry, Ghost of Tsushima, SIGGRAPH 2021 Advances, slide 105), so the
// grid gives the colour and the exact analytic opacity of this file still gives the amount, per pixel.
// Built for the main view only; fs_vfog.x is 0 in every other pass and the plain fog is drawn.
#if __VERSION__ >= 420
layout(binding = 43) uniform sampler3D fs_vfog_volume;
#else
uniform sampler3D fs_vfog_volume;
#endif
uniform vec4 fs_vfog;       // 1 while the grid applies, its range (view depth, m), the view depth of the first slice
                            // boundary (m), 1 / log(range / that)
uniform vec4 fs_vfog_grid;  // columns, rows, slices, 1 / slices
uniform vec4 fs_vfog_proj;  // the main camera's projection: P[0][0], P[1][1], P[2][0], P[2][1]

// <ID:Weather>
#ifdef ID_WEATHER_FOG
float id_fog_grid_opacity = 0.0;    // the grid's own opacity where fsVolumetricFogLookup last read it
#endif
// </ID:Weather>

// Whether the grid applies along view_dir (it is on, there is fog and the ray goes forward); if so, near_color
// is its colour at dist meters (at the grid's end past it) and depth the view depth at dist
bool fsVolumetricFogLookup(vec3 view_dir, float dist, float total, out vec3 near_color, out float depth)
{
    near_color = vec3(0.0);
    depth = 0.0;
    if (fs_vfog.x < 0.5 || total <= 0.0)
    {
        return false;
    }
    float vz = -view_dir.z;     // view depth per meter along the ray
    if (vz <= 1e-3)
    {
        return false;
    }

    // Where the grid's column and slice are: the main camera's projection, the slices' exponential depths
    vec2 uv = (fs_vfog_proj.xy * view_dir.xy / vz - fs_vfog_proj.zw) * 0.5 + 0.5;
    float range = fs_vfog.y;
    depth = dist * vz;
    float s = log(max(min(depth, range), fs_vfog.z) / fs_vfog.z) * fs_vfog.w;
    // Texel z holds the value at the far edge of slice z, at s = (z + 1) / slices
    vec3 tc = vec3(clamp(uv, vec2(0.0), vec2(1.0)), clamp(s - 0.5 * fs_vfog_grid.w, 0.0, 1.0));
    // <ID:Weather>
#ifdef ID_WEATHER_FOG
    vec4 id_grid = textureLod(fs_vfog_volume, tc, 0.0);
    near_color = id_grid.rgb;
    id_fog_grid_opacity = id_grid.a;
#else
    // </ID:Weather>
    near_color = textureLod(fs_vfog_volume, tc, 0.0).rgb;
    // <ID:Weather>
#endif
    // </ID:Weather>
    return true;
}

// FSRenderAlphaFroxelLighting: the cheap tier of the forward alpha (distant avatars' alpha, cheap particles) takes
// the sun's shadow and the local lights from the froxel grid instead of a shadow tap and a light loop per pixel.
// The inject writes, per froxel, the local lights' irradiance without a direction (rgb) and the sun's visibility
// over the froxel (a, the most lit of its four shadow taps). Texture unit 52, bound by fsvolumetricfog.cpp; fs_alpha_froxel is 1 while this
// frame's grid has it (the main view only: never HUDs, reflections, probes or impostors).
#if __VERSION__ >= 420
layout(binding = 52) uniform sampler3D fs_vfog_surface_volume;
#else
uniform sampler3D fs_vfog_surface_volume;
#endif
uniform float fs_alpha_froxel;

// The surface light at pos (view space); false while there is none or past the grid's range, where the caller
// lights as it would without the grid
bool fsFroxelSurfaceLight(vec3 pos, out vec4 light)
{
    light = vec4(0.0, 0.0, 0.0, 1.0);
    float depth = -pos.z;
    if (fs_vfog.x < 0.5 || fs_alpha_froxel < 0.5 || depth <= 1e-3 || depth > fs_vfog.y)
    {
        return false;
    }
    vec2 uv = (fs_vfog_proj.xy * pos.xy / depth - fs_vfog_proj.zw) * 0.5 + 0.5;
    float s = log(max(depth, fs_vfog.z) / fs_vfog.z) * fs_vfog.w;
    // Texel z holds the froxel around the middle of slice z, at s = (z + 0.5) / slices
    vec3 tc = vec3(clamp(uv, vec2(0.0), vec2(1.0)), clamp(s, 0.0, 1.0));
    light = textureLod(fs_vfog_surface_volume, tc, 0.0);
    return true;
}

// The fog's colour along view_dir: the grid's within its range, beyond it the analytic far_color for the rest.
// grid, near_color and depth are what fsVolumetricFogLookup gave for the ray, which fsHeightFog takes once,
// first to see whether the ray lies wholly within the grid and then here. start is where the fog starts (the
// room's radius indoors, else 0), h0 the camera's height above the fog's base, rise the height gained per
// meter, wind the wind's density scale, total the fog's opacity over the whole ray. far_color unchanged when
// the grid does not apply.
vec3 fsVolumetricFogColor(bool grid, vec3 near_color, float depth, vec3 view_dir, float start, float h0, float rise, float wind, vec3 far_color, float total)
{
    if (!grid)
    {
        return far_color;
    }
    float range = fs_vfog.y;
    float vz = -view_dir.z;
    if (depth <= range)
    {
        return near_color;
    }

    // Past the grid: its colour for the fog in front of its end, the analytic colour for the rest, by their
    // shares of the opacity (premultiplied, so the two meet without a seam at the grid's end)
    float t_end = range / vz;
    float near_opacity = 0.0;
    if (t_end > start)
    {
        near_opacity = fsHeightFogOpacity(h0 + rise * start, h0 + rise * t_end, t_end - start, wind);
    }
    near_opacity = min(near_opacity, total);
    return (near_color * near_opacity + far_color * (total - near_opacity)) / total;
}
#endif

// Fog toward a view space position: rgb is its colour, a its opacity. For the sky (sky true),
// pos only gives the direction and the ray runs fs_height_fog_scatter.y meters. None while the
// camera is under water, where the water fog takes over.
vec4 fsHeightFog(vec3 pos, bool sky)
{
    float eye_height = waterPlane.w; // signed distance from the camera, at the origin, to the water
    if (eye_height <= 0.0)
    {
        return vec4(0.0);
    }

    float len = length(pos);
    vec3 view_dir = pos / max(len, 1e-6);
    float dist = sky ? fs_height_fog_scatter.y : len;

    float h0 = eye_height - fs_height_fog.z;
    float rise = dot(view_dir, waterPlane.xyz);
    float wind = fsHeightFogWindScale(view_dir, dist);

    if (fs_height_fog_interior.y > 0.0)
    {
        // Indoors the fog starts at d0, so the room stays clear while windows and doors still
        // show the fog outside. Between d0 and d1 the air is under the roof: it gets only part
        // of the sky's and the sun's light. Beyond d1 it is lit as usual.
        float d0 = clamp(fs_height_fog_interior.x, 0.0, dist);
        float d1 = clamp(fs_height_fog_interior.y, d0, dist);
        float ha = h0 + rise * d0;
        float hb = h0 + rise * d1;
        float near_opacity = fsHeightFogOpacity(ha, hb, d1 - d0, wind);
        float far_opacity = fsHeightFogOpacity(hb, h0 + rise * dist, dist - d1, wind);

        // Near stretch over the far one, then held to the maximum opacity
        float total = 1.0 - (1.0 - near_opacity) * (1.0 - far_opacity);
        float capped = min(total, fs_height_fog.w);
        if (capped <= 0.0)
        {
            return vec4(0.0);
        }
#ifdef FS_VOLUMETRIC_FOG
        // Within the grid's range its colour is all there is: the analytic light is not evaluated.
        // Past it the same lookup gives the near colour below.
        vec3 grid_color;
        float grid_depth;
        bool grid = fsVolumetricFogLookup(view_dir, dist, capped, grid_color, grid_depth);
        if (grid && grid_depth <= fs_vfog.y)
        {
            return vec4(grid_color, capped);
        }
#endif

        vec3 blue_light, haze_light, cs, amb;
        float lobe;
        fsHeightFogLight(view_dir, blue_light, haze_light, cs, amb, lobe);
        vec3 far_color = fsHeightFogColor(blue_light, haze_light, cs, amb, lobe, 1.0, 1.0);
#ifdef FS_VOLUMETRIC_FOG
        // The grid lit the sheltered air itself, so past its range only the open air's colour is needed
        if (fs_vfog.x >= 0.5)
        {
            return vec4(fsVolumetricFogColor(grid, grid_color, grid_depth, view_dir, d0, h0, rise, wind, far_color, capped), capped);
        }
#endif
        vec3 near_color = fsHeightFogColor(blue_light, haze_light, cs, amb, lobe, 1.0 - fs_height_fog_interior.z, 1.0 - fs_height_fog_interior.w);

        // premultiplied
        vec3 premul = near_color * near_opacity + far_color * far_opacity * (1.0 - near_opacity);
        return vec4(premul / total, capped);
    }

    float h1 = h0 + rise * dist;
    float opacity = fsHeightFogOpacity(h0, h1, dist, wind);
    // <ID:Weather>
#ifdef ID_WEATHER_FOG
    float fog_cover = 0.0;
#ifdef FS_VOLUMETRIC_FOG
    float fog_air = 1.0;
    vec3 grid_color;
    float grid_depth;
    float grid_near = -1.0;
    bool grid;
    if (id_fog_view.w > 0.5)
    {
        grid = fsVolumetricFogLookup(view_dir, dist, 1e-6, grid_color, grid_depth);
        if (grid)
        {
            fog_air = idWeatherFogAirShare(view_dir, dist, sky);
            if (grid_depth <= fs_vfog.y)
            {
                return vec4(grid_color, id_fog_grid_opacity * fog_air);
            }
            grid_near = min(id_fog_grid_opacity, fs_height_fog.w);
            float far_opacity = idWeatherFogStretch(view_dir, fs_vfog.y / -view_dir.z, dist, h0, rise, sky);
            opacity = min(1.0 - (1.0 - grid_near) * (1.0 - far_opacity), fs_height_fog.w);
        }
        else
        {
            opacity = idWeatherFogOpacity(view_dir, dist, h0, rise, sky, opacity, fog_cover);
        }
    }
    else
    {
        opacity = idWeatherFogOpacity(view_dir, dist, h0, rise, sky, opacity, fog_cover);
        grid = fsVolumetricFogLookup(view_dir, dist, opacity, grid_color, grid_depth);
        if (grid && grid_depth <= fs_vfog.y)
        {
            return vec4(grid_color, opacity);
        }
    }
#else
    opacity = idWeatherFogOpacity(view_dir, dist, h0, rise, sky, opacity, fog_cover);
#endif
#else
    // </ID:Weather>
#ifdef FS_VOLUMETRIC_FOG
    // Within the grid's range its colour is all there is: the analytic light is not evaluated.
    // Past it the same lookup gives the near colour below.
    vec3 grid_color;
    float grid_depth;
    bool grid = fsVolumetricFogLookup(view_dir, dist, opacity, grid_color, grid_depth);
    if (grid && grid_depth <= fs_vfog.y)
    {
        return vec4(grid_color, opacity);
    }
#endif
    // <ID:Weather>
#endif
    // </ID:Weather>

    vec3 blue_light, haze_light, cs, amb;
    float lobe;
    fsHeightFogLight(view_dir, blue_light, haze_light, cs, amb, lobe);
    // <ID:Weather>
#ifdef ID_WEATHER_FOG
    vec3 color = fsHeightFogColor(blue_light, haze_light, cs, amb, lobe, mix(1.0, 0.25, fog_cover), 1.0);
#else
    // </ID:Weather>
    vec3 color = fsHeightFogColor(blue_light, haze_light, cs, amb, lobe, 1.0, 1.0);
    // <ID:Weather>
#endif
    // </ID:Weather>
#ifdef FS_VOLUMETRIC_FOG
    // <ID:Weather>
#ifdef ID_WEATHER_FOG
    if (grid_near >= 0.0)
    {
        return vec4((opacity > 0.0) ? (grid_color * grid_near + color * max(opacity - grid_near, 0.0)) / opacity : color, opacity * fog_air);
    }
#endif
    // </ID:Weather>
    color = fsVolumetricFogColor(grid, grid_color, grid_depth, view_dir, 0.0, h0, rise, wind, color, opacity);
#endif
    return vec4(color, opacity);
}

// Forward rendered colour at view space position pos, seen through the fog
vec3 fsApplyHeightFog(vec3 pos, vec3 color)
{
    vec4 fog = fsHeightFog(pos, false);
    return mix(color, fog.rgb, fog.a);
}
