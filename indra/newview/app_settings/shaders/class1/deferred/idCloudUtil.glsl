/**
 * @file class1/deferred/idCloudUtil.glsl
 * @brief <ID> Volumetric clouds: cloud density field and cloud shadow lookup, shared by the cloud
 * shaders and every shader that samples sun shadows.
 *
 * Part of Five's custom Firestorm fork.
 */

#ifdef ID_VOLUMETRIC_CLOUDS

uniform sampler3D idCloudNoiseBase;
uniform sampler3D idCloudNoiseDetail;
uniform sampler3D idCloudNoiseWisp;
uniform sampler2D idCloudNoiseCurl;
uniform sampler2D idCloudWeather;

uniform int   id_layer_count;
uniform float id_layer_base[4];
uniform float id_layer_top[4];
uniform float id_layer_coverage[4];
uniform float id_layer_density[4];
uniform float id_layer_detail[4];
uniform int   id_layer_type[4];
uniform vec2  id_layer_wind[4];
uniform vec2  id_layer_streak[4];

uniform mat4  id_eye_to_world;
uniform vec3  id_camera_global;

// id_eye_to_world is a pure rotation, so its transpose takes a camera-relative world vector back to eye space.
vec3 idEyeFromRel(vec3 rel)
{
    return transpose(mat3(id_eye_to_world)) * rel;
}

const float ID_WEATHER_TILE_M = 40960.0;
const float ID_WEATHER_TEXEL_M = 80.0;
const float ID_WEATHER_DIM = 512.0;
const float ID_SIGMA_MAX = 0.04;

float idRemap(float v, float lo, float hi, float new_lo, float new_hi)
{
    return new_lo + (v - lo) * (new_hi - new_lo) / max(hi - lo, 1e-5);
}

// Trilinear filtering has kinks at every texel plane. A field that displaces the cloud surface by
// hundreds of metres turns those kinks into visible creases, so it is read with smoothed weights.
vec4 idTextureSmooth3D(sampler3D tex, vec3 uvw, float dim)
{
    vec3 p = uvw * dim - 0.5;
    vec3 i = floor(p);
    vec3 f = p - i;
    f = f * f * (3.0 - 2.0 * f);
    return textureLod(tex, (i + f + 0.5) / dim, 0.0);
}

// The weather map's texels are 80 m; read up close with plain bilinear filtering, a steep
// coverage threshold turns the creases between texels into flat facets.
vec4 idWeatherSample(vec2 uv, float lod)
{
    if (lod >= 1.0)
    {
        return textureLod(idCloudWeather, uv, lod);
    }
    vec2 p = uv * ID_WEATHER_DIM - 0.5;
    vec2 i = floor(p);
    vec2 f = p - i;
    f = f * f * (3.0 - 2.0 * f);
    return textureLod(idCloudWeather, (i + f + 0.5) * (1.0 / ID_WEATHER_DIM), 0.0);
}

// Cubic B-spline filtering from eight trilinear fetches. Unlike plain trilinear it has no creases
// at texel planes, and unlike smoothstep weights no flat spots at texel centres, so it can drive a
// displacement of a kilometre without leaving a grid on the surface.
vec4 idTextureBSpline3D(sampler3D tex, vec3 uvw, float lod)
{
    float dim = max(128.0 * exp2(-floor(lod)), 1.0);
    vec3 p = uvw * dim - 0.5;
    vec3 i = floor(p);
    vec3 f = p - i;
    vec3 f2 = f * f;
    vec3 f3 = f2 * f;
    vec3 w0 = (1.0 - 3.0 * f + 3.0 * f2 - f3) / 6.0;
    vec3 w1 = (4.0 - 6.0 * f2 + 3.0 * f3) / 6.0;
    vec3 w2 = (1.0 + 3.0 * f + 3.0 * f2 - 3.0 * f3) / 6.0;
    vec3 w3 = f3 / 6.0;
    vec3 g0 = w0 + w1;
    vec3 g1 = w2 + w3;
    vec3 c0 = (i - 0.5 + w1 / g0) / dim;
    vec3 c1 = (i + 1.5 + w3 / g1) / dim;
    vec4 x00 = mix(textureLod(tex, vec3(c1.x, c0.y, c0.z), lod), textureLod(tex, vec3(c0.x, c0.y, c0.z), lod), g0.x);
    vec4 x10 = mix(textureLod(tex, vec3(c1.x, c1.y, c0.z), lod), textureLod(tex, vec3(c0.x, c1.y, c0.z), lod), g0.x);
    vec4 x01 = mix(textureLod(tex, vec3(c1.x, c0.y, c1.z), lod), textureLod(tex, vec3(c0.x, c0.y, c1.z), lod), g0.x);
    vec4 x11 = mix(textureLod(tex, vec3(c1.x, c1.y, c1.z), lod), textureLod(tex, vec3(c0.x, c1.y, c1.z), lod), g0.x);
    return mix(mix(x10, x00, g0.y), mix(x11, x01, g0.y), g1.z);
}

float idWeatherChannel(vec4 w, int layer)
{
    return layer == 0 ? w.r : (layer == 1 ? w.g : (layer == 2 ? w.b : w.a));
}

// x: base noise period in metres, y: detail noise period, z: base erosion strength, w: vertical squash.
// Periods divide ID_WEATHER_TILE_M so the field stays continuous where the camera position wraps.
vec4 idCloudTypeParams(int type)
{
    if (type == 1) return vec4(5120.0, 640.0, 0.0, 1.0);   // cumulonimbus
    if (type == 2) return vec4(5120.0, 640.0, 0.0, 2.0);   // stratus
    if (type == 3) return vec4(1280.0, 320.0, 0.9, 1.5);   // stratocumulus
    if (type == 4) return vec4(1280.0, 160.0, 1.0, 2.0);   // altocumulus
    if (type == 5) return vec4(2560.0, 640.0, 0.0, 4.0);   // cirrus
    return vec4(1280.0, 320.0, 1.0, 1.0);                   // cumulus
}

