/**
 * @file class1/deferred/idSnowUtil.glsl
 * @brief <ID> Weather: the footprints' map readers shared by the lying and deep snow shaders.
 *
 * Part of Five's custom Firestorm fork.
 */

uniform sampler2D id_snow_trail_map;   // r how deep the snow is pressed, g the snow pushed aside, b the sole over id_snow_trail_base (-1e4 none)
uniform vec4 id_snow_trail;            // xy map corner (agent), z extent (0 = no trail), w fallen now
uniform float id_snow_trail_kept;      // how much of the map's depth is kept since it was drawn
uniform float id_snow_trail_base;      // agent z the map's soles are kept from

// 1 where a print whose sole is sole (map b) belongs to the surface at agent z
float idSnowTrailNear(float sole, float z)
{
    float up = z - (id_snow_trail_base + sole);
    return (up >= -0.5 && up <= 0.95) ? 1.0 : 0.0;
}

float idSnowTrailDepth(vec2 uv, float z)
{
    vec4 t = textureLod(id_snow_trail_map, uv, 0.0);
    return t.r * idSnowTrailNear(t.b, z);
}

// x how far the snow on the surface at z is pressed down, yz its tilt
vec3 idSnowPressed(vec2 xy, float z)
{
    float extent = id_snow_trail.z;
    if (extent <= 0.0)
    {
        return vec3(0.0);
    }
    vec2 uv = (xy - id_snow_trail.xy) / extent;
    if (any(lessThan(uv, vec2(0.0))) || any(greaterThan(uv, vec2(1.0))))
    {
        return vec3(0.0);
    }
    float size = float(textureSize(id_snow_trail_map, 0).x);
    float o = 0.75 / size;
    float ll = idSnowTrailDepth(uv + vec2(-o, -o), z);
    float rl = idSnowTrailDepth(uv + vec2(o, -o), z);
    float lh = idSnowTrailDepth(uv + vec2(-o, o), z);
    float rh = idSnowTrailDepth(uv + vec2(o, o), z);
    float per = 0.03125 * size / extent / 3.0;
    return vec3((ll + rl + lh + rh) * 0.25, (rl + rh - ll - lh) * per, (lh + rh - ll - rl) * per) * id_snow_trail_kept;
}

// How deep the footprints' map is pressed on the surface at z, read as a cubic B-spline
float idSnowPressedSmooth(vec2 xy, float z)
{
    float extent = id_snow_trail.z;
    if (extent <= 0.0)
    {
        return 0.0;
    }
    vec2 uv = (xy - id_snow_trail.xy) / extent;
    if (any(lessThan(uv, vec2(0.0))) || any(greaterThan(uv, vec2(1.0))))
    {
        return 0.0;
    }
    float size = float(textureSize(id_snow_trail_map, 0).x);
    vec2 p = uv * size - vec2(0.5);
    vec2 i = floor(p);
    vec2 f = p - i;
    vec2 f2 = f * f;
    vec2 f3 = f2 * f;
    vec2 w0 = (1.0 - 3.0 * f + 3.0 * f2 - f3) / 6.0;
    vec2 w1 = (4.0 - 6.0 * f2 + 3.0 * f3) / 6.0;
    vec2 w2 = (1.0 + 3.0 * f + 3.0 * f2 - 3.0 * f3) / 6.0;
    vec2 w3 = f3 / 6.0;
    vec2 g0 = w0 + w1;
    vec2 g1 = w2 + w3;
    vec2 h0 = (i - vec2(0.5) + w1 / g0) / size;
    vec2 h1 = (i + vec2(1.5) + w3 / g1) / size;
    float a = idSnowTrailDepth(vec2(h0.x, h0.y), z);
    float b = idSnowTrailDepth(vec2(h1.x, h0.y), z);
    float c = idSnowTrailDepth(vec2(h0.x, h1.y), z);
    float d = idSnowTrailDepth(vec2(h1.x, h1.y), z);
    return (g0.y * (g0.x * a + g1.x * b) + g1.y * (g0.x * c + g1.x * d)) * id_snow_trail_kept;
}

