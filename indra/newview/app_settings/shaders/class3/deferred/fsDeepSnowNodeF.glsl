// Weather: deep snow, the edge field and the node pass (fsdeepsnow.cpp), by fs_deep_pass:
// 0, 1: the edge field, one pixel per roof map texel (world-fixed, as the map's texels are). Pass 0 writes the end mask
//    (fs_deep_edge_end: no surface, water, cover not whole, the upper side of a jump), pass 1 the field from it: the
//    signed distance (m) to where the layer must end, + where it may lie, its 0 contour a smooth curve
//    (fs_deep_edge_field). The node pass and the grid's fragments read it bilinearly (fs_deep_edge_at).
// 2: the nodes, one pixel per grid node of an (N+1)^2 RGBA32F target:
//   r: the height of the layer above the surface (m); -1 (hard invalid: its triangles are dropped) where nothing may lie;
//      -2 (low) where only the level is too low (drawn at the lift, the grid's fragments cut the layer's end per pixel);
//      -3 (rough: a canopy, a chair's seat) where the surface is too ragged to hold the layer (its triangles dropped,
//      except across a jump down to a valid node, where the grid lowers it and ends the layer per pixel under it)
//   g: the surface (agent z), the roof map's top surface, bilinear unless its texels jump
//   b, a: the surface's slope, dz/dx and dz/dy, each axis from its side that does not jump
// Each node: its grid coordinate to agent xy on the rings' world-fixed lattices (fs_deep_node_xy); the surface; the level the snow memory holds (the general level
// beyond it, as soften blends it); pressed, the trail map's mean over five taps a cell apart, only the prints made on this
// node's surface level (fs_trail_level), less near the camera where the grid's fragments carve them per pixel
// (fs_deep_carve_weight), raised by the trail map's rim channel; facing from the slope;
// the edge rounding, before a lee from the level field and wherever the layer ends from the edge field (a bank of
// DEEP_SNOW_BANK m, fs_deep_bank, the same at a world point whatever the lattice); the fade at the grid's rim and before
// the maps end.

/*[EXTRA_CODE_HERE]*/

out vec4 frag_color;

uniform vec4 fs_deep_grid;        // xy: the centre (agent space), z: the reach (m), w: N, the cells per side
uniform vec4 fs_deep_maps;        // the square inside the roof map and the snow memory: xy min, xy max (agent space)
uniform int fs_deep_pass;         // 0: the end mask, 1: the edge field, 2: the nodes
uniform sampler2D fs_deep_end;    // pass 1: the end mask (pass 0), r 1 where the layer ends, one texel per roof map texel
uniform sampler2D fs_deep_edge;   // pass 2: the edge field (pass 1), r the distance (m), bilinear

// fsShelterF.glsl (FSShelterMap::bindUniforms)
uniform sampler2D fs_shelter_map;
uniform mat4 fs_shelter_mat;
uniform vec2 fs_shelter_range;
float fs_shelter_texel_height(ivec2 t);
vec2 fs_shelter_uv(vec2 xy);

// FSSnowMemory::bindUniforms (declared in fsDeepSnowUtilF.glsl)
uniform sampler2D fs_snow_mem;
uniform vec4 fs_snow_mem_xform;
float fs_deep_level(vec2 xy);
float fs_foliage_through(vec2 xy);

// FSSnowTrails::bindUniforms
uniform vec4 fs_trail_rect;       // the near level's square (fsDeepSnowUtilF.glsl): w 0 without a map
uniform float fs_trail_ref;       // agent z the b channel is relative to
float fs_trail_level(float surface_z, float sole_z, float extra_below); // fsDeepSnowUtilF.glsl
float fs_deep_carve_weight(vec2 xy); // fsDeepSnowUtilF.glsl
vec4 fs_trail_sample(vec2 xy);       // fsDeepSnowUtilF.glsl: both trail levels blended
vec2 fs_trail_weights(vec2 xy);
float fs_trail_texel_m(int lvl);

