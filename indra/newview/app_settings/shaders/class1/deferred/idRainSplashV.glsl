/**
 * @file class1/deferred/idRainSplashV.glsl
 * @brief <ID> Weather: rain splashes, or in snow the flakes that land (Aurora env.wgsl vs_rain_splash, snow_landed).
 *
 * Part of Five's custom Firestorm fork.
 */

/*[EXTRA_CODE_HERE]*/

uniform mat4 id_rain_view_proj;     // agent -> clip, as the scene was rasterised
uniform vec3 id_rain_anchor_agent;  // the lattice's origin in agent space
uniform vec4 id_rain_cam;           // xyz camera in lattice space, w the rain clock (s)
uniform vec4 id_rain_screen;        // w, h, 1/w, 1/h
uniform vec4 id_rain_wind;          // idWeatherUtil.glsl
uniform vec4 id_rain_look;
uniform float id_rain_water;        // agent z of the water

out vec3 vary_rain_world;
out vec2 vary_rain_uv;
out vec3 vary_rain_side;
out float vary_rain_life;

uint idRainHash(uint n);
float idRainRand(uint n);
bool idRainSnowing();
float idShelterHeight(vec2 agent_xy);
float idRainReachedHeight(vec2 agent_xy, float near_z);

const float ID_RAIN_EXPOSURE = 0.05;
const float ID_RAIN_MIN_PX = 1.3;
const float ID_SPLASH_AREA = 36.0;
const float ID_SPLASH_LIFE = 0.28;

const vec2 ID_RAIN_CORNERS[6] = vec2[6](vec2(-1.0, -1.0), vec2(1.0, -1.0), vec2(1.0, 1.0),
                                        vec2(-1.0, -1.0), vec2(1.0, 1.0), vec2(-1.0, 1.0));

vec4 idRainClip(vec3 agent)
{
    return id_rain_view_proj * vec4(agent, 1.0);
}

void idRainSplashNone()
{
    gl_Position = vec4(2.0, 2.0, 0.5, 1.0);
    vary_rain_world = vec3(0.0);
    vary_rain_uv = vec2(0.0);
    vary_rain_side = vec3(1.0, 0.0, 0.0);
    vary_rain_life = 0.0;
}

// A place in a square of the given size around the camera, fixed in the world, in agent space
vec2 idRainWrapped(vec2 base, float area)
{
    vec2 corner = id_rain_cam.xy - vec2(area * 0.5);
    return corner + (base - corner - floor((base - corner) / area) * area) + id_rain_anchor_agent.xy;
}

float idRainPxPerM(vec3 pos, vec3 side)
{
    vec4 clip0 = idRainClip(pos);
    vec4 clip1 = idRainClip(pos + side);
    return length((clip1.xy / max(clip1.w, 1e-3) - clip0.xy / max(clip0.w, 1e-3)) * id_rain_screen.xy * 0.5);
}

void idSnowLanded(uint vertex, uint instance)
{
    uint j = vertex / 6u;
    if (j > 0u)
    {
        idRainSplashNone();
        return;
    }
    uint seed0 = idRainHash(instance * 7u + 2000003u);
    float life_s = 1.0 + idRainRand(seed0) * 1.5;
    float phase = id_rain_cam.w / life_s + idRainRand(seed0 + 1u);
    float age = fract(phase) * life_s;
    uint seed = idRainHash(seed0 ^ (uint(floor(phase)) * 2654435761u));
    vec3 cam = id_rain_cam.xyz + id_rain_anchor_agent;
    float area = 24.0;
    vec2 xy = idRainWrapped(vec2(idRainRand(seed), idRainRand(seed + 1u)) * area, area);
    float surface = idShelterHeight(xy);
    if (surface < -1e8 || surface < id_rain_water || abs(surface - cam.z) > 40.0)
    {
        idRainSplashNone();
        return;
    }
    if (idRainReachedHeight(xy, cam.z) > surface + 0.05)
    {
        idRainSplashNone();
        return;
    }
    float over_camera = idShelterHeight(cam.xy);
    if (surface > cam.z && over_camera > cam.z + 0.3)
    {
        idRainSplashNone();
        return;
    }
    float k = idRainRand(seed + 3u);
    float real = (2.0 + 8.0 * k * k) * id_rain_look.z * 0.001;
    vec3 pos = vec3(xy, surface + 0.02);
    vec3 to_cam = cam - pos;
    float dist = length(to_cam);
    if (dist > 16.0)
    {
        idRainSplashNone();
        return;
    }
    float a = idRainRand(seed + 4u) * 6.2831853;
    vec3 side = vec3(cos(a), sin(a), 0.0);
    vec3 ahead = vec3(-sin(a), cos(a), 0.0);
    float px_per_m = idRainPxPerM(pos, side);
    float width = max(real * 0.5, ID_RAIN_MIN_PX / max(px_per_m, 1e-3) * 0.5);
    float coverage = clamp(real / (width * 2.0), 0.0, 1.0);
    vec2 c = ID_RAIN_CORNERS[vertex % 6u];
    vec3 world = pos + side * c.x * width + ahead * c.y * width;
    gl_Position = idRainClip(world);
    vary_rain_world = world;
    vary_rain_uv = c;
    vary_rain_side = side;
    vary_rain_life = smoothstep(0.0, 0.06, age) * (1.0 - smoothstep(0.25 * life_s, life_s, age))
        * (1.0 - smoothstep(10.0, 16.0, dist)) * smoothstep(0.3, 1.0, dist) * pow(coverage, 0.6);
}

