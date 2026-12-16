// Weather: lying snow. One frame of the snow memory (fssnowmemory.cpp), one fragment per cell: a
// square around the camera, the roof map's own, that remembers how deep the snow lies on each
// place. r: depth (0..1). g: the surface height (agent z) that depth lies on, FS_SNOW_NONE for
// none yet. b, a: unused.
//
// The square follows the roof map in whole cells, its corner on a grid in global coordinates, so
// a cell reads last frame's value where it was (fs_snow_shift); one that comes in from outside, or
// after a clear, starts at the plain general level, what soften shows beyond the square, so a
// re-centre (a camera move) never uncovers a lee at once. The lee thins the cover over time instead. The pass runs only with the roof map
// drawn: without it the memory is not drawn at all, so it holds.
//
// The rules are the GLSL twins of fsweather::snowRate, snowMelt, snowShare, snowSurfaceChanged and
// snowCellStep (indra/newview/fsweathermath.cpp), which are unit tested. Keep both in step:
//   rate          1 - exp(-dt * min(amount, 1) / 200), a NaN or non-positive amount counts as 0
//                 (at full snow the cover reaches the 0.6 "full" depth in about 3 minutes)
//   melt          depth * exp(-dt / tau), tau 120 s in rain, 900 s dry
//   step          dt NaN or <= 0: unchanged; dt capped at 1 s; snowing: up toward the share at the
//                 rate, down toward it (the wind scouring a lee) at a quarter of the rate
//   share         1 - smoothstep over the lee (reached height - surface) from 0.05 to 1.0 m
//   new cell      the general level
//   surface moved more than 0.3 m: a new cell (the general level), the new height stored
// One rule has no C++ twin: a cell whose march (xy - wind * 12 m) leaves the roof map can't see the
// whole lee, the samples past the edge read as nothing. Such a cell is marked and taken as a new cell
// (the general level, as beyond the square) every frame until the full march lies inside the map, so
// it thins from there only once its share is known. The mark follows from this frame's square and
// wind alone, so it is recomputed, not stored.

out vec4 frag_color;

uniform sampler2D fs_snow_prev; // last frame's memory
uniform vec4 fs_snow_corner;    // xy: this frame's corner (agent space), z: cell size (m), w: 1 when fs_snow_prev holds a state
uniform vec2 fs_snow_shift;     // whole cells the corner moved since fs_snow_prev was written
uniform vec4 fs_snow_step;      // x: dt (s), y: amount, z: 1 snowing, w: the melt rate (level a second, fsweather::snowMeltRate)
uniform vec4 fs_snow_wind;      // xy: where the wind blows to (unit, or 0 when calm), z: the snow's slope, w: the general level
uniform float fs_snow_cap;      // the most the cover builds to, 0..1: 1 for snow and sand, less for sleet and hail (FSWeather::lyingCap)

// fsShelterF.glsl
const float FS_SNOW_NONE = -1.0e9; // == FS_SHELTER_NONE (fsShelterF.glsl)
float fs_surface_height(vec2 xy);
float fs_reached_height(vec2 xy, vec2 wind_dir, float slope, float reach);
vec2 fs_shelter_uv(vec2 xy);
// The lee map (FSShelterMap::bindLee): fs_lee_height baked per roof map texel for the snow's wind, which equals
// fs_reached_height where the cell has a surface. Without it (fs_has_lee 0) the cell marches the map itself.
uniform sampler2D fs_shelter_lee;
uniform int fs_has_lee;

float fs_snow_rate(float dt, float amount)
{
    if (!(amount > 0.0))
    {
        amount = 0.0; // NaN too
    }
    return 1.0 - exp(-dt * min(amount, 1.0) / 200.0);
}

float fs_snow_melt(float v, float dt, float rate)
{
    return max(v - max(rate, 0.0) * dt, 0.0);
}

float fs_snow_share(float lee)
{
    if (!(lee > 0.05))
    {
        return 1.0;
    }
    float t = min((lee - 0.05) / 0.95, 1.0);
    return 1.0 - t * t * (3.0 - 2.0 * t);
}

