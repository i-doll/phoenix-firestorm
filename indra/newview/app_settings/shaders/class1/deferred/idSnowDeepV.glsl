/**
 * @file class1/deferred/idSnowDeepV.glsl
 * @brief <ID> Weather: deep snow's grid round the avatar, standing up from what it lies on (Aurora env.wgsl vs_snow_mesh).
 *
 * Part of Five's custom Firestorm fork.
 */

/*[EXTRA_CODE_HERE]*/

uniform mat4 id_snow_deep_view;                 // agent -> eye
uniform mat4 id_snow_deep_proj;                 // the G-buffer's projection (depth convention, jitter)
uniform vec4 id_wet_cam;                        // xyz camera (agent), w water height
uniform vec4 id_snow_trail;
uniform sampler2D id_snow_points_map;           // RGBA32F: the base map at each grid point, w -1 for none
uniform sampler2D id_snow_point_ground_map;     // RGBA32F: xy the ground's tilt, z its height, w the memory (+4 on terrain)
uniform sampler2D id_snow_cells_map;            // RGBA32F: x how bent, y 1 where it cannot lie
uniform sampler2D id_snow_pillow_map;
uniform sampler2D id_snow_bank_map;

out vec3 vary_world;
out vec3 vary_n;
flat out float vary_valid;
out float vary_base;
out vec3 vary_ground;
out float vary_stand;
out float vary_lies;
out float vary_dip;

const float ID_SNOW_DEEP_TOP = 0.25;
const float ID_SNOW_MESH_SOLID = 0.65;
const float ID_SNOW_FILL_STEP = 0.42;
const float ID_SNOW_FILL_SLOPE = 0.8;
const float ID_SNOW_BASE_NEAR = 0.3;

struct IDSnowSquare
{
    vec2 me;
    float s;
    float half_;
    vec2 origin;
    bool last;
};

vec3 idSnowMeshGrid();
IDSnowSquare idSnowSquare(uint level, uint n, uint levels);
bool idSnowCellSkipped(IDSnowSquare q, uint n, float reach, uint level, ivec2 cell);
vec2 idSnowMeshMorph(vec2 g, float s, float half_, vec2 me, bool last);
float idSnowMeshEdge(vec2 xy, vec2 me, float reach);
float idSnowBaseOwn(vec4 v);
vec4 idSnowBaseAt(vec2 xy);
vec2 idSnowBaseTerrain(float z, vec2 xy);
vec2 idSnowGroundTilt(vec2 xy, float z, bool terrain);
vec2 idSnowShoulder(float edge, float shoulder);
float idSnowStepOpen(float rise, float cap);
float idSnowDeepMapsInside(vec2 xy);
float idRainTerrainBend(vec2 xy, float terrain);

ivec2 idSnowDeepTexel(uvec2 point, uint level, uint n)
{
    return ivec2(int(point.x), int(level * (n + 1u) + point.y));
}

