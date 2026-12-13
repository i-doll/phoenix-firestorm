/**
 * @file class1/deferred/idWeatherFogF.glsl
 * @brief <ID> Weather fog: the height fog lying on the ground around the camera and kept out from under roofs.
 *
 * Part of Five's custom Firestorm fork.
 */

uniform vec4 fs_height_fog;         // fsHeightFogF.glsl: density, falloff, the camera's ground above the water, max opacity

uniform vec4 id_fog_view;           // xyz the camera (agent space), w 1 in the main view
uniform vec3 id_fog_axes_x;         // the agent's east, north and up in view space
uniform vec3 id_fog_axes_y;
uniform vec3 id_fog_axes_z;
uniform vec4 id_fog_ground_rect;    // xy agent corner, z side (m, 0 without a map), w the water's height (agent z)
uniform vec4 id_fog_shelter_rect;   // xy agent corner, z side (m, 0 without a map)

#if __VERSION__ >= 420
layout(binding = 53) uniform sampler2D id_fog_ground_map;   // RG32F: the ground as it is, smoothed (agent z)
layout(binding = 55) uniform sampler2D id_fog_shelter_map;  // R32F: the topmost surface (agent z)
#else
uniform sampler2D id_fog_ground_map;
uniform sampler2D id_fog_shelter_map;
#endif

const float ID_FOG_SHELTER_CLEARANCE = 0.5;

float fsHeightFogPrimitive(float h, float k);

// Bilinear between the ground map's texel centres; false off the map
bool idFogGroundSample(vec2 xy, out vec2 ground)
{
    ground = vec2(0.0);
    vec4 r = id_fog_ground_rect;
    if (r.z <= 0.0)
    {
        return false;
    }
    vec2 uv = (xy - r.xy) / r.z;
    if (any(lessThan(uv, vec2(0.0))) || any(greaterThan(uv, vec2(1.0))))
    {
        return false;
    }
    ivec2 size = textureSize(id_fog_ground_map, 0);
    vec2 pos = clamp(uv * vec2(size) - 0.5, vec2(0.0), vec2(size - ivec2(1)));
    ivec2 i = ivec2(floor(pos));
    ivec2 j = min(i + ivec2(1), size - ivec2(1));
    vec2 f = fract(pos);
    vec2 a = texelFetch(id_fog_ground_map, i, 0).xy;
    vec2 b = texelFetch(id_fog_ground_map, ivec2(j.x, i.y), 0).xy;
    vec2 c = texelFetch(id_fog_ground_map, ivec2(i.x, j.y), 0).xy;
    vec2 d = texelFetch(id_fog_ground_map, j, 0).xy;
    ground = mix(mix(a, b, f.x), mix(c, d, f.x), f.y);
    return true;
}

// The ground's surface under xy (agent z), far below everything off the map
float idFogGroundRaw(vec2 xy)
{
    vec2 ground;
    return idFogGroundSample(xy, ground) ? ground.x : -1.0e9;
}

// The smoothed level the fog lies on under xy (agent z), the camera's off the map
float idFogGroundLevel(vec2 xy)
{
    vec2 ground;
    return idFogGroundSample(xy, ground) ? ground.y : fs_height_fog.z + id_fog_ground_rect.w;
}

// The topmost surface over xy (agent z), far below everything off the map
float idFogShelterTop(vec2 xy)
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

// The share of the way from the camera to end under cover: the camera, the middle and the end, each 1 under a roof
float idFogCover(vec3 cam, vec3 mid, vec3 end)
{
    float cover = (idFogShelterTop(cam.xy) > cam.z + ID_FOG_SHELTER_CLEARANCE) ? 1.0 : 0.0;
    cover += (idFogShelterTop(mid.xy) > mid.z + ID_FOG_SHELTER_CLEARANCE) ? 1.0 : 0.0;
    cover += (idFogShelterTop(end.xy) > end.z + ID_FOG_SHELTER_CLEARANCE) ? 1.0 : 0.0;
    return cover * (1.0 / 3.0);
}

// Optical depth of len metres of fog from ha to hb metres above its base, fsHeightFogOpacity's integral
float idFogDepth(float ha, float hb, float len)
{
    float k = max(fs_height_fog.y, 0.0);
    float dh = hb - ha;
    float mean_density;
    if (abs(dh) < 0.5)
    {
        mean_density = exp(-k * max(0.5 * (ha + hb), 0.0));
    }
    else
    {
        mean_density = (fsHeightFogPrimitive(hb, k) - fsHeightFogPrimitive(ha, k)) / dh;
    }
    return fs_height_fog.x * len * mean_density;
}

// fsHeightFog's opacity over dist metres along view_dir: in the main view each half of the way lies on the smoothed
// ground under its ends, and thins by cover, its share under a roof. Elsewhere, and for the sky, plain with cover 0.
float idWeatherFogOpacity(vec3 view_dir, float dist, float h0, float rise, bool sky, float plain, out float cover)
{
    cover = 0.0;
    if (sky || id_fog_view.w < 0.5 || dist <= 1e-3)
    {
        return plain;
    }
    vec3 dir = vec3(dot(view_dir, id_fog_axes_x), dot(view_dir, id_fog_axes_y), dot(view_dir, id_fog_axes_z));
    vec3 cam = id_fog_view.xyz;
    float half_dist = 0.5 * dist;
    vec3 mid = cam + dir * half_dist;
    vec3 end = cam + dir * dist;

    float water = id_fog_ground_rect.w;
    float g0 = idFogGroundLevel(cam.xy) - water;
    float gm = idFogGroundLevel(mid.xy) - water;
    float g1 = idFogGroundLevel(end.xy) - water;
    float base_near = 0.5 * (g0 + gm);
    float base_far = 0.5 * (gm + g1);

    float e0 = h0 + fs_height_fog.z;
    float em = e0 + rise * half_dist;
    float e1 = e0 + rise * dist;
    float depth = idFogDepth(e0 - base_near, em - base_near, half_dist) + idFogDepth(em - base_far, e1 - base_far, half_dist);
    cover = idFogCover(cam, mid, end);
    depth *= 1.0 - cover;
    return min(1.0 - exp(-depth), fs_height_fog.w);
}
