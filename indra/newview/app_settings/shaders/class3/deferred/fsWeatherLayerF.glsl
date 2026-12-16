// Weather: the weather pass's layer (fsSnowPassF.glsl, fssnowpass.cpp), read by the sun pass (softenLightF.glsl) and by
// every local light pass (point, multi point, spot, multi spot, batched point and spot, clustered; the tiled sun pass's
// merged clustered lights read the sun pass's copy). The pass works the weather's material change out once per pixel
// before the lighting: the rain's wetness and puddles and the lying snow or sand. The readers apply it to their own
// G-buffer reads with two texelFetch, so the sun and every lamp light the same wet, puddled or covered surface.
// The layer is two targets, 12 bytes a pixel:
//   fs_wx_layer_c (RGBA8):  rgb the cover's own colour (linear), a its roughness; read only where the cover is above 0
//   fs_wx_layer_m (RGBA16): xy the changed normal's direction (eye space, octahedral), z the cover and the puddle, w the
//                           wetness and the ripple crest (two bytes each, fs_wx_pack2). Cleared to 0: nothing changes.
// fs_wx_on 0 (no layer this lighting pass, or the program was not given it): nothing is read.

/*[EXTRA_CODE_HERE]*/

uniform float fs_wx_on;
uniform sampler2D fs_wx_layer_c;
uniform sampler2D fs_wx_layer_m;

vec3 srgb_to_linear(vec3 cs);
vec3 linear_to_srgb(vec3 cl);

// Declared again in softenLightF.glsl and screenSpaceReflTraceF.glsl, which call these functions: a change here goes
// there too
struct FSWeatherTexel
{
    float cover;  // the lying cover over the material, 0..1
    float puddle; // standing water, 0..1 (under the cover)
    float wet;    // the rain's wetness, 0..1 (under the puddle)
    float crest;  // the puddle ripples' roughening, 0..0.05
    vec3 n;       // the direction the cover and the puddle turn the normal toward (eye space, unit)
    vec3 color;   // the cover's colour (linear)
    float rough;  // the cover's perceptual roughness
};

// Two bytes in one 16 bit channel, exact (each value to a whole 1/255 first)
float fs_wx_pack2(float hi, float lo)
{
    return (floor(clamp(hi, 0.0, 1.0) * 255.0 + 0.5) * 256.0 + floor(clamp(lo, 0.0, 1.0) * 255.0 + 0.5)) / 65535.0;
}
vec2 fs_wx_unpack2(float v)
{
    float n = floor(v * 65535.0 + 0.5);
    float hi = floor(n / 256.0);
    return vec2(hi, n - hi * 256.0) / 255.0;
}

// A unit vector to 0..1 octahedral coordinates and back
vec2 fs_wx_oct_encode(vec3 n)
{
    n /= max(abs(n.x) + abs(n.y) + abs(n.z), 1.0e-6);
    vec2 e = n.xy;
    if (n.z < 0.0)
    {
        e = (1.0 - abs(n.yx)) * vec2(n.x >= 0.0 ? 1.0 : -1.0, n.y >= 0.0 ? 1.0 : -1.0);
    }
    return e * 0.5 + 0.5;
}
vec3 fs_wx_oct_decode(vec2 e)
{
    e = e * 2.0 - 1.0;
    vec3 n = vec3(e, 1.0 - abs(e.x) - abs(e.y));
    float t = max(-n.z, 0.0);
    n.x += n.x >= 0.0 ? -t : t;
    n.y += n.y >= 0.0 ? -t : t;
    return normalize(n);
}

// The layer at screen coordinate tc (0..1, as getGBuffer takes it). False where nothing changes (or no layer).
bool fs_wx_fetch(vec2 tc, out FSWeatherTexel t)
{
    t.cover = 0.0;
    t.puddle = 0.0;
    t.wet = 0.0;
    t.crest = 0.0;
    t.n = vec3(0.0, 0.0, 1.0);
    t.color = vec3(0.0);
    t.rough = 1.0;
    if (fs_wx_on <= 0.0)
    {
        return false;
    }
    ivec2 size = textureSize(fs_wx_layer_m, 0);
    ivec2 p = clamp(ivec2(tc * vec2(size)), ivec2(0), size - 1);
    vec4 m = texelFetch(fs_wx_layer_m, p, 0);
    vec2 cp = fs_wx_unpack2(m.z);
    vec2 wc = fs_wx_unpack2(m.w);
    t.cover = cp.x;
    t.puddle = cp.y;
    t.wet = wc.x;
    t.crest = wc.y * 0.05;
    if (t.cover + t.puddle + t.wet <= 0.0)
    {
        return false;
    }
    t.n = fs_wx_oct_decode(m.xy);
    if (t.cover > 0.0)
    {
        vec4 c = texelFetch(fs_wx_layer_c, p, 0);
        t.color = c.rgb;
        t.rough = c.a;
    }
    return true;
}

