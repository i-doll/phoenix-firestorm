// Weather: deep snow (fsdeepsnow.h). The rules the node pass, the grid draw and soften share, with no stage specific
// parts (no derivatives, no implicit lod), so the file links into either stage. At its end, the far roof map's readers
// (fs_far_*), which the weather pass and the deep snow take beyond the near roof map. It also declares the region water
// uniforms fs_deep_water reads (set by fs_bind_region_waters for the node pass and soften; inactive in the grid
// program, which never calls it). Each rule is the twin of a function in indra/newview/fsweathermath.cpp, which is
// unit tested: keep both in step.

/*[EXTRA_CODE_HERE]*/

// The grid's nodes on world-fixed lattices (FSDeepSnow::bindLattice), so walking does not resample the ground under them
uniform vec4 fs_deep_lattice;     // x: N/2, y, z: the centre's phase (its global fine cell index mod 256, per axis), w: fine cell (m)
uniform vec2 fs_deep_extent;      // x: the extension nodes each side past N/2 (fsweather::deepSnowExtension), y: the far reach (m)

const float FS_DEEP_RING_32NDS[4] = float[4](8.0, 6.0, 4.0, 3.0); // rings 1..4, in 32nds of N/2 (ring 0: 11)

// Twin of fsweather's dsRingNodes: ring k's node count; rings 5..8, the extension past the detail range, N/32 each
float fs_deep_ring_nodes(int k, float half_n)
{
    if (k > 4)
    {
        return max(floor(half_n / 16.0), 1.0);
    }
    return floor(half_n * FS_DEEP_RING_32NDS[clamp(k, 1, 4) - 1] / 32.0);
}

// Twin of fsweather's dsAxisPos: node m >= 0's offset in fine cells along an axis, phase ph
float fs_deep_axis_pos(float m, float ph, float half_n)
{
    float m0 = floor(half_n * 11.0 / 32.0); // whole nodes, as the C++ integer division
    if (m <= m0) return m;
    float e = m0;
    float idx = m0;
    for (int k = 1; k <= 8; ++k)
    {
        float stride = float(1 << k); // not "step", which would hide the built-in
        float mk = fs_deep_ring_nodes(k, half_n);
        float start = e + stride - mod(ph + e, stride);
        if (m <= idx + mk || k == 8) return start + (m - idx - 1.0) * stride;
        e = start + (mk - 1.0) * stride;
        idx += mk;
    }
    return m;
}

// Twin of fsweather::deepSnowAxis: node m's offset (fine cells) from the centre along an axis of phase ph
float fs_deep_axis(float m, float ph)
{
    return m >= 0.0 ? fs_deep_axis_pos(m, ph, fs_deep_lattice.x) : -fs_deep_axis_pos(-m, mod(256.0 - ph, 256.0), fs_deep_lattice.x);
}

// A node's agent xy (node: 0..N + 2 x the extension, the centre at N/2 + the extension), the grid centred at centre
vec2 fs_deep_node_xy(vec2 centre, vec2 node)
{
    vec2 m = node - (fs_deep_lattice.x + fs_deep_extent.x);
    return centre + vec2(fs_deep_axis(m.x, fs_deep_lattice.y), fs_deep_axis(m.y, fs_deep_lattice.z)) * fs_deep_lattice.w;
}

// Twin of fsweather::deepSnowSpacing: the size of the grid's cells about an offset from its centre (fine cells, per
// axis), smooth and world-fixed in that it depends on where the point is, not on which ring its node falls in: from
// each ring's spacing (1, 2, 4, 8, 16 fine cells) at its start, rising linearly to twice that at the next ring's
// start, so continuous and never under the spacing the node has (the phase only moves a ring's start outwards). The
// probes, the trail box and the lee's width take it, so a node does not change them where a ring boundary passes it.
float fs_deep_spacing(float p_cells, float half_n)
{
    float b = floor(half_n * 11.0 / 32.0); // ring 0 ends
    if (p_cells <= b) return 1.0 + p_cells / max(b, 1.0); // b is 0 on a grid under 3 nodes across
    for (int k = 1; k <= 8; ++k)
    {
        float stride = float(1 << k);
        float nb = b + stride * fs_deep_ring_nodes(k, half_n); // ring k ends
        if (p_cells <= nb || k == 8) return stride * min(1.0 + (p_cells - b) / (nb - b), 2.0);
        b = nb;
    }
    return 512.0;
}

vec2 fs_deep_metric_cell(vec2 offset_m)
{
    vec2 p = abs(offset_m) / fs_deep_lattice.w;
    return vec2(fs_deep_spacing(p.x, fs_deep_lattice.x), fs_deep_spacing(p.y, fs_deep_lattice.x)) * fs_deep_lattice.w;
}

// The rim fade's coordinate of agent xy: its offset from the grid centre in far reaches (fs_deep_extent.y, the detail
// range's 2N fine cells when there is no extension), metric so the fade stays put on the ground while the rings' spacing
// changes under it
vec2 fs_deep_rim_uv(vec2 centre, vec2 xy)
{
    return (xy - centre) / max(fs_deep_extent.y, 4.0 * fs_deep_lattice.x * fs_deep_lattice.w);
}

// The water height of the region holding agent space xy (pipeline.cpp fs_bind_region_waters); in_region false
// outside every listed region, which takes the agent region's. Shared by the node pass and soften's lying snow.
const int FS_SNOW_MAX_REGIONS = 16;
uniform int fs_snow_region_count;
uniform vec4 fs_snow_region_rect[FS_SNOW_MAX_REGIONS];   // agent space x, y min and x, y max
uniform float fs_snow_region_water[FS_SNOW_MAX_REGIONS]; // water height, agent space z
uniform float fs_snow_water_z;    // the agent region's water height (agent z)
float fs_deep_water(vec2 xy, out bool in_region)
{
    for (int i = 0; i < fs_snow_region_count && i < FS_SNOW_MAX_REGIONS; ++i)
    {
        vec4 r = fs_snow_region_rect[i];
        if (xy.x >= r.x && xy.y >= r.y && xy.x < r.z && xy.y < r.w)
        {
            in_region = true;
            return fs_snow_region_water[i];
        }
    }
    in_region = false;
    return fs_snow_water_z;
}

