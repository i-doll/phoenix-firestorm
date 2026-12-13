/**
 * @file class1/deferred/idWeatherDebrisF.glsl
 * @brief <ID> Weather debris: a leaf, a sheet of paper, a grain of sand, an ember or a mote (Aurora debris.wgsl fs_debris).
 *
 * Part of Five's custom Firestorm fork. Drawn over the lit scene after TAA's resolve, so its coverage goes out as
 * premultiplied alpha and what the scene hides is discarded against its depth.
 */

/*[EXTRA_CODE_HERE]*/

out vec4 frag_color;

in vec3 vary_debris_world;
in vec3 vary_debris_normal;
in vec2 vary_debris_uv;
flat in vec4 vary_debris_info;      // x the kind, y the variant, z its life (0..1), w how fast it moves
flat in float vary_debris_shadow;

uniform sampler2D depthMap;
uniform mat4 id_rain_inv_proj;      // clip -> eye, for the depth buffer's convention
uniform vec3 id_rain_anchor_agent;
uniform vec4 id_rain_cam;           // xyz camera in lattice space, w the rain clock (s)
uniform vec4 id_rain_screen;        // w, h, 1/w, 1/h
uniform float id_rain_water;        // agent z of the water
uniform int id_debris_mask;         // 1: only where a particle covers the pixel, for FSR's mask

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
vec3 idRainHorizon(vec3 view);
vec3 idRainSkyLight(vec3 horizon);
vec3 idRainLamps(vec3 world, vec3 view);

const uint DD_LEAVES = 1u;
const uint DD_SAND = 2u;
const uint DD_PAPER = 3u;
const uint DD_EMBERS = 4u;
const uint DD_MOTES = 5u;

const vec3 ID_SAND_COLOUR = vec3(0.62, 0.49, 0.32);

bool idDebrisHidden(vec3 world, vec3 cam)
{
    ivec2 res = textureSize(depthMap, 0);
    float depth = texelFetch(depthMap, clamp(ivec2(gl_FragCoord.xy), ivec2(0), res - 1), 0).r;
    if (isFarDepth(depth))
    {
        return false;
    }
    vec2 suv = gl_FragCoord.xy * id_rain_screen.zw;
    vec4 behind = id_rain_inv_proj * vec4(suv * 2.0 - 1.0, ndcZFromScreenDepth(depth), 1.0);
    behind /= behind.w;
    return length(behind.xyz) < distance(world, cam);
}

// A leaf's outline at uv (x along it from stem -1 to tip 1, y across): > 0 inside. Oval, pointed or lobed by the variant.
float idDebrisLeafShape(vec2 uv, uint variant)
{
    float t = uv.x * 0.5 + 0.5;
    uint shape = variant % 3u;
    float w = pow(max(sin(3.14159 * pow(t, 0.8)), 0.0), 0.75);
    if (shape == 1u)
    {
        w = pow(max(sin(3.14159 * t), 0.0), 1.3) * (1.0 - 0.3 * t);
    }
    else if (shape == 2u)
    {
        w = pow(max(sin(3.14159 * t), 0.0), 0.6) * (0.75 + 0.25 * cos(t * 6.2831853 * 3.5));
    }
    w *= 1.0 - 0.06 * abs(sin(t * 60.0));
    // the stem only below the blade: elsewhere well outside, or the whole card would be half covered
    float stem = uv.x < -0.82 ? 0.06 - abs(uv.y) : -1.0;
    return max(w - abs(uv.y), stem);
}

vec3 idDebrisLeafColour(uint variant)
{
    const vec3 palette[8] = vec3[8](vec3(0.20, 0.32, 0.06), vec3(0.42, 0.40, 0.05),
                                    vec3(0.62, 0.36, 0.03), vec3(0.58, 0.16, 0.03),
                                    vec3(0.40, 0.08, 0.03), vec3(0.30, 0.17, 0.06),
                                    vec3(0.55, 0.45, 0.10), vec3(0.22, 0.12, 0.05));
    return palette[(variant >> 2u) % 8u];
}