uniform sampler2D id_snow_base_map;   // RGBA32F: x upper surface, y lower (-1e9 none), z inset from the upper's edge (m), w 1 own / 0.5 carried / 0 none
uniform vec2 id_snow_base_corner;     // agent xy of texel (0, 0)'s corner
uniform vec4 id_snow_mesh;            // xy the avatar (agent), z reach, w cells * 16 + levels

const float ID_SNOW_BASE_TEXEL = 0.08;
const float ID_SNOW_BASE_NEAR = 0.3;

float idRainTerrain(vec2 agent_xy);
vec3 idRainTerrainNormal(vec2 xy);
float idRainTerrainBend(vec2 xy, float terrain);
float idRainSnowMemory(vec2 agent_xy);

bool idSnowBaseOpen(vec4 v)
{
    return v.x > -1.0e8 && v.y < -1.0e8 && v.z > ID_SNOW_BASE_NEAR * 0.99;
}

float idSnowBaseOwn(vec4 v)
{
    return v.z > 0.0 ? v.x : v.y;
}

vec4 idSnowBaseAt(vec2 xy)
{
    vec2 q = (xy - id_snow_base_corner) / ID_SNOW_BASE_TEXEL - vec2(0.5);
    float size = float(textureSize(id_snow_base_map, 0).x);
    if (any(lessThan(q, vec2(1.0))) || any(greaterThan(q, vec2(size - 3.0))))
    {
        return vec4(-1.0e9, -1.0e9, 0.0, -1.0);
    }
    ivec2 i = ivec2(floor(q));
    vec2 f = fract(q);
    vec4 v[4];
    v[0] = texelFetch(id_snow_base_map, i, 0);
    v[1] = texelFetch(id_snow_base_map, i + ivec2(1, 0), 0);
    v[2] = texelFetch(id_snow_base_map, i + ivec2(0, 1), 0);
    v[3] = texelFetch(id_snow_base_map, i + ivec2(1, 1), 0);
    float w[4] = float[4]((1.0 - f.x) * (1.0 - f.y), f.x * (1.0 - f.y), (1.0 - f.x) * f.y, f.x * f.y);
    int near = -1;
    for (int k = 0; k < 4; ++k)
    {
        if (v[k].w > 0.25 && (near < 0 || w[k] > w[near]))
        {
            near = k;
        }
    }
    if (near < 0)
    {
        return vec4(-1.0e9, -1.0e9, 0.0, -1.0);
    }
    vec4 ref_v = v[near];
    float edges = 0.0;
    for (int k = 0; k < 4; ++k)
    {
        bool opened = v[k].w > 0.25 && idSnowBaseOpen(v[k]);
        if (v[k].w > 0.25 && !opened)
        {
            edges += 1.0;
        }
        if (idSnowBaseOpen(ref_v) && v[k].w > 0.25 && !opened && abs(idSnowBaseOwn(v[k]) - idSnowBaseOwn(v[near])) < 0.15)
        {
            ref_v = v[k];
        }
    }
    vec2 hi = vec2(0.0);
    vec2 lo = vec2(0.0);
    vec2 g = vec2(0.0);
    for (int k = 0; k < 4; ++k)
    {
        if (v[k].w < 0.25)
        {
            continue;
        }
        float wk = w[k] + 1.0e-4;
        float own = idSnowBaseOwn(v[k]);
        bool same_hi = v[k].x < -1.0e8 || ref_v.x < -1.0e8 || abs(v[k].x - ref_v.x) < 0.1;
        bool same_lo = v[k].y < -1.0e8 || ref_v.y < -1.0e8 || abs(v[k].y - ref_v.y) < 0.1;
        vec4 t = v[k];
        if (!same_hi || !same_lo || (idSnowBaseOpen(v[k]) && edges > 0.5))
        {
            float to_hi = ref_v.x > -1.0e8 ? abs(own - ref_v.x) : 1.0e6;
            float to_lo = ref_v.y > -1.0e8 ? abs(own - ref_v.y) : 1.0e6;
            if (min(to_hi, to_lo) > 0.2)
            {
                continue;
            }
            t = to_hi < to_lo ? vec4(own, -1.0e9, ID_SNOW_BASE_NEAR, 1.0) : vec4(-1.0e9, own, -ID_SNOW_BASE_NEAR, 1.0);
        }
        if (t.x > -1.0e8)
        {
            hi += vec2(t.x, 1.0) * wk;
        }
        if (t.y > -1.0e8)
        {
            lo += vec2(t.y, 1.0) * wk;
        }
        g += vec2(t.z, 1.0) * wk;
    }
    if (g.y < 1.0e-6)
    {
        return vec4(-1.0e9, -1.0e9, 0.0, -1.0);
    }
    return vec4(
        hi.y > 1.0e-5 ? hi.x / max(hi.y, 1.0e-6) : -1.0e9,
        lo.y > 1.0e-5 ? lo.x / max(lo.y, 1.0e-6) : -1.0e9,
        g.x / g.y,
        edges < 0.5 ? 1.0 : 0.0);
}

