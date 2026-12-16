// Weather: the weather pass, once per pixel before the lighting (fssnowpass.cpp): the rain's wetness and puddles (with
// their rings and the puddle trails) and the lying snow or sand. Reads the G-buffer and writes only the change, in the
// compact layer fsWeatherLayerF.glsl describes; the G-buffer itself is never written. Pixels with nothing to change
// (dry and bare, or sky) are discarded and keep the cleared 0, which reads as no change. The sun pass and every local
// light pass apply the layer to their own G-buffer reads, so street lamps glint in the puddles and light the snow.

/*[EXTRA_CODE_HERE]*/

out vec4 frag_data[2];

in vec2 vary_fragcoord;

uniform mat4 inv_proj;
uniform vec2 screen_res;

// The rain on the ground (pipeline_bindshaders.cpp fs_bind_rain_ground): both levels 0 when the ground is dry
uniform float fs_rain_wet;      // wet level 0..1
uniform float fs_rain_puddle;   // puddle level 0..1
uniform mat4 fs_rain_inv_view;  // eye space to agent space
uniform float fs_rain_amount;   // rain amount 0..1 for the puddle rings, 0 when not raining
uniform vec2 fs_rain_offset;    // the agent region's global origin modulo FS_RAIN_PERIOD (768 m)
uniform float fs_time;          // seconds, wrapped every 600 s (each ring cell's period divides it: fs_ring_layer)
uniform sampler2D fs_puddle_ripple_map; // puddle trails (fspuddleripples.cpp): r height (m), 0.05 m cells
uniform vec4 fs_puddle_ripple_rect;     // xy the grid corner (agent space), z its side (m), w 1 when bound, else 0
// Puddle trails: the ripple slope's gain on the puddle normal (a few mm over 5 cm cells is a faint tilt alone)
#define FS_PUDDLE_RIPPLE_GAIN 8.0
uniform float fs_snow_on;       // 1 while snow lies and its maps are bound (fsSnowCoverF.glsl)
uniform float fs_snow_cheap;    // 1 in reflection probe captures (fsSnowCoverF.glsl): the ice without its cracks
// Ice on puddles (FSWeatherPuddleIce): how far the puddles have frozen over, 0..1 (fsweather::advanceGround), 0 with
// the setting off or no puddles. Ideas from i-doll's weather work (https://github.com/i-doll/phoenix-firestorm,
// feat/weather), done our own way.
uniform float fs_rain_ice;
// The tint (FSWeatherTint, fssnowpass.cpp from fsweather::weatherTint): fs_tint_cover rgb times the lying cover's colour
// by the share a (a grey tint greys it); fs_tint_puddle a faint film of rgb (linear) on the puddles, at most the share a,
// carried in the layer's cover so every reader shows it (a red tint reddens them). Both 0: nothing changes. Ideas from i-doll's
// weather work (https://github.com/i-doll/phoenix-firestorm, feat/weather), done our own way.
uniform vec4 fs_tint_cover;
uniform vec4 fs_tint_puddle;

GBufferInfo getGBuffer(vec2 screenpos);
float getDepth(vec2 pos_screen);
vec4 getPositionWithDepth(vec2 pos_screen, float depth);
bool isFarDepth(float d); // deferredUtil.glsl
// fsShelterF.glsl
float fs_rain_on_top_or(vec3 pos_agent, vec3 geo_normal, float band_above, float beyond_value);
float fs_rain_beyond(vec3 pos_agent);
// fsDeepSnowUtilF.glsl: the far roof map, beyond the near one
float fs_far_on_top_open(vec3 pos_agent, vec3 geo_normal, float band_above, bool edge_fill, bool thin);
float fs_far_beyond(vec2 xy);
// fsRainNoiseF.glsl
float fs_rain_hash(vec2 p);
float fs_rain_noise(vec2 p, float period);
float fs_ground_pattern(vec2 g);
float fs_puddle_edge(vec2 g, float detail);
float fs_puddle_slope_bias(float nz);
float fs_puddle_share(float f, float th, float edge);
float fs_weather_breakup(vec2 g, float z, float fine);
float fs_ground_gnoise(vec2 p, float period, float salt);
// fsShelterF.glsl: the roof map's texels, for the damp faces under an open top (fs_rain_face_damp)
uniform sampler2D fs_shelter_map;
uniform vec2 fs_shelter_range;
vec2 fs_shelter_uv(vec2 xy);
float fs_shelter_texel_height(ivec2 t);
// fsSnowCoverF.glsl
vec3 fs_weather_step_normal(vec3 geo_n, vec3 gb_n, vec3 pos);
float fs_weather_lie_far(float lie_z, vec3 gb_n, vec3 pos);
void fs_snow_derivs(vec3 pos);
void fs_snow_surface(vec3 pos, GBufferInfo gb, out vec3 pos_agent, out vec3 rain_geo_n, out vec3 snow_geo_n, out bool foliage, out bool deep);
void fs_snow_layer(vec3 pos, vec3 geo_n, float lie_z, bool foliage, bool deep, out vec3 snow_base, out float snow_rough, out vec3 snow_n,
                   out float cover, out float cover_bare, out float ground_pattern);

