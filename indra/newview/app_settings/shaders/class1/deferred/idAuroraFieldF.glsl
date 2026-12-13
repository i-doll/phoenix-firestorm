/**
 * @file class1/deferred/idAuroraFieldF.glsl
 * @brief <ID> Weather: the northern lights' field, how far across each sheet a place is and what changes slowly.
 *
 * Part of Five's custom Firestorm fork.
 */

/*[EXTRA_CODE_HERE]*/

layout(location = 0) out vec4 across_out;
layout(location = 1) out vec4 slope_out;
layout(location = 2) out vec4 slow_out;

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

vec2 warped(vec2 q)
{
    float t = id_aurora_step.x;
    vec2 wq = q * vec2(0.3, 0.8);
    vec2 w = vec2(idAuroraNoise(vec3(wq, t * 0.011)), idAuroraNoise(vec3(wq + vec2(5.2, 1.3), t * 0.011 + 7.0))) - 0.5;
    return w * vec2(2.4, 1.0) * (0.5 + clamp(id_aurora_look.x, 0.0, 1.0));
}

float fold(float x, float k)
{
    float t = id_aurora_step.x;
    return (idAuroraNoise(vec3(x * 0.3 + k * 13.1, k * 3.7, t * 0.02)) - 0.5) * 2.2
        + (idAuroraNoise(vec3(x * 1.3 + k * 7.3, 9.0 + k, t * 0.05)) - 0.5) * 0.5;
}

vec4 across(vec2 q)
{
    vec4 offsets = vec4(0.0, 1.4, -1.0, 2.6);
    vec2 qw = q + warped(q);
    return qw.y - offsets - vec4(fold(qw.x, 0.0), fold(qw.x, 1.0), fold(qw.x, 2.0), fold(qw.x, 3.0));
}

void main()
{
    ivec2 id = ivec2(gl_FragCoord.xy);
    if (id_aurora_step.w < 0.5 && (id.y & 1) != int(id_aurora_step.z + 0.5))
    {
        discard;
    }
    ivec2 size = ivec2(id_aurora_size + 0.5);
    float r = radius((float(id.y) + 0.5) / float(size.y));
    vec2 q = place(azimuth(id.x, size.x), r);
    float t = id_aurora_step.x;
    float e = 0.02;
    vec4 a = across(q);
    vec4 ax = (across(q + vec2(e, 0.0)) - a) / e;
    vec4 ay = (across(q + vec2(0.0, e)) - a) / e;
    vec2 w = warped(q);
    float x = q.x + w.x;
    across_out = a;
    slope_out = sqrt(ax * ax + ay * ay);
    slow_out = vec4(
        w.x,
        1.0 + 0.22 * (idAuroraNoise(vec3(x * 0.6, (q.y + w.y) * 0.4, t * 0.03)) - 0.5),
        smoothstep(0.35, 0.75, idAuroraNoise(vec3(x * 0.13, 70.0, t * 0.012))),
        smoothstep(0.36, 0.66, idAuroraNoise(vec3(x * 0.55, 90.0, t * 0.05))));
}
