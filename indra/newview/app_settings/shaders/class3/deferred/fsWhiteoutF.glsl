// Weather: the haze. One full screen pass over the opaque scene, drawn right after the sky haze and before the
// blended alpha (fsprecipitation.cpp, FSPrecipitation::renderHaze), for fog with or without anything falling. The
// hazes themselves (the whiteout of rain and snow, the layer of fog and dust) are fsWeatherHazeF.glsl's, which the
// forward alpha shaders apply to their own surfaces at their own distance: blended alpha writes no depth, so this
// pass sees only what is behind it.
// Sky pixels count as fs_sky_dist away (the far clip), so the sky and the edge of the draw distance fade alike.
// The rainbow (fs_rainbow above 0): light added around the point opposite the sun, the primary bow at about 42
// degrees (red outside) and a fainter secondary at about 51 (red inside), in smooth spectral bands with a slightly
// darker sky between them. On the sky and on distant pixels only, lit by the sun's colour. fs_rainbow already
// fades smoothly as the camera goes under a roof (fsprecipitation.cpp).

/*[EXTRA_CODE_HERE]*/

out vec4 frag_color;

uniform sampler2D depthMap;
uniform mat4 fs_inv_proj;     // inverse of the projection the depth was written with
uniform vec2 screen_res;
uniform vec3 sun_dir;         // view space, toward the light
uniform int sun_up_factor;
uniform float fs_sky_dist;    // metres, where the sky counts as
uniform float fs_rainbow;     // the rainbow's strength 0..1 (fsweather::rainbowStrength), 0 for none

vec3 fsSampleProbeAmbientCheap(vec3 pos, vec3 norm, vec3 amblit); // reflectionProbeF.glsl
// fsWeatherHazeF.glsl
vec2 fsWeatherHazeShares(vec3 ray, float dist);
float fsWeatherHazeAlpha(vec2 shares);
void fsWeatherHazeLight(vec3 ray, out vec3 light_dir, out vec3 sunlit, out vec3 amblit);
vec3 fsWeatherHazeColor(vec3 ray, vec2 shares, vec3 light_dir, inout vec3 sunlit, vec3 amblit);

// A rainbow band's colour at t across it, 0 its red edge to 1 its violet edge: smooth bumps for red, green and blue,
// with a little red back in the violet, fading in and out at both edges. Black outside 0..1.
vec3 fs_bow_spectrum(float t)
{
    if (t <= 0.0 || t >= 1.0)
    {
        return vec3(0.0);
    }
    float r = (t - 0.1) / 0.22;
    float g = (t - 0.45) / 0.22;
    float b = (t - 0.8) / 0.2;
    float v = (t - 0.95) / 0.1;
    vec3 c = vec3(exp(-r * r) + 0.3 * exp(-v * v), exp(-g * g), exp(-b * b));
    return c * smoothstep(0.0, 0.15, t) * (1.0 - smoothstep(0.85, 1.0, t));
}

void main()
{
    vec2 uv = gl_FragCoord.xy / screen_res;
    float d = textureLod(depthMap, uv, 0.0).r;
#ifdef REVERSE_Z
    bool sky = d <= 0.0;
    float ndc_z = d;
    const float NEAR_Z = 1.0;
#else
    bool sky = d >= 1.0;
    float ndc_z = 2.0 * d - 1.0;
    const float NEAR_Z = -1.0;
#endif
    vec4 near_p = fs_inv_proj * vec4(uv * 2.0 - 1.0, NEAR_Z, 1.0); // finite on every pixel
    vec3 ray = normalize(near_p.xyz / near_p.w);
    float dist = fs_sky_dist;
    if (!sky)
    {
        vec4 p = fs_inv_proj * vec4(uv * 2.0 - 1.0, ndc_z, 1.0);
        dist = length(p.xyz / p.w);
    }
    vec2 shares = fsWeatherHazeShares(ray, dist);
    float a = fsWeatherHazeAlpha(shares);

    // Weather: rainbow. Its bands by the angle from the point opposite the sun; the sky and distant pixels only.
    vec3 bow = vec3(0.0);    // its colour, times the sun's light below
    float bow_band = 0.0;    // how much of a band is here 0..1, for the darkening that lets the light add
    if (fs_rainbow > 0.0 && sun_up_factor == 1)
    {
        float angle = degrees(acos(clamp(dot(ray, -normalize(sun_dir)), -1.0, 1.0)));
        vec3 primary = fs_bow_spectrum((42.4 - angle) / 1.9);           // red at 42.4, violet at 40.5
        vec3 secondary = 0.4 * fs_bow_spectrum((angle - 50.0) / 3.4);   // red at 50, violet at 53.4
        float far_away = sky ? 1.0 : smoothstep(40.0, 160.0, dist);
        float k = fs_rainbow * far_away;
        bow = (primary + secondary) * k;
        // the sky between the bows is a little darker (Alexander's band)
        float between = smoothstep(42.4, 43.5, angle) * (1.0 - smoothstep(48.9, 50.0, angle));
        bow_band = max(max(bow.r, bow.g), max(bow.b, 0.4 * between * k));
    }
    if (a <= 0.0 && bow_band <= 1.0e-4)
    {
        discard;
    }

    vec3 light_dir;
    vec3 sunlit;
    vec3 amblit;
    fsWeatherHazeLight(ray, light_dir, sunlit, amblit);
    amblit = fsSampleProbeAmbientCheap(ray * 20.0, -ray, amblit); // the sky probe's, as the flakes
    vec3 haze = fsWeatherHazeColor(ray, shares, light_dir, sunlit, amblit);
    if (bow_band <= 1.0e-4)
    {
        frag_color = vec4(haze, a);
        return;
    }
    // Weather: rainbow. Alpha blended, so its light is added as haze x a + bow over an alpha a little above the
    // haze's: the scene behind dims by at most 3 % in the bands, and the light divided by it stays bounded.
    vec3 bow_light = bow * sunlit * 0.15;
    float a_out = max(a, 0.03 * bow_band);
    frag_color = vec4((haze * a + bow_light) / a_out, a_out);
}