// The up component the weather's slope decisions take (how much rain stands, how much snow lies): the geometric normal
// from the depths, which is faceted (every triangle of low-poly mesh or terrain its own flat plane, so a threshold on
// it steps at each triangle edge), blended toward the smooth normal the G-buffer holds: the vertex normal on PBR
// surfaces (no normal map in it), the shading normal on legacy ones (a little of it, as it carries the bump map).
// gb_n: the G-buffer's normal of that kind (eye space); pos: eye space; geo_n: agent space, unit (0: none).
float fs_weather_lie_z(vec3 geo_n, vec3 gb_n, vec3 pos, bool pbr)
{
    vec3 sn = dot(gb_n, pos) > 0.0 ? -gb_n : gb_n; // turned toward the camera, as the geometric one is
    sn = mat3(fs_rain_inv_view) * sn;
    float len2 = dot(sn, sn);
    if (len2 <= 1.0e-8 || dot(geo_n, geo_n) <= 0.0)
    {
        return geo_n.z;
    }
    sn *= inversesqrt(len2);
    // Legacy's G-buffer normal is the shading one, normal map and all. Only a difference the size of a mesh's smoothing
    // (under about 15 degrees) is taken: a normal map tilts it further, and an animated one (scrolling water) moved
    // the snow and the puddles every frame. PBR's is the vertex normal, always taken.
    float agree = pbr ? 1.0 : smoothstep(0.95, 0.985, dot(sn, geo_n));
    return mix(geo_n.z, sn.z, (pbr ? 0.75 : 0.4) * agree);
}
// fsWeatherLayerF.glsl
float fs_wx_pack2(float hi, float lo);
vec2 fs_wx_oct_encode(vec3 n);

// Mirrors fsweather::puddleThreshold (indra/newview/fsweathermath.cpp); keep both in step
float fs_puddle_threshold(float level)
{
    return 0.78 - 0.25 * sqrt(clamp(level, 0.0, 1.0));
}

