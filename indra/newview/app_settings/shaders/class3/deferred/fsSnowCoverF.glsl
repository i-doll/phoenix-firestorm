// Weather: lying snow, the cover itself (fs_snow_layer) and the surface it lies on (fs_snow_surface). The weather pass
// (fsSnowPassF.glsl, fssnowpass.cpp) works the cover out once per pixel before the lighting, with the rain, into the
// compact layer (fsWeatherLayerF.glsl) the sun pass and every local light pass apply to their G-buffer reads, so a lamp
// shining on snow lights the same covered material the sun does. pipeline_bindshaders.cpp fs_bind_rain_ground binds the
// maps for the pass; the sun pass still takes fs_snow_surface for the lightning flash's roof test.

/*[EXTRA_CODE_HERE]*/

uniform mat4 fs_rain_inv_view;  // eye space to agent space
uniform vec2 fs_rain_offset;    // the agent region's global origin modulo FS_RAIN_PERIOD (768 m)
vec4 getPositionWithDepth(vec2 pos_screen, float depth); // deferredUtil.glsl
vec3 srgb_to_linear(vec3 cs);
vec3 linear_to_srgb(vec3 cl);

float fs_ground_pattern(vec2 g); // fsRainNoiseF.glsl, shared with the rain's puddles
float fs_weather_breakup(vec2 g, float z, float fine); // fsRainNoiseF.glsl: the meandering offset for the facing
vec3 fs_ground_gnoise_d(vec2 p, float period, float salt); // fsRainNoiseF.glsl: gradient noise and its derivative
float fs_ground_gnoise(vec2 p, float period, float salt); // fsRainNoiseF.glsl: gradient noise, about -0.7..0.7

// <FS:Trish> Weather: lying snow. The same runtime branch as the rain: with fs_snow_on at 0 (fsSnowPassF.glsl) nothing
// is read (pipeline_bindshaders.cpp fs_bind_rain_ground binds these, the snow memory (FSSnowMemory) and the roof map).
uniform float fs_snow_cheap;      // 1 in reflection probe captures: the cover's mean, no detail, trails or deep taps
uniform sampler2D fs_snow_mem;    // r: depth 0..1 (filtered); g, the surface height, is not read here
uniform vec4 fs_snow_mem_xform;   // xy: the memory's corner (agent space), z: its side (m), w: 1 when valid
uniform float fs_snow_general;    // the general level, beyond the memory
// The water height of the region holding agent space xy, from the regions around the camera, nearest first, each
// with its own water height (pipeline_bindshaders.cpp fs_bind_region_waters, the list the caustics take); a point in none of
// them uses the agent region's (fsDeepSnowUtilF.glsl)
float fs_deep_water(vec2 xy, out bool in_region);
// Weather: deep snow (FSDeepSnow::bindUniforms, fsDeepSnowUtilF.glsl). The layer's pixels carry the deep snow mark;
// fs_deep_rect.w is 0 unless the layer was drawn into this G-buffer (never in probe captures).
uniform vec4 fs_deep_rect;        // xy: the grid's centre (agent space), z: its reach (m), w: 1 when drawn
uniform vec4 fs_deep_maps;        // the square inside the roof map and the snow memory: xy min, xy max (agent space)
vec2 fs_deep_rim_uv(vec2 centre, vec2 xy);
float fs_deep_fade(vec2 uv, float dist_to_map_edge);
bool fs_deep_snow_mark(float gbuffer_flag);
uniform sampler2D fs_snow_color;  // rgb: colour (sRGB), a: perceptual roughness (fs_snow_color_rough.png)
uniform sampler2D fs_snow_normal; // rgb: tangent space normal (OpenGL, +y up), a: height (fs_snow_normal_height.png)
// The footprints (FSSnowTrails::bindUniforms), read through fsDeepSnowUtilF.glsl's two levels (near and far): r how
// pressed 0..1, g the rim of snow pushed aside 0..1, b the height of the surface the print was made on less
// fs_trail_ref. fs_trail_rect.w: the near level's radius, 0 without a map (probe captures, trails off, no unit left);
// fs_trail_far.w: the far level's, 0 without it.
uniform vec4 fs_trail_rect;
uniform vec4 fs_trail_far;
uniform float fs_trail_ref;
float fs_trail_level(float surface_z, float sole_z, float extra_below); // fsDeepSnowUtilF.glsl
vec4 fs_trail_sample(vec2 xy);                                          // fsDeepSnowUtilF.glsl
void fs_trail_smooth(vec2 xy, out vec2 rg, out vec4 grad, out vec2 mean_rg); // fsDeepSnowUtilF.glsl, grad per metre
float fs_snow_mem_smooth(sampler2D mem, vec2 uv); // fsDeepSnowUtilF.glsl
uniform float fs_trail_debug; // FSWeatherTrailDebug: above 0, the map's value tints the snow red
// fssnowpass.cpp: toward the sun, or the moon while the sun is down (agent space, unit); zero where not bound
uniform vec3 fs_snow_light_dir;
bool isFarDepth(float d); // deferredUtil.glsl
// fsShelterF.glsl, read by fs_snow_on_top and fs_snow_edge_keep
uniform sampler2D fs_shelter_map;
uniform mat4 fs_shelter_mat;
uniform vec2 fs_shelter_range;
vec2 fs_shelter_uv(vec2 xy);
float fs_rain_beyond(vec3 pos_agent);
vec3 fs_shelter_texel_all(ivec2 t);
float fs_shelter_texel_height(ivec2 t);
float fs_rain_band_soft(float h, float z, float above);
vec2 fs_shelter_warp(vec2 xy, float texel);
float fs_foliage_through(vec2 xy);
float fs_surface_height(vec2 xy); // fsShelterF.glsl: -1e9 for no surface (or no map)
float fs_far_on_top_open(vec3 pos_agent, vec3 geo_normal, float band_above, bool edge_fill, bool thin); // fsDeepSnowUtilF.glsl
float fs_deep_maps_dist(vec2 xy, vec4 near_maps); // fsDeepSnowUtilF.glsl
#ifdef FS_AVATAR_OCCLUSION
float fsAvatarCapsuleInside(vec3 pos); // fsAvatarOcclusionF.glsl, eye space
#endif

// The surface's eye space tangents per pixel and the detail textures' coordinate gradients, taken by fs_snow_derivs
// from the neighbouring pixels' depth (not screen derivatives): fs_snow_surface and fs_snow_layer run in per-pixel
// branches, and the hex fetches take these gradients explicitly
vec3 fs_snow_dpdx = vec3(0.0);
vec3 fs_snow_dpdy = vec3(0.0);
vec2 fs_snow_dx = vec2(0.0);
vec2 fs_snow_dy = vec2(0.0);
// the same tangents in agent space (metres per pixel), for the side projections' gradients and the pixel's footprint
vec3 fs_snow_dPx = vec3(0.0);
vec3 fs_snow_dPy = vec3(0.0);
// The colour map scaled so its brightest (p99) is 0.83 linear, like real snow: at full value a quarter of the
// close ground clipped to white and its detail flattened (fs_snow_textures.txt)
const float FS_SNOW_ALBEDO = 0.972;
// The cheap cover's (fs_snow_cheap) material: the mean linear colour of fs_snow_color_rough.png x FS_SNOW_ALBEDO and
// the mean of its alpha (perceptual roughness), over all 512 x 512 texels
const vec3 FS_SNOW_CHEAP_COLOR = vec3(0.7844, 0.7944, 0.8044);
const float FS_SNOW_CHEAP_ROUGH = 0.7146;
// Weather: lying sand, the same cover in a sandstorm's material (fs_snow_sand: 0 snow, 1 sand, set per frame by
// FSSnowPass from FSWeather::sand, so switching needs no shader reload). Sand's colour (linear) keeps the snow
// texture's light and dark grain by its brightness over the mean's; rough, the detail's relief flatter.
uniform float fs_snow_sand;
const vec3 FS_SAND_BASE = vec3(0.50, 0.38, 0.22);
const float FS_SAND_ROUGH = 0.95;
const float FS_SAND_RELIEF = 0.4;
vec3 fs_sand_color(vec3 snow_base)
{
    float grain = dot(snow_base, vec3(0.2126, 0.7152, 0.0722)) / 0.7934; // over the cheap colour's brightness
    return FS_SAND_BASE * clamp(grain, 0.6, 1.3);
}
const float FS_SNOW_TILE = 1.5; // metres per detail tile: 512 tiles in FS_RAIN_PERIOD (768 m)
const float FS_SNOW_PATCH_SLOPE = 0.5; // the patch field's typical change per metre, twice its mean (0.7 x the ground pattern)
// The detail is hex tiled (fsHexTileF.glsl) so the 1.5 m tile never reads as a grid: cells turned and shifted at
// random, three blended per pixel, steered by the detail's height; cell centres about 0.87 m apart. It must repeat
// every FS_RAIN_PERIOD like everything fs_rain_offset places, or it would pop where the offset wraps (a region
// crossing in three). The lattice coordinate st per tile: x 1.75 (896 per 768 m), y sqrt 3 (887 per 768 m). A
// 768 m step moves the skewed cell ids by (896, 0) along x (x stretched about 1% from the regular sqrt 3 so this
// is whole) and by (-512, 1024) along y; the ids are wrapped by those before hashing, and both steps move the
// cell centres by 512 whole tiles, so cells and texels repeat exactly (twin: fsweather::snowHexId).
const float FS_SNOW_HEX_STRENGTH = 1.0;
const vec2 FS_SNOW_HEX_SCALE = vec2(1.75, 1.7320508);
const vec2 FS_SNOW_HEX_PERIOD = vec2(896.0, 1024.0);
// the cells once for the normal and the colour map (the same coordinate), then a fetch of each
void fsHexCells(vec2 uv, float strength, float rotate, vec2 st_scale, vec2 period,
                out vec2 uv0, out vec2 uv1, out vec2 uv2, out mat2 rot0, out mat2 rot1, out mat2 rot2, out vec3 bary);