// Twin of fsweather::deepSnowThickness: metres under a cover of level 0..1, 0 until the cover is whole
float fs_deep_thickness(float level)
{
    return level * 0.25 * smoothstep(0.65, 0.9, level);
}

// Twin of fsweather::deepSnowHeight: metres above the surface, the 8 mm lift included
float fs_deep_height(float level, float pressed, float edge, float rim, float facing)
{
    return fs_deep_thickness(level) * (1.0 - 0.9 * pressed) * edge * rim * facing + 0.008;
}

// Weather: snow trails, the surface level rule (twin of fsweather::printOnLevel). The trail map's b channel holds the
// height of the surface each print was made on (FSSnowTrails); a print applies to a surface at surface_z only near
// that level: 1 on it, 0 on a floor above or below it (the ground under a walkway, a deck over the snow), soft over
// 0.1 m. extra_below widens the band for a surface standing higher than the sole (the deep layer's top). Ideas from
// i-doll's weather work (https://github.com/i-doll/phoenix-firestorm, feat/weather), done our own way.
float fs_trail_level(float surface_z, float sole_z, float extra_below)
{
    float d = sole_z - surface_z; // the sole above the surface: positive
    float below = 0.35 + max(extra_below, 0.0);
    return (1.0 - smoothstep(0.35, 0.45, d)) * (1.0 - smoothstep(below, below + 0.1, -d));
}

// Weather: snow trails, the trail map's two levels (FSSnowTrails::bindUniforms), side by side in one texture so they
// take one sampler and one texture unit:
//   level 0, near: 2 cm texels, the square fs_trail_rect (xy its corner in agent space, z its side in metres), its
//     prints out to fs_trail_rect.w metres from the camera; w 0 without a map (nothing reads either level then)
//   level 1, far (FSWeatherSnowTrailRange past the near radius): coarser texels, the square fs_trail_far, its prints
//     out to fs_trail_far.w metres; w 0 without it
// fs_trail_near_box and fs_trail_far_box: each level's part of the texture, xy the uv of its corner, zw its uv size.
// With the far level on, the near map's prints are not faded by distance: the readers hand over from near to far over
// FS_TRAIL_BLEND metres before the near radius (fs_trail_weights); without it the near map fades its prints itself.
uniform sampler2D fs_trail_map;
uniform vec4 fs_trail_rect;
uniform vec4 fs_trail_far;
uniform vec4 fs_trail_near_box;
uniform vec4 fs_trail_far_box;
const float FS_TRAIL_BLEND = 2.0;     // m, near to far
const float FS_TRAIL_FAR_FADE = 4.0;  // m, the far level fading out before its radius
const float FS_TRAIL_NO_LEVEL = -60000.0;

vec4 fs_trail_level_rect(int lvl)
{
    return lvl == 0 ? fs_trail_rect : fs_trail_far;
}

vec4 fs_trail_level_box(int lvl)
{
    return lvl == 0 ? fs_trail_near_box : fs_trail_far_box;
}

// agent xy in the level's own uv, 0..1 over its square
vec2 fs_trail_level_uv(vec2 xy, int lvl)
{
    vec4 r = fs_trail_level_rect(lvl);
    return (xy - r.xy) / r.z;
}

bool fs_trail_inside(vec2 luv)
{
    return all(greaterThanEqual(luv, vec2(0.0))) && all(lessThanEqual(luv, vec2(1.0)));
}

// the level's texels across
float fs_trail_level_res(int lvl)
{
    return fs_trail_level_box(lvl).z * float(textureSize(fs_trail_map, 0).x);
}

// metres per texel of the level
float fs_trail_texel_m(int lvl)
{
    return fs_trail_level_rect(lvl).z / fs_trail_level_res(lvl);
}

// one bilinear tap of the level at its own uv, kept half a texel inside its part of the texture, so the other level
// never bleeds in
vec4 fs_trail_tap(vec2 luv, int lvl)
{
    vec4 box = fs_trail_level_box(lvl);
    vec2 half_texel = 0.5 / vec2(textureSize(fs_trail_map, 0));
    return textureLod(fs_trail_map, box.xy + clamp(luv * box.zw, half_texel, box.zw - half_texel), 0.0);
}

// how much each level counts at agent xy: x near, y far; both 0 without a map
vec2 fs_trail_weights(vec2 xy)
{
    if (fs_trail_rect.w <= 0.0)
    {
        return vec2(0.0);
    }
    if (fs_trail_far.w <= 0.0)
    {
        return vec2(1.0, 0.0); // the near map fades its own prints out
    }
    float d = length(xy - (fs_trail_rect.xy + 0.5 * fs_trail_rect.z)); // the near square is centred on the camera
    float wn = 1.0 - smoothstep(fs_trail_rect.w - FS_TRAIL_BLEND, fs_trail_rect.w, d);
    float wf = (1.0 - wn) * (1.0 - smoothstep(fs_trail_far.w - FS_TRAIL_FAR_FADE, fs_trail_far.w, d));
    return vec2(wn, wf);
}