// Extinction at a given density setting, so thin cloud types stay translucent.
float idCloudTypeExtinction(int type)
{
    if (type == 1) return 1.2;
    if (type == 2) return 0.6;
    if (type == 3) return 0.8;
    if (type == 4) return 1.4;
    if (type == 5) return 0.6;
    if (type == 6) return 10.0;
    return 1.0;
}

// How far below the layer top a cell's dome peaks, from 0 (small cell) to 1 (large cell).
float idCloudCellTop(int type, float size)
{
    if (type == 1) return mix(0.5, 1.0, size);
    if (type == 3) return mix(0.4, 0.9, size);
    if (type == 4) return mix(0.4, 0.6, size);
    if (type == 0) return mix(0.5, 1.0, size);
    return 1.0;
}

// The part of the cell's squared radius used up at height fraction h. A cell holds cloud where
// its coverage x, about 1 - (r/R)^2, is above this, so a quadratic gives a dome.
float idCloudHeightCost(int type, float h, float top)
{
    float hh = h / top;
    if (type == 1)
    {
        // A broad mountain of cloud that narrows into a column of about half its base radius, which
        // carries on up to the anvil.
        // Towers stay nearly as broad as the base, so the anvil grows out of the storm instead of
        // sitting on a narrow stalk like a mushroom cap.
        float spread = 0.25 * smoothstep(0.55, 0.85, h);
        return max(0.3 * smoothstep(0.0, 0.6, hh) - spread, 0.08) + smoothstep(0.95, 1.0, h) + 0.6 * (1.0 - smoothstep(0.0, 0.03, h));
    }
    if (type == 2)
    {
        return 1.0 - smoothstep(0.0, 0.3, h) * (1.0 - smoothstep(0.5, 1.0, h));
    }
    if (type == 5)
    {
        return 1.0 - smoothstep(0.0, 0.4, h) * (1.0 - smoothstep(0.5, 0.9, h));
    }
    if (type == 0)
    {
        // Steep, bulging sides for most of the height, then a rounded crown.
        float hh2 = hh * hh;
        return hh2 * hh2 + 0.6 * (1.0 - smoothstep(0.0, 0.15, h));
    }
    return hh * hh + 0.6 * (1.0 - smoothstep(0.0, 0.15, h));
}

// Bounds on idCloudCellTop(type, size) for heaped non-storm types: x = min (size 0), y = max (size 1).
vec2 idCloudCellTopRange(int type)
{
    if (type == 3) return vec2(0.4, 0.9);
    if (type == 4) return vec2(0.4, 0.6);
    return vec2(0.5, 1.0);
}

