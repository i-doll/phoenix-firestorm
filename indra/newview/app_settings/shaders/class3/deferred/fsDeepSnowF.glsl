// Weather: deep snow, the grid's G-buffer write (fsdeepsnow.cpp, fsDeepSnowV.glsl): an opaque surface of plain snow,
// its mesh normal as the normal, flagged with the deep snow mark. Each pixel is written as the surface it covers writes
// itself, PBR or legacy: that surface's G-buffer flag, from a copy taken before the draw, read where the surface point
// under the pixel shows on screen (not at the pixel itself, which shows whatever lies behind the layer: an avatar's
// legs, a wall). Avatar skin, foliage and anything that is no plain surface count as neither; then the pixel's own
// flag, then the region's terrain decides.
// The layer ends per pixel where the edge field (fsDeepSnowNodeF.glsl) falls below 0, a smooth world-fixed curve; where
// the snow memory's level x the foliage falls to 0.65 (the facing's end is in the field); where something stands above it on
// the roof map (an overhang over a lowered triangle, as the flat cover ends under it), where it floats higher over
// everything under it than snow could stand (fs_deep_floats: a coarse triangle past a roof's edge) and where the rim and
// map fade reach 0.
// The snow pass gives it the snow's detail (fsSnowCoverF.glsl fs_snow_layer), the same look as the flat cover: the
// footprint filtered detail, the fine grain up close, the pillows, the light through snow in hollows and prints and
// the broken look of disturbed snow; the mean material written here stays the detail's mean.
// Carving (FS_DEEP_CARVE, FSWeatherDeepSnowCarve): out to the trails' range the prints are carved per pixel instead of by the
// grid's nodes (which leave them out there, fsDeepSnowNodeF.glsl). From as high over the mesh's surface as the rim of
// pushed-aside snow can stand, the view ray is marched down through the snow against the trail map's height (pressed
// depth below the mesh, the rim above it), even steps about a trail texel apart then a few bisection steps (no jitter), and
// the hit's depth written to gl_FragDepth (only ever farther than the mesh: a conservative depth layout where GLSL 4.20
// has it, so early depth rejection still works for what the mesh hides; a rim's hit, over the mesh, keeps the mesh's
// depth). The carved walls, floor and rims take their normal from the trail map's B-spline. Both trail levels are read
// (near and far, blended as the lighting does), so a print looks the same from 2 m and from 50 m: the nodes, whose
// rings coarsen with distance, never draw a print (they did past a few metres, and a print sharpened in steps as it came
// near). Past the trails' range (fs_deep_carve_weight) there is nothing to carve. Ideas from i-doll's weather work
// (https://github.com/i-doll/phoenix-firestorm, feat/weather), done our own way.

/*[EXTRA_CODE_HERE]*/

out vec4 frag_data[4];

in vec3 vary_normal;
in vec4 vary_below;               // the clip position of the surface under this pixel
in vec2 vary_xy;                  // agent xy
in float vary_top;                // the layer's top (agent z)
in float vary_slope;              // the nodes' slope (dz per m)
in float vary_surface;            // the surface under the layer (agent z)

uniform vec3 fs_deep_cam;         // the camera (agent space), fsDeepSnowV.glsl
uniform vec4 fs_deep_grid;        // xy: the centre (agent space), z: the reach (m), w: N, the cells per side
uniform vec4 fs_deep_maps;        // the square inside the roof map and the snow memory: xy min, xy max (agent space)
// fsShelterF.glsl (FSShelterMap::bindUniforms)
uniform sampler2D fs_shelter_map;
uniform mat4 fs_shelter_mat;
uniform vec2 fs_shelter_range;
float fs_shelter_texel_height(ivec2 t);
vec2 fs_shelter_uv(vec2 xy);
vec2 fs_shelter_warp(vec2 xy, float texel); // fsShelterF.glsl: the flat cover's world-fixed wobble of the lookup

uniform float fs_deep_pbr;        // 1: the region's terrain is PBR (pbrterrainF.glsl), 0: legacy (terrainF.glsl)
uniform sampler2D fs_deep_below;  // the G-buffer's normal target as it was before the draw: a, the flag below
uniform float fs_deep_below_on;   // 1 when fs_deep_below holds this frame's copy
uniform sampler2D fs_deep_edge;   // the edge field (fsDeepSnowNodeF.glsl pass 1): r the distance (m) to the layer's end