// The trail map at agent xy, both levels blended: r how pressed, g the rim, b the print's level less fs_trail_ref
// (from the level that counts more), a unused. Off the map: (0, 0, FS_TRAIL_NO_LEVEL, 0).
vec4 fs_trail_sample(vec2 xy)
{
    vec4 result = vec4(0.0, 0.0, FS_TRAIL_NO_LEVEL, 0.0);
    vec2 w = fs_trail_weights(xy);
    float best = 0.0;
    for (int lvl = 0; lvl < 2; ++lvl)
    {
        float wl = lvl == 0 ? w.x : w.y;
        vec2 luv = fs_trail_level_uv(xy, lvl);
        if (wl <= 0.0 || !fs_trail_inside(luv))
        {
            continue;
        }
        vec4 t = fs_trail_tap(luv, lvl);
        result.rg += t.rg * wl;
        if (wl > best)
        {
            best = wl;
            result.b = t.b;
        }
    }
    return result;
}

// The level's pressed (r) and rim (g) at its own uv as a cubic B-spline, from four bilinear taps (no gradient): the
// carving's march, so the shape it finds is the smooth one the lighting sees (fs_trail_bspline_level), not the
// bilinear read's facets
vec2 fs_trail_smooth_rg_level(vec2 luv, int lvl)
{
    float res = fs_trail_level_res(lvl);
    vec2 st = luv * res - 0.5;
    vec2 i0 = floor(st);
    vec2 f = st - i0;
    vec2 g = 1.0 - f;
    vec2 w0 = g * g * g / 6.0;
    vec2 w1 = (3.0 * f * f * f - 6.0 * f * f + 4.0) / 6.0;
    vec2 w2 = (-3.0 * f * f * f + 3.0 * f * f + 3.0 * f + 1.0) / 6.0;
    vec2 w3 = f * f * f / 6.0;
    vec2 a = w0 + w1;
    vec2 b = w2 + w3;
    vec2 p0 = (i0 - 0.5 + w1 / a) / res; // each pair of texels as one bilinear tap between them
    vec2 p1 = (i0 + 1.5 + w3 / b) / res;
    return a.y * (a.x * fs_trail_tap(p0, lvl).rg + b.x * fs_trail_tap(vec2(p1.x, p0.y), lvl).rg)
         + b.y * (a.x * fs_trail_tap(vec2(p0.x, p1.y), lvl).rg + b.x * fs_trail_tap(p1, lvl).rg);
}

// fs_trail_smooth_rg_level at agent xy, both levels blended (fs_trail_weights); 0 off the map. The carving's march, so
// it carves the far level's prints too and hands over from near to far where the lighting does.
vec2 fs_trail_smooth_rg(vec2 xy)
{
    vec2 rg = vec2(0.0);
    vec2 w = fs_trail_weights(xy);
    for (int lvl = 0; lvl < 2; ++lvl)
    {
        float wl = lvl == 0 ? w.x : w.y;
        vec2 luv = fs_trail_level_uv(xy, lvl);
        if (wl > 0.0 && fs_trail_inside(luv))
        {
            rg += fs_trail_smooth_rg_level(luv, lvl) * wl;
        }
    }
    return rg;
}

// Metres per trail texel at agent xy: the two levels' texels blended by their weights, so a step length taken from it
// changes smoothly where the levels hand over (a jump would show as a line on screen)
float fs_trail_texel_at(vec2 xy)
{
    vec2 w = fs_trail_weights(xy);
    float near_m = fs_trail_texel_m(0);
    if (w.y <= 0.0)
    {
        return near_m; // also without the far level, whose box is empty
    }
    return (w.x * near_m + w.y * fs_trail_texel_m(1)) / (w.x + w.y);
}

// Weather: snow trails, the smooth read of one level's pressed (r) and rim (g) channels at its own uv: a cubic B-spline
// over the 4 x 4 texels around it (16 texel fetches), with its exact gradient. A bilinear read's slope is constant
// inside each texel and jumps at every texel edge, so normals taken from it by finite differences showed the map's
// grid: square facets and a staircase along every diagonal print wall. The B-spline's slope is continuous, so the light
// runs smoothly over the walls and rims. It smooths a little (a print's 2 cm texels, the walls 4 cm and more). The b
// channel (the print's level) is not read here: the spline reaches a texel further than a bilinear tap, past the quad
// each print writes its level over. Out: rg the value, grad (dr/dx, dr/dy, dg/dx, dg/dy) per metre, mean_rg the 4 x 4
// box's mean (a blurred value about 4 texels across, for the grooves' occlusion). Texels past the level's edge are
// clamped to it.
void fs_trail_bspline_level(vec2 luv, int lvl, out vec2 rg, out vec4 grad, out vec2 mean_rg)
{
    vec4 box = fs_trail_level_box(lvl);
    vec2 tex = vec2(textureSize(fs_trail_map, 0));
    ivec2 origin = ivec2(box.xy * tex + 0.5);
    ivec2 size = ivec2(box.zw * tex + 0.5);
    vec2 st = luv * vec2(size) - 0.5;
    vec2 i0 = floor(st);
    vec2 f = st - i0;
    vec2 g = 1.0 - f;
    // the cubic B-spline's weights and their derivatives, per axis
    vec4 wx = vec4(g.x * g.x * g.x, 3.0 * f.x * f.x * f.x - 6.0 * f.x * f.x + 4.0, -3.0 * f.x * f.x * f.x + 3.0 * f.x * f.x + 3.0 * f.x + 1.0,
                   f.x * f.x * f.x) / 6.0;
    vec4 wy = vec4(g.y * g.y * g.y, 3.0 * f.y * f.y * f.y - 6.0 * f.y * f.y + 4.0, -3.0 * f.y * f.y * f.y + 3.0 * f.y * f.y + 3.0 * f.y + 1.0,
                   f.y * f.y * f.y) / 6.0;
    vec4 dx = vec4(-0.5 * g.x * g.x, 1.5 * f.x * f.x - 2.0 * f.x, -1.5 * f.x * f.x + f.x + 0.5, 0.5 * f.x * f.x);
    vec4 dy = vec4(-0.5 * g.y * g.y, 1.5 * f.y * f.y - 2.0 * f.y, -1.5 * f.y * f.y + f.y + 0.5, 0.5 * f.y * f.y);
    ivec2 base = ivec2(i0) - ivec2(1);
    ivec2 last = size - ivec2(1);
    rg = vec2(0.0);
    grad = vec4(0.0);
    mean_rg = vec2(0.0);
    for (int j = 0; j < 4; ++j)
    {
        vec2 row = vec2(0.0);
        vec2 row_d = vec2(0.0);
        for (int i = 0; i < 4; ++i)
        {
            vec2 v = texelFetch(fs_trail_map, origin + clamp(base + ivec2(i, j), ivec2(0), last), 0).rg;
            row += v * wx[i];
            row_d += v * dx[i];
            mean_rg += v;
        }
        rg += row * wy[j];
        grad += vec4(row_d.x * wy[j], row.x * dy[j], row_d.y * wy[j], row.y * dy[j]);
    }
    mean_rg *= 1.0 / 16.0;
    grad *= float(size.x) / fs_trail_level_rect(lvl).z; // per texel to per metre
}

