/**
 * @file class1/deferred/idShelterDebugF.glsl
 * @brief <ID> Weather: debug view tinting what the shelter map counts as under cover.
 *
 * Part of Five's custom Firestorm fork.
 */

/*[EXTRA_CODE_HERE]*/

out vec4 frag_color;

in vec2 vary_fragcoord;

uniform sampler2D depthMap;
uniform mat4 id_inv_proj;       // clip -> eye, for the depth buffer's convention
uniform mat4 id_view_to_agent;

float idSheltered(vec3 agent_pos);

void main()
{
    float depth = texture(depthMap, vary_fragcoord).r;
#ifdef REVERSE_Z
    if (depth <= 0.0)
    {
        discard;
    }
    float ndc_z = depth;
#else
    if (depth >= 1.0)
    {
        discard;
    }
    float ndc_z = depth * 2.0 - 1.0;
#endif
    vec4 eye = id_inv_proj * vec4(vary_fragcoord * 2.0 - 1.0, ndc_z, 1.0);
    eye /= eye.w;
    vec3 agent = (id_view_to_agent * vec4(eye.xyz, 1.0)).xyz;
    float covered = idSheltered(agent);
    if (covered <= 0.0)
    {
        discard;
    }
    frag_color = vec4(0.0, 0.25, 1.0, 0.4 * covered);
}