void fsHexFetchCells(sampler2D tex, vec2 ddx, vec2 ddy, vec2 uv0, vec2 uv1, vec2 uv2, mat2 rot0, mat2 rot1, mat2 rot2,
                     out vec4 c0, out vec4 c1, out vec4 c2);
vec3 fsHexWeights(vec3 bary, vec3 steer);
const float FS_SNOW_BAND_BELOW = 0.3;  // FS_RAIN_BAND_BELOW (fsShelterF.glsl); fs_rain_band_soft fades it out by 0.5 m
const float FS_SNOW_BAND_ABOVE = 0.05; // narrower than the rain's 0.15 m: a seated avatar's lap stays above it
const float FS_SNOW_BAND_FOLIAGE = 0.4; // alpha masked: the roof map holds one sample per 15.6 cm texel of a ragged canopy

// Print relief strengths (tune in-world). A print reads by its shape: the groove's walls and the raised rim of snow it
// pushed aside turn the normal, so the sun lights the side facing it and leaves the other in shade. The colour changes
// only a little, or the grooves read as dark stains.
const float FS_TRAIL_RIM_HEIGHT = 0.6;  // the rim's height per unit of the trail map's rim channel, times the print's depth
const float FS_TRAIL_RIM_BRIGHT = 0.06; // the rim's brightening, at its peak (fresh loose snow)
const vec3 FS_TRAIL_PACKED = vec3(0.94, 0.96, 0.99); // compacted snow's tint, fully pressed: a touch greyer and bluer
const float FS_TRAIL_CAVITY = 0.06;    // a print's floor shaded by its walls (less sky reaches it), at 0.15 m deep
const float FS_TRAIL_SMOOTH = 0.25;     // compacted snow: roughness lowered by this, the detail's slope by twice it
const float FS_TRAIL_AO = 0.10;         // a groove's occlusion: how far a point lies under the surface around it
const float FS_TRAIL_SUN_SHADOW = 0.22; // the shadow a print's wall and rim cast on its floor, toward the light
// The sun shadow's taps from the point toward the light (m): the wall and the rim beyond it
const float FS_TRAIL_SHADOW_TAPS[4] = float[4](0.02, 0.045, 0.075, 0.11);
// Snow thinning toward a drop (a cliff's or a wall's top edge, fs_snow_edge_keep): the roof map's surface looked up in
// six directions about FS_SNOW_EDGE_REACH m away (wobbled by the world-fixed breakup), a direction counting as a
// drop where it lies FS_SNOW_EDGE_DROP m and more below
const float FS_SNOW_EDGE_REACH = 0.45;
const vec2 FS_SNOW_EDGE_DROP = vec2(0.3, 0.6);
// Steep faces: the top-down detail stretches there, so the side projections take over (fs_snow_tri_weights), and the
// cover gathers in the detail's dips (ledges, rough spots) instead of lying as a sheet
const float FS_SNOW_TRI_START = 0.2;   // an axis's share of the normal below this projects nothing along it
const float FS_SNOW_TRI_CUT = 0.02;    // a projection weighing less than this is dropped (so near-flat ground fetches as before)

// The snow's surface look, all from the two snow maps and procedural shapes, nothing temporal: filtered by each pixel's
// footprint so it is still at every distance without noise. Ideas from i-doll's weather work
// (https://github.com/i-doll/phoenix-firestorm, feat/weather), done our own way.
// Every extra tiling repeats every FS_RAIN_PERIOD (768 m) like the rest, so nothing pops where fs_rain_offset wraps: the
// turns are whole number matrices over 5 ((4, -3; 3, 4) and (3, 4; -4, 3), about 37 and 53 degrees) and the tile sizes
// make 768 m x 4/5 and x 3/5 whole numbers of tiles.
// Mip level: the hex and side fetches take the footprint's own gradients (fs_snow_derivs); where that mip has averaged
// the detail's bumps away, its normal comes back shorter, and that lost length becomes roughness (FS_SNOW_TOKSVIG), so
// far snow keeps its sheen instead of sparkling or turning glossy.
const float FS_SNOW_TOKSVIG = 0.5;
// Fine grain up close: the normal map again at a quarter of the size, turned against the main tiling, on top-down
// snow within FS_SNOW_GRAIN_FAR m of the camera; its strength follows the main detail's height so no repeat shows
const float FS_SNOW_GRAIN_TILE = 0.384;    // 2000 tiles per 768 m (1600 and 1200 along the turned axes)
const float FS_SNOW_GRAIN_NEAR = 6.0;      // metres: full strength inside this
const float FS_SNOW_GRAIN_FAR = 9.0;       // metres: gone past this
const float FS_SNOW_GRAIN_STRENGTH = 0.45; // its slope added to the detail's
// Pillows: soft rolling undulations, two octaves of gradient noise (cells about 1.4 m and 0.7 m apart), bending the
// normal only (the surface stays where it is). Heights in metres per unit of noise; faded in with the cover's depth,
// out where it is pressed and where a pixel grows past about 0.3 m.
const float FS_SNOW_PILLOW_AMP1 = 0.10;
const float FS_SNOW_PILLOW_AMP2 = 0.03;
// Disturbed snow (prints, rims, trails): a rougher, broken look made from the normal map at FS_SNOW_ROUGH_TILE, turned
// the other way, its slope raised (chunky clumps), blended in where the trail map says snow was pushed; on a print's
// walls taken from the side as well, along the print's own wall
const float FS_SNOW_ROUGH_TILE = 3.84;     // 200 tiles per 768 m (160 and 120 along the turned axes)
const float FS_SNOW_ROUGH_GAIN = 1.6;      // the clumps' slope, times the map's
const float FS_SNOW_ROUGH_MIX = 0.8;       // how much of the fine detail the clumps replace, fully disturbed
const float FS_SNOW_WALL_TILE = 0.375;     // the walls' side fetch, metres per tile (along the wall and up it)
const float FS_SNOW_DISTURBED_ROUGH = 0.1; // roughness added where fully disturbed
// Light through snow: hollows, pressed snow and print walls get less light and what reaches them has passed through
// snow, which keeps blue longest. So they darken by a per-channel power of the shade (red most, blue least) instead of
// going grey. Shade shares (summed, at most FS_SNOW_SHADE_MAX):
const vec3 FS_SNOW_THROUGH_EXP = vec3(1.45, 1.0, 0.62);
const float FS_SNOW_WALL_SHADE = 0.05;   // a print's wall, at its middle
const float FS_SNOW_DIP_SHADE = 0.04;    // the detail's dips
const float FS_SNOW_HOLLOW_SHADE = 0.06; // a pillow's hollow, at its deepest
const float FS_SNOW_CLUMP_SHADE = 0.06;  // between the clumps of disturbed snow
const float FS_SNOW_SHADE_MAX = 0.4;
// Low light: at a sun (or moon) under about 20 degrees the detail's slope is flattened toward FS_SNOW_LOW_SUN_FLAT, so
// grazing light does not blow the grain up into harsh relief; prints and pillows keep their shape
uniform float fs_snow_light_z; // fssnowpass.cpp: the sun's height (agent z of its direction), the moon's while it is down
const float FS_SNOW_LOW_SUN_FLAT = 0.55;
// Drifts: fresh snow is a little brighter and rougher, older settled snow a little greyer with a softer sheen. A broad,
// world-fixed field of gradient noise (no texture, no per-pixel randomness), so it shows from afar where the detail has
// faded to its mean, and it is still frame to frame. At most about 3.5 % brighter or darker and 0.05 rougher or smoother.
// Its lattice is turned by (1, 2; -2, 1) with 60 nodes per 768 m, so it repeats where fs_rain_offset wraps. Zero mean,
// so the reflection probes' cheap cover (FS_SNOW_CHEAP_COLOR) still matches on average.
const float FS_SNOW_TONE_BRIGHT = 0.05;
const float FS_SNOW_TONE_ROUGH = 0.07;
float fs_snow_drift_tone(vec2 w)
{
    vec2 q = w / 12.8;
    return fs_ground_gnoise(vec2(q.x + 2.0 * q.y, q.y - 2.0 * q.x), 60.0, 197.0);
}

// Twins of fsweather::snowThickness and fsweather::printDepth (fsweathermath.cpp); keep both in step
float fs_snow_thickness(float level)
{
    return level * 0.25; // metres: full cover about 0.15 m, the cap 0.25 m
}
float fs_print_depth(float pressed, float thickness)
{
    return pressed * min(thickness, 0.15);
}

