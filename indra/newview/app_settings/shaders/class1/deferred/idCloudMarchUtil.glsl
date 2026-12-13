/**
 * @file class1/deferred/idCloudMarchUtil.glsl
 * @brief <ID> Volumetric clouds: lighting and haze helpers shared by the cloud march and the froxel passes.
 *
 * Part of Five's custom Firestorm fork.
 */

#ifdef ID_VOLUMETRIC_CLOUDS

uniform int   id_layer_count;
uniform float id_layer_base[4];
uniform float id_layer_top[4];
uniform float id_planet_radius;
uniform vec3  id_camera_global;
uniform mat4  id_eye_to_world;
uniform int   id_light_steps;
uniform float sky_hdr_scale;
uniform int   classic_mode;
uniform int   id_fog_shadows;
uniform float id_shadow_range;
uniform vec3  id_cloud_color;

uniform sampler3D idCloudLightCache;
uniform int   id_light_cache_active;
uniform vec4  id_light_cache_params;    // metres across (40960), bottom alt, top alt, 1 / max(top - bottom, 1)

#if defined(ID_CLOUD_FAST)
float idCloudDensityAllFastCheap(vec3 world_pos, float footprint_m);
#define ID_MARCH_DENSITY_CHEAP(wp, fp) idCloudDensityAllFastCheap(wp, fp)
#else
float idCloudDensityAll(vec3 world_pos, float footprint_m, bool cheap);
#define ID_MARCH_DENSITY_CHEAP(wp, fp) idCloudDensityAll(wp, fp, true)
#endif
float idCloudSigma(float density);
vec3 idEyeFromRel(vec3 rel);
#if defined(HAS_SUN_SHADOW)
float fsSampleDirectionalShadowCheap(vec3 pos, vec3 norm);
#endif
void calcAtmosphericVarsLinear(vec3 inPositionEye, vec3 norm, vec3 light_dir, out vec3 sunlit, out vec3 amblit, out vec3 additive, out vec3 atten);
vec3 srgb_to_linear(vec3 c);

// Altitude above sea level of a point given relative to the camera, on a planet whose centre is
// straight below the camera. Parabolic form is accurate to ~1 mm at 10 km and ~14 cm at 100 km.
float idAltitude(vec3 rel)
{
    return id_camera_global.z + rel.z + dot(rel.xy, rel.xy) * (0.5 / id_planet_radius);
}

const float ID_PI = 3.14159265;

float idHenyeyGreenstein(float cos_theta, float g)
{
    float g2 = g * g;
    return (1.0 - g2) / (4.0 * ID_PI * pow(1.0 + g2 - 2.0 * g * cos_theta, 1.5));
}

float idDraine(float cos_theta, float g, float alpha)
{
    float g2 = g * g;
    return (1.0 - g2) / (4.0 * ID_PI * (1.0 + alpha * (1.0 + 2.0 * g2) / 3.0))
        * (1.0 + alpha * cos_theta * cos_theta) / pow(1.0 + g2 - 2.0 * g * cos_theta, 1.5);
}

// Approximate Mie phase of cloud droplets (Jendersie and d'Eon 2023), fog fit at 20 micrometres: a very
// narrow forward lobe for the glory round the sun, blended with a Draine lobe for the wide scatter.
float idMiePhase(float cos_theta)
{
    return mix(idHenyeyGreenstein(cos_theta, 0.9946), idDraine(cos_theta, 0.5938, 27.11), 0.4982);
}

// Keeps the overall level of the previous phase: its four octave weights summed at 90 degrees
// (1.4723604) over the three octave weights of idSunPhaseWeights summed there (0.0363214).
const float ID_MIE_GAIN = 40.537;

// Cloud colour of a default sky, so a default sky keeps its brightness: min(0.41 * 2, 1) is about 0.82.
const float ID_CLOUD_COLOR_NEUTRAL = 1.0 / 0.82;

// Sun (x) and sky (y) optical depth gathered by the light cache from (xy, alt) onward, along the
// rest of the rays idLightOpticalDepth and idSkyVisibility start. The cache tiles at
// ID_WEATHER_TILE_M (40960 m), matching the weather map and every noise volume, so it covers the whole sky.
bool idLightCacheAt(vec2 xy, float alt, out vec2 od)
{
    od = vec2(0.0);
    if (id_light_cache_active == 0)
    {
        return false;
    }
    float h = (alt - id_light_cache_params.y) * id_light_cache_params.w;
    if (h < 1.0)
    {
        od = textureLod(idCloudLightCache, vec3(xy / id_light_cache_params.x, clamp(h, 0.0, 1.0)), 0.0).xy;
    }
    return true;
}

