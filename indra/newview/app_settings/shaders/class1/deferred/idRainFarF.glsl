/**
 * @file class1/deferred/idRainFarF.glsl
 * @brief <ID> Weather: rain and snow beyond the drops, as layers of faint streaks and a veil (Aurora env.wgsl
 * fs_rain_far, rain_far_streaks).
 *
 * Part of Five's custom Firestorm fork.
 */

/*[EXTRA_CODE_HERE]*/

out vec4 frag_color;

uniform sampler2D depthMap;
uniform mat4 id_rain_view;              // agent -> eye
uniform mat4 id_rain_inv_proj;          // clip -> eye, jittered, for the depth buffer's convention
uniform vec3 id_rain_anchor_agent;
uniform vec4 id_rain_cam;               // xyz camera in lattice space, w clock
uniform vec4 id_rain_screen;            // w, h, 1/w, 1/h
uniform float id_rain_water;            // agent z of the water
uniform int id_rain_underwater;
uniform vec4 id_rain_wind;             // idWeatherUtil.glsl
uniform vec4 id_rain_look;

bool idRainSnowing();
float idRainRand(uint n);
float idSheltered(vec3 agent_pos);
bool isFarDepth(float d);
float ndcZFromScreenDepth(float d);

struct IDRainSky
{
    vec3 pos_eye;
    vec3 sun_dir;
    vec3 sun;
    vec3 ambient;
    vec3 sky;
    vec3 additive;
    vec3 atten;
};
IDRainSky idRainSkyAt(vec3 agent);
vec3 idRainFog(IDRainSky s, vec3 c);

const float ID_RAIN_FAR_CELL = 12.0;
const float ID_RAIN_FAR_RADII[4] = float[4](22.0, 40.0, 75.0, 140.0);
const float ID_RAIN_FAR_REACH[4] = float[4](12.0, 18.0, 26.0, 36.0);

vec3 idRainFarEye(vec2 uv, float depth)
{
    vec4 p = id_rain_inv_proj * vec4(uv * 2.0 - 1.0, ndcZFromScreenDepth(depth), 1.0);
    return p.xyz / p.w;
}

vec3 idRainFarDir(vec2 uv)
{
    return normalize(transpose(mat3(id_rain_view)) * idRainFarEye(uv, 0.5));
}

// The streaks the four layers around an anchor add along the view d. o is the camera less the anchor, cam the
// camera in agent space.
float idRainFarStreaks(vec2 o, vec3 cam, vec3 d, float scene, float pixel, float heavy)
{
    float time = id_rain_cam.w;
    bool snow = idRainSnowing();
    float speed = snow ? 1.0 : 7.0;
    float lean = snow ? 1.6 : 1.7;
    float a = dot(d.xy, d.xy);
    float b = dot(o, d.xy);
    float flake = snow ? id_rain_look.z : 1.0;
    float lift = 0.0;
    int layers = int(id_rain_look.w + 0.5) + 2;
    for (int k = 0; k < layers; ++k)
    {
        float radius = ID_RAIN_FAR_RADII[k];
        float c = dot(o, o) - radius * radius;
        float t = (-b + sqrt(max(b * b - a * c, 0.0))) / max(a, 1e-6);
        float seen = clamp((scene - t * 0.7) / (t * 0.3), 0.0, 1.0);
        if (seen <= 0.0)
        {
            continue;
        }
        vec3 p = cam + d * t;
        if (p.z < id_rain_water)
        {
            continue;
        }
        if (k == 0)
        {
            seen *= 1.0 - idSheltered(p);
        }
        vec2 rel = o + d.xy * t;
        float theta = atan(rel.y, rel.x);
        float w = pixel * radius * (snow ? 0.9 + 0.7 * flake : 1.0);
        float column = w * (snow ? 5.0 : 7.0);
        float streak_len = snow ? max(w * 2.2, 0.02 * flake) : 0.9 * pow(radius / 22.0, 0.7);
        float drifts = 1.0;
        if (snow)
        {
            float q = theta * radius / 9.0 + dot(id_rain_wind.xy, vec2(0.11, 0.07));
            drifts = 0.25 + 0.75 * clamp(0.5 + 0.6 * sin(q + 1.7 * float(k)) * sin(p.z / 5.0 + q * 0.37 + time * 0.05), 0.0, 1.0);
        }
        for (int s = 0; s < 2; ++s)
        {
            float base_u = theta * radius + float(s) * column * 0.37;
            float first = floor(base_u / column);
            float at_col = (first + 0.5) * column / radius;
            vec2 tangent = vec2(-sin(at_col), cos(at_col));
            float slant = clamp(dot(id_rain_wind.zw, tangent) / speed * (snow ? 0.45 : 1.0), -lean, lean);
            float drift = snow ? dot(id_rain_wind.xy, tangent) : 0.0;
            float u = base_u + p.z * slant - drift;
            float col = floor(u / column);
            uint seed = uint(int(col)) * 747796405u + uint(k * 2 + s) * 2891336453u + 17u;
            if (idRainRand(seed + 3u) > (snow ? heavy * 0.45 + 0.05 : heavy * 0.8 + 0.1))
            {
                continue;
            }
            float centre = (col + 0.15 + idRainRand(seed) * 0.7) * column;
            if (snow)
            {
                centre += sin(time * (1.5 + 2.0 * idRainRand(seed + 6u)) + idRainRand(seed + 7u) * 6.2831853) * column * 0.12;
            }
            float across = 1.0 - smoothstep(w * 0.2, w * 0.9, abs(u - centre));
            if (across <= 0.0)
            {
                continue;
            }
            float length_here = streak_len * (0.6 + idRainRand(seed + 4u) * 0.8);
            float period = length_here * (2.5 + idRainRand(seed + 1u) * (snow ? 9.0 : 4.0));
            float at = fract((p.z + time * speed * (1.0 - 0.1 * float(k))) / period + idRainRand(seed + 2u)) * period;
            float along = smoothstep(0.0, length_here * 0.3, at) * (1.0 - smoothstep(length_here * 0.5, length_here, at));
            float faint = 0.3 + idRainRand(seed + 5u) * 0.7;
            lift += across * along * faint * seen * drifts * (0.06 - 0.01 * float(k)) * (snow ? 1.4 : 1.0);
        }
    }
    return lift;
}

