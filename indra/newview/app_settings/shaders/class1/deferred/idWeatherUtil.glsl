/**
 * @file class1/deferred/idWeatherUtil.glsl
 * @brief <ID> Weather: helpers shared by the weather shaders.
 *
 * Part of Five's custom Firestorm fork.
 */

uniform sampler2D id_shelter_map;   // R32F, topmost surface z (agent space), -1e9 where nothing drawn
uniform vec4 id_shelter_rect;       // xy agent-space corner of texel (0,0), z size m, w 1/size
uniform int id_shelter_valid;

const float ID_SHELTER_NOTHING = -1.0e9;
const float ID_SHELTER_CLEARANCE = 0.05;

bool idShelterInside(vec2 uv)
{
    return id_shelter_valid != 0 && all(greaterThanEqual(uv, vec2(0.0))) && all(lessThan(uv, vec2(1.0)));
}

float idShelterHeight(vec2 agent_xy)
{
    vec2 uv = (agent_xy - id_shelter_rect.xy) * id_shelter_rect.w;
    if (!idShelterInside(uv))
    {
        return ID_SHELTER_NOTHING;
    }
    ivec2 res = textureSize(id_shelter_map, 0);
    ivec2 texel = clamp(ivec2(uv * vec2(res)), ivec2(0), res - 1);
    return texelFetch(id_shelter_map, texel, 0).r;
}

float idSheltered(vec3 agent_pos)
{
    vec2 uv = (agent_pos.xy - id_shelter_rect.xy) * id_shelter_rect.w;
    if (!idShelterInside(uv))
    {
        return 0.0;
    }
    ivec2 res = textureSize(id_shelter_map, 0);
    ivec2 base = ivec2(floor(uv * vec2(res) - 0.5));
    float above = agent_pos.z + ID_SHELTER_CLEARANCE;
    float covered = 0.0;
    for (int i = 0; i < 4; ++i)
    {
        ivec2 texel = clamp(base + ivec2(i & 1, i >> 1), ivec2(0), res - 1);
        covered += texelFetch(id_shelter_map, texel, 0).r > above ? 1.0 : 0.0;
    }
    return covered * 0.25;
}

uniform vec4 id_rain_wind;   // xy drift (m, lattice space), zw wind now (m/s)
uniform vec4 id_rain_look;   // x fall, y snowing (0/1), z flake scale, w quality 0..2

const float ID_RAIN_PATH_OUT[6] = float[6](0.6, 1.5, 3.0, 5.0, 8.0, 12.0);

uint idRainHash(uint n)
{
    uint x = n * 747796405u + 2891336453u;
    x = ((x >> ((x >> 28u) + 4u)) ^ x) * 277803737u;
    return (x >> 22u) ^ x;
}

float idRainRand(uint n)
{
    return float(idRainHash(n) & 0x00ffffffu) / 16777216.0;
}

bool idRainSnowing()
{
    return id_rain_look.y > 0.5;
}

vec2 idRainSlant()
{
    bool snow = idRainSnowing();
    float fall = snow ? 1.0 : 6.5;
    float cap = snow ? 5.5 : 2.75;
    vec2 slope = id_rain_wind.zw / fall;
    float flat_len = dot(slope, slope);
    if (flat_len < 1e-8)
    {
        return vec2(0.0);
    }
    return slope * min(1.0, cap / sqrt(flat_len));
}

int idRainPathPoints()
{
    return idRainSnowing() ? 6 : 5;
}

float idRainPathUp(int i, float slope)
{
    return min(ID_RAIN_PATH_OUT[i] / max(slope, 0.05), 12.0);
}

float idRainReachedHeight(vec2 agent_xy, float near_z)
{
    float here = idShelterHeight(agent_xy);
    float top = here;
    vec2 s = idRainSlant();
    if (top < -1.0e8 || dot(s, s) < 0.0025)
    {
        return top;
    }
    float slope = length(s);
    int points = idRainPathPoints();
    for (int i = 0; i < points; ++i)
    {
        float dz = idRainPathUp(i, slope);
        float up = idShelterHeight(agent_xy - s * dz);
        if (up > -1.0e8 && up - here > 0.7 * ID_RAIN_PATH_OUT[i] + 0.1)
        {
            top = max(top, up - dz);
        }
    }
    return top;
}