// Lightweight density for non-storm, non-fog cloud types (cumulus, stratus, stratocumulus,
// altocumulus, cirrus). Referenced directly by gIDCloudsFastProgram so Fog/Cumulonimbus and
// idTextureBSpline3D are dead-stripped from its linked binary.
float idCloudDensitySimpleCheap(vec3 world_pos, int layer, float footprint_m)
{
    float base = id_layer_base[layer];
    float top = id_layer_top[layer];
    float h = (world_pos.z - base) / max(top - base, 1.0);
    if (h <= 0.0 || h >= 1.0)
    {
        return 0.0;
    }

    int type = id_layer_type[layer];
    if (type == 4 && h >= 0.725)
    {
        return 0.0;
    }

    vec2 xy = world_pos.xy - id_layer_wind[layer];
    vec2 wuv = xy / ID_WEATHER_TILE_M;

    float weather_lod = log2(max(footprint_m / ID_WEATHER_TEXEL_M, 1.0));
    float c = id_layer_coverage[layer];
    float inv_c = 1.0 / max(c, 0.05);
    float overcast = smoothstep(0.85, 1.0, c);

    if (type == 2 || type == 5)
    {
        float envelope = 1.0 - idCloudHeightCost(type, h, 1.0);
        if (envelope <= 0.0)
        {
            return 0.0;
        }
        float x = clamp((idWeatherChannel(textureLod(idCloudWeather, wuv, weather_lod), layer) + c - 1.0) * inv_c, 0.0, 1.0);
        x = mix(x, 1.0, overcast);
        if (x <= 0.0)
        {
            return 0.0;
        }

        vec4 tp = idCloudTypeParams(type);
        vec2 st = id_layer_streak[layer];
        vec2 uv = vec2(dot(xy, st), dot(xy, vec2(-st.y, st.x)));
        if (type == 5)
        {
            float bend = textureLod(idCloudNoiseBase, vec3(uv.x / 20480.0, uv.y / 5120.0, 0.37), 1.0).r;
            uv.y += (bend - 0.5) * 3000.0;
        }
        float along = type == 5 ? 0.0625 : 0.5;
        vec2 nxy = uv * vec2(along, 1.0);

        float base_lod = log2(max(footprint_m / (tp.x / 128.0), 1.0));
        vec4 n = textureLod(idCloudNoiseBase, vec3(nxy, world_pos.z * tp.w) / tp.x, base_lod);

        if (type == 5)
        {
            float band = smoothstep(0.0, 0.6, x + 0.25 * c);
            float strand = 1.0 - abs(n.r * 2.0 - 1.0);
            float bundle = smoothstep(0.3, 0.55, n.g);
            float lo = 0.6 - 0.35 * c;
            float hair = strand * bundle;
            if (hair <= lo)
            {
                return 0.0;
            }
            return smoothstep(lo, lo + 0.2, hair) * band * envelope * id_layer_density[layer] * idCloudTypeExtinction(type);
        }

        float worley = n.g * 0.625 + n.b * 0.25 + n.a * 0.125;
        float mottle = mix(worley, 0.5, 0.4 * id_layer_detail[layer]);
        float sheet = x + (mottle - 0.5) * 0.6 - (1.0 - c) * 0.8;
        float d = smoothstep(0.0, 0.5, sheet) * mix(0.5, 1.0, mottle) * envelope;
        return d * id_layer_density[layer] * idCloudTypeExtinction(type);
    }

    if (overcast <= 0.0)
    {
        float reach = (idWeatherChannel(textureLod(idCloudWeather, wuv, weather_lod + 3.0), layer) + c - 1.0) * inv_c;
        if (reach <= -0.5)
        {
            return 0.0;
        }
    }

    vec4 tp = idCloudTypeParams(type);
    float base_lod = log2(max(footprint_m / (tp.x / 128.0), 1.0));
    vec4 nw = textureLod(idCloudNoiseBase, vec3(xy, world_pos.z * tp.w) / tp.x, base_lod);
    vec2 warp = (nw.rg - 0.5) * (type == 3 ? 500.0 : (type == 4 ? 160.0 : 450.0));

    vec2 wuv_w = (xy + warp) / ID_WEATHER_TILE_M;
    float x = 1.0;
    if (overcast < 1.0)
    {
        float xw = clamp((idWeatherChannel(textureLod(idCloudWeather, wuv_w, weather_lod), layer) + c - 1.0) * inv_c, 0.0, 1.0);
        x = mix(xw, 1.0, overcast);
        if (x <= 0.0)
        {
            return 0.0;
        }
    }

    float hb = clamp(h + (nw.a - 0.5) * 0.25 * mix(0.35, 1.0, smoothstep(0.0, 0.25, h)), 0.0, 1.0);
    float edge = (type == 3 || type == 4) ? 3.0 : 2.5;
    float ch;
    if (overcast >= 1.0)
    {
        vec2 top_range = idCloudCellTopRange(type);
        ch = clamp((x - idCloudHeightCost(type, hb, top_range.y)) * edge, 0.0, 1.0);
    }
    else
    {
        // idCloudHeightCost is strictly decreasing in top, so skip the blurred weather fetch xb
        // whenever ch is already clamped to 0 (outside max dome) or 1 (inside min dome core).
        vec2 top_range = idCloudCellTopRange(type);
        float ch_max = (x - idCloudHeightCost(type, hb, top_range.y)) * edge;
        if (ch_max <= 0.0)
        {
            return 0.0;
        }
        float ch_min = (x - idCloudHeightCost(type, hb, top_range.x)) * edge;
        if (ch_min >= 1.0)
        {
            ch = 1.0;
        }
        else
        {
            float xb = clamp((idWeatherChannel(textureLod(idCloudWeather, wuv_w, weather_lod + 3.0), layer) + c - 1.0) * inv_c, 0.0, 1.0);
            float size = smoothstep(0.0, 0.6, mix(xb, 1.0, overcast));
            ch = clamp((x - idCloudHeightCost(type, hb, mix(top_range.x, top_range.y, size))) * edge, 0.0, 1.0);
        }
    }
    if (ch <= 0.0)
    {
        return 0.0;
    }

    float worley = nw.g * 0.625 + nw.b * 0.25 + nw.a * 0.125;
    float shape = mix(1.0, idRemap(nw.r, worley - 1.0, 1.0, 0.0, 1.0), tp.z);
    float d = idRemap(shape, 1.0 - ch, 1.0, 0.0, 1.0);
    if (d <= 0.0)
    {
        return 0.0;
    }
    return clamp(d, 0.0, 1.0) * id_layer_density[layer] * idCloudTypeExtinction(type);
}

