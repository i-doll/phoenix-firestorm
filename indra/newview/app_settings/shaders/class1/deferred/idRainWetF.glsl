/**
 * @file class1/deferred/idRainWetF.glsl
 * @brief <ID> Weather: wet ground and puddles written into the G-buffer (Aurora env.wgsl fs_rain_wet_g,
 * rain_wet_surface).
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
bool idRainSnowing();
bool idRainPuddlesFrozen();
float idRainTerrain(vec2 agent_xy);
vec2 idRainTerrainShape(vec2 agent_xy, float h);
float idWaterFxNoise(vec2 p);
float idSnowNoise(vec2 p);
vec2 idRainWaterChurn(vec2 xy, float time, float heavy, float footprint);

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

    if (id_wet_look.w > 0.5)
    {
        vec4 dbg = idWetDebugColor(agent);
        vec3 shown = dbg.rgb + base * (1.0 - dbg.a);
        frag_data[0] = vec4(pbr ? shown : linear_to_srgb(shown), albedo.a);
        frag_data[1] = spec;
        frag_data[2] = norm;
        return;
    }

    vec3 cam = id_wet_cam.xyz;
    float dist = distance(agent, cam);
    float far = id_wet_look.y;
    if (dist > far)
    {
        discard;
    }

    float heavy = id_wet_rect.w;
    vec3 n = idWetFacing(mat3(id_wet_view_to_agent) * octDecode(norm.xy), agent);
    if (heavy <= 0.0 || n.z + 0.1 < 0.5)
    {
        discard;
    }
    float liquid = id_wet_time.y;
    float open = idRainWetMemory(agent + n * 0.05);
    if (open < 0.0)
    {
        open = (1.0 - idRainShelteredSlanted(agent + n * 0.08)) * step(1e-4, liquid);
    }
    if (open < 0.01)
    {
        discard;
    }
    float level = min(idWetBuildLevel(uv, agent, n, dist), n.z + 0.1);
    float up = smoothstep(0.5, 0.85, level);
    float reach = up * open * (1.0 - smoothstep(far * 0.75, far, dist));
    if (reach < 0.01)
    {
        discard;
    }

    float rough = pbr ? unpackRoughness(spec.ga) : 1.0 - spec.a;
    float metal = pbr ? spec.b : 0.0;
    float porosity = clamp((rough - 0.15) / 0.7, 0.0, 1.0) * (1.0 - metal);
    vec3 view = normalize(cam - agent);
    vec2 q = agent.xy - id_wet_anchor;
    vec4 tint = id_wet_tint;
    float thick = id_wet_look.z;

    float shape = idWaterFxNoise(q * 0.16) * 0.7 + idWaterFxNoise(q * 0.55) * 0.3;
    float puddle = 0.0;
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
    vec3 wet_base = max(mix(vec3(dot(darker, ID_WET_LUM)), darker, 1.0 + 0.3 * soaked), vec3(0.0)) * stain;
    float film = soaked * mix(0.35, 0.1, porosity) * mix(1.0, 0.3, thick);
    float wet_rough = mix(rough, 0.05, clamp(film * 2.5, 0.0, 1.0));
    float wet_metal = metal;
    vec3 wet_n = n;
    float env = norm.b;
    float wet_env = env;
    vec3 spec_lin = pbr ? vec3(0.0) : srgb_to_linear(spec.rgb);
    vec3 wet_spec = max(spec_lin, vec3(0.04 * soaked));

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

    float a = reach * max(smoothstep(0.0, 0.15, heavy), puddle);
    vec3 out_base = mix(base, wet_base, a);
    float out_rough = mix(rough, wet_rough, a);
    vec4 out_norm = norm;
    if (puddle > 0.01)
    {
        vec3 out_n = normalize(mix(n, wet_n, a));
        out_norm.xy = octEncode(transpose(mat3(id_wet_view_to_agent)) * out_n);
    }

    if (pbr)
    {
        frag_data[0] = vec4(out_base, albedo.a);
        frag_data[1] = packORM(vec3(spec.r, out_rough, mix(metal, wet_metal, a)));
    }
    else
    {
        frag_data[0] = vec4(linear_to_srgb(out_base), albedo.a);
        frag_data[1] = vec4(linear_to_srgb(mix(spec_lin, wet_spec, a)), 1.0 - out_rough);
        out_norm.b = mix(env, wet_env, a);
    }
    frag_data[2] = out_norm;
}
