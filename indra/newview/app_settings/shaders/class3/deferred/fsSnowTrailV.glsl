// Weather: snow trails. The trail map's draw (fssnowtrails.cpp): one instance per print, a quad
// over its shape and the rim of snow it pushes aside, drawn into a square of fs_trail_draw.z metres
// around the camera. The prints come from a buffer, two texels each, the strength already worked
// out on the CPU (refill and the fade with distance), so nothing here depends on the snowfall:
//   texel 2i     xy: centre, metres from the map's corner; z: heading (radians from +x); w: half length
//   texel 2i+1   x: width ratio (half width / half length); y: underside (agent z); z: allowance; w: strength
// A light's melt (allowance fsweather::PRINT_ALLOW_MELT) is round: z of texel 2i is its depth share, x of texel 2i+1 how
// high above the snow it reaches (m), y the light's height (agent z)

/*[EXTRA_CODE_HERE]*/

in vec3 position; // quad corner, each of x and y -1 or 1

out vec2 vary_local;           // metres from the print's centre: x along its heading, y across
out vec2 vary_xy;              // agent space
out vec2 vary_world;           // world-fixed metres (fs_trail_world + the offset from the map's corner), for the rim's lumps
flat out vec4 vary_print;      // xy: the shape's half axes (m), z: underside, w: allowance
flat out float vary_strength;
flat out float vary_rim_width; // the rim's width (m) past the outline
flat out float vary_wall;      // the wall's width (m) across the outline
flat out vec2 vary_melt;       // a light's melt (FSWeatherSnowLightMelt): x its depth share, y how high above the snow it
                               // reaches (m); 0 for every other print

uniform samplerBuffer fs_trail_prints;
uniform vec4 fs_trail_draw;    // xy: the map's corner (agent space), z: its side (m), w: the heights' reference (agent z)
uniform vec2 fs_trail_world;   // the map's corner in global metres, modulo FS_TRAIL_NOISE_PERIOD (fsSnowTrailF.glsl)
uniform float fs_trail_texel;  // the level's texel (m): 0.02 near, coarser for the far level

const float FS_TRAIL_MARGIN = 0.03; // past the rim, so its soft edge is rasterised whole
const float FS_TRAIL_MIN_AXIS = 0.005;
const float FS_TRAIL_MELT_ALLOW = 0.4; // an allowance at or over this marks a light's melt (fsweather::PRINT_ALLOW_MELT 0.5)

// Twins of fsweather::printRimWidth and fsweather::printWallWidth
float fs_trail_rim_width(vec2 radii)
{
    return clamp(0.8 * min(radii.x, radii.y) + 0.03, 0.06, 0.16);
}
float fs_trail_wall_width(vec2 radii)
{
    return clamp(0.6 * min(radii.x, radii.y), 0.04, 0.07);
}

void main()
{
    vec4 a = texelFetch(fs_trail_prints, gl_InstanceID * 2);
    vec4 b = texelFetch(fs_trail_prints, gl_InstanceID * 2 + 1);
    vec2 radii = max(vec2(a.w, a.w * b.x), vec2(FS_TRAIL_MIN_AXIS));
    // on the far level's coarse texels the wall and the rim are widened to two and three texels at least, so a print
    // is a smooth dent and ridge there too, never a shape that falls between texels and flickers as the map moves
    float rim_width = max(fs_trail_rim_width(radii), 3.0 * fs_trail_texel);
    float wall = max(fs_trail_wall_width(radii), 2.0 * fs_trail_texel);
    vary_melt = vec2(0.0);
    if (b.z >= FS_TRAIL_MELT_ALLOW)
    {
        // a light's melt: a round quad of radius a.w with no rim or wall (its bowl fades to nothing inside it); the
        // heading carries its depth share and the width ratio its reach (fssnowtrails.cpp, FSSnowTrails::updateLightMelts)
        vary_melt = vec2(a.z, b.x);
        a.z = 0.0;
        radii = vec2(max(a.w, FS_TRAIL_MIN_AXIS));
        rim_width = 0.0;
        wall = 0.0;
    }
    // the rim's lumps shift it out by up to a fifth of its width (fsSnowTrailF.glsl), and the wall reaches half its width
    // past the outline
    vec2 local = position.xy * (radii + 1.2 * rim_width + 0.5 * wall + FS_TRAIL_MARGIN);
    vec2 along = vec2(cos(a.z), sin(a.z));
    vec2 across = vec2(-along.y, along.x);
    vec2 rel = a.xy + along * local.x + across * local.y;

    gl_Position = vec4(rel / fs_trail_draw.z * 2.0 - 1.0, 0.0, 1.0);
    vary_local = local;
    vary_xy = fs_trail_draw.xy + rel;
    vary_world = fs_trail_world + rel;
    vary_print = vec4(radii, b.y, b.z);
    vary_strength = b.w;
    vary_rim_width = rim_width;
    vary_wall = wall;
}
