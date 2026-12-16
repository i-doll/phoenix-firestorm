// Wet shoreline band: surfaces just above the water line are darker and glossier, as wet sand
// and rock are, with a top edge that rises and falls with slow swells and is ragged rather than
// a straight line. Linked into the sun light pass (softenLightF.glsl) when FSRenderWetShore is
// on. Uses the region's water height, so a surface at that height away from any water (rare,
// as land sits above it) gets wet too.

uniform vec4 fs_wet_shore_params;   // x strength (0 = off), y band height in metres, z unused, w swell height in metres
uniform mat4 fs_wet_shore_inv_view; // eye space to agent space
uniform vec4 fs_wet_shore_offset;   // xy agent region's global origin modulo 1000 m, zw swell phases (radians)

// The edge noise repeats every 1000 m (FS_WET_SHORE_PERIOD in pipeline_bindshaders.cpp): every
// octave's scale times that is a whole number of cells, so the CPU wraps the region offset there
// without a seam

// Value noise in [0, 1], arithmetic hash only so it is stable across GPUs
float fsWetShoreHash(vec2 p)
{
    vec3 q = fract(vec3(p.xyx) * 0.1031);
    q += dot(q, q.yzx + 33.33);
    return fract((q.x + q.y) * q.z);
}

// period: cells after which the lattice repeats
float fsWetShoreNoise(vec2 p, float period)
{
    vec2 i = floor(p);
    vec2 f = p - i;
    f = f * f * (3.0 - 2.0 * f);
    float a = fsWetShoreHash(mod(i, period));
    float b = fsWetShoreHash(mod(i + vec2(1.0, 0.0), period));
    float c = fsWetShoreHash(mod(i + vec2(0.0, 1.0), period));
    float d = fsWetShoreHash(mod(i + vec2(1.0, 1.0), period));
    return mix(mix(a, b, f.x), mix(c, d, f.x), f.y);
}

// How wet the surface at eye-space pos is, 0 to 1
float fsWetShore(vec3 pos, vec3 norm, vec4 water_plane)
{
    float strength = fs_wet_shore_params.x;
    float band = fs_wet_shore_params.y;
    if (strength <= 0.0 || band <= 0.0)
    {
        return 0.0;
    }

    float height = dot(pos, water_plane.xyz) + water_plane.w; // metres above the water
    // the highest the band's top reaches (its widest tongue, 1.56 of the band, on a full swell), and the damp tail
    // fading out above it to 1.5 times that
    float top_max = (band * 1.56 + fs_wet_shore_params.w) * 1.5;
    if (height > top_max || height < -1.0)
    {
        return 0.0; // above any swell, or deep enough that the water hides it anyway
    }

    vec2 xy = (fs_wet_shore_inv_view * vec4(pos, 1.0)).xy;

    // Swells: two slow travelling waves across the region, so the band breathes unevenly. Time
    // and the region's position are in the phases.
    float swell = 0.5 + 0.25 * sin(fs_wet_shore_offset.z + dot(xy, vec2(0.11, 0.07)))
                      + 0.25 * sin(fs_wet_shore_offset.w - dot(xy, vec2(0.05, 0.13)));

    // The band's width varies along the shore, all fixed in the world: wide tongues and narrow
    // stretches about 8 m apart (0.45 to 1.25 of the band), and a ragged top moving by a quarter
    // either way with metre and decimetre noise. On a smooth beach the height above the water
    // grows evenly away from it, so a band of one width would be a straight strip along the water
    // line, showing every triangle edge of the shore's mesh where it bends.
    vec2 g = xy + fs_wet_shore_offset.xy;
    float along = fsWetShoreNoise(g * 0.125, 125.0);         // FS_WET_SHORE_PERIOD * 0.125, exact
    float ragged = fsWetShoreNoise(g * 0.9, 900.0) * 0.7     // FS_WET_SHORE_PERIOD * 0.9, exact
                 + fsWetShoreNoise(g * 6.0, 6000.0) * 0.3;   // FS_WET_SHORE_PERIOD * 6.0
    float top = band * (0.45 + 0.8 * along) * (0.75 + 0.5 * ragged) + fs_wet_shore_params.w * swell;

    // Soaked near the water and drying gradually up the band, not at a line, then a faint damp
    // tail above it, so the band has no top edge to see
    float x = height / max(top, 1.0e-3);
    float wet = 1.0 - smoothstep(0.2, 1.0, x);
    wet = max(wet, 0.3 * (1.0 - smoothstep(0.8, 1.5, x)));

    // Overhangs facing down stay drier than ground and walls
    float up = dot(norm, water_plane.xyz);
    wet *= clamp(0.75 + 0.5 * up, 0.35, 1.0);

    return clamp(wet * strength, 0.0, 1.0);
}
