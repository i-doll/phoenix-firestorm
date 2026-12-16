// Weather: lens effects (FSWeatherLensDrops, fsprecipitation.cpp). One full screen pass after the finishing effects,
// on the display encoded image, at window size (after any upscale). What the weather leaves on the camera lens:
//  - drops (rain, drizzle, sleet): each a small lens showing the image around it upside down and shrunk, as a real
//    drop on glass does, with a soft dark rim and a soft highlight near its top. Up to 32 from a list kept on the
//    CPU (fsweather::LensDrops). Every outline is uneven, fixed per drop: a few low harmonics of the radius with the
//    drop's own phases and sizes, and a slight squash at the drop's own angle. Sliding drops draw out into a teardrop
//    and leave a short thin wet trail above them; merged drops are lumpier. Refraction, rim and highlight follow the
//    uneven outline.
//  - the film (fsweather::LensFilm): a soft wet sheen with a few downward streaks in rain, frost in snow, a dusty film
//    with specks in a sandstorm. The frost grows in from the edges, furthest in the corners, along an uneven front;
//    fern-like crystals (a stem with side branches at 60 degrees, one per cell, pointing inward) reach ahead of it, and
//    small flat facets near the front bend the view a little. It scatters rather than paints: the scene behind is
//    blurred and a cool white is added by the scene's own brightness, so at night it is dim, not a white frame. Thin
//    frost is mostly a haze, thick frost near the edge more opaque. As the frost level (fs_lens_film.y) falls the front
//    moves back out, so it melts from the inside first, without a pop.
// Every pattern is fixed per drop or fixed on the screen, and everything is smooth: no noise, dither or jitter that
// would change from frame to frame.

/*[EXTRA_CODE_HERE]*/

out vec4 frag_color;

uniform sampler2D diffuseRect;
uniform vec2 screen_res;
uniform vec4 fs_lens_drops[32];   // xy: the centre (0..1, y up), z: the radius in screen heights, w: how wet 0..1
uniform vec4 fs_lens_shape[32];   // x: teardrop stretch 0..1, y: trail length (screen heights), z: seed 0..1, w: lump
uniform int fs_lens_drop_count;
uniform vec4 fs_lens_film;        // x: wet sheen, y: frost, z: dust, each 0..1
// The weather's tint (FSWeatherTint), in display colour: rgb the colour, a how much. The water on the lens is the
// rain that fell, so the drops, their trails and the streaks take it fully, the sheen and the frost a little.
uniform vec4 fs_lens_tint;

// what the light through tinted water becomes: times the tint by share k of its amount
vec3 lens_tinted(vec3 c, float k)
{
    return c * mix(vec3(1.0), fs_lens_tint.rgb, fs_lens_tint.a * k);
}

in vec2 vary_fragcoord;

const float TAU = 6.2831853;

// A fixed hash of a cell on the screen, 0..1 (integer only, the same on every GPU and every frame)
float lens_hash(ivec2 c, int salt)
{
    uvec2 v = uvec2(c + ivec2(4096)) * uvec2(1664525u, 1013904223u) + uvec2(uint(salt) * 2654435761u);
    v.x += v.y * 1664525u;
    v.y += v.x * 1664525u;
    v = v ^ (v >> 16u);
    v.x += v.y * 1664525u;
    v.y += v.x * 1664525u;
    v = v ^ (v >> 16u);
    return float((v.x ^ v.y) & 0xffffffu) / 16777215.0;
}

// Smooth value noise, fixed on the screen (p in cells)
float lens_noise(vec2 p, int salt)
{
    vec2 i = floor(p);
    vec2 f = p - i;
    f = f * f * (3.0 - 2.0 * f);
    ivec2 c = ivec2(i);
    float a = lens_hash(c, salt);
    float b = lens_hash(c + ivec2(1, 0), salt);
    float d = lens_hash(c + ivec2(0, 1), salt);
    float e = lens_hash(c + ivec2(1, 1), salt);
    return mix(mix(a, b, f.x), mix(d, e, f.x), f.y);
}

