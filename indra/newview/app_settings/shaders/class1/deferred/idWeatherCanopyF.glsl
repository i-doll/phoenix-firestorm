/**
 * @file class1/deferred/idWeatherCanopyF.glsl
 * @brief <ID> Weather: the debris canopy and floor maps, the shelter map's faces seen straight down again (GL_MAX blending).
 *
 * Part of Five's custom Firestorm fork.
 */

/*[EXTRA_CODE_HERE]*/

out vec4 frag_color;

uniform sampler2D diffuseMap;
uniform vec4 id_shelter_view;       // w agent z of the square's centre
uniform vec2 id_shelter_alpha;      // x the face's alpha, y the least texel alpha × face alpha that counts (0: not tested)
uniform int id_shelter_keep_down;   // faces turned down count too
uniform int id_canopy_floor;        // 0 the canopy: (1, top z) where foliage; 1 the floor: top z where not foliage
uniform int id_canopy_foliage;      // 0 never foliage, 1 where its colour is leafy, 2 always (Linden trees and grass)
uniform vec3 id_canopy_tint;        // the face's colour

in vec3 vary_agent;
in vec3 vary_world_normal;
in vec2 vary_texcoord0;

const float ID_SHELTER_DEPTH_M = 60.0;  // IDWeatherRender::SHELTER_DEPTH_M

// AV jobs.rs classify_foliage's colour rule: neither black nor grey, red-brown through yellow and green to teal-green
bool leafy(vec3 c)
{
    float hi = max(c.r, max(c.g, c.b));
    float lo = min(c.r, min(c.g, c.b));
    float range = hi - lo;
    if (hi < 0.04 || range < 0.06 || range / hi < 0.15)
    {
        return false;
    }
    float hue;
    if (hi == c.r)
    {
        hue = 60.0 * mod((c.g - c.b) / range, 6.0);
    }
    else if (hi == c.g)
    {
        hue = 60.0 * ((c.b - c.r) / range + 2.0);
    }
    else
    {
        hue = 60.0 * ((c.r - c.g) / range + 4.0);
    }
    return hue <= 165.0 || hue >= 350.0;
}

void main()
{
    vec4 texel = texture(diffuseMap, vary_texcoord0);
    float alpha = texel.a * id_shelter_alpha.x;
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
    bool foliage = id_canopy_foliage == 2 || (id_canopy_foliage == 1 && leafy(texel.rgb * id_canopy_tint));
    if (foliage == (id_canopy_floor != 0))
    {
        discard;
    }
    frag_color = id_canopy_floor != 0 ? vec4(vary_agent.z, 0.0, 0.0, 1.0) : vec4(1.0, vary_agent.z, 0.0, 1.0);
}