void main()
{
    uint vertex = uint(gl_VertexID);
    uint layer = uint(gl_InstanceID);
    vec3 g = idSnowMeshGrid();
    uint n = uint(g.x);
    float reach = g.y;
    uint levels = uint(g.z);
    uvec2 corners[6] = uvec2[6](uvec2(0u, 0u), uvec2(1u, 0u), uvec2(1u, 1u), uvec2(0u, 0u), uvec2(1u, 1u), uvec2(0u, 1u));
    uint quad = vertex / 6u;
    uint level = min(quad / (n * n), levels - 1u);
    uint local = quad % (n * n);
    uvec2 cell_ij = uvec2(local % n, local / n);
    vec3 cam = id_wet_cam.xyz;
    IDSnowSquare q = idSnowSquare(level, n, levels);
    vec2 me = q.me;
    vary_valid = 0.0;
    vary_n = vec3(0.0, 0.0, 1.0);
    vary_ground = vec3(0.0, 0.0, 1.0);
    vary_base = -1.0e9;
    vary_stand = 0.0;
    vary_lies = 0.0;
    vary_dip = 0.0;
    vary_world = cam;
    gl_Position = vec4(0.0, 0.0, 0.0, 1.0);
    if (idSnowCellSkipped(q, n, reach, level, ivec2(cell_ij)))
    {
        return;
    }
    int first = int((vertex % 6u) / 3u * 3u);
    vec2 at[3] = vec2[3](vec2(0.0), vec2(0.0), vec2(0.0));
    vec4 b[3] = vec4[3](vec4(0.0), vec4(0.0), vec4(0.0));
    float hi_ref = -1.0e9;
    float lo_ref = 1.0e9;
    for (int k = 0; k < 3; ++k)
    {
        uvec2 point = cell_ij + corners[first + k];
        at[k] = idSnowMeshMorph(q.origin + vec2(point), q.s, q.half_, me, q.last);
        b[k] = texelFetch(id_snow_points_map, idSnowDeepTexel(point, level, n), 0);
        if (b[k].w < -0.5)
        {
            return;
        }
        float own = idSnowBaseOwn(b[k]);
        if (own > -1.0e8)
        {
            hi_ref = max(hi_ref, own);
            lo_ref = min(lo_ref, own);
        }
    }
    if (hi_ref < -1.0e8)
    {
        return;
    }
    float reach_t = max(distance(at[0], at[1]), max(distance(at[1], at[2]), distance(at[0], at[2])));
    float apart = 0.1 + 0.6 * reach_t;
    int mine = int(vertex % 3u);
    vec2 xy = at[mine];
    float own_z = idSnowBaseOwn(b[mine]);
    bool lone = false;
    for (int k = 0; k < 3; ++k)
    {
        lone = lone || idSnowBaseOwn(b[k]) < -1.0e8;
    }
    float range = hi_ref - lo_ref;
    vec4 judged = texelFetch(id_snow_cells_map, ivec2(int(cell_ij.x * 2u) + first / 3, int(level * n + cell_ij.y)), 0);
    float bent = judged.x;
    bool edge = range > apart || lone || bent > 0.06 + 0.2 * range;
    float side = range > 0.15 ? min(apart, 0.5 * range) : apart;
    bool under = !edge && layer == 1u;
    for (int k = 0; k < 3; ++k)
    {
        under = under && b[k].w < 0.5 && b[k].z > 0.0 && b[k].y > -1.0e8 && b[k].x - b[k].y > ID_SNOW_FILL_STEP;
    }
    for (int k = 1; k < 3; ++k)
    {
        under = under && abs(b[k].y - b[0].y) < apart;
    }
    if (!edge && layer == 1u && !under)
    {
        return;
    }
    if (lone && layer == 0u && range <= apart && bent < 0.06 + 0.2 * range)
    {
        return;
    }
    if ((!edge || layer == 1u) && judged.y > 0.5)
    {
        return;
    }
    float low = lo_ref;
    if (under)
    {
        for (int k = 0; k < 3; ++k)
        {
            low = min(low, b[k].y);
        }
    }
    if (low < id_wet_cam.w)
    {
        return;
    }
    bool high = edge && layer == 1u;
    float z = own_z;
    bool mine_on = true;
    if (edge)
    {
        float ref_z = high ? hi_ref : lo_ref;
        mine_on = own_z > -1.0e8 && abs(own_z - ref_z) <= side;
        if (!mine_on)
        {
            z = (high && b[mine].x > -1.0e8 && abs(b[mine].x - ref_z) < 0.2) ? b[mine].x : ref_z;
        }
    }
    if (under)
    {
        z = b[mine].y;
        mine_on = false;
    }
    float inset = b[mine].z;
    bool on_hi = inset > 0.0;
    float rise = (b[mine].x > -1.0e8 && b[mine].y > -1.0e8) ? b[mine].x - b[mine].y : 1.0e3;
    if (z < -1.0e8)
    {
        return;
    }
    uvec2 point_mine = cell_ij + corners[first + mine];
    vec4 gp = texelFetch(id_snow_point_ground_map, idSnowDeepTexel(point_mine, level, n), 0);
    bool gp_terrain = gp.w >= 3.5;
    vec2 on_terrain = vec2(gp.z, gp_terrain ? 1.0 : 0.0);
    vec2 tilt = gp.xy;
    if (!(mine_on && !under) || gp.z < -1.0e8)
    {
        on_terrain = idSnowBaseTerrain(z, xy);
        if (high && !mine_on)
        {
            on_terrain = vec2(z, 0.0);
        }
        tilt = idSnowGroundTilt(xy, on_terrain.x, on_terrain.y > 0.5);
    }
    z = on_terrain.x;
    vec3 ground = normalize(vec3(-tilt, 1.0));
    float fade = idSnowMeshEdge(xy, me, reach) * smoothstep(0.55, 0.85, ground.z) * smoothstep(0.707, 0.788, ground.z)
        * smoothstep(1.0, 3.0, idSnowDeepMapsInside(xy));
    float memory = gp.w - (gp_terrain ? 4.0 : 0.0);
    if (own_z < -1.0e8)
    {
        memory = 0.0;
        for (int k = 0; k < 3; ++k)
        {
            if (idSnowBaseOwn(b[k]) > -1.0e8)
            {
                uvec2 p = cell_ij + corners[first + k];
                vec4 o = texelFetch(id_snow_point_ground_map, idSnowDeepTexel(p, level, n), 0);
                memory = max(memory, o.w - (o.w >= 3.5 ? 4.0 : 0.0));
            }
        }
    }
    float lying = memory * fade;
    float deep = lying * smoothstep(ID_SNOW_MESH_SOLID, 0.9, lying) * ID_SNOW_DEEP_TOP * 0.8;
    float keep = 1.0;
    float fill = 0.0;
    float open = idSnowStepOpen(mine_on ? rise : ((lone || under) ? 1.0e3 : hi_ref - lo_ref), ID_SNOW_FILL_STEP);
    if (mine_on && on_hi)
    {
        keep = mix(1.0, idSnowShoulder(inset, clamp(1.6 * deep, 0.08, ID_SNOW_BASE_NEAR * 0.95)).x, open);
        if (inset >= ID_SNOW_BASE_NEAR * 0.95)
        {
            keep = 1.0;
        }
    }
    else if (mine_on)
    {
        float fill_slope = max(ID_SNOW_FILL_SLOPE, rise / (ID_SNOW_BASE_NEAR * 0.85));
        fill = rise < 100.0 ? max(rise - max(-inset, 0.0) * fill_slope, 0.0) * (1.0 - open) : 0.0;
    }
    else if (high)
    {
        keep = mix(1.0, max(min(inset, 0.0) / max(deep, 0.05), -0.6), open);
    }
    else
    {
        fill = (under ? 0.0 : hi_ref - lo_ref) * (1.0 - open);
        if (under || open > 0.5)
        {
            float gone = b[mine].w < 0.5 ? clamp(inset / 0.26, 0.0, 1.2) : 1.0;
            keep = 1.0 - gone * gone * (2.0 - gone) - 0.4 * max(gone - 0.9, 0.0);
        }
    }
    float billow = 0.0;
    vec2 billow_slope = vec2(0.0);
    float body = max(keep, 0.0);
    ivec2 at_point = idSnowDeepTexel(point_mine, level, n);
    vec4 pillow = texelFetch(id_snow_pillow_map, at_point, 0);
    vec4 bank = texelFetch(id_snow_bank_map, at_point, 0);
    if (deep > 0.0)
    {
        float amp = min(deep * 0.3, 0.06) * body;
        billow = (pillow.x - 0.8) * amp + min(deep * 0.7, 0.14) * body * bank.x;
        billow_slope = pillow.yz * amp + min(deep * 0.7, 0.14) * body * bank.yz;
    }
    float top = z + deep * keep + fill + billow;
    vec2 round_slope = vec2(0.0);
    if (mine_on && on_hi && keep < 0.999)
    {
        float e = 0.04;
        float gx = idSnowBaseAt(xy + vec2(e, 0.0)).z - idSnowBaseAt(xy - vec2(e, 0.0)).z;
        float gy = idSnowBaseAt(xy + vec2(0.0, e)).z - idSnowBaseAt(xy - vec2(0.0, e)).z;
        vec2 way = vec2(gx, gy) / max(length(vec2(gx, gy)), 1.0e-4);
        round_slope = -way * idSnowShoulder(max(inset, 0.0), clamp(1.6 * deep, 0.08, ID_SNOW_BASE_NEAR * 0.95)).y * deep * open;
    }
    vec3 nrm = normalize(vec3(-tilt + round_slope - billow_slope, 1.0));
    float lift = 0.008;
    if (on_terrain.y > 0.5)
    {
        float rim = pillow.w;
        float sag = rim < -1.0e8 ? 0.0 : clamp(z - rim * 0.25, 0.0, 0.3);
        lift += smoothstep(0.0, 0.06, deep * body)
            * (max(idRainTerrainBend(xy, z), 0.0) + sag + clamp((distance(vec3(xy, z), cam) - 15.0) * 0.004, 0.0, 0.1));
    }
    float dip = 0.0;
    if (id_snow_trail.z > 0.0 && deep * body > 0.03)
    {
        dip = max(top - z, 0.0) * 0.9 * 0.85 * bank.w;
    }
    vary_base = z;
    vary_ground = ground;
    vary_n = nrm;
    vary_dip = dip;
    vary_stand = top + lift - z;
    vary_lies = lying;
    vary_world = vec3(xy, top + lift - dip);
    gl_Position = id_snow_deep_proj * (id_snow_deep_view * vec4(vary_world, 1.0));
    vary_valid = (edge || under) ? (high ? 4.0 : 3.0) : 1.0;
}
