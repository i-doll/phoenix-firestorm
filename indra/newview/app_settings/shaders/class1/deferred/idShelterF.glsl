/**
 * @file class1/deferred/idShelterF.glsl
 * @brief <ID> Weather: the shelter map, keeping the topmost surface's agent z per texel (GL_MAX blending).
 *
 * Part of Five's custom Firestorm fork.
 */

/*[EXTRA_CODE_HERE]*/

out vec4 frag_color;

uniform sampler2D diffuseMap;
uniform vec4 id_shelter_view;   // w agent z of the square's centre
uniform vec2 id_shelter_alpha;      // x the face's alpha, y the least texel alpha × face alpha that counts (0: not tested)
uniform int id_shelter_keep_down;   // faces turned down count too

in vec3 vary_agent;
in vec3 vary_world_normal;
in vec2 vary_texcoord0;

const float ID_SHELTER_DEPTH_M = 60.0;  // IDWeatherRender::SHELTER_DEPTH_M

void main()
{
    float alpha = texture(diffuseMap, vary_texcoord0).a * id_shelter_alpha.x;
    if (abs(vary_agent.z - id_shelter_view.w) > ID_SHELTER_DEPTH_M)
    {
        discard;
    }
    if (id_shelter_keep_down == 0 && vary_world_normal.z < 0.0)
    {
        discard;
    }
    if (id_shelter_alpha.y > 0.0 && alpha < id_shelter_alpha.y)
    {
        discard;
    }
    frag_color = vec4(vary_agent.z, 0.0, 0.0, 1.0);
}
