// Weather: snow trails. One print in the trail map (fssnowtrails.cpp, fsSnowTrailV.glsl), blended with max, an
// RGBA16F texel per 2 cm:
//   r: how pressed: strength times the shape's wall profile, 1 inside, 0.5 on its outline, 0 past it, the wall 4 to 7 cm
//      wide (fsweather::printWallWidth), so the map holds a smooth slope two texels and more across, never a step from
//      one texel to the next (which a bilinear read turned into a staircase along every diagonal edge)
//   g: the rim of snow the print pushed aside: strength times a ridge just outside the outline, its peak a third of its
//      width out (fsweather::printRimWidth: 6 to 16 cm, from the shape's size), 0 inside and past it. Lumpy along the
//      track (smooth world-fixed noise moves it in and out and raises and lowers it), and higher in front of a foot's
//      toe, where the foot pushes off.
//   b: the height of the surface the print was made on (its sole, agent z) less fs_trail_draw.w, written over the whole
//      quad so a bilinear read at the print's edge never mixes in the clear value; the map is cleared to -60000 there
//      (no print). Readers apply a print only to surfaces at that level (fs_trail_level, fsDeepSnowUtilF.glsl): no
//      print from a walkway on the ground under it, none from the ground on a deck over it.
//   a: unused, 0
// The shapes are signed distances, smooth at any angle: a foot is a sole (a heel and the ball of the foot, two ovals
// joined by a smooth minimum, so a waist shows between them), turned to the walking direction; a body part an oval; a
// prim of a moving object (a runner, a wheel) a rounded capsule along its length.
// Ideas from i-doll's weather work (https://github.com/i-doll/phoenix-firestorm, feat/weather), done our own way.
// The print presses only where it reaches the topmost surface the roof map sees here: its underside no higher than
// the surface plus its allowance (a body floating higher leaves nothing) and no lower than 0.3 m under it (a roof
// above someone walking under it stays clean), at any of the four texels a bilinear read takes, so the edge of a
// floor or kerb keeps the prints beside it (twin: fsweather::printReaches). Where the roof map sees no surface,
// nothing is written.

out vec4 frag_color;

in vec2 vary_local;
in vec2 vary_xy;
in vec2 vary_world;
flat in vec4 vary_print;
flat in float vary_strength;
flat in float vary_rim_width;
flat in float vary_wall;
flat in vec2 vary_melt; // a light's melt: x its depth share, y its reach above the snow (m); 0 for other prints

// fsShelterF.glsl
uniform sampler2D fs_shelter_map;
float fs_shelter_texel_height(ivec2 t);
vec2 fs_shelter_uv(vec2 xy);

uniform float fs_trail_debug; // FSWeatherTrailDebug: 2 skips the surface test
uniform vec4 fs_trail_draw;   // w: the heights' reference (agent z)

const float FS_TRAIL_BELOW = 0.3;
// The rim's lumps: smooth value noise on 0.12 m and 0.48 m cells, repeating every FS_TRAIL_NOISE_PERIOD cells of 0.12 m
// (245.76 m), the period fs_trail_world wraps at (fssnowtrails.cpp), so nothing moves when it wraps
const float FS_TRAIL_NOISE_CELL = 0.12;
const float FS_TRAIL_NOISE_PERIOD = 2048.0;
const float FS_TRAIL_RIM_LUMP = 1.4; // the most the lumps and the toe-off raise the rim
// fsweather::PRINT_ALLOW_FOOT (0.1), PRINT_ALLOW_BODY (0.15), PRINT_ALLOW_OBJECT (0.3): the allowance tells the shapes apart
const float FS_TRAIL_FOOT_BELOW = 0.125;
const float FS_TRAIL_BODY_BELOW = 0.2;

// Twin of fsweather::printReaches (FS_SHELTER_NONE, -1e9: never)
bool fs_trail_reaches(float underside, float allowance, float top)
{
    return underside <= top + allowance && underside >= top - FS_TRAIL_BELOW;
}

