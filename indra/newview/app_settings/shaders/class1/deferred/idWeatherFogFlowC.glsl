/**
 * @file class1/deferred/idWeatherFogFlowC.glsl
 * @brief <ID> Weather fog: one step of the fog flowing through the grid around the camera (Aurora fog.wgsl flow_step).
 *
 * Part of Five's custom Firestorm fork. Built by idweatherrender.cpp with its #version line in front.
 * A cell open to the sky is full of fog, a wall or a cell under the ground holds none, any other takes the most of
 * its six neighbours', less what a cell's length takes.
 */

layout(local_size_x = 4, local_size_y = 4, local_size_z = 4) in;

layout(binding = 0, r32ui) uniform readonly uimage3D id_fog_flow_solid;   // idWeatherFogWallsF.glsl's stamps
layout(binding = 1, r16f) uniform readonly image3D id_fog_flow_prev;
layout(binding = 2, r16f) uniform writeonly image3D id_fog_flow_out;
layout(binding = 53) uniform sampler2D id_fog_ground_map;   // RG32F: the ground as it is, smoothed (agent z)
layout(binding = 55) uniform sampler2D id_fog_shelter_map;  // R32F: the topmost surface (agent z)

uniform vec4 id_fog_flow;           // xyz the grid's agent corner, w a cell's side (m)
uniform ivec4 id_fog_flow_dims;     // xyz the grid's cells, w the stamp of the walls drawn last
uniform ivec4 id_fog_flow_shift;    // xyz the cells the grid moved (a frame's first step), w 1 when placed afresh
uniform vec4 id_fog_ground_rect;    // xy agent corner, z side (m, 0 without a map)
uniform vec4 id_fog_shelter_rect;   // xy agent corner, z side (m, 0 without a map)

const float ID_FOG_FLOW_REACH = 3.0;
const float ID_FOG_SHELTER_CLEARANCE = 0.5;   // idWeatherFogF.glsl

// idWeatherFogF.glsl's idFogGroundRaw
float idFlowGroundRaw(vec2 xy)
{
    vec4 r = id_fog_ground_rect;
    if (r.z <= 0.0)
    {
        return -1.0e9;
    }
    vec2 uv = (xy - r.xy) / r.z;
    if (any(lessThan(uv, vec2(0.0))) || any(greaterThan(uv, vec2(1.0))))
    {
        return -1.0e9;
    }
    ivec2 size = textureSize(id_fog_ground_map, 0);
    vec2 pos = clamp(uv * vec2(size) - 0.5, vec2(0.0), vec2(size - ivec2(1)));
    ivec2 i = ivec2(floor(pos));
    ivec2 j = min(i + ivec2(1), size - ivec2(1));
    vec2 f = fract(pos);
    float a = texelFetch(id_fog_ground_map, i, 0).x;
    float b = texelFetch(id_fog_ground_map, ivec2(j.x, i.y), 0).x;
    float c = texelFetch(id_fog_ground_map, ivec2(i.x, j.y), 0).x;
    float d = texelFetch(id_fog_ground_map, j, 0).x;
    return mix(mix(a, b, f.x), mix(c, d, f.x), f.y);
}

// idWeatherFogF.glsl's idFogShelterTop
float idFlowShelterTop(vec2 xy)
{
    vec4 r = id_fog_shelter_rect;
    if (r.z <= 0.0)
    {
        return -1.0e9;
    }
    vec2 uv = (xy - r.xy) / r.z;
    if (any(lessThan(uv, vec2(0.0))) || any(greaterThanEqual(uv, vec2(1.0))))
    {
        return -1.0e9;
    }
    ivec2 size = textureSize(id_fog_shelter_map, 0);
    ivec2 texel = clamp(ivec2(uv * vec2(size)), ivec2(0), size - ivec2(1));
    return texelFetch(id_fog_shelter_map, texel, 0).r;
}

// The last step's value at c: past the grid's top or bottom none, past its sides the open air's, none when placed afresh
float idFlowPrev(ivec3 c)
{
    ivec3 dims = id_fog_flow_dims.xyz;
    ivec3 at = c + id_fog_flow_shift.xyz;
    if (at.z < 0 || at.z >= dims.z)
    {
        return 0.0;
    }
    if (any(lessThan(at.xy, ivec2(0))) || any(greaterThanEqual(at.xy, dims.xy)))
    {
        return 1.0;
    }
    if (id_fog_flow_shift.w != 0)
    {
        return 0.0;
    }
    return imageLoad(id_fog_flow_prev, at).x;
}

void main()
{
    ivec3 c = ivec3(gl_GlobalInvocationID);
    if (any(greaterThanEqual(c, id_fog_flow_dims.xyz)))
    {
        return;
    }
    vec3 p = id_fog_flow.xyz + (vec3(c) + 0.5) * id_fog_flow.w;
    float v = 0.0;
    bool solid = (imageLoad(id_fog_flow_solid, c).x >> 1u) == uint(id_fog_flow_dims.w);
    bool under = p.z < idFlowGroundRaw(p.xy) - 1.0;
    if (!solid && !under)
    {
        if (!(idFlowShelterTop(p.xy) > p.z + ID_FOG_SHELTER_CLEARANCE))
        {
            v = 1.0;
        }
        else
        {
            float best = idFlowPrev(c + ivec3(1, 0, 0));
            best = max(best, idFlowPrev(c - ivec3(1, 0, 0)));
            best = max(best, idFlowPrev(c + ivec3(0, 1, 0)));
            best = max(best, idFlowPrev(c - ivec3(0, 1, 0)));
            best = max(best, idFlowPrev(c + ivec3(0, 0, 1)));
            best = max(best, idFlowPrev(c - ivec3(0, 0, 1)));
            v = best * exp(-id_fog_flow.w / ID_FOG_FLOW_REACH);
        }
    }
    imageStore(id_fog_flow_out, c, vec4(v, 0.0, 0.0, 0.0));
}
