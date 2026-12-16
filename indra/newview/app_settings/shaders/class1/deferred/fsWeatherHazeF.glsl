/**
 * @file fsWeatherHazeF.glsl
 * @brief Weather: the haze of rain, snow, fog and dust, shared by the full screen haze pass and the forward alpha
 *
 * $LicenseInfo:firstyear=2026:license=fsviewerlgpl$
 * Phoenix Firestorm Viewer Source Code
 * Copyright (C) 2026, Trish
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

// Weather: the haze (fsprecipitation.cpp). One set of functions for the full screen pass over the opaque scene
// (fsWhiteoutF.glsl, drawn before the alpha) and for the blended surfaces (alphaF, pbralphaF and materialF, under
// FS_WEATHER), so a veil, hair or glass fades exactly as the opaque surface at its distance would. Two hazes:
//  - the whiteout of rain and snow: even everywhere, toward snow white. Lit as the flakes: its brightness follows the
//    light (a night blizzard is dark, not glowing), and it keeps only a fifth of the sky's and sun's colour. Its share
//    is 1 - exp(-max(dist - clear, 0) * fs_white_k).
//  - the layer of fog and dust: thick at the ground and thinning with height (exp(-height / its height scale)), its
//    density varying gently over the world in a smooth pattern that drifts with the wind (no dither or noise per
//    pixel). Its optical depth is the density integrated along the view ray from clear metres out.
// clear: from a camera under a roof both start FS_HAZE_ROOF_CLEAR metres out (times fs_cam_sheltered, eased on the
// CPU), so a room stays clear and the view out of it is still hazy, with no edge at the roof line.
// Every uniform 0 (a program the weather never set up) is no haze. Attached next to waterFogF.glsl while the weather
// is loaded (fsAttachFogFails), and to the haze pass's program. Calls only calcAtmosphericVarsLinear and fsAmblitLinear
// (atmosphericsFuncs.glsl) and srgb_to_linear, which every program it is attached to has; the caller adds the sky
// probe's ambient (fsSampleProbeAmbientCheap) between fsWeatherHazeLight (or fsWeatherHazeLightFrom) and
// fsWeatherHazeColor.

uniform float fs_white_k;       // 1 / the whiteout's visibility, per metre; 0 for none
uniform float fs_cam_sheltered; // how far the camera is under a roof 0..1 (eased on the CPU)
// The fog and dust layer. x: the density at its base (1 / e-folding distance, per metre; 0 for none), y: 1 / its
// height scale (per metre), z: its base, agent z, w: how much its density varies over the world, 0..1
uniform vec4 fs_fog;
uniform vec3 fs_fog_color;      // its colour, a multiplier of the light
uniform float fs_fog_lit;       // the share of the light's colour it keeps; the rest is grey of the light's brightness
uniform vec2 fs_fog_offset;     // added to agent xy for the world-fixed pattern, wrapped at FS_FOG_PERIOD
uniform mat4 fs_view_to_agent;  // view space directions to agent space (a rotation)
uniform vec3 fs_cam_agent;      // the camera, agent space

uniform vec3 sun_dir;           // view space, toward the light
uniform vec3 moon_dir;
uniform int sun_up_factor;
uniform int classic_mode;
uniform vec4 waterPlane;

void calcAtmosphericVarsLinear(vec3 inPositionEye, vec3 norm, vec3 light_dir, out vec3 sunlit, out vec3 amblit,
                               out vec3 additive, out vec3 atten);
vec3 fsAmblitLinear(vec3 amb_srgb, vec3 norm, vec3 light_dir);
vec3 srgb_to_linear(vec3 col);
uniform float sky_sunlight_scale;

const float FS_FOG_PERIOD = 768.0;     // metres, FSWeather::fogOffset
const float FS_FOG_CELL = 48.0;        // metres, the pattern's large cells (16 to the period)
const float FS_FOG_CELL_FINE = 16.0;   // metres, its small cells (48 to the period)
const float FS_HAZE_ROOF_CLEAR = 8.0;  // metres the hazes start out from a camera under a roof

// A cell's hash, 0..1, the cells wrapped at period so the pattern repeats with the offset
float fs_fog_hash(vec2 c, float period)
{
    uvec2 p = uvec2(mod(c, period));
    uint h = p.x * 747796405u + p.y * 2891336453u + 2654435769u;
    h = ((h >> ((h >> 28u) + 4u)) ^ h) * 277803737u;
    h = (h >> 22u) ^ h;
    return float(h >> 8u) * (1.0 / 16777216.0);
}

// Smooth value noise, 0..1, of p in cells
float fs_fog_noise(vec2 p, float period)
{
    vec2 c = floor(p);
    vec2 f = p - c;
    f = f * f * f * (f * (f * 6.0 - 15.0) + 10.0);
    return mix(mix(fs_fog_hash(c, period), fs_fog_hash(c + vec2(1.0, 0.0), period), f.x),
               mix(fs_fog_hash(c + vec2(0.0, 1.0), period), fs_fog_hash(c + vec2(1.0, 1.0), period), f.x), f.y);
}

float fs_fog_pattern(vec2 xy_agent)
{
    vec2 w = xy_agent + fs_fog_offset;
    return fs_fog_noise(w / FS_FOG_CELL, FS_FOG_PERIOD / FS_FOG_CELL) * 0.7
         + fs_fog_noise(w / FS_FOG_CELL_FINE, FS_FOG_PERIOD / FS_FOG_CELL_FINE) * 0.3;
}

// The layer's optical depth from t0 to t1 metres along a ray rising rz per metre from a camera h0 metres above the
// layer's base, in units of the base's density: the integral of exp(-k h(s)) ds, h(s) = h0 + s rz, k = 1 / height
// scale. From the heights at both ends, so a camera far above the layer (a skybox) looking down still sees its fog:
// relative to the camera's own density the exponents underflowed. Heights below -50 m count as -50 m.
float fs_fog_depth(float t0, float t1, float h0, float rz, float k)
{
    if (abs(rz * k) < 1.0e-4)
    {
        return (t1 - t0) * exp(-k * max(h0, -50.0)); // level: an even density along the ray
    }
    float h_a = max(h0 + t0 * rz, -50.0);
    float h_b = max(h0 + t1 * rz, -50.0);
    return (exp(-k * h_a) - exp(-k * h_b)) / (rz * k);
}

// Any haze set up: a cheap test before the rest
bool fsWeatherHazeOn()
{
    return fs_white_k > 0.0 || fs_fog.x > 0.0;
}

// A blended surface at pos (view space) takes the haze: one is set up and the surface is above the water (below it
// the water fog stands in, as for the opaque scene, whose haze pass does not run with the camera under water)
bool fsWeatherHazeAbove(vec3 pos)
{
    return fsWeatherHazeOn() && dot(pos, waterPlane.xyz) + waterPlane.w > 0.0;
}

// The two hazes' shares at dist metres along the view space unit ray: x the whiteout's, y the layer's
vec2 fsWeatherHazeShares(vec3 ray, float dist)
{
    float clear = FS_HAZE_ROOF_CLEAR * clamp(fs_cam_sheltered, 0.0, 1.0);
    float a_white = 1.0 - exp(-max(dist - clear, 0.0) * fs_white_k);
    float a_fog = 0.0;
    if (fs_fog.x > 0.0)
    {
        vec3 ray_agent = mat3(fs_view_to_agent) * ray;
        float k = fs_fog.y;
        float t0 = min(clear, dist);
        float depth = fs_fog_depth(t0, dist, fs_cam_agent.z - fs_fog.z, ray_agent.z, k);
        // the pattern near and farther out along the ray, so banks pass by as the camera moves through them
        float n = 0.5 * (fs_fog_pattern(fs_cam_agent.xy + ray_agent.xy * min(dist, 40.0))
                       + fs_fog_pattern(fs_cam_agent.xy + ray_agent.xy * min(dist, 160.0)));
        float vary = mix(1.0 - fs_fog.w, 1.0 + fs_fog.w, n);
        a_fog = 1.0 - exp(-fs_fog.x * vary * max(depth, 0.0));
    }
    return vec2(a_white, a_fog);
}

// The combined share of the two
float fsWeatherHazeAlpha(vec2 shares)
{
    return 1.0 - (1.0 - shares.x) * (1.0 - shares.y);
}

// The sky's light along the ray, as the flakes take it. The caller then puts the sky probe's ambient in amblit:
// amblit = fsSampleProbeAmbientCheap(ray * 20.0, -ray, amblit)
void fsWeatherHazeLight(vec3 ray, out vec3 light_dir, out vec3 sunlit, out vec3 amblit)
{
    light_dir = normalize(sun_up_factor == 1 ? sun_dir : moon_dir);
    vec3 additive;
    vec3 atten;
    calcAtmosphericVarsLinear(ray * 20.0, -ray, light_dir, sunlit, amblit, additive, atten);
}

// The same light as fsWeatherHazeLight, from what a blended surface's own atmospherics already worked out: the sky's
// sunlight (calcAtmosphericVarsLinear's sunlit) and its ambient before the normal's part (fsCalcAtmosphericVarsLinear's
// amb_srgb) do not depend on the direction, so only the ambient's facing (toward -ray) is taken again. Saves a second
// full sky light on every hazed blended fragment (particles, layered hair, glass).
void fsWeatherHazeLightFrom(vec3 ray, vec3 sky_sunlit, vec3 amb_srgb, out vec3 light_dir, out vec3 sunlit, out vec3 amblit)
{
    light_dir = normalize(sun_up_factor == 1 ? sun_dir : moon_dir);
    sunlit = sky_sunlit;
    amblit = fsAmblitLinear(amb_srgb, -ray, light_dir);
}

// calcAtmosphericVars' sunlit (sRGB) as calcAtmosphericVarsLinear gives it, for fsWeatherHazeLightFrom
vec3 fsWeatherSunlitLinear(vec3 sunlit_srgb)
{
    return (classic_mode < 1 ? srgb_to_linear(sunlit_srgb) : sunlit_srgb) * sky_sunlight_scale;
}

// The haze's colour for the shares, from the light above (amblit with the probe's ambient). sunlit comes back as
// the colour code takes it (linear in classic mode too), for the rainbow.
vec3 fsWeatherHazeColor(vec3 ray, vec2 shares, vec3 light_dir, inout vec3 sunlit, vec3 amblit)
{
    if (classic_mode > 0)
    {
        // as fsPrecipitationF.glsl: sRGB values, scaled, then linear
        sunlit = srgb_to_linear(sunlit * 0.945);
        amblit = srgb_to_linear(amblit * 0.9);
    }
    vec3 lit = amblit * 0.9 + sunlit * 0.45; // the flakes' light without their forward scatter
    float brightness = dot(lit, vec3(0.2126, 0.7152, 0.0722));
    vec3 white = vec3(0.94, 0.96, 1.0) * mix(vec3(brightness), lit, 0.2); // snow white, a fifth tinted as the flakes
    vec3 fog = white;
    if (shares.y > 0.0)
    {
        // forward scatter: brighter looking toward the sun or moon, as fog and dust are
        float toward = pow(max(dot(ray, light_dir), 0.0), 6.0);
        fog = fs_fog_color * (mix(vec3(brightness), lit, fs_fog_lit) + sunlit * (0.5 * toward));
    }
    // each haze's colour by its share; with no fog this is the whiteout alone
    return (white * shares.x + fog * shares.y) / max(shares.x + shares.y, 1.0e-6);
}

// A blended surface's colour at pos (view space) behind the haze, with the light from fsWeatherHazeLight (amblit
// with the probe's ambient). Its alpha is left as it is: what is behind it was hazed by the full screen pass.
vec3 fsWeatherHazeOver(vec3 color, vec3 pos, vec3 light_dir, vec3 sunlit, vec3 amblit)
{
    float dist = length(pos);
    vec3 ray = pos / max(dist, 1.0e-4);
    vec2 shares = fsWeatherHazeShares(ray, dist);
    float a = fsWeatherHazeAlpha(shares);
    if (a <= 0.0)
    {
        return color;
    }
    vec3 haze = fsWeatherHazeColor(ray, shares, light_dir, sunlit, amblit);
    return mix(color, haze, a);
}