// Lightweight density evaluation for all cloud types without detail erosion, B-spline or smooth filtering.
float idCloudDensityCheap(vec3 world_pos, int layer, float footprint_m)
{
    int type = id_layer_type[layer];
    if (type != 1 && type != 6)
    {
        return idCloudDensitySimpleCheap(world_pos, layer, footprint_m);
    }

    float base = id_layer_base[layer];
    float top = id_layer_top[layer];
    float h = (world_pos.z - base) / max(top - base, 1.0);
    if (h <= 0.0 || h >= 1.0)
    {
        return 0.0;
    }

    vec2 xy = world_pos.xy - id_layer_wind[layer];
    vec2 wuv = xy / ID_WEATHER_TILE_M;

    float weather_lod = log2(max(footprint_m / ID_WEATHER_TEXEL_M, 1.0));
    float c = id_layer_coverage[layer];
    float inv_c = 1.0 / max(c, 0.05);
    float overcast = smoothstep(0.85, 1.0, c);

    if (type == 6)
    {
        float xraw = clamp((idWeatherChannel(textureLod(idCloudWeather, wuv, weather_lod), layer) + c - 1.0) * inv_c, 0.0, 1.0);
        if (xraw <= 0.0 && overcast <= 0.0)
        {
            return 0.0;
        }
        float thick = clamp(top - base, 10.0, 1000.0);
        float period = ID_WEATHER_TILE_M / max(1.0, round(ID_WEATHER_TILE_M / (4.0 * thick)));
        vec3 fp = vec3(xy, world_pos.z) / period;
        float fog_lod = log2(max(footprint_m / (period / 128.0), 1.0));
        vec4 fn = textureLod(idCloudNoiseBase, fp, fog_lod);

        float fpatch = mix(smoothstep(0.0, 0.5, xraw), mix(0.5, 1.0, xraw), overcast);
        float fbase = clamp(idRemap(fn.g * 0.625 + fn.b * 0.25 + fn.a * 0.125, 0.3, 0.67, 0.0, 1.0), 0.0, 1.0);
        float surface = (0.55 + 0.35 * (fbase - 0.5) * 2.0) * mix(smoothstep(0.0, 0.6, xraw), 1.0, overcast);
        float body = 1.0 - smoothstep(surface - 0.075, surface + 0.075, h);
        return body * fpatch * id_layer_density[layer] * idCloudTypeExtinction(6);
    }

    vec4 tp = idCloudTypeParams(1);
    float base_lod = log2(max(footprint_m / (tp.x / 128.0), 1.0));
    vec3 base_uvw = vec3(xy, world_pos.z) / tp.x;
    vec4 nw = textureLod(idCloudNoiseBase, base_uvw, max(base_lod, 1.0));
    vec4 big = textureLod(idCloudNoiseBase, vec3(xy, world_pos.z) / 10240.0, base_lod);
    float column = 1.0 - 0.75 * smoothstep(0.25, 0.55, h);
    vec2 warp = (vec2(nw.g, nw.b) - 0.5) * (1600.0 * mix(0.6, 1.0, column))
              + ((big.rg - 0.5) * 1500.0 + (nw.rg - 0.5) * 1400.0) * column;
    float hb_bias = (big.b - 0.5) * 0.06;
    float calm = mix(0.5, 1.0, smoothstep(0.0, 0.15, h)) * mix(1.0, 0.4, smoothstep(0.75, 0.95, h));
    warp *= calm;
    hb_bias *= calm;
    warp -= normalize(id_layer_streak[layer]) * (2000.0 * smoothstep(0.6, 0.95, h));
    hb_bias += (nw.b - 0.5) * 0.15 * (1.0 - smoothstep(0.3, 0.6, h));

    vec2 wuv_w = (xy + warp) / ID_WEATHER_TILE_M;
    float x = 1.0;
    float xb = 1.0;
    if (overcast < 1.0)
    {
        float xw = clamp((idWeatherChannel(textureLod(idCloudWeather, wuv_w, weather_lod), layer) + c - 1.0) * inv_c, 0.0, 1.0);
        x = mix(xw, 1.0, overcast);
        xb = clamp((idWeatherChannel(textureLod(idCloudWeather, wuv_w, weather_lod + 3.0), layer) + c - 1.0) * inv_c, 0.0, 1.0);
        x = mix(x, max(x, xb), smoothstep(0.6, 0.85, h));
    }
    float hb = clamp(h + (nw.g - 0.5) * 0.25 * mix(0.35, 1.0, smoothstep(0.0, 0.06, h)), 0.0, 1.0);
    float size = smoothstep(0.0, 0.6, mix(xb, 1.0, overcast));
    float ch = clamp((x - idCloudHeightCost(1, hb, mix(0.5, 1.0, size)) - hb_bias) * 2.5, 0.0, 1.0);
    return ch * id_layer_density[layer] * idCloudTypeExtinction(1);
}

#define ID_CURL_PERIOD_M 3000.0
#define ID_CURL_WARP_M 120.0

// Swirl offset for the detail lookups, strongest at the cloud base and fading to nothing at the top.
vec2 idCloudCurlWarp(vec2 xy, float height_fraction)
{
    vec2 c = textureLod(idCloudNoiseCurl, xy / ID_CURL_PERIOD_M, 0.0).xy * 2.0 - 1.0;
    return c * (ID_CURL_WARP_M * (1.0 - height_fraction));
}

vec2 idCloudCurlStreak(vec2 xy, float height_fraction, vec2 st, float along)
{
    vec2 w = idCloudCurlWarp(xy, height_fraction);
    return vec2(dot(w, st), dot(w, vec2(-st.y, st.x))) * vec2(along, 1.0);
}

