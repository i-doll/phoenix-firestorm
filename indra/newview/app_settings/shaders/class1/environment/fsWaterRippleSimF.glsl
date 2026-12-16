// Interactive water ripples (FSRenderWaterRipples): one step of the wave simulation, one fragment
// per grid cell (fswaterripples.cpp). The grid follows the camera in whole cells; the shift says
// where each cell was in the previous map, and cells that come in from outside start flat.
//
// The sources (avatars and moving objects crossing the water plane) are capsules from where they
// were at the last step to where they are, so a fast mover leaves a continuous wake at any frame
// rate. They push the surface as an impulse, and a damped wave equation carries it outward.
//
// With the region wind (FSRenderWindEffects), each step also pushes a faint noise into the
// surface: fine noise under larger gust patches, world anchored and carried downwind, which the
// wave equation turns into moving catspaw ripples. The push is sized to the damping, so it
// settles instead of building up. The surface current that carries everything downwind is a
// moving frame (fswaterripples.cpp), not a resample; only the foam goes a little faster.
//
// With FS_WATER_RIPPLE_OBSTACLES (FSRenderWaterRippleObstacles), the obstacle mask
// (fsWaterObstacleF.glsl) marks the cells where something solid stands in the water: posts,
// hulls, rocks, the shore. Those cells take no part: their neighbours read their own height
// instead of an obstacle's (a mirror), so waves reflect off obstacles and bend through the gaps
// between them. Each cell keeps its obstacle flag in alpha for its neighbours' next step, so the
// mask costs one read per cell. Shallow water over terrain calms the ripples before the shore, and
// in a surface current the downstream sides of obstacles shed a faint alternating wake while the
// upstream sides gather a touch of foam.
//
// The water line (FSRenderWaterRippleWaterline): the water laps against still obstacles, even in
// still air with nobody about. Laps are separate events at random: lap spots sit on a jittered
// world anchored lattice (about half a metre apart), and each spot's time is cut into slots of its
// own length; in each slot a hash of the spot and the slot says whether it laps, when, how hard
// and which way up. A lap is a short, smooth push (most of a second) on the edge cells
// within about 0.45 m of the spot, shaped so it adds no water and leaves none moving, and the wave
// equation carries it off as a little ring or arc about 0.8 m from crest to crest. Spots and
// slots never line up, so there is no beat to see and no two posts move together. Edges facing
// into the surface current lap more often and harder, edges in its lee less (the wake handles
// that side); in still air every side laps alike.
// The rings ride the current like every other ripple (the grid is in the water's frame). It comes
// from the neighbour flags already read: no extra fetch, and only the edge cells do the work. The
// obstacle flags kept in alpha also give the water shader the edge itself (fsWaterRipplesF.glsl),
// for the faint line where the water touches.

#define FS_RIPPLE_MAX_SOURCES 64 // MAX_SOURCES in fswaterripples.cpp
// Kept per step by an open cell beside an obstacle, on top of the damping. A post or a hull
// scatters and soaks up some of each wave rather than mirroring all of it; with a perfect mirror
// the rings bounced to and fro between objects a little apart (the posts of a pier, a moored
// boat) and the water between them churned on. A ring passing by loses a few percent.
#define FS_RIPPLE_EDGE_KEEP 0.985

out vec4 frag_color;

