/**
 * @file class1/deferred/idWeatherFogF.glsl
 * @brief <ID> Weather fog: the height fog lying on the ground around the camera and kept out from under roofs, and
 * the volume's density, shaped by a drifting noise.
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
uniform vec4 id_fog_noise;          // xyz the noise's offset (agent m), w its strength (0 without the noise)
uniform vec4 id_fog_flow_rect;      // xyz the flow grid's agent corner, w a cell's side (m, 0 without the flow)
uniform vec3 id_fog_flow_cells;     // the flow grid's cells

#if __VERSION__ >= 420
layout(binding = 53) uniform sampler2D id_fog_ground_map;   // RG32F: the ground as it is, smoothed (agent z)
layout(binding = 55) uniform sampler2D id_fog_shelter_map;  // R32F: the topmost surface (agent z)
layout(binding = 50) uniform sampler3D id_fog_noise_map;    // R8, 96 m a tile, mipmapped
layout(binding = 56) uniform sampler3D id_fog_flow_map;     // R16F: how open the air is, 0..1 (idWeatherFogFlowC.glsl)
#else
uniform sampler2D id_fog_ground_map;
uniform sampler2D id_fog_shelter_map;
uniform sampler3D id_fog_noise_map;
uniform sampler3D id_fog_flow_map;
#endif

const float ID_FOG_SHELTER_CLEARANCE = 0.5;
const float ID_FOG_NOISE_PERIOD = 96.0;
const float ID_FOG_GROUND_LIFT = 0.25;

float fsHeightFogPrimitive(float h, float k);
float fsHeightFogOpacity(float h0, float h1, float dist, float density_scale);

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

// The share of the air at p under no roof: the shelter map's four texels around it, weighed as a filtered compare
float idFogSkyOpen(vec3 p)
{
    vec4 r = id_fog_shelter_rect;
    if (r.z <= 0.0)
    {
        return 1.0;
    }
    vec2 uv = (p.xy - r.xy) / r.z;
    if (any(lessThan(uv, vec2(0.0))) || any(greaterThanEqual(uv, vec2(1.0))))
    {
        return 1.0;
    }
    ivec2 size = textureSize(id_fog_shelter_map, 0);
    vec2 pos = uv * vec2(size) - 0.5;
    ivec2 i = clamp(ivec2(floor(pos)), ivec2(0), size - ivec2(1));
    ivec2 j = min(i + ivec2(1), size - ivec2(1));
    vec2 f = clamp(pos - floor(pos), vec2(0.0), vec2(1.0));
    float top = p.z + ID_FOG_SHELTER_CLEARANCE;
    float a = (texelFetch(id_fog_shelter_map, i, 0).r > top) ? 1.0 : 0.0;
    float b = (texelFetch(id_fog_shelter_map, ivec2(j.x, i.y), 0).r > top) ? 1.0 : 0.0;
    float c = (texelFetch(id_fog_shelter_map, ivec2(i.x, j.y), 0).r > top) ? 1.0 : 0.0;
    float d = (texelFetch(id_fog_shelter_map, j, 0).r > top) ? 1.0 : 0.0;
    return 1.0 - mix(mix(a, b, f.x), mix(c, d, f.x), f.y);
}

// Where p lies in the flow grid (0..1 across it), read half a cell up: false outside it or without the flow
bool idFogFlowCoord(vec3 p, out vec3 c)
{
    float cell = id_fog_flow_rect.w;
    c = vec3(0.0);
    if (cell <= 0.0)
    {
        return false;
    }
    c = (p + vec3(0.0, 0.0, 0.5 * cell) - id_fog_flow_rect.xyz) / (id_fog_flow_cells * cell);
    return all(greaterThan(c, vec3(0.0))) && all(lessThan(c, vec3(1.0)));
}

// How open the air at p is (Aurora fog_open): the flow grid's, toward the shelter map's over its last 2 m, and the
// shelter map's past it
float idFogOpen(vec3 p)
{
    float sky = idFogSkyOpen(p);
    vec3 c;
    if (!idFogFlowCoord(p, c))
    {
        return sky;
    }
    float flow = textureLod(id_fog_flow_map, c, 0.0).r;
    vec3 edge = min(min(c, vec3(1.0) - c) * id_fog_flow_cells * id_fog_flow_rect.w, vec3(2.0));
    return mix(sky, flow, min(min(edge.x, edge.y), edge.z) * 0.5);
}

// How open the air at p is by the flow grid alone (Aurora fog_air), 1 where it does not reach
float idFogAir(vec3 p)
{
    vec3 c;
    return idFogFlowCoord(p, c) ? textureLod(id_fog_flow_map, c, 0.0).r : 1.0;
}

// The inject's extinction at view_pos, footprint metres wide (Aurora fog_density): in the main view the fog's density
// thinning above the smoothed ground, shaped by the drifting noise read as coarse as the footprint, as much as the air is open;
// a point under the ground takes the fog just above it. Elsewhere plain, open 1.
float idWeatherFogDensity(vec3 view_pos, float footprint, float plain, out float open)
{
    open = 1.0;
    if (id_fog_view.w < 0.5)
    {
        return plain;
    }
    vec3 p = id_fog_view.xyz + vec3(dot(view_pos, id_fog_axes_x), dot(view_pos, id_fog_axes_y), dot(view_pos, id_fog_axes_z));
    vec3 at = vec3(p.xy, max(p.z, idFogGroundRaw(p.xy) + ID_FOG_GROUND_LIFT));
    open = idFogOpen(at);
    float share = exp(-max(fs_height_fog.y, 0.0) * max(at.z - idFogGroundLevel(at.xy), 0.0));
    float shape = 1.0;
    if (id_fog_noise.w > 0.0)
    {
        vec3 q = at + id_fog_noise.xyz;
        float big_level = max(log2(footprint * float(textureSize(id_fog_noise_map, 0).x) / ID_FOG_NOISE_PERIOD), 0.0);
        float big = textureLod(id_fog_noise_map, q / ID_FOG_NOISE_PERIOD, big_level).r;
        float small = textureLod(id_fog_noise_map, q / (ID_FOG_NOISE_PERIOD * 0.25) + vec3(0.37, 0.11, 0.71), big_level + 2.0).r;
        float n = big * 0.7 + small * 0.3;
        float erosion = mix(0.15, 0.55, 1.0 - share);
        shape = mix(1.0, clamp((n - erosion) / (1.0 - erosion) * 1.8, 0.0, 2.0), id_fog_noise.w);
    }
    return fs_height_fog.x * share * shape * open;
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

vec3 idFogAgentDir(vec3 view_dir)
{
    return vec3(dot(view_dir, id_fog_axes_x), dot(view_dir, id_fog_axes_y), dot(view_dir, id_fog_axes_z));
}

// Optical depth from start to end metres along dir (agent space) from the camera, e0 the camera's height above the
// water: each half of the way lies on the smoothed ground under its two ends (Aurora fog_segment)
float idFogStretchDepth(vec3 dir, float start, float end, float e0, float rise)
{
    vec3 cam = id_fog_view.xyz;
    float water = id_fog_ground_rect.w;
    float half_len = 0.5 * (end - start);
    float t_mid = start + half_len;
    float ga = idFogGroundLevel((cam + dir * start).xy) - water;
    float gm = idFogGroundLevel((cam + dir * t_mid).xy) - water;
    float gb = idFogGroundLevel((cam + dir * end).xy) - water;
    float base_near = 0.5 * (ga + gm);
    float base_far = 0.5 * (gm + gb);
    float ea = e0 + rise * start;
    float em = e0 + rise * t_mid;
    float eb = e0 + rise * end;
    return idFogDepth(ea - base_near, em - base_near, half_len) + idFogDepth(em - base_far, eb - base_far, half_len);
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
    vec3 dir = idFogAgentDir(view_dir);
    vec3 cam = id_fog_view.xyz;
    float depth = idFogStretchDepth(dir, 0.0, dist, h0 + fs_height_fog.z, rise);
    cover = idFogCover(cam, cam + dir * (0.5 * dist), cam + dir * dist);
    depth *= 1.0 - cover;
    return min(1.0 - exp(-depth), fs_height_fog.w);
}

// The opacity from start to dist metres along view_dir, past the volume's end: as idWeatherFogOpacity has it without
// cover, plain for the sky
float idWeatherFogStretch(vec3 view_dir, float start, float dist, float h0, float rise, bool sky)
{
    if (dist <= start)
    {
        return 0.0;
    }
    if (sky || id_fog_view.w < 0.5)
    {
        return fsHeightFogOpacity(h0 + rise * start, h0 + rise * dist, dist - start, 1.0);
    }
    float depth = idFogStretchDepth(idFogAgentDir(view_dir), start, dist, h0 + fs_height_fog.z, rise);
    return min(1.0 - exp(-depth), fs_height_fog.w);
}

// The share of the volume's fog a surface view_dir * dist from the camera keeps (Aurora weather_fog): none seen
// from sealed air through sealed air, as a closed room's walls from inside it. 1 for the sky and outside the main view.
float idWeatherFogAirShare(vec3 view_dir, float dist, bool sky)
{
    if (sky || id_fog_view.w < 0.5 || id_fog_flow_rect.w <= 0.0)
    {
        return 1.0;
    }
    vec3 cam = id_fog_view.xyz;
    vec3 end = cam + idFogAgentDir(view_dir) * dist;
    float air = max(max(idFogAir(cam), idFogAir(mix(cam, end, 0.5))), idFogAir(end));
    return smoothstep(0.0, 0.3, air);
}