float idRainShelteredSlanted(vec3 agent_pos)
{
    float straight = idSheltered(agent_pos);
    vec2 s = idRainSlant();
    if (dot(s, s) < 0.0025)
    {
        return straight;
    }
    float slope = length(s);
    bool under = straight > 0.5;
    float last_z = agent_pos.z;
    int points = idRainPathPoints();
    for (int i = 0; i < points; ++i)
    {
        float dz = idRainPathUp(i, slope);
        vec3 p = agent_pos + vec3(-s * dz, dz);
        float top = idShelterHeight(p.xy);
        bool now = top > p.z + 0.05;
        if (now && !under) { return 1.0; }
        if (!now && under && top > last_z) { return 1.0; }
        if (i == 0 && now && under) { return 1.0; }
        under = now;
        last_z = p.z;
    }
    return under ? 1.0 : 0.0;
}

float idRainLightAtten(float d_over_radius, float falloff)
{
    float f = max(falloff, 0.0);
    float x = 1.0 - clamp((d_over_radius + f) / (1.0 + f), 0.0, 1.0);
    return x * x * 2.0;
}

uniform sampler2D id_wet_map;     // RGBA32F: x reached height (agent z; 1e9 unknown, -1e9 assumed open), y wetness, z snow depth (0..2, 1 a full cover), w topmost surface
uniform vec4 id_wet_rect;         // xy corner (agent), z extent (m), w level (standing water)
uniform vec4 id_wet_cover;        // x snow falling 0..1, y snow lying in the open 0..1, z flags: 1 rain falls, 2 puddles may freeze, 8 snow hidden, 16 lying snow keeps
uniform sampler2D id_ground_map;  // R32F terrain height, agent z; <= -1e3 no ground
uniform vec4 id_ground_rect;      // xy corner (agent), z extent (0 = none)

bool idRainPuddlesFrozen()
{
    int flags = int(id_wet_cover.z + 0.5);
    return (flags & 2) != 0 && (flags & 1) == 0 && (idRainSnowing() || id_wet_cover.y > 0.05);
}

bool idSnowHidden()
{
    return (int(id_wet_cover.z + 0.5) & 8) != 0;
}

const float ID_SNOW_PILE_MAX = 2.0;

float idSnowPile(vec2 xy, float surface, float lee)
{
    float wind = clamp(length(id_rain_wind.zw) / 12.0, 0.0, 1.0);
    float drift = wind * 0.8 * smoothstep(0.03, 0.25, lee) * (1.0 - smoothstep(0.35, 1.0, lee));
    float eave = 0.0;
    const vec2 dirs[4] = vec2[4](vec2(1.0, 0.0), vec2(-1.0, 0.0), vec2(0.0, 1.0), vec2(0.0, -1.0));
    for (int k = 0; k < 4; ++k)
    {
        // a slanted wall rises bit by bit from the ground where a roof's edge is a jump, so it is no roof
        float a = idShelterHeight(xy + dirs[k] * 0.14) - surface;
        float b = idShelterHeight(xy + dirs[k] * 0.27) - surface;
        if ((a > 0.12 && a < 0.95) || (b > 0.12 && b < 0.95))
        {
            continue;
        }
        float near_h = idShelterHeight(xy + dirs[k] * 0.4);
        for (int r = 1; r <= 2; ++r)
        {
            float at = 0.4 * float(r);
            float far_h = idShelterHeight(xy + dirs[k] * (at + 0.4));
            // over a metre up, and 23 cm higher 40 cm on (30 degrees)
            if (near_h > surface + 1.0 && far_h > near_h + 0.23)
            {
                eave = max(eave, 1.0 - (at - 0.4) / 0.8 * 0.6);
            }
            near_h = far_h;
        }
    }
    return min(1.0 + drift + eave, ID_SNOW_PILE_MAX);
}

float idRainWetMemory(vec3 agent)
{
    float extent = id_wet_rect.z;
    if (extent <= 0.0)
    {
        return -1.0;
    }
    int size = textureSize(id_wet_map, 0).x;
    vec2 pos = (agent.xy - id_wet_rect.xy) / extent * float(size) - 0.5;
    if (any(lessThan(pos, vec2(0.0))) || any(greaterThan(pos, vec2(float(size - 1)))))
    {
        return -1.0;
    }
    ivec2 i = ivec2(floor(pos));
    vec2 f = fract(pos);
    ivec2 last = ivec2(size - 1);
    vec4 w = vec4(0.0);
    for (int k = 0; k < 4; ++k)
    {
        vec4 s = texelFetch(id_wet_map, min(i + ivec2(k & 1, k >> 1), last), 0);
        w[k] = smoothstep(-0.3, -0.05, agent.z - s.x) * s.y;
    }
    return mix(mix(w.x, w.y, f.x), mix(w.z, w.w, f.x), f.y);
}