// Twins of fsweather::printPressProfile and fsweather::printRimProfile
float fs_trail_press(float d, float wall)
{
    return 1.0 - smoothstep(-0.5 * wall, 0.5 * wall, d);
}
float fs_trail_rim(float d, float width)
{
    float peak = 0.35 * width;
    return smoothstep(-0.2 * width, peak, d) * (1.0 - smoothstep(peak, width, d));
}

// The distance to an oval's outline, negative inside (a close approximation for an ellipse, exact on its axes)
float fs_trail_oval(vec2 p, vec2 r)
{
    float k0 = length(p / r);
    float k1 = length(p / (r * r));
    return k1 > 1.0e-6 ? k0 * (k0 - 1.0) / k1 : -min(r.x, r.y);
}

// Twin of fsweather::printSmoothMin: the union of two distances with a rounded join k wide
float fs_trail_smin(float a, float b, float k)
{
    float h = clamp(0.5 + 0.5 * (b - a) / k, 0.0, 1.0);
    return mix(b, a, h) - k * h * (1.0 - h);
}

// Twin of fsweather::printSoleDistance: a sole of half length r.x and half width r.y, its toe toward +x: the heel (the
// back 45 %, a little narrower) and the ball and toes (the front 80 %), joined smoothly
float fs_trail_sole(vec2 p, vec2 r)
{
    float heel = fs_trail_oval(p - vec2(-0.55 * r.x, 0.0), vec2(0.45 * r.x, 0.8 * r.y));
    float ball = fs_trail_oval(p - vec2(0.2 * r.x, 0.0), vec2(0.8 * r.x, r.y));
    return fs_trail_smin(heel, ball, 0.35 * r.y);
}

// Twin of fsweather::printCapsuleDistance: a capsule along x, half length r.x, radius r.y (r.y <= r.x)
float fs_trail_capsule(vec2 p, vec2 r)
{
    return length(vec2(max(abs(p.x) - max(r.x - r.y, 0.0), 0.0), p.y)) - r.y;
}

float fs_trail_hash(vec2 p)
{
    vec3 q = fract(vec3(p.xyx) * 0.1031);
    q += dot(q, q.yzx + 33.33);
    return fract((q.x + q.y) * q.z);
}

// Smooth value noise 0..1 (quintic fade), p in cells, repeating every period cells
float fs_trail_noise(vec2 p, float period)
{
    vec2 i = floor(p);
    vec2 f = p - i;
    f = f * f * f * (f * (f * 6.0 - 15.0) + 10.0);
    float a = fs_trail_hash(mod(i, period));
    float b = fs_trail_hash(mod(i + vec2(1.0, 0.0), period));
    float c = fs_trail_hash(mod(i + vec2(0.0, 1.0), period));
    float d = fs_trail_hash(mod(i + vec2(1.0, 1.0), period));
    return mix(mix(a, b, f.x), mix(c, d, f.x), f.y);
}

// A light's melt (FSWeatherSnowLightMelt, FSSnowTrails::updateLightMelts): a shallow bowl in the topmost surface the
// roof map sees under the light, no rim. h, the light's height over that surface, sets it: the bowl spreads wider
// (FS_TRAIL_MELT_SPREAD + FS_TRAIL_MELT_SPREAD_PER_M x h, twins of the C++ constants) and grows shallower, down to
// nothing at the reach, with the square of (1 - h / reach). Where the surface is at or over the light (the lamp's own
// head right above it), or the roof map sees none, nothing is written; under a lamp's head there is no lying snow.
// The b channel takes the surface's own height, so the readers' level rule applies the bowl to that surface alone.
const float FS_TRAIL_MELT_ALLOW = 0.4;       // fsweather::PRINT_ALLOW_MELT (0.5) and over
const float FS_TRAIL_MELT_SPREAD = 0.3;      // m
const float FS_TRAIL_MELT_SPREAD_PER_M = 0.35;
const float FS_TRAIL_MELT_MIN_H = 0.02;      // m: a light this close to the surface or under it melts nothing