// fsDeepSnowUtilF.glsl
vec2 fs_deep_node_xy(vec2 centre, vec2 node);
vec2 fs_deep_rim_uv(vec2 centre, vec2 xy);
vec2 fs_deep_metric_cell(vec2 offset_m);
float fs_deep_height(float level, float pressed, float edge, float rim, float facing);
float fs_deep_fade(vec2 uv, float dist_to_map_edge);
bool fs_deep_jump(float dz, float slope_dz);
bool fs_deep_valid(float surface, float water_z, float level, bool in_maps);
bool fs_deep_covers(float eff_level);
const float FS_DEEP_HARD = -1.0; // r: hard invalid (fsweather::DEEP_SNOW_HARD)
const float FS_DEEP_LOW = -2.0;  // r: low (fsweather::DEEP_SNOW_LOW)
const float FS_DEEP_ROUGH = -3.0; // r: rough (fsweather::DEEP_SNOW_ROUGH)
bool fs_deep_rough(int jumping_mask);
// the far roof map, past the near one (fsDeepSnowUtilF.glsl)
float fs_far_surface(vec2 xy);
float fs_far_texel();
float fs_deep_maps_dist(vec2 xy, vec4 near_maps);
bool fs_deep_in_far(vec2 xy, vec4 near_maps);
float fs_deep_lee_edge(float lee_level, float grad_len, float width, float eff_level);
bool fs_deep_edge_end(float surface, float water_z, float eff_level, bool upper_of_jump);
float fs_deep_bank(float dist);
float fs_deep_effective_level(float level, float facing);
float fs_deep_rough_probe(int probe);
float fs_deep_lee_width(float mem_cell);
float fs_deep_thickness(float level);
bool fs_deep_step_buried(float step_m, float below_thickness);
float fs_deep_water(vec2 xy, out bool in_region);

// The trails' raised rim (main): the height per unit of the trail map's rim channel (where not pressed), in the layer's
// thickness x 0.9 (a rim of up to about a fifth of the thickness beside a trail)
const float FS_DEEP_RIM_HEIGHT = 0.25;

const float FS_DEEP_NONE = -1.0e9;       // FS_SHELTER_NONE
const float FS_DEEP_MISSING = -0.5e9;    // below this: no surface

// Whether the pair a -> b (neighbouring texels) jumps: its step against what the slope on either side of it predicts
// (a0 before a, b1 after b). A steady slope continues on at least one side; a kerb, step or wall does on neither.
bool fs_deep_pair_jumps(float a0, float a, float b, float b1)
{
    if (a < FS_DEEP_MISSING || b < FS_DEEP_MISSING)
    {
        return true;
    }
    float dz = b - a;
    bool have0 = a0 > FS_DEEP_MISSING;
    bool have1 = b1 > FS_DEEP_MISSING;
    if (!have0 && !have1)
    {
        return fs_deep_jump(dz, 0.0);
    }
    bool j0 = !have0 || fs_deep_jump(dz, a - a0);
    bool j1 = !have1 || fs_deep_jump(dz, b1 - b);
    return j0 && j1;
}

// The surface at xy from the roof map: the four nearest texels blended bilinearly, or the nearest one when any
// neighbouring pair of them jumps (edges stay sharp, slopes smooth). FS_DEEP_NONE for none, no map, or outside it.
// Past the near map, the far roof map's (fs_far_surface: coarser, FS_DEEP_NONE without one).
float fs_deep_surface(vec2 xy)
{
    if (fs_shelter_range.y <= 0.0)
    {
        return FS_DEEP_NONE;
    }
    vec2 size = vec2(textureSize(fs_shelter_map, 0));
    vec2 uv = fs_shelter_uv(xy);
    if (any(lessThan(uv, vec2(0.0))) || any(greaterThanEqual(uv, vec2(1.0))))
    {
        return fs_far_surface(xy);
    }
    vec2 st = uv * size - 0.5;
    vec2 base = floor(st);
    vec2 f = st - base;
    ivec2 b = ivec2(base);
    float c00 = fs_shelter_texel_height(b);
    float c10 = fs_shelter_texel_height(b + ivec2(1, 0));
    float c01 = fs_shelter_texel_height(b + ivec2(0, 1));
    float c11 = fs_shelter_texel_height(b + ivec2(1, 1));
    // the texels beyond the 2 x 2 block, for each pair's slope
    bool jumps = fs_deep_pair_jumps(fs_shelter_texel_height(b + ivec2(-1, 0)), c00, c10, fs_shelter_texel_height(b + ivec2(2, 0)))
              || fs_deep_pair_jumps(fs_shelter_texel_height(b + ivec2(-1, 1)), c01, c11, fs_shelter_texel_height(b + ivec2(2, 1)))
              || fs_deep_pair_jumps(fs_shelter_texel_height(b + ivec2(0, -1)), c00, c01, fs_shelter_texel_height(b + ivec2(0, 2)))
              || fs_deep_pair_jumps(fs_shelter_texel_height(b + ivec2(1, -1)), c10, c11, fs_shelter_texel_height(b + ivec2(1, 2)));
    if (jumps)
    {
        return fs_shelter_texel_height(ivec2(floor(uv * size))); // the nearest
    }
    return mix(mix(c00, c10, f.x), mix(c01, c11, f.x), f.y);
}