// globalF.glsl
vec4 encodeNormal(vec3 n, float env, float gbuffer_flag);
vec4 encodeNormalGeo(vec3 n, vec3 geometric_normal, float gbuffer_flag);
vec4 packORM(vec3 orm);
// fsDeepSnowUtilF.glsl
float fs_deep_snow_flag(bool pbr);
float fs_deep_level(vec2 xy);
float fs_foliage_through(vec2 xy);
bool fs_deep_covers(float eff_level);
bool fs_deep_stands(float h, float top, float slope, float texel);
vec2 fs_deep_rim_uv(vec2 centre, vec2 xy);
float fs_deep_fade(vec2 uv, float dist_to_map_edge);
float fs_deep_maps_dist(vec2 xy, vec4 near_maps);
bool fs_deep_in_far(vec2 xy, vec4 near_maps);

#if __VERSION__ >= 420
// the written depth (a carved print, a side face) is only ever farther than the mesh's: smaller under reverse-Z,
// larger otherwise, so early depth rejection still works for what the mesh hides
#ifdef REVERSE_Z
layout(depth_less) out float gl_FragDepth;
#else
layout(depth_greater) out float gl_FragDepth;
#endif
#endif
uniform mat4 fs_deep_view_rot;    // agent axes to eye space, rotation only (fsDeepSnowV.glsl)
uniform mat4 fs_deep_proj;        // eye space to clip space, as rasterised
#ifdef FS_DEEP_CARVE
// FSSnowTrails::bindUniforms
uniform vec4 fs_trail_rect;       // the near level's square (fsDeepSnowUtilF.glsl): w 0 without a map
uniform float fs_trail_ref;
// fsDeepSnowUtilF.glsl. Carving reaches as far as the trails do: it reads both levels, blended as the lighting does.
float fs_trail_level(float surface_z, float sole_z, float extra_below);
float fs_deep_carve_weight(vec2 xy);
vec2 fs_trail_weights(vec2 xy);
vec4 fs_trail_sample(vec2 xy);
vec2 fs_trail_smooth_rg(vec2 xy);
float fs_trail_texel_at(vec2 xy);
void fs_trail_smooth(vec2 xy, out vec2 rg, out vec4 grad, out vec2 mean_rg);
// Even steps along the ray, about one trail map texel apart across the ground: a rim or a wall narrower than a step
// could fall between two samples, and the ray then stopped on a later step, so neighbouring pixels landed on different
// steps and the snow showed as flat stacked slices. Few steps for a steep view (a short ray), more for a grazing one.
// The step's length changes smoothly from pixel to pixel and the samples sit at whole steps from the ray's start, so a
// longer ray only adds samples at its end: with a whole number of even steps instead, the count changed by one along
// straight lines on screen, every sample moved there at once, and thin rims showed straight streaks along those lines.
// Each step reads the map as the same smooth B-spline the lighting takes (fs_trail_smooth_rg: four bilinear taps a level),
// so the carved shape has no facets where the light expects a curve.
const int FS_CARVE_STEPS_MIN = 8;
const int FS_CARVE_STEPS_MAX = 48;
const float FS_CARVE_STEP_TEXELS = 1.0; // the ground covered by one step, in trail map texels
const int FS_CARVE_REFINE = 5;    // bisection steps in the step that crossed the carved surface
const float FS_CARVE_PRESS = 0.9; // a full print takes this share of the thickness (fs_deep_height)
// The rim of pushed-aside snow, raised over the mesh per pixel: the nodes' rim (fsDeepSnowNodeF.glsl FS_DEEP_RIM_HEIGHT
// 0.25, times fs_deep_height's 0.9) as a share of the thickness per unit of the rim channel, which goes up to 1.4
const float FS_CARVE_RIM = 0.225;
const float FS_CARVE_RIM_MAX = 1.4;
const float FS_CARVE_REACH = 0.6; // the farthest (m) a ray marches through the snow (grazing views)

