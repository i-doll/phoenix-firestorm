// Weather: shades one rain streak or snowflake placed by fsPrecipitationV.glsl. Lit by the sky's
// ambient (the sky probe's, as the ground and the alpha shaders get it) and the sun (or moon)
// colour, with a forward glint on rain and forward scatter on snow. Snow keeps only a fifth of the
// light's colour, so it stays white under any sky. Near flakes show a six-armed crystal, far ones
// a soft dot. Soft against the scene's depth. Alpha blended into the HDR scene (fsprecipitation.cpp).
// Dust (fs_snow 2): soft dots and faint wisps in the haze's ochre, lit as the haze is, brighter toward the sun.
// Sleet (3): rain's streaks and soft wet flakes lit as snow. Hail (4): white pellets lit as snow, and white bounces.
// Drizzle (5): rain's streaks. Breath (fs_splash 2): soft puffs of vapour lit as the whiteout.
// Blowing snow or sand (fs_splash 3): short streaks, lit as snow or in the dust's colour (fs_blow.y).
// Debris (FSWeatherDebris): a falling leaf (fs_splash 4), a pointed oval in autumn colours, two sided, lit by
// vary_pixels (the vertex shader's light on its face); a tumbleweed (5), a soft ball of tangled twigs that spins.
// Tint (FSWeatherTint, FSWeatherTintStrength): what falls, its splashes and blowing grains are multiplied by the tint
// and shown a little more (fs_tint, fs_fall.x); zeros change nothing. Ideas from i-doll's weather work (https://github.com/i-doll/phoenix-firestorm,
// feat/weather), done our own way.

/*[EXTRA_CODE_HERE]*/

out vec4 frag_color;

in vec2 vary_quad;
in vec3 vary_pos;
in float vary_alpha;
in float vary_pixels;   // snow: the flake's width on screen, pixels; debris: the light on its face, 0..1
in float vary_hash;     // snow: the flake's own random number in [0, 1); dust: 1 a wisp, 0 a mote; sleet: 1 a flake;
                        // debris: its own random number (a leaf's colour, a tumbleweed's twigs)
in float vary_across;   // a streak's quad half width over the streak's own (fsPrecipitationV.glsl), 1 for round drops

uniform sampler2D depthMap;
uniform mat4 fs_inv_proj;   // inverse of the projection the depth was written with
uniform vec2 screen_res;
uniform vec3 sun_dir;       // view space, toward the light
uniform vec3 moon_dir;
uniform int sun_up_factor;
uniform int classic_mode;
uniform int fs_snow;        // 0 rain, 1 snow, 2 dust, 3 sleet, 4 hail, 5 drizzle
uniform int fs_splash;      // 1: a splash droplet, a soft disc lit as rain (hail: a pellet, white); 2: a breath puff;
                            // 3: a blowing grain of snow or sand; 4: a falling leaf; 5: a tumbleweed
uniform vec2 fs_blow;       // blowing grains: y 1 sand, 0 snow
uniform vec3 fs_dust_color; // dust: its colour, a multiplier of the light (the haze's, fsprecipitation.cpp)
uniform vec4 fs_tint;       // the tint: rgb the colour (linear) what falls is multiplied by, a the share, 0 none
uniform vec4 fs_fall;       // x the opacity's scale less 1 (y, z: fall speed and flutter, fsPrecipitationV.glsl)

void calcAtmosphericVarsLinear(vec3 inPositionEye, vec3 norm, vec3 light_dir, out vec3 sunlit, out vec3 amblit,
                               out vec3 additive, out vec3 atten);
vec3 srgb_to_linear(vec3 col);
#ifdef FS_PRECIP_DISPLAY
vec3 linear_to_srgb(vec3 cl);
vec3 toneMap(vec3 color); // tonemapUtilF.glsl
#endif
vec3 fsSampleProbeAmbientCheap(vec3 pos, vec3 norm, vec3 amblit); // reflectionProbeF.glsl

const float SOFT_DEPTH = 0.25; // metres: fades out over this much in front of a surface
const float SPLASH_SOFT_DEPTH = 0.02; // splash droplets live within 0.15 m of the ground
const float BLOW_SOFT_DEPTH = 0.05;   // blowing grains skim the cover, most within 0.1 m of it
const float LEAF_SOFT_DEPTH = 0.03;   // a lying leaf rests 0.05 m over the roof map's surface (LEAF_REST)
const float TUMBLE_SOFT_DEPTH = 0.15; // a tumbleweed touches the ground
const float SIXTH = 1.0471976;        // 60 degrees, between a crystal's arms
const float FLAKE_TINT = 0.2;         // the share of the light's colour (hue) snow keeps; the rest is grey of its brightness

