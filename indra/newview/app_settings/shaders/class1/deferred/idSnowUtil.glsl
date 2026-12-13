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
