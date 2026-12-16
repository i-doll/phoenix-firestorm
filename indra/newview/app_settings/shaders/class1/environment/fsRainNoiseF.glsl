// Weather: the noise of the rain's puddles and the lying snow's patches (fs_ground_pattern), shared by the weather
// pass (fsSnowPassF.glsl, fsSnowCoverF.glsl), the puddle mask (fsPuddleMaskF.glsl) and the puddle ripples' simulation
// (fsWaterRippleSimF.glsl, FS_WATER_RIPPLE_PUDDLE). fs_rain_hash, fs_rain_noise and fs_ground_pattern are mirrored on
// the CPU by fsweather::rainHash / rainNoise / groundPattern (fsweathermath.cpp) for the footstep surface; keep them in
// step.

/*[EXTRA_CODE_HERE]*/

// The puddle noise and ring lattices repeat every 768 m (FS_RAIN_PERIOD in pipeline.cpp), a whole
// number of cells for each (6 m, 2 m, 0.5 m), so the CPU wraps the region offset there without a seam.
// Value noise in [0, 1], arithmetic hash only so it is stable across GPUs.
float fs_rain_hash(vec2 p)
{
    vec3 q = fract(vec3(p.xyx) * 0.1031);
    q += dot(q, q.yzx + 33.33);
    return fract((q.x + q.y) * q.z);
}

// p in cells; period: cells after which the lattice repeats
float fs_rain_noise(vec2 p, float period)
{
    vec2 i = floor(p);
    vec2 f = p - i;
    f = f * f * (3.0 - 2.0 * f);
    float a = fs_rain_hash(mod(i, period));
    float b = fs_rain_hash(mod(i + vec2(1.0, 0.0), period));
    float c = fs_rain_hash(mod(i + vec2(0.0, 1.0), period));
    float d = fs_rain_hash(mod(i + vec2(1.0, 1.0), period));
    return mix(mix(a, b, f.x), mix(c, d, f.x), f.y);
}

// The ground's patch field, shared by the puddles, the lying snow's thin patches, the puddle mask and the puddle
// trails: fs_ground_pattern(g), g the agent xy plus fs_rain_offset (metres). Mirrored by fsweather::groundPattern
// (fsweathermath.cpp, unit tested) for the footsteps; keep both in step.
// Value noise on a square grid made the patches' edges square where they were small (thin snow tapering off, a
// light shower's first puddles). This is gradient noise with a quintic fade, so its blobs are round, on two lattices
// turned against the world's axes and each other (by about 27 and 63 degrees), and bent by a light, coarse warp, so no
// axis or grid shows. Each lattice is turned by a whole number matrix and scaled so it still repeats every
// FS_RAIN_PERIOD (768 m): the big blobs about 5.4 m across (12 m / sqrt 5), the small about 2.1 m (4.8 m / sqrt 5), the
// warp's 10.7 m (24 m / sqrt 5) moving them up to about 1.4 m. About 0..1 with the old field's spread (its quantiles
// within 0.01), so the puddle threshold and the snow's patch threshold keep their meaning.

// The gradient at lattice node i (wrapped every period nodes), from a hashed angle; salt keeps the lattices apart
vec2 fs_ground_grad(vec2 i, float period, float salt)
{
    float a = 6.2831853 * fs_rain_hash(vec2(mod(i.x, period) + salt, mod(i.y, period)));
    return vec2(cos(a), sin(a));
}

// Gradient noise, about -0.7..0.7, quintic fade
float fs_ground_gnoise(vec2 p, float period, float salt)
{
    vec2 i = floor(p);
    vec2 f = p - i;
    vec2 u = f * f * f * (f * (f * 6.0 - 15.0) + 10.0);
    float a = dot(fs_ground_grad(i, period, salt), f);
    float b = dot(fs_ground_grad(i + vec2(1.0, 0.0), period, salt), f - vec2(1.0, 0.0));
    float c = dot(fs_ground_grad(i + vec2(0.0, 1.0), period, salt), f - vec2(0.0, 1.0));
    float d = dot(fs_ground_grad(i + vec2(1.0, 1.0), period, salt), f - vec2(1.0, 1.0));
    return mix(mix(a, b, u.x), mix(c, d, u.x), u.y);
}

// fs_ground_gnoise with its derivative: x the value, yz d(value)/dp, for shapes that bend a normal (the lying snow's
// pillows, fsSnowCoverF.glsl). The same lattice, gradients and fade as fs_ground_gnoise, so x matches it exactly.
vec3 fs_ground_gnoise_d(vec2 p, float period, float salt)
{
    vec2 i = floor(p);
    vec2 f = p - i;
    vec2 u = f * f * f * (f * (f * 6.0 - 15.0) + 10.0);
    vec2 du = 30.0 * f * f * (f * (f - 2.0) + 1.0);
    vec2 ga = fs_ground_grad(i, period, salt);
    vec2 gb = fs_ground_grad(i + vec2(1.0, 0.0), period, salt);
    vec2 gc = fs_ground_grad(i + vec2(0.0, 1.0), period, salt);
    vec2 gd = fs_ground_grad(i + vec2(1.0, 1.0), period, salt);
    float a = dot(ga, f);
    float b = dot(gb, f - vec2(1.0, 0.0));
    float c = dot(gc, f - vec2(0.0, 1.0));
    float d = dot(gd, f - vec2(1.0, 1.0));
    float k = a - b - c + d;
    float v = a + (b - a) * u.x + (c - a) * u.y + k * u.x * u.y;
    vec2 g = ga + (gb - ga) * u.x + (gc - ga) * u.y + (ga - gb - gc + gd) * u.x * u.y
           + du * vec2(b - a + k * u.y, c - a + k * u.x);
    return vec3(v, g);
}

