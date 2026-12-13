/**
 * @file class1/deferred/idRainF.glsl
 * @brief <ID> Weather: a raindrop's streak or a snowflake (Aurora env.wgsl rain_streak, snow_flake, rain_lamps).
 *
 * Part of Five's custom Firestorm fork.
 */

/*[EXTRA_CODE_HERE]*/

out vec4 frag_color;

in vec3 vary_rain_world;
in vec2 vary_rain_uv;
in vec3 vary_rain_side;
in float vary_rain_life;

uniform sampler2D depthMap;
uniform sampler2D id_rain_scene_map;    // the lit scene before the rain
uniform mat4 id_rain_inv_proj;          // clip -> eye, for the depth buffer's convention
uniform vec3 id_rain_anchor_agent;
uniform vec4 id_rain_cam;               // xyz camera in lattice space
uniform vec4 id_rain_screen;            // w, h, 1/w, 1/h
uniform vec3 id_rain_cam_right;         // agent space
uniform vec3 id_rain_cam_up;
uniform float id_rain_water;            // agent z of the water
uniform int id_rain_underwater;
uniform vec4 id_rain_tint_rain;         // linear rgb, opacity
uniform vec4 id_rain_tint_snow;
uniform vec4 id_rain_style;             // x liquid thickness, y fall speed, z flutter
uniform float id_rain_soft;             // how far (m) a drop fades into what is behind it
uniform vec4 id_rain_light_pos[8];      // agent xyz, radius
uniform vec4 id_rain_light_col[8];      // linear rgb, falloff
uniform int id_rain_light_count;
uniform int id_rain_mask;              // 1: only where a drop covers the pixel, for FSR's mask

bool idRainSnowing();
float idRainShelteredSlanted(vec3 agent_pos);
float idRainLightAtten(float d_over_radius, float falloff);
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
vec3 idRainSkyColor(vec3 dir_agent);

// The sky on the horizon behind the drop (Aurora's sky_horizon)
vec3 idRainHorizon(vec3 view)
{
    vec3 away = vec3(-view.xy, 0.0);
    return idRainSkyColor(dot(away.xy, away.xy) > 1e-6 ? away : vec3(1.0, 0.0, 0.0));
}

// Aurora's sky_zenith * 0.55 + sky_horizon * 0.45
vec3 idRainSkyLight(vec3 horizon)
{
    return idRainSkyColor(vec3(0.0, 0.0, 1.0)) * 0.55 + horizon * 0.45;
}

vec3 idRainLamps(vec3 world, vec3 view)
{
    vec3 sum = vec3(0.0);
    for (int i = 0; i < id_rain_light_count; ++i)
    {
        vec3 to_l = id_rain_light_pos[i].xyz - world;
        float dist = length(to_l);
        float radius = id_rain_light_pos[i].w;
        if (dist >= radius)
        {
            continue;
        }
        float atten = idRainLightAtten(dist / radius, id_rain_light_col[i].w);
        float behind = max(dot(-view, to_l / max(dist, 1e-4)), 0.0);
        sum += id_rain_light_col[i].rgb * atten * (0.06 + pow(behind, 8.0) * 1.1);
    }
    return sum;
}

// The fade into what is behind: 1 where nothing was drawn
float idRainSoftFade(vec3 world, vec3 cam, float soft)
{
    ivec2 res = textureSize(depthMap, 0);
    float depth = texelFetch(depthMap, clamp(ivec2(gl_FragCoord.xy), ivec2(0), res - 1), 0).r;
    if (isFarDepth(depth))
    {
        return 1.0;
    }
    vec2 suv = gl_FragCoord.xy * id_rain_screen.zw;
    vec4 behind = id_rain_inv_proj * vec4(suv * 2.0 - 1.0, ndcZFromScreenDepth(depth), 1.0);
    behind /= behind.w;
    return clamp((length(behind.xyz) - distance(world, cam)) / soft, 0.0, 1.0);
}

// FSR's mask: a pixel any drop covers shows this frame, not a history without the drop
vec4 idRainMaskValue(vec3 world, vec3 cam, float soft, float alpha)
{
    alpha *= (1.0 - idRainShelteredSlanted(world)) * idRainSoftFade(world, cam, soft);
    if (alpha < 0.003)
    {
        discard;
    }
    return vec4(min(alpha * 25.0, 1.0));
}