float idRainSnowMemory(vec2 agent_xy)
{
    float extent = id_wet_rect.z;
    if (extent <= 0.0)
    {
        return 0.0;
    }
    int size = textureSize(id_wet_map, 0).x;
    vec2 pos = (agent_xy - id_wet_rect.xy) / extent * float(size) - 0.5;
    if (any(lessThan(pos, vec2(0.0))) || any(greaterThan(pos, vec2(float(size - 1)))))
    {
        return 0.0;
    }
    ivec2 i = ivec2(floor(pos));
    vec2 f = fract(pos);
    ivec2 last = ivec2(size - 1);
    float a = texelFetch(id_wet_map, i, 0).z;
    float b = texelFetch(id_wet_map, min(i + ivec2(1, 0), last), 0).z;
    float c = texelFetch(id_wet_map, min(i + ivec2(0, 1), last), 0).z;
    float d = texelFetch(id_wet_map, min(i + ivec2(1, 1), last), 0).z;
    return mix(mix(a, b, f.x), mix(c, d, f.x), f.y);
}

float idRainTerrain(vec2 agent_xy)
{
    float extent = id_ground_rect.z;
    if (extent <= 0.0)
    {
        return -1.0e9;
    }
    vec2 uv = (agent_xy - id_ground_rect.xy) / extent;
    if (any(lessThan(uv, vec2(0.0))) || any(greaterThan(uv, vec2(1.0))))
    {
        return -1.0e9;
    }
    int size = textureSize(id_ground_map, 0).x;
    vec2 pos = clamp(uv * float(size) - 0.5, vec2(0.0), vec2(float(size - 1)));
    ivec2 i = ivec2(floor(pos));
    ivec2 j = min(i + ivec2(1), ivec2(size - 1));
    vec2 f = fract(pos);
    float a = texelFetch(id_ground_map, i, 0).r;
    float b = texelFetch(id_ground_map, ivec2(j.x, i.y), 0).r;
    float c = texelFetch(id_ground_map, ivec2(i.x, j.y), 0).r;
    float d = texelFetch(id_ground_map, j, 0).r;
    if (min(min(a, b), min(c, d)) < -1.0e3)
    {
        return -1.0e9;
    }
    return mix(mix(a, b, f.x), mix(c, d, f.x), f.y);
}

vec2 idRainTerrainShape(vec2 agent_xy, float h)
{
    float around = 0.0;
    for (int k = 0; k < 8; ++k)
    {
        float a = float(k) * 0.7853982;
        around += idRainTerrain(agent_xy + vec2(cos(a), sin(a)) * 1.5);
    }
    float gx = idRainTerrain(agent_xy + vec2(0.5, 0.0)) - idRainTerrain(agent_xy - vec2(0.5, 0.0));
    float gy = idRainTerrain(agent_xy + vec2(0.0, 0.5)) - idRainTerrain(agent_xy - vec2(0.0, 0.5));
    return vec2(around / 8.0 - h, length(vec2(gx, gy)));
}

uniform vec4 id_wet_time;   // x rain clock (s, wrapped), y rain liquid (0 when snowing), z quality 0..2, w 0

const float ID_RAIN_RING_LEAD = 0.027;

int idRainQuality()
{
    return int(id_wet_time.z + 0.5);
}

float idWaterHashU32(uint value)
{
    uint h = value;
    h = (h ^ (h >> 16u)) * 0x7feb352du;
    h = (h ^ (h >> 15u)) * 0x846ca68bu;
    return float((h ^ (h >> 16u)) >> 8u) / 16777216.0;
}

vec2 idWaterFxHash(vec2 p)
{
    uvec2 bits = floatBitsToUint(p);
    return vec2(idWaterHashU32(bits.x ^ (bits.y * 0x9e3779b9u)),
                idWaterHashU32(bits.y ^ (bits.x * 0x85ebca6bu) ^ 0x68bc21ebu));
}