// One axis of the slope at s0 from the surfaces one step either side: the side with the smaller change, so a kerb
// on one side does not tilt it. 0 with neither side.
float fs_deep_slope(float sm, float s0, float sp, float step_m)
{
    bool have_m = sm > FS_DEEP_MISSING;
    bool have_p = sp > FS_DEEP_MISSING;
    float dm = s0 - sm;
    float dp = sp - s0;
    float d = have_m && have_p ? (abs(dm) < abs(dp) ? dm : dp) : (have_m ? dm : (have_p ? dp : 0.0));
    return d / step_m;
}

// The roof map's texel (m): it looks straight down, +x east, its matrix scales x by 2 / side
float fs_deep_map_texel()
{
    return 2.0 / max(abs(fs_shelter_mat[0][0]) * float(textureSize(fs_shelter_map, 0).x), 1.0e-6);
}

// The facing of a slope (dz/dx, dz/dy): smoothstep(0.55, 0.85) of the normal's z, the flat cover's former band (the
// flat cover now takes a wider ramp, 0.38 to 0.92 on a smoothed normal with a wandering edge, fsSnowCoverF.glsl
// fs_snow_layer; the roof map's slopes are smooth already, and the layer keeps its tuned band)
float fs_deep_facing(vec2 grad)
{
    return smoothstep(0.55, 0.85, normalize(vec3(-grad, 1.0)).z);
}

// The texel's centre in agent space (fs_shelter_uv inverted: the map's matrix only scales and moves x and y)
vec2 fs_deep_texel_xy(ivec2 t)
{
    vec2 clip = (vec2(t) + 0.5) / vec2(textureSize(fs_shelter_map, 0)) * 2.0 - 1.0;
    return (clip - vec2(fs_shelter_mat[3][0], fs_shelter_mat[3][1])) / vec2(fs_shelter_mat[0][0], fs_shelter_mat[1][1]);
}

// One axis of the slope at s0, the side with the larger change (a texel across a crease: mostly the ramp's), from
// the surfaces one and two steps either side. A side whose pair jumps (fs_deep_pair_jumps: a wall beside the foot of
// a slope) is left out, or the foot of every wall on a slope counted as too steep and ended the texel above it along
// the wall; a crease's ramp side goes on past it, so it is kept.
float fs_deep_steep_slope(float smm, float sm, float s0, float sp, float spp, float step_m)
{
    float dm = sm > FS_DEEP_MISSING && !fs_deep_pair_jumps(sp, s0, sm, smm) ? s0 - sm : 0.0;
    float dp = sp > FS_DEEP_MISSING && !fs_deep_pair_jumps(sm, s0, sp, spp) ? sp - s0 : 0.0;
    return (abs(dm) > abs(dp) ? dm : dp) / step_m;
}

// Whether roof map texel t, of top h, is too steep or its level too low for the layer: its facing from the slopes one
// texel either side, the flatter side (fs_deep_slope) for its own end, the steeper (steep) for the texel above it
bool fs_deep_soft_end_texel(ivec2 t, float h, float texel, bool steep)
{
    if (!(h > FS_DEEP_MISSING))
    {
        return false; // no surface: an end of its own, not a reason to end the texel above it early
    }
    float hxm = fs_shelter_texel_height(t - ivec2(1, 0));
    float hxp = fs_shelter_texel_height(t + ivec2(1, 0));
    float hym = fs_shelter_texel_height(t - ivec2(0, 1));
    float hyp = fs_shelter_texel_height(t + ivec2(0, 1));
    vec2 grad = steep ? vec2(fs_deep_steep_slope(fs_shelter_texel_height(t - ivec2(2, 0)), hxm, h, hxp,
                                                 fs_shelter_texel_height(t + ivec2(2, 0)), texel),
                             fs_deep_steep_slope(fs_shelter_texel_height(t - ivec2(0, 2)), hym, h, hyp,
                                                 fs_shelter_texel_height(t + ivec2(0, 2)), texel))
                      : vec2(fs_deep_slope(hxm, h, hxp, texel), fs_deep_slope(hym, h, hyp, texel));
    vec2 xy = fs_deep_texel_xy(t);
    return !fs_deep_covers(fs_deep_effective_level(fs_deep_level(xy) * fs_foliage_through(xy), fs_deep_facing(grad)));
}