void main()
{
    float heavy = id_rain_look.x;
    if (heavy <= 0.0 || id_rain_underwater != 0)
    {
        discard;
    }
    vec2 uv = gl_FragCoord.xy * id_rain_screen.zw;
    vec3 cam_lattice = id_rain_cam.xyz;
    vec3 cam = cam_lattice + id_rain_anchor_agent;
    vec3 d = idRainFarDir(uv);
    float horizon = 1.0 - smoothstep(0.2, 0.4, abs(d.z));
    if (horizon <= 0.0)
    {
        discard;
    }
    float flat_len = length(d.xy);
    vec3 mid = idRainFarDir(vec2(0.5));
    vec3 mid_up = idRainFarDir(vec2(0.5, 0.5 + id_rain_screen.w));
    float pixel = max(length(mid_up - mid), 1e-5);

    ivec2 res = textureSize(depthMap, 0);
    float depth = texelFetch(depthMap, clamp(ivec2(gl_FragCoord.xy), ivec2(0), res - 1), 0).r;
    float scene = 1e9;
    if (!isFarDepth(depth))
    {
        scene = length(idRainFarEye(uv, depth));
    }
    if (cam.z > id_rain_water && d.z < 0.0)
    {
        scene = min(scene, (id_rain_water - cam.z) / d.z);
    }

    float open = 0.0;
    for (int k = 0; k < 4; ++k)
    {
        if (ID_RAIN_FAR_REACH[k] > scene)
        {
            break;
        }
        open = max(open, 1.0 - idSheltered(cam + d * ID_RAIN_FAR_REACH[k]));
    }
    if (open <= 0.01)
    {
        discard;
    }

    vec2 cell = cam_lattice.xy / ID_RAIN_FAR_CELL;
    vec2 anchor_a = (floor(cell) + 0.5) * ID_RAIN_FAR_CELL;
    vec2 anchor_b = floor(cell + 0.5) * ID_RAIN_FAR_CELL;
    vec2 off_a = fract(cell) - 0.5;
    vec2 off_b = fract(cell + 0.5) - 0.5;
    float to_a = dot(off_a, off_a);
    float to_b = dot(off_b, off_b);
    float weight_a = to_b / max(to_a + to_b, 1e-6);
    float lift = 0.0;
    if (weight_a > 0.001)
    {
        lift += idRainFarStreaks(cam_lattice.xy - anchor_a, cam, d, scene, pixel, heavy) * weight_a;
    }
    if (weight_a < 0.999)
    {
        lift += idRainFarStreaks(cam_lattice.xy - anchor_b, cam, d, scene, pixel, heavy) * (1.0 - weight_a);
    }
    lift *= horizon * open;

    float veil_from = 22.0 / max(flat_len, 0.05);
    bool snow = idRainSnowing();
    float veil_reach = snow ? 55.0 : 90.0;
    float veil = (1.0 - exp(-max(scene - veil_from, 0.0) / veil_reach)) * 0.2 * horizon * open * (snow ? 1.6 : 1.0);
    float a = clamp(lift * pow(heavy, 1.2), 0.0, 0.5) + clamp(veil * heavy * heavy * 1.25, 0.0, snow ? 0.4 : 0.25);
    if (a < 0.002)
    {
        discard;
    }

    // Aurora writes fog(mix(behind, sky, toward) * light) * a over dst * (1 - a). Behind is dst, already fogged,
    // so its share rides on the blend's dst factor (ONE, SRC_ALPHA) and only the sky's share is fogged here.
    vec3 fog_at = cam + d * min(scene, 80.0);
    float toward = snow ? 0.7 : 0.25;
    float light = snow ? 1.25 : 1.12;
    IDRainSky sky = idRainSkyAt(fog_at);
    vec3 rain = idRainFog(sky, sky.ambient * toward * light);
    frag_color = vec4(rain * a, 1.0 - a + (1.0 - toward) * light * a);
}
