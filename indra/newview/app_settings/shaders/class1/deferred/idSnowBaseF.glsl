/**
 * @file class1/deferred/idSnowBaseF.glsl
 * @brief <ID> Weather: deep snow's base map, the level surfaces round the avatar it can lie on.
 *
 * Part of Five's custom Firestorm fork.
 */

/*[EXTRA_CODE_HERE]*/

out vec4 frag_color;

uniform vec2 id_snow_base_corner;
uniform float id_snow_base_stride;

const float ID_SNOW_BASE_TEXEL = 0.08;
const float ID_SNOW_BASE_NEAR = 0.3;

vec3 idShelterTexel(vec2 agent_xy);
float idShelterHeightAt(ivec2 at);
float idRainTerrain(vec2 agent_xy);

struct IDSnowFit
{
    float w;
    float x;
    float y;
    float z;
    float xx;
    float xy;
    float yy;
    float xz;
    float yz;
};

int idSnowBaseIndex(int i, int j)
{
    return (j + 5) * 11 + i + 5;
}

void idSnowFitAdd(inout IDSnowFit f, vec2 p, float z, float w)
{
    f.w += w;
    f.x += w * p.x;
    f.y += w * p.y;
    f.z += w * z;
    f.xx += w * p.x * p.x;
    f.xy += w * p.x * p.y;
    f.yy += w * p.y * p.y;
    f.xz += w * p.x * z;
    f.yz += w * p.y * z;
}

float idSnowFitHeightAt(IDSnowFit f, vec2 p)
{
    if (f.w < 1.0e-5)
    {
        return -1.0e9;
    }
    float mx = f.x / f.w;
    float my = f.y / f.w;
    float mz = f.z / f.w;
    float a = f.xx / f.w - mx * mx + 2.0e-3;
    float b = f.xy / f.w - mx * my;
    float d = f.yy / f.w - my * my + 2.0e-3;
    float e = f.xz / f.w - mx * mz;
    float g = f.yz / f.w - my * mz;
    float det = a * d - b * b;
    float sx = clamp((e * d - b * g) / det, -1.0, 1.0);
    float sy = clamp((a * g - b * e) / det, -1.0, 1.0);
    return mz + sx * (p.x - mx) + sy * (p.y - my);
}

bool idSnowBaseGround(ivec2 at, int k, float z, vec2 xy, vec2 m)
{
    float t = idRainTerrain(xy);
    if (t > -1.0e8 && abs(z - t) < 0.1)
    {
        return true;
    }
    float r = 0.6;
    int flats = 0;
    for (int n = 0; n < 8; ++n)
    {
        vec2 dir = vec2(cos(float(n) * 0.7853982), sin(float(n) * 0.7853982));
        ivec2 om = ivec2(roundEven(dir * r * 0.5 / abs(m)));
        float hm = idShelterHeightAt(at + k * om);
        float dm = length(vec2(om) * m);
        if (hm < -1.0e8 || abs(hm - z) > 0.5 * r || dm < 1.0e-4)
        {
            continue;
        }
        bool straight = true;
        for (int q = 1; q <= 4; ++q)
        {
            if (q == 2)
            {
                continue;
            }
            ivec2 o = ivec2(roundEven(dir * r * float(q) * 0.25 / abs(m)));
            float h = idShelterHeightAt(at + k * o);
            float d = length(vec2(o) * m);
            straight = straight && h > -1.0e8 && abs(h - (z + (hm - z) * d / dm)) < 0.04 + 0.02 * float(q);
        }
        if (straight)
        {
            flats += 1;
        }
    }
    return flats >= 3;
}

