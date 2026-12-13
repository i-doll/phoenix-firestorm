/**
 * @file class1/deferred/idWeatherDebrisV.glsl
 * @brief <ID> Weather debris: a particle's card, streak or point (Aurora debris.wgsl vs_debris).
 *
 * Part of Five's custom Firestorm fork. One instance a slot of the pool idWeatherDebrisC.glsl steps, read as four texels
 * of its buffer; a free slot draws nothing. Leaves and paper are creased cards turned as the particle is, sand a streak
 * along its velocity, embers and motes a point facing the camera.
 */

/*[EXTRA_CODE_HERE]*/

layout(binding = 57) uniform usamplerBuffer id_debris_pool;

uniform mat4 id_debris_view_proj;   // agent -> clip, as the scene was rasterised
uniform float id_debris_pixel;      // a pixel's size (m) a metre from the camera
uniform vec3 id_rain_anchor_agent;
uniform vec4 id_rain_cam;           // xyz camera in lattice space

out vec3 vary_debris_world;
out vec3 vary_debris_normal;
out vec2 vary_debris_uv;
flat out vec4 vary_debris_info;     // x the kind, y the variant, z its life (0..1), w how fast it moves
flat out float vary_debris_shadow;

const uint DD_LEAVES = 1u;
const uint DD_SAND = 2u;
const uint DD_PAPER = 3u;

#if defined(HAS_SUN_SHADOW)
uniform sampler2DShadow shadowMap0;
uniform sampler2DShadow shadowMap1;
uniform sampler2DShadow shadowMap2;
uniform sampler2DShadow shadowMap3;
uniform mat4 shadow_matrix[6];
uniform vec4 shadow_clip;
uniform float shadow_bias;
uniform float shadow_offset;
uniform mat4 id_rain_view;          // agent -> eye
uniform vec3 sun_dir;               // eye space
uniform vec3 moon_dir;
uniform int sun_up_factor;

// The sun's shadow at a particle: one comparison tap in the cascade it is in, moved toward the light as
// sampleDirectionalShadow moves its point; lit beyond the last cascade
float idDebrisSunShadow(vec3 agent)
{
    vec3 light_dir = normalize((sun_up_factor == 1) ? sun_dir : moon_dir);
    vec4 p = vec4((id_rain_view * vec4(agent, 1.0)).xyz + light_dir * shadow_offset * 2.0, 1.0);
    float dist = -p.z;
    vec4 lpos;
    if (dist < shadow_clip.x)
    {
        lpos = shadow_matrix[0] * p;
        lpos.xyz /= lpos.w;
        return textureLod(shadowMap0, vec3(lpos.xy, lpos.z + shadow_bias), 0.0);
    }
    if (dist < shadow_clip.y)
    {
        lpos = shadow_matrix[1] * p;
        lpos.xyz /= lpos.w;
        return textureLod(shadowMap1, vec3(lpos.xy, lpos.z + shadow_bias), 0.0);
    }
    if (dist < shadow_clip.z)
    {
        lpos = shadow_matrix[2] * p;
        lpos.xyz /= lpos.w;
        return textureLod(shadowMap2, vec3(lpos.xy, lpos.z + shadow_bias), 0.0);
    }
    if (dist < shadow_clip.w)
    {
        lpos = shadow_matrix[3] * p;
        lpos.xyz /= lpos.w;
        return textureLod(shadowMap3, vec3(lpos.xy, lpos.z + shadow_bias), 0.0);
    }
    return 1.0;
}
#else
float idDebrisSunShadow(vec3 agent)
{
    return 1.0;
}
#endif

vec3 idDebrisRotate(vec4 q, vec3 v)
{
    vec3 t = 2.0 * cross(q.xyz, v);
    return v + q.w * t + cross(q.xyz, t);
}

void idDebrisNone()
{
    gl_Position = vec4(0.0, 0.0, 2.0, 1.0);
    vary_debris_world = vec3(0.0);
    vary_debris_normal = vec3(0.0, 0.0, 1.0);
    vary_debris_uv = vec2(0.0);
    vary_debris_info = vec4(0.0);
    vary_debris_shadow = 0.0;
}

