/**
 * @file class1/deferred/idSnowCoverF.glsl
 * @brief <ID> Weather: the lying snow's look, shared by the wet pass and deep snow (Aurora env.wgsl snow_lies,
 * snow_cover_unfogged).
 *
 * Part of Five's custom Firestorm fork.
 */

uniform vec4 id_snow_far;              // x snow distance (0: no snow), y 1 with the detail textures
uniform vec3 id_snow_sun;             // the light that shades the scene, agent space
uniform vec4 id_rain_tint_snow;        // linear rgb, a opacity
uniform sampler2D id_snow_detail_map;  // rgb normal, a height
uniform sampler2D id_snow_color_map;   // rgb colour, a roughness
uniform sampler2D id_snow_rough_map;   // rgb normal, a height, of snow broken up by prints
uniform sampler2D id_snow_trail_map;   // r how deep the snow is pressed, g the snow pushed aside, b the sole
uniform vec4 id_snow_trail;            // xy map corner (agent), z extent (0 = no trail), w fallen now
uniform float id_snow_trail_kept;      // how much of the map's depth is kept since it was drawn

const float ID_SNOW_TILE = 1.6;
const float ID_SNOW_GRAIN_TILE = 0.21;
const float ID_SNOW_ROUGH_TILE = 0.9;
const float ID_SNOW_TEXELS = 512.0;

float idSnowLying(vec3 agent, vec3 cam);
float idRainTerrain(vec2 agent_xy);
float idRainTerrainBend(vec2 xy, float terrain);
vec3 idRainTerrainNormal(vec2 xy);
float idSnowNoise(vec2 p);
float idSnowPillow(vec2 xy);
vec3 idSnowPressed(vec2 xy, float z);
float idSnowPressedSmooth(vec2 xy, float z);
float idSnowTrailNear(float sole, float z);

struct IDSnowLies
{
    float lying;
    float slope;
    vec3 up_n;
    vec3 lit_n;
};

IDSnowLies idSnowLies(vec3 lies_at, vec3 n, vec3 lit, float known, vec3 cam)
{
    IDSnowLies lies = IDSnowLies(0.0, 0.0, n, lit);
    float depth = known >= 0.0 ? known : idSnowLying(lies_at + n * 0.05, cam);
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
            if (dot(lit, tn) < 0.5)
            {
                lies.lit_n = tn;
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
vec4 idSnowCover(vec3 at, vec3 lies_at, vec3 n, vec3 lit, vec2 q, float dist, vec3 cam, float px,
                 float known, float shaped, float sunk, out vec3 sn)
{
    sn = n;
    IDSnowLies lies = idSnowLies(lies_at, n, lit, known, cam);
    float slope = lies.slope;
    float lying = lies.lying;
    if (lying <= 0.002)
    {
        return vec4(0.0);
    }
    vec3 up_n = lies.up_n;
    bool detail = id_snow_far.y > 0.5;
    sn = lies.lit_n;
    float trough = 0.0;
    float height = 0.5;
    float along = max(abs(dot(normalize(cam - at), n)), 0.08);
    float footprint = dist * 1.15 * px / along;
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
        vec2 roll = vec2(rx - r0, ry - r0) / 0.03 * 0.05 * rolls * (1.0 - shaped);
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
    vec3 print = idSnowPressed(at.xy, lies_at.z);
    if (shaped > 0.5 && print.x > 0.002 && dist < 12.0)
    {
        float o = 0.02;
        print.y = (idSnowPressedSmooth(at.xy + vec2(o, 0.0), lies_at.z) - idSnowPressedSmooth(at.xy - vec2(o, 0.0), lies_at.z)) / (2.0 * o) * 0.03125;
        print.z = (idSnowPressedSmooth(at.xy + vec2(0.0, o), lies_at.z) - idSnowPressedSmooth(at.xy - vec2(0.0, o), lies_at.z)) / (2.0 * o) * 0.03125;
    }
    float pressed = print.x * slope;
    if (pressed > 0.001)
    {
        sn = normalize(sn + vec3(print.yz * 10.0 * min(lying, 1.0), 0.0));
        height = mix(height, 0.0, pressed * 0.6);
    }
    if (detail && id_snow_trail.z > 0.0 && dist < 45.0)
    {
        vec2 tuv = (at.xy - id_snow_trail.xy) / id_snow_trail.z;
        if (all(greaterThanEqual(tuv, vec2(0.0))) && all(lessThanEqual(tuv, vec2(1.0))))
        {
            vec4 trail = textureLod(id_snow_trail_map, tuv, 0.0);
            float pushed = trail.g * id_snow_trail_kept * idSnowTrailNear(trail.b, lies_at.z);
            float much = clamp(max(pushed * 2.2, pressed * 1.8), 0.0, 1.0) * min(lying, 1.0) * (1.0 - smoothstep(25.0, 45.0, dist));
            if (much > 0.01)
            {
                float rough_lod = max(log2(footprint / (ID_SNOW_ROUGH_TILE / ID_SNOW_TEXELS)), 0.0);
                vec4 rt = textureLod(id_snow_rough_map, q / ID_SNOW_ROUGH_TILE, rough_lod);
                vec3 bump = vec3(rt.xy * 2.0 - vec2(1.0), 0.0);
                float wall = smoothstep(0.6, 1.8, length(print.yz) * 10.0 * min(lying, 1.0)) * smoothstep(0.02, 0.15, pressed);
                if (wall > 0.01)
                {
                    vec4 by_x = textureLod(id_snow_rough_map, vec2(q.y, at.z) / ID_SNOW_ROUGH_TILE, rough_lod);
                    vec4 by_y = textureLod(id_snow_rough_map, vec2(q.x, at.z) / ID_SNOW_ROUGH_TILE, rough_lod);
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
    float cavity = (0.93 + 0.07 * height) * (1.0 - 0.16 * trough) * (1.0 - 0.4 * pressed) * mix(0.62, 1.0, 1.0 - sunk);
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