// The rain rings on a puddle. Real rain lands at random: no two spots keep time, drops differ in size, and a light
// shower leaves most of the water still. So each layer below is a lattice of cells, each with its own period (0.6 to
// 1.5 times the layer's), its own phase, and in each period a hashed chance to drop at all, a fresh spot anywhere in the
// cell's middle 80 %, a size, a life and a lean. No clock is shared: a cell's period is a whole fraction of the 600 s
// clock (fs_time wraps there), so the wrap moves nothing, and the cells' periods differ, so they never beat together.
// A ring grows quickly then slows (1 - e^(-2.5 a)), widens and fades as it goes, its height a little stronger on one
// side (the drop's lean) and uneven around it (a second harmonic), and a fainter ring trails inside it. Two layers: many
// small drops on 0.4 m cells and fewer, larger ones on 0.75 m cells, with now and then a big drop in each. Both cell
// sizes divide FS_RAIN_PERIOD (768 m), so the lattices repeat where the region offset wraps. A ring is faded out by
// 1.1 cells from its centre, so the 3 x 3 cells about the pixel hold every ring that can reach it. Deterministic per
// pixel: hashes of the cell and the drop's number, no noise.
// chance: the share of periods that drop (by the rain's amount); r_max, width: a full sized ring's last radius and its
// width at the start (m); big: the chance of a drop half as big again.
vec2 fs_ring_layer(vec2 g, float cell, float cells_per_period, float period, float chance, float r_max, float width,
                   float big, float salt)
{
    vec2 q = g / cell;
    vec2 c0 = floor(q);
    vec2 slope = vec2(0.0);
    for (int y = -1; y <= 1; ++y)
    {
        for (int x = -1; x <= 1; ++x)
        {
            vec2 cl = c0 + vec2(x, y);
            vec2 c = mod(cl, cells_per_period) + salt;
            // the cell's own period, a whole fraction of the 600 s clock, and its phase
            float p = period * (0.6 + 0.9 * fs_rain_hash(c + 19.7));
            float k = max(floor(600.0 / p), 1.0);
            float tt = fs_time * (k / 600.0) + fs_rain_hash(c + 47.1);
            float n = mod(floor(tt), k); // the drop's number: the same either side of the clock's wrap
            float age = fract(tt);
            vec2 dn = c + mod(n, 61.0) * vec2(17.0, 7.0) + 0.37; // this drop's hashes
            if (fs_rain_hash(dn) >= chance)
            {
                continue; // no drop in this cell this period
            }
            float life = 0.55 + 0.4 * fs_rain_hash(dn + 3.1); // of the period
            float a = age / life;
            if (a >= 1.0)
            {
                continue;
            }
            float size = 0.55 + 0.45 * fs_rain_hash(dn + 5.3);
            size *= fs_rain_hash(dn + 9.7) < big ? 1.5 : 1.0;
            vec2 centre = cl + 0.1 + 0.8 * vec2(fs_rain_hash(dn + 11.9), fs_rain_hash(dn + 13.3));
            vec2 delta = (q - centre) * cell; // metres
            float d = length(delta);
            if (d < 1.0e-4)
            {
                continue;
            }
            float r = r_max * size * (1.0 - exp(-2.5 * a)) * 1.0857; // 1 / (1 - e^-2.5): r_max x size at the end
            float w = width * size * (1.0 + 1.5 * a);
            // uneven around the ring: the drop's lean (first harmonic) and a second harmonic, from a hashed direction
            vec2 lean = vec2(fs_rain_hash(dn + 15.7), fs_rain_hash(dn + 17.1)) * 2.0 - 1.0;
            vec2 u = delta / d;
            float uneven = 1.0 + 0.2 * dot(u, lean) + 0.12 * ((u.x * u.x - u.y * u.y) * lean.y + 2.0 * u.x * u.y * lean.x);
            // the last of a big ring's soft edge is faded out before 1.1 cells, so no cell border cuts it
            float fade = (1.0 - a) * (1.0 - a) * size * uneven * (1.0 - smoothstep(0.95, 1.1, d / cell));
            float x1 = (d - r) / w;
            float x2 = (d - 0.6 * r) / (0.8 * w);
            float dh = -2.0 * x1 * exp(-x1 * x1) - 0.9 * smoothstep(0.1, 0.3, a) * x2 * exp(-x2 * x2);
            slope += delta * (dh * fade / d);
        }
    }
    return slope;
}

// Slope (dh/dx, dh/dy) of the rain rings on a puddle at world xy g (agent xy plus fs_rain_offset); amount: the rain's
// 0..1. Drizzle drops in few cells, a downpour in most.
vec2 fs_rain_rings(vec2 g, float amount)
{
    float a = clamp(amount, 0.0, 1.0);
    return fs_ring_layer(g, 0.4, 1920.0, 0.9, mix(0.12, 0.8, a), 0.22, 0.022, 0.05, 0.0)          // FS_RAIN_PERIOD / 0.4 m
         + fs_ring_layer(g, 0.75, 1024.0, 1.6, mix(0.04, 0.3, a), 0.4, 0.032, 0.1, 211.0) * 1.2; // FS_RAIN_PERIOD / 0.75 m
}

// The pixel's footprint on the surface at agent space pos, metres: the pixel's angular size (near the screen's centre)
// times the distance, stretched where the view grazes the surface (the geometric mean of the stretched and the
// unstretched axis). The rings fade out and the puddles' edges widen by it, so they stay clean at a distance and at
// grazing angles without temporal accumulation. geo_n: the geometric normal, agent space, unit.
float fs_rain_footprint(vec3 pos, vec3 geo_n)
{
    vec3 to_eye = fs_rain_inv_view[3].xyz - pos;
    float dist = length(to_eye);
    float pixel = 2.0 * abs(inv_proj[1][1]) / max(screen_res.y, 1.0); // radians per pixel
    float facing = abs(dot(to_eye, geo_n)) / max(dist, 1.0e-4);
    return dist * pixel * inversesqrt(max(facing, 0.05));
}
// A ring is 2 to 7 cm across (fs_rain_rings): faded out from a footprint of 1 cm to 4 cm, before a pixel spans it
#define FS_RAIN_RING_FADE_START 0.01
#define FS_RAIN_RING_FADE_END 0.04
// The puddle pattern's typical slope per metre, twice its mean (the 6 m and 2 m noise): the edge widens to about two
// pixels where its own 0.12 would be narrower
#define FS_PUDDLE_PATTERN_SLOPE 0.35
// The puddle rim's width on the pattern (fs_puddle_share): a thin film, then shallow water, then the mirror
#define FS_PUDDLE_RIM 0.12