float idSnowBaseOn(vec2 xy)
{
    vec2 q = (xy - id_snow_base_corner) / ID_SNOW_BASE_TEXEL - vec2(0.5);
    float size = float(textureSize(id_snow_base_map, 0).x);
    if (any(lessThan(q, vec2(1.0))) || any(greaterThan(q, vec2(size - 3.0))))
    {
        return 0.0;
    }
    ivec2 i = ivec2(floor(q));
    vec2 f = fract(q);
    vec4 on = vec4(
        texelFetch(id_snow_base_map, i, 0).w > 0.75 ? 1.0 : 0.0,
        texelFetch(id_snow_base_map, i + ivec2(1, 0), 0).w > 0.75 ? 1.0 : 0.0,
        texelFetch(id_snow_base_map, i + ivec2(0, 1), 0).w > 0.75 ? 1.0 : 0.0,
        texelFetch(id_snow_base_map, i + ivec2(1, 1), 0).w > 0.75 ? 1.0 : 0.0);
    return mix(mix(on.x, on.y, f.x), mix(on.z, on.w, f.x), f.y);
}

vec2 idSnowBaseTerrain(float z, vec2 xy)
{
    float t = idRainTerrain(xy);
    if (z < -1.0e8 || t < -1.0e8 || abs(z - t) > 0.35)
    {
        return vec2(z, 0.0);
    }
    vec3 n = idRainTerrainNormal(xy);
    float steep = n.z > 0.0 ? length(n.xy) / max(n.z, 0.3) : 0.0;
    float off = max(0.05 + 0.1 * min(steep, 1.5) + max(idRainTerrainBend(xy, t), 0.0), 0.35 * smoothstep(0.55, 0.85, steep));
    if (abs(z - t) > off)
    {
        return vec2(z, 0.0);
    }
    return vec2(t, 1.0);
}

const float ID_SNOW_MESH_FIRST = 7.68;
const float ID_SNOW_MESH_EDGE_FROM = 0.85;
const float ID_SNOW_MESH_EDGE_END = 0.98;
const float ID_SNOW_MESH_MORPH_FROM = 0.7;
const float ID_SNOW_MESH_MORPH_TO = 0.9;

struct IDShelterPlane
{
    float h;
    vec2 g;
    vec2 c;
};

vec3 idShelterTexel(vec2 agent_xy);
float idShelterHeightAt(ivec2 at);
float idShelterHeight(vec2 agent_xy);
IDShelterPlane idShelterFit(vec2 st);
float idShelterPlaneAt(IDShelterPlane plane, vec2 p);
bool idShelterPlanar(IDShelterPlane plane, ivec2 s0, vec4 h);
float idSnowNoise(vec2 p);

struct IDSnowSquare
{
    vec2 me;
    float s;
    float half_;
    vec2 origin;
    bool last;
};

// x cells a side, y reach (m), z levels
vec3 idSnowMeshGrid()
{
    uint grid = uint(id_snow_mesh.w + 0.5);
    return vec3(float(max(grid / 16u, 2u)), id_snow_mesh.z, float(max(grid % 16u, 1u)));
}

