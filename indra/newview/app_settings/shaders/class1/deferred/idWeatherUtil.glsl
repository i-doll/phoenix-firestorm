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