// Pass 0: whether roof map texel t ends the layer (fs_deep_edge_end), from its own top, its neighbours' (the slope's
// facing, and the jumps, each pair against the slopes beyond it as fs_deep_surface tests them), the level there and
// the region's water
bool fs_deep_end_texel(ivec2 t)
{
    float h = fs_shelter_texel_height(t);
    vec2 xy = fs_deep_texel_xy(t);
    float texel = fs_deep_map_texel();
    float hxm = fs_shelter_texel_height(t - ivec2(1, 0));
    float hxp = fs_shelter_texel_height(t + ivec2(1, 0));
    float hym = fs_shelter_texel_height(t - ivec2(0, 1));
    float hyp = fs_shelter_texel_height(t + ivec2(0, 1));
    // A step lower than the snow lying below it is buried, not an end (fs_deep_step_buried): the snow runs on over a
    // kerb or a low wall's cap. Ended at its top, the snow on the cap tapered to nothing at its edge while the deeper
    // snow behind it stood higher than the cap and hung over its edge, with an open gap under it.
    float below_t = fs_deep_thickness(fs_deep_level(xy) * fs_foliage_through(xy));
    bool upper = (h > hxp && fs_deep_pair_jumps(hxm, h, hxp, fs_shelter_texel_height(t + ivec2(2, 0))) && !fs_deep_step_buried(h - hxp, below_t))
              || (h > hxm && fs_deep_pair_jumps(hxp, h, hxm, fs_shelter_texel_height(t - ivec2(2, 0))) && !fs_deep_step_buried(h - hxm, below_t))
              || (h > hyp && fs_deep_pair_jumps(hym, h, hyp, fs_shelter_texel_height(t + ivec2(0, 2))) && !fs_deep_step_buried(h - hyp, below_t))
              || (h > hym && fs_deep_pair_jumps(hyp, h, hym, fs_shelter_texel_height(t - ivec2(0, 2))) && !fs_deep_step_buried(h - hym, below_t));
    // above a lower neighbour that is too steep or low, as above a jump. fs_deep_slope takes a crease's flatter side, so
    // the texel across the crease covered and the field's 0 contour sat on the crease: the cap one cell in still stood
    // at its bank's height and the triangles over the crease sagged by lattice. The neighbour is judged by its steeper
    // side (across the crease it is mostly ramp). 5 cm: the flat cover's band above a surface.
    upper = upper || (h - hxm > 0.05 && fs_deep_soft_end_texel(t - ivec2(1, 0), hxm, texel, true))
                  || (h - hxp > 0.05 && fs_deep_soft_end_texel(t + ivec2(1, 0), hxp, texel, true))
                  || (h - hym > 0.05 && fs_deep_soft_end_texel(t - ivec2(0, 1), hym, texel, true))
                  || (h - hyp > 0.05 && fs_deep_soft_end_texel(t + ivec2(0, 1), hyp, texel, true));
    bool in_region;
    float water = fs_deep_water(xy, in_region);
    return fs_deep_edge_end(h, water, fs_deep_soft_end_texel(t, h, texel, false) ? 0.0 : 1.0, upper);
}

// Twin of fsweather's dsErfinvShare: erfinv(1 - 2 share), share in (0, 1), single precision (M. Giles, 2010), from the
// share itself so the tails keep their precision
float fs_deep_erfinv_share(float share)
{
    float w = -log(4.0 * share * (1.0 - share));
    float p;
    if (w < 5.0)
    {
        w -= 2.5;
        p = 2.81022636e-08;
        p = 3.43273939e-07 + p * w;
        p = -3.5233877e-06 + p * w;
        p = -4.39150654e-06 + p * w;
        p = 0.00021858087 + p * w;
        p = -0.00125372503 + p * w;
        p = -0.00417768164 + p * w;
        p = 0.246640727 + p * w;
        p = 1.50140941 + p * w;
    }
    else
    {
        w = sqrt(w) - 3.0;
        p = -0.000200214257;
        p = 0.000100950558 + p * w;
        p = 0.00134934322 + p * w;
        p = -0.00367342844 + p * w;
        p = 0.00573950773 + p * w;
        p = -0.0076224613 + p * w;
        p = 0.00943887047 + p * w;
        p = 1.00167406 + p * w;
        p = 2.83297682 + p * w;
    }
    return p * (1.0 - 2.0 * share);
}

