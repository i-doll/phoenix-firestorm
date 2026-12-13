/**
 * @file class1/deferred/idRainWetF.glsl
 * @brief <ID> Weather: wet ground, puddles and lying snow written into the G-buffer (Aurora env.wgsl fs_rain_wet_g,
 * rain_wet_surface, snow_cover_unfogged).
 *
 * Part of Five's custom Firestorm fork.
 */

/*[EXTRA_CODE_HERE]*/

out vec4 frag_data[3];

uniform sampler2D diffuseRect;      // copies of G-buffer attachments 0-2
uniform sampler2D specularRect;
uniform sampler2D normalMap;
uniform sampler2D depthMap;
uniform mat4 id_wet_inv_proj;       // clip -> eye, jittered, for the depth buffer's convention
uniform mat4 id_wet_view_to_agent;
uniform vec4 id_wet_cam;            // xyz camera (agent), w water height
uniform vec2 id_wet_anchor;         // agent xy the ground's patterns are laid from
uniform vec4 id_wet_screen;         // w, h, 1/w, 1/h
uniform vec4 id_wet_look;           // x puddles on, y distance (m), z liquid thickness, w debug view
uniform vec4 id_wet_tint;           // rain tint, linear rgb, a opacity
uniform sampler2D id_wet_map;       // idWeatherUtil.glsl
uniform vec4 id_wet_rect;
uniform vec4 id_wet_time;

vec2 octEncode(vec3 n);
vec3 octDecode(vec2 f);
float unpackRoughness(vec2 p);
vec4 packORM(vec3 orm);
vec3 srgb_to_linear(vec3 cs);
vec3 linear_to_srgb(vec3 cl);
bool isFarDepth(float d);
float ndcZFromScreenDepth(float d);

float idRainWetMemory(vec3 agent);
float idRainShelteredSlanted(vec3 agent_pos);
float idSheltered(vec3 agent_pos);
bool idRainSnowing();
bool idRainPuddlesFrozen();
float idRainTerrain(vec2 agent_xy);
vec2 idRainTerrainShape(vec2 agent_xy, float h);
float idWaterFxNoise(vec2 p);
float idSnowNoise(vec2 p);
vec2 idRainWaterChurn(vec2 xy, float time, float heavy, float footprint);
bool idSnowHidden();
float idSnowLying(vec3 agent, vec3 cam);
float idRainTerrainBend(vec2 xy, float terrain);
vec3 idRainTerrainNormal(vec2 xy);
float idSnowPillow(vec2 xy);
float idShelterHeight(vec2 agent_xy);

uniform vec4 id_wet_cover;
uniform vec4 id_snow_far;              // x snow distance (0: no snow), y 1 with the detail textures
uniform vec3 id_snow_sun;              // the light that shades the scene, agent space
uniform vec4 id_rain_tint_snow;        // linear rgb, a opacity
uniform sampler2D id_snow_detail_map;  // rgb normal, a height
uniform sampler2D id_snow_color_map;   // rgb colour, a roughness
uniform sampler2D id_snow_rough_map;   // rgb normal, a height, of snow broken up by prints
uniform sampler2D id_snow_trail_map;   // r how deep the snow is pressed, g the snow pushed aside
uniform vec4 id_snow_trail;            // xy map corner (agent), z extent (0 = no trail), w fallen now
uniform float id_snow_trail_kept;      // how much of the map's depth is kept since it was drawn
uniform vec2 id_sand_level;            // x how much sand blows 0..1, y the gust 0..1
uniform vec4 id_rain_wind;             // zw wind now (m/s)
uniform sampler2D id_avatar_snow_map;  // one row per snowy avatar
uniform vec4 id_avatar_snow;           // x rows
uniform vec4 id_avatar_snow_tint;      // linear rgb, a opacity

const float ID_SNOW_TILE = 1.6;
const float ID_SNOW_GRAIN_TILE = 0.21;
const float ID_SNOW_ROUGH_TILE = 0.9;
const float ID_SNOW_TEXELS = 512.0;

const vec3 ID_WET_LUM = vec3(0.2126, 0.7152, 0.0722);

ivec2 idWetPixel(vec2 uv)
{
    return clamp(ivec2(uv * id_wet_screen.xy), ivec2(0), ivec2(id_wet_screen.xy) - 1);
}

float idWetDepth(vec2 uv)
{
    return texelFetch(depthMap, idWetPixel(uv), 0).r;
}

vec3 idWetAgent(vec2 uv, float depth)
{
    vec4 eye = id_wet_inv_proj * vec4(uv * 2.0 - 1.0, ndcZFromScreenDepth(depth), 1.0);
    eye /= eye.w;
    return (id_wet_view_to_agent * vec4(eye.xyz, 1.0)).xyz;
}

vec3 idWetAgentAt(vec2 uv)
{
    return idWetAgent(uv, idWetDepth(uv));
}

bool idWetSurface(float flag)
{
    return GET_GBUFFER_FLAG(flag, GBUFFER_FLAG_HAS_ATMOS) || GET_GBUFFER_FLAG(flag, GBUFFER_FLAG_HAS_PBR);
}

bool idWetOffPlane(vec3 agent, vec3 n, vec3 p)
{
    vec3 d = p - agent;
    return abs(dot(d, n)) > 0.03 + 0.08 * length(d);
}

bool idWetOffGround(vec3 agent, vec3 p)
{
    return abs(p.z - agent.z) > 0.25 * length(p.xy - agent.xy) + 0.02;
}

