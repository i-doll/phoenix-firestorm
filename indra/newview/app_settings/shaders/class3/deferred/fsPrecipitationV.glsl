// Weather: rain and snow, one quad per drop, drawn instanced by fsprecipitation.cpp with no per
// drop data. Each instance hashes to a fixed spot in a box of fs_box metres tiled over the world;
// the copy of the tile around the camera is drawn, so drops stay put in the world (parallax) as
// the camera moves. A drop falls at its own speed and is carried by the wind's drift.
//
// The cheap culls (box faces, lens, frustum, too faint) come first; the shelter test runs only for
// drops that pass them, here rather than per pixel: one read of the lee map (fs_shelter_lee, baked
// per map texel by fsShelterLeeF.glsl), or without it the walk (fs_sheltered_slanted, fsShelterF.glsl,
// 50 to 80 texel reads). A culled or sheltered drop collapses outside the clip volume.
//
// Dust (fs_snow 2): fine motes and a few thin wisps, carried by the wind's drift as snow is, settling slowly and
// tumbling in wide loops, thinning out with height above the ground; the wisps are streaks along the wind, only
// in a wind. Its shelter is snow's (the slow slant and its lee map).
// Sleet (3): about half rain streaks, half small wet flakes falling faster than snow with little flutter.
// Hail (4): small white pellets falling fast, drawn as short streaks; where they land each splash spot throws one
// pellet bouncing once (splash()). Drizzle (5): many fine short faint drops, slow, with snow's slant and lee.
// Breath (fs_splash 2): soft puffs of vapour at avatars' mouths, placed on the CPU (fs_puffs, fsprecipitation.cpp).
// Blowing snow or sand (fs_splash 3): fine grains skimming the lying cover along a strong wind (blow()).
// Debris (FSWeatherDebris): falling leaves (fs_splash 4, leaf()) and tumbleweeds (5, tumbleweed()), from the instance
// alone like the drops. FSWeatherFallSpeed and FSWeatherFlutter: fs_fall y scales the fall speed, z adds a flutter to every drop or flake.
// Ideas from i-doll's weather work (https://github.com/i-doll/phoenix-firestorm, feat/weather), done our own way.

/*[EXTRA_CODE_HERE]*/

in vec3 position;   // quad corner: x across, y along the streak, each -1 or 1

out vec2 vary_quad;     // the corner, interpolated
out vec3 vary_pos;      // view space
out float vary_alpha;   // opacity at the drop's core
out float vary_pixels;  // snow: the flake's width on screen, pixels (0 for rain and splashes); debris: the light on
                        // its face, 0..1
out float vary_hash;    // snow: the flake's own random number in [0, 1), its crystal's turn; dust: 1 a wisp, 0 a mote;
                        // sleet: 1 a wet flake, 0 a streak; debris: its own random number
out float vary_across;  // a streak's quad half width over the streak's own (the quad is a pixel wider, for its
                        // filtered edge in fsPrecipitationF.glsl); 1 for the round drops

uniform mat4 fs_view_rot;       // world axes -> view space, rotation only
uniform mat4 fs_proj;           // view space -> clip space, as rasterised
uniform vec3 fs_cam_agent;      // the camera, agent space (the shelter map's space)
uniform vec3 fs_box;            // the tile, metres (44 x 44 x 30)
uniform vec3 fs_origin;         // (drift - camera + box / 2) modulo the box, world fixed (fsprecipitation.cpp)
uniform float fs_time_frac;     // wind clock in [0, 1) of CYCLE
uniform vec2 fs_wind_vel;       // m/s, region axes
uniform vec2 fs_wind_dir;       // unit, where the wind blows to; zero when calm
uniform float fs_slope;         // fsweather::windSlope
uniform int fs_snow;            // 0 rain, 1 snow, 2 dust, 3 sleet, 4 hail, 5 drizzle (FSWeather::Kind)
uniform float fs_pixel;         // a pixel's size in metres at 1 m depth
uniform int fs_splash;          // 1: draw splash droplets instead of drops; 2: breath puffs; 3: blowing snow or sand
uniform vec4 fs_puffs[24];      // breath puffs: xyz from the camera (m, world axes), w its age over its life 0..1
uniform vec2 fs_splash_origin;  // (-camera + square / 2) modulo the square, world fixed (fsprecipitation.cpp)
uniform float fs_amount;        // 0..1
uniform float fs_flake_size;    // snow only: flake size times the default, 0.5..3 (FSWeatherFlakeSize)
uniform float fs_streak_time;   // rain: a streak is as long as the drop moves in this time, the frame time (clamped)
uniform sampler2D fs_shelter_lee; // the lee map (FSShelterMap::bindLee): agent z below which a slanted drop is blocked
uniform int fs_has_lee;           // 1 when it is baked for this precipitation, else the walk below
uniform vec2 fs_blow_origin;      // blowing grains: (-camera + box / 2) modulo the box, world fixed (fsprecipitation.cpp)
uniform vec2 fs_blow_drift;       // blowing grains: their travel along the wind (m, world axes), modulo 4 boxes
uniform vec2 fs_blow;             // blowing grains: x strength 0..1 (fsweather::blowStrength), y 1 sand, 0 snow
uniform vec4 fs_fall;             // y the fall speed's scale less 1, z metres of flutter (x: the tint's opacity, fragment)
uniform vec3 fs_leaf_origin;      // leaves: (drift - camera + box / 2) modulo LEAF_BOX, world fixed (fsprecipitation.cpp)
uniform vec4 fs_tumble;           // tumbleweeds: xy their travel along the wind modulo 4 boxes, z the distance rolled over
                                  // TUMBLE_ROLL in [0, 1), w how strongly they show 0..1