// The smooth read (fs_trail_bspline_level) at agent xy, both levels blended (fs_trail_weights); all 0 off the map
void fs_trail_smooth(vec2 xy, out vec2 rg, out vec4 grad, out vec2 mean_rg)
{
    rg = vec2(0.0);
    grad = vec4(0.0);
    mean_rg = vec2(0.0);
    vec2 w = fs_trail_weights(xy);
    for (int lvl = 0; lvl < 2; ++lvl)
    {
        float wl = lvl == 0 ? w.x : w.y;
        vec2 luv = fs_trail_level_uv(xy, lvl);
        if (wl <= 0.0 || !fs_trail_inside(luv))
        {
            continue;
        }
        vec2 l_rg;
        vec4 l_grad;
        vec2 l_mean;
        fs_trail_bspline_level(luv, lvl, l_rg, l_grad, l_mean);
        rg += l_rg * wl;
        grad += l_grad * wl;
        mean_rg += l_mean * wl;
    }
}

// Weather: lying snow, the snow memory's level at uv read as a cubic B-spline from four bilinear taps (the filtered
// memory, FSSnowMemory). A plain bilinear read bends at every cell edge (2 m and more), so the patch threshold and the
// deep layer's 0.65 isoline showed the cells as straight segments and corners along a lee; the spline's level is smooth
// across them. The flat cover (fsSnowCoverF.glsl) and the deep layer (fs_deep_level) read it the same way, so the layer
// still ends where the flat cover stops being whole.
float fs_snow_mem_smooth(sampler2D mem, vec2 uv)
{
    vec2 size = vec2(textureSize(mem, 0));
    vec2 st = uv * size - 0.5;
    vec2 i0 = floor(st);
    vec2 f = st - i0;
    vec2 g = 1.0 - f;
    vec2 w0 = g * g * g / 6.0;
    vec2 w1 = (3.0 * f * f * f - 6.0 * f * f + 4.0) / 6.0;
    vec2 w2 = (-3.0 * f * f * f + 3.0 * f * f + 3.0 * f + 1.0) / 6.0;
    vec2 w3 = f * f * f / 6.0;
    vec2 a = w0 + w1;
    vec2 b = w2 + w3;
    vec2 p0 = (i0 - 0.5 + w1 / a) / size; // each pair of texels as one bilinear tap between them
    vec2 p1 = (i0 + 1.5 + w3 / b) / size;
    return a.y * (a.x * textureLod(mem, p0, 0.0).r + b.x * textureLod(mem, vec2(p1.x, p0.y), 0.0).r)
         + b.y * (a.x * textureLod(mem, vec2(p0.x, p1.y), 0.0).r + b.x * textureLod(mem, p1, 0.0).r);
}

// Weather: deep snow carving (FSWeatherDeepSnowCarve, FSDeepSnow): out to the trails' range the grid's fragments carve the prints
// per pixel (fsDeepSnowF.glsl FS_DEEP_CARVE) and the nodes leave them out (fsDeepSnowNodeF.glsl), fading to the nodes'
// prints beyond. xy: the camera (agent space), z: where the fade starts, w: where it ends (m, level distance); w 0:
// carving off, the nodes press as before.
uniform vec4 fs_deep_carve;
float fs_deep_carve_weight(vec2 xy)
{
    if (fs_deep_carve.w <= 0.0)
    {
        return 0.0;
    }
    return 1.0 - smoothstep(fs_deep_carve.z, fs_deep_carve.w, length(xy - fs_deep_carve.xy));
}

// Twin of fsweather::deepSnowRim: 1 inside, 0 before the grid's edge (uv: fs_deep_rim_uv, in reaches)
float fs_deep_rim(vec2 uv)
{
    return 1.0 - smoothstep(0.67, 0.95, max(abs(uv.x), abs(uv.y)));
}

// Twin of fsweather::deepSnowMapFade: 0 at the edge of the roof map or snow memory, 1 from 3 m inside
float fs_deep_map_fade(float dist_to_map_edge)
{
    return smoothstep(0.0, 3.0, dist_to_map_edge);
}

// Twin of fsweather::deepSnowFade: the share of a print the geometry carries (soften shades 1 - this)
float fs_deep_fade(vec2 uv, float dist_to_map_edge)
{
    return fs_deep_rim(uv) * fs_deep_map_fade(dist_to_map_edge);
}

