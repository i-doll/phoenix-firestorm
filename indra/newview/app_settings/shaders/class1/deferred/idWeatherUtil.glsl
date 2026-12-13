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