// Ice on puddles. Ideas from i-doll's weather work (https://github.com/i-doll/phoenix-firestorm, feat/weather), done our
// own way. In the cold the puddles freeze from their shallow rims inward (fs_puddle_frozen) into a smooth, slightly
// blue-white sheet: plates of ice (cells about 0.38 m across), each tilted a hair so reflections break a little between
// them, faint white crack lines along the plate edges, milky patches. The ice goes out as the cover (fsWeatherLayerF.glsl):
// a dielectric over the puddle, low roughness, so the sun, the probes and the screen-space reflections all shine off it.
// The lines and tilts are footprint filtered: a line widens and dims as a pixel grows (its average kept) and both fade
// out before a pixel spans a plate edge, so nothing aliases without temporal accumulation.
#define FS_ICE_CELL 0.384              // 2000 plates per 768 m, so the plates repeat where fs_rain_offset wraps
#define FS_ICE_CRACK_WIDTH 0.003       // metres, a crack line's half width up close
const vec3 FS_ICE_CLEAR = vec3(0.26, 0.31, 0.37); // clear ice over the wet ground (linear): darker, the ground shows through
const vec3 FS_ICE_MILKY = vec3(0.70, 0.75, 0.82); // bubbly, frosted ice
const vec3 FS_ICE_CRACK = vec3(0.82, 0.86, 0.90); // a crack's broken face
const float FS_ICE_ROUGH_CLEAR = 0.05;
const float FS_ICE_ROUGH_MILKY = 0.14;
const float FS_ICE_ROUGH_CRACK = 0.35;
const float FS_ICE_TILT = 0.012;       // a plate's tilt, at most

// How much of a puddle has frozen: the freeze front at ice x 0.6 - 0.04 against how far the pattern lies above the
// puddle's edge (th + 0.02), so the shallow rims freeze first and at ice 1 all of it; the front's edge widened by the
// footprint like the puddle's own. Twin of fsweather::puddleFrozenAt (edge 0.04); keep both in step.
float fs_puddle_frozen(float pattern, float th, float ice, float edge)
{
    float front = ice * 0.6 - 0.04 - (pattern - th - 0.02);
    return smoothstep(0.0, 0.08, ice) * smoothstep(-0.5 * edge, 0.5 * edge, front);
}

// The ice's look at world xy g: base colour (linear), roughness and its normal's tilt (agent x, y). footprint: the
// pixel's size on the ground (m); rim: 1 at the puddle's edge, 0 well inside it (rims freeze first and whiter).
void fs_ice_look(vec2 g, float footprint, float rim, out vec3 base, out float rough, out vec2 tilt)
{
    // milky patches: value noise on 0.48 m cells (1600 per 768 m), whiter at the rims
    float milk = clamp(0.3 + 0.6 * (fs_rain_noise(g / 0.48, 1600.0) - 0.5) + 0.35 * rim, 0.0, 1.0);
    base = mix(FS_ICE_CLEAR, FS_ICE_MILKY, milk);
    rough = mix(FS_ICE_ROUGH_CLEAR, FS_ICE_ROUGH_MILKY, milk);
    tilt = vec2(0.0);
    float detail = fs_snow_cheap > 0.0 ? 0.0 : 1.0 - smoothstep(0.01, 0.04, footprint);
    if (detail <= 0.0)
    {
        return;
    }
    // the plates: the nearest and second nearest of jittered points on a 3 x 3 neighbourhood of cells
    vec2 q = g / FS_ICE_CELL;
    vec2 c0 = floor(q);
    float d1 = 1.0e9;
    float d2 = 1.0e9;
    vec2 id1 = vec2(0.0);
    for (int y = -1; y <= 1; ++y)
    {
        for (int x = -1; x <= 1; ++x)
        {
            vec2 cl = c0 + vec2(x, y);
            vec2 c = mod(cl, 2000.0);
            vec2 pt = cl + 0.15 + 0.7 * vec2(fs_rain_hash(c + 5.17), fs_rain_hash(c + 8.31));
            float d = length(q - pt);
            if (d < d1)
            {
                d2 = d1;
                d1 = d;
                id1 = c;
            }
            else if (d < d2)
            {
                d2 = d;
            }
        }
    }
    // distance to the plate's edge (m), near enough for a thin line; some edges are cracks, some barely show
    float to_edge = 0.5 * (d2 - d1) * FS_ICE_CELL;
    float strength = smoothstep(0.3, 0.7, fs_rain_noise(g / 0.96, 800.0));
    float width = FS_ICE_CRACK_WIDTH + footprint;
    float crack = clamp(1.0 - to_edge / width, 0.0, 1.0) * (FS_ICE_CRACK_WIDTH / width) * strength * detail;
    base = mix(base, FS_ICE_CRACK, 0.6 * crack);
    rough = mix(rough, FS_ICE_ROUGH_CRACK, crack);
    tilt = (vec2(fs_rain_hash(id1 + 2.71), fs_rain_hash(id1 + 6.13)) * 2.0 - 1.0) * (FS_ICE_TILT * detail);
}

