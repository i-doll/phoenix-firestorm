/**
 * @file class1/deferred/idRainV.glsl
 * @brief <ID> Weather: the falling drops and flakes near the camera (Aurora env.wgsl vs_rain).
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
uniform vec4 id_rain_style;         // x liquid thickness, y fall speed, z flutter

out vec3 vary_rain_world;
out vec2 vary_rain_uv;
out vec3 vary_rain_side;
out float vary_rain_life;

float idRainRand(uint n);
bool idRainSnowing();

const vec3 ID_RAIN_BOX = vec3(44.0, 44.0, 30.0);
const float ID_RAIN_EXPOSURE = 0.05;
const float ID_RAIN_MIN_PX = 1.3;

const vec2 ID_RAIN_CORNERS[6] = vec2[6](vec2(-1.0, -1.0), vec2(1.0, -1.0), vec2(1.0, 1.0),
                                        vec2(-1.0, -1.0), vec2(1.0, 1.0), vec2(-1.0, 1.0));

vec4 idRainClip(vec3 agent)
{
    return id_rain_view_proj * vec4(agent, 1.0);
}

void main()
{
    uint instance = uint(gl_InstanceID);
    uint seed = instance * 4u;
    vec3 base = vec3(idRainRand(seed), idRainRand(seed + 1u), idRainRand(seed + 2u)) * ID_RAIN_BOX;
    float heavy = id_rain_look.x;
    bool snow = idRainSnowing();
    float diameter = min(0.9 + heavy * 0.6 - log(1.0 - idRainRand(seed + 3u) * 0.999) * (0.5 + heavy), 6.0);
    float speed = 9.65 - 10.3 * exp(-0.6 * diameter);
    float carried = 0.8 + speed * 0.04;
    if (snow)
    {
        float k = idRainRand(seed + 3u);
        diameter = (2.0 + (8.0 + heavy * 2.0) * k * k) * id_rain_look.z;
        speed = 0.5 + 0.08 * min(diameter, 12.0) + idRainRand(seed + 5u) * 0.3;
        carried = 1.0;
        speed *= id_rain_style.y;
    }
    float time = id_rain_cam.w;
    vec3 velocity = vec3(id_rain_wind.zw * carried, -speed);
    vec3 cam = id_rain_cam.xyz;
    vec3 corner = cam - ID_RAIN_BOX * vec3(0.5, 0.5, 0.35);
    vec3 moved = base + vec3(id_rain_wind.xy * carried, -speed * time);
    vec3 pos = corner + (moved - corner - floor((moved - corner) / ID_RAIN_BOX) * ID_RAIN_BOX);
    if (snow)
    {
        float gusty = 1.0 + 0.04 * length(id_rain_wind.zw);
        float radius = (0.04 + 0.26 * idRainRand(seed + 6u)) * gusty * id_rain_style.z;
        float turn = 6.2831853 / (1.0 + 2.0 * idRainRand(seed + 7u)) * (idRainRand(seed + 8u) < 0.5 ? -1.0 : 1.0);
        float a = time * turn + idRainRand(seed + 9u) * 6.2831853;
        pos += vec3(cos(a), sin(a), 0.0) * radius;
        velocity += vec3(-sin(a), cos(a), 0.0) * radius * turn;
    }

    vec3 box_centre = cam + ID_RAIN_BOX * vec3(0.0, 0.0, 0.15);
    pos += id_rain_anchor_agent;
    cam += id_rain_anchor_agent;
    box_centre += id_rain_anchor_agent;

    vec3 axis = normalize(velocity);
    vec3 to_cam = cam - pos;
    float dist = length(to_cam);
    vec3 side = normalize(cross(axis, to_cam / max(dist, 0.001)) + vec3(1e-5, 0.0, 0.0));
    float length_m = snow ? diameter * 0.001 + length(velocity) * 0.012 : speed * ID_RAIN_EXPOSURE;
    vec4 clip0 = idRainClip(pos);
    vec4 clip1 = idRainClip(pos + side);
    float px_per_m = length((clip1.xy / max(clip1.w, 1e-3) - clip0.xy / max(clip0.w, 1e-3)) * id_rain_screen.xy * 0.5);
    float real = diameter * 0.001;
    float width = max(real, ID_RAIN_MIN_PX / max(px_per_m, 1e-3)) * 0.5;
    float coverage = clamp(real / (width * 2.0), 0.0, 1.0);
    vec2 c = ID_RAIN_CORNERS[gl_VertexID % 6];
    vec3 world = pos + side * c.x * width + axis * c.y * length_m * 0.5;

    vec3 local = abs(pos - box_centre) / (ID_RAIN_BOX * 0.5);
    float edge = max(max(local.x, local.y), local.z);
    float life = smoothstep(0.35, 1.6, dist) * (1.0 - smoothstep(0.62, 0.95, edge)) * pow(coverage, 0.6);

    gl_Position = idRainClip(world);
    vary_rain_world = world;
    vary_rain_uv = c;
    vary_rain_side = side;
    vary_rain_life = life;
}
