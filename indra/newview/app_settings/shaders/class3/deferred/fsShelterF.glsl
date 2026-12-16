// Weather: sampling helpers for the overhead shelter map (FSShelterMap, fsshelter.h, which binds
// the three uniforms below). Plain functions of agent space positions, so the file links into
// either stage: the precipitation program takes it as a vertex object (fsPrecipitationV.glsl), the
// lee pass (fsShelterLeeF.glsl) bakes the slanted walk once per map texel with it, and the sun
// light program takes it as a fragment object for the wet ground (softenLightF.glsl). Nothing here
// is stage specific (no derivatives, no implicit lod), so keep it that way.

/*[EXTRA_CODE_HERE]*/

uniform sampler2D fs_shelter_map;   // r: the solid surfaces' depth, 0 at the map's top, 1 for nothing; g: the foliage's top
                                    // over them (1: none); b: the foliage over a place, 0..1, blurred (fsShelterCombineF.glsl)
uniform mat4 fs_shelter_mat;        // agent space -> map clip space (orthographic, looking down)
uniform vec2 fs_shelter_range;      // x: z of the map's top (agent space), y: its depth in metres; (0, 0): no map

// Shared with fsweather::shelteredSlanted (indra/newview/fsweathermath.cpp), which is the CPU twin
// of fs_sheltered_slanted and is unit tested. Keep both in step:
//   no surface        -1e9
//   bias              0.05 m (a surface counts when higher than the point or path + bias)
//   slope cap         rain 2.75, snow 5.5 (horizontal metres per metre of fall)
//   covered           a surface above the point (bias included): sheltered, whatever the wind (the map
//                     holds only the topmost surface: a doorway and a wall under the eave look the same)
//   calm              slope < 1e-4: only the column above the point counts
//   reach upwind      rain 8 m, snow 12 m, the last sample clamped to the reach
//   step              max(texel, 0.05 m), one map texel (80 m / 512 = 0.156 m)
//   first sample      one step upwind
//   path height       z + min(d / slope, 12 m)
//   heights           nearest texel, floor((xy - map origin) / texel), nothing outside the map
const float FS_SHELTER_NONE = -1.0e9;
const float FS_SHELTER_BIAS = 0.05;

// Height of the topmost surface in a map texel, or FS_SHELTER_NONE
float fs_shelter_texel_height(ivec2 t)
{
    ivec2 size = textureSize(fs_shelter_map, 0);
    if (any(lessThan(t, ivec2(0))) || any(greaterThanEqual(t, size)))
    {
        return FS_SHELTER_NONE;
    }
    float d = texelFetch(fs_shelter_map, t, 0).r;
    if (d >= 1.0)
    {
        return FS_SHELTER_NONE;
    }
    return fs_shelter_range.x - d * fs_shelter_range.y;
}

// Map texture coordinates of an agent space xy (the projection is orthographic, z plays no part)
vec2 fs_shelter_uv(vec2 xy)
{
    vec4 c = fs_shelter_mat * vec4(xy, 0.0, 1.0);
    return c.xy * 0.5 + 0.5;
}

// Height of the foliage's top over a map texel's solid surface, or FS_SHELTER_NONE (fsShelterCombineF.glsl)
float fs_shelter_texel_foliage_height(ivec2 t)
{
    ivec2 size = textureSize(fs_shelter_map, 0);
    if (any(lessThan(t, ivec2(0))) || any(greaterThanEqual(t, size)))
    {
        return FS_SHELTER_NONE;
    }
    float d = texelFetch(fs_shelter_map, t, 0).g;
    if (d >= 1.0)
    {
        return FS_SHELTER_NONE;
    }
    return fs_shelter_range.x - d * fs_shelter_range.y;
}