vec4 idSnowFlake(vec3 world, vec3 cam, float soft)
{
    float d = length(vary_rain_uv);
    vec4 tint = id_rain_tint_snow;
    float alpha = min((1.0 - smoothstep(0.35, 1.0, d)) * vary_rain_life * 0.85 * tint.a, 1.0);
    if (alpha <= 0.002)
    {
        discard;
    }
    if (id_rain_mask != 0)
    {
        return idRainMaskValue(world, cam, soft, alpha);
    }
    vec3 view = normalize(cam - world);
    IDRainSky sky = idRainSkyAt(world);
    vec3 ambient = idRainSkyLight(idRainHorizon(view));
    float toward_sun = max(dot(-view, sky.sun_dir), 0.0);
    vec3 sun = sky.sun * (0.3 * max(sky.sun_dir.z, 0.0) + 0.4 * pow(toward_sun, 6.0));
    vec3 lamps = idRainLamps(world, view);
    vec3 c = (ambient * 0.95 + sun + lamps * 0.7) * tint.rgb;
    alpha *= 1.0 - idRainShelteredSlanted(world);
    alpha *= idRainSoftFade(world, cam, soft);
    if (alpha < 0.003)
    {
        discard;
    }
    return vec4(idRainFog(sky, c) * alpha, alpha);
}

vec4 idRainStreak(vec3 world, vec3 cam, float soft)
{
    float across = vary_rain_uv.x;
    float r = 1.0 - across * across;
    if (r <= 0.0)
    {
        discard;
    }
    vec3 view = normalize(cam - world);
    vec3 normal = normalize(vary_rain_side * across + view * sqrt(r));
    float taper = 1.0 - smoothstep(0.55, 1.0, abs(vary_rain_uv.y));
    float fresnel = 0.02037 + 0.97963 * pow(1.0 - max(dot(normal, view), 0.0), 5.0);
    if (id_rain_mask != 0)
    {
        float seen_min = mix(0.22 + fresnel * 0.55, 0.95, id_rain_style.x);
        return idRainMaskValue(world, cam, soft, taper * sqrt(r) * seen_min * vary_rain_life * id_rain_tint_rain.a);
    }

    vec2 suv = gl_FragCoord.xy * id_rain_screen.zw;
    vec2 bend = vec2(dot(normal, id_rain_cam_right), dot(normal, id_rain_cam_up)) * 0.012;
    vec3 transmitted = textureLod(id_rain_scene_map, clamp(suv + bend, vec2(0.001), vec2(0.999)), 0.0).rgb;
    IDRainSky sky = idRainSkyAt(world);
    vec3 reflection = reflect(-view, normal);
    vec3 reflected = idRainSkyColor(vec3(reflection.xy, abs(reflection.z)));
    vec3 horizon = idRainHorizon(view);
    vec3 sky_light = idRainSkyLight(horizon);
    float toward_sun = max(dot(-view, sky.sun_dir), 0.0);
    vec3 glint = sky.sun * (pow(toward_sun, 12.0) * 1.5 + pow(toward_sun, 3.0) * 0.15);
    vec3 ambient = horizon * 0.12;
    vec3 lamps = idRainLamps(world, view);
    vec4 tint = id_rain_tint_rain;
    float thick = id_rain_style.x;
    vec3 water = (mix(transmitted * 1.04, reflected, fresnel) + (glint + ambient) * (0.35 + fresnel) + lamps * (0.3 + fresnel * 0.5)) * tint.rgb;
    vec3 body = tint.rgb * (sky_light * 0.8 + sky.sun * 0.25 + lamps * 0.6) + reflected * fresnel * 0.25 + glint * 0.5;
    vec3 c = mix(water, body, thick);

    float lit = min(dot(lamps, vec3(0.2126, 0.7152, 0.0722)) * 0.12, 0.15);
    float seen = mix(0.22 + fresnel * 0.55 + lit, 0.95, thick);
    float alpha = min(taper * sqrt(r) * seen * vary_rain_life * tint.a, 1.0);
    alpha *= 1.0 - idRainShelteredSlanted(world);
    alpha *= idRainSoftFade(world, cam, soft);
    if (alpha < 0.003)
    {
        discard;
    }
    return vec4(idRainFog(sky, c) * alpha, alpha);
}

void main()
{
    if (vary_rain_life <= 0.001)
    {
        discard;
    }
    vec3 world = vary_rain_world;
    if (world.z < id_rain_water || id_rain_underwater != 0)
    {
        discard;
    }
    vec3 cam = id_rain_cam.xyz + id_rain_anchor_agent;
    frag_color = idRainSnowing() ? idSnowFlake(world, cam, id_rain_soft) : idRainStreak(world, cam, id_rain_soft);
}