// View space depth (negative) of the scene at uv, as fsDustMotesV.glsl
float sceneViewZ(vec2 uv)
{
    float d = textureLod(depthMap, uv, 0.0).r;
#ifdef REVERSE_Z
    if (d <= 0.0)
    {
        return -1.0e9; // sky
    }
    float ndc_z = d;
#else
    if (d >= 1.0)
    {
        return -1.0e9; // sky
    }
    float ndc_z = 2.0 * d - 1.0;
#endif
    vec4 p = fs_inv_proj * vec4(uv * 2.0 - 1.0, ndc_z, 1.0);
    return p.z / p.w;
}

// Henyey-Greenstein, even scattering 1, capped so the peak doesn't blow out bloom
float phaseHG(float cos_theta, float g)
{
    float g2 = g * g;
    float denom = 1.0 + g2 - 2.0 * g * cos_theta;
    return min((1.0 - g2) / (denom * sqrt(denom)), 16.0);
}

// Footprint filtered profiles: a drop a pixel or two across, sampled at pixel centres, flickers as it moves (no TAA
// here to hide it). Each profile is averaged over about a pixel instead, its total kept.
// FILTER_VAR: the filter's variance in pixels squared (a box a little wider than one pixel).
const float FILTER_VAR = 0.2;

// exp(-k q^2) blurred by the filter: a Gaussian of variance 1 / (2k) widened by the pixel's (px: a pixel in q's units),
// its peak lowered to keep the same total (2D)
float softDisc(vec2 q, float k, float px)
{
    float var0 = 0.5 / k;
    float var1 = var0 + FILTER_VAR * px * px;
    return (var0 / var1) * exp(-0.5 * dot(q, q) / var1);
}

// 1 - u^2 across a streak (|u| <= 1), averaged over the box [u - h, u + h]: the integral of 1 - t^2 is t - t^3 / 3
float streakAcross(float u, float h)
{
    h = max(h, 1.0e-4);
    float a = clamp(u - h, -1.0, 1.0);
    float b = clamp(u + h, -1.0, 1.0);
    return ((b - b * b * b / 3.0) - (a - a * a * a / 3.0)) / (2.0 * h);
}

// A six-armed crystal in the flake's quad (q in -1..1, the flake's edge at 0.67): tapered arms with a
// pair of side branches each and a small hexagonal plate at the centre. Turned by h, arms a little
// longer or shorter by h too. aa is a pixel in the quad's units. Gives the coverage; core is the bright centre.
float crystal(vec2 q, float h, float aa, out float core)
{
    float r = length(q);
    float a = mod(atan(q.y, q.x + 1.0e-6) + h * SIXTH + 0.5 * SIXTH, SIXTH) - 0.5 * SIXTH; // from the nearest arm, -30..30 degrees
    float along = r * cos(a);
    float across = r * abs(sin(a));
    float len = mix(0.52, 0.64, fract(h * 7.31));
    float w = mix(0.06, 0.012, clamp(along / len, 0.0, 1.0));
    float arm = (1.0 - smoothstep(w - aa, w + aa, across)) * (1.0 - smoothstep(len - 0.1, len, along));
    // side branches, 60 degrees off the arm toward its tip, from a little past its middle
    vec2 d = vec2(along, across) - vec2(0.55 * len, 0.0);
    float t = dot(d, vec2(0.5, 0.8660254));
    float off = abs(dot(d, vec2(-0.8660254, 0.5)));
    float branch = (1.0 - smoothstep(0.018 - aa, 0.018 + aa, off)) * smoothstep(-aa, aa, t) * (1.0 - smoothstep(0.08, 0.16, t));
    float plate = 1.0 - smoothstep(0.12 - aa, 0.12 + aa, r * cos(0.5 * SIXTH - abs(a))); // flats between the arms
    core = exp(-80.0 * r * r);
    return max(max(arm, branch), 0.85 * plate);
}

// Debris: a leaf in its quad (q in -1..1, along y), a pointed oval with a darker middle vein; px a pixel in the quad's
// units, the edge filtered over it. Gives the coverage; vein the vein's darkening 0..1.
float leafShape(vec2 q, float px, out float vein)
{
    float w = 0.62 * max(1.0 - q.y * q.y, 0.0) * (1.0 - 0.15 * q.y); // widest a little below the middle
    float aa = px + 1.0e-4;
    vein = 1.0 - smoothstep(0.02, 0.06 + aa, abs(q.x));
    return 1.0 - smoothstep(w - aa, w + aa, abs(q.x));
}