// Foliage is porous, not a roof: of the rain and snow that fall on a place, the share its foliage lets through, 1 in
// the open, 1 - FS_FOLIAGE_HOLD under a whole canopy; smooth (the map's blurred cover, bilinear), so a tree thins what
// lies under it, most under its middle, without a stencil of its leaves. 1 outside the map or with none.
const float FS_FOLIAGE_HOLD = 0.8;
float fs_foliage_through(vec2 xy)
{
    if (fs_shelter_range.y <= 0.0)
    {
        return 1.0;
    }
    vec2 size = vec2(textureSize(fs_shelter_map, 0));
    vec2 st = fs_shelter_uv(xy) * size - 0.5;
    if (any(lessThan(st, vec2(-0.5))) || any(greaterThan(st, size - 0.5)))
    {
        return 1.0;
    }
    vec2 base = floor(st);
    vec2 f = st - base;
    ivec2 b0 = clamp(ivec2(base), ivec2(0), ivec2(size) - 1);
    ivec2 b1 = clamp(ivec2(base) + 1, ivec2(0), ivec2(size) - 1);
    float c = mix(mix(texelFetch(fs_shelter_map, b0, 0).b, texelFetch(fs_shelter_map, ivec2(b1.x, b0.y), 0).b, f.x),
                  mix(texelFetch(fs_shelter_map, ivec2(b0.x, b1.y), 0).b, texelFetch(fs_shelter_map, b1, 0).b, f.x), f.y);
    return 1.0 - FS_FOLIAGE_HOLD * clamp(c, 0.0, 1.0);
}

// Height of the topmost surface over xy, or -1e9 for none (or no map)
float fs_surface_height(vec2 xy)
{
    if (fs_shelter_range.y <= 0.0)
    {
        return FS_SHELTER_NONE;
    }
    vec2 size = vec2(textureSize(fs_shelter_map, 0));
    return fs_shelter_texel_height(ivec2(floor(fs_shelter_uv(xy) * size)));
}

// 0 in the open, 1 under cover: the four nearest texels, weighted bilinearly. 0 outside the map.
float fs_sheltered(vec3 pos_agent)
{
    if (fs_shelter_range.y <= 0.0)
    {
        return 0.0;
    }
    vec2 uv = fs_shelter_uv(pos_agent.xy);
    if (any(lessThan(uv, vec2(0.0))) || any(greaterThanEqual(uv, vec2(1.0))))
    {
        return 0.0;
    }
    vec2 st = uv * vec2(textureSize(fs_shelter_map, 0)) - 0.5;
    vec2 base = floor(st);
    vec2 f = st - base;
    ivec2 b = ivec2(base);
    float z = pos_agent.z + FS_SHELTER_BIAS;
    float c00 = fs_shelter_texel_height(b) > z ? 1.0 : 0.0;
    float c10 = fs_shelter_texel_height(b + ivec2(1, 0)) > z ? 1.0 : 0.0;
    float c01 = fs_shelter_texel_height(b + ivec2(0, 1)) > z ? 1.0 : 0.0;
    float c11 = fs_shelter_texel_height(b + ivec2(1, 1)) > z ? 1.0 : 0.0;
    return mix(mix(c00, c10, f.x), mix(c01, c11, f.x), f.y);
}

// 1 where something upwind blocks a drop falling at a slant to pos, else 0. wind_dir is where the
// wind blows to (unit, or zero when calm), slope the horizontal travel per metre of fall
// (fsweather::windSlope). Mirrors fsweather::shelteredSlanted line for line (constants above).
float fs_sheltered_slanted(vec3 pos, vec2 wind_dir, float slope, bool snow)
{
    if (fs_shelter_range.y <= 0.0)
    {
        return 0.0; // no map: open
    }
    float reach = snow ? 12.0 : 8.0;
    float z0 = pos.z;
    vec2 xy = pos.xy;
    slope = min(max(slope, 0.0), snow ? 5.5 : 2.75);

    if (fs_surface_height(xy) > z0 + FS_SHELTER_BIAS)
    {
        return 1.0; // covered: a wall under the eave looks like a doorway in the map
    }
    if (slope < 1.0e-4)
    {
        return 0.0; // calm and open
    }

    // The walk is dense, so a thin wall between two samples still blocks.
    float texel = 2.0 / (abs(fs_shelter_mat[0][0]) * float(textureSize(fs_shelter_map, 0).x));
    float stride = max(texel, 0.05);
    for (float d = stride; d < reach + stride * 0.5; d += stride)
    {
        float dd = min(d, reach);
        float path_z = z0 + min(dd / slope, 12.0);
        if (fs_surface_height(xy - wind_dir * dd) > path_z + FS_SHELTER_BIAS)
        {
            return 1.0;
        }
    }
    return 0.0;
}