// The frost's crystals around p (screen heights; aspect correct, so they are not stretched), fixed on the lens: one
// fern per cell of a 14 per screen height grid, rooted at a point in the cell and growing toward the screen's centre
// (centre) at its own slight angle: a tapering stem with side branches at 60 degrees, shorter toward its tip. The
// lines are antialiased over pxh (a pixel in screen heights). Returns how much line covers p, 0..1. facet_n: the
// tilt of the flat facet p is on (the nearest root's cell), facet_glint whether it catches the light, 0..1.
float frost_ferns(vec2 p, vec2 centre, float pxh, out vec2 facet_n, out float facet_glint)
{
    const float CELL = 14.0;
    ivec2 c0 = ivec2(floor(p * CELL));
    float best = 0.0;
    float nearest = 1.0e9;
    facet_n = vec2(0.0);
    facet_glint = 0.0;
    for (int j = -1; j <= 1; ++j)
    {
        for (int i = -1; i <= 1; ++i)
        {
            ivec2 c = c0 + ivec2(i, j);
            float h1 = lens_hash(c, 41);
            float h2 = lens_hash(c, 42);
            vec2 root = (vec2(c) + vec2(0.15) + 0.7 * vec2(h1, h2)) / CELL;
            vec2 local = p - root;
            float dd = dot(local, local);
            if (dd < nearest)
            {
                nearest = dd;
                facet_n = vec2(fract(h1 * 7.31 + h2 * 3.17), fract(h1 * 2.71 + h2 * 9.43)) - 0.5;
                facet_glint = fract(h1 * 5.13 + h2 * 11.7);
            }
            vec2 in_dir = centre - root;
            float il = length(in_dir);
            in_dir = il > 1.0e-4 ? in_dir / il : vec2(0.0, 1.0);
            vec2 dir = normalize(in_dir + vec2(-in_dir.y, in_dir.x) * (1.6 * fract(h1 * 3.97 + h2 * 1.31) - 0.8));
            float len = (0.9 + 0.6 * fract(h1 * 13.1 + h2 * 5.7)) / CELL;
            float a = dot(local, dir);                  // along the stem from its root
            float b = dot(local, vec2(-dir.y, dir.x));  // across it
            if (a < -0.2 / CELL || a > len + 0.2 / CELL || abs(b) > 0.6 * len)
            {
                continue; // nowhere near this fern
            }
            float taper = 1.0 - 0.6 * clamp(a / len, 0.0, 1.0);
            float ws = (0.0011 + 0.0008 * fract(h1 * 17.3 + h2 * 2.9)) * taper; // half width, screen heights
            float sd = a < 0.0 ? length(vec2(a, b)) : (a > len ? length(vec2(a - len, b)) : abs(b));
            float m = 1.0 - smoothstep(ws - pxh, ws + pxh, sd);
            // the side branch through p, if any: from a point a0 on the stem, at 60 degrees toward the tip
            float v = abs(b);
            float spacing = len * (0.16 + 0.08 * fract(h1 * 23.1 + h2 * 7.7));
            float k = clamp(floor((a - 0.577 * v) / spacing + 0.5), 1.0, max(floor(len / spacing), 1.0));
            float a0 = k * spacing;
            float u = a - a0;
            float t = u * 0.5 + v * 0.866;              // along the branch
            float branch_len = 0.42 * max(len - a0, 0.0);
            if (t > 0.0 && t < branch_len)
            {
                float bw = 0.7 * ws * (1.0 - 0.7 * t / branch_len);
                m = max(m, 1.0 - smoothstep(bw - pxh, bw + pxh, abs(u * 0.866 - v * 0.5)));
            }
            best = max(best, m);
        }
    }
    return best;
}

// A drop's own constants from its seed, 0..1 each (fixed while the drop lives)
float drop_rand(float seed, float k)
{
    return fract(sin(seed * 91.345 + k * 47.853) * 43758.5453);
}

