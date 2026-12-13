/**
 * @file class1/deferred/idRainWetUpdateF.glsl
 * @brief <ID> Weather: one step of the memory of where the rain has wet the ground.
 *
 * Part of Five's custom Firestorm fork.
 */

/*[EXTRA_CODE_HERE]*/

out vec4 frag_color;

uniform sampler2D id_wet_map;   // the previous step
uniform vec4 id_wet_rect;       // xy corner (agent), z extent (m), w level
uniform vec4 id_wet_step;       // xy previous corner (agent), z dt (s) or -1 when fresh, w soak
uniform vec4 id_rain_look;
uniform vec4 id_wet_cover;      // x snow falling 0..1, y snow lying in the open 0..1, z flags

float idShelterHeight(vec2 agent_xy);
float idRainReachedHeight(vec2 agent_xy, float near_z);
bool idRainSnowing();
bool idRainPuddlesFrozen();
float idSnowPile(vec2 xy, float surface, float lee);

void main()
{
    float size = float(textureSize(id_wet_map, 0).x);
    float extent = id_wet_rect.z;
    vec2 xy = id_wet_rect.xy + gl_FragCoord.xy / size * extent;
    float dt = max(id_wet_step.z, 0.0);
    float wet_h = 1.0e9;
    float amount = 0.0;
    float topmost = -1.0e9;
    float snow_depth = 0.0;
    bool known = false;
    if (id_wet_step.z >= 0.0)
    {
        vec2 uv = (xy - id_wet_step.xy) / extent;
        if (all(greaterThanEqual(uv, vec2(0.0))) && all(lessThan(uv, vec2(1.0))))
        {
            vec4 s = texelFetch(id_wet_map, ivec2(uv * size), 0);
            wet_h = s.x;
            amount = s.y;
            snow_depth = s.z;
            topmost = s.w;
            known = true;
        }
    }
    float falling = id_rain_look.x;
    float heavy = idRainSnowing() ? 0.0 : id_rain_look.x;
    float top = idRainReachedHeight(xy, 0.0);
    float surface = idShelterHeight(xy);
    bool seen = top > -1.0e8 && surface > -1.0e8;
    bool snowing = id_wet_cover.x > 0.0;
    float share = seen ? 1.0 - smoothstep(0.05, 1.5, top - surface) : 1.0;
    bool piled = !known || (wet_h < -1.0e8 && top > -1.0e8) || (snowing && falling > 0.0);
    if (piled && seen && (snowing || id_wet_cover.y > 0.0 || snow_depth > 0.0))
    {
        share *= idSnowPile(xy, surface, top - surface);
    }
    int flags = int(id_wet_cover.z + 0.5);
    if (!known)
    {
        wet_h = top > -1.0e8 ? top : -1.0e9;
        amount = id_wet_step.w;
        snow_depth = id_wet_cover.y * share;
    }
    else if (wet_h < -1.0e8 && top > -1.0e8)
    {
        wet_h = top;
        snow_depth *= share;
    }
    else if (falling > 0.0 && top > -1.0e8)
    {
        if (top < wet_h)
        {
            wet_h = top;
        }
        else
        {
            wet_h += (top - wet_h) * (1.0 - exp(-dt / 30.0));
        }
    }
    if (heavy > 0.0)
    {
        amount += (1.0 - amount) * (1.0 - exp(-dt * (0.5 + heavy) / 8.0));
    }
    else if (!idRainPuddlesFrozen())
    {
        amount *= exp(-dt / 120.0);
    }
    if (snowing && falling > 0.0)
    {
        snow_depth += max(share - snow_depth, 0.0) * (1.0 - exp(-dt * falling / 600.0));
        snow_depth = max(snow_depth, id_wet_cover.y * share);
    }
    else if ((flags & 1) != 0)
    {
        snow_depth *= exp(-dt / 120.0);
    }
    else if ((flags & 16) == 0)
    {
        snow_depth *= exp(-dt / 900.0);
    }
    if (surface > -1.0e8)
    {
        topmost = surface;
    }
    frag_color = vec4(wet_h, amount, snow_depth, topmost);
}