vec3 idWetFacing(vec3 n, vec3 p)
{
    return dot(n, id_wet_cam.xyz - p) < 0.0 ? -n : n;
}

// The facing from the depth: the nearer neighbour on each axis
vec3 idWetDepthNormal(vec2 uv, vec3 agent)
{
    vec2 px = id_wet_screen.zw;
    vec3 r0 = idWetAgentAt(uv + vec2(px.x, 0.0)) - agent;
    vec3 l0 = agent - idWetAgentAt(uv - vec2(px.x, 0.0));
    vec3 d0 = idWetAgentAt(uv + vec2(0.0, px.y)) - agent;
    vec3 u0 = agent - idWetAgentAt(uv - vec2(0.0, px.y));
    vec3 dx = dot(r0, r0) < dot(l0, l0) ? r0 : l0;
    vec3 dy = dot(d0, d0) < dot(u0, u0) ? d0 : u0;
    return idWetFacing(normalize(cross(dx, dy)), agent);
}

// xyz the facing over about 30 cm, w how much higher the point is than around it; w 1e3 where it is not smooth
vec4 idWetAreaShape(vec2 uv, vec3 agent, float dist)
{
    float r = clamp(0.3 * id_wet_screen.y / (1.15 * max(dist, 0.5)), 2.0, 40.0);
    vec2 o = r * id_wet_screen.zw;
    vec3 pr = idWetAgentAt(uv + vec2(o.x, 0.0));
    vec3 pl = idWetAgentAt(uv - vec2(o.x, 0.0));
    vec3 pd = idWetAgentAt(uv + vec2(0.0, o.y));
    vec3 pu = idWetAgentAt(uv - vec2(0.0, o.y));
    vec3 n0 = idWetDepthNormal(uv, agent);
    bool br = idWetOffGround(agent, pr) || idWetOffPlane(agent, n0, pr);
    bool bl = idWetOffGround(agent, pl) || idWetOffPlane(agent, n0, pl);
    bool bd = idWetOffGround(agent, pd) || idWetOffPlane(agent, n0, pd);
    bool bu = idWetOffGround(agent, pu) || idWetOffPlane(agent, n0, pu);
    float zr = abs(pr.z - agent.z);
    float zl = abs(pl.z - agent.z);
    float zd = abs(pd.z - agent.z);
    float zu = abs(pu.z - agent.z);
    if (!br && !bl)
    {
        br = zr > zl * 2.0 + 0.02;
        bl = zl > zr * 2.0 + 0.02;
    }
    if (!bd && !bu)
    {
        bd = zd > zu * 2.0 + 0.02;
        bu = zu > zd * 2.0 + 0.02;
    }
    if ((br && bl) || (bd && bu))
    {
        return vec4(0.0, 0.0, 1.0, 1.0e3);
    }
    if (br) { pr = agent * 2.0 - pl; }
    if (bl) { pl = agent * 2.0 - pr; }
    if (bd) { pd = agent * 2.0 - pu; }
    if (bu) { pu = agent * 2.0 - pd; }
    vec3 n = idWetFacing(normalize(cross(pr - pl, pd - pu)), agent);
    return vec4(n, agent.z - (pr.z + pl.z + pd.z + pu.z) * 0.25);
}

// The median of the upward facing at the point and at eight points around it
float idWetBuildLevel(vec2 uv, vec3 agent, vec3 n, float dist)
{
    float r = clamp(0.3 * id_wet_screen.y / (1.15 * max(dist, 0.5)), 2.0, 40.0);
    float zs[9];
    zs[0] = n.z;
    int count = 1;
    for (int k = 0; k < 8; ++k)
    {
        float a = float(k) * 0.7853982;
        float reach = (k & 1) == 1 ? r * 0.5 : r;
        vec2 at = uv + vec2(cos(a), sin(a)) * reach * id_wet_screen.zw;
        float d = idWetDepth(at);
        if (isFarDepth(d))
        {
            continue;
        }
        vec3 p = idWetAgent(at, d);
        if (idWetOffGround(agent, p))
        {
            continue;
        }
        vec4 g = texelFetch(normalMap, idWetPixel(at), 0);
        if (!idWetSurface(g.a))
        {
            continue;
        }
        vec3 gn = idWetFacing(mat3(id_wet_view_to_agent) * octDecode(g.xy), p);
        int j = count;
        while (j > 0 && zs[j - 1] > gn.z)
        {
            zs[j] = zs[j - 1];
            --j;
        }
        zs[j] = gn.z;
        ++count;
    }
    return zs[count / 2];
}

// Yellow outside the memory, red assumed open, green wet, blue sheltered or snow lying (a double cover is full blue); brighter, the wetter
vec4 idWetDebugColor(vec3 agent)
{
    float extent = id_wet_rect.z;
    int size = textureSize(id_wet_map, 0).x;
    vec2 pos = (agent.xy - id_wet_rect.xy) / max(extent, 1e-3) * float(size);
    if (extent <= 0.0 || any(lessThan(pos, vec2(0.0))) || any(greaterThanEqual(pos, vec2(float(size)))))
    {
        return vec4(0.6, 0.6, 0.0, 0.6);
    }
    vec4 s = texelFetch(id_wet_map, ivec2(pos), 0);
    if (s.x < -1.0e8)
    {
        return vec4(0.7, 0.0, 0.0, 0.6) * (0.4 + 0.6 * s.y);
    }
    float open = smoothstep(-0.3, -0.05, agent.z - s.x);
    vec3 color = vec3(0.0, open, 1.0 - open) * (0.3 + 0.7 * s.y) * 0.6;
    color.b = max(color.b, clamp(s.z * 0.5, 0.0, 1.0));
    return vec4(color, 0.6);
}