// The upper part of a steep face just under an open top (a cliff's or a ledge's edge, a wall's top, the side of a
// raised road or path prim): the rain on the top runs over the edge, so the face is damp, darker rock or wood, fading
// out over about a metre down from the top, instead of the wetness stopping in a line on the edge. The top: the highest
// of the four roof map texels about the pixel (one of them is the top beside the face). Not under a roof (a roof well
// above the face is its top, too far up), nor on a face turned down. steep: the share the facing leaves out.
float fs_rain_face_damp(vec3 pos, vec3 geo_n, float steep)
{
    if (steep <= 0.0 || fs_rain_wet <= 0.0 || geo_n.z < -0.3 || fs_shelter_range.y <= 0.0 || fs_rain_beyond(pos) >= 1.0)
    {
        return 0.0;
    }
    vec2 size = vec2(textureSize(fs_shelter_map, 0));
    ivec2 b = ivec2(floor(fs_shelter_uv(pos.xy) * size - 0.5));
    float top = max(max(fs_shelter_texel_height(b), fs_shelter_texel_height(b + ivec2(1, 0))),
                    max(fs_shelter_texel_height(b + ivec2(0, 1)), fs_shelter_texel_height(b + ivec2(1, 1))));
    float below = top - pos.z;
    if (top < -1.0e8 || below < -0.05)
    {
        return 0.0; // no top here, or the face stands over every texel (an avatar, a moving object)
    }
    return fs_rain_wet * 0.55 * steep * (1.0 - smoothstep(0.15, 1.0, below)) * smoothstep(-0.3, 0.0, geo_n.z)
           * (1.0 - fs_rain_beyond(pos));
}

// A wobble for the far roof map's fade (m): the puddles fade out over the far map's last 40 m, a straight square edge
// seen from high up; looked up this far off the pixel, the fade's border wanders in lobes of about 10 m. g: agent xy
// plus fs_rain_offset; the warp's lattice as fs_ground_pattern's (32 nodes per 768 m).
vec2 fs_far_fade_warp(vec2 g)
{
    vec2 s = g / 24.0;
    vec2 pw = vec2(2.0 * s.x + s.y, 2.0 * s.y - s.x);
    return 8.0 * vec2(fs_ground_gnoise(pw, 32.0, 151.0), fs_ground_gnoise(pw, 32.0, 167.0));
}