uniform sampler2D fs_ripple_prev; // r height (m), g height a step earlier, b foam
uniform vec2 fs_ripple_shift;     // whole cells the grid moved since fs_ripple_prev was written
uniform vec4 fs_ripple_sim;       // x (speed * step / cell)^2, y kept per step, z foam kept per step, w foam gain (0 = none)
uniform vec2 fs_ripple_cell;      // x cell size in metres, y cells across
uniform int fs_ripple_count;      // sources splatted in this step
uniform vec4 fs_ripple_seg[FS_RIPPLE_MAX_SOURCES]; // capsule axis: xy its start, zw from there to its end, in cells
// x radius in cells, y height added at the centre (m), z 1 / the axis's squared length, w 1 / the squared radius
uniform vec4 fs_ripple_src[FS_RIPPLE_MAX_SOURCES];
uniform vec4 fs_ripple_wind;      // x wind push per step (m, 0 = no wind), y gusts (0 to 1), zw foam's extra drift (cells per step)
uniform vec4 fs_ripple_wind_o1;   // noise coordinates at the grid's corner: xy fine layer 1, zw fine layer 2
uniform vec4 fs_ripple_wind_o2;   // xy gust patch noise coordinates at the corner, z fine layer 1 weight, w fine layer 2 weight
uniform vec3 fs_ripple_wind_s;    // noise cells per grid cell: fine layer 1, fine layer 2, gust patches
#ifdef FS_WATER_RIPPLE_OBSTACLES
uniform sampler2D fs_ripple_obst_map; // fsWaterObstacleF.glsl: r inside distance, g outside distance, b water depth (m), a 0 on a water line
uniform vec4 fs_ripple_obst;      // xy added to a cell centre for its mask texel, z damping per step in the shallows, w 1 with a mask
uniform vec4 fs_ripple_wake;      // xy surface current direction, z wake push per step (m, 0 = none), w upstream foam (0 = none)
uniform vec2 fs_ripple_wake_osc;  // the shedding's sin(phase) and sin(2 phase)
uniform vec4 fs_ripple_waterline; // x push per step at a lap's peak (m, 0 = off), y this step's time (s), z mean slot (s), w a lap's length (s)
uniform vec4 fs_ripple_waterline_o; // xy the lap spot lattice's coordinates at the grid's corner, z lattice cells per grid cell, w a lap's reach (lattice cells)
uniform vec4 fs_ripple_waterline_f; // xy surface current direction times how much it counts (0 to 1, 0 in still air), z chance of a lap per slot
uniform vec4 fs_ripple_waterline_g; // facing into the current: x extra chance, z extra strength; facing away: y chance taken off, w strength taken off
#endif
// <FS:Trish> Weather: rain rings (FS_WATER_RIPPLE_RAIN, fswaterripples.cpp). Each step every cell
// may take a raindrop, hashed from the cell and the step, at a rate that varies in patches; a drop is a
// crater with a low lip, 0.8 to 1.5 cells across by its size (mostly small, now and then big), around a
// random spot in its cell, so each cell sums the drops of the 3x3 cells around it (none from further
// reaches it). A drop is skipped when the roof map (fsShelterF.glsl) has a surface over
// its spot higher than fs_ripple_rain.z, and when its spot is beyond the map: cover is never assumed
// away. The CPU sends no rain (x = 0) without a map.
#ifdef FS_WATER_RIPPLE_RAIN
uniform vec4 fs_ripple_rain;      // x a drop's chance per cell and step (0 = no rain), y push at its centre (m), z highest open surface (agent z: water + 0.5 m)
uniform vec3 fs_ripple_rain_o;    // xy the grid's corner in agent space (the water's frame), z cell size (m)
uniform int fs_ripple_rain_seed;  // a new one each step
vec2 fs_shelter_uv(vec2 xy);      // fsShelterF.glsl
float fs_surface_height(vec2 xy); // fsShelterF.glsl: -1e9 for no surface
#endif
// </FS:Trish>
// <FS:Trish> Weather: puddle trails (FS_WATER_RIPPLE_PUDDLE, fspuddleripples.cpp). The same simulation on a fine grid
// around the camera, over the rain's puddles instead of open water. A cell outside the roof map, or where
// the puddle pattern (fsSnowPassF.glsl fs_pass_rain) is under the middle of the lighting pass's edge, is a
// wall. A cell keeps its surface height (fsShelterF.glsl) in alpha, -1e9 for a wall, and a neighbour more
// than 1 cm above or below, or a wall, mirrors it, so ripples stay on their own puddle and step. A source
// splats only on the cells near its own height. No wind, foam, obstacles or rain: their uniforms stay 0.
#ifdef FS_WATER_RIPPLE_PUDDLE
uniform vec2 fs_ripple_src_z[FS_RIPPLE_MAX_SOURCES]; // x the source's underside (agent z), y how far above it a surface still takes it (m)
uniform vec3 fs_puddle_o;         // xy the grid's corner in agent space, z cell size (m)
uniform vec2 fs_puddle_g;         // xy the grid's corner in puddle pattern coordinates (agent + the rain offset)
uniform float fs_puddle_th;       // fs_puddle_threshold(the puddle level)
vec2 fs_shelter_uv(vec2 xy);      // fsShelterF.glsl
float fs_surface_height(vec2 xy); // fsShelterF.glsl: -1e9 for no surface
float fs_ground_pattern(vec2 g); // fsRainNoiseF.glsl
float fs_puddle_edge(vec2 g, float detail); // fsRainNoiseF.glsl: the puddles' fine rim
#endif
// </FS:Trish>