float idLightOpticalDepth(vec3 rel, vec3 light_w, float footprint_m)
{
    // With the cache only the first two steps of the full six-step ray are marched here.
    const float first_m = 4000.0 / 63.0;
    vec3 p_cache = rel + light_w * (3.0 * first_m);
    vec2 cached;
    if (idLightCacheAt(id_camera_global.xy + p_cache.xy, idAltitude(p_cache), cached))
    {
        if (cached.x >= 120.0)
        {
            return cached.x;
        }
        float od = cached.x;
        vec3 p0 = rel + light_w * (0.5 * first_m);
        float alt0 = idAltitude(p0);
        if (alt0 < id_light_cache_params.z || light_w.z < 0.0)
        {
            od += idCloudSigma(ID_MARCH_DENSITY_CHEAP(vec3(id_camera_global.xy + p0.xy, alt0), max(footprint_m, first_m))) * first_m;
            vec3 p1 = rel + light_w * (2.0 * first_m);
            float alt1 = idAltitude(p1);
            if (alt1 < id_light_cache_params.z || light_w.z < 0.0)
            {
                const float len1 = 2.0 * first_m;
                od += idCloudSigma(ID_MARCH_DENSITY_CHEAP(vec3(id_camera_global.xy + p1.xy, alt1), max(footprint_m, len1))) * len1;
            }
        }
        return od;
    }

    // Step lengths double each step and always add up to 4000 m, so fewer steps reach as far and a
    // tall storm still shades its own base.
    int steps = clamp(id_light_steps, 1, 6);
    float first = 4000.0 / (exp2(float(steps)) - 1.0);
    float od = 0.0;
    float dist = 0.0;
    for (int j = 0; j < steps; ++j)
    {
        float len = first * exp2(float(j));
        vec3 p = rel + light_w * (dist + 0.5 * len);
        dist += len;
        vec3 wp = vec3(id_camera_global.xy + p.xy, idAltitude(p));
        od += idCloudSigma(ID_MARCH_DENSITY_CHEAP(wp, max(footprint_m, len))) * len;
    }
    return od;
}

// How much sky light reaches a point: cloud above it blocks most of the skylight, which is what
// darkens thick bases and the shadowed sides of heaps.
float idSkyVisibility(vec3 rel, float alt, float footprint_m)
{
    vec2 xy = id_camera_global.xy + rel.xy;
    vec2 cached;
    if (idLightCacheAt(xy, alt + 60.0, cached))
    {
        if (cached.y >= 10.0)
        {
            return exp(-0.5 * cached.y);
        }
        float near = 0.0;
        if (alt + 30.0 < id_light_cache_params.z)
        {
            near = idCloudSigma(ID_MARCH_DENSITY_CHEAP(vec3(xy, alt + 30.0), max(footprint_m, 60.0))) * 60.0;
        }
        return exp(-0.5 * (near + cached.y));
    }

    const float lens[3] = float[3](60.0, 180.0, 480.0);
    float od = 0.0;
    float dist = 0.0;
    for (int j = 0; j < 3; ++j)
    {
        float z = alt + dist + 0.5 * lens[j];
        dist += lens[j];
        od += idCloudSigma(ID_MARCH_DENSITY_CHEAP(vec3(xy, z), max(footprint_m, lens[j]))) * lens[j];
    }
    return exp(-0.5 * od);
}

// Three-octave multiple-scattering phase weights, constant along a view ray.
vec4 idSunPhaseWeights(float cos_theta)
{
    float mie = min(idMiePhase(cos_theta), 1.2);
    vec4 w = vec4(0.0);
    float a = 1.0;
    float cc = 1.0;
    for (int o = 0; o < 3; ++o)
    {
        w[o] = a * mix(0.25 / ID_PI, mie, cc);
        a *= 0.5;
        cc *= 0.5;
    }
    return w * ID_MIE_GAIN;
}