// How far below the mesh (m) the carved surface lies at xy, negative where the rim raises it above: scale (thickness x
// FS_CARVE_PRESS x the level rule) x how pressed, less rim_scale (thickness x FS_CARVE_RIM x the level rule) x the rim
// where not pressed, x the carving's fade; 0 outside the trail map
float fs_carve_depth(vec2 xy, float scale, float rim_scale)
{
    vec2 t = fs_trail_smooth_rg(xy);
    float pr = clamp(t.x, 0.0, 1.0);
    return (scale * pr - rim_scale * t.y * (1.0 - pr)) * fs_deep_carve_weight(xy);
}

// The window depth of agent space point p, as the mesh is rasterised
float fs_carve_window_depth(vec3 p)
{
    vec4 clip = fs_deep_proj * (fs_deep_view_rot * vec4(p - fs_deep_cam, 1.0));
    float z = clip.z / clip.w;
#ifdef REVERSE_Z
    return z; // glClipControl's zero to one: the window depth is the normalised one
#else
    return z * 0.5 + 0.5;
#endif
}

// Carves the prints at this pixel: n (eye space, the mesh's) becomes the carved surface's, and the depth to write is
// returned (gl_FragCoord.z where nothing is carved)
float fs_deep_carve_depth(inout vec3 n)
{
    float depth = gl_FragCoord.z;
    if (fs_trail_rect.w <= 0.0 || !gl_FrontFacing || fs_deep_cam.z <= vary_top)
    {
        return depth;
    }
    float w0 = fs_deep_carve_weight(vary_xy);
    float thick = max(vary_top - vary_surface - 0.008, 0.0);
    vec2 tw0 = fs_trail_weights(vary_xy);
    if (w0 <= 0.0 || thick < 0.01 || tw0.x + tw0.y <= 0.0)
    {
        return depth;
    }
    vec3 m = n * mat3(fs_deep_view_rot); // the mesh's normal in agent space (the rotation's transpose)
    vec4 t0 = fs_trail_sample(vary_xy);
    // only the prints made on the surface under this pixel; only on near-flat snow (the map is laid out in xy)
    float on_level = fs_trail_level(vary_surface, t0.b + fs_trail_ref, 0.0) * smoothstep(0.7, 0.85, m.z);
    float scale = thick * FS_CARVE_PRESS * on_level;
    float rim_scale = thick * FS_CARVE_RIM * on_level;
    // The ray from above the mesh's surface p0, away from the camera; the mesh near p0 as its tangent plane. Along the
    // ray, f(t) = its height over the carved surface = t x rate + carved depth there (negative on a rim); the first t
    // where f falls to 0 is the hit. The ray starts where it is as high over the plane as the highest rim can stand
    // (t_min < 0), so a rim in front of the pixel hides the trench behind it and its crest stands over the plane; it
    // ends where it is as deep as a full print (t_max).
    vec3 p0 = vec3(vary_xy, vary_top);
    vec3 v = normalize(p0 - fs_deep_cam);
    float rate = dot(v, m) / max(m.z, 0.2); // the ray's descent against the plane, per metre (negative)
    if (rate > -1.0e-3 || on_level <= 0.0)
    {
        return depth;
    }
    float rim_top = rim_scale * FS_CARVE_RIM_MAX;
    float t_min = max(rim_top / rate, -FS_CARVE_REACH);
    float t_max = min(scale / -rate, FS_CARVE_REACH);
    // nothing to carve or raise along the ray: the pixel, the ray's start and its middle untouched (one bilinear tap each)
    float d0 = fs_carve_depth(p0.xy, scale, rim_scale);
    float d_start = fs_carve_depth(p0.xy + v.xy * t_min, scale, rim_scale);
    if (abs(d0) <= 0.002 && abs(d_start) <= 0.002 && abs(fs_carve_depth(p0.xy + v.xy * (0.5 * t_min), scale, rim_scale)) <= 0.002)
    {
        return depth;
    }
    float t_lo = t_min;
    float f_lo = max(t_min * rate + d_start, 0.0); // >= 0: no rim stands that high
    float t_hi = t_max;
    float f_hi = -1.0;
    bool hit = false;
    float texel = fs_trail_texel_at(vary_xy); // m per trail map texel here, smooth where the levels hand over
    float ground = length(v.xy) * (t_max - t_min);                          // the ground the ray crosses (m)
    float span = t_max - t_min;
    // one step's length along t: about a texel of ground, kept between the span over the most and the fewest steps
    float dt_step = clamp(span * texel * FS_CARVE_STEP_TEXELS / max(ground, 1.0e-6),
                          span / float(FS_CARVE_STEPS_MAX), span / float(FS_CARVE_STEPS_MIN));
    for (int i = 1; i <= FS_CARVE_STEPS_MAX; ++i)
    {
        float t = min(t_min + float(i) * dt_step, t_max);
        float f = t * rate + fs_carve_depth(p0.xy + v.xy * t, scale, rim_scale);
        if (f <= 0.0)
        {
            t_hi = t;
            f_hi = f;
            hit = true;
            break;
        }
        t_lo = t;
        f_lo = f;
        if (t >= t_max)
        {
            break;
        }
    }
    float t_hit = t_max; // no crossing within the reach (a grazing view): the floor at the reach's end
    if (hit)
    {
        for (int k = 0; k < FS_CARVE_REFINE; ++k)
        {
            float t = 0.5 * (t_lo + t_hi);
            float f = t * rate + fs_carve_depth(p0.xy + v.xy * t, scale, rim_scale);
            if (f <= 0.0)
            {
                t_hi = t;
                f_hi = f;
            }
            else
            {
                t_lo = t;
                f_lo = f;
            }
        }
        t_hit = t_lo + (t_hi - t_lo) * f_lo / max(f_lo - f_hi, 1.0e-6); // the crossing, linear within the last step
    }
    vec3 q = p0 + v * t_hit;
    // The carved surface's normal: the plane's slope plus the carved depth's, the depth's slope exact from the trail map's
    // B-spline (fs_trail_smooth), so the walls and rims light smoothly, with no texel grid. The carving's fade changes
    // slowly over metres: its slope is left out.
    vec2 rg;
    vec4 tgrad;
    vec2 tmean;
    fs_trail_smooth(q.xy, rg, tgrad, tmean); // both levels; tgrad per metre
    float pq = clamp(rg.x, 0.0, 1.0);
    vec2 grad_d = (scale * tgrad.xy - rim_scale * (tgrad.zw * (1.0 - pq) - rg.y * tgrad.xy)) * fs_deep_carve_weight(q.xy);
    vec3 carved = normalize(vec3(m.xy / max(m.z, 0.2) + grad_d, 1.0));
    n = normalize(mat3(fs_deep_view_rot) * carved);
    // A hit on a rim lies over the mesh, nearer than its depth: the conservative depth layout lets the depth only go
    // farther, so the mesh's own depth is written there (below), a few centimetres behind the rim's crest; the rim still
    // shows by its normal and by hiding the trench behind it.
    float dq = fs_carve_window_depth(q);
#ifdef REVERSE_Z
    return min(depth, dq);
#else
    return max(depth, dq);
#endif
}
#endif