void main()
{
    vec4 none = vec4(-1.0e9, -1.0e9, 0.0, 0.0);
    vec2 xy = id_snow_base_corner + gl_FragCoord.xy * ID_SNOW_BASE_TEXEL;
    vec3 st = idShelterTexel(xy);
    vec3 sx = idShelterTexel(xy + vec2(0.25, 0.0));
    vec3 sy = idShelterTexel(xy + vec2(0.0, 0.25));
    if (min(st.z, min(sx.z, sy.z)) < 0.5)
    {
        frag_color = none;
        return;
    }
    int k = int(id_snow_base_stride + 0.5);
    vec2 m1 = vec2(0.25 / (sx.x - st.x), 0.25 / (sy.y - st.y));
    vec2 m = m1 * float(k);
    float t = abs(m.x);
    vec2 sp = st.xy - vec2(0.5);
    ivec2 c = ivec2(floor(sp + vec2(0.5)));
    vec2 off = (vec2(c) - sp) / float(k);
    float h[121];
    float level[121];
    for (int j = -5; j <= 5; ++j)
    {
        for (int i = -5; i <= 5; ++i)
        {
            h[idSnowBaseIndex(i, j)] = idShelterHeightAt(c + k * ivec2(i, j));
            level[idSnowBaseIndex(i, j)] = 0.0;
        }
    }
    float seed = -1.0e9;
    vec2 seed_at = vec2(0.0);
    ivec2 si = ivec2(0);
    float best = 1.0e9;
    for (int j = -4; j <= 4; ++j)
    {
        for (int i = -4; i <= 4; ++i)
        {
            int n = idSnowBaseIndex(i, j);
            float z = h[n];
            float ax = min(abs(h[idSnowBaseIndex(i + 1, j)] - z), abs(h[idSnowBaseIndex(i - 1, j)] - z));
            float ay = min(abs(h[idSnowBaseIndex(i, j + 1)] - z), abs(h[idSnowBaseIndex(i, j - 1)] - z));
            level[n] = (z > -1.0e8 && max(ax, ay) < t * 1.0 + 0.01) ? 1.0 : 0.0;
        }
    }
    float texel = min(abs(m.x), abs(m.y));
    for (int ring = 0; ring <= 4; ++ring)
    {
        for (int j = -ring; j <= ring; ++j)
        {
            for (int i = -ring; i <= ring; ++i)
            {
                if (max(abs(i), abs(j)) != ring)
                {
                    continue;
                }
                int n = idSnowBaseIndex(i, j);
                if (level[n] < 0.5)
                {
                    continue;
                }
                vec2 p = (off + vec2(i, j)) * m;
                float d = length(p);
                if (d < best && idSnowBaseGround(c + k * ivec2(i, j), k, h[n], xy + p, m))
                {
                    best = d;
                    seed = h[n];
                    seed_at = p;
                    si = ivec2(i, j);
                }
            }
        }
        if (best < (float(ring) + 0.25) * texel)
        {
            break;
        }
    }
    if (best > ID_SNOW_BASE_NEAR)
    {
        frag_color = none;
        return;
    }
    float held = 0.0;
    for (int j = -1; j <= 1; ++j)
    {
        for (int i = -1; i <= 1; ++i)
        {
            int n = idSnowBaseIndex(si.x + i, si.y + j);
            vec2 o = vec2(float(i), float(j)) * m;
            held += (level[n] > 0.5 && abs(h[n] - seed) < 0.06 + 0.9 * length(o)) ? 1.0 : 0.0;
        }
    }
    if (held < 4.0)
    {
        frag_color = none;
        return;
    }
    float other_best = 1.0e9;
    float other_z = 0.0;
    vec2 other_at = vec2(0.0);
    for (int ring = 0; ring <= 4; ++ring)
    {
        for (int j = -ring; j <= ring; ++j)
        {
            for (int i = -ring; i <= ring; ++i)
            {
                if (max(abs(i), abs(j)) != ring)
                {
                    continue;
                }
                int n = idSnowBaseIndex(i, j);
                if (level[n] < 0.5)
                {
                    continue;
                }
                vec2 p = (off + vec2(i, j)) * m;
                if (abs(h[n] - seed) > 0.1 + 0.9 * length(p - seed_at) && length(p) < other_best && length(p) < ID_SNOW_BASE_NEAR
                    && idSnowBaseGround(c + k * ivec2(i, j), k, h[n], xy + p, m))
                {
                    other_best = length(p);
                    other_z = h[n];
                    other_at = p;
                }
            }
        }
        if (other_best < (float(ring) + 0.25) * texel)
        {
            break;
        }
    }
    bool pair = other_best < 1.0e8;
    bool seed_high = !pair || seed > other_z;
    IDSnowFit mine = IDSnowFit(0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0);
    IDSnowFit theirs = IDSnowFit(0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0);
    vec2 total = vec2(0.0);
    vec2 on = vec2(0.0);
    float r = 3.0;
    for (int j = -4; j <= 4; ++j)
    {
        for (int i = -4; i <= 4; ++i)
        {
            int n = idSnowBaseIndex(i, j);
            vec2 o = off + vec2(i, j);
            vec2 p = o * m;
            float far = max(1.0 - length(p) / 0.36, 0.0);
            float w = far * far * level[n];
            bool is_mine = level[n] > 0.5 && abs(h[n] - seed) <= 0.1 + 0.9 * length(p - seed_at);
            bool is_theirs = pair && level[n] > 0.5 && !is_mine && abs(h[n] - other_z) < abs(h[n] - seed);
            if (is_mine)
            {
                idSnowFitAdd(mine, p, h[n], w + 1.0e-4);
            }
            if (is_theirs)
            {
                idSnowFitAdd(theirs, p, h[n], w + 1.0e-4);
            }
            float top_z = max(seed, pair ? other_z : seed);
            bool high = (seed_high ? is_mine : is_theirs) || (level[n] > 0.5 && pair && h[n] > top_z + 0.05);
            vec2 box = clamp(vec2(r + 0.5) - abs(o), vec2(0.0), vec2(1.0));
            vec2 band = box * clamp(vec2(1.5) - abs(o), vec2(0.0), vec2(1.0)).yx;
            total += band;
            on += band * (high ? 1.0 : 0.0);
        }
    }
    float a = idSnowFitHeightAt(mine, best < 0.6 * t ? vec2(0.0) : seed_at);
    float below = 0.0;
    float above = 0.0;
    for (int j = -4; j <= 4; ++j)
    {
        for (int i = -4; i <= 4; ++i)
        {
            vec2 o = off + vec2(i, j);
            if (max(abs(o.x), abs(o.y)) > r)
            {
                continue;
            }
            float z = h[idSnowBaseIndex(i, j)] - seed;
            float lim = 0.12 + 0.9 * length(o * m - seed_at);
            below += z < -lim ? 1.0 : 0.0;
            above += z > lim ? 1.0 : 0.0;
        }
    }
    float on_self = best < 0.6 * t ? 1.0 : 0.5;
    if (!pair && below + above < 0.5)
    {
        frag_color = vec4(a, -1.0e9, ID_SNOW_BASE_NEAR, on_self);
        return;
    }
    if (!pair && above > below)
    {
        frag_color = vec4(-1.0e9, a, -ID_SNOW_BASE_NEAR, on_self);
        return;
    }
    float b = idSnowFitHeightAt(theirs, other_best < 0.6 * t ? vec2(0.0) : other_at);
    vec2 dxy = (on / max(total, vec2(1.0e-6)) - vec2(0.5)) * 2.0 * r * abs(m);
    vec2 full = r * abs(m) * 0.999;
    float g = min(dxy.x, dxy.y);
    if (g > 0.0)
    {
        vec2 inv = max(vec2(1.0) / max(dxy, vec2(0.004)) - vec2(1.0) / full, vec2(0.0));
        g = 1.0 / (length(inv) + 1.0 / full.x);
    }
    if (!pair)
    {
        frag_color = vec4(a, -1.0e9, min(g, ID_SNOW_BASE_NEAR * 0.98), on_self);
        return;
    }
    frag_color = vec4(seed_high ? a : b, seed_high ? b : a, min(g, ID_SNOW_BASE_NEAR * 0.98), on_self);
}