// x how far the snow is pressed down, yz its tilt
vec3 idSnowPressed(vec2 xy)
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
    float ll = textureLod(id_snow_trail_map, uv + vec2(-o, -o), 0.0).r;
    float rl = textureLod(id_snow_trail_map, uv + vec2(o, -o), 0.0).r;
    float lh = textureLod(id_snow_trail_map, uv + vec2(-o, o), 0.0).r;
    float rh = textureLod(id_snow_trail_map, uv + vec2(o, o), 0.0).r;
    float per = 0.03125 * size / extent / 3.0;
    return vec3((ll + rl + lh + rh) * 0.25, (rl + rh - ll - lh) * per, (lh + rh - ll - rl) * per) * id_snow_trail_kept;
}

struct IDSnowLies
{
    float lying;
    float slope;
    vec3 up_n;
};

IDSnowLies idSnowLies(vec3 lies_at, vec3 n)
{
    IDSnowLies lies = IDSnowLies(0.0, 0.0, n);
    float depth = idSnowLying(lies_at + n * 0.05, id_wet_cam.xyz);
    if (depth <= 0.002)
    {
        return lies;
    }
    float facing = n.z;
    float terrain = idRainTerrain(lies_at.xy);
    if (terrain > -1.0e8 && abs(lies_at.z - terrain) < 0.1 + max(idRainTerrainBend(lies_at.xy, terrain), 0.0))
    {
        vec3 tn = idRainTerrainNormal(lies_at.xy);
        if (tn.z > 0.0 && abs(dot(n, tn)) > 0.8)
        {
            facing = tn.z;
            if (dot(n, tn) < 0.5)
            {
                lies.up_n = tn;
            }
        }
    }
    lies.slope = smoothstep(0.55, 0.85, facing);
    lies.lying = depth * lies.slope;
    return lies;
}

float idSnowCovers(float lying, float pressed, vec2 q, float dist, bool detail)
{
    float far = id_snow_far.x;
    float patches = idSnowNoise(q * 2.3) * 0.65 + idSnowNoise(q * 9.1) * 0.35;
    float lumps_fixed = detail ? textureLod(id_snow_detail_map, q / ID_SNOW_TILE, 4.0).a : 0.5;
    float gathered = (lying * 1.3 + (0.5 - lumps_fixed) * 0.45 * (1.0 - lying)) * (1.0 - pressed * (1.0 - lying) * 0.85);
    float cover = max(smoothstep(patches * 0.9, patches * 0.9 + 0.25, gathered), smoothstep(0.4, 0.65, lying));
    return cover * (1.0 - smoothstep(far * 0.8, far, dist));
}