float idSnowMeshEdge(vec2 xy, vec2 me, float reach)
{
    return 1.0 - smoothstep(ID_SNOW_MESH_EDGE_FROM, ID_SNOW_MESH_EDGE_END, max(abs(xy.x - me.x), abs(xy.y - me.y)) / reach);
}

vec2 idSnowMeshMorph(vec2 g, float s, float half_, vec2 me, bool last)
{
    if (last)
    {
        return g * s;
    }
    vec2 d = abs(g * s - me);
    float k = smoothstep(ID_SNOW_MESH_MORPH_FROM, ID_SNOW_MESH_MORPH_TO, max(d.x, d.y) / half_);
    vec2 odd = g - 2.0 * floor(g * 0.5);
    return (g - odd * k) * s;
}

IDSnowSquare idSnowSquare(uint level, uint n, uint levels)
{
    vec2 me = id_snow_mesh.xy;
    float s = ID_SNOW_MESH_FIRST / float(n) * float(1u << level);
    return IDSnowSquare(me, s, float(n / 2u) * s, floor(me / (2.0 * s)) * 2.0 - vec2(float(n / 2u)), level + 1u == levels);
}

bool idSnowCellSkipped(IDSnowSquare q, uint n, float reach, uint level, ivec2 cell)
{
    if (any(lessThan(cell, ivec2(0))) || any(greaterThanEqual(cell, ivec2(int(n)))))
    {
        return true;
    }
    vec2 lo = (q.origin + vec2(cell)) * q.s;
    bool skip = max(abs(lo.x + 0.5 * q.s - q.me.x), abs(lo.y + 0.5 * q.s - q.me.y)) - 0.5 * q.s > reach;
    if (level > 0u)
    {
        float fine = 0.5 * q.s;
        vec2 hole = floor(q.me / (2.0 * fine)) * 2.0 * fine - vec2(float(n / 2u)) * fine;
        vec2 inside = lo - hole;
        float span = float(n) * fine;
        skip = skip || (all(greaterThanEqual(inside, vec2(-0.001))) && all(lessThanEqual(inside + vec2(q.s), vec2(span + 0.001))));
    }
    return skip;
}

bool idSnowPointUsed(IDSnowSquare q, uint n, float reach, uint level, uvec2 point)
{
    ivec2 p = ivec2(point);
    for (int k = 0; k < 4; ++k)
    {
        if (!idSnowCellSkipped(q, n, reach, level, p - ivec2(k & 1, k >> 1)))
        {
            return true;
        }
    }
    return false;
}

float idSnowMeshSurfaceMapped(vec2 xy)
{
    vec3 st = idShelterTexel(xy);
    if (st.z < 0.5)
    {
        return -1.0e9;
    }
    vec2 sp = st.xy - vec2(0.5);
    ivec2 s0 = ivec2(floor(sp));
    vec2 f = fract(sp);
    float a = idShelterHeightAt(s0);
    float b = idShelterHeightAt(s0 + ivec2(1, 0));
    float c = idShelterHeightAt(s0 + ivec2(0, 1));
    float d = idShelterHeightAt(s0 + ivec2(1, 1));
    float lo = min(min(a, b), min(c, d));
    float hi = max(max(a, b), max(c, d));
    float blend = mix(mix(a, b, f.x), mix(c, d, f.x), f.y);
    if (lo > -1.0e8 && hi - lo < 0.1)
    {
        return blend;
    }
    IDShelterPlane plane = idShelterFit(st.xy);
    if (plane.h > -1.0e8 && lo > -1.0e8 && idShelterPlanar(plane, s0, vec4(a, b, c, d)))
    {
        return blend;
    }
    float mid = 0.5 * (lo + hi);
    vec4 w = vec4((1.0 - f.x) * (1.0 - f.y), f.x * (1.0 - f.y), (1.0 - f.x) * f.y, f.x * f.y);
    vec4 up = step(vec4(mid), vec4(a, b, c, d));
    bool high = dot(w, up) >= 0.5;
    vec4 on = w * (high ? up : vec4(1.0) - up);
    float most = max(max(on.x, on.y), max(on.z, on.w));
    ivec2 pick = ivec2(1, 1);
    if (on.x >= most)
    {
        pick = ivec2(0, 0);
    }
    else if (on.y >= most)
    {
        pick = ivec2(1, 0);
    }
    else if (on.z >= most)
    {
        pick = ivec2(0, 1);
    }
    IDShelterPlane side = idShelterFit(vec2(s0 + pick) + vec2(0.5));
    if (side.h < -1.0e8)
    {
        return -1.0e9;
    }
    return idShelterPlaneAt(side, sp);
}

