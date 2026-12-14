/**
 * @file class1/deferred/idSnowGridF.glsl
 * @brief <ID> Weather: deep snow's grid worked out each frame: its points (ID_SNOW_POINTS), their shape (ID_SNOW_SHAPE),
 * or its triangles.
 *
 * Part of Five's custom Firestorm fork.
 */

/*[EXTRA_CODE_HERE]*/

#if defined(ID_SNOW_POINTS) || defined(ID_SNOW_SHAPE)
out vec4 frag_data[2];
#else
out vec4 frag_color;
#endif

uniform sampler2D id_snow_base_map;
#if !defined(ID_SNOW_POINTS) && !defined(ID_SNOW_SHAPE)
uniform sampler2D id_snow_points_map;   // RGBA32F: the base map at each grid point, w -1 for none
#endif
uniform vec4 id_snow_trail;

const float ID_SNOW_MESH_MORPH_FROM = 0.7;
const float ID_SNOW_MESH_MORPH_TO = 0.9;

struct IDSnowSquare
{
    vec2 me;
    float s;
    float half_;
    vec2 origin;
    bool last;
};

vec3 idSnowMeshGrid();
vec2 idSnowMeshMorph(vec2 g, float s, float half_, vec2 me, bool last);
IDSnowSquare idSnowSquare(uint level, uint n, uint levels);
bool idSnowCellSkipped(IDSnowSquare q, uint n, float reach, uint level, ivec2 cell);
bool idSnowPointUsed(IDSnowSquare q, uint n, float reach, uint level, uvec2 point);
vec4 idSnowBaseAt(vec2 xy);
bool idSnowBaseOpen(vec4 v);
float idSnowBaseOwn(vec4 v);
float idSnowBaseOn(vec2 xy);
vec2 idSnowBaseTerrain(float z, vec2 xy);
vec2 idSnowGroundTilt(vec2 xy, float z, bool terrain);
float idSnowPrintAt(vec2 xy, float z);
vec3 idSnowBank(vec2 xy, float z, float gap);
float idSnowClumps(vec2 xy);
vec2 idSnowFloorAt(vec2 xy);
float idShelterHeight(vec2 agent_xy);
float idRainSnowMemory(vec2 agent_xy);
float idRainTerrain(vec2 agent_xy);
float idSnowPillow(vec2 xy);

#if defined(ID_SNOW_POINTS)

void main()
{
    frag_data[0] = vec4(-1.0e9, -1.0e9, 0.0, -1.0);
    frag_data[1] = vec4(0.0, 0.0, -1.0e9, 0.0);
    vec3 g = idSnowMeshGrid();
    uint n = uint(g.x);
    uint levels = uint(g.z);
    uvec2 px = uvec2(gl_FragCoord.xy);
    if (px.x > n || px.y >= (n + 1u) * levels)
    {
        return;
    }
    uint level = px.y / (n + 1u);
    uvec2 point = uvec2(px.x, px.y % (n + 1u));
    IDSnowSquare q = idSnowSquare(level, n, levels);
    if (!idSnowPointUsed(q, n, g.y, level, point))
    {
        return;
    }
    vec2 at = idSnowMeshMorph(q.origin + vec2(point), q.s, q.half_, q.me, q.last);
    vec4 b = idSnowBaseAt(at);
    frag_data[0] = b;
    if (b.w < -0.5)
    {
        return;
    }
    float face_z = idShelterHeight(at);
    if (face_z > -1.0e8 && idSnowBaseOwn(b) > face_z + 0.05 && idSnowBaseOn(at) < 0.5)
    {
        b.x = b.z > 0.0 ? -1.0e9 : b.x;
        b.y = b.z <= 0.0 ? -1.0e9 : b.y;
    }
    frag_data[0] = b;
    float own = idSnowBaseOwn(b);
    if (own < -1.0e8)
    {
        return;
    }
    vec2 on_terrain = idSnowBaseTerrain(own, at);
    frag_data[1] = vec4(idSnowGroundTilt(at, on_terrain.x, on_terrain.y > 0.5), on_terrain.x,
                        idRainSnowMemory(at) + 4.0 * on_terrain.y);
}

#elif defined(ID_SNOW_SHAPE)

void main()
{
    frag_data[0] = vec4(0.8, 0.0, 0.0, 0.0);
    frag_data[1] = vec4(0.0);
    vec3 g = idSnowMeshGrid();
    uint n = uint(g.x);
    uint levels = uint(g.z);
    uvec2 px = uvec2(gl_FragCoord.xy);
    if (px.x > n || px.y >= (n + 1u) * levels)
    {
        return;
    }
    uint level = px.y / (n + 1u);
    uvec2 point = uvec2(px.x, px.y % (n + 1u));
    IDSnowSquare q = idSnowSquare(level, n, levels);
    if (!idSnowPointUsed(q, n, g.y, level, point))
    {
        return;
    }
    vec2 xy = idSnowMeshMorph(q.origin + vec2(point), q.s, q.half_, q.me, q.last);
    vec2 d_me = abs(xy - q.me);
    float grow = q.last ? 0.0 : smoothstep(ID_SNOW_MESH_MORPH_FROM, ID_SNOW_MESH_MORPH_TO, max(d_me.x, d_me.y) / q.half_);
    float span = q.s * (1.0 + grow);
    float b0 = idSnowPillow(xy);
    float rim = idRainTerrain(xy + vec2(span, 0.0)) + idRainTerrain(xy - vec2(span, 0.0))
        + idRainTerrain(xy + vec2(0.0, span)) + idRainTerrain(xy - vec2(0.0, span));
    frag_data[0] = vec4(b0, vec2(idSnowPillow(xy + vec2(0.03, 0.0)) - b0, idSnowPillow(xy + vec2(0.0, 0.03)) - b0) / 0.03, rim);
    if (id_snow_trail.z > 0.0)
    {
        float z = idSnowBaseOwn(idSnowBaseAt(xy));
        vec3 bank = idSnowBank(xy, z, clamp(span * 0.7, 0.09, 0.22)) * (1.0 - smoothstep(0.35, 0.64, span));
        float c0 = idSnowClumps(xy);
        vec2 slope = bank.yz * c0 + bank.x * vec2(
            idSnowClumps(xy + vec2(0.03, 0.0)) - c0,
            idSnowClumps(xy + vec2(0.0, 0.03)) - c0) / 0.03;
        float least = 0.0;
        if (idSnowPrintAt(xy, z) > 0.05)
        {
            least = 1.0;
            for (int k = 0; k < 9; ++k)
            {
                least = min(least, idSnowPrintAt(xy + vec2(float(k % 3 - 1), float(k / 3 - 1)) * span, z));
            }
        }
        frag_data[1] = vec4(bank.x * c0, slope, least);
    }
}