uniform vec2 fs_tumble_origin;    // tumbleweeds: (-camera + box / 2) modulo TUMBLE_BOX, world fixed
uniform vec3 sun_dir;             // view space, toward the light (debris: the light on a leaf's face)
uniform vec3 moon_dir;
uniform int sun_up_factor;

float fs_sheltered_slanted(vec3 pos, vec2 wind_dir, float slope, bool snow);
float fs_foliage_through(vec2 xy);
float fs_shelter_texel_foliage_height(ivec2 t);
vec2 fs_shelter_uv(vec2 xy);
uniform sampler2D fs_shelter_map;
uniform vec2 fs_shelter_range;
float fs_surface_height(vec2 xy);

const float SPLASH_BOX = 36.0;      // metres, SPLASH_BOX in fsprecipitation.cpp
const float SPLASH_REACH = 20.0;    // metres from the camera, horizontally
const float SPLASH_LIFE = 0.28;     // seconds a droplet flies
const float SPLASH_G = 9.8;

const float BLOW_BOX = 44.0;        // metres, BLOW_BOX in fsprecipitation.cpp
const float BLOW_REACH = 22.0;      // metres from the camera, horizontally

const vec3 LEAF_BOX = vec3(40.0, 40.0, 24.0); // metres, LEAF_BOX in fsprecipitation.cpp
const float LEAF_LIE = 6.0;         // seconds a landed leaf lies, fsweather::LEAF_LIE_S
const float LEAF_FADE = 3.0;        // then fades over, fsweather::LEAF_FADE_S
const float LEAF_REST = 0.05;       // metres over the roof map's surface a landed leaf rests (its maps are coarse)
const float TUMBLE_BOX = 64.0;      // metres, TUMBLE_BOX in fsprecipitation.cpp
const float TUMBLE_REACH = 30.0;    // metres from the camera, horizontally

const float CYCLE = 600.0;          // seconds, FS_PRECIP_CYCLE in fsprecipitation.cpp
const float TWO_PI = 6.2831853;
const float LENS_FADE = 0.35;       // metres from the lens
const float MIN_PIXELS = 2.0;       // never thinner, fainter instead: thinner drops shimmer from frame to frame (no TAA)
const float FACE_FADE_XY = 4.0;     // metres in from the box's sides
const float FACE_FADE_Z = 3.0;      // metres in from its top and bottom

// Integer hash (pcg3d, Jarzynski and Olano 2020), as fsDustMotesV.glsl
uvec3 pcg3d(uvec3 v)
{
    v = v * 1664525u + 1013904223u;
    v.x += v.y * v.z;
    v.y += v.z * v.x;
    v.z += v.x * v.y;
    v ^= v >> 16u;
    v.x += v.y * v.z;
    v.y += v.z * v.x;
    v.z += v.x * v.y;
    return v;
}

vec3 unorm3(uvec3 h)
{
    return vec3(h >> 8u) * (1.0 / 16777216.0);
}

void cull()
{
    gl_Position = vec4(2.0, 2.0, 2.0, 1.0); // every corner here: zero area, outside the clip volume
    vary_quad = vec2(0.0);
    vary_pos = vec3(0.0);
    vary_alpha = 0.0;
    vary_pixels = 0.0;
    vary_hash = 0.0;
    vary_across = 1.0;
}