// Primary density for non-storm, non-fog cloud types (no B-spline filtering).
float idCloudDensitySimpleP(vec3 world_pos, int layer, float footprint_m, bool cheap, out float profile)
{
    profile = 0.0;
    float base = id_layer_base[layer];
    float top = id_layer_top[layer];
    float h = (world_pos.z - base) / max(top - base, 1.0);
    if (h <= 0.0 || h >= 1.0)
    {
        return 0.0;
    }

    int type = id_layer_type[layer];
    if (type == 4 && h >= 0.725)
    {
        return 0.0;
    }

    vec2 xy = world_pos.xy - id_layer_wind[layer];
    vec2 wuv = xy / ID_WEATHER_TILE_M;

    float weather_lod = log2(max(footprint_m / ID_WEATHER_TEXEL_M, 1.0));
    float c = id_layer_coverage[layer];
    float inv_c = 1.0 / max(c, 0.05);
    float overcast = smoothstep(0.85, 1.0, c);

    if (type == 2 || type == 5)
    {
        float envelope = 1.0 - idCloudHeightCost(type, h, 1.0);
        if (envelope <= 0.0)
        {
            return 0.0;
        }
        vec4 ws = cheap ? textureLod(idCloudWeather, wuv, weather_lod) : idWeatherSample(wuv, weather_lod);
        float x = clamp((idWeatherChannel(ws, layer) + c - 1.0) * inv_c, 0.0, 1.0);
        x = mix(x, 1.0, overcast);
        if (x <= 0.0)
        {
            return 0.0;
        }

        // Stratus and cirrus noise is stretched along the streak direction. streak is an integer
        // lattice vector, so the rotated field still tiles with the weather map.
        vec4 tp = idCloudTypeParams(type);
        vec2 st = id_layer_streak[layer];
        vec2 uv = vec2(dot(xy, st), dot(xy, vec2(-st.y, st.x)));
        if (type == 5)
        {
            float bend = textureLod(idCloudNoiseBase, vec3(uv.x / 20480.0, uv.y / 5120.0, 0.37), 1.0).r;
            uv.y += (bend - 0.5) * 3000.0;
        }
        float along = type == 5 ? 0.0625 : 0.5;
        vec2 nxy = uv * vec2(along, 1.0);

        float base_lod = log2(max(footprint_m / (tp.x / 128.0), 1.0));
        vec3 base_uvw = vec3(nxy, world_pos.z * tp.w) / tp.x;
        vec4 n = (type == 5 && !cheap && base_lod < 1.0)
            ? idTextureSmooth3D(idCloudNoiseBase, base_uvw, 128.0)
            : textureLod(idCloudNoiseBase, base_uvw, base_lod);

        if (type == 5)
        {
            float band = smoothstep(0.0, 0.6, x + 0.25 * c);
            float strand = 1.0 - abs(n.r * 2.0 - 1.0);
            float bundle = smoothstep(0.3, 0.55, n.g);
            float lo = 0.6 - 0.35 * c;
            if (strand * bundle <= lo)
            {
                return 0.0;
            }
            float detail = 0.5;
            if (!cheap && id_layer_detail[layer] > 0.0)
            {
                float detail_lod = log2(max(footprint_m / (tp.y / 32.0), 1.0));
                vec3 dn = textureLod(idCloudNoiseDetail, vec3(nxy + idCloudCurlStreak(xy, h, st, along), world_pos.z) / tp.y, detail_lod).rgb;
                detail = dn.r * 0.625 + dn.g * 0.25 + dn.b * 0.125;
            }
            float fibre = 1.0 - abs(detail * 2.0 - 1.0);
            float hair = strand * mix(1.0, fibre, 0.7 * id_layer_detail[layer]) * bundle;
            profile = smoothstep(lo, lo + 0.2, hair) * band * envelope;
            return profile * id_layer_density[layer] * idCloudTypeExtinction(type);
        }

        float worley = n.g * 0.625 + n.b * 0.25 + n.a * 0.125;
        float detail_w = 0.4 * id_layer_detail[layer];
        float detail = 0.5;
        if (!cheap && detail_w > 0.0)
        {
            float max_mottle = mix(worley, 1.0, detail_w);
            if (x + (max_mottle - 0.5) * 0.6 - (1.0 - c) * 0.8 <= 0.0)
            {
                return 0.0;
            }
            float detail_lod = log2(max(footprint_m / (tp.y / 32.0), 1.0));
            vec3 dn = textureLod(idCloudNoiseDetail, vec3(nxy + idCloudCurlStreak(xy, h, st, along), world_pos.z) / tp.y, detail_lod).rgb;
            detail = dn.r * 0.625 + dn.g * 0.25 + dn.b * 0.125;
        }
        float mottle = mix(worley, detail, detail_w);
        float sheet = x + (mottle - 0.5) * 0.6 - (1.0 - c) * 0.8;
        float d = smoothstep(0.0, 0.5, sheet) * mix(0.5, 1.0, mottle) * envelope;
        profile = d;
        return d * id_layer_density[layer] * idCloudTypeExtinction(type);
    }

    // Heaped non-storm types: cumulus, stratocumulus, altocumulus.
    if (overcast <= 0.0)
    {
        float reach = (idWeatherChannel(textureLod(idCloudWeather, wuv, weather_lod + 3.0), layer) + c - 1.0) * inv_c;
        if (reach <= -0.5)
        {
            return 0.0;
        }
    }

    vec4 tp = idCloudTypeParams(type);
    float base_lod = log2(max(footprint_m / (tp.x / 128.0), 1.0));
    vec3 base_uvw = vec3(xy, world_pos.z * tp.w) / tp.x;
    vec4 nw = (!cheap && base_lod < 1.0) ? idTextureSmooth3D(idCloudNoiseBase, base_uvw, 128.0)
                                         : textureLod(idCloudNoiseBase, base_uvw, base_lod);

    vec2 warp = (nw.rg - 0.5) * (type == 3 ? 500.0 : (type == 4 ? 160.0 : 450.0));
    vec2 wuv_w = (xy + warp) / ID_WEATHER_TILE_M;
    float x = 1.0;
    if (overcast < 1.0)
    {
        vec4 ws = cheap ? textureLod(idCloudWeather, wuv_w, weather_lod) : idWeatherSample(wuv_w, weather_lod);
        float xw = clamp((idWeatherChannel(ws, layer) + c - 1.0) * inv_c, 0.0, 1.0);
        x = mix(xw, 1.0, overcast);
        if (x <= 0.0)
        {
            return 0.0;
        }
    }

    float hb = clamp(h + (nw.a - 0.5) * 0.25 * mix(0.35, 1.0, smoothstep(0.0, 0.25, h)), 0.0, 1.0);
    float edge = (type == 3 || type == 4) ? 3.0 : 2.5;
    float ch;
    if (overcast >= 1.0)
    {
        vec2 top_range = idCloudCellTopRange(type);
        ch = clamp((x - idCloudHeightCost(type, hb, top_range.y)) * edge, 0.0, 1.0);
    }
    else
    {
        vec2 top_range = idCloudCellTopRange(type);
        float ch_max = (x - idCloudHeightCost(type, hb, top_range.y)) * edge;
        if (ch_max <= 0.0)
        {
            return 0.0;
        }
        float ch_min = (x - idCloudHeightCost(type, hb, top_range.x)) * edge;
        if (ch_min >= 1.0)
        {
            ch = 1.0;
        }
        else
        {
            float xb = clamp((idWeatherChannel(textureLod(idCloudWeather, wuv_w, weather_lod + 3.0), layer) + c - 1.0) * inv_c, 0.0, 1.0);
            float size = smoothstep(0.0, 0.6, mix(xb, 1.0, overcast));
            ch = clamp((x - idCloudHeightCost(type, hb, mix(top_range.x, top_range.y, size))) * edge, 0.0, 1.0);
        }
    }
    if (ch <= 0.0)
    {
        return 0.0;
    }
    profile = ch;

    float worley = nw.g * 0.625 + nw.b * 0.25 + nw.a * 0.125;
    float shape = mix(1.0, idRemap(nw.r, worley - 1.0, 1.0, 0.0, 1.0), tp.z);
    float d = idRemap(shape, 1.0 - ch, 1.0, 0.0, 1.0);
    if (d <= 0.0)
    {
        return 0.0;
    }

    if (!cheap)
    {
        float dist = length(world_pos - id_camera_global);
        float hf_fade = clamp((dist - 50.0) / 100.0, 0.0, 1.0);
        if (id_layer_detail[layer] > 0.0)
        {
            // Detail after Schneider, Nubis Cubed (2023): thin cloud erodes into curly wisps, dense
            // cloud into billows, and within 150 m a folded high-frequency noise adds fine edges.
            float wisp_lod = log2(max(footprint_m, 1.0));
            vec4 wn = textureLod(idCloudNoiseWisp, vec3(xy + idCloudCurlWarp(xy, h), world_pos.z) / 128.0, wisp_lod);
            float dense = clamp(d, 0.0, 1.0);
            float wispy = mix(wn.r, wn.g, ch);
            float billowy = mix(wn.b, wn.a, sqrt(sqrt(ch))) * 0.3;
            float erosion = mix(wispy, billowy, dense);
            if (hf_fade < 1.0)
            {
                float wg = abs(abs(wn.g * 2.0 - 1.0) * 2.0 - 1.0);
                float wg2 = wg * wg;
                float wa = abs(abs(wn.a * 2.0 - 1.0) * 2.0 - 1.0);
                float hhf = mix(1.0 - wg2 * wg2, wa * wa, dense);
                erosion = mix(clamp(hhf, 0.0, 1.0), erosion, mix(0.9, 1.0, hf_fade));
            }
            erosion *= id_layer_detail[layer];
            d = clamp((d - erosion) / max(1.0 - erosion, 1e-3), 0.0, 1.0);
            if (d <= 0.0)
            {
                return 0.0;
            }
        }
        else
        {
            d = clamp(d, 0.0, 1.0);
        }
        if (d < 1.0)
        {
            float ld = clamp(id_layer_density[layer], 0.0, 1.0);
            float ld2 = ld * ld;
            float exp_p = mix(0.3, 0.6, max(ld2 * ld2, 1e-4));
            if (hf_fade < 1.0)
            {
                exp_p *= mix(0.5, 1.0, hf_fade);
            }
            d = pow(d, exp_p);
        }
        if (hf_fade < 1.0)
        {
            d *= mix(0.666, 1.0, hf_fade);
        }
        d *= clamp(idRemap(dist, 10.0, 120.0, 0.25, 1.0), 0.25, 1.0);
    }

    return clamp(d, 0.0, 1.0) * id_layer_density[layer] * idCloudTypeExtinction(type);
}