// The rain on a material (linear base colour, perceptual roughness, metalness): wet where the rain reaches, so rough
// non-metals darken most and every surface gets smoother, metals keeping their colour; puddles a smooth dark mirror
void fs_wx_rain(FSWeatherTexel t, inout vec3 base, inout float rough, inout float metal)
{
    vec3 dry = base;
    if (t.wet > 0.0)
    {
        float porosity = smoothstep(0.15, 0.85, rough) * (1.0 - metal);
        base *= mix(1.0, mix(0.82, 0.5, porosity), t.wet * (1.0 - metal));
        rough = mix(rough, max(rough * 0.35, 0.08), t.wet);
    }
    if (t.puddle > 0.0)
    {
        base = mix(base, dry * 0.35, t.puddle);
        rough = mix(rough, 0.02 + t.crest, t.puddle);
        metal = mix(metal, 0.0, t.puddle);
    }
}

// The lying cover over a material, hiding its wetness and puddles by how much it covers
void fs_wx_cover(FSWeatherTexel t, inout vec3 base, inout float rough, inout float metal)
{
    base = mix(base, t.color, t.cover);
    rough = mix(rough, t.rough, t.cover);
    metal = mix(metal, 0.0, t.cover);
}

// How far the normal turns toward t.n: the puddle and the cover together
float fs_wx_normal_weight(FSWeatherTexel t)
{
    return 1.0 - (1.0 - t.cover) * (1.0 - t.puddle);
}
void fs_wx_normal(FSWeatherTexel t, inout vec3 n)
{
    float w = fs_wx_normal_weight(t);
    if (w > 0.0)
    {
        n = normalize(mix(n, t.n, w));
    }
}

// A local light pass: the G-buffer pixel as the weather changed it, in the G-buffer's own forms. A PBR pixel's albedo,
// ORM and normal (the occlusion goes to 1 under the cover). A legacy pixel stays legacy (sRGB albedo and specular, gloss)
// with the rain's gloss shown as the sun pass shows it, unless wholly covered, where it turns PBR, as the sun pass lights
// the snow there. The sky and pixels the pass left alone come back unchanged.
void fs_weather_gbuffer(inout GBufferInfo gb, vec2 tc)
{
    FSWeatherTexel t;
    if (!fs_wx_fetch(tc, t))
    {
        return;
    }
    bool pbr = GET_GBUFFER_FLAG(gb.gbufferFlag, GBUFFER_FLAG_HAS_PBR);
    float c = t.cover;
    if (pbr)
    {
        vec3 base = gb.albedo.rgb;
        float rough = gb.specular.g + gb.specular.a / 255.0; // unpackRoughness (globalF.glsl)
        float metal = gb.specular.b;
        fs_wx_rain(t, base, rough, metal);
        fs_wx_cover(t, base, rough, metal);
        gb.albedo.rgb = base;
        gb.specular = vec4(mix(gb.specular.r, 1.0, c), rough, metal, 0.0); // ORM, the roughness whole in green
        // the flag is kept: its marks (foliage, skin, deep snow) are read after this
    }
    else
    {
        vec3 base = srgb_to_linear(gb.albedo.rgb);
        vec3 spec = srgb_to_linear(gb.specular.rgb);
        float gloss = clamp(gb.specular.a, 0.0, 1.0);
        float rough = 1.0 - gloss;
        float metal = 0.0;
        fs_wx_rain(t, base, rough, metal);
        // the wet film's gain shows as more gloss and a specular colour (softenLightF.glsl's legacy branch)
        float gain = max(1.0 - rough - gloss, 0.0);
        if (gain > 0.0)
        {
            gb.specular.a = max(gb.specular.a, 1.0 - rough);
            spec = max(spec, vec3(0.06 * gain));
        }
        if (c > 0.0)
        {
            float snow_rough = mix(1.0 - clamp(gb.specular.a, 0.0, 1.0), t.rough, c);
            base = mix(base, t.color, c);
            if (c >= 1.0)
            {
                // wholly covered: snow, a PBR dielectric (the geometric normal stays the one getGBuffer gave)
                gb.albedo.rgb = base;
                gb.specular = vec4(1.0, snow_rough, 0.0, 0.0);
                gb.gbufferFlag = GBUFFER_FLAG_HAS_PBR;
                fs_wx_normal(t, gb.normal);
                return;
            }
            if (gb.specular.a >= 0.0) gb.specular.a = 1.0 - snow_rough; // terrain's negative sentinel left alone
            spec = mix(spec, vec3(0.04), c);
            gb.albedo.a = mix(gb.albedo.a, 0.0, c);
            gb.envIntensity = mix(gb.envIntensity, 0.0, c);
        }
        gb.albedo.rgb = linear_to_srgb(base);
        gb.specular.rgb = linear_to_srgb(spec);
    }
    fs_wx_normal(t, gb.normal);
}
