/**
 * @file class1/deferred/idAuroraLightF.glsl
 * @brief <ID> Weather: the northern lights' light at each place around the viewer, as rays, sheets and haze.
 *
 * Part of Five's custom Firestorm fork.
 */

/*[EXTRA_CODE_HERE]*/

out vec4 frag_color;

uniform sampler2D id_aurora_across;
uniform sampler2D id_aurora_slope;
uniform sampler2D id_aurora_slow;

uniform vec4 id_aurora_look;    // brightness, heading (rad), foot height, colours
uniform vec4 id_aurora_geom;    // dist, swing, span, storm
uniform vec4 id_aurora_step;    // time (s), parts, parity, 1 for all rows
uniform vec2 id_aurora_size;    // the target drawn

const float PI = 3.14159265;
const float R_NEAR = 0.008;
const float R_FAR = 45.0;

uvec3 pcg3(uvec3 v)
{
    v = v * 1664525u + 1013904223u;
    v.x += v.y * v.z;
    v.y += v.z * v.x;
    v.z += v.x * v.y;
    v = v ^ (v >> uvec3(16u));
    v.x += v.y * v.z;
    v.y += v.z * v.x;
    v.z += v.x * v.y;
    return v;
}

vec3 grad(vec3 i)
{
    uvec3 h = pcg3(uvec3(ivec3(i) + ivec3(65536)));
    return normalize(vec3(h & uvec3(0xffffu)) / 32767.5 - 1.0 + vec3(1e-4));
}

float corner(vec3 i, vec3 f, vec3 o)
{
    return dot(grad(i + o), f - o);
}

float idAuroraNoise(vec3 p)
{
    vec3 i = floor(p);
    vec3 f = fract(p);
    vec3 w = f * f * f * (f * (f * 6.0 - 15.0) + 10.0);
    float x00 = mix(corner(i, f, vec3(0.0, 0.0, 0.0)), corner(i, f, vec3(1.0, 0.0, 0.0)), w.x);
    float x10 = mix(corner(i, f, vec3(0.0, 1.0, 0.0)), corner(i, f, vec3(1.0, 1.0, 0.0)), w.x);
    float x01 = mix(corner(i, f, vec3(0.0, 0.0, 1.0)), corner(i, f, vec3(1.0, 0.0, 1.0)), w.x);
    float x11 = mix(corner(i, f, vec3(0.0, 1.0, 1.0)), corner(i, f, vec3(1.0, 1.0, 1.0)), w.x);
    return clamp(0.5 + 0.75 * mix(mix(x00, x10, w.y), mix(x01, x11, w.y), w.z), 0.0, 1.0);
}

float azimuth(int x, int width)
{
    return (float(x) - 0.5) / float(width - 2) * 2.0 * PI;
}

float radius(float v)
{
    return R_NEAR * pow(R_FAR / R_NEAR, v);
}

vec2 place(float az, float r)
{
    float a = az - id_aurora_look.y;
    return vec2(sin(a) * r, cos(a) * r - id_aurora_geom.x) / id_aurora_geom.y;
}

vec4 light_at(float az, float v, float dl)
{
    float r = radius(v);
    vec2 q = place(az, r);
    float t = id_aurora_step.x;
    float swing = id_aurora_geom.y;
    vec2 field = vec2(textureSize(id_aurora_across, 0));
    vec2 uv = vec2((az / (2.0 * PI) * (field.x - 2.0) + 1.0) / field.x, v);
    vec4 a = textureLod(id_aurora_across, uv, 0.0);
    vec4 slope = textureLod(id_aurora_slope, uv, 0.0);
    vec4 slow = textureLod(id_aurora_slow, uv, 0.0);
    float x = q.x + slow.x;
    float diffuse = slow.z;
    float side = q.x * swing;
    float span = exp(-side * side / id_aurora_geom.z) * (1.0 - smoothstep(0.6 * R_FAR, 0.95 * R_FAR, r));
    if (span < 1e-3)
    {
        return vec4(0.0, 0.0, 0.0, 1.0);
    }
    float thinnest = 1.1 * r * dl;
    float dv = 0.5 * dl / log(R_FAR / R_NEAR);
    float ahead = textureLod(id_aurora_slow, uv + vec2(0.0, dv), 0.0).x;
    float behind = textureLod(id_aurora_slow, uv - vec2(0.0, dv), 0.0).x;
    float jump = abs(q.x * dl + ahead - behind);
    float coarse_kept = 1.0 - smoothstep(0.15, 0.5, jump * 7.0);
    float fine_kept = 1.0 - smoothstep(0.15, 0.5, jump * 15.0);
    vec4 brights = vec4(1.0, 0.6, 0.4, 0.4);
    float rayed = 0.0;
    float sheets = 0.0;
    float haze = 0.0;
    for (int k = 0; k < 4; k++)
    {
        float fk = float(k);
        float d = abs(a[k]) * swing / max(slope[k], 0.6);
        haze += brights[k] * exp(-d * d / 0.6);
        if (d > 1.6)
        {
            continue;
        }
        float there = smoothstep(0.36, 0.66, idAuroraNoise(vec3(x * 0.32 + fk * 17.0, 30.0 + fk, t * 0.02)) + 0.1 * brights[k]);
        float pulse = there * (0.3 + 1.0 * idAuroraNoise(vec3(x * 0.7 + fk * 3.0, 2.0 + fk, t * 0.2 - x * 0.04)));
        float core = mix(0.05, 0.22, diffuse * diffuse);
        float width = sqrt(core * core + thinnest * thinnest);
        float body = exp(-d * d / (width * width)) * (0.05 / width) * mix(1.0, 2.2, diffuse);
        float soft_w = 0.15 + core;
        float soft = exp(-d * d / (soft_w * soft_w)) * 0.07;
        float flat_k = brights[k] * pulse * span;
        sheets += flat_k * (0.4 * body + soft);
        if (d > 3.0 * width)
        {
            continue;
        }
        float coarse = mix(0.52, idAuroraNoise(vec3(x * 7.0 + fk * 5.0, fk, t * 0.25)), coarse_kept);
        float fine = mix(0.5, idAuroraNoise(vec3(x * 15.0 + fk * 2.0, 40.0 + fk, t * 0.7)), fine_kept);
        float streaks = 0.1 + 3.0 * coarse * coarse * (0.3 + 1.2 * fine);
        float rays = mix(1.0, streaks, slow.w * (1.0 - 0.8 * diffuse));
        float flicker = 1.0 + id_aurora_look.x * 0.3 * (idAuroraNoise(vec3(x * 4.0, 60.0 + fk, t * 1.8)) - 0.5) * coarse_kept;
        rayed += flat_k * 1.3 * body * rays * flicker;
    }
    return vec4(rayed, sheets, haze * span, slow.y);
}

void main()
{
    ivec2 id = ivec2(gl_FragCoord.xy);
    if (id_aurora_step.w < 0.5 && (id.y & 1) != int(id_aurora_step.z + 0.5))
    {
        discard;
    }
    ivec2 size = ivec2(id_aurora_size + 0.5);
    float az = azimuth(id.x, size.x);
    int parts = int(id_aurora_step.y + 0.5);
    float dl = log(R_FAR / R_NEAR) / float(size.y);
    vec4 sum = vec4(0.0);
    for (int i = 0; i < parts; i++)
    {
        float v = (float(id.y) + (float(i) + 0.5) / float(parts)) / float(size.y);
        sum += light_at(az, v, dl / float(parts));
    }
    frag_color = sum / float(parts);
}