// The lying snow's fs_rain_on_top: the four nearest roof map texels' band tests blended bilinearly, but on a mapped top
// (one of them in band) a texel whose surface lies below the band counts as in it: it is the ground beyond the top's
// edge, which cannot shelter the top. Without that a top's last texel (15.6 cm) thinned and wood showed: a 1 px line
// along a block's edge that came and went as the map snapped, a staircase of triangles along a rotated one. A texel
// above (a branch, an eave) still thins it smoothly; a pixel on no mapped top (an avatar's lap) stays bare.
// thin: a leaf pixel, thinned by the foliage over it as fs_rain_on_top thins; the flat cover is not: snow lies whole
// under a tree (only the deep layer thins and ends under a crown, fsDeepSnowNodeF.glsl)
float fs_snow_on_top(vec3 pos_agent, vec3 geo_normal, float band_above, bool thin)
{
    if (fs_shelter_range.y <= 0.0)
    {
        return 0.0;
    }
    float beyond = fs_rain_beyond(pos_agent);
    // beyond the near map the far roof map's answer, the same rule on its coarser texels (open past it, as before)
    float far_value = beyond > 0.0 ? fs_far_on_top_open(pos_agent, geo_normal, band_above, true, thin) : 1.0;
    if (beyond >= 1.0)
    {
        return far_value;
    }
    vec2 size = vec2(textureSize(fs_shelter_map, 0));
    float texel = 2.0 / (abs(fs_shelter_mat[0][0]) * size.x);
    // looked up a little off the pixel, by the rain's world-fixed wobble (fs_shelter_warp), so a rotated outline does
    // not show the texels' staircase
    vec2 st = fs_shelter_uv(fs_shelter_warp(pos_agent.xy, texel)) * size - 0.5;
    vec2 base = floor(st);
    vec2 f = st - base;
    ivec2 b = ivec2(base);
    float slope = sqrt(max(1.0 - geo_normal.z * geo_normal.z, 0.0)) / geo_normal.z;
    float above = band_above + min(slope * texel * 1.5, 0.15); // as fs_rain_on_top
    float z = pos_agent.z;
    // each texel's surface and foliage heights and its foliage cover in one fetch: four reads, not twelve
    vec3 hh[4] = vec3[4](fs_shelter_texel_all(b), fs_shelter_texel_all(b + ivec2(1, 0)),
                         fs_shelter_texel_all(b + ivec2(0, 1)), fs_shelter_texel_all(b + ivec2(1, 1)));
    float h[4];
    float e[4];
    float l[4];
    float top_in = 0.0; // how far the pixel is on a mapped top (the most any texel's band takes it)
    for (int i = 0; i < 4; ++i)
    {
        h[i] = hh[i].x;
        e[i] = fs_rain_band_soft(h[i], z, above); // the band, its lower edge fading from 0.3 to 0.5 m under the top
        top_in = max(top_in, e[i]);
        l[i] = fs_rain_band_soft(hh[i].y, z, above); // the foliage's top band
    }
    for (int i = 0; i < 4; ++i)
    {
        e[i] = z - h[i] > above ? max(e[i], top_in) : e[i]; // FS_SHELTER_NONE too: nothing there to shelter it
    }
    float on_top = mix(mix(e[0], e[1], f.x), mix(e[2], e[3], f.x), f.y);
    // the foliage term as fs_rain_on_top's
    float leaves = mix(mix(l[0], l[1], f.x), mix(l[2], l[3], f.x), f.y);
    // fs_foliage_through from the covers already read: inside the map (beyond < 1) it takes these four texels
    float through = 1.0 - 0.8 * clamp(mix(mix(hh[0].z, hh[1].z, f.x), mix(hh[2].z, hh[3].z, f.x), f.y), 0.0, 1.0); // FS_FOLIAGE_HOLD
    on_top = max(thin ? on_top * through : on_top, leaves);
    return mix(on_top, far_value, beyond);
}

// Near a drop, the share of the snow's depth that stays: 1 away from any, falling toward a cliff's or a wall's top edge
// over its last half metre or so, so the cover thins into patches before the edge (the patch field breaks it up) instead
// of lying whole up to the edge triangle and stopping in a line there. The roof map's surface in six directions at
// FS_SNOW_EDGE_REACH m, the reach wobbled by the world-fixed breakup (g: agent xy plus fs_rain_offset) so the thinning's
// border wanders; a direction counts by how far its surface lies below the pixel (FS_SNOW_EDGE_DROP: a kerb or a road
// prim's step does not count, a ledge, a wall top or a cliff does). Right at a straight edge about half the directions
// drop, a third of a metre in only the one straight out. 1 beyond the near map, with no map, or where a pixel spans the
// reach (far off, where it would not show).
// Six directions, each read from its four nearest texels and weighted bilinearly (24 texel fetches). With the nearest
// texel alone each direction's answer jumped where its lookup crossed a texel border, so the thinning, and the patch
// edge it moves, stepped in straight segments along the map's 15.6 cm grid: the straight cut-offs before a cliff's or a
// prim's edge. Bilinear, it changes smoothly with the pixel's position.
float fs_snow_edge_drop(vec2 xy, float z, vec2 size)
{
    vec2 st = fs_shelter_uv(xy) * size - 0.5;
    vec2 base = floor(st);
    vec2 f = st - base;
    ivec2 b = ivec2(base);
    // no surface (or outside the map) does not count as a drop
    float h00;
    float h10;
    float h01;
    float h11;
#if __VERSION__ >= 400
    // inside the map, the four texels in one gather (the same values, a quarter of the fetches); at its edge, one by one
    if (all(greaterThanEqual(b, ivec2(0))) && all(lessThan(b + ivec2(1), ivec2(size))))
    {
        vec4 d = textureGather(fs_shelter_map, (base + 1.0) / size, 0); // x (0, 1), y (1, 1), z (1, 0), w (0, 0)
        vec4 h = fs_shelter_range.x - d * fs_shelter_range.y;
        h00 = d.w >= 1.0 ? -1.0e9 : h.w;
        h10 = d.z >= 1.0 ? -1.0e9 : h.z;
        h01 = d.x >= 1.0 ? -1.0e9 : h.x;
        h11 = d.y >= 1.0 ? -1.0e9 : h.y;
    }
    else
#endif
    {
        h00 = fs_shelter_texel_height(b);
        h10 = fs_shelter_texel_height(b + ivec2(1, 0));
        h01 = fs_shelter_texel_height(b + ivec2(0, 1));
        h11 = fs_shelter_texel_height(b + ivec2(1, 1));
    }
    float d00 = h00 > -1.0e8 ? smoothstep(FS_SNOW_EDGE_DROP.x, FS_SNOW_EDGE_DROP.y, z - h00) : 0.0;
    float d10 = h10 > -1.0e8 ? smoothstep(FS_SNOW_EDGE_DROP.x, FS_SNOW_EDGE_DROP.y, z - h10) : 0.0;
    float d01 = h01 > -1.0e8 ? smoothstep(FS_SNOW_EDGE_DROP.x, FS_SNOW_EDGE_DROP.y, z - h01) : 0.0;
    float d11 = h11 > -1.0e8 ? smoothstep(FS_SNOW_EDGE_DROP.x, FS_SNOW_EDGE_DROP.y, z - h11) : 0.0;
    return mix(mix(d00, d10, f.x), mix(d01, d11, f.x), f.y);
}
float fs_snow_edge_keep(vec3 pos, vec2 g, float footprint)
{
    if (fs_shelter_range.y <= 0.0 || footprint > 0.3 || fs_rain_beyond(pos) >= 1.0)
    {
        return 1.0;
    }
    vec2 size = vec2(textureSize(fs_shelter_map, 0));
    float reach = FS_SNOW_EDGE_REACH * (1.0 + 0.35 * fs_weather_breakup(g, pos.z, 0.0));
    float drops = 0.0;
    for (int k = 0; k < 6; ++k)
    {
        float a = 1.0471976 * float(k) + 0.3; // turned off the axes, so a wall along x or y is not met edge on
        drops += fs_snow_edge_drop(pos.xy + vec2(cos(a), sin(a)) * reach, pos.z, size);
    }
    // the share of directions that drop, ramped as the eight directions' 0.5 to 3.5 were
    return 1.0 - 0.9 * smoothstep(0.0625, 0.4375, drops / 6.0) * (1.0 - smoothstep(0.15, 0.3, footprint));
}

// Weather: deep snow. The share of a print the layer's geometry carries at agent space xy, as its vertices faded
// it (fsDeepSnowNodeF.glsl): the offset from the grid centre (fs_deep_rim_uv) and the distance into the maps
float fs_deep_carried(vec2 xy)
{
    vec2 uv = fs_deep_rim_uv(fs_deep_rect.xy, xy);
    return fs_deep_fade(uv, fs_deep_maps_dist(xy, fs_deep_maps)); // the near maps' square, then the far map's
}

// Weather: deep snow. Beside the layer, a tangent taken toward a layer pixel spans the layer's 8 mm step, where the
// ground under the layer's edge shows: it turns the ground's normal sideways and the flat cover off, a dashed bare
// line along the edge. Near the layer the ground's tangents are taken from a side whose neighbour is not the layer
// (fs_snow_derivs takes the nearer in depth, which may be the layer). The quad's diagonal pixel counts as near too, as
// it did when the tangents were coarse screen derivatives.
uniform sampler2D depthMap;   // deferredUtil.glsl
uniform sampler2D normalMap;
bool fs_deep_layer_at(ivec2 q, ivec2 size)
{
    return fs_deep_snow_mark(texelFetch(normalMap, clamp(q, ivec2(0), size - 1), 0).a);
}
vec3 fs_deep_pos_at(ivec2 q, ivec2 size)
{
    q = clamp(q, ivec2(0), size - 1);
    return getPositionWithDepth((vec2(q) + 0.5) / vec2(size), texelFetch(depthMap, q, 0).r).xyz;
}
// Whether pixel p is near the layer: a neighbour along x or y, or its quad's diagonal pixel, is a layer pixel
bool fs_deep_near(ivec2 p, ivec2 size)
{
    return fs_deep_layer_at(p + ivec2(1, 0), size) || fs_deep_layer_at(p - ivec2(1, 0), size)
        || fs_deep_layer_at(p + ivec2(0, 1), size) || fs_deep_layer_at(p - ivec2(0, 1), size)
        || fs_deep_layer_at(p ^ ivec2(1, 1), size);
}
// One axis of the ground's tangent at pixel p (eye space position pos): toward the neighbour that is not the layer,
// the nearer in depth of two that are not. none: set when both are the layer (no side to take).
vec3 fs_deep_side(ivec2 p, ivec2 dir, vec3 pos, ivec2 size, inout bool none)
{
    bool lp = fs_deep_layer_at(p + dir, size);
    bool lm = fs_deep_layer_at(p - dir, size);
    if (lp && lm)
    {
        none = true;
        return vec3(0.0);
    }
    vec3 dp = fs_deep_pos_at(p + dir, size) - pos;
    vec3 dm = pos - fs_deep_pos_at(p - dir, size);
    if (lp || lm)
    {
        return lp ? dm : dp;
    }
    return abs(dp.z) < abs(dm.z) ? dp : dm;
}

float fs_weather_far(void); // below, before fs_snow_surface: how far off the depth tangents stop being trusted

// The detail's projection weights for a surface of agent space normal n (unit): x and y for the side projections, z
// for the top-down one, summing to 1. Sharpened so each axis takes over only well past the diagonal, and a projection
// under FS_SNOW_TRI_CUT is dropped and the rest scaled up, continuously, so ground up to about 25 degrees takes the
// top-down fetches alone, as before, and a vertical face the side ones alone.
vec3 fs_snow_tri_weights(vec3 n)
{
    vec3 a = max(abs(n) - vec3(FS_SNOW_TRI_START), vec3(0.0));
    a = a * a * a;
    vec3 tw = a / max(a.x + a.y + a.z, 1.0e-6);
    tw = max(tw - vec3(FS_SNOW_TRI_CUT), vec3(0.0));
    return tw / max(tw.x + tw.y + tw.z, 1.0e-6);
}