// The mean of fs_snow_color_rough.png: its colour times FS_SNOW_ALBEDO (0.972, softenLightF.glsl), linear and sRGB, as
// soften's cover scales it, and its perceptual roughness
const vec3 FS_DEEP_SNOW_BASE = vec3(0.784, 0.794, 0.804);
const vec3 FS_DEEP_SNOW_BASE_SRGB = vec3(0.898, 0.903, 0.908);
const float FS_DEEP_SNOW_ROUGH = 0.715;

// 1: a plain PBR surface's flag, 0: a plain legacy one, -1: neither (avatar skin, foliage, sky, no copy)
int fs_deep_below_type(vec2 pixel)
{
    ivec2 size = textureSize(fs_deep_below, 0);
    if (any(lessThan(pixel, vec2(0.0))) || any(greaterThanEqual(pixel, vec2(size))))
    {
        return -1;
    }
    float f = texelFetch(fs_deep_below, ivec2(pixel), 0).a;
    return abs(f - GBUFFER_FLAG_HAS_PBR) < 0.02 ? 1 : (abs(f - GBUFFER_FLAG_HAS_ATMOS) < 0.02 ? 0 : -1);
}

// Whether something stands above the layer's top at xy: the share of the four nearest roof map texels that do
// (fs_deep_stands), weighted bilinearly as fs_rain_on_top weighs them for the rain, past one half. Looked up a little
// off the pixel by the world-fixed wobble the flat cover takes (fs_shelter_warp, fsSnowCoverF.glsl fs_snow_on_top):
// straight on the texels, a wall or a block at an angle to the map cut the layer in a row of one texel teeth along it,
// and the flat cover beside it ended on a different, wobbled line, a dark gap between the two.
bool fs_deep_under(vec2 xy, float top, float slope)
{
    if (fs_shelter_range.y <= 0.0)
    {
        return false;
    }
    vec2 size = vec2(textureSize(fs_shelter_map, 0));
    float texel = 2.0 / (abs(fs_shelter_mat[0][0]) * size.x);
    vec2 st = fs_shelter_uv(fs_shelter_warp(xy, texel)) * size - 0.5;
    vec2 base = floor(st);
    vec2 f = st - base;
    ivec2 b = ivec2(base);
    float e00 = fs_deep_stands(fs_shelter_texel_height(b), top, slope, texel) ? 1.0 : 0.0;
    float e10 = fs_deep_stands(fs_shelter_texel_height(b + ivec2(1, 0)), top, slope, texel) ? 1.0 : 0.0;
    float e01 = fs_deep_stands(fs_shelter_texel_height(b + ivec2(0, 1)), top, slope, texel) ? 1.0 : 0.0;
    float e11 = fs_deep_stands(fs_shelter_texel_height(b + ivec2(1, 1)), top, slope, texel) ? 1.0 : 0.0;
    return mix(mix(e00, e10, f.x), mix(e01, e11, f.x), f.y) > 0.5;
}