// rgb the snow's albedo (linear), a how much of the surface it covers; sn its normal (agent space)
vec4 idSnowCover(vec3 agent, vec3 n, vec2 q, float dist, out vec3 sn)
{
    sn = n;
    IDSnowLies lies = idSnowLies(agent, n);
    float slope = lies.slope;
    float lying = lies.lying;
    if (lying <= 0.002)
    {
        return vec4(0.0);
    }
    vec3 up_n = lies.up_n;
    bool detail = id_snow_far.y > 0.5;
    sn = up_n;
    float trough = 0.0;
    float height = 0.5;
    float along = max(abs(dot(normalize(id_wet_cam.xyz - agent), n)), 0.08);
    float footprint = dist * 1.15 * id_wet_screen.w / along;
    float lod = max(log2(footprint / (ID_SNOW_TILE / ID_SNOW_TEXELS)), 0.0);
    if (detail)
    {
        vec4 t = textureLod(id_snow_detail_map, q / ID_SNOW_TILE, lod);
        vec3 tn = t.xyz * 2.0 - vec3(1.0);
        height = t.w;
        sn = normalize(sn + vec3(tn.xy * 0.35, 0.0));
        float r0 = idSnowPillow(q);
        float rx = idSnowPillow(q + vec2(0.03, 0.0));
        float ry = idSnowPillow(q + vec2(0.0, 0.03));
        float rolls = 1.0 - smoothstep(25.0, 50.0, dist);
        vec2 roll = vec2(rx - r0, ry - r0) / 0.03 * 0.05 * rolls;
        sn = normalize(sn - vec3(roll, 0.0));
        trough = clamp((0.8 - r0) * 1.5, 0.0, 1.0) * rolls;
    }
    if (detail && dist < 9.0)
    {
        vec2 turned = vec2(q.x * 0.8 - q.y * 0.6, q.x * 0.6 + q.y * 0.8);
        float grain_lod = max(log2(footprint / (ID_SNOW_GRAIN_TILE / ID_SNOW_TEXELS)), 0.0);
        float near = (1.0 - smoothstep(3.0, 9.0, dist)) * (1.0 - smoothstep(5.0, 7.5, grain_lod));
        if (near > 0.0)
        {
            vec4 gt = textureLod(id_snow_detail_map, turned / ID_SNOW_GRAIN_TILE, grain_lod);
            vec3 gn = gt.xyz * 2.0 - vec3(1.0);
            sn = normalize(sn + vec3(gn.xy * 0.3 * near, 0.0));
            height = mix(height, height * (0.7 + 0.6 * gt.w), near);
        }
    }
    vec3 print = idSnowPressed(agent.xy);
    float pressed = print.x * slope;
    if (pressed > 0.001)
    {
        sn = normalize(sn + vec3(print.yz * 10.0 * min(lying, 1.0), 0.0));
        height = mix(height, 0.0, pressed * 0.6);
    }
    if (detail && id_snow_trail.z > 0.0 && dist < 45.0)
    {
        vec2 tuv = (agent.xy - id_snow_trail.xy) / id_snow_trail.z;
        if (all(greaterThanEqual(tuv, vec2(0.0))) && all(lessThanEqual(tuv, vec2(1.0))))
        {
            float pushed = textureLod(id_snow_trail_map, tuv, 0.0).g * id_snow_trail_kept;
            float much = clamp(max(pushed * 2.2, pressed * 1.8), 0.0, 1.0) * min(lying, 1.0) * (1.0 - smoothstep(25.0, 45.0, dist));
            if (much > 0.01)
            {
                float rough_lod = max(log2(footprint / (ID_SNOW_ROUGH_TILE / ID_SNOW_TEXELS)), 0.0);
                vec4 rt = textureLod(id_snow_rough_map, q / ID_SNOW_ROUGH_TILE, rough_lod);
                vec3 bump = vec3(rt.xy * 2.0 - vec2(1.0), 0.0);
                float wall = smoothstep(0.6, 1.8, length(print.yz) * 10.0 * min(lying, 1.0)) * smoothstep(0.02, 0.15, pressed);
                if (wall > 0.01)
                {
                    vec4 by_x = textureLod(id_snow_rough_map, vec2(q.y, agent.z) / ID_SNOW_ROUGH_TILE, rough_lod);
                    vec4 by_y = textureLod(id_snow_rough_map, vec2(q.x, agent.z) / ID_SNOW_ROUGH_TILE, rough_lod);
                    float k = print.y * print.y / max(dot(print.yz, print.yz), 1e-8);
                    vec2 bx = by_x.xy * 2.0 - vec2(1.0);
                    vec2 by = by_y.xy * 2.0 - vec2(1.0);
                    vec3 side = mix(vec3(by.x, 0.0, by.y), vec3(0.0, bx.x, bx.y), k);
                    bump = mix(bump, side, wall);
                    rt = mix(rt, mix(by_y, by_x, k), wall);
                }
                float on = smoothstep(0.0, 0.3, much - (1.0 - rt.w) * 0.35);
                sn = normalize(sn + bump * mix(1.8, 0.8, smoothstep(0.05, 0.4, pressed)) * on);
                height = mix(height, rt.w, on * 0.8);
            }
        }
    }
    float low_sun = 1.0 - smoothstep(0.1, 0.5, id_snow_sun.z);
    sn = normalize(mix(sn, up_n, mix(0.55, 0.25, smoothstep(0.05, 0.4, pressed)) * low_sun));
    float cover = idSnowCovers(lying, pressed, q, dist, detail);
    if (cover <= 0.002)
    {
        sn = n;
        return vec4(0.0);
    }
    float cavity = (0.93 + 0.07 * height) * (1.0 - 0.16 * trough) * (1.0 - 0.4 * pressed);
    vec3 albedo = vec3(1.0);
    if (detail)
    {
        vec4 cr = textureLod(id_snow_color_map, q / ID_SNOW_TILE, lod);
        albedo = mix(vec3(1.0), clamp(cr.rgb / 0.93, vec3(0.6), vec3(1.15)), 0.4);
    }
    vec4 tint = id_rain_tint_snow;
    float hollow = min(cavity / 0.93, 1.0);
    vec3 base = vec3(0.92) * albedo * cavity * tint.rgb * pow(vec3(hollow), vec3(0.5, 0.15, -0.2));
    return vec4(base, cover * min(tint.a, 1.0));
}

const vec3 ID_SAND_COLOUR = vec3(0.62, 0.49, 0.32);
const float ID_SAND_REACH = 40.0;

// Wisps of blowing sand running downwind over level open ground (Aurora sand_snakes): its albedo's alpha
float idSandSnakes(vec3 agent, vec3 n, vec2 q, float dist)
{
    float sand = id_sand_level.x;
    vec2 w = id_rain_wind.zw;
    float speed = length(w);
    if (sand <= 0.0 || speed < 1.0 || n.z < 0.7 || dist > ID_SAND_REACH || idSheltered(agent + n * 0.05) > 0.5)
    {
        return 0.0;
    }
    vec2 dir = w / speed;
    float t = id_wet_time.x;
    float along = dot(q, dir);
    float across = dot(q, vec2(-dir.y, dir.x));
    float wave = across * 1.1 + 0.6 * sin(along * 0.25);
    float flow = along * 0.18 - t * speed * 0.0225;
    float a = idSnowNoise(vec2(flow, wave));
    float b = idSnowNoise(vec2(flow * 1.7 + 3.0, wave * 1.6 + 7.0));
    float wisp = smoothstep(0.55, 0.95, a * 0.75 + b * 0.25);
    float footprint = dist * 1.15 * id_wet_screen.w / max(abs(dot(normalize(id_wet_cam.xyz - agent), n)), 0.1);
    float alpha = wisp * sand * (0.5 + 0.5 * id_sand_level.y) * 0.6 * (1.0 - smoothstep(18.0, 32.0, dist))
        * (1.0 - smoothstep(0.15, 0.4, footprint));
    return alpha < 0.003 ? 0.0 : alpha;
}

const int ID_AV_REGIONS = 19;
const int ID_AV_VOLUMES = 24;
const int ID_AV_REGION_OF[24] = int[24](0, 0, 1, 1, 2, 2, 2, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18);