// Snow lying on exposed up-facing surfaces, over the finished (wet) material: base colour, roughness
// and metalness go to the snow's and the normal leans to its detail, by cover, so wetness and puddles
// hide under it. Where: the depth the memory holds (the general level beyond it, blended over its
// last 8 m) times the rain's band test, narrowed (never under cover, 0 with no roof map) times
// facing up; never below the water line of the region it is in, nor on the nearby avatars' capsules
// (built while snow lies, whatever FSRenderAvatarOcclusion). Thin snow gathers in patches first. pos and
// geo_n in agent space, n in eye space. foliage: an alpha masked pixel, geo_n its vertex normal
// turned to the camera; leaves are crossed vertical cards as often as not, so even a sideways one
// takes some snow and only those facing down none, on top of the canopy in a wider band, the snow
// lying level on them.
// deep: a pixel of the deep snow layer (FSDeepSnow), geo_n its mesh normal. It is snow throughout: the full cover
// (no facing, band or capsule test, no patches), the detail on top of the mesh normal; its prints' tilts only where
// the layer fades, the geometry carrying the dent elsewhere.
// Out: the snow's own colour (linear), roughness and normal (eye space, unit), which the cover mixes over the
// material (fsWeatherLayerF.glsl fs_wx_cover): base, rough and metal (to 0) by it, the normal normalize(mix(n, snow_n,
// cover)). cover with the avatars' capsules kept bare, which the weather pass writes for the sun and every light alike;
// cover_bare the same without the capsules (it decides which detail fetches to skip). cover <= cover_bare.
// lie_z: the up component the facing takes (fsSnowPassF.glsl fs_weather_lie_z): the faceted geometric normal blended
// toward the G-buffer's smooth one, so the cover does not step at every triangle edge of low-poly mesh or terrain.
// The facing is a wide ramp (full to about 23 degrees, gone past about 68) whose edge wanders with world-fixed noise, so
// on a slope the snow thins into patches and a dusting rather than ending in a line along the slope's change.
// ground_pattern: fs_ground_pattern at pos.xy + fs_rain_offset when it was worked out here (the top-down patches),
// else -1; the rain's puddles take the same field at the same point (fsSnowPassF.glsl fs_pass_rain)
void fs_snow_layer(vec3 pos, vec3 geo_n, float lie_z, bool foliage, bool deep, out vec3 snow_base, out float snow_rough, out vec3 snow_n,
                   out float cover, out float cover_bare, out float ground_pattern)
{
    ground_pattern = -1.0;
    cover = 0.0;
    cover_bare = 0.0;
    snow_base = vec3(0.0);
    snow_rough = 1.0;
    snow_n = vec3(0.0, 0.0, 1.0);
    if (fs_snow_mem_xform.w <= 0.0)
    {
        return;
    }
    float facing = 1.0;
    float on_top = 1.0;
    vec3 lie_n = geo_n;
    if (!deep)
    {
        if (foliage)
        {
            facing = smoothstep(-0.3, 0.4, geo_n.z);
        }
        else
        {
            // steeper than for wetness: walls stay bare. The noise only where it can make the ramp partial: ground
            // flatter than about 8 degrees (lie 0.99, past the ramp's top plus the noise's 0.07) skips it.
            float lie = lie_z;
            if (lie > 0.31 && lie < 0.99)
            {
                float fp = max(length(fs_snow_dPx), length(fs_snow_dPy));
                lie += 0.07 * fs_weather_breakup(pos.xy + fs_rain_offset, pos.z, 1.0 - smoothstep(0.06, 0.2, fp));
            }
            // far off the guard takes the smoothed up component too (fs_weather_lie_far: the faceted one jumps there)
            facing = smoothstep(0.38, 0.92, lie) * smoothstep(0.02, 0.15, mix(geo_n.z, lie_z, fs_weather_far()));
        }
        bool in_region;
        if (facing <= 0.0 || pos.z < fs_deep_water(pos.xy, in_region) + 0.05)
        {
            return;
        }
        // foliage: level for the band's slope term, which needs geo_n.z > 0
        lie_n = foliage ? vec3(0.0, 0.0, 1.0) : geo_n;
        on_top = fs_snow_on_top(pos, lie_n, foliage ? FS_SNOW_BAND_FOLIAGE : FS_SNOW_BAND_ABOVE, foliage);
        if (on_top <= 0.0)
        {
            return;
        }
    }
    vec2 uv = (pos.xy - fs_snow_mem_xform.xy) / fs_snow_mem_xform.z;
    vec2 edge = min(uv, 1.0 - uv) * fs_snow_mem_xform.z; // metres to the nearer edge per axis, negative outside
    float beyond = 1.0 - smoothstep(0.0, 8.0, min(edge.x, edge.y));
    // smooth across the memory's cells (fs_snow_mem_smooth), so a lee's patch edge does not run in straight segments
    float level = beyond < 1.0 ? fs_snow_mem_smooth(fs_snow_mem, uv) : 0.0;
    level = mix(level, fs_snow_general, beyond); // the memory's level inside it, the general level beyond
    float depth = deep ? 1.0 : level * on_top * facing;
    if (!deep && !foliage && depth > 0.0)
    {
        // thinner toward a cliff's or a wall's top edge (fs_snow_edge_keep)
        depth *= fs_snow_edge_keep(pos, pos.xy + fs_rain_offset, max(length(fs_snow_dPx), length(fs_snow_dPy)));
    }
    // How steep: there thin cover gathers in the detail's dips (ledges, rough spots) instead of lying as a sheet. 0 below
    // about 18 degrees, 1 past about 40. Solid surfaces are thinned by facing already (as the deep layer's facing is);
    // a leaf card, which facing lets keep snow up to vertical, takes less of it the steeper it stands.
    // Far off, the projections and the steepness take a normal whose up component is the smoothed one (lie_z, from
    // fs_weather_lie_far), so they do not switch per pixel along a mesh's facets either; the deep layer's and a leaf's
    // normals are smooth already
    vec3 tw_n = geo_n;
    if (!foliage && !deep)
    {
        float fs_far = fs_weather_far();
        if (fs_far > 0.0)
        {
            float z = mix(geo_n.z, lie_z, fs_far);
            float h = length(geo_n.xy);
            tw_n = h > 1.0e-4 ? vec3(geo_n.xy * (sqrt(max(1.0 - z * z, 0.0)) / h), z) : vec3(0.0, 0.0, 1.0);
        }
    }
    float steep = 1.0 - smoothstep(0.75, 0.95, abs(tw_n.z));
    depth *= foliage && !deep ? 1.0 - 0.4 * steep : 1.0;
    float depth_bare = depth;
#ifdef FS_AVATAR_OCCLUSION
    // Only on the avatars themselves. The roof map leaves avatars out, so its surface is the
    // ground under them, which keeps its snow; without a map the surface is -1e9 and every pixel is tested.
    if (!deep && depth > 0.0 && pos.z > fs_surface_height(pos.xy) + 0.03)
    {
        vec3 pos_eye = (pos - fs_rain_inv_view[3].xyz) * mat3(fs_rain_inv_view); // the inverse of an affine rotation
        depth *= 1.0 - fsAvatarCapsuleInside(pos_eye);
    }
#endif
    if (depth_bare <= 0.0)
    {
        return;
    }
    // Reflection probe captures: the same places covered, with the field's coverage fraction and the detail's mean
    // material, no detail taps; the cube faces are small and blurred, the detail would not show
    float t = 1.0 - 1.12 * clamp(depth / 0.6, 0.0, 1.0); // the patches' threshold (below)
    float t_bare = 1.0 - 1.12 * clamp(depth_bare / 0.6, 0.0, 1.0);
    if (fs_snow_cheap > 0.0)
    {
        // the field's coverage fraction: the mean of smoothstep(t, t + 0.12, field) over field uniform in 0..1
        cover = deep ? 1.0 : clamp(0.94 - t, 0.0, 1.0);
        cover_bare = deep ? 1.0 : clamp(0.94 - t_bare, 0.0, 1.0);
        snow_base = mix(FS_SNOW_CHEAP_COLOR, FS_SAND_BASE, fs_snow_sand);
        snow_rough = mix(FS_SNOW_CHEAP_ROUGH, FS_SAND_ROUGH, fs_snow_sand);
        snow_n = lie_n * mat3(fs_rain_inv_view);
        return;
    }

    vec2 w = pos.xy + fs_rain_offset;
    // The projections the detail and the patches take, weighted by the surface's own normal (a leaf card's for
    // foliage, the mesh normal on deep snow): top down on near-flat ground, where it is the only one (so flat ground
    // fetches what it always did), and along x and y on steep faces, where the top-down map smeared into stripes. Each
    // projection's texture gradients are its own coordinates' per pixel, so nothing seams or pops a mip level.
    vec3 tw = fs_snow_tri_weights(tw_n);
    // the side projections' coordinates (tiles) and gradients: u along the face, v up; u turned by the face's side so
    // neither side is mirrored (the sign flips only where that projection weighs nothing)
    float sx = geo_n.x >= 0.0 ? 1.0 : -1.0;
    float sy = geo_n.y >= 0.0 ? -1.0 : 1.0;
    vec2 st_x = vec2(w.y * sx, pos.z) / FS_SNOW_TILE;
    vec2 st_x_dx = vec2(fs_snow_dPx.y * sx, fs_snow_dPx.z) / FS_SNOW_TILE;
    vec2 st_x_dy = vec2(fs_snow_dPy.y * sx, fs_snow_dPy.z) / FS_SNOW_TILE;
    vec2 st_y = vec2(w.x * sy, pos.z) / FS_SNOW_TILE;
    vec2 st_y_dx = vec2(fs_snow_dPx.x * sy, fs_snow_dPx.z) / FS_SNOW_TILE;
    vec2 st_y_dy = vec2(fs_snow_dPy.x * sy, fs_snow_dPy.z) / FS_SNOW_TILE;
    // Thin snow gathers in patches first, like the puddles: the puddles' world-fixed noise (6 m and 2 m
    // cells) carries most of the field, the detail's dips (low height) only roughen the patch edges.
    // As the depth rises the threshold falls, so the patches grow and merge. field stays in 0..1, so at
    // depth 0 (t = 1) nothing is covered and from 0.6 on (t + 0.12 <= 0) every pixel is.
    // round blobs on turned lattices, no square cells (fsRainNoiseF.glsl); on a steep face also in the face's own
    // plane, so its patch edges do not run straight down it
    // Foliage takes the patches top down only, and no detail dips in them (patch_share 1, below): leaves move (a tree's
    // wind sway, flexi branches, an animated normal map tilting a legacy leaf's normal), and the side projections chosen
    // by the leaf's normal and the 1.5 m detail moved its snow with every sway, fast. The 2 m and 6 m patches top down
    // hardly change over a sway of a few centimetres.
    bool fs_still = foliage && !deep;
    vec3 tw_patch = fs_still ? vec3(0.0, 0.0, 1.0) : tw;
    // Deep enough that every pixel is covered (t + 0.12 <= 0, and t_bare <= t): both covers come out 1 whatever the
    // field, so the patch noise (four gradient noises a projection) is skipped there; the result is the same
    bool full = t + 0.12 <= 0.0;
    float patches = 0.0;
    if (tw_patch.z > 0.0 && !full)
    {
        ground_pattern = fs_ground_pattern(w); // the puddles' field at the same point: handed to the rain
        patches += tw_patch.z * ground_pattern;
    }
    if (tw_patch.x > 0.0 && !full)
    {
        patches += tw_patch.x * fs_ground_pattern(vec2(w.y, pos.z + 311.0));
    }
    if (tw_patch.y > 0.0 && !full)
    {
        patches += tw_patch.y * fs_ground_pattern(vec2(w.x, pos.z + 577.0));
    }
    // The patch edge widened by the pixel's footprint (metres, from the depth tangents fs_snow_derivs took) about its
    // middle, so far off or at a grazing angle it never turns narrower than about two pixels and cannot alias;
    // up close it is the 0.12 it always was. FS_SNOW_PATCH_SLOPE: the field's typical change per metre.
    float footprint = max(length(fs_snow_dPx), length(fs_snow_dPy));
    float soft = max(0.12, footprint * FS_SNOW_PATCH_SLOPE);
    // the patches' share of the field; on steep faces the detail's dips take more of it
    float patch_share = fs_still ? 1.0 : mix(0.7, 0.4, steep);
    // The height adds at most 1 - patch_share below: a field that cannot reach the bare threshold's lower edge leaves
    // both covers 0 (t >= t_bare), so the detail's fetches are skipped there
    if (!deep && patch_share * patches + (1.0 - patch_share) <= t_bare + 0.06 - 0.5 * soft)
    {
        return;
    }
    vec2 g = w / FS_SNOW_TILE;
    vec4 nh0 = vec4(0.5, 0.5, 1.0, 0.5);
    vec4 nh1 = nh0;
    vec4 nh2 = nh0;
    mat2 hr0 = mat2(1.0);
    mat2 hr1 = mat2(1.0);
    mat2 hr2 = mat2(1.0);
    vec3 bary = vec3(1.0, 0.0, 0.0);
    vec3 hw = vec3(1.0, 0.0, 0.0);
    vec2 huv0 = g;
    vec2 huv1 = g;
    vec2 huv2 = g;
    if (tw.z > 0.0)
    {
        // the cells once: the colour map below is fetched in the same ones
        fsHexCells(g, FS_SNOW_HEX_STRENGTH, 1.0, FS_SNOW_HEX_SCALE, FS_SNOW_HEX_PERIOD, huv0, huv1, huv2, hr0, hr1, hr2, bary);
        fsHexFetchCells(fs_snow_normal, fs_snow_dx, fs_snow_dy, huv0, huv1, huv2, hr0, hr1, hr2, nh0, nh1, nh2);
        hw = fsHexWeights(bary, vec3(nh0.a, nh1.a, nh2.a));
    }
    // the side projections: one plain fetch each (the snow's grain shows no tiling on a face a few metres high)
    vec4 nh_x = vec4(0.5, 0.5, 1.0, 0.5);
    vec4 nh_y = nh_x;
    if (tw.x > 0.0)
    {
        nh_x = textureGrad(fs_snow_normal, st_x, st_x_dx, st_x_dy);
    }
    if (tw.y > 0.0)
    {
        nh_y = textureGrad(fs_snow_normal, st_y, st_y_dx, st_y_dy);
    }
    float height = tw.z * dot(vec3(nh0.a, nh1.a, nh2.a), hw) + tw.x * nh_x.a + tw.y * nh_y.a;
    float field = patch_share * patches + (1.0 - patch_share) * (1.0 - height);
    // the widened edge keeps the ends as they were: nothing at depth 0 (t = 1), everything from 0.6 (t + 0.12 = 0)
    cover = deep ? 1.0 : clamp(max(smoothstep(t + 0.06 - 0.5 * soft, t + 0.06 + 0.5 * soft, field), (1.0 - smoothstep(0.0, 0.12, t + 0.12)))
                               * (1.0 - smoothstep(0.88, 1.0, t)), 0.0, 1.0);
    cover_bare = deep ? 1.0 : clamp(max(smoothstep(t_bare + 0.06 - 0.5 * soft, t_bare + 0.06 + 0.5 * soft, field),
                                        (1.0 - smoothstep(0.0, 0.12, t_bare + 0.12))) * (1.0 - smoothstep(0.88, 1.0, t_bare)), 0.0, 1.0);
    if (cover_bare <= 0.0)
    {
        return;
    }
    // Footprints (FSSnowTrails), shading only. The snow's surface is pressed down by the print's depth
    // dp = p x min(thickness, 0.15 m) and raised just outside it by the rim of snow it pushed aside (the trail map's
    // rim channel, written by each print's own shape, where not pressed). Both turn the normal (relief, minus the
    // height field's slope), so the sun lights the walls and the rim that face it and leaves the others in shade; the
    // colour changes only a little. Only the prints made on this surface's level apply (fs_trail_level: none from a
    // walkway on the ground under it, none from the ground on a deck over it). Where the cover is under 3 cm thick
    // the print shows the ground. Only on near-flat snow (the map is laid out in xy), inside the map's square and its
    // radius: the clamped sampler smears the edge texels beyond. Explicit LOD, no derivatives. Ideas from i-doll's
    // weather work (https://github.com/i-doll/phoenix-firestorm, feat/weather), done our own way.
    float pressed = 0.0;
    float rim = 0.0;
    float trail_ao = 0.0;   // a groove's occlusion, 0..1
    float sun_shadow = 0.0; // the print's own shadow toward the light, 0..1
    vec2 relief = vec2(0.0); // minus the slope the print adds, agent x, y
    float print_dp = fs_print_depth(1.0, fs_snow_thickness(level)); // a full print's depth here (m)
    vec2 from_cam = pos.xy - fs_rain_inv_view[3].xy; // horizontally, as the prints are chosen
    float flat_w = smoothstep(0.8, 0.95, geo_n.z);
    float trail_reach = max(fs_trail_rect.w, fs_trail_far.w); // the far level's radius when it is on
    if (flat_w > 0.0 && fs_trail_rect.w > 0.0 && dot(from_cam, from_cam) <= trail_reach * trail_reach)
    {
        vec4 t0 = fs_trail_sample(pos.xy); // 0 off both levels' squares
        // on the deep layer the pixel is the snow's top (or a carved floor), up to its thickness over the sole
        float on_level = flat_w * fs_trail_level(pos.z, t0.b + fs_trail_ref, deep ? fs_snow_thickness(level) + 0.05 : 0.0);
        if (on_level > 0.0)
        {
            // pressed and rim as a smooth B-spline with its exact slope (fs_trail_bspline): the relief's normal runs
            // smoothly over the walls and rims, with no texel grid or staircase in the light
            vec2 rg;
            vec4 grad;
            vec2 mean_rg;
            fs_trail_smooth(pos.xy, rg, grad, mean_rg); // grad per metre
            // the rim's height, faded as a pixel grows past a few texels, so the narrow ridge cannot sparkle far off or
            // at a grazing angle
            float rim_h = FS_TRAIL_RIM_HEIGHT * (1.0 - smoothstep(0.04, 0.12, footprint));
            // the print's height field over a full print's depth: down where pressed, up on the rim where not pressed
            float pr = clamp(rg.x, 0.0, 1.0);
            float h_here = rim_h * rg.y * (1.0 - pr) - pr;
            vec2 dh = rim_h * (grad.zw * (1.0 - pr) - rg.y * grad.xy) - grad.xy; // per metre
            relief = -dh * print_dp;
            pressed = pr;
            rim = clamp(rg.y * (1.0 - pr), 0.0, 1.0);
            // occlusion in the grooves: how far the point lies under the blurred surface about 8 cm around it, so a
            // trench's floor and the foot of its walls get less sky, softly, with no extra fetch
            float mr = clamp(mean_rg.x, 0.0, 1.0);
            float h_mean = rim_h * mean_rg.y * (1.0 - mr) - mr;
            trail_ao = clamp(2.0 * (h_mean - h_here), 0.0, 1.0) * smoothstep(0.0, 0.1, print_dp);
            // The print's own shadow: from the point toward the light, the walls and the rim beyond them rise over the
            // line to the light (a horizon test in the trail map, four taps), so the floor beside the wall nearer the sun
            // lies in soft shade while the far wall, facing the light, stays bright. Only up close and with the light up.
            float light_len = length(fs_snow_light_dir.xy);
            if (light_len > 0.02 && fs_snow_light_dir.z > 0.0 && print_dp > 0.01 && footprint < 0.06)
            {
                vec2 toward = fs_snow_light_dir.xy / light_len;
                float rise = fs_snow_light_dir.z / light_len; // metres up per metre toward the light
                float occl = 0.0;
                for (int k = 0; k < 4; ++k)
                {
                    float dist = FS_TRAIL_SHADOW_TAPS[k];
                    vec2 tk = fs_trail_sample(pos.xy + toward * dist).rg;
                    float pk = clamp(tk.x, 0.0, 1.0);
                    float hk = rim_h * tk.y * (1.0 - pk) - pk;
                    occl = max(occl, smoothstep(0.0, 0.012, (hk - h_here) * print_dp - dist * rise));
                }
                sun_shadow = occl * smoothstep(0.0, 0.05, fs_snow_light_dir.z) * (1.0 - smoothstep(0.03, 0.06, footprint));
            }
            relief *= on_level;
            pressed *= on_level;
            rim *= on_level;
            trail_ao *= on_level;
            sun_shadow *= on_level;
            if (deep)
            {
                relief *= 1.0 - fs_deep_carried(pos.xy); // the layer's dent and rim are real where it is not faded
            }
            float shows = 1.0 - pressed * (1.0 - smoothstep(0.02, 0.03, fs_snow_thickness(level))); // thin cover: the ground shows
            cover *= shows;
            cover_bare *= shows;
        }
    }
    // Disturbed snow: where the trail map says snow was pushed (the rim of snow shoved aside, a print's walls, a little
    // on its packed floor), a broken, chunkier look. wall: 1 midway down a print's wall (pressed 0.5), 0 off it. All
    // three are 0 off the trail map, so untouched snow fetches nothing more.
    float wall = 4.0 * pressed * (1.0 - pressed);
    float disturbed = clamp(1.2 * rim + 0.8 * wall + 0.35 * pressed, 0.0, 1.0);
    float sun_flat = mix(FS_SNOW_LOW_SUN_FLAT, 1.0, smoothstep(0.08, 0.35, fs_snow_light_z)); // low light: flatter detail
    float relief_scale = mix(1.0, FS_SAND_RELIEF, fs_snow_sand); // sand's grain is flatter
    float detail_gain = relief_scale * sun_flat;
    vec4 rnh = vec4(0.5, 0.5, 1.0, 0.5); // the clumps' normal and height (the map at FS_SNOW_ROUGH_TILE)
    vec2 rough_tilt = vec2(0.0);
    vec3 wall_n = vec3(0.0, 0.0, 1.0);   // a print wall's normal, agent space, from the relief (flat snow only)
    vec3 twall = vec3(0.0, 0.0, 1.0);    // its projection weights: the side fetches along the wall
    vec4 nh_wx = vec4(0.5, 0.5, 1.0, 0.5);
    vec4 nh_wy = nh_wx;
    float swx = 1.0;
    float swy = 1.0;
    if (disturbed > 0.01)
    {
        // turned by (3, 4; -4, 3) / 5 against the main tiling (the grain takes the other turn)
        vec2 rq = vec2(0.6 * w.x + 0.8 * w.y, -0.8 * w.x + 0.6 * w.y) / FS_SNOW_ROUGH_TILE;
        vec2 rq_dx = vec2(0.6 * fs_snow_dPx.x + 0.8 * fs_snow_dPx.y, -0.8 * fs_snow_dPx.x + 0.6 * fs_snow_dPx.y) / FS_SNOW_ROUGH_TILE;
        vec2 rq_dy = vec2(0.6 * fs_snow_dPy.x + 0.8 * fs_snow_dPy.y, -0.8 * fs_snow_dPy.x + 0.6 * fs_snow_dPy.y) / FS_SNOW_ROUGH_TILE;
        rnh = textureGrad(fs_snow_normal, rq, rq_dx, rq_dy);
        vec2 t = (rnh.rg * 2.0 - 1.0) * FS_SNOW_ROUGH_GAIN;
        rough_tilt = vec2(0.6 * t.x - 0.8 * t.y, 0.8 * t.x + 0.6 * t.y); // back to agent x, y: the turn's transpose
        // The print's walls from the side. The print is shading only (the G-buffer surface stays flat), so the side
        // projection runs up the print's own height, hv: down by the print, up on its rim; its gradient is minus the
        // relief. Only where the wall stands steep enough for a side projection to weigh (fs_snow_tri_weights).
        wall_n = normalize(vec3(relief, 1.0));
        twall = fs_snow_tri_weights(wall_n);
        float hv = print_dp * (FS_TRAIL_RIM_HEIGHT * rim - pressed);
        float hv_dx = -dot(relief, fs_snow_dPx.xy);
        float hv_dy = -dot(relief, fs_snow_dPy.xy);
        swx = wall_n.x >= 0.0 ? 1.0 : -1.0;
        swy = wall_n.y >= 0.0 ? -1.0 : 1.0;
        if (twall.x > 0.0)
        {
            nh_wx = textureGrad(fs_snow_normal, vec2(w.y * swx, hv) / FS_SNOW_WALL_TILE,
                                vec2(fs_snow_dPx.y * swx, hv_dx) / FS_SNOW_WALL_TILE, vec2(fs_snow_dPy.y * swx, hv_dy) / FS_SNOW_WALL_TILE);
        }
        if (twall.y > 0.0)
        {
            nh_wy = textureGrad(fs_snow_normal, vec2(w.x * swy, hv) / FS_SNOW_WALL_TILE,
                                vec2(fs_snow_dPx.x * swy, hv_dx) / FS_SNOW_WALL_TILE, vec2(fs_snow_dPy.x * swy, hv_dy) / FS_SNOW_WALL_TILE);
        }
    }
    // Fine grain up close, on top-down snow (not leaves): one fetch, faded out by distance and by the pixel's footprint
    vec2 grain_tilt = vec2(0.0);
    float grain_w = 0.0;
    if (tw.z > 0.0 && !foliage)
    {
        float dist = length(pos - fs_rain_inv_view[3].xyz);
        grain_w = (1.0 - smoothstep(FS_SNOW_GRAIN_NEAR, FS_SNOW_GRAIN_FAR, dist)) * (1.0 - smoothstep(0.01, 0.02, footprint));
    }
    if (grain_w > 0.0)
    {
        // turned by (4, -3; 3, 4) / 5
        vec2 gq = vec2(0.8 * w.x - 0.6 * w.y, 0.6 * w.x + 0.8 * w.y) / FS_SNOW_GRAIN_TILE;
        vec2 gq_dx = vec2(0.8 * fs_snow_dPx.x - 0.6 * fs_snow_dPx.y, 0.6 * fs_snow_dPx.x + 0.8 * fs_snow_dPx.y) / FS_SNOW_GRAIN_TILE;
        vec2 gq_dy = vec2(0.8 * fs_snow_dPy.x - 0.6 * fs_snow_dPy.y, 0.6 * fs_snow_dPy.x + 0.8 * fs_snow_dPy.y) / FS_SNOW_GRAIN_TILE;
        vec2 t = textureGrad(fs_snow_normal, gq, gq_dx, gq_dy).rg * 2.0 - 1.0;
        grain_tilt = vec2(0.8 * t.x + 0.6 * t.y, -0.6 * t.x + 0.8 * t.y) // back to agent x, y
                     * (FS_SNOW_GRAIN_STRENGTH * grain_w * mix(0.6, 1.3, clamp(height, 0.0, 1.0)));
    }
    // Pillows, on top-down snow only (leaves and steep faces keep their own shape)
    vec2 pillow_tilt = vec2(0.0);
    float pillow_h = 0.0;
    float pillow_w = (deep ? 1.0 : smoothstep(0.15, 0.6, level)) * (1.0 - smoothstep(0.3, 0.8, footprint)) * (1.0 - pressed)
                     * mix(1.0, 0.5, fs_snow_sand);
    if (tw.z > 0.0 && !foliage && pillow_w > 0.0)
    {
        // turned lattices (as fs_ground_pattern's), 240 and 480 nodes per 768 m; the derivative back to agent x, y is
        // the turn's transpose over the cell
        vec2 c1 = w / 3.2;
        vec3 n1 = fs_ground_gnoise_d(vec2(c1.x + 2.0 * c1.y, c1.y - 2.0 * c1.x), 240.0, 71.0);
        vec2 g1 = vec2(n1.y - 2.0 * n1.z, 2.0 * n1.y + n1.z) / 3.2;
        vec2 c2 = w / 1.6;
        vec3 n2 = fs_ground_gnoise_d(vec2(2.0 * c2.x + c2.y, 2.0 * c2.y - c2.x), 480.0, 89.0);
        vec2 g2 = vec2(2.0 * n2.y - n2.z, n2.y + 2.0 * n2.z) / 1.6;
        pillow_h = FS_SNOW_PILLOW_AMP1 * n1.x + FS_SNOW_PILLOW_AMP2 * n2.x;
        pillow_tilt = -(FS_SNOW_PILLOW_AMP1 * g1 + FS_SNOW_PILLOW_AMP2 * g2) * pillow_w; // the normal leans down the slope
    }
    else
    {
        pillow_w = 0.0;
    }

    // the same cells for the colour (the same coordinate and hashes), with the normal's weights; the sides' own
    vec4 cr = vec4(0.0);
    if (tw.z > 0.0)
    {
        vec4 cr0, cr1, cr2;
        fsHexFetchCells(fs_snow_color, fs_snow_dx, fs_snow_dy, huv0, huv1, huv2, hr0, hr1, hr2, cr0, cr1, cr2);
        cr = (cr0 * hw.x + cr1 * hw.y + cr2 * hw.z) * tw.z;
    }
    if (tw.x > 0.0)
    {
        cr += textureGrad(fs_snow_color, st_x, st_x_dx, st_x_dy) * tw.x;
    }
    if (tw.y > 0.0)
    {
        cr += textureGrad(fs_snow_color, st_y, st_y_dx, st_y_dy) * tw.y;
    }
    vec3 n_sum = vec3(0.0);
    float toksvig = 0.0; // the normal's lost length at the footprint's mip, as a variance
    if (tw.z > 0.0)
    {
        // each cell's slope back into agent x, y: the transpose of its rotation
        vec3 d0 = nh0.rgb * 2.0 - 1.0;
        vec3 d1 = nh1.rgb * 2.0 - 1.0;
        vec3 d2 = nh2.rgb * 2.0 - 1.0;
        float n_len = dot(vec3(length(d0), length(d1), length(d2)), hw);
        toksvig += tw.z * max(1.0 - n_len, 0.0) / max(n_len, 0.5);
        d0.xy = d0.xy * hr0;
        d1.xy = d1.xy * hr1;
        d2.xy = d2.xy * hr2;
        vec3 d = normalize(d0 * hw.x + d1 * hw.y + d2 * hw.z);
        d.xy = d.xy * detail_gain + grain_tilt * sun_flat;
        d.xy = mix(d.xy, rough_tilt * detail_gain, FS_SNOW_ROUGH_MIX * disturbed); // disturbed: the clumps
        d.xy = d.xy * (1.0 - 2.0 * FS_TRAIL_SMOOTH * pressed) + relief + pillow_tilt; // compacted: smoother
        // the planar map's tangent frame is agent x, y; on a slope it tilts with the surface
        // (d.z kept above 0 so a texel facing sideways with no tilt left can never normalize a zero vector)
        vec3 n_top = normalize(lie_n * max(d.z, 1.0e-3) + vec3(d.xy, 0.0));
        // a print's steep walls: the clumps seen from the side, leaning the wall's normal (u along the wall, v up)
        if (twall.x > 0.0 || twall.y > 0.0)
        {
            vec3 nw = n_top * twall.z;
            if (twall.x > 0.0)
            {
                vec2 dw = (nh_wx.rg * 2.0 - 1.0) * (FS_SNOW_ROUGH_GAIN * detail_gain);
                nw += normalize(wall_n + vec3(0.0, swx * dw.x, dw.y)) * twall.x;
            }
            if (twall.y > 0.0)
            {
                vec2 dw = (nh_wy.rg * 2.0 - 1.0) * (FS_SNOW_ROUGH_GAIN * detail_gain);
                nw += normalize(wall_n + vec3(swy * dw.x, 0.0, dw.y)) * twall.y;
            }
            float nw_len2 = dot(nw, nw);
            n_top = nw_len2 > 1.0e-12 ? nw * inversesqrt(nw_len2) : n_top;
        }
        n_sum += n_top * tw.z;
    }
    // the sides' detail leans the face's normal along the projection's axes (u along the face, v up)
    if (tw.x > 0.0)
    {
        vec3 dx3 = nh_x.rgb * 2.0 - 1.0;
        toksvig += tw.x * max(1.0 - length(dx3), 0.0) / max(length(dx3), 0.5);
        vec2 d = dx3.xy * detail_gain;
        n_sum += normalize(geo_n + vec3(0.0, sx * d.x, d.y)) * tw.x;
    }
    if (tw.y > 0.0)
    {
        vec3 dy3 = nh_y.rgb * 2.0 - 1.0;
        toksvig += tw.y * max(1.0 - length(dy3), 0.0) / max(length(dy3), 0.5);
        vec2 d = dy3.xy * detail_gain;
        n_sum += normalize(geo_n + vec3(sy * d.x, 0.0, d.y)) * tw.y;
    }
    float n_len2 = dot(n_sum, n_sum);
    snow_n = n_len2 > 1.0e-12 ? n_sum * inversesqrt(n_len2) : lie_n;
    snow_n = snow_n * mat3(fs_rain_inv_view); // the transpose: agent space to eye space (a rotation)
    // Light through snow (FS_SNOW_THROUGH_EXP): a print's floor shaded by its walls (less sky reaches it, at 0.15 m
    // deep), its walls, the grooves' occlusion and the print's own shadow toward the light, the detail's dips, the
    // pillows' hollows and the gaps between disturbed clumps
    float shade = FS_TRAIL_CAVITY * pressed * smoothstep(0.0, 0.15, print_dp)
                + FS_SNOW_WALL_SHADE * wall
                + FS_TRAIL_AO * trail_ao + FS_TRAIL_SUN_SHADOW * sun_shadow
                + FS_SNOW_DIP_SHADE * clamp(1.0 - 2.0 * height, 0.0, 1.0)
                + FS_SNOW_HOLLOW_SHADE * pillow_w * clamp(-pillow_h / FS_SNOW_PILLOW_AMP1, 0.0, 1.0)
                + FS_SNOW_CLUMP_SHADE * disturbed * clamp(1.0 - 2.0 * rnh.a, 0.0, 1.0);
    vec3 through = pow(vec3(1.0 - clamp(shade, 0.0, FS_SNOW_SHADE_MAX)), mix(FS_SNOW_THROUGH_EXP, vec3(1.0), fs_snow_sand)); // sand: grey
    // Older and fresher snow in broad drifts (fs_ground_gnoise, about -0.7..0.7, cells about 5.7 m): the detail's
    // colour map has faded to its mean a few tens of metres out, where the snow read as one flat white sheet
    float tone = fs_snow_drift_tone(w);
    snow_base = srgb_to_linear(cr.rgb) * FS_SNOW_ALBEDO * mix(vec3(1.0), FS_TRAIL_PACKED, pressed) * through
        * (1.0 + FS_TRAIL_RIM_BRIGHT * rim) * (1.0 + FS_SNOW_TONE_BRIGHT * tone);
    snow_base = min(snow_base, vec3(1.0)); // the rim's and the drifts' brightening never past white
    if (fs_snow_sand > 0.0)
    {
        snow_base = mix(snow_base, fs_sand_color(snow_base), fs_snow_sand);
    }
    if (fs_trail_debug > 0.0 && fs_trail_rect.w > 0.0)
    {
        snow_base = mix(snow_base, vec3(1.0, 0.0, 0.0), fs_trail_sample(pos.xy).r); // the map, both levels
    }
    snow_rough = cr.a * (1.0 - FS_TRAIL_SMOOTH * pressed);
    snow_rough = mix(snow_rough, FS_SAND_ROUGH * (1.0 - FS_TRAIL_SMOOTH * pressed), fs_snow_sand);
    snow_rough = mix(snow_rough, min(snow_rough + FS_SNOW_DISTURBED_ROUGH, 1.0), disturbed); // broken snow: rougher
    snow_rough = clamp(snow_rough + FS_SNOW_TONE_ROUGH * tone, 0.0, 1.0); // fresh drifts rougher, older ones a soft sheen
    snow_rough = sqrt(min(snow_rough * snow_rough + FS_SNOW_TOKSVIG * toksvig, 1.0)); // the detail the mip averaged away
}
// </FS:Trish>