// Splashes (fs_splash 1): instance = spot * 6 + droplet. A spot is a world fixed point in a 36 m
// square around the camera that re-lands every 0.6 to 1.2 s (a whole number of times per CYCLE, so
// the wrap is seamless). At landing it throws 6 droplets on ballistic arcs, up to 0.15 m high, that
// live 0.28 s. Spots land on the map's topmost surface (fs_surface_height), so on roofs, never
// under them; none where the map has no surface or beyond 20 m from the camera.
void splash()
{
    uint id = uint(gl_InstanceID);
    uint spot = id / 6u;
    uint k = id - spot * 6u;
    // hail: one pellet per spot bouncing once, higher and longer than a droplet's arc
    bool hail = fs_snow == 4;
    float life = hail ? 0.45 : SPLASH_LIFE;
    vec3 rs = unorm3(pcg3d(uvec3(spot, 0x5bu, 0x77a1u)));   // xy in the square, z period
    float phase = unorm3(pcg3d(uvec3(spot, 0x6cu, 0x91d3u))).x;
    float n = max(1.0, floor(CYCLE / mix(0.6, 1.2, rs.z) + 0.5));
    float age = fract(n * fs_time_frac + phase) * (CYCLE / n); // since this spot's last landing
    vec2 rel_xy = mod(rs.xy * SPLASH_BOX + fs_splash_origin, SPLASH_BOX) - 0.5 * SPLASH_BOX;
    if ((hail && k != 0u) || age >= life || dot(rel_xy, rel_xy) > SPLASH_REACH * SPLASH_REACH)
    {
        cull();
        return;
    }
    float ground = fs_surface_height(fs_cam_agent.xy + rel_xy);
    if (ground < -1.0e8)
    {
        cull();
        return;
    }

    vec3 rk = unorm3(pcg3d(uvec3(spot, k, 0x3d5u)));
    float a = TWO_PI * rk.x;
    // a droplet peaks 0.04 to 0.15 m up; a hail pellet 0.08 to 0.25 m, landing again about when its life ends
    float peak = hail ? mix(0.08, 0.25, rk.z) : 0.15 * mix(0.25, 1.0, rk.z);
    float vy = sqrt(2.0 * SPLASH_G * peak);
    float up = max(vy * age - 0.5 * SPLASH_G * age * age, 0.0);
    float spread = hail ? mix(0.2, 0.5, rk.y) : mix(0.3, 0.8, rk.y);
    vec3 rel = vec3(rel_xy + spread * age * vec2(cos(a), sin(a)), ground + 0.01 + up - fs_cam_agent.z);

    vec3 c = mat3(fs_view_rot) * rel;
    float depth = -c.z;
    float dist = length(c);
    float size = hail ? 0.005 : 0.003;
    float width = max(size, MIN_PIXELS * fs_pixel * max(depth, 0.05));
    float alpha = (1.0 - age / life) * smoothstep(0.05, LENS_FADE, dist) * (size / width) * (hail ? 0.9 : 0.6);

    float tx = 1.0 / fs_proj[0][0];
    float ty = 1.0 / fs_proj[1][1];
    if (alpha < 1.0e-3 || depth < -width ||
        abs(c.x) - depth * tx > width * sqrt(1.0 + tx * tx) ||
        abs(c.y) - depth * ty > width * sqrt(1.0 + ty * ty))
    {
        cull();
        return;
    }

    vec3 corner = c + vec3(position.xy * (0.75 * width), 0.0); // camera facing, soft edged
    vary_quad = position.xy;
    vary_pos = corner;
    vary_alpha = alpha;
    vary_pixels = 0.0;
    vary_hash = 0.0;
    vary_across = 1.0;
    gl_Position = fs_proj * vec4(corner, 1.0);
}

// Breath puffs (fs_splash 2): instance = puff * 3 + blob. Each puff is three soft camera facing blobs, a little apart
// by their own hash, growing from 4 cm to about 30 cm as it fades over its life (fs_puffs' w). No shelter test: breath
// shows indoors too.
void puff()
{
    uint id = uint(gl_InstanceID);
    uint p = id / 3u;
    uint k = id - p * 3u;
    vec4 pf = fs_puffs[int(p)];
    float t = clamp(pf.w, 0.0, 1.0);
    vec3 rk = unorm3(pcg3d(uvec3(p, k, 0xb7e1u)));
    float size = mix(0.04, 0.3, sqrt(t)) * mix(0.7, 1.0, rk.z);
    vec3 rel = pf.xyz + (rk - 0.5) * (0.6 * size);

    vec3 c = mat3(fs_view_rot) * rel;
    float depth = -c.z;
    float dist = length(c);
    float width = max(size, MIN_PIXELS * fs_pixel * max(depth, 0.05));
    // in quickly, out slowly; faint, as breath is
    float alpha = 0.16 * smoothstep(0.0, 0.08, t) * (1.0 - t) * (1.0 - t) * smoothstep(0.05, LENS_FADE, dist) * (size / width);

    float tx = 1.0 / fs_proj[0][0];
    float ty = 1.0 / fs_proj[1][1];
    if (alpha < 1.0e-3 || depth < -width ||
        abs(c.x) - depth * tx > width * sqrt(1.0 + tx * tx) ||
        abs(c.y) - depth * ty > width * sqrt(1.0 + ty * ty))
    {
        cull();
        return;
    }

    vec3 corner = c + vec3(position.xy * width, 0.0);
    vary_quad = position.xy;
    vary_pos = corner;
    vary_alpha = alpha;
    vary_pixels = 0.0;
    vary_hash = 0.0;
    vary_across = 1.0;
    gl_Position = fs_proj * vec4(corner, 1.0);
}