// Whether the layer's top at xy floats over everything under it: higher above the highest of the four nearest roof
// map texels than the snow could stand (its 0.25 m, a rim, the 8 mm lift), plus a share of the cell for how far a
// coarse triangle's straight line may leave the real ground between its corners. Far out, a cell spans metres, and a
// corner on a sloped roof let the triangle beside it drop to the ground past the eaves (the slope allowed it, as a
// steady slope continues), or reach out past the roof's edge at its height: sheets hanging in the air, at angles that
// line up with nothing. Cut per pixel, the layer ends on the roof's own edge instead.
// And whether the surface the layer lies on (surface: as the grid interpolates it) stands over the real surface here by
// more than 6 cm plus a tenth of the cell: the layer reaching past the edge of what it lies on (a platform, a deck, a
// rock's top beside dropped triangles), hanging over a lower surface. Up to 0.35 m of that the first test kept, an edge
// in the air with an open gap under it; cut here, the layer's side (fs_deep_side) closes it at the real edge.
vec2 fs_deep_metric_cell(vec2 offset_m); // fsDeepSnowUtilF.glsl
bool fs_deep_floats(vec2 xy, float top, float surface)
{
    if (fs_shelter_range.y <= 0.0)
    {
        return false;
    }
    vec2 size = vec2(textureSize(fs_shelter_map, 0));
    vec2 st = fs_shelter_uv(xy) * size - 0.5;
    ivec2 b = ivec2(floor(st));
    vec2 f = fract(st);
    float h00 = fs_shelter_texel_height(b);
    float h10 = fs_shelter_texel_height(b + ivec2(1, 0));
    float h01 = fs_shelter_texel_height(b + ivec2(0, 1));
    float h11 = fs_shelter_texel_height(b + ivec2(1, 1));
    float hi = max(max(h00, h10), max(h01, h11));
    if (hi < -0.5e9)
    {
        return false; // no surface under it: the edge field ends the layer there
    }
    vec2 cell = fs_deep_metric_cell(xy - fs_deep_grid.xy);
    float c = max(cell.x, cell.y);
    if (top - hi > 0.35 + 0.15 * c)
    {
        return true;
    }
    if (min(min(h00, h10), min(h01, h11)) < -0.5e9)
    {
        return false; // a missing texel: the edge field ends the layer there
    }
    float h = mix(mix(h00, h10, f.x), mix(h01, h11, f.x), f.y); // bilinear: a smooth line along an edge, not texel steps
    return surface - h > 0.06 + 0.1 * c;
}