// x the surface deep snow stands on (-1e9 none), y 1 where it is the terrain's own height
vec2 idSnowMeshSurfaceEx(vec2 xy)
{
    float mapped = idSnowMeshSurfaceMapped(xy);
    float terrain = idRainTerrain(xy);
    if (mapped > -1.0e8 && terrain > -1.0e8 && abs(mapped - terrain) < 0.35)
    {
        return vec2(terrain, 1.0);
    }
    return vec2(mapped, 0.0);
}

float idSnowMeshSurface(vec2 xy)
{
    return idSnowMeshSurfaceEx(xy).x;
}

float idSnowMeshSide(float back, float ahead, bool back_none, bool ahead_none)
{
    if (back_none && ahead_none)
    {
        return 0.0;
    }
    if (back_none)
    {
        return ahead;
    }
    if (ahead_none)
    {
        return back;
    }
    bool crease = back * ahead < 0.0 && min(abs(back), abs(ahead)) > 0.03 && max(abs(back), abs(ahead)) < 0.31;
    if (crease)
    {
        return abs(back) > abs(ahead) ? back : ahead;
    }
    if (abs(back - ahead) > 0.1)
    {
        return abs(back) < abs(ahead) ? back : ahead;
    }
    return 0.5 * (back + ahead);
}

vec3 idSnowMeshGround(vec2 xy)
{
    float c = idSnowMeshSurface(xy);
    float e = idSnowMeshSurface(xy + vec2(0.3, 0.0));
    float w = idSnowMeshSurface(xy - vec2(0.3, 0.0));
    float n = idSnowMeshSurface(xy + vec2(0.0, 0.3));
    float s = idSnowMeshSurface(xy - vec2(0.0, 0.3));
    if (c < -1.0e8)
    {
        return vec3(0.0, 0.0, 1.0);
    }
    float sx = idSnowMeshSide(c - w, e - c, w < -1.0e8, e < -1.0e8);
    float sy = idSnowMeshSide(c - s, n - c, s < -1.0e8, n < -1.0e8);
    return normalize(vec3(-sx, -sy, 0.3));
}

float idSnowPrintAt(vec2 xy, float z)
{
    return idSnowPressedSmooth(xy, z);
}

// x the snow a trail pushed aside on the surface at z (0..1), yz its slope (per m); gap m between the blur's taps
vec3 idSnowBank(vec2 xy, float z, float gap)
{
    float extent = id_snow_trail.z;
    if (extent <= 0.0)
    {
        return vec3(0.0);
    }
    float weight[5] = float[5](0.0625, 0.25, 0.375, 0.25, 0.0625);
    float sum = 0.0;
    vec2 slope = vec2(0.0);
    float push = 0.0;
    vec2 push_slope = vec2(0.0);
    for (int j = 0; j < 5; ++j)
    {
        for (int i = 0; i < 5; ++i)
        {
            vec2 o = vec2(float(i - 2), float(j - 2)) * gap;
            vec2 uv = (xy + o - id_snow_trail.xy) / extent;
            if (any(lessThan(uv, vec2(0.0))) || any(greaterThan(uv, vec2(1.0))))
            {
                continue;
            }
            vec4 m = textureLod(id_snow_trail_map, uv, 0.0);
            vec2 t = weight[i] * weight[j] * m.rg * id_snow_trail_kept * idSnowTrailNear(m.b, z);
            float p = t.x;
            push += t.y;
            push_slope += t.y * o;
            sum += p;
            slope += p * o;
        }
    }
    float u = clamp(sum / 0.65, 0.0, 1.0);
    float h = u * u * (3.0 - 2.0 * u);
    float dh = 6.0 * u * (1.0 - u) / 0.65;
    vec3 by_print = vec3(4.0 * h * (1.0 - h), (4.0 - 8.0 * h) * dh * slope / (gap * gap));
    vec3 pushed = vec3(push * (1.0 - h), (push_slope * (1.0 - h) - push * dh * slope) / (gap * gap));
    return by_print * 0.3 + pushed * 1.3;
}