// A card's 12 corners: two halves either side of its length (x), the middle line raised by the crease
vec2 idDebrisCardCorner(int vertex)
{
    const vec2 quad[6] = vec2[6](vec2(-1.0, 0.0), vec2(1.0, 0.0), vec2(1.0, 1.0),
                                 vec2(-1.0, 0.0), vec2(1.0, 1.0), vec2(-1.0, 1.0));
    float side = (vertex / 6 == 1) ? 1.0 : -1.0;
    vec2 c = quad[vertex % 6];
    return vec2(c.x, c.y * side);
}

void main()
{
    int base = gl_InstanceID * 4;
    vec4 p = uintBitsToFloat(texelFetch(id_debris_pool, base));
    uvec4 vu = texelFetch(id_debris_pool, base + 1);
    vec4 q = uintBitsToFloat(texelFetch(id_debris_pool, base + 2));
    vec4 s = uintBitsToFloat(texelFetch(id_debris_pool, base + 3));
    if (p.w <= 0.0)
    {
        idDebrisNone();
        return;
    }
    vec3 v = uintBitsToFloat(vu.xyz);
    uint state = vu.w;
    uint kind = state & 15u;
    uint variant = (state >> 8u) & 255u;
    float size = s.y;
    vec3 cam = id_rain_cam.xyz + id_rain_anchor_agent;
    int vertex = gl_VertexID % 12;
    vary_debris_info = vec4(float(kind), float(variant), p.w, length(v));

    if (kind == DD_LEAVES || kind == DD_PAPER)
    {
        vec2 c = idDebrisCardCorner(vertex);
        vec2 extent = vec2(1.0, 0.55 + 0.25 * float(variant & 3u) / 3.0);
        float crease = 0.18;
        if (kind == DD_PAPER)
        {
            extent = vec2(1.0, 0.75);
            crease = 0.08 + 0.1 * float(variant & 7u) / 7.0;
        }
        vec3 local = vec3(c.x * extent.x, c.y * extent.y, crease * extent.y * (1.0 - abs(c.y))) * size;
        vec3 world = p.xyz + idDebrisRotate(q, local);
        vec3 half_n = normalize(vec3(0.0, -sign(c.y + 1e-4) * crease, 1.0));
        vary_debris_normal = idDebrisRotate(q, half_n);
        vary_debris_world = world;
        vary_debris_uv = c;
        vary_debris_shadow = idDebrisSunShadow(p.xyz);
        gl_Position = id_debris_view_proj * vec4(world, 1.0);
        return;
    }
    if (vertex >= 6)
    {
        idDebrisNone();
        return;
    }
    const vec2 corners[6] = vec2[6](vec2(-1.0, -1.0), vec2(1.0, -1.0), vec2(1.0, 1.0),
                                    vec2(-1.0, -1.0), vec2(1.0, 1.0), vec2(-1.0, 1.0));
    vec2 c = corners[vertex];
    vec3 to_cam = normalize(cam - p.xyz);
    vec3 along;
    vec3 across;
    float length_m = size;
    float width_m = size;
    if (kind == DD_SAND)
    {
        float speed = length(v);
        along = speed < 1e-3 ? vec3(0.0, 0.0, 1.0) : v / speed;
        length_m = max(speed * 0.025, size);
        width_m = size * 0.6;
        across = normalize(cross(along, to_cam) + vec3(1e-5, 0.0, 0.0));
    }
    else
    {
        across = normalize(cross(vec3(0.0, 0.0, 1.0), to_cam) + vec3(1e-5, 0.0, 0.0));
        along = cross(to_cam, across);
    }
    float dist = distance(cam, p.xyz);
    float widened = max(width_m, dist * id_debris_pixel);
    vec3 world = p.xyz + along * c.y * length_m + across * c.x * widened;
    vary_debris_world = world;
    vary_debris_normal = to_cam;
    vary_debris_uv = c;
    vary_debris_info.z = p.w * min(width_m / widened, 1.0);
    vary_debris_shadow = idDebrisSunShadow(p.xyz);
    gl_Position = id_debris_view_proj * vec4(world, 1.0);
}