// <FS:Trish> Weather: lying snow. The surface's tangents per pixel, for fs_snow_surface's geometric normal and
// fs_snow_layer's texture gradients, from the depth of the neighbouring pixels: on each axis toward the neighbour
// nearer in depth, so a silhouette's far side never tilts it. Not from screen derivatives, which are faceted over a
// 2x2 quad and span a whole block under coarse shading (FSRenderVRS), so nothing here needs uniform control flow; the
// callers still take it before their branches. pos: eye space (unused: the pixel's own depth is read, as below).
// One axis of the tangent at pixel p (eye space position pos): toward the in-screen neighbour, the nearer in depth of two
vec3 fs_snow_side(ivec2 p, ivec2 dir, vec3 pos, ivec2 size)
{
    bool has_p = all(lessThan(p + dir, size));
    bool has_m = all(greaterThanEqual(p - dir, ivec2(0)));
    // the sky's depth gives no usable position: that side is not taken. Tested on the depth itself (isFarDepth), so a
    // one pixel feature against the sky (a twig, a rail's edge) never takes a tangent toward a far but finite position
    // each neighbour's depth read once, for the sky test and its position
    ivec2 qp = p + dir;
    ivec2 qm = p - dir;
    float zp = has_p ? texelFetch(depthMap, qp, 0).r : 0.0;
    float zm = has_m ? texelFetch(depthMap, qm, 0).r : 0.0;
    has_p = has_p && !isFarDepth(zp);
    has_m = has_m && !isFarDepth(zm);
    vec3 dp = has_p ? getPositionWithDepth((vec2(qp) + 0.5) / vec2(size), zp).xyz - pos : vec3(0.0);
    vec3 dm = has_m ? pos - getPositionWithDepth((vec2(qm) + 0.5) / vec2(size), zm).xyz : vec3(0.0);
    // and a position that still comes out infinite or not a number is not taken either
    has_p = has_p && !any(isnan(dp)) && !any(isinf(dp));
    has_m = has_m && !any(isnan(dm)) && !any(isinf(dm));
    if (!(has_p && has_m))
    {
        return has_p ? dp : (has_m ? dm : vec3(0.0)); // neither: no normal, the pixel stays bare
    }
    return abs(dp.z) < abs(dm.z) ? dp : dm;
}
void fs_snow_derivs(vec3 pos)
{
    // The position of the one pixel the depth is read at: under coarse shading (FSRenderVRSLighting) an invocation's
    // screen position sits between the pixels of its block while its depth is one pixel's
    ivec2 fs_size = textureSize(depthMap, 0);
    ivec2 fs_px = min(ivec2(gl_FragCoord.xy), fs_size - 1); // a coarse block past an odd edge
    vec3 fs_pos_px = fs_deep_pos_at(fs_px, fs_size);
    //fs_snow_dpdx = dFdx(fs_pos_px);
    //fs_snow_dpdy = dFdy(fs_pos_px);
    fs_snow_dpdx = fs_snow_side(fs_px, ivec2(1, 0), fs_pos_px, fs_size);
    fs_snow_dpdy = fs_snow_side(fs_px, ivec2(0, 1), fs_pos_px, fs_size);
    fs_snow_dPx = mat3(fs_rain_inv_view) * fs_snow_dpdx; // agent space per pixel, metres
    fs_snow_dPy = mat3(fs_rain_inv_view) * fs_snow_dpdy;
    fs_snow_dx = fs_snow_dPx.xy / FS_SNOW_TILE; // agent xy per pixel, in tiles
    fs_snow_dy = fs_snow_dPy.xy / FS_SNOW_TILE;
}