// Debris: a tumbleweed in its quad (turned as it rolls), a ball of three families of curved twigs, denser at the
// middle. Each line is filtered over the pixel and the twigs even out to their mean once they are under a pixel or
// two, so a far one never shimmers.
float tumbleShape(vec2 q, float px, float h)
{
    float r = length(q);
    float ball = 1.0 - smoothstep(0.72, 0.95, r);
    float t1 = abs(sin(9.0 * q.x + 4.0 * sin(3.0 * q.y + 6.0 * h)));
    float t2 = abs(sin(9.0 * q.y + 4.0 * sin(3.0 * q.x + 9.0 * h)));
    float t3 = abs(sin(7.0 * (q.x + q.y) + 3.0 * sin(4.0 * (q.x - q.y) + 4.0 * h)));
    float aa = 12.0 * px + 1.0e-3; // the lines' arguments change about 12 per quad unit
    float lw = 0.2;
    float lines = max(max(1.0 - smoothstep(lw - aa, lw + aa, t1), 1.0 - smoothstep(lw - aa, lw + aa, t2)),
                      1.0 - smoothstep(lw - aa, lw + aa, t3));
    lines = mix(lines, 0.5, smoothstep(0.08, 0.2, px)); // under a pixel or two: their mean
    return ball * clamp(0.15 + 0.85 * lines + 0.35 * (1.0 - r), 0.0, 1.0);
}