// Twin of fsweather::deepSnowEdgeField, pass 1: the end mask blurred by a Gaussian of one texel (9 x 9 taps), its share
// inverted through the Gaussian's profile: the signed distance (m) to a straight end at any angle, exact out to about
// 3.3 texels, and its 0 contour a smooth curve instead of the texels' staircase
const float FS_DEEP_GAUSS[5] = float[5](1.0, 0.60653066, 0.13533528, 0.011108997, 0.00033546263); // exp(-k^2 / 2)
float fs_deep_edge_field(ivec2 t)
{
    ivec2 size = textureSize(fs_deep_end, 0);
    float share = 0.0;
    float wsum = 0.0;
    for (int j = -4; j <= 4; ++j)
    {
        for (int i = -4; i <= 4; ++i)
        {
            float w = FS_DEEP_GAUSS[abs(i)] * FS_DEEP_GAUSS[abs(j)];
            share += w * texelFetch(fs_deep_end, clamp(t + ivec2(i, j), ivec2(0), size - 1), 0).r;
            wsum += w;
        }
    }
    share = clamp(share / wsum, 1.0e-6, 1.0 - 1.0e-6);
    return 1.41421356 * fs_deep_erfinv_share(share) * fs_deep_map_texel(); // sigma 1 texel
}

// The edge field at agent xy, bilinear (fsDeepSnowF.glsl reads it the same way)
float fs_deep_edge_at(vec2 xy)
{
    return textureLod(fs_deep_edge, fs_shelter_uv(xy), 0.0).r;
}

// How pressed xy is (x) and how much rim of pushed snow lies there (y, where not pressed), from the prints made on the
// surface at height surface (fs_trail_level); 0 without a trail map or outside its square
vec2 fs_deep_trail_at(vec2 xy, float surface)
{
    if (fs_trail_rect.w <= 0.0)
    {
        return vec2(0.0);
    }
    vec4 t = fs_trail_sample(xy); // both levels, near and far (fsDeepSnowUtilF.glsl); 0 off the map
    return vec2(t.r, t.g * (1.0 - t.r)) * fs_trail_level(surface, t.b + fs_trail_ref, 0.0);
}

// How pressed the cell around xy is on average: a box over the cell, its taps at most two texels apart (a bilinear tap
// spans two). Walking moves the grid's centre a fine cell at a time, and where a ring starts its nodes move a whole
// coarse cell at once (fs_deep_node_xy); a print's 3 cm wall sampled at points alone would crawl as they move.
vec2 fs_deep_trail(vec2 xy, vec2 cell, float surface)
{
    if (fs_trail_rect.w <= 0.0)
    {
        return vec2(0.0);
    }
    // the texel of the level that counts more here; the far level's box is kept to 3 x 3 taps (its coarse cells)
    vec2 w = fs_trail_weights(xy);
    bool far_level = w.y > w.x;
    if (w.x + w.y <= 0.0)
    {
        return vec2(0.0);
    }
    float texel = fs_trail_texel_m(far_level ? 1 : 0);
    ivec2 k = clamp(ivec2(ceil(cell / (2.0 * texel))), ivec2(1), ivec2(far_level ? 3 : 6));
    vec2 sum = vec2(0.0);
    for (int j = 0; j < k.y; ++j)
    {
        for (int i = 0; i < k.x; ++i)
        {
            sum += fs_deep_trail_at(xy + ((vec2(i, j) + 0.5) / vec2(k) - 0.5) * cell, surface);
        }
    }
    return sum / float(k.x * k.y);
}