// The lee height over xy: the height below which a drop falling at the slant to xy is blocked, so
// fs_sheltered_slanted(pos) is 1 exactly when this is above pos.z + FS_SHELTER_BIAS. The highest of
// xy's own surface (covered whatever the wind) and, along the same upwind march, each sample's
// surface less the path's rise to it (min(d / slope, 12 m)). FS_SHELTER_NONE when nothing blocks.
// The lee pass (fsShelterLeeF.glsl) bakes this once per map texel whenever the map or the wind's
// slant changes, so the drops (fsPrecipitationV.glsl) and the snow memory (fsSnowMemoryF.glsl) read
// one texel instead of marching. Where xy has a surface it equals fs_reached_height.
float fs_lee_height(vec2 xy, vec2 wind_dir, float slope, bool snow)
{
    float best = fs_surface_height(xy);
    if (fs_shelter_range.y <= 0.0)
    {
        return best; // no map: FS_SHELTER_NONE
    }
    float reach = snow ? 12.0 : 8.0;
    slope = min(max(slope, 0.0), snow ? 5.5 : 2.75);
    if (slope < 1.0e-4)
    {
        return best; // calm: only the column above counts
    }
    float texel = 2.0 / (abs(fs_shelter_mat[0][0]) * float(textureSize(fs_shelter_map, 0).x));
    float stride = max(texel, 0.05);
    for (float d = stride; d < reach + stride * 0.5; d += stride)
    {
        float dd = min(d, reach);
        float h = fs_surface_height(xy - wind_dir * dd);
        if (h > FS_SHELTER_NONE * 0.5)
        {
            best = max(best, h - min(dd / slope, 12.0));
        }
    }
    return best;
}

// <FS:Trish> Weather: lying snow
// How high the slanted snow passes over xy: along the same upwind march as fs_sheltered_slanted,
// the highest of (surface at the sample - its distance / slope), never below xy's own surface, so
// the result minus the surface is how deep xy sits in a lee. FS_SHELTER_NONE when xy has no
// surface (or there is no map). reach is 12 m for snow, 8 m for rain, and picks the slope cap.
// GLSL twin of fsweather::reachedHeight (indra/newview/fsweathermath.cpp), which is unit tested;
// keep both in step (constants above).
float fs_reached_height(vec2 xy, vec2 wind_dir, float slope, float reach)
{
    float own = fs_surface_height(xy);
    if (own < FS_SHELTER_NONE * 0.5)
    {
        return own; // no surface here: nothing lies on it
    }
    slope = min(max(slope, 0.0), reach > 8.0 ? 5.5 : 2.75);
    if (slope < 1.0e-4)
    {
        return own; // calm: the snow falls straight, no lee
    }
    float texel = 2.0 / (abs(fs_shelter_mat[0][0]) * float(textureSize(fs_shelter_map, 0).x));
    float stride = max(texel, 0.05);
    float best = own;
    for (float d = stride; d < reach + stride * 0.5; d += stride)
    {
        float dd = min(d, reach);
        float h = fs_surface_height(xy - wind_dir * dd);
        if (h > FS_SHELTER_NONE * 0.5)
        {
            best = max(best, h - min(dd / slope, 12.0));
        }
    }
    return best;
}
// </FS:Trish>

// Rain on the ground. A surface is exposed when it is the topmost one the map sees at its xy: within
// 0.3 m below (fading out by 0.5 m below) to 0.15 m above the map's surface height, so roofs keep what is under them
// dry and avatars and moving objects, which the map leaves out, stand above the band. The four nearest
// texels weighted bilinearly give a soft edge one texel wide, its place wobbled a little (fs_shelter_warp) so it does
// not follow the texels' staircase. The top of the band widens by the
// height a slope climbs over a texel and a half, the farthest a tap's centre is from the point,
// so steep exposed ground doesn't break up into dry texels; by at most 0.15 m.
const float FS_RAIN_BAND_BELOW = 0.3;
const float FS_RAIN_BAND_ABOVE = 0.15;
const float FS_RAIN_EDGE_BLEND = 8.0; // metres at the map's edge over which beyond-the-map takes over
// The ground's readers (fs_rain_on_top_or, the lying snow's fs_snow_on_top, the far map's fs_far_on_top) fade the band's
// lower edge out from FS_RAIN_BAND_BELOW to this, instead of cutting it there: a surface lying 0.3 to 0.5 m under the
// top a texel shows (the ground beside a raised path or road prim, a block's foot) thins out rather than ending in a
// straight line along the texels. A real roof (a metre and more over the ground) still keeps it dry.
const float FS_RAIN_BAND_BELOW_END = 0.5;

// The soft band test on a height already read: 1 from FS_RAIN_BAND_BELOW under h up to above over it, fading to 0 at
// FS_RAIN_BAND_BELOW_END under it, 0 above the band (FS_SHELTER_NONE: far above it)
float fs_rain_band_soft(float h, float z, float above)
{
    float d = z - h;
    return d <= above ? 1.0 - smoothstep(FS_RAIN_BAND_BELOW, FS_RAIN_BAND_BELOW_END, -d) : 0.0;
}