// The powder term darkens the soft edges of dense cloud seen away from the light. It is floored so
// optically thin cloud such as cirrus stays bright.
float idSunScattering(float od, float cos_theta, vec4 phase_w, float sigma)
{
    float powder = mix(0.6 + 0.4 * (1.0 - exp(-2.0 * sigma * 400.0)), 1.0, clamp(0.5 + 0.5 * cos_theta, 0.0, 1.0));
    // Multiple scattering: each octave carries light deeper with a weaker, broader lobe, which keeps
    // cloud interiors from going flat grey behind a bright rim.
    return dot(phase_w, exp(-od * vec4(1.0, 0.5, 0.25, 0.0))) * powder;
}

float idHeightFraction(float alt)
{
    if (id_layer_count == 1)
    {
        return clamp((alt - id_layer_base[0]) / max(id_layer_top[0] - id_layer_base[0], 1.0), 0.0, 1.0);
    }
    int count = min(id_layer_count, 4);
    for (int i = 0; i < count; ++i)
    {
        float base = id_layer_base[i];
        float top = id_layer_top[i];
        if (alt > base && alt < top)
        {
            return (alt - base) / max(top - base, 1.0);
        }
    }
    return 0.5;
}

// The haze in front of a point at pos_eye. calcAtmosphericVars caps the haze at max_y of height along
// its y axis, so it gets the point in the sky's frame, world space with y up (as lightnorm): in eye space
// that cap missed every far cloud near the middle of the screen, which drowned in a dark band of haze.
void idHaze(vec3 pos_eye, vec3 light_eye, out vec3 add, out float att)
{
    vec3 sunlit;
    vec3 amblit;
    vec3 additive;
    vec3 atten;
    vec3 pos_w = mat3(id_eye_to_world) * pos_eye;
    vec3 light_w = mat3(id_eye_to_world) * light_eye;
    calcAtmosphericVarsLinear(pos_w.yzx, vec3(0.0, 1.0, 0.0), light_w.yzx, sunlit, amblit, additive, atten);
    add = srgb_to_linear(additive * 2.0) * sky_hdr_scale;
    att = atten.r;
}

// Sun and sky light reaching the clouds seen along dir_eye.
void idCloudLighting(vec3 dir_eye, vec3 up_eye, vec3 light_eye, out vec3 sunlit, out vec3 amblit)
{
    vec3 additive;
    vec3 atten;
    calcAtmosphericVarsLinear(dir_eye * 1000.0, up_eye, light_eye, sunlit, amblit, additive, atten);
    vec3 tint = min(id_cloud_color * 2.0, vec3(1.0)) * ID_CLOUD_COLOR_NEUTRAL;
    sunlit *= tint;
    amblit *= tint;
    if (classic_mode > 0)
    {
        sunlit = srgb_to_linear(sunlit * 1.35);
        amblit = srgb_to_linear(amblit);
    }
}

// Light scattered toward the camera by cloud of extinction sigma at rel, ts metres along the view ray.
// profile is the cloud's large-scale fill at that point, 1 deep inside and 0 at its outer surface.
vec3 idCloudSampleLight(vec3 rel, float alt, float ts, float sigma, float profile, float footprint, float cos_theta, vec4 phase_w,
                        vec3 light_w, vec3 light_eye, vec3 sunlit, vec3 amblit)
{
    float od = idLightOpticalDepth(rel, light_w, footprint);
    vec3 sun = sunlit * idSunScattering(od, cos_theta, phase_w, sigma);
#if defined(HAS_SUN_SHADOW)
    if (id_fog_shadows == 1 && ts < id_shadow_range)
    {
        float shadow = fsSampleDirectionalShadowCheap(idEyeFromRel(rel), light_eye);
        sun *= mix(shadow, 1.0, smoothstep(0.9 * id_shadow_range, id_shadow_range, ts));
    }
#endif
    // Skylight reaches the outer surface of a cloud but not its core (Schneider, Nubis Cubed 2023).
    vec3 amb = amblit * mix(0.4, 1.0, sqrt(clamp(1.0 - profile, 0.0, 1.0))) * mix(0.5, 1.0, idSkyVisibility(rel, alt, footprint));
    // Sunlight bounced off the ground lifts the undersides out of a flat grey slab.
    if (light_w.z > 0.0)
    {
        amb += sunlit * light_w.z * 0.12 * (1.0 - idHeightFraction(alt));
    }
    return sun + amb;
}

#else

// Some drivers reject an empty compilation unit.
void idCloudMarchUtilDisabled()
{
}

#endif