// Where p (screen heights, relative to the drop's centre, in radii) sits in a drop's uneven outline: the return is
// the distance as a share of the outline's radius in that direction (1 on the edge), and qn the point pulled onto a
// round drop of radius 1, which the refraction and highlight use.
float drop_shape(vec2 q, vec4 shape, out vec2 qn)
{
    float seed = shape.z;
    float lump = shape.w;
    float stretch = shape.x;

    // the squash, at the drop's own angle
    float ang = drop_rand(seed, 1.0) * TAU;
    float squash = 1.0 + 0.18 * drop_rand(seed, 2.0) * lump;
    vec2 cs = vec2(cos(ang), sin(ang));
    vec2 r = vec2(dot(q, cs), dot(q, vec2(-cs.y, cs.x)));
    r.x *= squash;
    q = r.x * cs + r.y * vec2(-cs.y, cs.x);

    // a sliding drop: drawn out upward into a teardrop, narrowing toward its tail
    if (q.y > 0.0 && stretch > 0.0)
    {
        q.y /= 1.0 + 1.3 * stretch;
        q.x *= 1.0 + 0.9 * stretch * clamp(q.y, 0.0, 1.0);
    }
    else
    {
        q.y *= 1.0 - 0.12 * stretch; // the front flattens a little
    }

    // the outline's wobble: low harmonics with the drop's own phases and sizes
    float a = atan(q.y, q.x);
    float wob = (0.04 + 0.05 * drop_rand(seed, 3.0)) * cos(2.0 * a + TAU * drop_rand(seed, 4.0))
              + (0.03 + 0.04 * drop_rand(seed, 5.0)) * cos(3.0 * a + TAU * drop_rand(seed, 6.0))
              + (0.01 + 0.02 * drop_rand(seed, 7.0)) * cos(5.0 * a + TAU * drop_rand(seed, 8.0));
    float edge = 1.0 + lump * wob;
    qn = q / edge;
    return length(q) / edge;
}

float lens_luma(vec3 c)
{
    return dot(c, vec3(0.299, 0.587, 0.114));
}