// Small steps in the depth: a road or path prim lying a few centimetres to a few decimetres over the terrain, a kerb, a
// rug. On the pixels along the step the depth tangents (fs_snow_derivs) span it, so the geometric normal turns steep
// there while the surface itself is flat, and the slope rules cut the wetness, the puddles and the snow in a line along
// the prim's outline. Where the tangents span less than about 0.25 m of height and the G-buffer's normal (gb_n, eye
// space: the vertex normal on PBR, the shading normal on legacy) is flat while the geometric one (geo_n, agent space,
// unit) is not, the G-buffer's is taken instead, smoothly. A real small face (the prim's side) has a steep G-buffer
// normal too and keeps its own. pos: eye space. Returns the normal to use, agent space, unit.
// Tiny spans (under about 1 cm a pixel) take the flat G-buffer normal at much smaller disagreements too. There the
// tilt is not a real face: two flat prims stacked a few millimetres apart (or duplicated in place) fight in the depth
// buffer, so a pixel's neighbours lie on the other prim and its tangents tilt by tens of degrees near the camera. That
// tilt switched the detail to its side projections and moved the patch field per pixel, which showed as streaky small
// patches. A real slope tilts the G-buffer normal as well, so the two agree and nothing changes there.
vec3 fs_weather_step_normal(vec3 geo_n, vec3 gb_n, vec3 pos)
{
    vec3 sn = dot(gb_n, pos) > 0.0 ? -gb_n : gb_n; // turned toward the camera, as the geometric one is
    sn = mat3(fs_rain_inv_view) * sn;
    float len2 = dot(sn, sn);
    if (len2 <= 1.0e-8 || dot(geo_n, geo_n) <= 0.0)
    {
        return geo_n;
    }
    sn *= inversesqrt(len2);
    float span = max(abs(fs_snow_dPx.z), abs(fs_snow_dPy.z)); // the height one pixel's tangents climb
    // the disagreement that starts and completes the swap: 0.03 to 0.1 for millimetre spans, 0.25 to 0.5 from 8 cm
    float big = smoothstep(0.01, 0.08, span);
    float w = (1.0 - smoothstep(0.08, 0.25, span)) * smoothstep(mix(0.03, 0.25, big), mix(0.1, 0.5, big), sn.z - geo_n.z)
            * smoothstep(0.8, 0.95, sn.z);
    return w > 0.0 ? normalize(mix(geo_n, sn, w)) : geo_n;
}

