/**
 * @file class1/deferred/idShelterV.glsl
 * @brief <ID> Weather: the shelter map, the scene seen straight down over the square around the camera.
 *
 * Part of Five's custom Firestorm fork.
 */

/*[EXTRA_CODE_HERE]*/

in vec3 position;
in vec3 normal;
in vec2 texcoord0;

uniform mat4 id_shelter_model;  // the geometry's model matrix, to agent space
uniform vec4 id_shelter_view;   // xy agent-space corner of the square, z 2 / its size (m), w agent z of its centre

out vec3 vary_agent;
out vec3 vary_world_normal;
out vec2 vary_texcoord0;

void main()
{
    vec4 agent = id_shelter_model * vec4(position, 1.0);
    vary_agent = agent.xyz;
    vary_world_normal = transpose(inverse(mat3(id_shelter_model))) * normal;
    vary_texcoord0 = texcoord0;
    gl_Position = vec4((agent.xy - id_shelter_view.xy) * id_shelter_view.z - 1.0, 0.5, 1.0);
}