void main()
{
    vec2 uv = vary_fragcoord;
    vec4 base = textureLod(diffuseRect, uv, 0.0);
    vec3 col = base.rgb;
    float aspect = screen_res.x / max(screen_res.y, 1.0);
    vec2 p = vec2(uv.x * aspect, uv.y); // screen heights, so round things stay round
    vec2 px = 1.0 / max(screen_res, vec2(1.0));

    float wet = fs_lens_film.x;
    float frost = fs_lens_film.y;
    float dust = fs_lens_film.z;

    // ---- the film over the whole lens ----
    if (wet > 0.0 || frost > 0.0 || dust > 0.0)
    {
        // frost: in from the edges, furthest in the corners, along an uneven front fixed on the lens
        float frost_mask = 0.0;  // how much frost covers this pixel, 0..1
        float frost_thick = 0.0; // how thick it is: 0 a thin haze at the front, 1 matte toward the edge
        float fern = 0.0;
        vec2 facet_n = vec2(0.0);
        float facet_w = 0.0;     // the facets show near the front
        float glint = 0.0;
        if (frost > 0.0)
        {
            // distance in from the nearest edges (screen heights); the corners' two edges blend (a smooth minimum), so
            // the frost reaches further in there
            float ex = min(uv.x, 1.0 - uv.x) * aspect;
            float ey = min(uv.y, 1.0 - uv.y);
            const float CORNER = 0.12;
            float hk = clamp(0.5 + 0.5 * (ey - ex) / CORNER, 0.0, 1.0);
            float edge = mix(ey, ex, hk) - CORNER * hk * (1.0 - hk);
            // the front's organic wander: two octaves of smooth noise warp how far in this point counts as
            float wander = lens_noise(p * 3.0, 11) - 0.5 + 0.5 * (lens_noise(p * 9.0, 12) - 0.5);
            // (at least 0.0025 in: with the level at 0 nothing is left, so the last of it never pops off)
            float g = max(edge, 0.0) * (1.0 + 0.9 * wander) + 0.03 * wander + 0.025;
            float front = 0.3 * frost;
            float reach = front - g; // positive inside the frost
            if (reach > -0.06)
            {
                frost_thick = smoothstep(0.04, 0.22, reach);
                // the crystals, near the front only: deep in, the thick frost is a matte mass
                if (reach < 0.25)
                {
                    float glint_raw;
                    fern = frost_ferns(p, vec2(0.5 * aspect, 0.5), 1.0 / max(screen_res.y, 1.0), facet_n, glint_raw);
                    // the branches reach a little ahead of the front, faded in with the frost so nothing pops
                    fern *= smoothstep(-0.06, 0.0, reach) * (1.0 - frost_thick * 0.6) * smoothstep(0.0, 0.1, frost);
                    facet_w = smoothstep(-0.01, 0.03, reach) * (1.0 - smoothstep(0.06, 0.16, reach));
                    glint = smoothstep(0.86, 0.95, glint_raw) * facet_w;
                }
                float mass = smoothstep(0.0, 0.06, reach); // the frost behind the front
                frost_mask = max(mass, fern);
            }
        }

        // one soft blur shared by the effects: wider in thick frost, a little in the sheen and the dust
        float blur_px = max(max(3.0 * wet, (4.0 + 8.0 * frost_thick) * frost_mask), 2.0 * dust);
        vec3 soft = col;
        if (blur_px > 0.25)
        {
            vec2 o = px * blur_px;
            soft = col * 0.2
                 + 0.1 * (textureLod(diffuseRect, uv + vec2(o.x, 0.0), 0.0).rgb + textureLod(diffuseRect, uv - vec2(o.x, 0.0), 0.0).rgb
                        + textureLod(diffuseRect, uv + vec2(0.0, o.y), 0.0).rgb + textureLod(diffuseRect, uv - vec2(0.0, o.y), 0.0).rgb)
                 + 0.1 * (textureLod(diffuseRect, uv + o * 0.7, 0.0).rgb + textureLod(diffuseRect, uv - o * 0.7, 0.0).rgb
                        + textureLod(diffuseRect, uv + vec2(o.x, -o.y) * 0.7, 0.0).rgb + textureLod(diffuseRect, uv + vec2(-o.x, o.y) * 0.7, 0.0).rgb);
        }

        // the wet sheen: softer and a little flatter, as through a wet window
        if (wet > 0.0)
        {
            col = mix(col, lens_tinted(soft, 0.35), 0.6 * wet);
            float l = lens_luma(soft);
            col = mix(col, vec3(l) * 0.35 + col * 0.65, 0.15 * wet);   // a little colour lost
            col = col * (1.0 - 0.1 * wet) + vec3(0.05 + 0.1 * l) * wet; // a little contrast lost

            // a few downward streaks, fixed on the screen; more show as the lens gets wetter
            const float COLUMNS = 26.0;
            float cx = p.x * COLUMNS;
            ivec2 cell = ivec2(int(floor(cx)), 0);
            float h0 = lens_hash(cell, 21);
            float show = smoothstep(h0 * 0.9, h0 * 0.9 + 0.15, wet) * step(0.7, lens_hash(cell, 22));
            if (show > 0.0)
            {
                float top = 0.55 + 0.45 * lens_hash(cell, 23);
                float len = 0.25 + 0.45 * lens_hash(cell, 24);
                float centre = floor(cx) + 0.2 + 0.6 * lens_hash(cell, 25)
                             + 0.12 * sin(p.y * 7.0 + TAU * lens_hash(cell, 26)); // a gentle fixed meander
                float width = 0.06 + 0.06 * lens_hash(cell, 27); // in columns
                float d = (cx - centre) / width;
                float along = (top - p.y) / len; // 0 at its top, 1 at its end
                float m = (1.0 - smoothstep(0.6, 1.0, abs(d)))
                        * smoothstep(0.0, 0.08, along) * (1.0 - smoothstep(0.6, 1.0, along)) * show;
                if (m > 0.0)
                {
                    // a thin lens of water: bends the image sideways across it, with a faint bright edge
                    vec2 bent = uv + vec2(d * width / COLUMNS / aspect * -1.5, 0.0);
                    vec3 through = textureLod(diffuseRect, clamp(bent, vec2(0.0), vec2(1.0)), 0.0).rgb;
                    col = mix(col, lens_tinted(through * 1.04 + vec3(0.025), 1.0), 0.75 * m);
                }
            }
        }

        // the dust: a warm dull film and fixed specks that build with it
        if (dust > 0.0)
        {
            col = mix(col, soft, 0.3 * dust);
            col = mix(col, col * vec3(0.93, 0.86, 0.74) + vec3(0.07, 0.055, 0.035), 0.45 * dust);
            const float SPECK_CELLS = 70.0;
            vec2 sp = p * SPECK_CELLS;
            ivec2 sc = ivec2(floor(sp));
            float order = lens_hash(sc, 31); // which specks come first as the dust builds
            if (order < 0.35 * dust)
            {
                vec2 at = vec2(sc) + vec2(0.25) + 0.5 * vec2(lens_hash(sc, 32), lens_hash(sc, 33));
                float rad = 0.08 + 0.17 * lens_hash(sc, 34); // in cells
                float d = length(sp - at) / rad;
                float speck = (1.0 - smoothstep(0.5, 1.0, d)) * smoothstep(0.0, 0.05, 0.35 * dust - order);
                col = mix(col, col * vec3(0.55, 0.47, 0.38), 0.55 * speck);
            }
        }

        // the frost scatters the light through it: the scene blurred, bent a little by the facets, and a cool white
        // as bright as the scene behind it (dim at night), more of it where the frost is thick; the ferns and the
        // facets that face the light sparkle by the same brightness
        if (frost_mask > 0.0)
        {
            vec3 view = soft;
            if (facet_w > 0.0)
            {
                vec2 bent = uv + facet_n * px * (6.0 * facet_w);
                // textureLod: in a branch that varies per pixel, where implicit derivatives are undefined
                view = mix(textureLod(diffuseRect, clamp(bent, vec2(0.0), vec2(1.0)), 0.0).rgb, soft, 0.5 * frost_thick);
            }
            float lum = lens_luma(soft);
            vec3 white = lens_tinted(vec3(0.86, 0.92, 1.0), 0.5) * (0.03 + 1.1 * lum); // tinted snow freezes tinted
            vec3 ice = mix(view, white, 0.25 + 0.5 * frost_thick)
                     + vec3(0.9, 0.95, 1.0) * lum * (0.35 * fern + 0.5 * glint);
            float opacity = max(frost_mask * (0.4 + 0.5 * frost_thick), 0.85 * fern);
            col = mix(col, ice, opacity);
        }
    }

    // ---- the wet trails behind sliding drops ----
    float trail_best = 0.0;
    float trail_d = 0.0;
    for (int i = 0; i < fs_lens_drop_count; ++i)
    {
        vec4 s = fs_lens_shape[i];
        if (s.y <= 0.0)
        {
            continue;
        }
        vec4 d = fs_lens_drops[i];
        float t = (p.y - d.y) / s.y; // 0 at the drop, 1 at the trail's far end
        if (t < 0.0 || t > 1.0)
        {
            continue;
        }
        float x = d.x * aspect + d.z * 0.12 * sin(t * s.y * 70.0 + TAU * s.z); // a slight fixed wobble
        float width = d.z * (0.22 - 0.1 * t);
        float dx = (p.x - x) / max(width, 1.0e-4);
        float m = (1.0 - smoothstep(0.5, 1.0, abs(dx))) * (1.0 - t) * d.w * 0.7;
        if (m > trail_best)
        {
            trail_best = m;
            trail_d = dx * width;
        }
    }
    if (trail_best > 0.0)
    {
        vec3 through = textureLod(diffuseRect, clamp(uv - vec2(trail_d * 1.2 / aspect, 0.0), vec2(0.0), vec2(1.0)), 0.0).rgb;
        col = mix(col, lens_tinted(through * 0.96 + vec3(0.02), 0.8), trail_best);
    }

    // ---- the drops ----
    // the drop that covers this pixel most (merged drops never overlap much)
    float best = 0.0;
    vec2 q_best = vec2(0.0);
    float r_best = 0.0;
    vec4 d_best = vec4(0.0);
    for (int i = 0; i < fs_lens_drop_count; ++i)
    {
        vec4 d = fs_lens_drops[i];
        vec2 q = (p - vec2(d.x * aspect, d.y)) / max(d.z, 1.0e-4); // about -1..1 across the drop
        if (dot(q, q) > 6.0) // beyond any outline, even a long teardrop's
        {
            continue;
        }
        vec2 qn;
        float rn = drop_shape(q, fs_lens_shape[i], qn);
        float w = d.w * (1.0 - smoothstep(0.88, 1.0, rn));
        if (w > best)
        {
            best = w;
            q_best = qn;
            r_best = rn;
            d_best = d;
        }
    }
    if (best > 0.0)
    {
        // the view through the drop: upside down and shrunk, from about three radii around it
        vec2 centre = vec2(d_best.x, d_best.y);
        vec2 look = centre - q_best * (1.5 * d_best.z) * vec2(1.0 / aspect, 1.0);
        vec3 through = textureLod(diffuseRect, clamp(look, vec2(0.0), vec2(1.0)), 0.0).rgb;
        // a little darker toward the rim, where the glass bends the light away; a soft highlight up and to the left
        float rim = smoothstep(0.55, 1.0, r_best);
        vec2 h = q_best - vec2(-0.3, 0.4);
        float highlight = 0.25 * exp(-dot(h, h) * 18.0);
        // the drop's water holds the tint, deepest where it is thickest (its middle)
        vec3 drop = lens_tinted(through, 1.0 - 0.4 * rim) * (1.0 - 0.35 * rim) + vec3(highlight);
        col = mix(col, drop, best);
    }

    frag_color = vec4(col, base.a);
}