float fs_ground_pattern(vec2 g)
{
    vec2 s = g / 24.0; // the warp's lattice, turned by (2, 1; -1, 2): 32 nodes per 768 m
    vec2 pw = vec2(2.0 * s.x + s.y, 2.0 * s.y - s.x);
    vec2 w = g + 2.0 * vec2(fs_ground_gnoise(pw, 32.0, 11.0), fs_ground_gnoise(pw, 32.0, 23.0));
    vec2 a = w / 12.0;  // big blobs, turned by (2, 1; -1, 2): 64 nodes per 768 m
    vec2 c = w / 4.8;   // small blobs, turned by (1, 2; -2, 1): 160 nodes per 768 m
    float n1 = fs_ground_gnoise(vec2(2.0 * a.x + a.y, 2.0 * a.y - a.x), 64.0, 0.0);
    float n2 = fs_ground_gnoise(vec2(c.x + 2.0 * c.y, c.y - 2.0 * c.x), 160.0, 37.0);
    return clamp(0.5 + 0.65 * n1 + 0.35 * n2, 0.0, 1.0);
}

// Natural edges. A puddle's or the snow's edge decided by a threshold on the surface's slope, or on a smooth noise
// alone, runs along triangle edges on faceted mesh and lies as long straight lines where the slope changes. These
// world-fixed fields bend it instead: smooth gradient noise, no per-pixel randomness, nothing temporal, so the edge
// stays still as the camera moves. Every lattice repeats every FS_RAIN_PERIOD (768 m) like fs_ground_pattern's.

// The puddles' fine rim, about -0.04..0.04 on the ground pattern's scale: one octave on a lattice turned by
// (2, -1; 1, 2), 800 nodes per 768 m (about 0.43 m apart), so a puddle's rim wanders in lobes a hand or two across.
// detail: 1 up close, 0 where a pixel spans the lobes (the caller's footprint fade), so it never aliases far off.
// Mirrored by fsweather::puddleEdge (fsweathermath.cpp, unit tested); keep both in step.
float fs_puddle_edge(vec2 g, float detail)
{
    if (detail <= 0.0)
    {
        return 0.0;
    }
    vec2 e = g / 0.96;
    return 0.06 * detail * fs_ground_gnoise(vec2(2.0 * e.x - e.y, e.x + 2.0 * e.y), 800.0, 53.0);
}

// How much a slope lowers the puddle field (fs_ground_pattern plus fs_puddle_edge): the water runs off, so on a gentle
// slope only the middles of the puddles stay and they shrink, and by about 25 degrees none stand, instead of all of them
// ending in a line where the ground tilts past a set angle. nz: the up component of the (smoothed) surface normal.
// Nothing below about 5 degrees (nz 0.996): a legacy prim's bump map tilts the smoothed normal by a few degrees, and
// without this its puddles shrank against the smooth terrain beside it, so they changed in a line along its outline.
// 10 degrees -0.066, 15 degrees -0.18, 20 degrees -0.34. Mirrored by fsweather::puddleSlopeBias.
float fs_puddle_slope_bias(float nz)
{
    return -6.0 * max(0.996 - clamp(nz, 0.0, 1.0), 0.0);
}

// The puddle's share of a pixel from the puddle field f (pattern, edge and slope bias) and the threshold th: a wide,
// soft rim from th - 0.04 to th + 0.08 (half at th + 0.02, where the puddle trails' wall and the footsteps put the
// edge), so a puddle starts as a thin dark film, turns to shallow glossy water and only then to a mirror, instead of
// a hard outline. edge: the rim's width, at least 0.12, wider where the pixel's footprint asks for it.
// Mirrored by fsweather::puddleAt (edge 0.12); keep both in step.
float fs_puddle_share(float f, float th, float edge)
{
    return smoothstep(th + 0.02 - 0.5 * edge, th + 0.02 + 0.5 * edge, f);
}

// A meandering offset for slope and facing thresholds, about -1..1: two octaves of gradient noise, about 2.1 m and
// 0.43 m apart (lattices turned by (1, 2; -2, 1) and (2, -1; 1, 2), 160 and 800 nodes per 768 m), sheared by the
// height so a wall or a steep bank gets its own pattern up it rather than vertical stripes. g: agent xy plus
// fs_rain_offset; z: agent z. fine: the small octave's weight, 0 where a pixel spans it.
float fs_weather_breakup(vec2 g, float z, float fine)
{
    vec2 q = g + vec2(0.7, -0.5) * z;
    vec2 a = q / 4.8;
    float n = fs_ground_gnoise(vec2(a.x + 2.0 * a.y, a.y - 2.0 * a.x), 160.0, 101.0);
    if (fine > 0.0)
    {
        vec2 c = q / 0.96;
        n = n * (1.0 - 0.35 * fine) + 0.35 * fine * fs_ground_gnoise(vec2(2.0 * c.x - c.y, c.x + 2.0 * c.y), 800.0, 131.0);
    }
    return clamp(n * 1.45, -1.0, 1.0);
}