// Blowing snow or sand (fs_splash 3): instance = grain. Each grain has a world fixed start in a box of BLOW_BOX metres
// around the camera and is carried along the wind at one to four quarters of the grains' travel (fs_blow_drift, wrapped
// at four boxes on the CPU, so each grain's wrap is whole boxes and seamless), swaying a little across it. It skims the
// topmost surface under it (the roof map's, fs_surface_height), where the cover lies: most within a few centimetres,
// a few up to a metre, hopping. A short streak along its motion. None where the map has no surface, in the lee
// (sheltered spots keep no loose cover to lift), or past BLOW_REACH.
void blow()
{
    uint id = uint(gl_InstanceID);
    vec3 r1 = unorm3(pcg3d(uvec3(id, 0xb1u, 0x4e3fu)));
    vec3 r2 = unorm3(pcg3d(uvec3(id, 0xb2u, 0x91c7u)));
    vec3 r3 = unorm3(pcg3d(uvec3(id, 0xb3u, 0x2d1bu)));
    float m = min(1.0 + floor(r1.z * 4.0), 4.0); // quarters of the travel
    float turns = max(1.0, floor(CYCLE / mix(1.5, 4.0, r2.x) + 0.5));
    float a = TWO_PI * fract(turns * fs_time_frac + r2.y);
    vec2 sway = vec2(-fs_wind_dir.y, fs_wind_dir.x) * (0.3 * sin(a));
    vec2 rel_xy = mod(r1.xy * BLOW_BOX + fs_blow_drift * (0.25 * m) + sway + fs_blow_origin, BLOW_BOX) - 0.5 * BLOW_BOX;
    float reach = length(rel_xy);
    vec2 wind_vel = fs_wind_vel * (0.25 * m);
    float speed = length(wind_vel);
    if (reach > BLOW_REACH || speed < 1.0e-3)
    {
        cull();
        return;
    }
    vec2 xy = fs_cam_agent.xy + rel_xy;
    float ground = fs_surface_height(xy);
    if (ground < -1.0e8)
    {
        cull();
        return;
    }
    // height over the surface: exponential with an 8 cm mean, at most a metre, rising and falling in hops
    float hops = max(1.0, floor(CYCLE / mix(0.4, 1.2, r3.z) + 0.5));
    float hop = sin(3.14159265 * fract(hops * fs_time_frac + r3.x));
    float h = 0.01 + min(-0.08 * log(1.0 - 0.99 * r2.z), 1.0) * (0.35 + 0.65 * hop);
    vec3 grain = vec3(xy, ground + h);
    vec3 rel = grain - fs_cam_agent;

    vec3 c = mat3(fs_view_rot) * rel;
    float depth = -c.z;
    float dist = length(c);
    bool sand = fs_blow.y > 0.5;
    float size = sand ? mix(0.001, 0.0025, r3.y) : mix(0.002, 0.004, r3.y);
    float width = max(size, MIN_PIXELS * fs_pixel * max(depth, 0.05));
    float half_len = 0.5 * speed * fs_streak_time;
    float extent = half_len + width;
    float fade = 1.0 - smoothstep(0.7 * BLOW_REACH, BLOW_REACH, reach);
    float alpha = fade * smoothstep(0.05, LENS_FADE, dist) * (size / width) * mix(0.5, 1.0, clamp(fs_blow.x, 0.0, 1.0))
                * (sand ? 0.3 : 0.45);

    float tx = 1.0 / fs_proj[0][0];
    float ty = 1.0 / fs_proj[1][1];
    if (alpha < 1.0e-3 || depth < -extent ||
        abs(c.x) - depth * tx > extent * sqrt(1.0 + tx * tx) ||
        abs(c.y) - depth * ty > extent * sqrt(1.0 + ty * ty))
    {
        cull();
        return;
    }
    // in the lee: the baked lee height above the grain (as the drops' test), else the walk
    vec2 fs_tex = fs_shelter_uv(xy) * vec2(textureSize(fs_shelter_map, 0));
    ivec2 fs_texel = ivec2(floor(fs_tex));
    bool sheltered;
    if (fs_has_lee != 0)
    {
        ivec2 lee_size = textureSize(fs_shelter_lee, 0);
        bool inside = all(greaterThanEqual(fs_texel, ivec2(0))) && all(lessThan(fs_texel, lee_size));
        sheltered = fs_shelter_range.y > 0.0 && inside && texelFetch(fs_shelter_lee, fs_texel, 0).r > grain.z + 0.05;
    }
    else
    {
        sheltered = fs_sheltered_slanted(grain, fs_wind_dir, fs_slope, true) > 0.5;
    }
    if (sheltered)
    {
        cull();
        return;
    }

    // along its motion, turned about it to face the camera, a pixel wider for the filtered edge (fsPrecipitationF.glsl)
    vec3 axis = mat3(fs_view_rot) * vec3(wind_vel / speed, 0.0);
    vec3 side = cross(axis, c);
    float side_len = length(side);
    side = side_len > 1.0e-5 * dist ? side / side_len : normalize(cross(axis, abs(axis.x) < 0.9 ? vec3(1.0, 0.0, 0.0) : vec3(0.0, 1.0, 0.0))); // any side, never along the axis
    float quad_width = width + fs_pixel * max(depth, 0.05);
    vec3 corner = c + axis * (half_len * position.y) + side * (0.5 * quad_width * position.x);
    vary_quad = position.xy;
    vary_pos = corner;
    vary_alpha = alpha;
    vary_pixels = 0.0;
    vary_hash = 0.0;
    vary_across = quad_width / width;
    gl_Position = fs_proj * vec4(corner, 1.0);
}

// Debris: a landed leaf's opacity by the seconds since it landed (negative: still falling). Twin of
// fsweather::leafLieFade (fsweathermath.cpp); keep both in step.
float fs_leaf_lie(float lie_s)
{
    if (lie_s <= LEAF_LIE)
    {
        return 1.0;
    }
    float t = min((lie_s - LEAF_LIE) / LEAF_FADE, 1.0);
    return 1.0 - t * t * (3.0 - 2.0 * t);
}

// Debris: the light on a flat face with view space normal n, either side (a leaf is thin), 0.3..1
float fs_debris_lit(vec3 n)
{
    vec3 l = normalize(sun_up_factor == 1 ? sun_dir : moon_dir);
    return 0.3 + 0.7 * abs(dot(n, l));
}