// Far off, one pixel's depth tangents span several of a mesh's or the terrain's facets (and at a grazing angle more
// than one surface), so the geometric normal jumps from pixel to pixel along the facets, and the slope decisions kept
// or dropped the snow (and the puddles) per pixel: thin stripes down every steep slope, worst from a distance. Over 4 to
// 20 cm a pixel the up component goes over to a wider one that does not jump between facets: the geometric normal from
// tangents FS_WEATHER_WIDE pixels out (fs_weather_wide_normal), which spans several facets and follows the slope's
// overall shape, on hard edged meshes too, whose G-buffer normal is as faceted as the depth. Where that one can't be
// had (an object's edge within its reach), the G-buffer's smooth normal (gb_n, eye space: the vertex normal on PBR,
// the shading normal, mip filtered by then, on legacy). lie_z: fs_weather_lie_z's. The one pixel tangents stay as they
// are for everything else (the detail's texture gradients, the patch edges' width).
float fs_weather_far(void)
{
    return smoothstep(0.04, 0.2, max(length(fs_snow_dPx), length(fs_snow_dPy)));
}

const int FS_WEATHER_WIDE = 4; // pixels

// The geometric normal (agent space, unit, facing the camera) from the depths FS_WEATHER_WIDE pixels either side, the
// nearer in depth of each pair (fs_snow_side). False where a wide tangent is more than three times what the one pixel
// tangents predict over that reach: it crossed onto another object.
bool fs_weather_wide_normal(out vec3 n)
{
    n = vec3(0.0, 0.0, 1.0);
    ivec2 size = textureSize(depthMap, 0);
    ivec2 px = min(ivec2(gl_FragCoord.xy), size - 1);
    vec3 pos_px = fs_deep_pos_at(px, size);
    vec3 tx = fs_snow_side(px, ivec2(FS_WEATHER_WIDE, 0), pos_px, size);
    vec3 ty = fs_snow_side(px, ivec2(0, FS_WEATHER_WIDE), pos_px, size);
    float reach = 3.0 * float(FS_WEATHER_WIDE);
    if (dot(tx, tx) <= 0.0 || dot(ty, ty) <= 0.0 ||
        length(tx) > reach * max(length(fs_snow_dpdx), 1.0e-4) || length(ty) > reach * max(length(fs_snow_dpdy), 1.0e-4))
    {
        return false;
    }
    vec3 g = cross(tx, ty);
    g = dot(g, pos_px) > 0.0 ? -g : g; // the eye is at the origin
    g = mat3(fs_rain_inv_view) * g;
    float len2 = dot(g, g);
    if (len2 <= 1.0e-12)
    {
        return false;
    }
    n = g * inversesqrt(len2);
    return true;
}

