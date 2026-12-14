/**
 * @file class1/deferred/idSnowDeepF.glsl
 * @brief <ID> Weather: deep snow's surface into the G-buffer, footprints carved, as the lying snow looks (Aurora env.wgsl
 * snow_mesh_point, snow_mesh_carve, fs_snow_mesh).
 *
 * Part of Five's custom Firestorm fork.
 */

/*[EXTRA_CODE_HERE]*/

out vec4 frag_data[4];

#if __VERSION__ >= 420
#ifdef REVERSE_Z
layout(depth_less) out float gl_FragDepth;
#else
layout(depth_greater) out float gl_FragDepth;
#endif
#endif

uniform mat4 id_snow_deep_view;     // agent -> eye
uniform mat4 id_snow_deep_proj;     // the G-buffer's projection (depth convention, jitter)
uniform vec4 id_wet_cam;            // xyz camera (agent), w water height
uniform vec2 id_wet_anchor;         // agent xy the ground's patterns are laid from
uniform vec4 id_wet_screen;         // w, h, 1/w, 1/h
uniform float id_snow_deep_debug;
uniform vec4 id_snow_trail;

in vec3 vary_world;
in vec3 vary_n;
flat in float vary_valid;
in float vary_base;
in vec3 vary_ground;
in float vary_stand;
in float vary_lies;
in float vary_dip;

const float ID_SNOW_MESH_SOLID = 0.65;
const float ID_SNOW_FILL_STEP = 0.42;
const float ID_SNOW_FILL_SLOPE = 0.8;
const float ID_SNOW_BASE_NEAR = 0.3;
const float ID_SNOW_CARVE_STEP = 0.015;
const int ID_SNOW_CARVE_STEPS = 96;
const int ID_SNOW_CARVE_REFINE = 4;
const float ID_SNOW_CARVE_REACH = 4.5;

vec4 packORM(vec3 orm);
vec4 encodeNormalGeo(vec3 n, vec3 geometric_normal, float gbuffer_flag);
bool idSnowHidden();
float idSnowBaseOwn(vec4 v);
vec4 idSnowBaseAt(vec2 xy);
vec2 idSnowFloorSmooth(vec2 xy);
float idSnowStepOpen(float rise, float cap);
float idSnowPrintAt(vec2 xy, float z);
vec4 idSnowCover(vec3 at, vec3 lies_at, vec3 n, vec3 lit, vec2 q, float dist, vec3 cam, float px,
                 float known, float shaped, float sunk, out vec3 sn);

vec3 idSnowMeshCarve(vec3 top, float base, vec3 n, vec2 pixel, float dip, vec3 cam, out bool missed)
{
    missed = false;
    float deepest = (top.z + dip - 0.008 - base) * 0.9;
    if (deepest < 0.005 || id_snow_trail.z <= 0.0)
    {
        return top;
    }
    if (idSnowPrintAt(top.xy, top.z) < 0.002)
    {
        return top;
    }
    vec3 d = normalize(top - cam);
    vec2 g = -n.xy / max(n.z, 0.3);
    float sink = dot(d.xy, g) - d.z;
    if (deepest * idSnowPrintAt(top.xy, top.z) <= dip)
    {
        return top;
    }
    float reach = ID_SNOW_CARVE_REACH;
    if (sink > 0.001)
    {
        reach = min((deepest - dip) / sink, reach);
    }
    else if (sink < -0.001)
    {
        reach = min(dip / -sink, reach);
    }
    float along = max(length(d.xy), 1.0e-3);
    int steps = clamp(int(ceil(reach * along * 1.5 / ID_SNOW_CARVE_STEP)), 6, ID_SNOW_CARVE_STEPS);
    float jitter = fract(52.9829189 * fract(dot(pixel, vec2(0.06711056, 0.00583715))));
    float lo = 0.0;
    float above_lo = deepest * idSnowPrintAt(top.xy, top.z) - dip;
    float hi = reach;
    float above_hi = 0.0;
    bool hit = false;
    for (int i = 0; i < steps; ++i)
    {
        float u = min((float(i) + jitter + 0.001) / float(steps), 1.0);
        float t = reach * u * (1.0 + 2.0 * u) / 3.0;
        float above = deepest * idSnowPrintAt((top + d * t).xy, top.z) - dip - t * sink;
        if (above <= 0.0)
        {
            hi = t;
            above_hi = above;
            hit = true;
            break;
        }
        lo = t;
        above_lo = above;
    }
    if (!hit && sink < 0.0)
    {
        missed = true;
    }
    if (!hit)
    {
        return top + d * reach;
    }
    for (int k = 0; k < ID_SNOW_CARVE_REFINE; ++k)
    {
        float t = 0.5 * (lo + hi);
        float above = deepest * idSnowPrintAt((top + d * t).xy, top.z) - dip - t * sink;
        if (above <= 0.0)
        {
            hi = t;
            above_hi = above;
        }
        else
        {
            lo = t;
            above_lo = above;
        }
    }
    float t = mix(lo, hi, clamp(above_lo / max(above_lo - above_hi, 1.0e-6), 0.0, 1.0));
    return top + d * t;
}