// Whatever the driver or a bad frame left there, the simulation never carries a NaN or a runaway
float fsRippleSafe(float v)
{
    return (isnan(v) || isinf(v)) ? 0.0 : clamp(v, -4.0, 4.0);
}

vec4 fsRippleCell(ivec2 c, int res)
{
    if (any(lessThan(c, ivec2(0))) || any(greaterThanEqual(c, ivec2(res))))
    {
        return vec4(0.0); // outside the previous grid: flat, still water
    }
    return texelFetch(fs_ripple_prev, c, 0);
}

// Gradient noise, about -0.7 to 0.7, repeating every 256 cells (wrapNoise in fswaterripples.cpp).
// Little of it is slow and broad, so the push hardly lifts or sinks whole areas.
vec2 fsRippleWindGrad(ivec2 i)
{
    uvec2 u = uvec2(i & ivec2(255));
    uint h = (u.x * 0x8da6b343u) ^ (u.y * 0xd8163841u);
    h ^= h >> 16u;
    h *= 0x7feb352du;
    h ^= h >> 15u;
    h *= 0x846ca68bu;
    h ^= h >> 16u;
    return vec2(float(h & 0xffffu), float(h >> 16u)) * (1.0 / 32768.0) - 1.0;
}

float fsRippleWindNoise(vec2 p)
{
    vec2 c = floor(p);
    vec2 f = p - c;
    ivec2 i = ivec2(c);
    vec2 u = f * f * (3.0 - 2.0 * f);
    float a = dot(fsRippleWindGrad(i), f);
    float b = dot(fsRippleWindGrad(i + ivec2(1, 0)), f - vec2(1.0, 0.0));
    float d = dot(fsRippleWindGrad(i + ivec2(0, 1)), f - vec2(0.0, 1.0));
    float e = dot(fsRippleWindGrad(i + ivec2(1, 1)), f - vec2(1.0, 1.0));
    return mix(mix(a, b, u.x), mix(d, e, u.x), u.y);
}

#if defined(FS_WATER_RIPPLE_OBSTACLES) || defined(FS_WATER_RIPPLE_RAIN) // <FS:Trish/> Weather: the rain hashes too
uint fsRippleMix(uint h)
{
    h ^= h >> 16u;
    h *= 0x7feb352du;
    h ^= h >> 15u;
    h *= 0x846ca68bu;
    h ^= h >> 16u;
    return h;
}
#endif

#ifdef FS_WATER_RIPPLE_OBSTACLES

// 32 random bits for a lap spot (its lattice node, wrapped like the noise) and one of its slots
uint fsRippleLapHash(ivec2 node, int slot)
{
    uvec2 u = uvec2(node & ivec2(255));
    return fsRippleMix((u.x * 0x8da6b343u) ^ (u.y * 0xd8163841u) ^ (uint(slot) * 0xcb1ab31fu));
}