bool fs_snow_surface_changed(float stored, float now)
{
    return abs(now - stored) > 0.3;
}

float fs_snow_cell_step(float depth, float share, float dt, float amount, bool snowing, float melt_rate)
{
    if (!(dt > 0.0))
    {
        return depth;
    }
    dt = min(dt, 1.0);
    if (snowing)
    {
        share *= clamp(fs_snow_cap, 0.0, 1.0); // fsweather::snowCellStep's cap
        float rate = fs_snow_rate(dt, amount);
        return depth + (share > depth ? (share - depth) * rate : (share - depth) * 0.25 * rate);
    }
    return fs_snow_melt(depth, dt, melt_rate);
}

void main()
{
    ivec2 cell = ivec2(gl_FragCoord.xy);
    // A quarter cell in, not the centre: the roof map's texels are half a cell on a grid in agent space,
    // and in every fifth region (256 m is 819.2 cells) the centres would sit on their edges, where a
    // re-centre could flip a cell at an object's edge to the other surface and restart it bare.
    vec2 xy = fs_snow_corner.xy + (vec2(cell) + 0.25) * fs_snow_corner.z;

    float surface = fs_surface_height(xy);
    if (surface < FS_SNOW_NONE * 0.5)
    {
        frag_color = vec4(0.0, FS_SNOW_NONE, 0.0, 0.0); // nothing lies here; a surface that comes starts as a new cell
        return;
    }

    bool snowing = fs_snow_step.z > 0.5;
    float melt_rate = fs_snow_step.w;
    // the march is a straight segment from xy, inside the square: it stays inside when its far end does.
    // Calm (slope < 1e-4) has no march (fs_reached_height).
    vec2 far_uv = fs_shelter_uv(xy - fs_snow_wind.xy * 12.0);
    bool marked = fs_snow_wind.z >= 1.0e-4 && (any(lessThan(far_uv, vec2(0.0))) || any(greaterThanEqual(far_uv, vec2(1.0))));
    if (marked)
    {
        frag_color = vec4(fs_snow_wind.w, surface, 0.0, 0.0); // a new cell again: fsweather::snowNewCell
        return;
    }

    ivec2 at = cell + ivec2(fs_snow_shift);
    bool inside = all(greaterThanEqual(at, ivec2(0))) && all(lessThan(at, textureSize(fs_snow_prev, 0)));
    vec4 prev = (fs_snow_corner.w > 0.5 && inside) ? texelFetch(fs_snow_prev, at, 0) : vec4(0.0, FS_SNOW_NONE, 0.0, 0.0);
    bool is_new = prev.g < FS_SNOW_NONE * 0.5;
    if (is_new || fs_snow_surface_changed(prev.g, surface))
    {
        // new, or a car parked or left (or a canopy's level of detail swapped): the general level, fsweather::snowNewCell
        frag_color = vec4(fs_snow_wind.w, surface, 0.0, 0.0);
        return;
    }

    float share = 1.0; // only snowing needs it: the melt doesn't, so the march is skipped
    if (snowing)
    {
        float reached;
        if (fs_has_lee != 0)
        {
            ivec2 lee_size = textureSize(fs_shelter_lee, 0);
            ivec2 t = clamp(ivec2(floor(fs_shelter_uv(xy) * vec2(lee_size))), ivec2(0), lee_size - 1);
            reached = max(texelFetch(fs_shelter_lee, t, 0).r, surface); // never below the cell's own surface
        }
        else
        {
            reached = fs_reached_height(xy, fs_snow_wind.xy, fs_snow_wind.z, 12.0);
        }
        share = fs_snow_share(reached - surface);
    }
    float depth = fs_snow_cell_step(prev.r, share, fs_snow_step.x, fs_snow_step.y, snowing, melt_rate);
    frag_color = vec4(depth, surface, 0.0, 0.0);
}