#else

// x how bent the triangle is, y 1 where it cannot lie on what is under it
vec2 idSnowTriangleJudge(vec2 at[3], vec4 b[3], float s)
{
    float hi_ref = -1.0e9;
    float lo_ref = 1.0e9;
    bool lone = false;
    for (int k = 0; k < 3; ++k)
    {
        float own = idSnowBaseOwn(b[k]);
        lone = lone || own < -1.0e8;
        if (own > -1.0e8)
        {
            hi_ref = max(hi_ref, own);
            lo_ref = min(lo_ref, own);
        }
    }
    if (hi_ref < -1.0e8)
    {
        return vec2(0.0);
    }
    float reach_t = max(distance(at[0], at[1]), max(distance(at[1], at[2]), distance(at[0], at[2])));
    float apart = 0.1 + 0.6 * reach_t;
    float range = hi_ref - lo_ref;
    float bent = 0.0;
    if (range > 0.15 && range <= apart && s > 0.1)
    {
        for (int k = 0; k < 3; ++k)
        {
            int o = (k + 1) % 3;
            float half_way = idSnowBaseOwn(idSnowBaseAt(0.5 * (at[k] + at[o])));
            if (half_way > -1.0e8)
            {
                bent = max(bent, abs(half_way - 0.5 * (idSnowBaseOwn(b[k]) + idSnowBaseOwn(b[o]))));
            }
        }
    }
    bool edge = range > apart || lone || bent > 0.06 + 0.2 * range;
    bool open_all = idSnowBaseOpen(b[0]) && idSnowBaseOpen(b[1]) && idSnowBaseOpen(b[2]);
    if (!open_all)
    {
        float tol = 0.06 + 0.25 * reach_t;
        for (int k = 0; k < 4; ++k)
        {
            vec3 w = vec3(1.0 / 3.0);
            if (k < 3)
            {
                w = vec3(0.5);
                w[k] = 0.0;
            }
            float plane = 0.0;
            for (int c = 0; c < 3; ++c)
            {
                plane += w[c] * (edge ? hi_ref : idSnowBaseOwn(b[c]));
            }
            vec2 p = w.x * at[0] + w.y * at[1] + w.z * at[2];
            vec2 f = idSnowFloorAt(p);
            for (int e = 0; e < 4; ++e)
            {
                vec2 off = (e < 2 ? vec2(0.06, 0.0) : vec2(0.0, 0.06)) * ((e & 1) == 1 ? -1.0 : 1.0);
                vec2 fe = idSnowFloorAt(p + off);
                if (fe.y > 0.5)
                {
                    f = vec2(max(f.x, fe.x), 1.0);
                }
            }
            if (f.y > 0.5 && plane - f.x > tol && (edge ? f.x > lo_ref + tol : f.x < lo_ref - tol))
            {
                return vec2(bent, 1.0);
            }
        }
    }
    return vec2(bent, 0.0);
}

void main()
{
    frag_color = vec4(0.0);
    vec3 g = idSnowMeshGrid();
    uint n = uint(g.x);
    uint levels = uint(g.z);
    uvec2 px = uvec2(gl_FragCoord.xy);
    if (px.x >= 2u * n || px.y >= n * levels)
    {
        return;
    }
    uint level = px.y / n;
    uvec2 cell_ij = uvec2(px.x / 2u, px.y % n);
    IDSnowSquare q = idSnowSquare(level, n, levels);
    if (idSnowCellSkipped(q, n, g.y, level, ivec2(cell_ij)))
    {
        return;
    }
    uint first = (px.x % 2u) * 3u;
    uvec2 corners[6] = uvec2[6](uvec2(0u, 0u), uvec2(1u, 0u), uvec2(1u, 1u), uvec2(0u, 0u), uvec2(1u, 1u), uvec2(0u, 1u));
    vec2 at[3];
    vec4 b[3];
    for (uint k = 0u; k < 3u; ++k)
    {
        uvec2 point = cell_ij + corners[first + k];
        at[k] = idSnowMeshMorph(q.origin + vec2(point), q.s, q.half_, q.me, q.last);
        b[k] = texelFetch(id_snow_points_map, ivec2(point.x, level * (n + 1u) + point.y), 0);
        if (b[k].w < -0.5)
        {
            return;
        }
    }
    frag_color = vec4(idSnowTriangleJudge(at, b, q.s), 0.0, 0.0);
}

#endif