// The laps reaching an edge cell at p (in cells), before the push: the sum over the lap spots
// around it, each a smooth patch along the edge times its lap's shape in time.
// facing the way out of the obstacles beside the cell (unit length, or zero between two)
float fsRippleLap(vec2 p, vec2 facing)
{
    float face = dot(facing, fs_ripple_waterline_f.xy); // below 0 facing into the current
    float into = max(-face, 0.0);
    float away = max(face, 0.0);
    float chance = clamp(fs_ripple_waterline_f.z * (1.0 + fs_ripple_waterline_g.x * into) * (1.0 - fs_ripple_waterline_g.y * away), 0.0, 0.95);
    float gain = max(1.0 + fs_ripple_waterline_g.z * into - fs_ripple_waterline_g.w * away, 0.0);
    if (chance <= 0.0 || gain <= 0.0)
    {
        return 0.0;
    }

    vec2 q = fs_ripple_waterline_o.xy + p * fs_ripple_waterline_o.z; // world anchored, in lattice cells
    ivec2 base = ivec2(floor(q));
    float reach = 1.0 / max(fs_ripple_waterline_o.w * fs_ripple_waterline_o.w, 1e-4);
    float t = fs_ripple_waterline.y;
    float slot_mean = max(fs_ripple_waterline.z, 1e-2);
    float lap = 0.0;
    float weight = 0.0;
    for (int j = -1; j <= 1; ++j)
    {
        for (int i = -1; i <= 1; ++i)
        {
            ivec2 node = base + ivec2(i, j);
            // The spot: somewhere in the middle half of its lattice cell
            uint h0 = fsRippleLapHash(node, 0x3c6ef372);
            vec2 spot = vec2(node) + 0.25 + 0.5 * vec2(float(h0 & 0xffffu), float(h0 >> 16u)) * (1.0 / 65536.0);
            vec2 d = q - spot;
            float d2 = dot(d, d) * reach;
            if (d2 >= 1.0)
            {
                continue;
            }
            float w = 1.0 - d2;
            w *= w;
            weight += w;
            // The spot's own slot length (0.7 to 1.3 times the mean) and offset, so no two keep time
            uint h1 = fsRippleMix(h0 ^ 0x68e31da4u);
            float slot = slot_mean * (0.7 + 0.6 * float(h1 & 0xffffu) * (1.0 / 65536.0));
            float tt = t / slot + float(h1 >> 16u) * (1.0 / 65536.0);
            float k0 = floor(tt);
            float span = clamp(fs_ripple_waterline.w / slot, 1e-3, 1.0);
            // A lap starts anywhere in its slot, so the one before may still be running
            for (int back = 0; back < 2; ++back)
            {
                float k = k0 - float(back);
                uint hk = fsRippleLapHash(node, int(k) + 1);
                if ((float(hk & 0xffu) + 0.5) * (1.0 / 256.0) >= chance)
                {
                    continue;
                }
                float tau = (tt - k - float((hk >> 8u) & 0xffu) * (1.0 / 256.0)) / span;
                if (tau <= 0.0 || tau >= 1.0)
                {
                    continue;
                }
                // Minus the second derivative of sin^4: up in the middle, down either side, so
                // the lap adds no water and leaves none moving; only the ring it launches stays
                float s = sin(3.14159265 * tau);
                s *= s;
                float shape = 4.0 * s * s - 3.0 * s;
                // Mostly small, now and then a bigger one; either way up
                float u = float((hk >> 16u) & 0xffu) * (1.0 / 256.0);
                float size = 0.5 + 0.5 * u * u * u;
                lap += w * shape * size * (((hk >> 24u) & 1u) != 0u ? 1.0 : -1.0);
            }
        }
    }
    // Where spots overlap, a pile of laps at once would only spike the edge, and spots lapping
    // opposite ways at once tore the edge between them: share it out by the spots' weight
    return clamp(lap * gain / max(weight, 1.0), -1.0, 1.0);
}
#endif

