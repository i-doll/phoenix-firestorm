/**
 * @file class1/deferred/idRainSkyF.glsl
 * @brief <ID> Weather: the sky's light and fog at a point, for the rain and snow shaders.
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
