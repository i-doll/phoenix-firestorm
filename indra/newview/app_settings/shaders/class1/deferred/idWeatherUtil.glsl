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

uniform sampler2D id_wet_map;     // RGBA32F: x reached height (agent z; 1e9 unknown, -1e9 assumed open), y wetness, z snow (M4; 0 now), w topmost surface
uniform vec4 id_wet_rect;         // xy corner (agent), z extent (m), w level (standing water)
uniform vec4 id_wet_cover;        // x snow lying 0..1, y flags: 1 rain falls, 2 puddles may freeze
uniform sampler2D id_ground_map;  // R32F terrain height, agent z; <= -1e3 no ground
uniform vec4 id_ground_rect;      // xy corner (agent), z extent (0 = none)

bool idRainPuddlesFrozen()
{
    int flags = int(id_wet_cover.y + 0.5);
    return (flags & 2) != 0 && (flags & 1) == 0 && (idRainSnowing() || id_wet_cover.x > 0.05);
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