// <FS:Trish> Weather: the raindrops' push at a cell centre p (in cells) of cell
#ifdef FS_WATER_RIPPLE_RAIN
float fsRippleRain(ivec2 cell, vec2 p)
{
    float push = 0.0;
    uint seed = uint(fs_ripple_rain_seed) * 0xcb1ab31fu;
    // Rain is not even: blocks of 8 x 8 cells each take 0.35 to 1.65 times the mean rate, drawn again about once a
    // second (every 64 steps), so the drops gather and thin in patches instead of peppering the water evenly
    uint slow = (uint(fs_ripple_rain_seed) >> 6u) * 0x9e3779b9u;
    for (int j = -1; j <= 1; ++j)
    {
        for (int i = -1; i <= 1; ++i)
        {
            ivec2 c = cell + ivec2(i, j);
            ivec2 blk = c >> 3;
            uint hb = fsRippleMix((uint(blk.x) * 0x8da6b343u) ^ (uint(blk.y) * 0xd8163841u) ^ slow);
            float chance = min(fs_ripple_rain.x * (0.35 + 1.3 * float(hb & 0xffffu) * (1.0 / 65535.0)), 0.95);
            uint h = fsRippleMix((uint(c.x) * 0x8da6b343u) ^ (uint(c.y) * 0xd8163841u) ^ seed);
            if (float(h >> 8u) * (1.0 / 16777216.0) >= chance)
            {
                continue; // no drop in that cell this step
            }
            // Its size: mostly small, now and then a big one (0.55 to 2.35, a mean of 1); bigger drops reach wider,
            // 0.8 to 1.5 cells
            float u = float(h & 0xffu) * (1.0 / 255.0);
            float size = 0.55 + 1.8 * u * u * u;
            float reach = mix(0.8, 1.5, (size - 0.55) / 1.8);
            // Its spot anywhere in its cell: at most 1.5 cells from any cell centre in the 3x3
            uint h2 = fsRippleMix(h ^ 0x68e31da4u);
            vec2 spot = vec2(c) + vec2(float(h2 & 0xffffu), float(h2 >> 16u)) * (1.0 / 65536.0);
            vec2 d = p - spot;
            float d2 = dot(d, d) / (reach * reach);
            if (d2 >= 1.0)
            {
                continue;
            }
            // Under cover, or beyond the roof map: no drop
            vec2 xy = fs_ripple_rain_o.xy + spot * fs_ripple_rain_o.z;
            vec2 uv = fs_shelter_uv(xy);
            if (any(lessThan(uv, vec2(0.0))) || any(greaterThanEqual(uv, vec2(1.0))) ||
                fs_surface_height(xy) > fs_ripple_rain.z)
            {
                continue;
            }
            // a crater with a low lip around it, so the wave equation sends out a crest and a trough, not one even ring
            float w = 1.0 - d2;
            push += w * w * (1.0 - 1.4 * d2) * size * 1.5; // 1.5: the lip takes back about a third of the dip
        }
    }
    return push * fs_ripple_rain.y;
}
#endif
// </FS:Trish>

// The wind's push at a cell centre p (in cells), before its strength: fine ripples, strongest in
// the gust patches, which cover more of the water in a gust
float fsRippleWind(vec2 p)
{
    float fine = 0.0;
    if (fs_ripple_wind_o2.z > 0.0)
    {
        fine += fs_ripple_wind_o2.z * fsRippleWindNoise(fs_ripple_wind_o1.xy + p * fs_ripple_wind_s.x);
    }
    if (fs_ripple_wind_o2.w > 0.0)
    {
        fine += fs_ripple_wind_o2.w * fsRippleWindNoise(fs_ripple_wind_o1.zw + p * fs_ripple_wind_s.y);
    }
    float gust_patch = fsRippleWindNoise(fs_ripple_wind_o2.xy + p * fs_ripple_wind_s.z) * 0.5 + 0.5;
    float lo = 0.55 - 0.3 * clamp(fs_ripple_wind.y, 0.0, 1.0);
    return fine * (0.15 + 0.85 * smoothstep(lo, lo + 0.3, gust_patch));
}