vec4 fs_trail_melt()
{
    vec2 roof_uv = fs_shelter_uv(vary_xy);
    if (any(lessThan(roof_uv, vec2(0.0))) || any(greaterThan(roof_uv, vec2(1.0))))
    {
        discard;
    }
    float top = fs_shelter_texel_height(ivec2(floor(roof_uv * vec2(textureSize(fs_shelter_map, 0)))));
    float h = vary_print.z - top; // huge where the roof map sees no surface (FS_SHELTER_NONE)
    if (!(h > FS_TRAIL_MELT_MIN_H && h < vary_melt.y))
    {
        discard;
    }
    float spread = FS_TRAIL_MELT_SPREAD + FS_TRAIL_MELT_SPREAD_PER_M * h;
    float q = clamp(1.0 - dot(vary_local, vary_local) / (spread * spread), 0.0, 1.0);
    float fade = 1.0 - h / vary_melt.y;
    float melt = vary_strength * vary_melt.x * fade * fade * q * q;
    if (!(melt > 0.0))
    {
        discard;
    }
    return vec4(melt, 0.0, top - fs_trail_draw.w, 0.0);
}

void main()
{
    if (vary_print.w >= FS_TRAIL_MELT_ALLOW)
    {
        frag_color = fs_trail_melt();
        return;
    }
    vec2 r = vary_print.xy;
    float allowance = vary_print.w;
    bool foot = allowance < FS_TRAIL_FOOT_BELOW;
    float d = foot ? fs_trail_sole(vary_local, r)
                   : (allowance < FS_TRAIL_BODY_BELOW ? fs_trail_oval(vary_local, r) : fs_trail_capsule(vary_local, r));
    float pressed = vary_strength * fs_trail_press(d, vary_wall);

    // the rim's lumps, world-fixed: the fine octave moves the ridge in and out by up to a fifth of its width, both
    // octaves raise and lower it; a foot pushes more snow up in front of its toe
    vec2 cells = vary_world / FS_TRAIL_NOISE_CELL;
    float n_fine = fs_trail_noise(cells, FS_TRAIL_NOISE_PERIOD);
    float n_coarse = fs_trail_noise(cells * 0.25 + 17.0, FS_TRAIL_NOISE_PERIOD * 0.25);
    float lump = 0.65 + 0.45 * n_coarse + 0.3 * n_fine;
    float toe = foot ? 1.0 + 0.35 * smoothstep(0.2, 0.9, vary_local.x / max(r.x, 1.0e-3)) : 1.0;
    float rim_d = d - 0.2 * vary_rim_width * (n_fine - 0.5) * 2.0;
    float rim = vary_strength * fs_trail_rim(rim_d, vary_rim_width) * clamp(lump * toe, 0.5, FS_TRAIL_RIM_LUMP);

    // past the near roof map (the far trail level, beyond about 40 m) there is no roof map to test against: the print
    // stays, and the readers' level rule (fs_trail_level) still keeps it to its own surface
    vec2 roof_uv = fs_shelter_uv(vary_xy);
    if (fs_trail_debug < 1.5 && all(greaterThanEqual(roof_uv, vec2(0.0))) && all(lessThanEqual(roof_uv, vec2(1.0))))
    {
        ivec2 b = ivec2(floor(roof_uv * vec2(textureSize(fs_shelter_map, 0)) - 0.5));
        float u = vary_print.z;
        if (!(fs_trail_reaches(u, allowance, fs_shelter_texel_height(b)) || fs_trail_reaches(u, allowance, fs_shelter_texel_height(b + ivec2(1, 0)))
              || fs_trail_reaches(u, allowance, fs_shelter_texel_height(b + ivec2(0, 1)))
              || fs_trail_reaches(u, allowance, fs_shelter_texel_height(b + ivec2(1, 1)))))
        {
            discard;
        }
    }
    frag_color = vec4(max(pressed, 0.0), max(rim, 0.0), vary_print.z - fs_trail_draw.w, 0.0);
}
