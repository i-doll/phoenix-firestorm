/**
 * @file class1/deferred/idAuroraSkyF.glsl
 * @brief <ID> Weather: the northern lights' map of the upper sky, each direction walked up through their light.
 *
 * Part of Five's custom Firestorm fork.
 */

/*[EXTRA_CODE_HERE]*/

out vec4 frag_color;

uniform sampler2D id_aurora_light;

uniform vec4 id_aurora_look;    // brightness, heading (rad), foot height, colours
uniform vec4 id_aurora_geom;    // dist, swing, span, storm
uniform vec4 id_aurora_step;    // time (s), parts, parity, 1 for all rows
uniform vec2 id_aurora_size;    // the target drawn

const float PI = 3.14159265;
const float R_NEAR = 0.008;
const float R_FAR = 45.0;
const float H_LOW = 0.82;
const float H_HIGH = 5.0;
const float GAIN = 2.1;

vec3 emission(float h, vec4 light)
{
    float x = h - light.a;
    float up = max(x, 0.0);
    float edge = smoothstep(-0.07, 0.05, x);
    float wide_edge = smoothstep(-0.16, 0.22, x);
    float ceiling = 1.0 - smoothstep(2.4, 3.9, x);
    float rays = light.r * edge * exp(-up / 0.32);
    float sheets = light.g * wide_edge * exp(-up / 0.7);
    float haze = light.b * wide_edge * exp(-up / 1.1);
    float turn = smoothstep(0.1, 1.2, x);
    int colours = int(id_aurora_look.w + 0.5);
    vec3 low_c = vec3(0.10, 1.0, 0.30);
    vec3 top_c = vec3(0.08, 0.62, 0.42);
    vec3 fringe_c = vec3(0.9, 0.2, 0.55);
    if (colours == 1)
    {
        top_c = vec3(0.50, 0.12, 1.0);
    }
    else if (colours == 2)
    {
        top_c = vec3(1.0, 0.05, 0.12);
    }
    else if (colours == 3)
    {
        low_c = vec3(0.11, 0.83, 0.66);
        top_c = vec3(0.30, 0.10, 0.95);
        fringe_c = vec3(0.08, 0.06, 0.78);
    }
    float fx = x / 0.06;
    float fringe = exp(-fx * fx) * id_aurora_geom.w * 0.16 * light.r;
    return ((rays + sheets + 0.012 * haze) * mix(low_c, top_c, turn) + fringe * fringe_c) * ceiling;
}

void main()
{
    ivec2 id = ivec2(gl_FragCoord.xy);
    if (id_aurora_step.w < 0.5 && (id.y & 1) != int(id_aurora_step.z + 0.5))
    {
        discard;
    }
    vec2 size = id_aurora_size;
    float row = (float(id.y) + 0.5) / size.y;
    float elev = 0.5 * PI * row * row;
    float col_u = (float(id.x) + 0.5) / size.x;
    float range = log(R_FAR / R_NEAR);
    float dl = range / float(textureSize(id_aurora_light, 0).y);
    int steps = int(ceil(log(H_HIGH / H_LOW) / dl));
    float foot = -log(tan(elev)) - log(R_NEAR);
    vec3 sum = vec3(0.0);
    for (int i = 0; i < steps; i++)
    {
        float l = log(H_LOW) + (float(i) + 0.5) * dl;
        float v = (foot + l) / range;
        if (v > 1.0)
        {
            break;
        }
        vec4 light = textureLod(id_aurora_light, vec2(col_u, max(v, 0.0)), 0.0);
        float h = exp(l);
        sum += emission(h, light) * h * dl;
    }
    float path = min(1.0 / max(sin(elev), 1e-3), 4.0);
    frag_color = vec4(sum * path * GAIN, 1.0);
}