// Normalised cloud density of one layer at world_pos (x, y: global metres wrapped to the weather
// tile, z: metres above sea level). footprint_m is the size of the sampled area, for mip selection.
// cheap skips the detail erosion, for light and shadow marches. profile is the large-scale fill of
// the cloud before any detail, 1 deep inside and 0 outside.
float idCloudDensityP(vec3 world_pos, int layer, float footprint_m, bool cheap, out float profile)
{
    int type = id_layer_type[layer];
    if (type != 1 && type != 6)
    {
        return idCloudDensitySimpleP(world_pos, layer, footprint_m, cheap, profile);
    }

    profile = 0.0;
    float base = id_layer_base[layer];
    float top = id_layer_top[layer];
    float h = (world_pos.z - base) / max(top - base, 1.0);
    if (h <= 0.0 || h >= 1.0)
    {
        return 0.0;
    }

    vec2 xy = world_pos.xy - id_layer_wind[layer];
    vec2 wuv = xy / ID_WEATHER_TILE_M;

    float weather_lod = log2(max(footprint_m / ID_WEATHER_TEXEL_M, 1.0));
    float c = id_layer_coverage[layer];
    float inv_c = 1.0 / max(c, 0.05);
    float overcast = smoothstep(0.85, 1.0, c);

    if (type == 6)
    {
        vec4 ws = cheap ? textureLod(idCloudWeather, wuv, weather_lod) : idWeatherSample(wuv, weather_lod);
        float xraw = clamp((idWeatherChannel(ws, layer) + c - 1.0) * inv_c, 0.0, 1.0);
        if (xraw <= 0.0 && overcast <= 0.0)
        {
            return 0.0;
        }

        float thick = clamp(top - base, 10.0, 1000.0);
        float period = ID_WEATHER_TILE_M / max(1.0, round(ID_WEATHER_TILE_M / (4.0 * thick)));
        vec3 fp = vec3(xy, world_pos.z) / period;
        float fog_lod = log2(max(footprint_m / (period / 128.0), 1.0));
        vec4 fn = (!cheap && fog_lod < 1.0) ? idTextureBSpline3D(idCloudNoiseBase, fp, 0.0) : textureLod(idCloudNoiseBase, fp, fog_lod);

        float fpatch = mix(smoothstep(0.0, 0.5, xraw), mix(0.5, 1.0, xraw), overcast);
        float fbase = clamp(idRemap(fn.g * 0.625 + fn.b * 0.25 + fn.a * 0.125, 0.3, 0.67, 0.0, 1.0), 0.0, 1.0);
        float surface = (0.55 + 0.35 * (fbase - 0.5) * 2.0) * mix(smoothstep(0.0, 0.6, xraw), 1.0, overcast);
        float body = 1.0 - smoothstep(surface - 0.075, surface + 0.075, h);
        float fd = body;
        if (!cheap)
        {
            float wisp_mask = (1.0 - smoothstep(surface - 0.1, 1.0, h)) * id_layer_detail[layer];
            if (wisp_mask * 0.3 > body)
            {
                float fd_lod = log2(max(footprint_m / (period / 256.0), 1.0));
                vec3 fdn = textureLod(idCloudNoiseDetail, fp * 8.0, fd_lod).rgb;
                float fdetail = fdn.r * 0.625 + fdn.g * 0.25 + fdn.b * 0.125;
                fd = max(body, smoothstep(0.5, 0.62, fdetail) * wisp_mask * 0.3);
            }
        }

        profile = body * fpatch;
        return fd * fpatch * id_layer_density[layer] * idCloudTypeExtinction(6);
    }

    vec4 tp = idCloudTypeParams(1);
    float base_lod = log2(max(footprint_m / (tp.x / 128.0), 1.0));
    vec3 base_uvw = vec3(xy, world_pos.z) / tp.x;
    vec4 nw = cheap ? textureLod(idCloudNoiseBase, base_uvw, max(base_lod, 1.0))
                    : idTextureBSpline3D(idCloudNoiseBase, base_uvw, max(base_lod, 1.0));
    vec2 warp = (vec2(nw.g, nw.b) - 0.5) * 1600.0;
    vec4 big = textureLod(idCloudNoiseBase, vec3(xy, world_pos.z) / 10240.0, base_lod);
    vec4 mid = (cheap || base_lod >= 1.0) ? nw : textureLod(idCloudNoiseBase, base_uvw, base_lod);
    float column = 1.0 - 0.75 * smoothstep(0.25, 0.55, h);
    warp = warp * mix(0.6, 1.0, column) + ((big.rg - 0.5) * 1500.0 + (mid.rg - 0.5) * 1400.0) * column;
    float hb_bias = (big.b - 0.5) * 0.06;
    float calm = mix(0.5, 1.0, smoothstep(0.0, 0.15, h)) * mix(1.0, 0.4, smoothstep(0.75, 0.95, h));
    warp *= calm;
    hb_bias *= calm;
    float shear = smoothstep(0.6, 0.95, h);
    warp -= normalize(id_layer_streak[layer]) * 2000.0 * shear;
    hb_bias += (mid.b - 0.5) * 0.15 * (1.0 - smoothstep(0.3, 0.6, h));

    vec2 wuv_w = (xy + warp) / ID_WEATHER_TILE_M;
    float x = 1.0;
    float xb = 1.0;
    if (overcast < 1.0)
    {
        vec4 ws = cheap ? textureLod(idCloudWeather, wuv_w, weather_lod) : idWeatherSample(wuv_w, weather_lod);
        float xw = clamp((idWeatherChannel(ws, layer) + c - 1.0) * inv_c, 0.0, 1.0);
        x = mix(xw, 1.0, overcast);
        xb = clamp((idWeatherChannel(textureLod(idCloudWeather, wuv_w, weather_lod + 3.0), layer) + c - 1.0) * inv_c, 0.0, 1.0);
        x = mix(x, max(x, xb), smoothstep(0.6, 0.85, h));
    }
    float hb = clamp(h + (nw.g - 0.5) * 0.25 * mix(0.35, 1.0, smoothstep(0.0, 0.06, h)), 0.0, 1.0);
    float size = smoothstep(0.0, 0.6, mix(xb, 1.0, overcast));
    float ch = clamp((x - idCloudHeightCost(1, hb, mix(0.5, 1.0, size)) - hb_bias) * 2.5, 0.0, 1.0);
    if (ch <= 0.0)
    {
        return 0.0;
    }
    profile = ch;
    float d = ch;
    if (!cheap)
    {
        float dist = length(world_pos - id_camera_global);
        d *= clamp(idRemap(dist, 10.0, 120.0, 0.25, 1.0), 0.25, 1.0);
    }
    return clamp(d, 0.0, 1.0) * id_layer_density[layer] * idCloudTypeExtinction(1);
}