// The ground over a coarse cell (out: its height at xy and its slope): the plane fitted to a 3 x 3 block of samples
// spread over the cell (0.4 of a cell from xy each way), instead of the one point under the node. Past a few roof map
// texels a cell spans metres while the point reads one 15 cm spot: on bumpy ground each node landed on a random high
// or low spot and the layer looked choppy far out, changing as the rings moved. The block is square, as wide as the
// cell's longer side, so long narrow cells read the same ground as their neighbours. Where any sample is missing or stands
// off the plane by more than 0.10 m plus a tenth of the cell (a wall's foot, a big step within the cell) the point's own
// height and slope stay, so such edges stay sharp. Eased in from 2 to 4 texels of cell, so nothing steps where a ring starts.
void fs_deep_cell_ground(vec2 xy, vec2 cell, float texel, float s0, vec2 grad, out float s_out, out vec2 g_out)
{
    s_out = s0;
    g_out = grad;
    float w = smoothstep(2.0 * texel, 4.0 * texel, max(cell.x, cell.y));
    if (w <= 0.0)
    {
        return;
    }
    // the same footprint both ways, by the cell's longer side: where the rings make a cell long one way and narrow the
    // other (far out along one axis, near the centre along the other), a footprint as narrow as the cell let each
    // strip of cells read its own spots of the ground, so neighbouring strips differed and the layer showed long
    // streaks with a comb of ends along its edge. With the longer side both ways neighbouring strips share most taps.
    vec2 h = vec2(0.4 * max(max(cell.x, cell.y), texel));
    float s[9];
    float sum = 0.0;
    vec2 sxy = vec2(0.0);
    for (int k = 0; k < 9; ++k)
    {
        vec2 o = vec2(float(k % 3 - 1), float(k / 3 - 1));
        s[k] = k == 4 ? s0 : fs_deep_surface(xy + o * h);
        if (s[k] < FS_DEEP_MISSING)
        {
            return;
        }
        sum += s[k];
        sxy += o * s[k];
    }
    float mean = sum / 9.0;
    // more than a kerb's 0.10 m off the plane, growing with the cell: a coarse cell cannot draw a step anyway, and bumpy
    // ground under one always had a sample past 0.10, which left the point's own height on just the cells that needed this
    float tolerance = 0.10 + 0.10 * max(cell.x, cell.y);
    vec2 g = sxy / (6.0 * h); // least squares over the block: the sum of the offsets' squares is 6 per axis
    for (int k = 0; k < 9; ++k)
    {
        vec2 o = vec2(float(k % 3 - 1), float(k / 3 - 1)) * h;
        if (abs(s[k] - (mean + dot(g, o))) > tolerance)
        {
            return;
        }
    }
    s_out = mix(s0, mean, w);
    g_out = mix(grad, g, w);
}

// How far below the lift (m, <= 0) a low node is drawn, so the straight line from a raised neighbour comes down to the
// lift where the fragments end the layer (the edge field's 0, or the level's 0.65 isoline) instead of somewhere inside
// the cell. At the lift, a coarse cell spanning the end left the cut edge hanging up to the full thickness over the
// ground, a gap under it. From the node's signed distance s (m, < 0) to that end and the height e_in a node one cell
// further in would have (at distance s + one cell's diagonal), the line through both crosses the lift at s = 0. The
// neighbour's height is taken high (no pressing, no lee's cap), so the layer meets the ground at the end or a little
// before it, hidden under the ground there, never over it. Below the lift is under the surface, where the ground hides it.
const float FS_DEEP_UNDER_MAX = 0.4; // keeps r inside the low marker's band (-2.4 .. -2: hard is above -1.5, rough below -2.5)
float fs_deep_low_under(vec2 xy, vec2 cell, float field, float eff_level, float facing, float map_dist)
{
    // the level's distance to its 0.65 isoline, over its gradient (as the lee's edge takes it, here from four taps)
    float mem_cell = fs_snow_mem_xform.z / float(textureSize(fs_snow_mem, 0).x);
    float tap = 2.0 * mem_cell;
    vec2 g = vec2(fs_deep_level(xy + vec2(tap, 0.0)) * fs_foliage_through(xy + vec2(tap, 0.0))
                      - fs_deep_level(xy - vec2(tap, 0.0)) * fs_foliage_through(xy - vec2(tap, 0.0)),
                  fs_deep_level(xy + vec2(0.0, tap)) * fs_foliage_through(xy + vec2(0.0, tap))
                      - fs_deep_level(xy - vec2(0.0, tap)) * fs_foliage_through(xy - vec2(0.0, tap))) * (facing / (2.0 * tap));
    float g_len = length(g);
    float s_lee = (eff_level - 0.65) / max(g_len, 1.0e-4);
    bool lee = s_lee < field;
    float width = fs_deep_lee_width(lee ? mem_cell : 0.0); // with no cell: the edge field's bank, FS_DEEP_BANK
    float fade = fs_deep_fade(fs_deep_rim_uv(fs_deep_grid.xy, xy), map_dist);
    // the raised neighbour one cell's side away (a straight end along the rows: exact) or one cell's diagonal (an end
    // at an angle), whichever needs the node deeper
    float under = 0.0;
    bool any_in = false;
    for (int k = 0; k < 2; ++k)
    {
        float span = k == 0 ? max(cell.x, cell.y) : length(cell);
        float s = max(min(s_lee, field), -span);
        float s_in = s + span;
        if (s_in > 1.0e-3)
        {
            float e_in = fs_deep_thickness(clamp(eff_level + g_len * span, 0.0, 1.0)) * smoothstep(0.0, width, s_in) * fade;
            under = min(under, s * e_in / s_in);
            any_in = true;
        }
    }
    // no raised node within a cell: only a triangle that is cut away anyway reaches here
    return any_in ? max(under, -FS_DEEP_UNDER_MAX) : -FS_DEEP_UNDER_MAX;
}