// Past the near map, on the far roof map (FSShelterMap::bindFarUniforms; fs_shelter_far_range.y 0 without one): there
// is no edge field, so the layer's end on a slope too steep for it was only the nodes' and followed the coarse cells'
// triangles out there, a comb of ends along each strip of cells. Per pixel, as the near map's edge field does: the far
// map's slope over 1.5 texels either side (its texels are coarse, about 0.4 m, so a wider baseline than one texel keeps
// small rocks from punching holes), its facing as the nodes take it, and the level x foliage x facing against the
// cover's 0.65. And the floating test (fs_deep_floats) on the far map's texels.
uniform sampler2D fs_shelter_far_map;
uniform vec2 fs_shelter_far_range;
vec2 fs_far_uv(vec2 xy);         // fsDeepSnowUtilF.glsl
float fs_far_texel();
vec3 fs_far_texel_all(ivec2 t);
float fs_far_surface(vec2 xy);
bool fs_deep_far_ends(vec2 xy, float top)
{
    if (fs_shelter_far_range.y <= 0.0)
    {
        return false;
    }
    vec2 size = vec2(textureSize(fs_shelter_far_map, 0));
    ivec2 b = ivec2(floor(fs_far_uv(xy) * size - 0.5));
    float hi = max(max(fs_far_texel_all(b).x, fs_far_texel_all(b + ivec2(1, 0)).x),
                   max(fs_far_texel_all(b + ivec2(0, 1)).x, fs_far_texel_all(b + ivec2(1, 1)).x));
    if (hi < -0.5e9)
    {
        return false;
    }
    vec2 cell = fs_deep_metric_cell(xy - fs_deep_grid.xy);
    if (top - hi > 0.35 + 0.15 * max(cell.x, cell.y))
    {
        return true; // floats over everything under it
    }
    float t = 1.5 * fs_far_texel();
    float sx0 = fs_far_surface(xy - vec2(t, 0.0));
    float sx1 = fs_far_surface(xy + vec2(t, 0.0));
    float sy0 = fs_far_surface(xy - vec2(0.0, t));
    float sy1 = fs_far_surface(xy + vec2(0.0, t));
    if (min(min(sx0, sx1), min(sy0, sy1)) < -0.5e9)
    {
        return false; // a missing tap: leave the end to the nodes
    }
    vec2 grad = vec2(sx1 - sx0, sy1 - sy0) / (2.0 * t);
    float facing = smoothstep(0.55, 0.85, normalize(vec3(-grad, 1.0)).z); // fsDeepSnowNodeF.glsl fs_deep_facing
    return !fs_deep_covers(fs_deep_level(xy) * fs_foliage_through(xy) * facing);
}

// Test the same coverage for the top and the side of the bank.
bool fs_deep_keep(vec2 xy, float top, float surface)
{
    // the edge field's 0 contour, read bilinearly as the node pass reads it: a smooth curve, not the roof map's texels
    // or the grid's triangles (the field is the near map's: past it, on the far roof map, fs_deep_far_ends ends it)
    bool far_px = fs_deep_in_far(xy, fs_deep_maps);
    if (!far_px && textureLod(fs_deep_edge, fs_shelter_uv(xy), 0.0).r < 0.0)
    {
        return false;
    }
    // where the flat cover's own level (the same memory, the same filtering) falls to 0.65, per pixel, not on the
    // grid's triangles. Not times the facing: interpolated across a crease, its 0.65 crossing sat mid triangle wherever
    // the lattice fell and the lip moved with the avatar; the facing's end is in the edge field.
    if (!fs_deep_covers(fs_deep_level(xy) * fs_foliage_through(xy)))
    {
        return false;
    }
    // where the rim or the maps' fade has brought it to the lift (the straight edge of its square)
    if (fs_deep_fade(fs_deep_rim_uv(fs_deep_grid.xy, xy), fs_deep_maps_dist(xy, fs_deep_maps)) <= 0.0)
    {
        return false;
    }
    // under an overhang (a chair's seat, a table) or beside a kerb's top: where the flat cover counts the floor as
    // sheltered; hanging in the air or past the edge of what it lies on; past the near map, the far map's tests
    if (!far_px && (fs_deep_under(xy, top, vary_slope) || fs_deep_floats(xy, top, surface)))
    {
        return false;
    }
    return !(far_px && fs_deep_far_ends(xy, top));
}

// The window depth of agent space point p, as the mesh is rasterised
float fs_deep_window_depth(vec3 p)
{
    vec4 clip = fs_deep_proj * (fs_deep_view_rot * vec4(p - fs_deep_cam, 1.0));
    float z = clip.z / clip.w;
#ifdef REVERSE_Z
    return z;
#else
    return z * 0.5 + 0.5;
#endif
}