// Falling leaves (fs_splash 4): instance = leaf. Each has a world fixed spot in a LEAF_BOX tiled over the world, carried
// by the wind's drift as the snow is, and falls at 0.5 to 1.2 m/s (a whole number of box heights per cycle, so the
// cycle's wrap is seamless), swinging side to side and rocking and turning as it goes. Where it reaches the topmost
// surface under it (the roof map's, fs_surface_height: so on roofs, never under them) it lies flat for LEAF_LIE s and
// fades over LEAF_FADE s (fs_leaf_lie), skittering along with the wind; a leaf that would be deeper than that below the
// surface, indoors under a roof included, is not drawn. Too small on screen (under about two pixels) fades instead of
// shimmering.
void leaf()
{
    uint id = uint(gl_InstanceID);
    vec3 r1 = unorm3(pcg3d(uvec3(id, 0x1eu, 0xa5f3u)));
    vec3 r2 = unorm3(pcg3d(uvec3(id, 0x2eu, 0x3b71u)));
    vec3 r3 = unorm3(pcg3d(uvec3(id, 0x3eu, 0xc4d9u)));
    vec3 r4 = unorm3(pcg3d(uvec3(id, 0x4eu, 0x6e15u)));
    float speed = mix(0.5, 1.2, r2.x);
    float falls = max(1.0, floor(speed * CYCLE / LEAF_BOX.z + 0.5));
    speed = falls * LEAF_BOX.z / CYCLE;
    float fallen = fract(falls * fs_time_frac) * LEAF_BOX.z;
    float swings = max(1.0, floor(CYCLE / mix(1.6, 3.2, r2.y) + 0.5));
    float a = TWO_PI * fract(swings * fs_time_frac + r2.z);
    float rocks = max(1.0, floor(CYCLE / mix(0.9, 2.2, r3.y) + 0.5));
    float b = TWO_PI * fract(rocks * fs_time_frac + r3.z);
    float yaw0 = TWO_PI * r3.x;
    vec2 sway = vec2(cos(yaw0), sin(yaw0)) * (0.4 * sin(a));

    vec3 rel = mod(r1 * LEAF_BOX + fs_leaf_origin + vec3(sway, -fallen), LEAF_BOX) - 0.5 * LEAF_BOX;
    vec3 edge = 0.5 * LEAF_BOX - abs(rel);
    float fade = smoothstep(0.0, FACE_FADE_XY, min(edge.x, edge.y)) * smoothstep(0.0, FACE_FADE_Z, edge.z);
    vec3 pos = fs_cam_agent + rel;
    float ground = fs_surface_height(pos.xy);
    float land = 0.0; // 0 falling, 1 lying flat
    if (ground > -1.0e8 && pos.z < ground + LEAF_REST)
    {
        float lie_s = (ground + LEAF_REST - pos.z) / speed;
        fade *= fs_leaf_lie(lie_s);
        land = smoothstep(0.0, 0.4, lie_s);
        // skittering: a little hop and a turn in a wind, nothing in a calm
        float wind = length(fs_wind_vel);
        pos.z = ground + LEAF_REST + 0.04 * smoothstep(2.0, 10.0, wind) * abs(sin(b));
        pos.xy -= sway * land; // the swing stops as it lands
    }
    if (fade < 1.0e-3)
    {
        cull();
        return;
    }
    rel = pos - fs_cam_agent;

    // heading, pitch and roll: rocking while it falls, flat once it lies
    float yaw = yaw0 + 0.8 * sin(a + 1.0) + land * 0.6 * sin(b) * smoothstep(2.0, 10.0, length(fs_wind_vel));
    float pitch = (1.0 - land) * 1.1 * sin(b);
    float roll = (1.0 - land) * 1.3 * sin(a);
    vec3 u = vec3(cos(yaw) * cos(pitch), sin(yaw) * cos(pitch), sin(pitch));
    vec3 v0 = vec3(-sin(yaw), cos(yaw), 0.0);
    vec3 v = v0 * cos(roll) + cross(u, v0) * sin(roll);
    float half_len = mix(0.035, 0.06, r4.x);
    float half_w = half_len * mix(0.45, 0.65, r4.y);

    vec3 cc = mat3(fs_view_rot) * rel;
    float depth = -cc.z;
    float dist = length(cc);
    float pixels = 2.0 * half_w / (fs_pixel * max(depth, 0.05));
    float alpha = fade * smoothstep(0.05, LENS_FADE, dist) * smoothstep(1.0, 2.5, pixels) * 0.95;
    float tx = 1.0 / fs_proj[0][0];
    float ty = 1.0 / fs_proj[1][1];
    if (alpha < 1.0e-3 || depth < -half_len ||
        abs(cc.x) - depth * tx > half_len * sqrt(1.0 + tx * tx) ||
        abs(cc.y) - depth * ty > half_len * sqrt(1.0 + ty * ty))
    {
        cull();
        return;
    }

    vec3 corner = mat3(fs_view_rot) * (rel + u * (half_len * position.y) + v * (half_w * position.x));
    vary_quad = position.xy;
    vary_pos = corner;
    vary_alpha = alpha;
    vary_pixels = fs_debris_lit(normalize(mat3(fs_view_rot) * cross(u, v)));
    vary_hash = r4.z;
    vary_across = 1.0;
    gl_Position = fs_proj * vec4(corner, 1.0);
}