float idCloudDensity(vec3 world_pos, int layer, float footprint_m, bool cheap)
{
    if (cheap)
    {
        return idCloudDensityCheap(world_pos, layer, footprint_m);
    }
    float profile;
    return idCloudDensityP(world_pos, layer, footprint_m, false, profile);
}

// profile: the largest fill of any layer at world_pos.
float idCloudDensityAllP(vec3 world_pos, float footprint_m, bool cheap, out float profile)
{
    float d = 0.0;
    profile = 0.0;
    int count = min(id_layer_count, 4);
    for (int i = 0; i < count; ++i)
    {
        if (world_pos.z <= id_layer_base[i] || world_pos.z >= id_layer_top[i])
        {
            continue;
        }
        float p;
        d += idCloudDensityP(world_pos, i, footprint_m, cheap, p);
        profile = max(profile, p);
    }
    return d;
}

float idCloudDensityAll(vec3 world_pos, float footprint_m, bool cheap)
{
    float d = 0.0;
    int count = min(id_layer_count, 4);
    if (cheap)
    {
        for (int i = 0; i < count; ++i)
        {
            if (world_pos.z <= id_layer_base[i] || world_pos.z >= id_layer_top[i])
            {
                continue;
            }
            d += idCloudDensityCheap(world_pos, i, footprint_m);
        }
        return d;
    }
    float profile;
    return idCloudDensityAllP(world_pos, footprint_m, false, profile);
}

// Fast-path entry points for gIDCloudsFastProgram (no Fog/Cumulonimbus/B-spline).
float idCloudDensityAllFastP(vec3 world_pos, float footprint_m, bool cheap, out float profile)
{
    float d = 0.0;
    profile = 0.0;
    int count = min(id_layer_count, 4);
    for (int i = 0; i < count; ++i)
    {
        if (world_pos.z <= id_layer_base[i] || world_pos.z >= id_layer_top[i])
        {
            continue;
        }
        float p;
        d += idCloudDensitySimpleP(world_pos, i, footprint_m, cheap, p);
        profile = max(profile, p);
    }
    return d;
}