float idSnowClumps(vec2 xy)
{
    return 0.6 + 0.6 * idSnowNoise(xy * 5.0 + vec2(11.7, 4.3));
}

// x the highest surface at xy, the terrain's where nothing stands there; y 1 where it is known
vec2 idSnowFloorAt(vec2 xy)
{
    if (idShelterTexel(xy).z < 0.5)
    {
        return vec2(0.0);
    }
    float ground = idRainTerrain(xy);
    float held = idShelterHeight(xy);
    if (ground < -1.0e8 && held < -1.0e8)
    {
        return vec2(0.0);
    }
    return vec2(max(ground, held), 1.0);
}

vec2 idSnowFloorSmooth(vec2 xy)
{
    vec3 st = idShelterTexel(xy);
    if (st.z < 0.5)
    {
        return vec2(0.0);
    }
    vec2 sp = st.xy - vec2(0.5);
    ivec2 i = ivec2(floor(sp));
    vec2 f = fract(sp);
    float ground = idRainTerrain(xy);
    float h[4];
    for (int k = 0; k < 4; ++k)
    {
        float t = idShelterHeightAt(i + ivec2(k % 2, k / 2));
        h[k] = max(t, ground);
        if (h[k] < -1.0e8)
        {
            return idSnowFloorAt(xy);
        }
    }
    return vec2(mix(mix(h[0], h[1], f.x), mix(h[2], h[3], f.x), f.y), 1.0);
}

// The ground's rise a metre along x and y under deep snow on the surface at z
vec2 idSnowGroundTilt(vec2 xy, float z, bool terrain)
{
    vec2 tilt = vec2(0.0);
    for (int axis = 0; axis < 2; ++axis)
    {
        vec2 along = axis == 0 ? vec2(0.12, 0.0) : vec2(0.0, 0.12);
        vec4 p = idSnowBaseAt(xy + along);
        vec4 q = idSnowBaseAt(xy - along);
        float ahead = abs(p.x - z) < abs(p.y - z) ? p.x : p.y;
        float back = abs(q.x - z) < abs(q.y - z) ? q.x : q.y;
        if (terrain)
        {
            ahead = idRainTerrain(xy + along);
            back = idRainTerrain(xy - along);
        }
        bool ahead_on = ahead > -1.0e8 && abs(ahead - z) < 0.25;
        bool back_on = back > -1.0e8 && abs(z - back) < 0.25;
        float da = ahead_on ? ahead - z : 0.0;
        float db = back_on ? z - back : 0.0;
        float span = 0.12 * ((ahead_on ? 1.0 : 0.0) + (back_on ? 1.0 : 0.0));
        tilt[axis] = (da + db) / max(span, 0.12);
    }
    return tilt;
}

uniform vec4 id_shelter_rect;
uniform int id_shelter_valid;
uniform vec4 id_wet_rect;
uniform vec4 id_wet_cover;

const float ID_SNOW_DEEP_TOP = 0.25;
const float ID_SNOW_MESH_SOLID = 0.65;
const float ID_SNOW_FILL_STEP = 0.42;
const float ID_SNOW_FILL_SLOPE = 0.8;

// Deep snow's shoulder edge m from where it stops, over shoulder m: x how much of its height stands, y how fast that falls (per m)
vec2 idSnowShoulder(float edge, float shoulder)
{
    float u = clamp(edge / shoulder, 0.0, 1.0);
    return vec2(1.0 - (1.0 - u) * (1.0 - u), 2.0 * (1.0 - u) / shoulder);
}

