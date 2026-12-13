/**
 * @file class1/deferred/idSnowPrintF.glsl
 * @brief <ID> Weather: how deep a print presses the lying snow and the snow it pushes aside (Aurora env.wgsl fs_snow_print,
 * snow_trail_stamp, snow_print_push).
 *
 * Part of Five's custom Firestorm fork.
 */

/*[EXTRA_CODE_HERE]*/

out vec4 frag_color;

flat in vec4 vary_print_stamp;  // xy agent, z heading, w half length
flat in float vary_print_oval;
flat in float vary_print_sole;
flat in float vary_print_depth;
in vec2 vary_print_world;

float idSnowNoise(vec2 p);
vec3 idShelterTexel(vec2 agent_xy);
float idShelterHeightAt(ivec2 at);

const float ID_SNOW_PUSH_WIDE = 0.36;

float idSnowTrailStamp(vec2 xy, vec4 stamp, float oval)
{
    vec2 along = vec2(cos(stamp.z), sin(stamp.z));
    vec2 d = xy - stamp.xy;
    if (oval < 0.0)
    {
        float half_wide = max(stamp.w * -oval, 0.03);
        float straight = max(stamp.w - half_wide, 0.0);
        float on = clamp(dot(d, along), -straight, straight);
        return 1.0 - smoothstep(0.6, 1.05, length(d - along * on) / half_wide);
    }
    float a = dot(d, along) / max(stamp.w, 0.04);
    float b = dot(d, vec2(-along.y, along.x)) / max(stamp.w * (oval != 0.0 ? abs(oval) : 0.42), 0.03);
    float width = oval != 0.0 ? 1.0 : 1.0 + 0.18 * a;
    float r = sqrt(a * a + (b / width) * (b / width));
    return 1.0 - smoothstep(oval > 0.0 ? 0.35 : 0.6, 1.05, r);
}

float idSnowPrintPush(vec2 xy, vec4 stamp, float oval)
{
    vec2 along = vec2(cos(stamp.z), sin(stamp.z));
    vec2 d = xy - stamp.xy;
    float r = 0.0;
    float much = 0.7;
    float wide = ID_SNOW_PUSH_WIDE * 0.8;
    if (oval < 0.0)
    {
        float half_wide = max(stamp.w * -oval, 0.03);
        float straight = max(stamp.w - half_wide, 0.0);
        float on = clamp(dot(d, along), -straight, straight);
        r = length(d - along * on) - half_wide;
    }
    else
    {
        float half_len = max(stamp.w, 0.04);
        float half_wide = max(stamp.w * (oval != 0.0 ? oval : 0.42), 0.03);
        vec2 p = vec2(dot(d, along), dot(d, vec2(-along.y, along.x)));
        vec2 core = vec2(max(half_len - half_wide, 0.0), max(half_wide - half_len, 0.0));
        vec2 out_by = p - clamp(p, -core, core);
        r = length(out_by) - min(half_len, half_wide);
        if (oval == 0.0)
        {
            float ahead = smoothstep(0.1, 0.9, out_by.x / max(length(out_by), 1e-4));
            much = 0.6 + 0.4 * ahead;
            wide = ID_SNOW_PUSH_WIDE * (0.75 + 0.25 * ahead);
        }
    }
    if (r <= -0.03 || r >= ID_SNOW_PUSH_WIDE * 1.1)
    {
        return 0.0;
    }
    float reach = wide * (0.65 + 0.35 * idSnowNoise(xy * 7.0) + 0.2 * (idSnowNoise(xy * 19.0) - 0.5));
    return much * smoothstep(-0.03, 0.03, r) * (1.0 - smoothstep(0.05, max(reach, 0.1), r));
}

void main()
{
    vec2 xy = vary_print_world;
    float d = idSnowTrailStamp(xy, vary_print_stamp, vary_print_oval) * vary_print_depth;
    float pushed = idSnowPrintPush(xy, vary_print_stamp, vary_print_oval) * vary_print_depth;
    if (d == 0.0 && pushed == 0.0)
    {
        frag_color = vec4(0.0, 0.0, 0.0, 1.0);
        return;
    }
    vec3 st = idShelterTexel(xy);
    if (st.z > 0.5)
    {
        float top = idShelterHeightAt(ivec2(floor(st.xy)));
        if (top > -1.0e8 && top - vary_print_sole > 0.5)
        {
            d = 0.0;
            pushed = 0.0;
        }
    }
    frag_color = vec4(d, pushed, 0.0, 1.0);
}