// A world-fixed wobble of where the ground's readers look up the roof map: up to 0.45 of a texel (about 7 cm) either
// way, in smooth lobes about 0.6 m across, so a rotated roof's or prim's outline does not show the map's 15.6 cm
// staircase as a ruler-straight stepped edge in the wetness and the snow. Too small to move a real roof's shelter.
// fs_rain_offset: the agent region's global origin modulo 768 m (pipeline_bindshaders.cpp), so the lobes stay on the
// ground; 0 in programs that do not bind it, where the lobes follow agent space.
uniform vec2 fs_rain_offset;
const float FS_SHELTER_WARP_CELL = 0.6;     // metres: 1280 cells per 768 m, so the lobes repeat where the offset wraps
const float FS_SHELTER_WARP_PERIOD = 1280.0;
const float FS_SHELTER_WARP = 0.45;         // of a texel
float fs_shelter_hash(vec2 p)
{
    vec3 q = fract(vec3(p.xyx) * 0.1031);
    q += dot(q, q.yzx + 33.33);
    return fract((q.x + q.y) * q.z);
}
float fs_shelter_vnoise(vec2 p)
{
    vec2 i = floor(p);
    vec2 f = p - i;
    f = f * f * (3.0 - 2.0 * f);
    float a = fs_shelter_hash(mod(i, FS_SHELTER_WARP_PERIOD));
    float b = fs_shelter_hash(mod(i + vec2(1.0, 0.0), FS_SHELTER_WARP_PERIOD));
    float c = fs_shelter_hash(mod(i + vec2(0.0, 1.0), FS_SHELTER_WARP_PERIOD));
    float d = fs_shelter_hash(mod(i + vec2(1.0, 1.0), FS_SHELTER_WARP_PERIOD));
    return mix(mix(a, b, f.x), mix(c, d, f.x), f.y);
}
// xy moved by the wobble; texel: the map's texel (m)
vec2 fs_shelter_warp(vec2 xy, float texel)
{
    vec2 c = (xy + fs_rain_offset) / FS_SHELTER_WARP_CELL;
    vec2 n = vec2(fs_shelter_vnoise(c), fs_shelter_vnoise(c + vec2(37.0, 91.0))) * 2.0 - 1.0;
    return xy + n * (FS_SHELTER_WARP * texel);
}

// 1 where the point lies beyond the map (or there is no map), 0 inside it, blending over its last 8 m
float fs_rain_beyond(vec3 pos_agent)
{
    if (fs_shelter_range.y <= 0.0)
    {
        return 1.0;
    }
    vec2 uv = fs_shelter_uv(pos_agent.xy);
    float side = 2.0 / abs(fs_shelter_mat[0][0]); // the map's side in metres (orthographic, axis aligned)
    vec2 edge = min(uv, 1.0 - uv) * side;          // metres to the nearer edge per axis, negative outside
    return 1.0 - smoothstep(0.0, FS_RAIN_EDGE_BLEND, min(edge.x, edge.y));
}

// Everything fs_rain_on_top reads of a texel in one fetch: x the topmost surface's height, y the foliage's top (each
// FS_SHELTER_NONE outside the map or for none, as fs_shelter_texel_height), z the foliage cover of the texel clamped
// into the map (as fs_foliage_through reads it)
vec3 fs_shelter_texel_all(ivec2 t)
{
    ivec2 size = textureSize(fs_shelter_map, 0);
    ivec2 tc = clamp(t, ivec2(0), size - 1);
    vec3 d = texelFetch(fs_shelter_map, tc, 0).rgb;
    bool inside = all(equal(t, tc));
    return vec3((!inside || d.x >= 1.0) ? FS_SHELTER_NONE : fs_shelter_range.x - d.x * fs_shelter_range.y,
                (!inside || d.y >= 1.0) ? FS_SHELTER_NONE : fs_shelter_range.x - d.y * fs_shelter_range.y,
                d.z);
}