vec4 idAvatarSnowTexel(int row, int t)
{
    return texelFetch(id_avatar_snow_map, ivec2(t, row), 0);
}

bool idAvatarSnowFind(vec3 agent, vec3 n_raw, out int row, out int r1, out float d1, out int r2, out float d2)
{
    row = -1;
    r1 = -1;
    d1 = 1.0e9;
    r2 = -1;
    d2 = 1.0e9;
    int rows = int(id_avatar_snow.x + 0.5);
    for (int i = 0; i < rows; ++i)
    {
        vec3 lo = idAvatarSnowTexel(i, 0).xyz;
        vec3 hi = idAvatarSnowTexel(i, 1).xyz;
        if (any(lessThan(agent, lo)) || any(greaterThan(agent, hi)))
        {
            continue;
        }
        int b1r = -1;
        float b1 = 1.0e9;
        int b2r = -1;
        float b2 = 1.0e9;
        for (int v = 0; v < ID_AV_VOLUMES; ++v)
        {
            int t = 2 + ID_AV_REGIONS * 5 + 3 * v;
            vec4 a = idAvatarSnowTexel(i, t);
            vec4 b = idAvatarSnowTexel(i, t + 1);
            vec4 c = idAvatarSnowTexel(i, t + 2);
            float d = length(vec3(dot(a.xyz, agent) + a.w, dot(b.xyz, agent) + b.w, dot(c.xyz, agent) + c.w));
            int r = ID_AV_REGION_OF[v];
            if (d < b1)
            {
                if (r != b1r)
                {
                    b2 = b1;
                    b2r = b1r;
                }
                b1 = d;
                b1r = r;
            }
            else if (r != b1r && d < b2)
            {
                b2 = d;
                b2r = r;
            }
        }
        if (b1 < d1)
        {
            row = i;
            r1 = b1r;
            d1 = b1;
            r2 = b2r;
            d2 = b2;
        }
    }
    if (d1 > 1.0)
    {
        return false;
    }
    return !(n_raw.z > 0.7 && abs(agent.z - idShelterHeight(agent.xy)) <= 0.04);
}

uint idAvHash(ivec3 p)
{
    uint h = (uint(p.x) * 73856093u) ^ (uint(p.y) * 19349663u) ^ (uint(p.z) * 83492791u);
    h = (h ^ (h >> 16u)) * 0x7feb352du;
    h = (h ^ (h >> 15u)) * 0x846ca68bu;
    return h ^ (h >> 16u);
}

float idAvRand(uint h)
{
    return float(h & 0xffffffu) / 16777215.0;
}

vec4 idAvNoise3(vec3 p)
{
    ivec3 i = ivec3(floor(p));
    vec3 f = fract(p);
    vec3 u = f * f * (3.0 - 2.0 * f);
    vec3 du = 6.0 * f * (1.0 - f);
    float a = idAvRand(idAvHash(i));
    float b = idAvRand(idAvHash(i + ivec3(1, 0, 0)));
    float c = idAvRand(idAvHash(i + ivec3(0, 1, 0)));
    float d = idAvRand(idAvHash(i + ivec3(1, 1, 0)));
    float e = idAvRand(idAvHash(i + ivec3(0, 0, 1)));
    float g = idAvRand(idAvHash(i + ivec3(1, 0, 1)));
    float h = idAvRand(idAvHash(i + ivec3(0, 1, 1)));
    float o = idAvRand(idAvHash(i + ivec3(1, 1, 1)));
    float k1 = b - a;
    float k2 = c - a;
    float k3 = e - a;
    float k4 = a - b - c + d;
    float k5 = a - c - e + h;
    float k6 = a - b - e + g;
    float k7 = -a + b + c - d + e - g - h + o;
    float v = a + k1 * u.x + k2 * u.y + k3 * u.z + k4 * u.x * u.y + k5 * u.y * u.z + k6 * u.z * u.x + k7 * u.x * u.y * u.z;
    vec3 grad = du * vec3(
        k1 + k4 * u.y + k6 * u.z + k7 * u.y * u.z,
        k2 + k5 * u.z + k4 * u.x + k7 * u.z * u.x,
        k3 + k6 * u.x + k5 * u.y + k7 * u.x * u.y);
    return vec4(grad, v);
}

float idAvatarSnowAmount(int row, int r, vec3 n)
{
    int t = 2 + 5 * r;
    vec3 nl = vec3(dot(n, idAvatarSnowTexel(row, t).xyz), dot(n, idAvatarSnowTexel(row, t + 1).xyz), dot(n, idAvatarSnowTexel(row, t + 2).xyz));
    vec4 s0 = idAvatarSnowTexel(row, t + 3);
    vec4 s1 = idAvatarSnowTexel(row, t + 4);
    vec3 picked = vec3(nl.x >= 0.0 ? s0.x : s0.y, nl.y >= 0.0 ? s0.z : s0.w, nl.z >= 0.0 ? s1.x : s1.y);
    vec3 n2 = nl * nl;
    return dot(n2, picked) / max(n2.x + n2.y + n2.z, 1e-6);
}

vec3 idAvatarSnowLocal(int row, int r, vec3 p)
{
    int t = 2 + 5 * r;
    vec4 x = idAvatarSnowTexel(row, t);
    vec4 y = idAvatarSnowTexel(row, t + 1);
    vec4 z = idAvatarSnowTexel(row, t + 2);
    vec3 d = p - vec3(x.w, y.w, z.w);
    return vec3(dot(d, x.xyz), dot(d, y.xyz), dot(d, z.xyz));
}