void main()
{
    bool puff = fs_splash == 2;
    bool leaf = fs_splash == 4;
    bool weed = fs_splash == 5;
    bool debris = leaf || weed;
    bool snow = fs_snow == 1 && fs_splash == 0;
    bool dust = fs_snow == 2 && fs_splash == 0;
    bool sleet_flake = fs_snow == 3 && fs_splash == 0 && vary_hash > 0.5;
    bool blow = fs_splash == 3;
    bool hail = fs_snow == 4 && fs_splash != 2 && !blow && !debris; // its pellets and their bounces
    float cover;
    float shape = 0.0; // snow: 0 a soft dot, 1 the crystal, by size on screen so nothing pops
    // a pixel in the quad's units, taken before any branch (derivatives hold there)
    vec2 q_fw = fwidth(vary_quad);
    float px = max(max(q_fw.x, q_fw.y), 1.0e-4);
    float aa = fwidth(length(vary_quad)) + 1.0e-4;
    float core = 0.0;
    float arms = 0.0;
    float vein = 0.0;
    if (puff)
    {
        cover = exp(-3.0 * dot(vary_quad, vary_quad)); // a very soft blob, no edge
    }
    else if (leaf)
    {
        cover = leafShape(vary_quad, px, vein);
    }
    else if (weed)
    {
        cover = tumbleShape(vary_quad, px, vary_hash);
    }
    else if (snow)
    {
        float disc = softDisc(vary_quad, 4.5, px);
        shape = smoothstep(5.0, 14.0, vary_pixels);
        if (shape > 0.0)
        {
            arms = crystal(vary_quad, vary_hash, aa, core);
        }
        cover = mix(disc, max(arms, 0.25 * disc), shape); // a faint soft halo stays around the crystal
    }
    else if ((fs_splash != 0 && !blow) || sleet_flake)
    {
        cover = softDisc(vary_quad, 4.5, px); // soft disc
    }
    else if (dust)
    {
        cover = vary_hash > 0.5
            ? streakAcross(vary_quad.x * vary_across, 0.5 * px * vary_across) * (1.0 - smoothstep(0.2, 1.0, abs(vary_quad.y))) // a wisp, soft ends
            : softDisc(vary_quad, 4.5, px); // a mote, a soft dot
    }
    else
    {
        // thin across (filtered over the pixel: the quad is a pixel wider than the streak), tapered at the ends
        cover = streakAcross(vary_quad.x * vary_across, 0.5 * q_fw.x * vary_across) * (1.0 - smoothstep(0.5, 1.0, abs(vary_quad.y)));
    }
    float a = vary_alpha * cover;
    // the tint's opacity on what falls, its splashes and blowing grains (not breath or debris); 0 changes nothing
    if (fs_fall.x != 0.0 && !puff && !debris)
    {
        a = min(a * (1.0 + fs_fall.x), 1.0);
    }
    float soft = fs_splash == 1 ? SPLASH_SOFT_DEPTH
               : (blow ? BLOW_SOFT_DEPTH : (leaf ? LEAF_SOFT_DEPTH : (weed ? TUMBLE_SOFT_DEPTH : SOFT_DEPTH)));
    a *= clamp((vary_pos.z - sceneViewZ(gl_FragCoord.xy / screen_res)) / soft, 0.0, 1.0);
    if (a < 0.002)
    {
        discard;
    }

    vec3 view_dir = normalize(vary_pos);
    vec3 light_dir = normalize(sun_up_factor == 1 ? sun_dir : moon_dir);
    vec3 sunlit;
    vec3 amblit;
    vec3 additive;
    vec3 atten;
    calcAtmosphericVarsLinear(vary_pos, -view_dir, light_dir, sunlit, amblit, additive, atten);
    // the sky probe's ambient, which lights the lying snow and every alpha surface; the sky settings'
    // ambient alone is far dimmer under a sky with probe ambiance, so the sun's colour took the flakes
    amblit = fsSampleProbeAmbientCheap(vary_pos, -view_dir, amblit); // amblit as it is in classic mode
    if (classic_mode > 0)
    {
        // as the alpha shader's classic branch: sRGB values, scaled, then linear
        sunlit = srgb_to_linear(sunlit * 0.945);
        amblit = srgb_to_linear(amblit * 0.9);
    }

    float cos_theta = dot(view_dir, light_dir); // 1 looking straight toward the light
    vec3 color;
    if (debris)
    {
        // a leaf in one of four autumn colours, or a tumbleweed's dry straw (linear albedo), lit two sided by the
        // light on its face (vary_pixels) and the ambient
        vec3 albedo;
        if (leaf)
        {
            float pick = vary_hash * 4.0;
            albedo = pick < 1.0 ? vec3(0.55, 0.18, 0.03)   // orange
                   : pick < 2.0 ? vec3(0.42, 0.06, 0.03)   // red
                   : pick < 3.0 ? vec3(0.60, 0.42, 0.05)   // yellow
                                : vec3(0.24, 0.12, 0.04);  // brown
            albedo *= 1.0 - 0.3 * vein;
        }
        else
        {
            albedo = vec3(0.34, 0.26, 0.15);
        }
        color = albedo * (amblit * 0.8 + sunlit * vary_pixels);
    }
    else if (puff)
    {
        // breath: lit as the whiteout (fsWhiteoutF.glsl), white with a fifth of the light's colour
        vec3 lit = amblit * 0.9 + sunlit * 0.45;
        color = vec3(0.94, 0.96, 1.0) * mix(vec3(dot(lit, vec3(0.2126, 0.7152, 0.0722))), lit, 0.2);
    }
    else if (sleet_flake || hail)
    {
        // a wet flake or an ice pellet: lit as snow, without the crystal
        color = amblit * 0.9 + sunlit * (0.45 + 0.35 * phaseHG(cos_theta, 0.5));
        float lum = dot(color, vec3(0.2126, 0.7152, 0.0722));
        color = mix(vec3(lum), color, FLAKE_TINT);
    }
    else if (snow)
    {
        color = amblit * 0.9 + sunlit * (0.45 + 0.35 * phaseHG(cos_theta, 0.5));
        float lum = dot(color, vec3(0.2126, 0.7152, 0.0722));
        color = mix(vec3(lum), color, FLAKE_TINT); // white, dim at night, a little warm at sunset
        // the crystal's brighter core, and a faint glint on its arms with the light behind it, more on some flakes
        float glint = pow(max(cos_theta, 0.0), 6.0) * arms * mix(0.3, 1.0, fract(vary_hash * 13.7));
        color *= 1.0 + shape * (0.6 * core + 0.8 * glint);
    }
    else if (dust || (blow && fs_blow.y > 0.5))
    {
        color = fs_dust_color * (amblit * 0.8 + sunlit * (0.35 + 0.5 * phaseHG(cos_theta, 0.6)));
    }
    else if (blow)
    {
        // blowing snow: lit as the flakes, white with a fifth of the light's colour
        color = amblit * 0.9 + sunlit * (0.45 + 0.35 * phaseHG(cos_theta, 0.5));
        float lum = dot(color, vec3(0.2126, 0.7152, 0.0722));
        color = mix(vec3(lum), color, FLAKE_TINT);
    }
    else
    {
        color = amblit * 0.6 + sunlit * (0.08 + 0.5 * phaseHG(cos_theta, 0.85));
    }
    // the tint: what falls multiplied by its colour, as an environment's tint (white or 0 none)
    if (fs_tint.a > 0.0 && !puff && !debris)
    {
        color *= mix(vec3(1.0), fs_tint.rgb, fs_tint.a);
    }
#ifdef FS_PRECIP_DISPLAY
    // under FSR, after it: into the tone mapped image, so tone mapped here as the scene was (no bloom or grading)
    color = linear_to_srgb(toneMap(color));
#endif
    frag_color = vec4(color, a);
}
