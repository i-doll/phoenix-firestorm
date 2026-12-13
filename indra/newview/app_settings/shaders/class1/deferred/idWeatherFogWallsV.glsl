/**
 * @file class1/deferred/idWeatherFogWallsV.glsl
 * @brief <ID> Weather fog: the walls its flow stops at, the scene drawn over the flow grid from above, along x or along y.
 *
 * Part of Five's custom Firestorm fork.
 */

/*[EXTRA_CODE_HERE]*/

in vec3 position;
in vec2 texcoord0;

uniform mat4 id_shelter_model;      // the geometry's model matrix, to agent space
uniform vec4 id_fog_walls_grid;     // xyz the grid's agent corner, w a cell's side (m)
uniform vec3 id_fog_walls_dims;     // the grid's cells along x, y and z
uniform int id_fog_walls_view;      // 0 from above, 1 along x, 2 along y

out vec3 vary_agent;
out vec2 vary_texcoord0;

void main()
{
    vec4 agent = id_shelter_model * vec4(position, 1.0);
    vary_agent = agent.xyz;
    vary_texcoord0 = texcoord0;
    vec3 c = (agent.xyz - id_fog_walls_grid.xyz) / (id_fog_walls_grid.w * id_fog_walls_dims);
    vec2 uv = (id_fog_walls_view == 0) ? c.xy : ((id_fog_walls_view == 1) ? c.yz : c.xz);
    gl_Position = vec4(uv * 2.0 - 1.0, 0.5, 1.0);
}