// Twin of fsweather::deepSnowJump: a change in the surface that is no slope (slope_dz: what the local slope predicts)
bool fs_deep_jump(float dz, float slope_dz)
{
    return abs(dz - slope_dz) > 0.10;
}

// Twin of fsweather::deepSnowRoughProbe: the rough rule's probe 0..2, 0.06, 0.15, 0.30 m whatever the cell, so a roof or
// block top of a metre or two keeps a layer far from the avatar, where the cells are coarse
float fs_deep_rough_probe(int probe)
{
    return probe == 0 ? 0.06 : (probe == 1 ? 0.15 : 0.30);
}

// Twin of fsweather::DEEP_SNOW_BANK: the width (m) of the bank where the layer ends, over the edge field's distance.
// Within the field's exact reach (about 3.3 roof map texels, 0.52 m), at least three cells out to the ring at 6 m at
// range 15, and the bank's steepest at about 40 degrees for the full 0.25 m.
const float FS_DEEP_BANK = 0.45;

// Twin of fsweather::deepSnowBank: the height's scale at an edge field distance, the same at a world point whatever
// the grid's lattice there
float fs_deep_bank(float dist)
{
    return smoothstep(0.0, FS_DEEP_BANK, dist);
}

// Twin of fsweather::deepSnowLeeWidth: the width (m) of the bank before a lee, at least the edge field's bank and two
// snow memory cells (so the bank does not show them); not the grid's cells, so it stays put as the rings move
float fs_deep_lee_width(float mem_cell)
{
    return max(FS_DEEP_BANK, 2.0 * mem_cell);
}

// A node's r (fsweather::DEEP_SNOW_HARD, DEEP_SNOW_LOW, DEEP_SNOW_ROUGH): its height (>= 0) where the cover is whole,
// -2 (low) where only the level is too low or the edge field is past the end (the layer's end is cut per pixel,
// fs_deep_covers; drawn at the lift, or as far as 0.4 m under it: r -2 less that, fs_deep_grid_height), -1
// (hard) where nothing may lie: no surface, water, outside the maps; -3 (rough) on a ragged surface, a canopy or a
// chair's seat (FS_DEEP_LOW, FS_DEEP_HARD, FS_DEEP_ROUGH in the node pass)

// Twin of fsweather::deepSnowHardInvalid
bool fs_deep_hard_invalid(float r)
{
    return r < 0.0 && r > -1.5;
}

// Twin of fsweather::deepSnowRoughNode
bool fs_deep_rough_node(float r)
{
    return r < -2.5;
}

// Twin of fsweather::deepSnowLowNode: -2 less how far under the lift it is drawn, -2.4 .. -2
bool fs_deep_low_node(float r)
{
    return r <= -1.5 && r >= -2.5;
}

// Twin of fsweather::deepSnowRoughDrops: a rough corner drops its triangle unless it stands across a jump above the
// triangle's lowest corner (lowered: fs_deep_lowered), where the grid brings it down to that corner: under a chair's seat
// or a canopy's edge the layer then goes on at the floor and its fragments end it where the seat stands above it
bool fs_deep_rough_drops(float r, bool lowered)
{
    return fs_deep_rough_node(r) && !lowered;
}

// Twin of fsweather::deepSnowLiftsNeighbour: whether a node (r) brings its eight neighbours down to the lift: hard
// invalid (a hole) or rough, ends the edge field does not see (outside the maps, a canopy). A slope's or a lee's end is
// the edge field's: its bank is already about 0 at the nodes beside it.
bool fs_deep_lifts_neighbour(float r)
{
    return fs_deep_hard_invalid(r) || fs_deep_rough_node(r);
}

// Twin of fsweather::deepSnowGridHeight: the height the grid draws a node at (r: its value). A low node lies at the
// 8 mm lift; so does a node with a neighbour that lifts it (fs_deep_lifts_neighbour) among its eight: a corner of a
// dropped triangle, the open edge of a hole, or the foot of a slope's end: every hole ends at the flat cover instead of
// a cliff
float fs_deep_grid_height(float r, bool lifted)
{
    if (lifted || (r < 0.0 && !fs_deep_low_node(r)))
    {
        return 0.008;
    }
    // a low node below the lift by how far under it the node pass put it (fsDeepSnowNodeF.glsl fs_deep_low_under), so
    // the line from a raised neighbour reaches the lift where the fragments end the layer
    return r < 0.0 ? 0.008 + min(r + 2.0, 0.0) : r;
}

// Twin of fsweather::deepSnowCovers: per pixel, whether the layer covers a point of effective level (level x facing),
// so it ends on the level field's own 0.65 isoline, the one the flat cover's level comes from, not on the grid
bool fs_deep_covers(float eff_level)
{
    return eff_level > 0.65;
}

// Twin of fsweather::deepSnowEdgeEnd: the edge field's mask, whether a roof map texel ends the layer: no surface (-1e9),
// under water + 0.05, cover not whole (eff_level, as fs_deep_covers), or the upper side of a jump to a neighbour (a
// block's top edge; the ground at a wall's foot keeps its snow up to the wall)
bool fs_deep_edge_end(float surface, float water_z, float eff_level, bool upper_of_jump)
{
    return !(surface > -1.0e9) || surface < water_z + 0.05 || !fs_deep_covers(eff_level) || upper_of_jump;
}

// FSSnowMemory::bindUniforms (the node pass and the grid's fragments)
uniform sampler2D fs_snow_mem;    // r: level 0..1 (filtered)
uniform vec4 fs_snow_mem_xform;   // xy: corner (agent space), z: side (m), w: 1 when valid
uniform float fs_snow_general;    // the general level, beyond the memory