// The real surface at agent xy on the near roof map, read bilinearly (a smooth line along an edge); -1e9 where there is
// none to read (a missing texel, past the near map)
float fs_deep_real_surface(vec2 xy)
{
    if (fs_shelter_range.y <= 0.0 || fs_deep_in_far(xy, fs_deep_maps))
    {
        return -1.0e9;
    }
    vec2 st = fs_shelter_uv(xy) * vec2(textureSize(fs_shelter_map, 0)) - 0.5;
    ivec2 b = ivec2(floor(st));
    vec2 f = fract(st);
    float h00 = fs_shelter_texel_height(b);
    float h10 = fs_shelter_texel_height(b + ivec2(1, 0));
    float h01 = fs_shelter_texel_height(b + ivec2(0, 1));
    float h11 = fs_shelter_texel_height(b + ivec2(1, 1));
    if (min(min(h00, h10), min(h01, h11)) < -0.5e9)
    {
        return -1.0e9;
    }
    return mix(mix(h00, h10, f.x), mix(h01, h11, f.x), f.y);
}

// Walk under the sheet until the first supported bank. A narrow bank can end again before the ray
// reaches the ground, so a miss at the far end cannot rule out a side. The side reaches down to the
// real ground beside the edge where that lies close under the support (a platform's or a rock's edge,
// up to the gap fs_deep_floats lets a sheet float), so it stands on the ground instead of ending in
// the air; past a higher ledge (a roof's eaves) it stops just under the support, with no curtain down
// the wall.
const int FS_DEEP_SIDE_STEPS = 24;
const int FS_DEEP_SIDE_REFINE = 5;
const float FS_DEEP_SIDE_REACH = 2.4; // horizontal metres, even at grazing angles
const float FS_DEEP_SIDE_LEAN = 0.35; // how far the side's normal leans from the top's toward the camera

bool fs_deep_side(vec3 plane, out vec3 q, out vec3 n)
{
    q = vec3(0.0);
    n = vec3(0.0, 0.0, 1.0);
    vec3 p0 = vec3(vary_xy, vary_top);
    float thickness = vary_top - vary_surface;
    if (!gl_FrontFacing || thickness <= 0.0 || abs(plane.z) < 1.0e-12)
    {
        return false;
    }

    // The support's slope, independent of snow shading, footprints and the taper at the lip.
    vec2 grad = -plane.xy / plane.z;
    vec3 v = normalize(p0 - fs_deep_cam);
    float horizontal = length(v.xy);
    float descent = dot(grad, v.xy) - v.z;
    if (horizontal < 1.0e-4 || descent <= 1.0e-4)
    {
        return false;
    }
    vec2 cell = fs_deep_metric_cell(p0.xy - fs_deep_grid.xy);
    float drop_max = 0.35 + 0.15 * max(cell.x, cell.y); // as fs_deep_floats
    float t_max = min((thickness + 0.08 + drop_max) / descent, FS_DEEP_SIDE_REACH / horizontal);
    // Short rays take few samples. Keep the first 60 cm fine even when looking nearly level.
    float reach = horizontal * t_max;
    float step_m = min(reach, 0.06);
    float t_lo = 0.0;
    float t_hi = 0.0;
    for (int i = 0; i < FS_DEEP_SIDE_STEPS; ++i)
    {
        float t = min(t_lo + step_m / horizontal, t_max);
        vec3 s = p0 + v * t;
        float rise = dot(grad, s.xy - p0.xy);
        // the side's foot here: just under the support, or the real ground beside the edge where that is close under it
        float support = vary_surface + rise;
        float ground = fs_deep_real_surface(s.xy);
        float foot = support - ground < drop_max ? min(support, ground) - 0.02 : support - 0.08;
        if (s.z < foot)
        {
            return false; // under the ground (it hides the rest) or below where a side could hang
        }
        if (fs_deep_keep(s.xy, p0.z + rise, support))
        {
            t_hi = t;
            break;
        }
        if (t >= t_max)
        {
            return false;
        }
        t_lo = t;
        if (i >= 9)
        {
            step_m = min(step_m + 0.02, 0.16);
        }
    }
    if (t_hi <= 0.0)
    {
        return false;
    }
    for (int k = 0; k < FS_DEEP_SIDE_REFINE; ++k)
    {
        float t = 0.5 * (t_lo + t_hi);
        vec3 s = p0 + v * t;
        float rise = dot(grad, s.xy - p0.xy);
        if (fs_deep_keep(s.xy, p0.z + rise, vary_surface + rise))
        {
            t_hi = t;
        }
        else
        {
            t_lo = t;
        }
    }
    q = p0 + v * t_hi;
    // lit mostly as the sheet's top, leaning a little back along the ray: a level normal caught far less sky and sun
    // than the top beside it, and the side read as a dark band along every edge
    vec3 top_n = normalize(vary_normal) * mat3(fs_deep_view_rot); // agent space
    vec3 side = normalize(top_n + FS_DEEP_SIDE_LEAN * normalize(vec3(-v.xy, 0.0)));
    n = normalize(mat3(fs_deep_view_rot) * side);
    return true;
}

