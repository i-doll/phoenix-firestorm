/**
 * @file class1/deferred/idWeatherFogWallsF.glsl
 * @brief <ID> Weather fog: marks each flow grid cell a face passes through with this drawing's stamp (Aurora fs_fog_voxel).
 *
 * Part of Five's custom Firestorm fork.
 */

/*[EXTRA_CODE_HERE]*/

out vec4 frag_color;

uniform sampler2D diffuseMap;
uniform vec2 id_shelter_alpha;      // x the face's alpha, y the least texel alpha × face alpha that counts (0: not tested)
uniform vec4 id_fog_walls_grid;     // xyz the grid's agent corner, w a cell's side (m)
uniform vec3 id_fog_walls_dims;     // the grid's cells along x, y and z
uniform int id_fog_walls_stamp;     // this drawing's stamp

layout(binding = 0, r32ui) uniform writeonly uimage3D id_fog_walls_out;    // stamp * 2, plus 1 for an opaque face

in vec3 vary_agent;
in vec2 vary_texcoord0;

const float ID_FOG_WALL_MIN_ALPHA = 0.02;
const float ID_FOG_WALL_OPAQUE = 0.9;

void main()
{
    float alpha = texture(diffuseMap, vary_texcoord0).a * id_shelter_alpha.x;
    if (alpha < ID_FOG_WALL_MIN_ALPHA || (id_shelter_alpha.y > 0.0 && alpha < id_shelter_alpha.y))
    {
        discard;
    }
    vec3 c = (vary_agent - id_fog_walls_grid.xyz) / id_fog_walls_grid.w;
    if (any(lessThan(c, vec3(0.0))) || any(greaterThanEqual(c, id_fog_walls_dims)))
    {
        discard;
    }
    uint opaque = (alpha >= ID_FOG_WALL_OPAQUE) ? 1u : 0u;
    imageStore(id_fog_walls_out, ivec3(floor(c)), uvec4(uint(id_fog_walls_stamp) * 2u + opaque, 0u, 0u, 0u));
    frag_color = vec4(0.0);
}