// The rain where it reaches: how wet (water in the pores and a film on top), and puddles standing on exposed flat ground
// inside the roof maps (the near one, then the far one), where the world-fixed noise is above the level's threshold: their share of the pixel, the
// normal they turn the surface to (eye space: up, tilted by the rings while it rains and by the puddle trails) and the
// trails' crest roughening. pos and geo_n in agent space, geo_n the geometric normal.
// ice: the share of the pixel frozen over (fs_puddle_frozen times the puddle), with the ice's colour (linear), roughness
// and normal (eye space); 0 without cold (fs_rain_ice 0). Frozen water has no rain rings and no trail ripples.
// lie_z: the smoothed up component (fs_weather_lie_z) the slope decisions take, so they do not step at triangle edges.
// Where the water stands: the world-fixed puddle field (the ground pattern's round blobs, a fine wandering rim) lowered
// by the slope (fs_puddle_slope_bias), so on a gentle slope the puddles shrink to their middles instead of ending in a
// line; the rim soft (fs_puddle_share), and a damp, darker halo around each puddle that stays while it dries.
// foliage: an alpha masked pixel (leaves, grass, moss and ground cover cards and shells). Water does not stand on a
// card, and stacked shells a few centimetres apart all pass the roof test, so each one became its own smooth mirror
// of the sky: a stack of white sheets with every layer's edge showing. They only get damp: no puddle, halo or ice.
// known_pattern: fs_ground_pattern at this point if the snow already worked it out (fs_snow_layer), else below 0
void fs_pass_rain(vec3 pos, vec3 geo_n, float lie_z, bool foliage, float known_pattern, out float wet, out float puddle, out float crest,
                  out vec3 up_eye, out float ice, out vec3 ice_base, out float ice_rough, out vec3 ice_n)
{
    wet = 0.0;
    puddle = 0.0;
    crest = 0.0;
    up_eye = vec3(0.0, 0.0, 1.0) * mat3(fs_rain_inv_view);
    ice = 0.0;
    ice_base = vec3(0.0);
    ice_rough = 1.0;
    ice_n = up_eye;
    // fs_rain_exposed, with the far roof map's answer beyond the near map (open past both, as before past the near).
    // The top of a wall stays dry: a wide ramp on the smoothed slope, its edge wandering with the world-fixed breakup
    // (only where the ramp is partial, so flat ground and walls skip the noise), never on a face turned down.
    vec2 g = pos.xy + fs_rain_offset;
    float footprint = fs_rain_footprint(pos, geo_n); // the pixel's size on the ground, for the breakup and the puddles' edge
    float lie = lie_z;
    if (lie > 0.12 && lie < 0.73)
    {
        lie += 0.08 * fs_weather_breakup(g, pos.z, 1.0 - smoothstep(0.06, 0.2, footprint));
    }
    float facing = smoothstep(0.2, 0.65, lie) * smoothstep(0.02, 0.15, geo_n.z);
    // a steep face just under an open top is damp from the rain running over the edge (fs_rain_face_damp)
    float damp = foliage ? 0.0 : fs_rain_face_damp(pos, geo_n, 1.0 - facing);
    if (facing <= 0.0)
    {
        wet = damp;
        return;
    }
    float near_beyond = fs_rain_beyond(pos);
    float far_value = near_beyond > 0.0 ? fs_far_on_top_open(pos, geo_n, 0.15, false, true) : 1.0; // FS_RAIN_BAND_ABOVE
    float exposed = facing * fs_rain_on_top_or(pos, geo_n, 0.15, far_value);
    wet = max(fs_rain_wet * exposed, damp);
    if (exposed <= 0.0)
    {
        return;
    }
    if (foliage)
    {
        wet *= 0.35; // a faint sheen, never the smooth wet film of open ground
        return;
    }
    float th = fs_puddle_threshold(fs_rain_puddle);
    float bias = fs_puddle_slope_bias(lie_z);
    // the field is at most 1 (the pattern) plus the fine rim's 0.042: past that no water stands on this slope, nor its
    // damp halo (from th - 0.16)
    if (fs_rain_puddle <= 0.0 || 1.05 + bias <= th - 0.16)
    {
        return;
    }
    // never under cover, nor where no roof map has looked: past the near map the far one carries the puddles out to
    // its own last 40 m, where they fade (with no far map they end at the near map's edge, as before)
    float puddle_beyond = near_beyond > 0.0 ? near_beyond * fs_far_beyond(pos.xy + fs_far_fade_warp(g)) : 0.0; // a wandering fade
    float reach = exposed * (1.0 - puddle_beyond);
    if (reach <= 0.0)
    {
        return;
    }
    // round blobs, no grid (fsRainNoiseF.glsl), lowered on a slope; the snow's patches took the same field here
    float pattern = (known_pattern >= 0.0 ? known_pattern : fs_ground_pattern(g)) + bias;
    // the damp halo: a darker, wetter ring around each puddle, fading out over about 0.4 m, which stays while the
    // ground dries (the puddles outlast the wetness), so a puddle never sits on dry ground with a hard outline
    float halo = smoothstep(th - 0.16, th - 0.02, pattern) * reach * min(fs_rain_puddle * 4.0, 1.0) * 0.85;
    wet = max(wet, halo);
    // the edge widened by the pixel's footprint about its middle (th + 0.02, fsweather::puddleAt's 0.5), so it never
    // turns narrower than about two pixels; up close the soft rim's 0.12
    float edge = max(FS_PUDDLE_RIM, footprint * FS_PUDDLE_PATTERN_SLOPE);
    // the fine wandering rim, only near the edge: well inside or outside it the rim's 0.042 changes nothing
    if (abs(pattern - th - 0.02) < 0.5 * edge + 0.05)
    {
        pattern += fs_puddle_edge(g, 1.0 - smoothstep(0.06, 0.2, footprint));
    }
    float p = fs_puddle_share(pattern, th, edge) * reach;
    if (p <= 0.0)
    {
        return;
    }
    // Ice on puddles (ideas from i-doll's weather work, https://github.com/i-doll/phoenix-firestorm, feat/weather)
    float frozen = fs_rain_ice > 0.0 ? fs_puddle_frozen(pattern, th, fs_rain_ice, edge) : 0.0;
    if (frozen > 0.0)
    {
        vec2 ice_tilt;
        float rim_ice = 1.0 - smoothstep(0.0, 0.12, pattern - th - 0.02); // the shallow rim: whiter
        fs_ice_look(g, footprint, rim_ice, ice_base, ice_rough, ice_tilt);
        ice_n = normalize(vec3(ice_tilt, 1.0)) * mat3(fs_rain_inv_view); // the transpose: agent space to eye space
        ice = frozen * p;
    }
    float liquid = 1.0 - frozen; // what still moves: rings and ripples only on open water

    vec2 slope = vec2(0.0);
    float ring_fade = 1.0 - smoothstep(FS_RAIN_RING_FADE_START, FS_RAIN_RING_FADE_END, footprint);
    if (fs_rain_amount > 0.0 && ring_fade > 0.0 && liquid > 0.0) // past the fade (or on ice) the nine cells' loop is skipped
    {
        // the amount mostly sets how many drops fall (fs_rain_rings); a light shower's rings are a little fainter too
        slope = fs_rain_rings(g, fs_rain_amount) * (0.15 * (0.4 + 0.6 * fs_rain_amount) * ring_fade * liquid);
        // a ring's crest roughens the water a little: the mirror's 0.02 roughness under a tilting ring would otherwise
        // flash single bright pixels up close, which only temporal accumulation would hide
        crest = 0.03 * smoothstep(0.02, 0.12, length(slope));
    }
    // Puddle trails: the ripples tilt the water, a dip opens it to the wet ground, a crest roughens it a little
    vec2 ruv = (pos.xy - fs_puddle_ripple_rect.xy) / max(fs_puddle_ripple_rect.z, 1.0e-3);
    if (fs_puddle_ripple_rect.w > 0.0 && liquid > 0.0 && all(greaterThanEqual(ruv, vec2(0.0))) && all(lessThanEqual(ruv, vec2(1.0))))
    {
        float half_side = 0.5 * fs_puddle_ripple_rect.z;
        vec2 off = abs(pos.xy - fs_puddle_ripple_rect.xy - half_side);
        float fade = (1.0 - smoothstep(half_side - 2.0, half_side, max(off.x, off.y))) * liquid; // frozen: still
        float texel = 1.0 / float(textureSize(fs_puddle_ripple_map, 0).x);
        float h = textureLod(fs_puddle_ripple_map, ruv, 0.0).r;
        float hl = textureLod(fs_puddle_ripple_map, ruv - vec2(texel, 0.0), 0.0).r;
        float hr = textureLod(fs_puddle_ripple_map, ruv + vec2(texel, 0.0), 0.0).r;
        float hd = textureLod(fs_puddle_ripple_map, ruv - vec2(0.0, texel), 0.0).r;
        float hu = textureLod(fs_puddle_ripple_map, ruv + vec2(0.0, texel), 0.0).r;
        slope += vec2(hr - hl, hu - hd) / (2.0 * 0.05) * (FS_PUDDLE_RIPPLE_GAIN * fade);
        p *= 1.0 - smoothstep(0.002, 0.004, -h) * fade; // pushed aside: the wet ground shows
        crest = max(crest, 0.05 * smoothstep(0.001, 0.003, h) * fade);
    }
    up_eye = normalize(vec3(-slope, 1.0)) * mat3(fs_rain_inv_view); // the transpose: agent space to eye space
    puddle = p;
}