float idAvatarSnowJoint(float d1, int r2, float d2)
{
    return (r2 < 0 || d2 > 1.0) ? 1.0 : smoothstep(0.0, 0.3, d2 - d1);
}

float idAvatarSnowPatches(vec3 pl)
{
    return 0.5 + (idAvNoise3(pl * 5.0).w * 0.7 + idAvNoise3(pl * 13.0 + vec3(3.1, 7.7, 1.3)).w * 0.3 - 0.5) * 0.6;
}

float idAvatarSnowCover(vec3 agent, vec3 n_raw, float dist, int row, int r1, float d1, int r2, float d2, out vec3 white, out vec3 sn)
{
    white = vec3(1.0);
    sn = n_raw;
    vec3 view = normalize(id_wet_cam.xyz - agent);
    if (dot(n_raw, view) < -0.1)
    {
        return 0.0;
    }
    float joint = idAvatarSnowJoint(d1, r2, d2);
    float a1 = idAvatarSnowAmount(row, r1, n_raw);
    vec3 pl = idAvatarSnowLocal(row, r1, agent);
    float patches = idAvatarSnowPatches(pl);
    float amount = a1;
    if (joint < 1.0)
    {
        amount = mix(0.5 * (a1 + idAvatarSnowAmount(row, r2, n_raw)), a1, joint);
        patches = mix(0.5 * (patches + idAvatarSnowPatches(idAvatarSnowLocal(row, r2, agent))), patches, joint);
    }
    if (amount <= 0.001)
    {
        return 0.0;
    }
    float level = amount * 1.25 - patches * 0.8;
    float core = smoothstep(0.0, 0.3, level);
    float reach = clamp((level + 0.25) / 0.4, 0.0, 1.0);
    float grain = idAvNoise3(pl * 45.0 + vec3(11.0, 5.0, 2.0)).w;
    float rez = 1.41 * dist * 1.15 * id_wet_screen.w / max(abs(dot(n_raw, view)), 0.25);
    float fine = 1.0 - smoothstep(0.5, 1.5, rez * 45.0);
    float dust = mix(reach * 0.45, smoothstep(grain - 0.06, grain + 0.06, reach * 0.85) * 0.85, fine);
    vec4 tint = id_avatar_snow_tint;
    float cover = max(core, dust) * min(tint.a, 1.0);
    if (cover <= 0.0)
    {
        return 0.0;
    }
    vec4 lump = idAvNoise3(pl * 18.0);
    vec3 slope = lump.xyz * 18.0 * 0.0007 * core;
    int t = 2 + 5 * r1;
    vec3 g = idAvatarSnowTexel(row, t).xyz * slope.x + idAvatarSnowTexel(row, t + 1).xyz * slope.y + idAvatarSnowTexel(row, t + 2).xyz * slope.z;
    sn = normalize(n_raw - (g - n_raw * dot(n_raw, g)));
    white = vec3(0.92, 0.94, 0.97) * (0.985 + 0.015 * lump.w) * tint.rgb;
    return cover;
}