void main()
{
    uint kind = uint(vary_debris_info.x + 0.5);
    uint variant = uint(vary_debris_info.y + 0.5);
    float life = vary_debris_info.z;
    vec3 world = vary_debris_world;
    vec3 cam = id_rain_cam.xyz + id_rain_anchor_agent;
    float clock = id_rain_cam.w;
    vec2 uv = vary_debris_uv;
    float shadow = vary_debris_shadow;
    vec3 view = normalize(cam - world);

    vec3 base = vec3(0.5);
    vec3 emissive = vec3(0.0);
    float cover = 1.0;
    float through = 0.0;
    IDRainSky sky = idRainSkyAt(world);
    vec3 sky_light = idRainSkyLight(idRainHorizon(view));
    if (kind == DD_LEAVES)
    {
        float d = idDebrisLeafShape(uv, variant);
        cover = clamp(d / max(fwidth(d), 1e-4) + 0.5, 0.0, 1.0);
        base = idDebrisLeafColour(variant);
        float rib = 1.0 - smoothstep(0.0, 0.05, abs(uv.y));
        float veins = 1.0 - smoothstep(0.0, 0.06, abs(fract((uv.x - abs(uv.y) * 0.8) * 4.0) - 0.5) - 0.44);
        base *= 1.0 - 0.25 * max(rib, veins * 0.6);
        float vf = float(variant);
        base *= 0.9 + 0.12 * sin(uv.x * 5.3 + vf) * sin(uv.y * 7.1 + vf * 0.37) + 0.06 * sin((uv.x + uv.y) * 11.0 + vf);
        through = 0.55;
    }
    else if (kind == DD_PAPER)
    {
        float edge = 1.0 - max(abs(uv.x), abs(uv.y) / 0.98);
        cover = clamp(edge / max(fwidth(edge), 1e-4) + 0.5, 0.0, 1.0);
        uint k = variant % 4u;
        base = (k == 3u) ? vec3(0.55, 0.2, 0.15) : ((k == 1u) ? vec3(0.75, 0.75, 0.73) : vec3(0.72, 0.70, 0.64));
        if (k == 0u)
        {
            float printed = step(0.55, fract(uv.y * 9.0)) * step(abs(uv.x), 0.85);
            base *= 1.0 - 0.35 * printed;
        }
        through = 0.3;
    }
    else if (kind == DD_SAND)
    {
        cover = (1.0 - smoothstep(0.4, 1.0, abs(uv.x))) * (1.0 - smoothstep(0.5, 1.0, abs(uv.y))) * 0.8;
        base = ID_SAND_COLOUR * 0.6 * (0.85 + 0.3 * float(variant & 7u) / 7.0);
    }
    else if (kind == DD_EMBERS)
    {
        float r = length(uv);
        cover = 1.0 - smoothstep(0.3, 1.0, r);
        float flicker = 0.7 + 0.3 * sin(clock * (11.0 + float(variant & 15u)) + float(variant));
        float heat = life * flicker;
        emissive = mix(vec3(1.0, 0.12, 0.01), vec3(1.0, 0.55, 0.12), heat) * (6.0 * heat + 0.5) * (1.0 - smoothstep(0.0, 0.8, r));
        base = vec3(0.05);
    }
    else if (kind == DD_MOTES)
    {
        float r = length(uv);
        cover = 1.0 - smoothstep(0.2, 1.0, r);
        float toward_sun = max(dot(-view, sky.sun_dir), 0.0);
        vec3 beam = sky.sun * (0.1 + 3.0 * pow(toward_sun, 8.0)) * shadow;
        vec3 lamps = idRainLamps(world, view);
        float own = 0.35 + 1.3 * fract(float(variant) * 0.618034);
        float twinkle = 0.55 + 0.45 * sin(clock * (0.7 + float(variant & 7u) * 0.35) + float(variant));
        emissive = vec3(0.85, 0.8, 0.72) * (beam + lamps * 1.5 + sky_light * 0.25) * own * twinkle;
        base = vec3(0.0);
        cover *= clamp(dot(emissive, vec3(0.2126, 0.7152, 0.0722)) * 6.0, 0.08, 1.0);
    }
    else
    {
        discard;
    }
    cover *= clamp(life * 3.0, 0.0, 1.0);
    if (cover <= 0.002 || world.z < id_rain_water || idDebrisHidden(world, cam))
    {
        discard;
    }
    if (id_debris_mask != 0)
    {
        frag_color = vec4(min(cover * 25.0, 1.0));
        return;
    }

    vec3 n = normalize(vary_debris_normal);
    if (dot(n, view) < 0.0)
    {
        n = -n;
    }
    vec3 sun_dir = sky.sun_dir;
    float lit_face = max(dot(n, sun_dir), 0.0);
    // the sun through it, seen against the sun (a leaf glows)
    float behind = pow(max(dot(-view, sun_dir), 0.0), 3.0) * max(-dot(n, sun_dir) * 0.5 + 0.5, 0.0);
    float facing = (kind == DD_SAND) ? 0.5 : lit_face;
    vec3 lamps_here = (kind == DD_MOTES || kind == DD_EMBERS) ? vec3(0.0) : idRainLamps(world, view);
    vec3 color = base * (sky_light * 0.9 + sky.sun * shadow * (facing + behind * through * 2.5) + lamps_here * 0.8);
    color += emissive;
    frag_color = vec4(idRainFog(sky, color) * cover, cover);
}
