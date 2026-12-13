/**
 * @file class1/deferred/idSnowUtil.glsl
 * @brief <ID> Weather: the footprints' map readers shared by the lying and deep snow shaders.
 *
 * Part of Five's custom Firestorm fork.
 */

uniform sampler2D id_snow_trail_map;   // r how deep the snow is pressed, g the snow pushed aside
uniform vec4 id_snow_trail;            // xy map corner (agent), z extent (0 = no trail), w fallen now
uniform float id_snow_trail_kept;      // how much of the map's depth is kept since it was drawn

// x how far the snow is pressed down, yz its tilt
vec3 idSnowPressed(vec2 xy)
{
    float extent = id_snow_trail.z;
    if (extent <= 0.0)
    {
        return vec3(0.0);
    }
    vec2 uv = (xy - id_snow_trail.xy) / extent;
    if (any(lessThan(uv, vec2(0.0))) || any(greaterThan(uv, vec2(1.0))))
    {
        return vec3(0.0);
    }
    float size = float(textureSize(id_snow_trail_map, 0).x);
    float o = 0.75 / size;
    float ll = textureLod(id_snow_trail_map, uv + vec2(-o, -o), 0.0).r;
    float rl = textureLod(id_snow_trail_map, uv + vec2(o, -o), 0.0).r;
    float lh = textureLod(id_snow_trail_map, uv + vec2(-o, o), 0.0).r;
    float rh = textureLod(id_snow_trail_map, uv + vec2(o, o), 0.0).r;
    float per = 0.03125 * size / extent / 3.0;
    return vec3((ll + rl + lh + rh) * 0.25, (rl + rh - ll - lh) * per, (lh + rh - ll - rl) * per) * id_snow_trail_kept;
}

// How deep the footprints' map is pressed, read as a cubic B-spline
float idSnowPressedSmooth(vec2 xy)
{
    float extent = id_snow_trail.z;
    if (extent <= 0.0)
    {
        return 0.0;
    }
    vec2 uv = (xy - id_snow_trail.xy) / extent;
    if (any(lessThan(uv, vec2(0.0))) || any(greaterThan(uv, vec2(1.0))))
    {
        return 0.0;
    }
    float size = float(textureSize(id_snow_trail_map, 0).x);
    vec2 p = uv * size - vec2(0.5);
    vec2 i = floor(p);
    vec2 f = p - i;
    vec2 f2 = f * f;
    vec2 f3 = f2 * f;
    vec2 w0 = (1.0 - 3.0 * f + 3.0 * f2 - f3) / 6.0;
    vec2 w1 = (4.0 - 6.0 * f2 + 3.0 * f3) / 6.0;
    vec2 w2 = (1.0 + 3.0 * f + 3.0 * f2 - 3.0 * f3) / 6.0;
    vec2 w3 = f3 / 6.0;
    vec2 g0 = w0 + w1;
    vec2 g1 = w2 + w3;
    vec2 h0 = (i - vec2(0.5) + w1 / g0) / size;
    vec2 h1 = (i + vec2(1.5) + w3 / g1) / size;
    float a = textureLod(id_snow_trail_map, vec2(h0.x, h0.y), 0.0).r;
    float b = textureLod(id_snow_trail_map, vec2(h1.x, h0.y), 0.0).r;
    float c = textureLod(id_snow_trail_map, vec2(h0.x, h1.y), 0.0).r;
    float d = textureLod(id_snow_trail_map, vec2(h1.x, h1.y), 0.0).r;
    return (g0.y * (g0.x * a + g1.x * b) + g1.y * (g0.x * c + g1.x * d)) * id_snow_trail_kept;
}

uniform sampler2D id_snow_base_map;   // RGBA32F: x upper surface, y lower (-1e9 none), z inset from the upper's edge (m), w 1 own / 0.5 carried / 0 none
uniform vec2 id_snow_base_corner;     // agent xy of texel (0, 0)'s corner
uniform vec4 id_snow_mesh;            // xy the avatar (agent), z reach, w cells * 16 + levels

const float ID_SNOW_BASE_TEXEL = 0.08;
const float ID_SNOW_BASE_NEAR = 0.3;

float idRainTerrain(vec2 agent_xy);
vec3 idRainTerrainNormal(vec2 xy);
float idRainTerrainBend(vec2 xy, float terrain);

bool idSnowBaseOpen(vec4 v)
{
    return v.x > -1.0e8 && v.y < -1.0e8 && v.z > ID_SNOW_BASE_NEAR * 0.99;
}

float idSnowBaseOwn(vec4 v)
{
    return v.z > 0.0 ? v.x : v.y;
}