// Tumbleweeds (fs_splash 5): instance = tumbleweed, at most 4. Each has a world fixed start in a TUMBLE_BOX around the
// camera and rolls along the wind at two to four quarters of their travel (fs_tumble.xy, wrapped at four boxes on the
// CPU, so each one's wrap is whole boxes), bouncing as it goes, on the topmost surface under it. Its radius, 0.30 to
// 0.48 m, is TUMBLE_ROLL / (2 pi k) for a whole k that is a multiple of 4, so it turns a whole number of times each time
// the rolled distance wraps (fs_tumble.z) and its spin never jumps. A camera facing ball whose pattern turns as it
// rolls; faded by fs_tumble.w and toward TUMBLE_REACH.
void tumbleweed()
{
    uint id = uint(gl_InstanceID);
    vec3 r1 = unorm3(pcg3d(uvec3(id, 0x7au, 0x1c3bu)));
    vec3 r2 = unorm3(pcg3d(uvec3(id, 0x7bu, 0x5e27u)));
    float m = min(2.0 + floor(r1.z * 3.0), 4.0); // quarters of the travel
    float k = 4.0 * (100.0 + floor(r2.x * 60.0));
    float radius = 1200.0 / (TWO_PI * k); // TUMBLE_ROLL in fsprecipitation.cpp, metres
    vec2 rel_xy = mod(r1.xy * TUMBLE_BOX + fs_tumble.xy * (0.25 * m) + fs_tumble_origin, TUMBLE_BOX) - 0.5 * TUMBLE_BOX;
    float reach = length(rel_xy);
    if (reach > TUMBLE_REACH || fs_tumble.w <= 0.0)
    {
        cull();
        return;
    }
    vec2 xy = fs_cam_agent.xy + rel_xy;
    float ground = fs_surface_height(xy);
    if (ground < -1.0e8)
    {
        cull();
        return;
    }
    // bounces, a whole number per cycle, higher in a stronger wind
    float hops = max(1.0, floor(CYCLE / mix(0.6, 1.4, r2.y) + 0.5));
    float f = fract(hops * fs_time_frac + r2.z);
    float lift = (0.05 + 0.3 * fs_tumble.w) * 4.0 * f * (1.0 - f);
    vec3 rel = vec3(xy, ground + radius + lift) - fs_cam_agent;

    vec3 c = mat3(fs_view_rot) * rel;
    float depth = -c.z;
    float dist = length(c);
    float size = 1.15 * radius;
    float alpha = (1.0 - smoothstep(0.75 * TUMBLE_REACH, TUMBLE_REACH, reach)) * clamp(fs_tumble.w, 0.0, 1.0) *
                  smoothstep(0.3, 1.5, dist);
    float tx = 1.0 / fs_proj[0][0];
    float ty = 1.0 / fs_proj[1][1];
    if (alpha < 1.0e-3 || depth < -size ||
        abs(c.x) - depth * tx > size * sqrt(1.0 + tx * tx) ||
        abs(c.y) - depth * ty > size * sqrt(1.0 + ty * ty))
    {
        cull();
        return;
    }
    // the turn so far, the way it rolls across the screen
    vec3 wdir = mat3(fs_view_rot) * vec3(fs_wind_dir, 0.0);
    float spin = TWO_PI * fract(0.25 * m * k * fs_tumble.z) * (wdir.x >= 0.0 ? -1.0 : 1.0);
    float cs = cos(spin);
    float sn = sin(spin);

    vec3 corner = c + vec3(position.xy * size, 0.0);
    vary_quad = mat2(cs, sn, -sn, cs) * position.xy;
    vary_pos = corner;
    vary_alpha = alpha;
    vary_pixels = 0.75;
    vary_hash = r2.y;
    vary_across = 1.0;
    gl_Position = fs_proj * vec4(corner, 1.0);
}