float fs_weather_lie_far(float lie_z, vec3 gb_n, vec3 pos)
{
    float fs_far = fs_weather_far();
    if (fs_far <= 0.0)
    {
        return lie_z;
    }
    vec3 wide;
    if (fs_weather_wide_normal(wide))
    {
        return mix(lie_z, wide.z, fs_far);
    }
    vec3 sn = dot(gb_n, pos) > 0.0 ? -gb_n : gb_n; // turned toward the camera, as the geometric one is
    sn = mat3(fs_rain_inv_view) * sn;
    float len2 = dot(sn, sn);
    if (len2 <= 1.0e-8)
    {
        return lie_z;
    }
    return mix(lie_z, sn.z * inversesqrt(len2), fs_far);
}

// The surface under a pixel (pos: eye space), for the rain and the snow: its agent space position and its geometric
// normal from the neighbouring depths (fs_snow_derivs), facing the camera; none (0) leaves it dry. snow_geo_n is the
// snow's: an alpha masked pixel's vertex normal, the deep layer's mesh normal, or the ground's beside the layer.
void fs_snow_surface(vec3 pos, GBufferInfo gb, out vec3 pos_agent, out vec3 rain_geo_n, out vec3 snow_geo_n, out bool foliage, out bool deep)
{
    vec3 fs_gn = cross(fs_snow_dpdx, fs_snow_dpdy);
    fs_gn = dot(fs_gn, pos) > 0.0 ? -fs_gn : fs_gn; // the eye is at the origin
    fs_gn = mat3(fs_rain_inv_view) * fs_gn;
    float fs_gn_len2 = dot(fs_gn, fs_gn);
    rain_geo_n = fs_gn_len2 > 0.0 ? fs_gn * inversesqrt(fs_gn_len2) : vec3(0.0); // none: stays dry
    pos_agent = (fs_rain_inv_view * vec4(pos, 1.0)).xyz;
    // Lying snow on foliage. Alpha masked pixels (FS_MASK_FLAG: leaves, grass) are thin
    // cards: the depth tangents give the card's plane, vertical for most leaves, and nothing
    // usable at the cut-out edges. Their vertex normal (gb.geoNormal: the PBR geometric channel,
    // the shading normal for legacy) is the canopy's shape, turned to the camera as above.
    // Snow only: the rain's puddles keep the geometric one.
    snow_geo_n = rain_geo_n;
    foliage = abs(gb.gbufferFlag - (GBUFFER_FLAG_HAS_ATMOS - 0.05)) < 0.02 ||
              abs(gb.gbufferFlag - (GBUFFER_FLAG_HAS_PBR - 0.05)) < 0.02;
    if (foliage)
    {
        vec3 fs_fn = dot(gb.geoNormal, pos) > 0.0 ? -gb.geoNormal : gb.geoNormal;
        // a zero normal (none written) keeps the derivative one, as the rain's does
        fs_fn = mat3(fs_rain_inv_view) * fs_fn;
        float fs_fn_len2 = dot(fs_fn, fs_fn);
        snow_geo_n = fs_fn_len2 > 0.0 ? fs_fn * inversesqrt(fs_fn_len2) : rain_geo_n;
    }
    // Deep snow, the layer's pixels: its mesh normal, smooth where the depth's tangents are faceted,
    // as it was written (facing down when seen from below)
    deep = fs_deep_rect.w > 0.0 && fs_deep_snow_mark(gb.gbufferFlag);
    if (deep)
    {
        snow_geo_n = normalize(mat3(fs_rain_inv_view) * gb.geoNormal);
    }
    // beside the layer, inside its square: the ground's normal from the sides away from it (fs_deep_side)
    else if (fs_deep_rect.w > 0.0 && fs_snow_cheap <= 0.0 && !foliage
             && all(lessThanEqual(abs(pos_agent.xy - fs_deep_rect.xy), vec2(fs_deep_rect.z + 1.0))))
    {
        ivec2 fs_p = ivec2(gl_FragCoord.xy);
        ivec2 fs_size = textureSize(depthMap, 0);
        if (fs_deep_near(fs_p, fs_size))
        {
            bool fs_none = false;
            vec3 fs_dx = fs_deep_side(fs_p, ivec2(1, 0), pos, fs_size, fs_none);
            vec3 fs_dy = fs_deep_side(fs_p, ivec2(0, 1), pos, fs_size, fs_none);
            vec3 fs_bn = fs_none ? gb.geoNormal : cross(fs_dx, fs_dy);
            fs_bn = dot(fs_bn, pos) > 0.0 ? -fs_bn : fs_bn;
            fs_bn = mat3(fs_rain_inv_view) * fs_bn;
            float fs_bn_len2 = dot(fs_bn, fs_bn);
            rain_geo_n = fs_bn_len2 > 0.0 ? fs_bn * inversesqrt(fs_bn_len2) : vec3(0.0);
            snow_geo_n = rain_geo_n;
        }
    }
}

// </FS:Trish>