vec4 idSnowBaseAt(vec2 xy)
{
    vec2 q = (xy - id_snow_base_corner) / ID_SNOW_BASE_TEXEL - vec2(0.5);
    float size = float(textureSize(id_snow_base_map, 0).x);
    if (any(lessThan(q, vec2(1.0))) || any(greaterThan(q, vec2(size - 3.0))))
    {
        return vec4(-1.0e9, -1.0e9, 0.0, -1.0);
    }
    ivec2 i = ivec2(floor(q));
    vec2 f = fract(q);
    vec4 v[4];
    v[0] = texelFetch(id_snow_base_map, i, 0);
    v[1] = texelFetch(id_snow_base_map, i + ivec2(1, 0), 0);
    v[2] = texelFetch(id_snow_base_map, i + ivec2(0, 1), 0);
    v[3] = texelFetch(id_snow_base_map, i + ivec2(1, 1), 0);
    float w[4] = float[4]((1.0 - f.x) * (1.0 - f.y), f.x * (1.0 - f.y), (1.0 - f.x) * f.y, f.x * f.y);
    int near = -1;
    for (int k = 0; k < 4; ++k)
    {
        if (v[k].w > 0.25 && (near < 0 || w[k] > w[near]))
        {
            near = k;
        }
    }
    if (near < 0)
    {
        return vec4(-1.0e9, -1.0e9, 0.0, -1.0);
    }
    vec4 ref_v = v[near];
    float edges = 0.0;
    for (int k = 0; k < 4; ++k)
    {
        bool opened = v[k].w > 0.25 && idSnowBaseOpen(v[k]);
        if (v[k].w > 0.25 && !opened)
        {
            edges += 1.0;
        }
        if (idSnowBaseOpen(ref_v) && v[k].w > 0.25 && !opened && abs(idSnowBaseOwn(v[k]) - idSnowBaseOwn(v[near])) < 0.15)
        {
            ref_v = v[k];
        }
    }
    vec2 hi = vec2(0.0);
    vec2 lo = vec2(0.0);
    vec2 g = vec2(0.0);
    for (int k = 0; k < 4; ++k)
    {
        if (v[k].w < 0.25)
        {
            continue;
        }
        float wk = w[k] + 1.0e-4;
        float own = idSnowBaseOwn(v[k]);
        bool same_hi = v[k].x < -1.0e8 || ref_v.x < -1.0e8 || abs(v[k].x - ref_v.x) < 0.1;
        bool same_lo = v[k].y < -1.0e8 || ref_v.y < -1.0e8 || abs(v[k].y - ref_v.y) < 0.1;
        vec4 t = v[k];
        if (!same_hi || !same_lo || (idSnowBaseOpen(v[k]) && edges > 0.5))
        {
            float to_hi = ref_v.x > -1.0e8 ? abs(own - ref_v.x) : 1.0e6;
            float to_lo = ref_v.y > -1.0e8 ? abs(own - ref_v.y) : 1.0e6;
            if (min(to_hi, to_lo) > 0.2)
            {
                continue;
            }
            t = to_hi < to_lo ? vec4(own, -1.0e9, ID_SNOW_BASE_NEAR, 1.0) : vec4(-1.0e9, own, -ID_SNOW_BASE_NEAR, 1.0);
        }
        if (t.x > -1.0e8)
        {
            hi += vec2(t.x, 1.0) * wk;
        }
        if (t.y > -1.0e8)
        {
            lo += vec2(t.y, 1.0) * wk;
        }
        g += vec2(t.z, 1.0) * wk;
    }
    if (g.y < 1.0e-6)
    {
        return vec4(-1.0e9, -1.0e9, 0.0, -1.0);
    }
    return vec4(
        hi.y > 1.0e-5 ? hi.x / max(hi.y, 1.0e-6) : -1.0e9,
        lo.y > 1.0e-5 ? lo.x / max(lo.y, 1.0e-6) : -1.0e9,
        g.x / g.y,
        edges < 0.5 ? 1.0 : 0.0);
}

float idSnowBaseOn(vec2 xy)
{
    vec2 q = (xy - id_snow_base_corner) / ID_SNOW_BASE_TEXEL - vec2(0.5);
    float size = float(textureSize(id_snow_base_map, 0).x);
    if (any(lessThan(q, vec2(1.0))) || any(greaterThan(q, vec2(size - 3.0))))
    {
        return 0.0;
    }
    ivec2 i = ivec2(floor(q));
    vec2 f = fract(q);
    vec4 on = vec4(
        texelFetch(id_snow_base_map, i, 0).w > 0.75 ? 1.0 : 0.0,
        texelFetch(id_snow_base_map, i + ivec2(1, 0), 0).w > 0.75 ? 1.0 : 0.0,
        texelFetch(id_snow_base_map, i + ivec2(0, 1), 0).w > 0.75 ? 1.0 : 0.0,
        texelFetch(id_snow_base_map, i + ivec2(1, 1), 0).w > 0.75 ? 1.0 : 0.0);
    return mix(mix(on.x, on.y, f.x), mix(on.z, on.w, f.x), f.y);
}

vec2 idSnowBaseTerrain(float z, vec2 xy)
{
    float t = idRainTerrain(xy);
    if (z < -1.0e8 || t < -1.0e8 || abs(z - t) > 0.35)
    {
        return vec2(z, 0.0);
    }
    vec3 n = idRainTerrainNormal(xy);
    float steep = n.z > 0.0 ? length(n.xy) / max(n.z, 0.3) : 0.0;
    float off = max(0.05 + 0.1 * min(steep, 1.5) + max(idRainTerrainBend(xy, t), 0.0), 0.35 * smoothstep(0.55, 0.85, steep));
    if (abs(z - t) > off)
    {
        return vec2(z, 0.0);
    }
    return vec2(t, 1.0);
}