// The level the memory holds at xy (fs_snow_mem_smooth), the general level beyond it, blended over its last 8 m (as
// fs_snow_layer)
float fs_deep_level(vec2 xy)
{
    vec2 muv = (xy - fs_snow_mem_xform.xy) / fs_snow_mem_xform.z;
    vec2 medge = min(muv, 1.0 - muv) * fs_snow_mem_xform.z;
    float beyond = 1.0 - smoothstep(0.0, 8.0, min(medge.x, medge.y));
    float level = beyond < 1.0 ? fs_snow_mem_smooth(fs_snow_mem, muv) : 0.0;
    return mix(level, fs_snow_general, beyond);
}

// Twin of fsweather::deepSnowValid (-1e9 is FS_SHELTER_NONE, no surface)
bool fs_deep_valid(float surface, float water_z, float level, bool in_maps)
{
    return surface > -1.0e9 && surface >= water_z + 0.05 && level > 0.65 && in_maps;
}

// Twin of fsweather::deepSnowTriangle: drawn when no corner is hard invalid and at least one is valid (r >= 0)
bool fs_deep_triangle(float r0, float r1, float r2)
{
    return !(fs_deep_hard_invalid(r0) || fs_deep_hard_invalid(r1) || fs_deep_hard_invalid(r2)) && max(max(r0, r1), r2) >= 0.0;
}

// Twin of fsweather::deepSnowSlopeAllow: what the slope may change the surface across a cell of extent (m): the steepest
// of the corners' slopes (b0..b2, dz/dx and dz/dy), valid corners only. A low node may be low for its steepness (a
// canopy's side, a wall's foot): its slope would let a triangle hang from a canopy to the ground as a curtain.
// Each axis's slope counts up to FS_DEEP_HOLD_SLOPE: a bank steeper than that is a jump to the layer, so the corners on
// its top go down to its foot and the layer ends where the bank stands above it, as at a kerb. A valid corner beside a
// steep bank reads the bank in its slope, and the allowance let a triangle span the bank as a sheet of stretched,
// streaky snow (the curtains); the flat cover, which projects its detail from the side there, shows instead.
const float FS_DEEP_HOLD_SLOPE = 1.0; // 45 degrees (fsweather::DEEP_SNOW_HOLD_SLOPE)
float fs_deep_slope_allow(vec3 r, vec2 b0, vec2 b1, vec2 b2, vec2 extent)
{
    vec2 hold = vec2(FS_DEEP_HOLD_SLOPE);
    return max(max(r.x >= 0.0 ? dot(min(abs(b0), hold), extent) : 0.0, r.y >= 0.0 ? dot(min(abs(b1), hold), extent) : 0.0),
               r.z >= 0.0 ? dot(min(abs(b2), hold), extent) : 0.0);
}

// Twin of fsweather::deepSnowLowered: whether a triangle's corner of surface s stands across a jump above its lowest
// corner's surface s_min. Such a triangle is not dropped: those corners go down to the lowest corner, so the layer goes
// on under an overhang or up to a kerb's foot, and its fragments end it per pixel where something stands above it
// (fs_deep_stands)
bool fs_deep_lowered(float s, float s_min, float slope_allow)
{
    return s - s_min > 0.10 + slope_allow;
}

// Whether a step up of step_m is buried by the snow at its foot (below_thickness: the layer's thickness there, m): it
// rises less than 80 % of it, so the snow's top stands clearly over the step's top. The layer then runs on over it (a
// kerb, a low wall's cap, a doorstep) instead of ending at its top and dropping to its foot, which left the deeper snow
// at the foot hanging over the step's edge with an open gap under it. The grid (fsDeepSnowV.glsl) and the edge field's
// end mask (fsDeepSnowNodeF.glsl fs_deep_end_texel) both take it, so the two agree.
bool fs_deep_step_buried(float step_m, float below_thickness)
{
    return step_m < 0.8 * below_thickness;
}

// Twin of fsweather::deepSnowStands: a roof map texel's top h stands above the layer's top: higher by more than the
// flat cover's band above a surface (FS_SNOW_BAND_ABOVE 0.05, widened on a slope as fs_rain_on_top widens it). Where it
// does the flat cover counts the surface as sheltered, so the layer ends there too.
bool fs_deep_stands(float h, float top, float slope, float texel)
{
    return h - top > 0.05 + min(slope * texel * 1.5, 0.15);
}

// Twin of fsweather::deepSnowEffectiveLevel: the flat cover's own depth, level x facing
float fs_deep_effective_level(float level, float facing)
{
    return level * facing;
}

// Twin of fsweather::deepSnowRough: the directions whose 0.06 to 0.30 m probes see a jump, a bit each (1 +x, 2 -x,
// 4 +y, 8 -y). Rough (a tree canopy) from 3 directions or 2 opposite ones; a roof or step corner jumps in 2 neighbours
bool fs_deep_rough(int jumping_mask)
{
    int m = jumping_mask & 15;
    int count = (m & 1) + ((m >> 1) & 1) + ((m >> 2) & 1) + ((m >> 3) & 1);
    return count >= 3 || m == 3 || m == 12;
}

// Twin of fsweather::deepSnowLeeEdge: the height's scale before a lee, from the distance (m) to where the effective
// level falls to 0.65 (the cover no longer whole), level over its gradient: 0 there, 1 from width m (the edge field's
// bank, FS_DEEP_BANK 0.45, or two memory cells where they are wider, so the bank does not show the memory's cells). Continuous, so the
// bank follows the level field, not the grid's rows or the probes' axes. lee_level: the blurred effective level;
// eff_level: the node's own. Capped by the blur's extra lowering of the thickness's band (the thickness applies the band
// to eff_level itself, so only the ratio, at most 1): on a crest of the field, a narrow tongue of whole cover between
// two lees, the gradient is about 0 and the distance says nothing, but the blurred level there is low
float fs_deep_lee_edge(float lee_level, float grad_len, float width, float eff_level)
{
    float cap = min(smoothstep(0.65, 0.9, lee_level) / max(smoothstep(0.65, 0.9, eff_level), 1.0e-4), 1.0);
    return min(smoothstep(0.0, width, (lee_level - 0.65) / max(grad_len, 1.0e-4)), cap);
}

