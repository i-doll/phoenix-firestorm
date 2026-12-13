/**
 * @file class1/deferred/idWeatherTumbleweedF.glsl
 * @brief <ID> Weather: a tumbleweed's twigs into the G-buffer as diffuseF.glsl writes a face, two-sided, or (ID_TW_MOTION)
 * its motion where the G-buffer kept it (fsMotionObjectsF.glsl's depth match).
 *
 * Part of Five's custom Firestorm fork.
 */

/*[EXTRA_CODE_HERE]*/

#ifdef ID_TW_MOTION

out vec4 frag_color;

uniform sampler2D depthMap;
uniform vec2 id_tw_size;                // the depth's size
uniform mat4 id_tw_inv_depth_proj;      // inverse of the projection the depth was written with

in vec4 v_cur;
in vec4 v_prev;
in float v_eye_depth;

void main()
{
    float depth = texelFetch(depthMap, ivec2(gl_FragCoord.xy), 0).r;
#ifdef REVERSE_Z
    bool sky = depth <= 0.0;
    float ndc_z = depth;
#else
    bool sky = depth >= 1.0;
    float ndc_z = depth * 2.0 - 1.0;
#endif
    if (sky)
    {
        discard;
    }
    vec2 ndc_xy = gl_FragCoord.xy / id_tw_size * 2.0 - 1.0;
    vec4 q = id_tw_inv_depth_proj * vec4(ndc_xy, ndc_z, 1.0);
    float stored = -q.z / q.w;
    if (abs(stored - v_eye_depth) > 0.01 + 0.002 * v_eye_depth)
    {
        discard;
    }
    vec2 motion = vec2(0.0);
    if (v_cur.w > 1e-6 && v_prev.w > 1e-6)
    {
        motion = (v_prev.xy / v_prev.w - v_cur.xy / v_cur.w) * 0.5;
    }
    frag_color = vec4(motion, 0.0, 0.0);
}

#else

out vec4 frag_data[4];

uniform vec3 id_tw_colour;

in vec3 vary_normal;
in vec3 vary_position;

vec4 encodeNormal(vec3 n, float env, float gbuffer_flag);

void main()
{
    vec3 n = normalize(vary_normal);
    if (dot(n, vary_position) > 0.0)
    {
        n = -n;
    }
    frag_data[0] = vec4(id_tw_colour, 0.0);
    frag_data[1] = vec4(0.0);
    frag_data[2] = encodeNormal(n, 0.0, GBUFFER_FLAG_HAS_ATMOS);

#if defined(HAS_EMISSIVE)
    frag_data[3] = vec4(0, 0, 0, 0);
#endif
}

#endif