void main()
{
    if (fs_deep_pass == 0)
    {
        frag_color = vec4(fs_deep_end_texel(ivec2(gl_FragCoord.xy)) ? 1.0 : 0.0, 0.0, 0.0, 1.0);
        return;
    }
    if (fs_deep_pass == 1)
    {
        frag_color = vec4(fs_deep_edge_field(ivec2(gl_FragCoord.xy)), 0.0, 0.0, 1.0);
        return;
    }

    vec2 node = floor(gl_FragCoord.xy);    // 0..N
    vec2 xy = fs_deep_node_xy(fs_deep_grid.xy, node);
    // a cell's size here per axis, metres: by where the node lies (fs_deep_metric_cell), at least its own spacing, so
    // the trail box does not step as a ring boundary passes it
    vec2 cell = fs_deep_metric_cell(xy - fs_deep_grid.xy);

    float s0 = fs_deep_surface(xy);

    float level = fs_deep_level(xy) * fs_foliage_through(xy); // foliage thins it, as the flat cover (fs_rain_on_top)
    vec2 muv = (xy - fs_snow_mem_xform.xy) / fs_snow_mem_xform.z;

    bool in_region;
    float water = fs_deep_water(xy, in_region);
    vec2 edge_d = min(xy - fs_deep_maps.xy, fs_deep_maps.zw - xy); // metres inside the maps' square, per axis
    float near_dist = min(edge_d.x, edge_d.y);
    // past the near maps, inside the far roof map's square: its surface and the general level (no memory, edge field
    // or trails there)
    bool in_far = fs_deep_in_far(xy, fs_deep_maps);
    float map_dist = fs_deep_maps_dist(xy, fs_deep_maps); // for the fade before the maps end, the far one's past the near
    bool in_maps = in_region && ((near_dist >= 0.0 && fs_snow_mem_xform.w > 0.0
                                  && all(greaterThanEqual(muv, vec2(0.0))) && all(lessThanEqual(muv, vec2(1.0)))) || in_far);
    if (!fs_deep_valid(s0, water, 1.0, in_maps)) // nothing may lie here: hard invalid
    {
        frag_color = vec4(FS_DEEP_HARD, max(s0, FS_DEEP_NONE), 0.0, 0.0);
        return;
    }

    // the slope, one roof map texel either side (the far map's past the near one)
    float texel = in_far ? fs_far_texel() : fs_deep_map_texel();
    vec2 grad = vec2(fs_deep_slope(fs_deep_surface(xy - vec2(texel, 0.0)), s0, fs_deep_surface(xy + vec2(texel, 0.0)), texel),
                     fs_deep_slope(fs_deep_surface(xy - vec2(0.0, texel)), s0, fs_deep_surface(xy + vec2(0.0, texel)), texel));
    // the ground over the cell, for the node's height, slope and facing (the rough test below keeps the point's own)
    float s_cell;
    vec2 grad_cell;
    fs_deep_cell_ground(xy, cell, texel, s0, grad, s_cell, grad_cell);

    // pressed (x) and the rim (y): the mean of five taps, a cell apart, so coarse outer cells do not spike on a print;
    // each tap a box over its cell, only the prints made on this node's surface level (fs_trail_level)
    // Out to the trails' range, with carving on, the grid's fragments carve the prints and raise their rims per pixel
    // (fsDeepSnowF.glsl): the nodes leave both out there, fading back in where the carving fades out. Where the carving
    // takes all of it the five boxes (up to 180 trail taps a node) would be multiplied by 0, so they are not read.
    float carve_w = fs_deep_carve_weight(xy);
    vec2 trail = vec2(0.0);
    if (carve_w < 1.0)
    {
        trail = (fs_deep_trail(xy, cell, s0) + fs_deep_trail(xy + vec2(cell.x, 0.0), cell, s0)
                 + fs_deep_trail(xy - vec2(cell.x, 0.0), cell, s0) + fs_deep_trail(xy + vec2(0.0, cell.y), cell, s0)
                 + fs_deep_trail(xy - vec2(0.0, cell.y), cell, s0)) * 0.2;
    }
    float pressed = trail.x * (1.0 - carve_w);
    // The rim of snow a trail pushed aside (the trail map's rim channel, written by each print's own shape) raises the
    // layer by taking pressed below 0 (fs_deep_height: 1 - 0.9 pressed). Only on the fine cells near the camera, where
    // the grid can show a ridge a few centimetres wide; it fades out by the cell size, so the coarse rings do not step.
    float rim_fine = fs_trail_rect.w > 0.0 ? 1.0 - smoothstep(0.12, 0.24, max(cell.x, cell.y)) : 0.0;
    pressed -= FS_DEEP_RIM_HEIGHT * trail.y * rim_fine * (1.0 - carve_w);

    // facing, the same band as the flat cover. The layer goes by the flat cover's own depth, level x facing: valid and
    // whole only where the flat cover is full, so no white sheet on slopes the flat cover leaves patchy or bare
    float facing = fs_deep_facing(grad_cell);
    float eff_level = fs_deep_effective_level(level, facing);
    // the edge field: where the layer must end (a jump's upper side, water, no surface, a slope or lee the cover is not
    // whole on), world-fixed and smooth
    float field = in_far ? 10.0 : fs_deep_edge_at(xy); // the field is the near map's: past it, nothing ends the layer
    if (!fs_deep_covers(eff_level) || field <= 0.0) // low: the grid's fragments cut the layer's end per pixel
    {
        frag_color = vec4(FS_DEEP_LOW + fs_deep_low_under(xy, cell, field, eff_level, facing, map_dist), s_cell, grad_cell);
        return;
    }

    // edge before a lee: from the distance to where the effective level falls to 0.65, over the level and its
    // gradient from a 3 x 3 block of taps two memory cells apart (a binomial blur and a Sobel gradient: the memory's
    // sheltered cells make a staircase along a lee at an angle to its cells, and the bilinear isolines kink at every
    // cell), so the bank follows the level field smoothly at any angle. Where the cover stops being whole the
    // thickness is about 0 already, so the blur cannot raise a cliff at the last valid node.
    // shortcut: the level's times this node's facing, not the facing's own change; the edge field's bank covers a
    // slope's end. Upgrade if the layer shows a step where a slope's facing band meets a lee.
    float mem_cell = fs_snow_mem_xform.z / float(textureSize(fs_snow_mem, 0).x);
    float tap = 2.0 * mem_cell;
    float lv[9];
    for (int k = 0; k < 9; ++k)
    {
        vec2 at = xy + vec2(float(k % 3 - 1), float(k / 3 - 1)) * tap;
        lv[k] = fs_deep_level(at) * fs_foliage_through(at);
    }
    float lee_level = (lv[0] + lv[2] + lv[6] + lv[8] + 2.0 * (lv[1] + lv[3] + lv[5] + lv[7]) + 4.0 * lv[4]) / 16.0 * facing;
    vec2 lee_d = vec2(lv[2] + 2.0 * lv[5] + lv[8] - lv[0] - 2.0 * lv[3] - lv[6],
                      lv[6] + 2.0 * lv[7] + lv[8] - lv[0] - 2.0 * lv[1] - lv[2]) / (8.0 * tap);
    float edge = min(fs_deep_lee_edge(lee_level, length(lee_d) * facing, fs_deep_lee_width(mem_cell), eff_level),
                     fs_deep_bank(field));

    // rough: the axis directions in which the surface jumps within 0.06 to 0.30 m (fixed, not scaled with the cell,
    // which would call a block top of a metre or two rough far out), a bit each (a missing surface is an edge, not
    // roughness)
    int jumping = 0;
    for (int i = 0; i < 4; ++i)
    {
        vec2 dir = i == 0 ? vec2(1.0, 0.0) : (i == 1 ? vec2(-1.0, 0.0) : (i == 2 ? vec2(0.0, 1.0) : vec2(0.0, -1.0)));
        bool jumps_near = false;
        for (int k = 0; k < 3; ++k)
        {
            float rd = fs_deep_rough_probe(k);
            float sr = fs_deep_surface(xy + dir * rd);
            jumps_near = jumps_near || (sr > FS_DEEP_MISSING && fs_deep_jump(sr - s0, dot(grad, dir) * rd));
        }
        jumping |= jumps_near ? (1 << i) : 0;
    }
    // a tree canopy or other ragged top: no layer, so no opaque slab over the leaves (a corner is not ragged: it ramps)
    if (fs_deep_rough(jumping))
    {
        frag_color = vec4(FS_DEEP_ROUGH, s0, 0.0, 0.0);
        return;
    }

    float fade = fs_deep_fade(fs_deep_rim_uv(fs_deep_grid.xy, xy), map_dist); // the rim, and the last 3 m before the maps end
    // facing is inside eff_level already: 1 here, or the slope would thin the layer twice
    float height = fs_deep_height(eff_level, pressed, edge, fade, 1.0);
    frag_color = vec4(height, s_cell, grad_cell);
}
