/**
 * @file class1/deferred/idRainSkyF.glsl
 * @brief <ID> Weather: the sky's light, the lamps and the fog at a point, for the rain, snow and debris shaders.
 *
 * Part of Five's custom Firestorm fork.
 */

uniform mat4 id_rain_view;              // agent -> eye
uniform vec3 sun_dir;                   // eye space
uniform vec3 moon_dir;
uniform int sun_up_factor;
uniform int classic_mode;

void calcAtmosphericVarsLinear(vec3 inPositionEye, vec3 norm, vec3 light_dir, out vec3 sunlit, out vec3 amblit, out vec3 additive, out vec3 atten);
vec3 atmosFragLightingLinear(vec3 light, vec3 additive, vec3 atten);
vec4 fsApplySkyAndWaterFog(vec3 pos, vec3 additive, vec3 atten, vec4 color);

// Aurora's sky terms from the viewer's own atmospherics at a point: sun is its sun_color * sun_dir.w,
// ambient its sky zenith and horizon, sky its sky_color (the same for every direction here).
// Each user declares the struct again, as GLSL needs.
struct IDRainSky
{
    vec3 pos_eye;
    vec3 sun_dir;   // agent space
    vec3 sun;
    vec3 ambient;
    vec3 sky;
    vec3 additive;
    vec3 atten;
};

IDRainSky idRainSkyAt(vec3 agent)
{
    IDRainSky s;
    s.pos_eye = (id_rain_view * vec4(agent, 1.0)).xyz;
    vec3 light_dir = (sun_up_factor == 1) ? sun_dir : moon_dir;
    vec3 up_eye = mat3(id_rain_view) * vec3(0.0, 0.0, 1.0);
    calcAtmosphericVarsLinear(s.pos_eye, up_eye, light_dir, s.sun, s.ambient, s.additive, s.atten);
    if (classic_mode > 0)
    {
        s.sun *= 1.35;
    }
    s.sun_dir = normalize(transpose(mat3(id_rain_view)) * light_dir);
    s.sky = s.ambient + atmosFragLightingLinear(vec3(0.0), s.additive, s.atten);
    return s;
}

vec3 idRainFog(IDRainSky s, vec3 c)
{
    return fsApplySkyAndWaterFog(s.pos_eye, s.additive, s.atten, vec4(c, 1.0)).rgb;
}

uniform vec3 lightnorm;
uniform vec3 sunlight_color;
uniform vec3 moonlight_color;
uniform vec3 ambient_color;
uniform vec3 blue_horizon;
uniform vec3 blue_density;
uniform float haze_horizon;
uniform float haze_density;
uniform float cloud_shadow;
uniform float density_multiplier;
uniform float max_y;
uniform vec3 glow;
uniform float sun_moon_glow_factor;
uniform float sky_hdr_scale;

vec3 srgb_to_linear(vec3 c);

// The sky's linear HDR colour seen along an agent-space direction, as skyF.glsl draws it (Aurora's sky_color)
vec3 idRainSkyColor(vec3 dir_agent)
{
    vec3 dir = normalize(dir_agent).yzx;
    dir.y = max(dir.y, 1e-3);
    vec3 rel_pos = dir * (max_y / dir.y);
    float rel_pos_len = length(rel_pos);
    float light_dot = dot(dir, lightnorm.xyz);

    vec3 sunlight = (sun_up_factor == 1) ? sunlight_color : moonlight_color * 0.7;
    vec3 light_atten = (blue_density + vec3(haze_density * 0.25)) * (density_multiplier * max_y);
    vec3 combined_haze = max(abs(blue_density) + vec3(abs(haze_density)), vec3(1e-6));
    vec3 blue_weight = blue_density / combined_haze;
    vec3 haze_weight = haze_density / combined_haze;
    sunlight *= exp(-light_atten / max(1e-6, dir.y + lightnorm.y));
    combined_haze = exp(-combined_haze * rel_pos_len * density_multiplier);

    float haze_glow = pow(max(1.0 - light_dot, 0.001) * glow.x, glow.z);
    haze_glow = (sun_moon_glow_factor < 1.0) ? 0.0 : sun_moon_glow_factor * (haze_glow + 0.25);

    vec3 color = (blue_horizon * blue_weight * (sunlight + ambient_color) +
                  haze_horizon * haze_weight * (sunlight * haze_glow + ambient_color)) * (1.0 - combined_haze);
    vec3 ambient = ambient_color + max(vec3(0.0), 1.0 - ambient_color) * cloud_shadow * 0.5;
    sunlight *= max(0.0, 1.0 - cloud_shadow);
    vec3 below = blue_horizon * blue_weight * (sunlight + ambient) + haze_horizon * haze_weight * (sunlight * haze_glow + ambient);
    color += (below - color) * (1.0 - sqrt(sqrt(combined_haze)));
    return srgb_to_linear(clamp(color * 2.0, vec3(0.0), vec3(5.0))) * sky_hdr_scale;
}

uniform vec4 id_rain_light_pos[8];      // agent xyz, radius
uniform vec4 id_rain_light_col[8];      // linear rgb, falloff
uniform int id_rain_light_count;

float idRainLightAtten(float d_over_radius, float falloff);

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