void idRainSplash(uint vertex, uint instance)
{
    float heavy = id_rain_look.x;
    uint seed0 = idRainHash(instance * 7u + 1000003u);
    float period = 0.6 + idRainRand(seed0) * 0.6;
    float phase = id_rain_cam.w / period + idRainRand(seed0 + 1u);
    float age = fract(phase) * period;
    if (age > ID_SPLASH_LIFE)
    {
        idRainSplashNone();
        return;
    }
    uint seed = idRainHash(seed0 ^ (uint(floor(phase)) * 2654435761u));

    vec3 cam = id_rain_cam.xyz + id_rain_anchor_agent;
    vec2 xy = idRainWrapped(vec2(idRainRand(seed), idRainRand(seed + 1u)) * ID_SPLASH_AREA, ID_SPLASH_AREA);
    float surface = idShelterHeight(xy);
    float ground = max(surface, id_rain_water);
    if (ground < -1e8 || abs(ground - cam.z) > 40.0)
    {
        idRainSplashNone();
        return;
    }
    if (surface > -1e8 && idRainReachedHeight(xy, cam.z) > surface + 0.05)
    {
        idRainSplashNone();
        return;
    }

    uint j = vertex / 6u;
    uint ds = seed + 10u + j * 5u;
    float angle = idRainRand(ds) * 6.2831853;
    float force = 0.6 + 0.6 * heavy;
    float outward = (0.35 + idRainRand(ds + 1u) * 0.75) * force;
    float upward = (0.7 + idRainRand(ds + 2u) * 1.1) * force;
    vec3 v0 = vec3(cos(angle) * outward, sin(angle) * outward, upward);
    vec3 pos = vec3(xy, ground + 0.01) + v0 * age + vec3(0.0, 0.0, -4.9 * age * age);
    if (pos.z < ground)
    {
        idRainSplashNone();
        return;
    }
    vec3 velocity = v0 + vec3(0.0, 0.0, -9.8 * age);
    vec3 to_cam = cam - pos;
    float dist = length(to_cam);
    if (dist > 20.0)
    {
        idRainSplashNone();
        return;
    }

    float speed = max(length(velocity), 0.05);
    vec3 axis = velocity / speed;
    vec3 side = normalize(cross(axis, to_cam / max(dist, 0.001)) + vec3(1e-5, 0.0, 0.0));
    float px_per_m = idRainPxPerM(pos, side);
    float real = (0.6 + idRainRand(ds + 3u) * 0.6) * 0.001;
    float width = max(real, ID_RAIN_MIN_PX / max(px_per_m, 1e-3)) * 0.5;
    float coverage = clamp(real / (width * 2.0), 0.0, 1.0);
    float length_m = max(speed * ID_RAIN_EXPOSURE * 0.6, 0.004);
    vec2 c = ID_RAIN_CORNERS[vertex % 6u];
    vec3 world = pos + side * c.x * width + axis * c.y * length_m * 0.5;

    gl_Position = idRainClip(world);
    vary_rain_world = world;
    vary_rain_uv = c;
    vary_rain_side = side;
    vary_rain_life = (1.0 - age / ID_SPLASH_LIFE) * (1.0 - smoothstep(10.0, 20.0, dist)) * smoothstep(0.3, 1.0, dist)
        * pow(coverage, 0.6) * 1.6;
}

void main()
{
    uint vertex = uint(gl_VertexID);
    uint instance = uint(gl_InstanceID);
    if (idRainSnowing())
    {
        idSnowLanded(vertex, instance);
    }
    else
    {
        idRainSplash(vertex, instance);
    }
}