void main()
{
    if (vary_valid < 0.999)
    {
        discard;
    }
    if (vary_lies <= ID_SNOW_MESH_SOLID)
    {
        discard;
    }
    if (idSnowHidden())
    {
        discard;
    }
    vec3 cam = id_wet_cam.xyz;
    vec4 edge_at = idSnowBaseAt(vary_world.xy);
    bool high = vary_valid > 3.5;
    if (high)
    {
        float own = idSnowBaseOwn(edge_at);
        if (edge_at.w < -0.5 || own < vary_base - 0.1)
        {
            discard;
        }
    }
    vec2 floor_at = idSnowFloorSmooth(vary_world.xy);
    if (floor_at.y > 0.5)
    {
        float rise = (edge_at.x > -1.0e8 && edge_at.y > -1.0e8) ? edge_at.x - edge_at.y : 0.0;
        float fill_slope = max(ID_SNOW_FILL_SLOPE, rise / (ID_SNOW_BASE_NEAR * 0.85));
        float fill = max(rise - max(-edge_at.z, 0.0) * fill_slope, 0.0) * (1.0 - idSnowStepOpen(rise, ID_SNOW_FILL_STEP));
        float off = distance(vary_world, cam);
        if (vary_world.z - floor_at.x > max(vary_stand, 0.0) + fill + 0.15 + 0.01 * off)
        {
            discard;
        }
        if (vary_base - floor_at.x > 0.1 + 0.01 * off)
        {
            discard;
        }
        vec3 g = normalize(vary_ground);
        if (high && vary_base - floor_at.x > 0.05 + 0.08 * length(g.xy) / max(g.z, 0.3) + 0.004 * off)
        {
            discard;
        }
    }
    if (!gl_FrontFacing)
    {
        discard;
    }
    vec3 ground = normalize(vary_ground);
    bool missed = false;
    vec3 at = idSnowMeshCarve(vary_world, vary_base, ground, gl_FragCoord.xy, vary_dip, cam, missed);
    if (missed)
    {
        discard;
    }
    vec3 lies_at = vec3(at.xy, vary_base + dot(at.xy - vary_world.xy, -ground.xy / max(ground.z, 0.3)));
    float sunk = clamp((vary_world.z + vary_dip - at.z) / 0.3, 0.0, 1.0);
    vec3 mesh_n = normalize(vary_n);
    vec3 sn = mesh_n;
    vec4 s = idSnowCover(at, lies_at, ground, mesh_n, at.xy - id_wet_anchor, distance(at, cam), cam, id_wet_screen.w,
                         vary_lies, 1.0, sunk, sn);
    if (s.a < 0.5)
    {
        discard;
    }

    vec3 tint = vec3(1.0);
    if (id_snow_deep_debug > 0.5)
    {
        tint = vary_valid > 3.5 ? vec3(1.0, 1.0, 0.4) : (vary_valid > 2.5 ? vec3(1.0, 0.45, 0.45) : vec3(0.55, 1.0, 0.55));
    }

    vec4 clip = id_snow_deep_proj * (id_snow_deep_view * vec4(at, 1.0));
    float ndc_z = clip.z / max(clip.w, 1.0e-6);
#ifdef REVERSE_Z
    gl_FragDepth = min(clamp(ndc_z, 0.0, 1.0), gl_FragCoord.z);
#else
    gl_FragDepth = max(clamp(ndc_z * 0.5 + 0.5, 0.0, 1.0), gl_FragCoord.z);
#endif

    mat3 to_eye = mat3(id_snow_deep_view);
    frag_data[0] = vec4(s.rgb * tint, 0.0);
    frag_data[1] = packORM(vec3(1.0, 0.85, 0.0));
    frag_data[2] = encodeNormalGeo(normalize(to_eye * sn), normalize(to_eye * mesh_n), GBUFFER_FLAG_HAS_PBR);
#if defined(HAS_EMISSIVE)
    frag_data[3] = vec4(0.0);
#endif
}