// The deep snow marks, the G-buffer flag of the layer's pixels, one per terrain type the layer is written as
// (fsDeepSnowF.glsl). Each stays inside its own GET_GBUFFER_FLAG window (within 0.1 of 0.34 legacy, of 0.67 PBR) and
// clear of every other mark there: the foliage marks (0.29, 0.62, read within 0.02) and the avatar skin marks (0.39,
// 0.72: fsSkinUtil.glsl reads them within 0.02, the tile classifier fsTiledSoftenClassifyC.glsl within 0.03).
// Legacy 0.425: 0.085 from 0.34, 0.035 from 0.39. PBR 0.585: 0.085 from 0.67, 0.035 from 0.62. Needs the HDR G-buffer's
// 16 bit normal alpha (FSDeepSnow is off without it).
const float FS_DEEP_SNOW_FLAG_LEGACY = 0.425;
const float FS_DEEP_SNOW_FLAG_PBR = 0.585;
float fs_deep_snow_flag(bool pbr)
{
    return pbr ? FS_DEEP_SNOW_FLAG_PBR : FS_DEEP_SNOW_FLAG_LEGACY;
}
bool fs_deep_snow_mark(float gbuffer_flag)
{
    return abs(gbuffer_flag - FS_DEEP_SNOW_FLAG_LEGACY) < 0.01 || abs(gbuffer_flag - FS_DEEP_SNOW_FLAG_PBR) < 0.01;
}

// Weather: the far roof map (FSShelterMap's far map, fsshelter.h; bound by FSShelterMap::bindFarUniforms for the weather
// pass and the deep snow, pointed at another 2D sampler's unit with a range of (0, 0) elsewhere). The near map's
// layout, coarser (about 0.44 m a texel) and much wider (FSWeatherGroundReach, 200 m by default), read beyond the near
// map, so the wet ground, the puddles, their rings, the lying cover and the deep snow go on past the near map's edge
// with roofs still keeping them off, and fade out over the far map's own last FS_FAR_FADE metres. Here because every
// program that takes the ground's weather (the weather pass, soften, the deep snow programs) links this file.
uniform sampler2D fs_shelter_far_map; // as fs_shelter_map (fsShelterF.glsl): r solid depth, g foliage top, b foliage cover
uniform mat4 fs_shelter_far_mat;      // agent space -> the far map's clip space
uniform vec2 fs_shelter_far_range;    // x: z of its top (agent space), y: its depth in metres; (0, 0): no far map
const float FS_FAR_NONE = -1.0e9;      // FS_SHELTER_NONE
const float FS_FAR_FADE = 40.0;        // metres before the far map's edge over which its effects fade out
const float FS_FAR_BAND_BELOW = 0.3;   // FS_RAIN_BAND_BELOW
const float FS_FAR_BAND_BELOW_END = 0.5; // FS_RAIN_BAND_BELOW_END

vec2 fs_far_uv(vec2 xy)
{
    vec4 c = fs_shelter_far_mat * vec4(xy, 0.0, 1.0);
    return c.xy * 0.5 + 0.5;
}

// The far map's texel (m)
float fs_far_texel()
{
    return 2.0 / max(abs(fs_shelter_far_mat[0][0]) * float(textureSize(fs_shelter_far_map, 0).x), 1.0e-6);
}

// 0 inside the far map, 1 beyond it (or with none), fading over its last FS_FAR_FADE metres
float fs_far_beyond(vec2 xy)
{
    if (fs_shelter_far_range.y <= 0.0)
    {
        return 1.0;
    }
    vec2 uv = fs_far_uv(xy);
    float side = 2.0 / abs(fs_shelter_far_mat[0][0]);
    vec2 edge = min(uv, 1.0 - uv) * side; // metres to the nearer edge per axis, negative outside
    return 1.0 - smoothstep(0.0, FS_FAR_FADE, min(edge.x, edge.y));
}

// A far texel's surface height, foliage top (each FS_FAR_NONE for none or outside) and foliage cover (clamped in)
vec3 fs_far_texel_all(ivec2 t)
{
    ivec2 size = textureSize(fs_shelter_far_map, 0);
    ivec2 tc = clamp(t, ivec2(0), size - 1);
    vec3 d = texelFetch(fs_shelter_far_map, tc, 0).rgb;
    bool inside = all(equal(t, tc));
    return vec3((!inside || d.x >= 1.0) ? FS_FAR_NONE : fs_shelter_far_range.x - d.x * fs_shelter_far_range.y,
                (!inside || d.y >= 1.0) ? FS_FAR_NONE : fs_shelter_far_range.x - d.y * fs_shelter_far_range.y,
                d.z);
}