// How much of a surface is the topmost one the map sees (the band above), 0..1: 1 beyond the map,
// 0 with no map. geo_normal: the geometric normal in agent space, unit length, facing up (z > 0).
// band_above: the top of the band on flat ground, FS_RAIN_BAND_ABOVE for the rain; the lying snow
// takes a narrower one, so a seated avatar's lap stays above it (fsSnowCoverF.glsl fs_snow_layer).
// beyond_value: what counts beyond the map, 1 (exposed) for fs_rain_on_top; the weather pass gives the far map's
// answer there (fsSnowPassF.glsl, fsDeepSnowUtilF.glsl fs_far_on_top_open)
float fs_rain_on_top_or(vec3 pos_agent, vec3 geo_normal, float band_above, float beyond_value)
{
    if (fs_shelter_range.y <= 0.0)
    {
        return 0.0; // no map: dry (backstop to the C++ gate)
    }
    float beyond = fs_rain_beyond(pos_agent);
    if (beyond >= 1.0)
    {
        return beyond_value; // no texel to read
    }

    vec2 size = vec2(textureSize(fs_shelter_map, 0));
    float texel = 2.0 / (abs(fs_shelter_mat[0][0]) * size.x);
    vec2 st = fs_shelter_uv(fs_shelter_warp(pos_agent.xy, texel)) * size - 0.5;
    vec2 base = floor(st);
    vec2 f = st - base;
    ivec2 b = ivec2(base);
    float slope = sqrt(max(1.0 - geo_normal.z * geo_normal.z, 0.0)) / geo_normal.z; // > 0.3 past facing
    float above = band_above + min(slope * texel * 1.5, 0.15); // capped: tilted avatar and vehicle surfaces stay above it
    float z = pos_agent.z;
    // the four texels read once each (four fetches, not twelve): both heights for the band tests and the cover for
    // the foliage's share, which fs_foliage_through would take bilinearly from the same four texels (inside the map,
    // where beyond < 1, its clamped coordinates are these)
    vec3 t00 = fs_shelter_texel_all(b);
    vec3 t10 = fs_shelter_texel_all(b + ivec2(1, 0));
    vec3 t01 = fs_shelter_texel_all(b + ivec2(0, 1));
    vec3 t11 = fs_shelter_texel_all(b + ivec2(1, 1));
    // The band, its lower edge soft (fs_rain_band_soft). On a mapped top (a texel in the band), a texel whose surface
    // lies below the band is the ground past the top's edge, which cannot shelter it: it counts as in the band, as far
    // as the top is in it (the lying snow's rule, fs_snow_on_top). Without that a raised prim's last texel (a road or
    // path lying 15 to 30 cm over the terrain) lost its wetness and puddles in a straight line along its outline.
    vec4 e = vec4(fs_rain_band_soft(t00.x, z, above), fs_rain_band_soft(t10.x, z, above),
                  fs_rain_band_soft(t01.x, z, above), fs_rain_band_soft(t11.x, z, above));
    float top_in = max(max(e.x, e.y), max(e.z, e.w));
    vec4 below = vec4(greaterThan(vec4(z) - vec4(t00.x, t10.x, t01.x, t11.x), vec4(above)));
    e = max(e, below * top_in);
    float on_top = mix(mix(e.x, e.y, f.x), mix(e.z, e.w, f.x), f.y);
    // under foliage the solid surface is on top, thinned by what the foliage holds; the foliage's own top in full
    float leaves = mix(mix(fs_rain_band_soft(t00.y, z, above), fs_rain_band_soft(t10.y, z, above), f.x),
                       mix(fs_rain_band_soft(t01.y, z, above), fs_rain_band_soft(t11.y, z, above), f.x), f.y);
    float cover = mix(mix(t00.z, t10.z, f.x), mix(t01.z, t11.z, f.x), f.y);
    float through = 1.0 - FS_FOLIAGE_HOLD * clamp(cover, 0.0, 1.0); // fs_foliage_through
    on_top = max(on_top * through, leaves);
    return mix(on_top, beyond_value, beyond);
}
float fs_rain_on_top(vec3 pos_agent, vec3 geo_normal, float band_above)
{
    return fs_rain_on_top_or(pos_agent, geo_normal, band_above, 1.0); // up-facing surfaces beyond count as exposed
}

// How much rain reaches a surface, 0..1: exposed on the map (or beyond it) times facing up.
// geo_normal: the geometric normal in agent space, unit length.
float fs_rain_exposed(vec3 pos_agent, vec3 geo_normal)
{
    float facing = smoothstep(0.3, 0.6, geo_normal.z); // the top of a wall stays dry
    if (facing <= 0.0)
    {
        return 0.0;
    }
    return facing * fs_rain_on_top(pos_agent, geo_normal, FS_RAIN_BAND_ABOVE);
}