float idWaterFxNoise(vec2 p)
{
    vec2 i = floor(p);
    vec2 f = fract(p);
    vec2 w = f * f * (3.0 - 2.0 * f);
    return mix(mix(idWaterFxHash(i).x, idWaterFxHash(i + vec2(1.0, 0.0)).x, w.x),
               mix(idWaterFxHash(i + vec2(0.0, 1.0)).x, idWaterFxHash(i + vec2(1.0, 1.0)).x, w.x), w.y);
}

float idSnowNoise(vec2 p)
{
    vec2 i = floor(p);
    vec2 f = fract(p);
    vec2 u = f * f * (3.0 - 2.0 * f);
    uint x0 = uint(int(i.x)) * 73856093u;
    uint x1 = uint(int(i.x + 1.0)) * 73856093u;
    uint y0 = uint(int(i.y)) * 19349663u;
    uint y1 = uint(int(i.y + 1.0)) * 19349663u;
    float a = idRainRand(idRainHash(x0 ^ y0));
    float b = idRainRand(idRainHash(x1 ^ y0));
    float c = idRainRand(idRainHash(x0 ^ y1));
    float d = idRainRand(idRainHash(x1 ^ y1));
    return mix(mix(a, b, u.x), mix(c, d, u.x), u.y);
}

float idRainRingDetail(float footprint)
{
    return 1.0 - smoothstep(0.015, 0.045, footprint);
}

float idRainRingSpacing(float footprint, float fine)
{
    return clamp(footprint * 5.0, fine, 0.105);
}

vec2 idRainRippleBend(vec2 xy)
{
    return vec2(idWaterFxNoise(xy * 0.35 + vec2(3.7, 9.1)), idWaterFxNoise(xy * 0.35 + vec2(11.3, 1.9))) - 0.5;
}

vec2 idRainRipplesLayer(vec2 world_xy, float time, float cell, float period, uint salt, vec2 bend, float fine, float spacing)
{
    float k = 6.2831853 / spacing;
    float lead = ID_RAIN_RING_LEAD;
    float angle = 0.43 + float(salt % 1009u) * 0.0061;
    float ca = cos(angle);
    float sa = sin(angle);
    vec2 xy = vec2(ca * world_xy.x + sa * world_xy.y, ca * world_xy.y - sa * world_xy.x) + bend * cell;
    vec2 base = floor(xy / cell);
    vec2 slope = vec2(0.0);
    for (int j = -1; j <= 1; ++j)
    {
        for (int i = -1; i <= 1; ++i)
        {
            vec2 c = base + vec2(float(i), float(j));
            uint cell_seed = (uint(int(c.x)) * 73856093u) ^ (uint(int(c.y)) * 19349663u) ^ salt;
            float own = period * (0.7 + 0.6 * idRainRand(cell_seed + 7u));
            float phase = time / own + idRainRand(cell_seed + 2u);
            float age = fract(phase);
            uint seed = cell_seed ^ (uint(int(floor(phase))) * 2654435761u);
            if (idRainRand(seed + 5u) < 0.15)
            {
                continue;
            }
            vec2 offset = vec2(idRainRand(seed), idRainRand(seed + 1u));
            float size = 0.5 + idRainRand(seed + 3u);
            vec2 centre = (c + offset) * cell;
            vec2 d = xy - centre;
            float dist = length(d);
            float radius = age * (cell - 2.2 * lead) * (0.35 + 0.65 * smoothstep(0.5, 1.4, size));
            float x = dist - radius;
            float train = min(radius * 0.45 + lead, spacing * (0.6 + 1.2 * smoothstep(0.6, 1.3, size)));
            float edge = x / (x > 0.0 ? lead : train);
            float fade = smoothstep(0.0, 0.04, age) * (1.0 - smoothstep(0.5, 1.0, age)) / sqrt(1.0 + radius * 3.0 / cell);
            float ring = exp(-edge * edge) * fade * min(size, 1.0) * smoothstep(0.0, lead, dist);
            slope += d / max(dist, 1e-4) * ring * sin(k * x - 6.2831853 * 0.25 * radius / fine);
        }
    }
    return vec2(ca * slope.x - sa * slope.y, sa * slope.x + ca * slope.y);
}