// How much of a surface is the topmost one the far map sees, 0..1, as fs_rain_on_top reads the near map: the band test
// on the four nearest texels, weighted bilinearly, the foliage thinning it. geo_normal: agent space, unit, facing up.
// edge_fill: the lying cover's rule (fsSnowCoverF.glsl fs_snow_on_top): on a mapped top, a texel below the band is the
// ground past the top's edge and counts as in it. thin: thinned by the foliage over it (the rain, the leaves' snow).
float fs_far_on_top(vec3 pos_agent, vec3 geo_normal, float band_above, bool edge_fill, bool thin)
{
    vec2 size = vec2(textureSize(fs_shelter_far_map, 0));
    vec2 st = fs_far_uv(pos_agent.xy) * size - 0.5;
    vec2 base = floor(st);
    vec2 f = st - base;
    ivec2 b = ivec2(base);
    float texel = fs_far_texel();
    float slope = sqrt(max(1.0 - geo_normal.z * geo_normal.z, 0.0)) / max(geo_normal.z, 0.05);
    float above = band_above + min(slope * texel * 1.5, 0.3); // a coarse texel spans more of a slope
    float z = pos_agent.z;
    vec3 hh[4] = vec3[4](fs_far_texel_all(b), fs_far_texel_all(b + ivec2(1, 0)),
                         fs_far_texel_all(b + ivec2(0, 1)), fs_far_texel_all(b + ivec2(1, 1)));
    float e[4];
    float l[4];
    float top_in = 0.0;
    for (int i = 0; i < 4; ++i)
    {
        // the band's lower edge fades out from 0.3 to 0.5 m under the top, as the near map's (fs_rain_band_soft)
        float d = z - hh[i].x;
        e[i] = d <= above ? 1.0 - smoothstep(FS_FAR_BAND_BELOW, FS_FAR_BAND_BELOW_END, -d) : 0.0;
        top_in = max(top_in, e[i]);
        float dl = z - hh[i].y;
        l[i] = dl <= above ? 1.0 - smoothstep(FS_FAR_BAND_BELOW, FS_FAR_BAND_BELOW_END, -dl) : 0.0;
    }
    if (edge_fill)
    {
        for (int i = 0; i < 4; ++i)
        {
            e[i] = z - hh[i].x > above ? max(e[i], top_in) : e[i]; // as far as the top is in the band
        }
    }
    float on_top = mix(mix(e[0], e[1], f.x), mix(e[2], e[3], f.x), f.y);
    float leaves = mix(mix(l[0], l[1], f.x), mix(l[2], l[3], f.x), f.y);
    float through = 1.0 - 0.8 * clamp(mix(mix(hh[0].z, hh[1].z, f.x), mix(hh[2].z, hh[3].z, f.x), f.y), 0.0, 1.0); // FS_FOLIAGE_HOLD
    return max(thin ? on_top * through : on_top, leaves);
}

// What the near map's readers take beyond its edge: the far map's answer, open (1) past the far map or with none, as
// beyond the near map before. The texels are read only where the far map has a say.
float fs_far_on_top_open(vec3 pos_agent, vec3 geo_normal, float band_above, bool edge_fill, bool thin)
{
    float beyond = fs_far_beyond(pos_agent.xy);
    if (beyond >= 1.0)
    {
        return 1.0;
    }
    return mix(fs_far_on_top(pos_agent, geo_normal, band_above, edge_fill, thin), 1.0, beyond);
}

// The far map's surface at xy: the four nearest texels bilinearly, the nearest where they jump by more than 0.3 m (an
// edge stays an edge); FS_FAR_NONE for none, no far map or outside it
float fs_far_surface(vec2 xy)
{
    if (fs_shelter_far_range.y <= 0.0)
    {
        return FS_FAR_NONE;
    }
    vec2 uv = fs_far_uv(xy);
    if (any(lessThan(uv, vec2(0.0))) || any(greaterThanEqual(uv, vec2(1.0))))
    {
        return FS_FAR_NONE;
    }
    vec2 size = vec2(textureSize(fs_shelter_far_map, 0));
    vec2 st = uv * size - 0.5;
    vec2 base = floor(st);
    vec2 f = st - base;
    ivec2 b = ivec2(base);
    float c00 = fs_far_texel_all(b).x;
    float c10 = fs_far_texel_all(b + ivec2(1, 0)).x;
    float c01 = fs_far_texel_all(b + ivec2(0, 1)).x;
    float c11 = fs_far_texel_all(b + ivec2(1, 1)).x;
    float lo = min(min(c00, c10), min(c01, c11));
    float hi = max(max(c00, c10), max(c01, c11));
    if (lo < FS_FAR_NONE * 0.5 || hi - lo > 0.3)
    {
        return fs_far_texel_all(ivec2(floor(uv * size))).x; // the nearest
    }
    return mix(mix(c00, c10, f.x), mix(c01, c11, f.x), f.y);
}

// The deep snow's square of maps: fs_deep_maps (inside the near roof map and the snow memory) and fs_deep_far (inside
// the far roof map: xy min, xy max, agent space; z <= x when there is none). The distance (m) into the maps for the fade
// at their end (fsweather::deepSnowMapFade, 3 m): into the near square as before; with a far map, the farther of that
// and the distance into the far square scaled so its fade runs over the far map's last FS_FAR_FADE metres instead, so
// the layer runs on across the near square's edge without a dip.
uniform vec4 fs_deep_far;
float fs_deep_maps_dist(vec2 xy, vec4 near_maps)
{
    vec2 nd = min(xy - near_maps.xy, near_maps.zw - xy);
    float near_d = min(nd.x, nd.y);
    if (fs_deep_far.z <= fs_deep_far.x)
    {
        return near_d;
    }
    vec2 fd = min(xy - fs_deep_far.xy, fs_deep_far.zw - xy);
    return max(near_d, min(fd.x, fd.y) * (3.0 / FS_FAR_FADE));
}
// Whether the far roof map takes over at xy: inside its square and past the near square's last metre, where the near
// map's edge field (which ends the layer at the map's border, its texels' missing neighbours reading as a drop) and
// its per-pixel tests no longer hold
bool fs_deep_in_far(vec2 xy, vec4 near_maps)
{
    vec2 nd = min(xy - near_maps.xy, near_maps.zw - xy);
    vec2 fd = min(xy - fs_deep_far.xy, fs_deep_far.zw - xy);
    return fs_deep_far.z > fs_deep_far.x && min(nd.x, nd.y) < 1.0 && min(fd.x, fd.y) >= 0.0;
}