void main()
{
    bool side = false;
    vec3 side_n = vec3(0.0, 0.0, 1.0);
    float side_depth = gl_FragCoord.z;
    // Take derivatives before the per-pixel coverage branch. Even a thin lip can expose daylight.
    vec3 support = vec3(vary_xy, vary_surface);
    vec3 plane = cross(dFdx(support), dFdy(support));
    if (!fs_deep_keep(vary_xy, vary_top, vary_surface))
    {
        vec3 q;
        side = fs_deep_side(plane, q, side_n);
        if (!side)
        {
            discard;
        }
        side_depth = fs_deep_window_depth(q);
#ifdef REVERSE_Z
        side_depth = min(side_depth, gl_FragCoord.z); // only ever farther (the conservative depth layout)
#else
        side_depth = max(side_depth, gl_FragCoord.z);
#endif
    }
    // a camera down in the snow (a low shot at the boots) sees the layer's top from below, a grey slab across the
    // picture: the snow it stands in is not drawn. From further below (a glass floor) the underside stays.
    if (!gl_FrontFacing && vary_top - fs_deep_cam.z < 0.35)
    {
        discard;
    }
    // seen from below (a glass floor), it faces down; a back face seen from above is a steep wall turned away, which
    // keeps its normal: flipped it points down and goes black
    vec3 n = side ? side_n : normalize(vary_normal) * (gl_FrontFacing || fs_deep_cam.z > vary_top ? 1.0 : -1.0);
    // written on every path that is not discarded: a side's depth, a carved print's, or the mesh's own
#ifdef FS_DEEP_CARVE
    gl_FragDepth = side ? side_depth : fs_deep_carve_depth(n);
#else
    gl_FragDepth = side_depth;
#endif
    bool pbr = fs_deep_pbr > 0.5;
    if (fs_deep_below_on > 0.5)
    {
        // the copy has the G-buffer's size, so its pixels are gl_FragCoord's
        int type = vary_below.w > 0.0 ? fs_deep_below_type((vary_below.xy / vary_below.w * 0.5 + 0.5) * vec2(textureSize(fs_deep_below, 0)))
                                      : -1;
        type = type < 0 ? fs_deep_below_type(gl_FragCoord.xy) : type;
        pbr = type < 0 ? pbr : type == 1;
    }
    if (pbr) // as pbrterrainF.glsl: linear colour, ORM, the mesh normal as the geometric one
    {
        frag_data[0] = vec4(FS_DEEP_SNOW_BASE, 0.0);
        frag_data[1] = packORM(vec3(1.0, FS_DEEP_SNOW_ROUGH, 0.0)); // occlusion, roughness, metal
        frag_data[2] = encodeNormalGeo(n, n, fs_deep_snow_flag(true));
    }
    else // as terrainF.glsl: sRGB colour (alpha 0: lit, not fullbright), no specular, no environment reflection
    {
        frag_data[0] = vec4(FS_DEEP_SNOW_BASE_SRGB, 0.0);
        frag_data[1] = vec4(0.0, 0.0, 0.0, -1.0);
        frag_data[2] = encodeNormal(n, 0.0, fs_deep_snow_flag(false));
    }
#if defined(HAS_EMISSIVE)
    frag_data[3] = vec4(0.0);
#endif
}