float idCloudDensityAllFastCheap(vec3 world_pos, float footprint_m)
{
    float d = 0.0;
    int count = min(id_layer_count, 4);
    for (int i = 0; i < count; ++i)
    {
        if (world_pos.z <= id_layer_base[i] || world_pos.z >= id_layer_top[i])
        {
            continue;
        }
        d += idCloudDensitySimpleCheap(world_pos, i, footprint_m);
    }
    return d;
}

float idCloudSigma(float density)
{
    return density * ID_SIGMA_MAX;
}

// ---- Cloud shadow ----

uniform sampler2D idCloudShadow;
uniform mat4 id_cloud_shadow_matrix;
uniform vec4 id_shadow_layer_base;
uniform vec4 id_shadow_layer_top;
uniform int id_clouds_active;

// id_cloud_shadow_matrix gives the shadow map uv in xy and the altitude in metres in z. Channel i
// of the map holds layer i's transmittance; only the part of each layer above the point applies.
float idSampleCloudShadow(vec3 pos_eye)
{
    if (id_clouds_active == 0)
    {
        return 1.0;
    }
    vec3 s = (id_cloud_shadow_matrix * vec4(pos_eye, 1.0)).xyz;
    vec2 edge = abs(s.xy - 0.5);
    float fade = smoothstep(0.45, 0.5, max(edge.x, edge.y));
    if (fade >= 1.0)
    {
        return 1.0;
    }
    vec4 above = clamp((id_shadow_layer_top - s.z) / max(id_shadow_layer_top - id_shadow_layer_base, vec4(1e-3)), 0.0, 1.0);
    if (max(max(above.x, above.y), max(above.z, above.w)) <= 0.0)
    {
        return 1.0;
    }
    vec4 trans = clamp(textureLod(idCloudShadow, s.xy, 0.0), 0.0, 1.0);
    float shadow = (above.x >= 1.0 ? trans.x : (above.x > 0.0 ? pow(trans.x, above.x) : 1.0))
                 * (above.y >= 1.0 ? trans.y : (above.y > 0.0 ? pow(trans.y, above.y) : 1.0))
                 * (above.z >= 1.0 ? trans.z : (above.z > 0.0 ? pow(trans.z, above.z) : 1.0))
                 * (above.w >= 1.0 ? trans.w : (above.w > 0.0 ? pow(trans.w, above.w) : 1.0));
    return mix(shadow, 1.0, fade);
}

// ---- Alpha composition ----

uniform sampler2D idCloudScene;
uniform sampler2D idCloudDepth;
uniform int id_cloud_scene_active;
uniform int id_haze_pending;

uniform sampler3D idCloudFroxel;
uniform int id_cloud_froxel_active;
uniform float id_froxel_far;

const float ID_FROXEL_NEAR = 0.5;
const int ID_FROXEL_SLICES = 64;

// Far edge of froxel slice k. Slices are spaced exponentially from ID_FROXEL_NEAR out to id_froxel_far;
// slice 0 starts at the camera.
float idFroxelSliceDist(int k)
{
    return ID_FROXEL_NEAR * pow(id_froxel_far / ID_FROXEL_NEAR, float(k) / float(ID_FROXEL_SLICES - 1));
}

// rgb: in-scatter of the cloud mass in front of pos_eye, a: its transmittance. While the haze pass
// is still to run it will fog this pixel again, so the in-scatter is pre-compensated the way the
// cloud composite does it; haze_add and haze_atten are this fragment's haze colour and attenuation.
vec4 idCloudsInFront(vec3 pos_eye, vec3 haze_add, float haze_atten)
{
    if (id_cloud_scene_active == 0)
    {
        return vec4(0.0, 0.0, 0.0, 1.0);
    }
    vec4 cs = texelFetch(idCloudScene, ivec2(gl_FragCoord.xy), 0);
    float cd = texelFetch(idCloudDepth, ivec2(gl_FragCoord.xy), 0).r;
    float dist = length(pos_eye);
    float behind = smoothstep(cd - 50.0, cd + 50.0, dist);
    vec3 S_f = cs.rgb * behind;  float T_f = mix(1.0, cs.a, behind);
    // Up close the froxels give the cloud in front of this exact distance; they fade out into the
    // per-pixel result over the last tenth of their range.
    if (id_cloud_froxel_active != 0 && dist < id_froxel_far)
    {
        vec2 uv = gl_FragCoord.xy / vec2(textureSize(idCloudScene, 0));
        float k = float(ID_FROXEL_SLICES - 1) * log(max(dist, ID_FROXEL_NEAR) / ID_FROXEL_NEAR) / log(id_froxel_far / ID_FROXEL_NEAR);
        vec4 fr = textureLod(idCloudFroxel, vec3(uv, (k + 0.5) / float(ID_FROXEL_SLICES)), 0.0);
        float w = 1.0 - smoothstep(0.9 * id_froxel_far, id_froxel_far, dist);
        S_f = mix(S_f, fr.rgb, w);
        T_f = mix(T_f, fr.a, w);
    }
    if (id_haze_pending != 0 && T_f < 1.0)
    {
        S_f = clamp((S_f - (1.0 - T_f) * haze_add) / max(haze_atten, 0.02), vec3(-11.2), vec3(11.2));
    }
    return vec4(S_f, T_f);
}

// The destination already holds the clouds over the opaque scene. Blended with the fragment's
// own alpha a, the result is S_f + T_f*(a*c + (1-a)*behind_scene). The result can be negative
// while the haze pass is pending.
vec3 idApplyClouds(vec3 color, vec3 pos_eye, vec3 haze_add, float haze_atten)
{
    if (id_cloud_scene_active == 0)
    {
        return color;
    }
    vec4 cloud = idCloudsInFront(pos_eye, haze_add, haze_atten);
    return color * cloud.a + cloud.rgb;
}

#else

// Some drivers reject an empty compilation unit.
void idCloudUtilDisabled()
{
}

#endif