void main()
{
    vec2 tc = vary_fragcoord.xy;
    float depth = getDepth(tc);
    if (isFarDepth(depth))
    {
        discard; // sky: no surface, and its position is at infinity (NaN in the maths)
    }
    bool rain = fs_rain_wet > 0.0 || fs_rain_puddle > 0.0;
    bool snow = fs_snow_on > 0.0;
    vec3 pos = getPositionWithDepth(tc, depth).xyz;
    fs_snow_derivs(pos); // the surface's tangents from the neighbouring depths (texel fetches, no screen derivatives)

    GBufferInfo gb = getGBuffer(tc);
    vec3 pos_agent;
    vec3 rain_geo_n;
    vec3 geo_n;
    bool foliage;
    bool deep;
    fs_snow_surface(pos, gb, pos_agent, rain_geo_n, geo_n, foliage, deep);
    // across a small step in the depth (a road prim's edge over the terrain) the flat G-buffer normal, not the step's
    // (fs_weather_step_normal), so the wetness, the puddles and the snow run on over the edge
    if (!foliage && !deep)
    {
        rain_geo_n = fs_weather_step_normal(rain_geo_n, gb.geoNormal, pos);
        geo_n = rain_geo_n;
    }
    // the slope the rain's and the snow's decisions take, smoothed so they do not step at triangle edges; a leaf's
    // vertex normal and the deep layer's mesh normal are smooth already
    float rain_lie_z = fs_weather_lie_z(rain_geo_n, gb.geoNormal, pos, GET_GBUFFER_FLAG(gb.gbufferFlag, GBUFFER_FLAG_HAS_PBR));
    // far off, the smooth normal's alone (fs_weather_lie_far), so the slope decisions do not stripe along the facets
    if (!foliage && !deep)
    {
        rain_lie_z = fs_weather_lie_far(rain_lie_z, gb.geoNormal, pos);
    }
    float snow_lie_z = (foliage || deep) ? geo_n.z : rain_lie_z;

    vec3 snow_base = vec3(0.0);
    float snow_rough = 1.0;
    vec3 snow_n = vec3(0.0, 0.0, 1.0);
    float cover = 0.0;
    float ground_pattern = -1.0; // the patch field, when the snow worked it out at this point (else -1)
    if (snow)
    {
        float cover_bare;
        fs_snow_layer(pos_agent, geo_n, snow_lie_z, foliage, deep, snow_base, snow_rough, snow_n, cover, cover_bare, ground_pattern);
        if (fs_tint_cover.a > 0.0)
        {
            snow_base = mix(snow_base, snow_base * fs_tint_cover.rgb, fs_tint_cover.a); // the tint's colour on the cover
        }
    }
    float wet = 0.0;
    float puddle = 0.0;
    float crest = 0.0;
    vec3 up_eye = vec3(0.0, 0.0, 1.0);
    float ice = 0.0;
    vec3 ice_base = vec3(0.0);
    float ice_rough = 1.0;
    vec3 ice_n = up_eye;
    if (rain && cover < 1.0) // whole cover hides the rain
    {
        fs_pass_rain(pos_agent, rain_geo_n, rain_lie_z, foliage, ground_pattern, wet, puddle, crest, up_eye, ice, ice_base, ice_rough, ice_n);
    }
    // Ice on puddles: frozen water goes out as cover too, under the snow (lying snow covers the ice). The layer has one
    // cover, so the two materials are mixed by their shares: the snow's cover, then the ice on what the snow leaves.
    float ice_c = (1.0 - cover) * ice;
    float cover_all = cover + ice_c;
    vec3 cover_base = snow_base;
    float cover_rough = snow_rough;
    if (ice_c > 0.0)
    {
        cover_base = (snow_base * cover + ice_base * ice_c) / cover_all;
        cover_rough = (snow_rough * cover + ice_rough * ice_c) / cover_all;
    }
    // 1/255 is what the layer holds: anything less changes nothing
    if (cover_all < 0.5 / 255.0 && puddle < 0.5 / 255.0 && wet < 0.5 / 255.0)
    {
        discard;
    }
    // the cover and the puddle turn the normal as one: normalize(mix(n, target, w)), w = 1 - (1 - cover)(1 - puddle)
    vec3 target = snow_n * cover + ice_n * ice_c + up_eye * ((1.0 - cover_all) * puddle);
    float len2 = dot(target, target);
    target = len2 > 1.0e-12 ? target * inversesqrt(len2) : (cover > 0.0 ? snow_n : (ice_c > 0.0 ? ice_n : up_eye));
    // the tint's film on the open water: a small share of cover in its colour, smooth as the water, facing up as the
    // puddle already turns the normal
    float film = fs_tint_puddle.a * puddle * (1.0 - cover_all);
    if (film > 0.0)
    {
        cover_base = (cover_base * cover_all + fs_tint_puddle.rgb * film) / (cover_all + film);
        cover_rough = (cover_rough * cover_all + 0.05 * film) / (cover_all + film);
        cover_all += film;
    }
    frag_data[0] = vec4(cover_base, cover_rough);
    frag_data[1] = vec4(fs_wx_oct_encode(target), fs_wx_pack2(cover_all, puddle), fs_wx_pack2(wet, crest / 0.05));
}