void main()
{
    if (fs_splash == 4)
    {
        leaf();
        return;
    }
    if (fs_splash == 5)
    {
        tumbleweed();
        return;
    }
    if (fs_splash == 2)
    {
        puff();
        return;
    }
    if (fs_splash == 3)
    {
        blow();
        return;
    }
    if (fs_splash != 0)
    {
        splash();
        return;
    }
    bool snow = fs_snow == 1;
    bool dust = fs_snow == 2;
    bool sleet = fs_snow == 3;
    bool hail = fs_snow == 4;
    bool drizzle = fs_snow == 5;
    bool slow = snow || dust || drizzle; // dust's and drizzle's slant and shelter are snow's (FSWeather::slowFall)
    uint salt = snow ? 0x51u : (dust ? 0x8du : (sleet ? 0x6bu : (hail ? 0xc7u : (drizzle ? 0x2fu : 0xa3u))));
    uvec3 h1 = pcg3d(uvec3(uint(gl_InstanceID), salt, 0x2c1bu));
    uvec3 h2 = pcg3d(h1);
    uvec3 h3 = pcg3d(h2);
    vec3 r1 = unorm3(h1);
    vec3 r2 = unorm3(h2);
    vec3 r3 = unorm3(h3);

    float size;     // metres
    float speed;    // fall, m/s
    vec2 flutter = vec2(0.0);
    float bob = 0.0;     // dust: up and down in its loop, metres
    bool wisp = false;   // dust: a thin streak along the wind instead of a mote
    bool flake = sleet && r3.x < 0.45; // sleet: a wet flake instead of a streak
    // Heavy snow: flakes grow from amount 0.3 to 2.2 times their size at 1, a blizzard's large flakes
    float heavy = snow ? clamp((fs_amount - 0.3) / 0.7, 0.0, 1.0) : 0.0;
    if (snow)
    {
        size = mix(0.004, 0.015, r2.x) * (1.0 + 1.2 * heavy) * fs_flake_size;
        speed = mix(0.5, 1.5, r2.y);
        // a small circle, a whole number of turns per cycle
        float radius = mix(0.04, 0.3, r2.z);
        float turns = max(1.0, floor(CYCLE / mix(1.0, 3.0, r3.x) + 0.5));
        float a = TWO_PI * fract(turns * fs_time_frac + r3.y);
        flutter = radius * vec2(cos(a), sin(a));
    }
    else if (dust)
    {
        wisp = r3.x < 0.15;
        size = wisp ? mix(0.002, 0.005, r2.x) : mix(0.0012, 0.0035, r2.x); // a wisp: a thin line of fine grains
        speed = mix(0.05, 0.3, r2.y); // settles slowly
        // a wide, slow loop, up and down as well as across, a whole number of turns per cycle
        float radius = mix(0.2, 0.9, r2.z);
        float turns = max(1.0, floor(CYCLE / mix(2.0, 6.0, r3.y) + 0.5));
        float a = TWO_PI * fract(turns * fs_time_frac + r3.z);
        flutter = radius * vec2(cos(a), sin(a));
        bob = 0.5 * radius * sin(2.0 * a);
    }
    else if (flake)
    {
        // a wet flake: small, heavier than snow, a little wobble
        size = mix(0.003, 0.008, r2.x);
        speed = mix(1.5, 2.5, r2.y);
        float radius = mix(0.02, 0.1, r2.z);
        float turns = max(1.0, floor(CYCLE / mix(0.8, 2.0, r3.y) + 0.5));
        float a = TWO_PI * fract(turns * fs_time_frac + r3.z);
        flutter = radius * vec2(cos(a), sin(a));
    }
    else if (hail)
    {
        float d_mm = mix(3.0, 8.0, r2.x * r2.x);             // small pellets, the larger fewer
        speed = mix(9.0, 16.0, r2.y);
        size = d_mm * 0.001;
    }
    else if (drizzle)
    {
        float d_mm = 0.2 + 0.3 * r2.x;                      // 0.2 to 0.5 mm
        speed = max(0.0, 9.65 - 10.3 * exp(-0.6 * d_mm));   // fsweather::rainFallSpeed, 0.5 to 2 m/s
        size = max(d_mm * 0.001, 0.0004);
    }
    else
    {
        float d_mm = 1.0 + 5.0 * r2.x * r2.x * r2.x;          // 1 to 6 mm, small ones far more common
        // sleet's streaks are rain's smaller drops
        d_mm = sleet ? 0.8 + 2.2 * r2.x * r2.x : d_mm;
        speed = max(0.0, 9.65 - 10.3 * exp(-0.6 * d_mm));   // fsweather::rainFallSpeed
        size = d_mm * 0.001;
    }

    // FSWeatherFallSpeed and FSWeatherFlutter: falls faster or slower and flutters side to side, each drop on its own
    // small loop, a whole number of turns per cycle; 0 changes nothing
    if (fs_fall.y != 0.0)
    {
        speed *= max(1.0 + fs_fall.y, 0.05);
    }
    if (fs_fall.z > 0.0)
    {
        float turns = max(1.0, floor(CYCLE / mix(1.2, 3.0, r1.z) + 0.5));
        float a = TWO_PI * fract(turns * fs_time_frac + r2.z);
        flutter += fs_fall.z * mix(0.5, 1.0, r3.y) * vec2(cos(a), 0.5 * sin(2.0 * a));
    }

    // Falls a whole number of box heights per cycle (speed rounded to 0.05 m/s), so the cycle's
    // wrap is seamless and the fall is a small number at any time
    float h = fs_box.z;
    float falls = max(1.0, floor(speed * CYCLE / h + 0.5));
    speed = falls * h / CYCLE;
    float fallen = fract(falls * fs_time_frac) * h;

    // From the camera, world axes, inside the tile around it
    vec3 rel = mod(r1 * fs_box + fs_origin + vec3(flutter, bob - fallen), fs_box) - 0.5 * fs_box;
    vec3 edge = 0.5 * fs_box - abs(rel);
    float fade = smoothstep(0.0, FACE_FADE_XY, min(edge.x, edge.y)) * smoothstep(0.0, FACE_FADE_Z, edge.z);

    vec3 vel = vec3(fs_wind_vel, -speed);
    float half_len = (snow || flake) ? 0.0 : 0.5 * length(vel) * fs_streak_time;
    if (hail)
    {
        half_len *= 0.5; // a pellet, not a streak: half its blur
    }
    float wind = length(fs_wind_vel);
    if (dust)
    {
        // a wisp is a short thin streak of fine grains along the wind, a mote a dot
        half_len = wisp ? 0.03 + 0.012 * wind * mix(0.5, 1.5, r2.y) : 0.0;
    }

    vec3 c = mat3(fs_view_rot) * rel;
    float depth = -c.z;
    float dist = length(c);
    // Heavy snow's flakes within a few metres of the lens are out of focus: up to twice as large and
    // as much fainter, so they read as soft blobs (before the pixel floor, which still applies)
    float blur = 1.0 + heavy * (1.0 - smoothstep(0.5, 4.0, dist));
    size *= blur;
    float width = max(size, MIN_PIXELS * fs_pixel * max(depth, 0.05));
    float extent = half_len + width;

    // Flakes larger than the default fade out further from the lens, so near ones never fill the screen
    float lens = snow ? max(1.0, fs_flake_size) : 1.0;
    float alpha = fade * smoothstep(0.05 * lens, LENS_FADE * lens, dist) * (size / width) / blur;
    if (wisp)
    {
        alpha *= smoothstep(1.0, 4.0, wind); // wisps only in a wind
    }

    float tx = 1.0 / fs_proj[0][0];
    float ty = 1.0 / fs_proj[1][1];
    if (alpha < 1.0e-3 || depth < -extent ||
        abs(c.x) - depth * tx > extent * sqrt(1.0 + tx * tx) ||
        abs(c.y) - depth * ty > extent * sqrt(1.0 + ty * ty))
    {
        cull();
        return;
    }

    vec3 drop = fs_cam_agent + rel;
    if (dust)
    {
        // denser near the ground: a share keeps its place by its own hash, falling with height over the surface
        // (none where the map has no surface), so the thinning holds still from frame to frame
        float ground = fs_surface_height(drop.xy);
        if (ground > -1.0e8)
        {
            float keep = 0.12 + 0.88 * exp(-max(drop.z - ground, 0.0) / 6.0);
            if (unorm3(pcg3d(h3)).x >= keep)
            {
                cull();
                return;
            }
        }
    }
    vec2 fs_tex = fs_shelter_uv(drop.xy) * vec2(textureSize(fs_shelter_map, 0));
    ivec2 fs_texel = ivec2(floor(fs_tex));
    bool sheltered;
    if (fs_has_lee != 0)
    {
        // the slanted walk baked: blocked below the texel's lee height, with fs_sheltered_slanted's 0.05 m bias
        // (FS_SHELTER_BIAS); nothing outside the map, as the walk reads nothing there
        ivec2 lee_size = textureSize(fs_shelter_lee, 0);
        bool inside = all(greaterThanEqual(fs_texel, ivec2(0))) && all(lessThan(fs_texel, lee_size));
        sheltered = fs_shelter_range.y > 0.0 && inside && texelFetch(fs_shelter_lee, fs_texel, 0).r > drop.z + 0.05;
    }
    else
    {
        sheltered = fs_sheltered_slanted(drop, fs_wind_dir, fs_slope, slow) > 0.5;
    }
    if (sheltered)
    {
        cull();
        return;
    }
    // under foliage, which is porous (fsShelterCombineF.glsl), only the share it lets through falls: each drop keeps
    // or loses its place by its own hash, so the thinning holds still from frame to frame
    if (fs_shelter_texel_foliage_height(fs_texel) > drop.z)
    {
        uvec3 hk = pcg3d(uvec3(uint(gl_InstanceID), 0x7f4au, snow ? 0x13u : (dust ? 0x3bu : 0x29u)));
        if (float(hk.x >> 8u) * (1.0 / 16777216.0) >= fs_foliage_through(drop.xy))
        {
            cull();
            return;
        }
    }

    vec3 corner;
    float across = 1.0;
    if (snow || flake || (dust && !wisp))
    {
        // a camera facing square 1.5 times the flake or mote, for the soft edge
        corner = c + vec3(position.xy * (0.75 * width), 0.0);
        alpha *= snow ? 0.9 : (flake ? 0.7 : 0.55);
    }
    else
    {
        // along the velocity, turned about it to face the camera
        vec3 axis = mat3(fs_view_rot) * normalize(vel);
        vec3 side = cross(axis, c);
        float side_len = length(side);
        side = side_len > 1.0e-5 * dist ? side / side_len : normalize(cross(axis, abs(axis.x) < 0.9 ? vec3(1.0, 0.0, 0.0) : vec3(0.0, 1.0, 0.0))); // any side, never along the axis
        // a pixel wider than the streak, so its edge can be filtered over the pixel (fsPrecipitationF.glsl)
        float quad_width = width + fs_pixel * max(depth, 0.05);
        corner = c + axis * (half_len * position.y) + side * (0.5 * quad_width * position.x);
        across = quad_width / width;
        // a wisp is faint; a hail pellet is white and solid; drizzle is faint but its fine drops need a lift to show
        alpha *= dust ? 0.12 : (hail ? 0.55 : (drizzle ? 0.5 : 0.35));
    }

    vary_quad = position.xy;
    vary_pos = corner;
    vary_alpha = alpha;
    vary_pixels = snow ? width / (fs_pixel * max(depth, 0.05) * blur) : 0.0; // out-of-focus flakes stay soft
    vary_hash = dust ? (wisp ? 1.0 : 0.0) : (sleet ? (flake ? 1.0 : 0.0) : r3.z);
    vary_across = across;
    gl_Position = fs_proj * vec4(corner, 1.0);
}