void main()
{
    int res = int(fs_ripple_cell.y + 0.5);
    ivec2 cell = ivec2(gl_FragCoord.xy);
    ivec2 at = cell + ivec2(fs_ripple_shift);

    vec4 here = fsRippleCell(at, res);
    float h = fsRippleSafe(here.r);
    float h_prev = fsRippleSafe(here.g);
    vec4 cl = fsRippleCell(at - ivec2(1, 0), res);
    vec4 cr = fsRippleCell(at + ivec2(1, 0), res);
    vec4 cd = fsRippleCell(at - ivec2(0, 1), res);
    vec4 cu = fsRippleCell(at + ivec2(0, 1), res);
    float hl = fsRippleSafe(cl.r);
    float hr = fsRippleSafe(cr.r);
    float hd = fsRippleSafe(cd.r);
    float hu = fsRippleSafe(cu.r);
    vec2 p = vec2(cell) + 0.5;

    // <FS:Trish> Weather: the puddle trails
#ifdef FS_WATER_RIPPLE_PUDDLE
    // A wall outside the roof map, off the puddles, or with no surface under it
    vec2 xy = fs_puddle_o.xy + p * fs_puddle_o.z;
    vec2 uv = fs_shelter_uv(xy);
    if (any(lessThan(uv, vec2(0.0))) || any(greaterThanEqual(uv, vec2(1.0))))
    {
        frag_color = vec4(0.0, 0.0, 0.0, -1e9);
        return;
    }
    vec2 g = fs_puddle_g + p * fs_puddle_o.z;
    float pattern = fs_ground_pattern(g) + fs_puddle_edge(g, 1.0); // the rim the lighting pass draws up close
    float s = fs_surface_height(xy);
    if (pattern < fs_puddle_th + 0.02 || s < -1e8)
    {
        frag_color = vec4(0.0, 0.0, 0.0, -1e9);
        return;
    }
    // A step or a wall beside this cell mirrors it, as an obstacle does (a wall keeps -1e9)
    hl = mix(hl, h, abs(cl.a - s) > 0.01 ? 1.0 : 0.0);
    hr = mix(hr, h, abs(cr.a - s) > 0.01 ? 1.0 : 0.0);
    hd = mix(hd, h, abs(cd.a - s) > 0.01 ? 1.0 : 0.0);
    hu = mix(hu, h, abs(cu.a - s) > 0.01 ? 1.0 : 0.0);
#endif
    // </FS:Trish>

#ifdef FS_WATER_RIPPLE_OBSTACLES
    // This cell from the mask (it is world anchored; the grid moves with the water), the
    // neighbours from the flags they kept last step (written as 0 or 1; a NaN reads as water)
    bool solid = false;
    float shallow = 0.0;
    vec2 mask_pos = p + fs_ripple_obst.xy; // world anchored, in cells
    if (fs_ripple_obst.w > 0.0)
    {
        ivec2 m = ivec2(floor(mask_pos));
        if (all(greaterThanEqual(m, ivec2(0))) && all(lessThan(m, textureSize(fs_ripple_obst_map, 0))))
        {
            vec4 o = texelFetch(fs_ripple_obst_map, m, 0);
            solid = o.r < o.g || o.a < 0.5; // inside a closed solid, or where a surface crosses the water line
            float fade = 1.0 - smoothstep(0.0, 1.0, o.b);
            shallow = isnan(fade) ? 0.0 : fade;
        }
    }
    float sl = cl.a > 0.5 ? 1.0 : 0.0;
    float sr = cr.a > 0.5 ? 1.0 : 0.0;
    float sd = cd.a > 0.5 ? 1.0 : 0.0;
    float su = cu.a > 0.5 ? 1.0 : 0.0;
    if (solid)
    {
        // Out of the simulation. The height kept here is only for the water shader's slope (the
        // mean of the open neighbours, so the surface doesn't step at the obstacle's edge); no
        // neighbour reads it.
        float open = 4.0 - (sl + sr + sd + su);
        float mean = open > 0.0 ? (hl * (1.0 - sl) + hr * (1.0 - sr) + hd * (1.0 - sd) + hu * (1.0 - su)) / open : 0.0;
        mean = fsRippleSafe(mean);
        frag_color = vec4(mean, mean, 0.0, 1.0);
        return;
    }
    // A reflecting edge: an obstacle neighbour mirrors this cell
    hl = mix(hl, h, sl);
    hr = mix(hr, h, sr);
    hd = mix(hd, h, sd);
    hu = mix(hu, h, su);
    // Facing out of the obstacles beside this cell (zero in open water)
    vec2 out_dir = vec2(sl - sr, sd - su);
    float down_stream = 0.0;
    if (fs_ripple_wake.z > 0.0 || fs_ripple_wake.w > 0.0)
    {
        if (dot(out_dir, out_dir) > 0.0)
        {
            out_dir = normalize(out_dir);
            down_stream = dot(out_dir, fs_ripple_wake.xy);
        }
    }
#endif

    // Sources: a smooth bump along each capsule, added to the height but not to the height a step
    // earlier, so it moves the surface (an impulse) and the wave equation spreads it as rings
    int count = min(fs_ripple_count, FS_RIPPLE_MAX_SOURCES);
    for (int i = 0; i < count; ++i)
    {
        vec4 seg = fs_ripple_seg[i];
        vec4 src = fs_ripple_src[i];
        // <FS:Trish> Weather: the puddle trails
#ifdef FS_WATER_RIPPLE_PUDDLE
        // Only on surfaces from 0.3 m under the source's underside to its allowance above it
        vec2 z = fs_ripple_src_z[i];
        if (s < z.x - 0.3 || s > z.x + z.y)
        {
            continue;
        }
#endif
        // </FS:Trish>
        // The axis and the reciprocals of its squared length and of the squared radius come per
        // source from the CPU (fswaterripples.cpp); the distance stays squared, as the bump wants it
        vec2 ap = p - seg.xy;
        float t = clamp(dot(ap, seg.zw) * src.z, 0.0, 1.0);
        vec2 off = ap - seg.zw * t;
        float d2 = dot(off, off) * src.w;
        if (d2 < 1.0)
        {
            float w = 1.0 - d2;
            h += src.y * w * w;
        }
    }

    // The wind: pushed the same way, every step
    if (fs_ripple_wind.x > 0.0)
    {
        h += fs_ripple_wind.x * fsRippleWind(p);
    }

    // <FS:Trish> Weather: the rain, likewise
#ifdef FS_WATER_RIPPLE_RAIN
    if (fs_ripple_rain.x > 0.0)
    {
        h += fsRippleRain(cell, p);
    }
#endif
    // </FS:Trish>

#ifdef FS_WATER_RIPPLE_OBSTACLES
    // The current sheds a wake off the downstream side of an obstacle: the two flanks oscillate in
    // turn (vortices shed from alternate sides), with a weaker beat at twice the rate straight
    // behind. It averages out to nothing, so it never lifts or sinks the water.
    if (fs_ripple_wake.z > 0.0 && down_stream > -0.3)
    {
        float side = out_dir.x * fs_ripple_wake.y - out_dir.y * fs_ripple_wake.x;
        float weight = (down_stream + 0.3) / 1.3;
        h += fs_ripple_wake.z * weight * (side * fs_ripple_wake_osc.x + 0.3 * fs_ripple_wake_osc.y);
    }

    // The water line: an open cell with obstacles beside it takes the laps of the spots near it
    // (fsRippleLap). Each lap is a smooth patch of edge pushed for a moment, which the wave
    // equation sends off as a ring or arc; it adds no water, so nothing builds up, and the damping
    // fades the rings out over a metre or two.
    if (fs_ripple_waterline.x > 0.0 && sl + sr + sd + su > 0.0)
    {
        vec2 facing = vec2(sl - sr, sd - su);
        facing = dot(facing, facing) > 0.0 ? normalize(facing) : vec2(0.0);
        h += fs_ripple_waterline.x * fsRippleLap(p, facing);
    }
#endif

    // Damped wave equation. Near the grid's edges the waves are absorbed (a sponge), so they
    // don't bounce back off the edge into view.
    float edge = float(min(min(cell.x, cell.y), min(res - 1 - cell.x, res - 1 - cell.y)));
    float keep = fs_ripple_sim.y * mix(0.9, 1.0, smoothstep(0.0, float(res) * 0.06, edge));
#ifdef FS_WATER_RIPPLE_OBSTACLES
    // Shallow water over terrain calms the ripples before they reach the shore
    keep *= 1.0 - fs_ripple_obst.z * shallow;
    if (sl + sr + sd + su > 0.0)
    {
        keep *= FS_RIPPLE_EDGE_KEEP;
    }
#endif
    float lap = hl + hr + hd + hu - 4.0 * h;
    float h_new = fsRippleSafe((2.0 * h - h_prev + fs_ripple_sim.x * lap) * keep);
    // <FS:Trish> Weather: the puddle trails
#ifdef FS_WATER_RIPPLE_PUDDLE
    frag_color = vec4(h_new, h, 0.0, s); // no foam; the surface height for the neighbours' next step
    return;
#endif
    // </FS:Trish>

    // Churned water: where the surface is steep it turns white, and the foam lingers and fades
    float foam_was = here.b;
    if (fs_ripple_sim.w > 0.0 && (fs_ripple_wind.z != 0.0 || fs_ripple_wind.w != 0.0))
    {
        // Foam rides on top and the wind pushes it on a little: read it from a fraction of a
        // cell upwind, blending the four cells around
        vec2 from = vec2(at) - fs_ripple_wind.zw;
        vec2 base = floor(from);
        vec2 f = from - base;
        ivec2 b = ivec2(base);
        float f00 = fsRippleSafe(fsRippleCell(b, res).b);
        float f10 = fsRippleSafe(fsRippleCell(b + ivec2(1, 0), res).b);
        float f01 = fsRippleSafe(fsRippleCell(b + ivec2(0, 1), res).b);
        float f11 = fsRippleSafe(fsRippleCell(b + ivec2(1, 1), res).b);
        foam_was = mix(mix(f00, f10, f.x), mix(f01, f11, f.x), f.y);
    }
    float foam = fsRippleSafe(foam_was) * fs_ripple_sim.z;
    if (fs_ripple_sim.w > 0.0)
    {
        vec2 grad = vec2(hr - hl, hu - hd) / (2.0 * max(fs_ripple_cell.x, 1e-3));
        float churn = length(grad) * fs_ripple_sim.w;
        foam = max(foam, smoothstep(0.5, 1.0, churn));
#ifdef FS_WATER_RIPPLE_OBSTACLES
        // The current piles up against the upstream side of an obstacle
        if (fs_ripple_wake.w > 0.0 && down_stream < -0.3)
        {
            foam = max(foam, fs_ripple_wake.w * (-down_stream - 0.3) / 0.7);
        }
#endif
    }
    else
    {
        foam = 0.0;
    }

    frag_color = vec4(h_new, h, clamp(foam, 0.0, 1.0), 0.0); // alpha 0: open water
}