// How much of an edge a step of rise m is to snow that fills steps up to cap (0 filled over, 1 a drop)
float idSnowStepOpen(float rise, float cap)
{
    return smoothstep(cap * 0.85, cap, rise);
}

// Metres from xy to the nearer edge of the shelter map or the wet memory; 0 outside either
float idSnowDeepMapsInside(vec2 xy)
{
    if (id_shelter_valid == 0 || id_wet_rect.z <= 0.0)
    {
        return 0.0;
    }
    vec2 u = (xy - id_shelter_rect.xy) * id_shelter_rect.w;
    vec2 m = (xy - id_wet_rect.xy) / id_wet_rect.z;
    if (any(lessThan(u, vec2(0.0))) || any(greaterThan(u, vec2(1.0))) || any(lessThan(m, vec2(0.0))) ||
        any(greaterThan(m, vec2(1.0))))
    {
        return 0.0;
    }
    float shelter = min(min(u.x, 1.0 - u.x), min(u.y, 1.0 - u.y)) * id_shelter_rect.z;
    float memory = min(min(m.x, 1.0 - m.x), min(m.y, 1.0 - m.y)) * id_wet_rect.z;
    return min(shelter, memory);
}

// 0 the ground, 0.4 within a few centimetres of it (deep snow's thin edge, or bare ground), 1 deep snow's own surface
float idDeepSnowOver(vec3 world, vec3 cam)
{
    if ((uint(id_wet_cover.z + 0.5) & 4u) == 0u)
    {
        return 0.0;
    }
    if (idSnowDeepMapsInside(world.xy) < 3.0)
    {
        return 0.0;
    }
    vec2 d = abs(world.xy - id_snow_mesh.xy);
    if (max(d.x, d.y) > id_snow_mesh.z * ID_SNOW_MESH_EDGE_FROM)
    {
        return 0.0;
    }
    vec4 base = idSnowBaseAt(world.xy);
    if (base.w < -0.5)
    {
        return 0.0;
    }
    float base_z = idSnowBaseOwn(base);
    if (base_z < -1.0e8)
    {
        return 0.0;
    }
    float surface = idSnowMeshSurface(world.xy);
    if (surface < -1.0e8 || abs(base_z - surface) > 0.15 + 0.5 * max(world.z - surface, 0.0))
    {
        return 0.0;
    }
    if (idSnowBaseOn(world.xy) < 0.5 && world.z - surface < 0.35)
    {
        return 0.0;
    }
    float up = world.z - surface;
    if (up > 0.35)
    {
        vec2 side[4] = vec2[4](vec2(0.1, 0.0), vec2(-0.1, 0.0), vec2(0.0, 0.1), vec2(0.0, -0.1));
        for (int k = 0; k < 4; ++k)
        {
            float beside = world.z - idSnowMeshSurface(world.xy + side[k]);
            if (beside > -0.02 && beside < ID_SNOW_DEEP_TOP && idRainSnowMemory(world.xy + side[k]) > ID_SNOW_MESH_SOLID)
            {
                return 1.0;
            }
        }
    }
    const float pile_max = 2.0;
    if (!(up > 0.005 && up < ID_SNOW_DEEP_TOP * pile_max + 0.02))
    {
        return 0.0;
    }
    float lying = idRainSnowMemory(world.xy);
    if (lying <= ID_SNOW_MESH_SOLID)
    {
        return 0.0;
    }
    float pressed = idSnowPrintAt(world.xy, world.z);
    if (pressed < 0.2)
    {
        float terrain = idRainTerrain(world.xy);
        float bend = idRainTerrainBend(world.xy, terrain);
        float far_off = clamp((distance(world, cam) - 15.0) * 0.012, 0.0, 0.4);
        if (bend >= 0.0 && abs(world.z - terrain) < 0.03 + bend + far_off)
        {
            return 0.0;
        }
    }
    if (lying * smoothstep(0.55, 0.85, idSnowMeshGround(world.xy).z) <= ID_SNOW_MESH_SOLID)
    {
        return 0.0;
    }
    return (up < 0.07 && pressed < 0.2) ? 0.4 : 1.0;
}