void main()
{
    ivec2 pixel = ivec2(gl_FragCoord.xy);
    vec2 uv = gl_FragCoord.xy * id_wet_screen.zw;
    float depth = texelFetch(depthMap, pixel, 0).r;
    if (isFarDepth(depth))
    {
        discard;
    }
    vec4 norm = texelFetch(normalMap, pixel, 0);
    if (!idWetSurface(norm.a))
    {
        discard;
    }
    vec3 agent = idWetAgent(uv, depth);
    if (agent.z < id_wet_cam.w)
    {
        discard;
    }

    vec4 albedo = texelFetch(diffuseRect, pixel, 0);
    vec4 spec = texelFetch(specularRect, pixel, 0);
    bool pbr = GET_GBUFFER_FLAG(norm.a, GBUFFER_FLAG_HAS_PBR);
    vec3 base = pbr ? albedo.rgb : srgb_to_linear(albedo.rgb);
    vec3 n_raw = mat3(id_wet_view_to_agent) * octDecode(norm.xy);

    if (id_wet_look.w > 0.5)
    {
        vec4 dbg = idWetDebugColor(agent);
        vec3 shown = dbg.rgb + base * (1.0 - dbg.a);
        int row;
        int r1;
        int r2;
        float d1;
        float d2;
        if (idAvatarSnowFind(agent, n_raw, row, r1, d1, r2, d2))
        {
            vec3 hue = 0.5 + 0.5 * cos(6.2832 * (float(r1) / 19.0 + vec3(0.0, 0.33, 0.67)));
            float joint = idAvatarSnowJoint(d1, r2, d2);
            float amount = idAvatarSnowAmount(row, r1, n_raw);
            amount = joint < 1.0 ? mix(0.5 * (amount + idAvatarSnowAmount(row, r2, n_raw)), amount, joint) : amount;
            shown = hue * (0.3 + 0.7 * clamp(amount, 0.0, 1.0));
        }
        frag_data[0] = vec4(pbr ? shown : linear_to_srgb(shown), albedo.a);
        frag_data[1] = spec;
        frag_data[2] = norm;
        return;
    }

    vec3 cam = id_wet_cam.xyz;
    float dist = distance(agent, cam);
    float far = id_wet_look.y;
    float snow_far = id_snow_far.x;
    bool snow_on = snow_far > 0.0 && !idSnowHidden() && (id_wet_cover.x > 0.0 || id_wet_cover.y > 0.0) && dist <= snow_far;
    bool sand_on = id_sand_level.x > 0.0 && dist <= ID_SAND_REACH;
    int av_row;
    int av_r1;
    int av_r2;
    float av_d1;
    float av_d2;
    bool on_avatar = idAvatarSnowFind(agent, n_raw, av_row, av_r1, av_d1, av_r2, av_d2);
    if (on_avatar)
    {
        snow_on = false;
        sand_on = false;
    }
    if (dist > far && !snow_on && !sand_on && !on_avatar)
    {
        discard;
    }

    float heavy = id_wet_rect.w;
    vec3 n = idWetFacing(n_raw, agent);
    snow_on = snow_on && n.z > -0.1;
    float reach = 0.0;
    float open = 0.0;
    float level = 0.0;
    if (dist <= far && heavy > 0.0 && n.z + 0.1 >= 0.5)
    {
        open = idRainWetMemory(agent + n * 0.05);
        if (open < 0.0)
        {
            open = (1.0 - idRainShelteredSlanted(agent + n * 0.08)) * step(1e-4, id_wet_time.y);
        }
        if (open >= 0.01)
        {
            level = min(idWetBuildLevel(uv, agent, n, dist), n.z + 0.1);
            float up = smoothstep(0.5, 0.85, level);
            reach = up * open * (1.0 - smoothstep(far * 0.75, far, dist));
        }
    }
    if (reach < 0.01 && !snow_on && !sand_on && !on_avatar)
    {
        discard;
    }

    float rough = pbr ? unpackRoughness(spec.ga) : 1.0 - spec.a;
    float metal = pbr ? spec.b : 0.0;
    vec2 q = agent.xy - id_wet_anchor;
    float env = norm.b;
    float wisps = sand_on ? idSandSnakes(agent, n, q, dist) : 0.0;
    vec3 spec_lin = pbr ? vec3(0.0) : srgb_to_linear(spec.rgb);

    float a = 0.0;
    float puddle = 0.0;
    vec3 wet_base = base;
    float wet_rough = rough;
    float wet_metal = metal;
    vec3 wet_n = n;
    float wet_env = env;
    vec3 wet_spec = spec_lin;
    if (reach >= 0.01)
    {
        float liquid = id_wet_time.y;
        float porosity = clamp((rough - 0.15) / 0.7, 0.0, 1.0) * (1.0 - metal);
        vec3 view = normalize(cam - agent);
        vec4 tint = id_wet_tint;
        float thick = id_wet_look.z;

        float shape = idWaterFxNoise(q * 0.16) * 0.7 + idWaterFxNoise(q * 0.55) * 0.3;
        float inside = 0.0;
        bool frozen = idRainPuddlesFrozen();
        bool puddles_on = idRainSnowing() ? frozen : id_wet_look.x > 0.5;
        if (puddles_on)
        {
            float pool_level = mix(0.78, 0.53, sqrt(heavy));
            float terrain = idRainTerrain(agent.xy);
            if (terrain > -1.0e8 && abs(agent.z - terrain) < 0.12)
            {
                vec2 ts = idRainTerrainShape(agent.xy, terrain);
                float flat_ground = 1.0 - smoothstep(0.12, 0.25, ts.y);
                inside = shape + clamp(ts.x * 5.0, -0.3, 0.3) - pool_level;
                puddle = smoothstep(0.0, 0.05, inside) * flat_ground;
            }
            else if (level > 0.985)
            {
                vec4 area = idWetAreaShape(uv, agent, dist);
                float smooth_area = area.w < 100.0 ? 1.0 : 0.0;
                float dip = clamp(-area.w * 4.0, 0.0, 0.15);
                float flat_area = smoothstep(0.95, 0.98, area.z) * smooth_area * (1.0 - smoothstep(0.0, 0.02, area.w))
                    * smoothstep(0.985, 0.996, level);
                inside = shape + dip - pool_level;
                puddle = smoothstep(0.0, 0.05, inside) * flat_area;
            }
            puddle *= smoothstep(0.15, 0.4, open);
        }

        vec2 px = id_wet_screen.zw * 3.0;
        float around = 0.0;
        for (int k = 0; k < 4; ++k)
        {
            vec2 corner = vec2((k & 1) == 0 ? px.x : -px.x, k < 2 ? px.y : -px.y);
            vec3 c = texelFetch(diffuseRect, idWetPixel(uv + corner), 0).rgb;
            around += dot(pbr ? c : srgb_to_linear(c), ID_WET_LUM);
        }
        around *= 0.25;
        float luma = dot(base, ID_WET_LUM);
        float crack = smoothstep(0.05, 0.3, (around - luma) / max(around, 1e-3));
        float patches = idWaterFxNoise(q * 0.35 + vec2(17.0, 3.0));
        float soaked = clamp(heavy * 2.2 + crack * 0.6 + (patches - 0.5) * 0.5 - 0.15, 0.0, 1.0);

        vec3 darker = base * mix(1.0, mix(0.82, 0.5, porosity), soaked);
        vec3 stain = mix(vec3(1.0), tint.rgb, soaked * min(0.35 * tint.a + 0.5 * thick, 1.0));
        wet_base = max(mix(vec3(dot(darker, ID_WET_LUM)), darker, 1.0 + 0.3 * soaked), vec3(0.0)) * stain;
        float film = soaked * mix(0.35, 0.1, porosity) * mix(1.0, 0.3, thick);
        wet_rough = mix(rough, 0.05, clamp(film * 2.5, 0.0, 1.0));
        wet_spec = max(spec_lin, vec3(0.04 * soaked));

        if (puddle > 0.01)
        {
            float footprint = dist * 1.15 * id_wet_screen.w / max(abs(view.z), 0.05);
            vec3 pool_base;
            float pool_rough;
            vec3 pool_n;
            float pool_env;
            if (frozen)
            {
                float fine = 1.0 - smoothstep(0.004, 0.011, footprint);
                float fine_n = 1.0 - smoothstep(0.006, 0.016, footprint);
                vec2 qa = vec2(dot(q, vec2(0.809, 0.588)), dot(q, vec2(-0.588, 0.809)));
                vec2 qb = vec2(dot(q, vec2(-0.276, 0.961)), dot(q, vec2(-0.961, -0.276)));
                float streak = max(idSnowNoise(qa * vec2(7.0, 46.0)), idSnowNoise(qb * vec2(7.0, 46.0) + 13.0));
                float drifts = smoothstep(0.35, 0.85, idSnowNoise(qa * 0.6 + 4.0));
                float feather = mix(0.3, smoothstep(0.62, 0.97, streak), fine) * (0.25 + 0.75 * drifts);
                float rim = 1.0 - smoothstep(0.0, 0.14, inside);
                float frost = clamp(0.12 + rim * 0.75 + feather * (0.25 + 0.4 * rim), 0.0, 1.0);
                vec2 frost_n = vec2(idSnowNoise(q * 31.0) - 0.5, idSnowNoise(q * 29.0 + 7.0) - 0.5) * fine_n;
                pool_n = normalize(vec3(frost_n * 0.08 * (0.3 + frost), 1.0));
                pool_base = mix(base * 0.55 * vec3(0.9, 0.95, 1.0), vec3(0.8, 0.85, 0.9), frost * 0.8);
                pool_rough = mix(0.04, 0.5, frost * 0.8);
                pool_env = max(env, puddle * 0.6 * (1.0 - frost));
            }
            else
            {
                vec2 ripple = idRainWaterChurn(q, id_wet_time.x, liquid, footprint) * puddle * sqrt(liquid);
                pool_n = normalize(vec3(ripple * 0.06, 1.0));
                float peak = max(max(tint.r, tint.g), max(tint.b, 1e-3));
                vec3 hue = tint.rgb / peak;
                pool_base = mix(base * 0.3 * tint.rgb, hue * luma * mix(0.45, 0.9, sqrt(min(peak, 1.0))), thick);
                pool_rough = mix(0.02, 0.6, thick);
                pool_env = max(env, puddle * mix(1.0, 0.06, thick));
            }
            wet_base = mix(wet_base, pool_base, puddle);
            wet_rough = mix(wet_rough, pool_rough, puddle);
            wet_metal = mix(wet_metal, 0.0, puddle);
            wet_n = normalize(mix(n, pool_n, puddle));
            wet_env = pool_env;
            wet_spec = mix(wet_spec, max(wet_spec, vec3(0.02)), puddle);
        }

        a = reach * max(smoothstep(0.0, 0.15, heavy), puddle);
    }

    vec3 sn = n;
    vec4 snow = snow_on ? idSnowCover(agent, n, q, dist, sn) : vec4(0.0);
    float shown = snow.a;
    vec3 av_white = vec3(0.0);
    vec3 av_sn = n_raw;
    float av_cover = on_avatar ? idAvatarSnowCover(agent, n_raw, dist, av_row, av_r1, av_d1, av_r2, av_d2, av_white, av_sn) : 0.0;
    if (a <= 0.0 && shown <= 0.002 && wisps <= 0.0 && av_cover <= 0.0)
    {
        discard;
    }

    vec3 out_base = mix(mix(mix(mix(base, wet_base, a), snow.rgb, shown), ID_SAND_COLOUR, wisps), av_white, av_cover);
    float out_rough = mix(mix(mix(mix(rough, wet_rough, a), 0.85, shown), 0.85, wisps), 0.7, av_cover);
    float out_metal = mix(mix(mix(metal, wet_metal, a), 0.0, shown), 0.0, wisps) * (1.0 - av_cover);
    vec4 out_norm = norm;
    if (puddle > 0.01 || shown > 0.002 || av_cover > 0.0)
    {
        vec3 out_n = puddle > 0.01 ? normalize(mix(n, wet_n, a)) : (av_cover > 0.0 ? n_raw : n);
        out_n = normalize(mix(out_n, sn, shown));
        out_n = normalize(mix(out_n, av_sn, av_cover));
        out_norm.xy = octEncode(transpose(mat3(id_wet_view_to_agent)) * out_n);
    }

    if (pbr)
    {
        frag_data[0] = vec4(out_base, albedo.a);
        frag_data[1] = packORM(vec3(spec.r, out_rough, out_metal));
    }
    else
    {
        vec3 out_spec = mix(mix(mix(mix(spec_lin, wet_spec, a), vec3(0.0), shown), vec3(0.0), wisps), vec3(0.04, 0.04, 0.045), av_cover);
        frag_data[0] = vec4(linear_to_srgb(out_base), albedo.a * (1.0 - av_cover));
        frag_data[1] = vec4(linear_to_srgb(out_spec), 1.0 - out_rough);
        out_norm.b = mix(mix(mix(env, wet_env, a), 0.0, shown), 0.0, wisps) * (1.0 - av_cover);
    }
    frag_data[2] = out_norm;
}