vec2 idRainChopLayer(vec2 xy, float angle, float scale, vec2 drift)
{
    float ca = cos(angle);
    float sa = sin(angle);
    vec2 p = vec2(ca * xy.x + sa * xy.y, ca * xy.y - sa * xy.x) * scale + drift;
    vec2 i = floor(p);
    vec2 f = p - i;
    vec2 w = f * f * (3.0 - 2.0 * f);
    vec2 dw = 6.0 * f * (1.0 - f);
    float a = idWaterFxHash(i).x;
    float b = idWaterFxHash(i + vec2(1.0, 0.0)).x;
    float c = idWaterFxHash(i + vec2(0.0, 1.0)).x;
    float d = idWaterFxHash(i + vec2(1.0, 1.0)).x;
    float k = a - b - c + d;
    vec2 g = vec2(dw.x * (b - a + k * w.y), dw.y * (c - a + k * w.x));
    return vec2(ca * g.x - sa * g.y, sa * g.x + ca * g.y);
}

vec2 idRainChop(vec2 xy, float time)
{
    return (idRainChopLayer(xy, 0.61, 6.0, vec2(time * 1.7, -time * 1.1))
        + idRainChopLayer(xy, 2.13, 10.0, vec2(-time * 2.3, time * 1.9) + 17.0) * 0.7) * 1.1;
}

vec2 idRainWaterChurn(vec2 xy, float time, float heavy, float footprint)
{
    float detail = idRainRingDetail(footprint);
    if (detail <= 0.0)
    {
        return vec2(0.0);
    }
    int quality = idRainQuality();
    vec2 bend = idRainRippleBend(xy);
    vec2 slope = idRainRipplesLayer(xy, time, 0.6, 1.7, 0u, bend, 0.06, idRainRingSpacing(footprint, 0.06));
    if (quality >= 1 && heavy > 0.1)
    {
        slope += idRainRipplesLayer(xy + vec2(0.21, 0.37), time, 0.37, 1.1, 0x165667b1u, bend, 0.045, idRainRingSpacing(footprint, 0.045)) * smoothstep(0.1, 0.5, heavy);
    }
    if (quality >= 2 && heavy > 0.4)
    {
        slope += idRainRipplesLayer(xy + vec2(0.53, 0.11), time, 0.23, 0.7, 0x85ebca6bu, bend, 0.035, idRainRingSpacing(footprint, 0.035)) * smoothstep(0.4, 0.85, heavy);
    }
    slope *= 1.0 - 0.5 * smoothstep(0.6, 1.0, heavy);
    slope += idRainChop(xy, time) * 0.2 * heavy * heavy;
    return slope * detail;
}

float idRainSplashMist(float heavy, float view_up)
{
    float h = smoothstep(0.35, 1.0, heavy);
    float path = 0.1 / max(abs(view_up), 0.05);
    return (1.0 - exp(-path * 2.0 * h)) * 0.25;
}

vec3 idRainDull(vec3 c, float amount)
{
    if (amount <= 0.0)
    {
        return c;
    }
    return mix(c, vec3(dot(c, vec3(0.2126, 0.7152, 0.0722))), amount);
}

// Open water: xy the rain's tilt of the wave normal, z how much the reflection dulls, w the splash mist
vec4 idRainOnWater(vec3 agent, vec2 pattern_xy, float dist, float footprint, float view_up)
{
    float heavy = id_wet_time.y;
    if (heavy <= 0.0)
    {
        return vec4(0.0);
    }
    float far = 1.0 - smoothstep(120.0, 200.0, dist);
    if (far <= 0.0)
    {
        return vec4(0.0);
    }
    float open = far;
    if (dist < 60.0)
    {
        open *= mix(1.0 - idRainShelteredSlanted(agent + vec3(0.0, 0.0, 0.1)), 1.0, smoothstep(45.0, 60.0, dist));
    }
    float reach = 1.0 - smoothstep(30.0, 45.0, dist);
    vec2 slope = vec2(0.0);
    if (reach > 0.0)
    {
        slope = idRainWaterChurn(pattern_xy, id_wet_time.x, heavy, footprint) * (0.35 * sqrt(heavy) * reach * open);
    }
    return vec4(slope, smoothstep(0.35, 1.0, heavy) * open, idRainSplashMist(heavy, view_up) * open);
}
