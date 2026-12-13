/**
 * @file class3/deferred/idCloudsF.glsl
 * @brief <ID> Volumetric clouds: fullscreen ray march through the cloud layers.
 *
 * Part of Five's custom Firestorm fork.
 */

/*[EXTRA_CODE_HERE]*/

// frag_data[0]: rgb in-scattered light, already fogged by the haze in front of the cloud; a transmittance.
// frag_data[1]: r transmittance-weighted mean cloud distance in metres, 1e9 where there is no cloud;
//               g distance to the scene behind the pixel centre, ID_MAX_DIST for sky.
out vec4 frag_data[2];

in vec2 vary_fragcoord;

uniform int   id_layer_count;
uniform float id_min_step;
uniform float id_probe_min;
uniform float id_layer_base[4];
uniform float id_layer_top[4];
uniform int   id_layer_type[4];
uniform float id_planet_radius;
uniform vec3  id_camera_global;

#if defined(ID_CLOUD_FAST)
float idCloudDensityAllFastCheap(vec3 world_pos, float footprint_m);
float idCloudDensityAllFastP(vec3 world_pos, float footprint_m, bool cheap, out float profile);
#define ID_DENSITY_CHEAP(wp, fp) idCloudDensityAllFastCheap(wp, fp)
#define ID_DENSITY_PRIMARY(wp, fp, chp, prof) idCloudDensityAllFastP(wp, fp, chp, prof)
#else
float idCloudDensityAll(vec3 world_pos, float footprint_m, bool cheap);
float idCloudDensityAllP(vec3 world_pos, float footprint_m, bool cheap, out float profile);
#define ID_DENSITY_CHEAP(wp, fp) idCloudDensityAll(wp, fp, true)
#define ID_DENSITY_PRIMARY(wp, fp, chp, prof) idCloudDensityAllP(wp, fp, chp, prof)
#endif
float idCloudSigma(float density);
float idAltitude(vec3 rel);
void idCloudLighting(vec3 dir_eye, vec3 up_eye, vec3 light_eye, out vec3 sunlit, out vec3 amblit);
vec4 idSunPhaseWeights(float cos_theta);
vec3 idCloudSampleLight(vec3 rel, float alt, float ts, float sigma, float profile, float footprint, float cos_theta, vec4 phase_w,
                        vec3 light_w, vec3 light_eye, vec3 sunlit, vec3 amblit);
void idHaze(vec3 pos_eye, vec3 light_eye, out vec3 add, out float att);

// ---- Ray march ----

uniform mat4  id_eye_to_world;
uniform int   id_steps;
uniform int   id_samples;
uniform int   id_detail_noise;
// The live frame counter, so the jitter pattern changes every frame; 0 for a still or snapshot.
uniform float id_jitter_seed;
// The pixels being marched belong to a grid of id_march_grid size (half the screen size, possibly
// fractional, at half resolution). Each fragment marches the grid pixel at its own coordinate times
// id_march_block plus id_march_offset.
uniform vec2  id_march_grid;
uniform vec2  id_march_block;
uniform vec2  id_march_offset;

uniform vec3  sun_dir;
uniform vec3  moon_dir;
uniform int   sun_up_factor;

float getDepth(vec2 pos_screen);
vec4 getPositionWithDepth(vec2 pos_screen, float depth);
bool isFarDepth(float d);
vec3 clampHDRRange(vec3 color);

const float ID_MAX_DIST = 160000.0;
const float ID_FADE_START = 100000.0;
const int   ID_MAX_SEGMENTS = 8;

const vec2 ID_SS_OFFSETS[4] = vec2[4](vec2(-0.125, -0.375), vec2(0.375, -0.125), vec2(0.125, 0.375), vec2(-0.375, 0.125));

// Interleaved gradient noise: neighbouring pixels get well-spread offsets, so the live view's
// upsampling and a snapshot's few samples both average it away. White noise left visible grain.
// The seed rotates the pattern by the golden ratio so successive live frames sample new offsets.
float idJitter(vec2 frag, float seed)
{
    float ign = fract(52.9829189 * fract(dot(frag + 0.5, vec2(0.06711056, 0.00583715))));
    return fract(ign + seed * 0.618034);
}

// Distances along the view ray (world direction with z component mu) to the sphere at altitude
// alt, sorted. The small root comes from c / q so it keeps its precision.
bool idShellHit(float alt, float mu, out float t0, out float t1)
{
    float cam = id_camera_global.z;
    float b = (id_planet_radius + cam) * mu;
    float c = (cam - alt) * (2.0 * id_planet_radius + cam + alt);
    float disc = b * b - c;
    t0 = 0.0;
    t1 = 0.0;
    if (disc < 0.0)
    {
        return false;
    }
    float s = sqrt(disc);
    float q = -(b + (b >= 0.0 ? s : -s));
    if (abs(q) < 1e-6)
    {
        return true;
    }
    float r0 = q;
    float r1 = c / q;
    t0 = min(r0, r1);
    t1 = max(r0, r1);
    return true;
}

void idAddSegment(float a, float b, float t_end, inout float seg0[ID_MAX_SEGMENTS], inout float seg1[ID_MAX_SEGMENTS], inout int n)
{
    a = max(a, 0.0);
    b = min(b, t_end);
    if (b > a && n < ID_MAX_SEGMENTS)
    {
        seg0[n] = a;
        seg1[n] = b;
        ++n;
    }
}

// Exact non-empty upper bound of a layer's shell: altocumulus is 0 past h = 0.725, cirrus past 0.9.
float idEffectiveTop(int i)
{
    int type = id_layer_type[i];
    if (type == 4) return mix(id_layer_base[i], id_layer_top[i], 0.725);
    if (type == 5) return mix(id_layer_base[i], id_layer_top[i], 0.9);
    return id_layer_top[i];
}

// The parts of the view ray inside any layer's shells, before t_end and the ground, sorted and merged.
int idRaySegments(vec3 dir, float t_end, out float seg0[ID_MAX_SEGMENTS], out float seg1[ID_MAX_SEGMENTS])
{
    for (int i = 0; i < ID_MAX_SEGMENTS; ++i)
    {
        seg0[i] = 0.0;
        seg1[i] = 0.0;
    }

    float g0;
    float g1;
    float ground_alt = min(0.0, id_camera_global.z - 1.0);
    if (idShellHit(ground_alt, dir.z, g0, g1) && g0 > 0.0)
    {
        t_end = min(t_end, g0);
    }

    int n = 0;
    int count = min(id_layer_count, 4);
    for (int i = 0; i < count; ++i)
    {
        float o0;
        float o1;
        if (!idShellHit(idEffectiveTop(i), dir.z, o0, o1) || o1 <= 0.0)
        {
            continue;
        }

        float i0;
        float i1;
        if (!idShellHit(id_layer_base[i], dir.z, i0, i1) || i1 <= 0.0)
        {
            idAddSegment(o0, o1, t_end, seg0, seg1, n);
        }
        else if (i0 <= 0.0)
        {
            idAddSegment(i1, o1, t_end, seg0, seg1, n);
        }
        else
        {
            idAddSegment(o0, i0, t_end, seg0, seg1, n);
            idAddSegment(i1, o1, t_end, seg0, seg1, n);
        }
    }

    for (int i = 1; i < n; ++i)
    {
        float a = seg0[i];
        float b = seg1[i];
        int j = i - 1;
        while (j >= 0 && seg0[j] > a)
        {
            seg0[j + 1] = seg0[j];
            seg1[j + 1] = seg1[j];
            --j;
        }
        seg0[j + 1] = a;
        seg1[j + 1] = b;
    }

    int m = 0;
    for (int i = 0; i < n; ++i)
    {
        if (m > 0 && seg0[i] <= seg1[m - 1])
        {
            seg1[m - 1] = max(seg1[m - 1], seg1[i]);
        }
        else
        {
            seg0[m] = seg0[i];
            seg1[m] = seg1[i];
            ++m;
        }
    }
    return m;
}

// Single-layer scalar shell intersection: avoids declaring or indexing the 8-element segment arrays.
int idSingleLayerSegments(vec3 dir, float t_end, out vec2 segA, out vec2 segB)
{
    segA = vec2(0.0);
    segB = vec2(0.0);

    float g0;
    float g1;
    float ground_alt = min(0.0, id_camera_global.z - 1.0);
    if (idShellHit(ground_alt, dir.z, g0, g1) && g0 > 0.0)
    {
        t_end = min(t_end, g0);
    }

    float o0;
    float o1;
    if (!idShellHit(idEffectiveTop(0), dir.z, o0, o1) || o1 <= 0.0)
    {
        return 0;
    }

    float i0;
    float i1;
    int n = 0;
    if (!idShellHit(id_layer_base[0], dir.z, i0, i1) || i1 <= 0.0)
    {
        float a = max(o0, 0.0);
        float b = min(o1, t_end);
        if (b > a) { segA = vec2(a, b); n = 1; }
    }
    else if (i0 <= 0.0)
    {
        float a = max(i1, 0.0);
        float b = min(o1, t_end);
        if (b > a) { segA = vec2(a, b); n = 1; }
    }
    else
    {
        float a0 = max(o0, 0.0);
        float b0 = min(i0, t_end);
        if (b0 > a0) { segA = vec2(a0, b0); n = 1; }
        float a1 = max(i1, 0.0);
        float b1 = min(o1, t_end);
        if (b1 > a1)
        {
            if (n == 0) { segA = vec2(a1, b1); n = 1; }
            else { segB = vec2(a1, b1); n = 2; }
        }
    }
    return n;
}

bool idMarchSegment(vec3 dir, float t_start, float t_end, int budget, int grow_start, float inv_grow_span, float step_scale,
                    float jitter, float pixel_angle, float cos_theta, vec4 phase_w, vec3 light_w, vec3 light_eye, vec3 sunlit, vec3 amblit,
                    inout int iter, inout vec3 last_light, inout bool has_light,
                    inout vec3 scatter, inout float trans, inout float w_sum, inout float wd_sum)
{
    float t = t_start;
    bool inside = false;
    int empty = 0;
    // The last probe that found nothing. Fine marching restarts there, not at the probe grid,
    // so the cloud's outer skin is never skipped; skipping it left grid-aligned stripes.
    float clear_t = t;
    float hit_t = t;
    while (t < t_end && iter < budget)
    {
        ++iter;
        float grow = iter > grow_start ? exp2(float(iter - grow_start) * inv_grow_span) : 1.0;
        float fine = max(id_min_step, t * pixel_angle * step_scale) * grow;

        if (!inside)
        {
            // Probes grow with distance, so crossing kilometres of clear sky does not use up the
            // step budget before the ray reaches distant cloud.
            float coarse = min(max(fine * 4.0, id_probe_min + 0.03 * t), t_end - t);
            float tp = t + coarse * jitter;
            vec3 prel = dir * tp;
            vec3 pwp = vec3(id_camera_global.xy + prel.xy, idAltitude(prel));
            if (ID_DENSITY_CHEAP(pwp, max(tp * pixel_angle, coarse * 0.25)) > 0.0)
            {
                // Narrow the empty gap between clear_t and tp before switching to fine steps.
                for (int r = 0; r < 2 && (tp - clear_t) > fine * 2.0; ++r)
                {
                    float mid = 0.5 * (clear_t + tp);
                    vec3 mrel = dir * mid;
                    vec3 mwp = vec3(id_camera_global.xy + mrel.xy, idAltitude(mrel));
                    if (ID_DENSITY_CHEAP(mwp, max(mid * pixel_angle, 0.25 * (tp - clear_t))) <= 0.0)
                    {
                        clear_t = mid;
                    }
                    else
                    {
                        tp = mid;
                    }
                }
                inside = true;
                empty = 0;
                hit_t = tp;
                t = clear_t;
                continue;
            }
            clear_t = tp;
            t += coarse;
            continue;
        }

        float ds = min(fine, t_end - t);
        float ts = t + ds * jitter;
        t += ds;

        vec3 rel = dir * ts;
        float alt = idAltitude(rel);
        vec3 wp = vec3(id_camera_global.xy + rel.xy, alt);
        float footprint = max(max(ts * pixel_angle, 0.25 * ds), 1.0);

        float profile;
        float dens = ID_DENSITY_PRIMARY(wp, footprint, id_detail_noise == 0, profile) * (1.0 - smoothstep(ID_FADE_START, ID_MAX_DIST, ts));
        if (dens <= 0.0)
        {
            if (ts >= hit_t && ++empty >= 4)
            {
                inside = false;
                clear_t = ts;
            }
            continue;
        }
        empty = 0;

        float sigma = idCloudSigma(dens);
        float step_trans = exp(-sigma * ds);
        float absorbed = trans * (1.0 - step_trans);
        if (absorbed >= 1e-4 || !has_light)
        {
            last_light = idCloudSampleLight(rel, alt, ts, sigma, profile, footprint, cos_theta, phase_w, light_w, light_eye, sunlit, amblit);
            has_light = true;
        }

        scatter += last_light * absorbed;
        w_sum += absorbed;
        wd_sum += absorbed * ts;
        trans *= step_trans;

        if (trans < 0.005)
        {
            return true;
        }
    }
    return false;
}

void main()
{
    vec2 cell = floor(gl_FragCoord.xy) * id_march_block + id_march_offset;
    vec2 tc = (cell + 0.5) / id_march_grid;
    vec2 px = 1.0 / id_march_grid;
    float depth = getDepth(tc);
    bool far_depth = isFarDepth(depth);
    float scene_center = far_depth ? ID_MAX_DIST : length(getPositionWithDepth(tc, depth).xyz);

    mat3 eye_to_world = mat3(id_eye_to_world);
    vec3 light_eye = normalize((sun_up_factor == 1) ? sun_dir : moon_dir);
    vec3 light_w = normalize(eye_to_world * light_eye);
    vec3 up_eye = vec3(eye_to_world[0].z, eye_to_world[1].z, eye_to_world[2].z);
    vec3 center_dir = normalize(getPositionWithDepth(tc, 0.5).xyz);
    float pixel_angle = max(length(dFdx(center_dir)) / id_march_block.x, length(dFdy(center_dir)) / id_march_block.y);

    int samples = clamp(id_samples, 1, 4);
    int steps = clamp(id_steps, 1, 256);
    int budget = steps * 6;
    int grow_start = budget * 3 / 4;
    float inv_grow_span = 1.0 / float(max(budget / 16, 1));
    float step_scale = 4.0 * 96.0 / float(steps);
    float jitter = idJitter(cell, id_jitter_seed);

    vec3 sunlit = vec3(0.0);
    vec3 amblit = vec3(0.0);
    bool lit_ready = false;

    vec3 scatter = vec3(0.0);
    float trans = 0.0;
    float w_sum = 0.0;
    float wd_sum = 0.0;
    for (int k = 0; k < samples; ++k)
    {
        vec2 stc = samples > 1 ? tc + ID_SS_OFFSETS[k] * px : tc;
        vec3 dir_eye = samples > 1 ? normalize(getPositionWithDepth(stc, 0.5).xyz) : center_dir;
        float scene_t = samples > 1 ? (far_depth ? ID_MAX_DIST : length(getPositionWithDepth(stc, depth).xyz)) : scene_center;
        vec3 dir_w = normalize(eye_to_world * dir_eye);
        float t_limit = min(scene_t, ID_MAX_DIST);

        vec3 s_scatter = vec3(0.0);
        float s_trans = 1.0;
        float s_w = 0.0;
        float s_wd = 0.0;

        if (id_layer_count == 1)
        {
            vec2 segA;
            vec2 segB;
            int n = idSingleLayerSegments(dir_w, t_limit, segA, segB);
            if (n > 0)
            {
                if (!lit_ready)
                {
                    idCloudLighting(center_dir, up_eye, light_eye, sunlit, amblit);
                    lit_ready = true;
                }
                float cos_theta = dot(dir_w, light_w);
                vec4 phase_w = idSunPhaseWeights(cos_theta);
                float sjitter = fract(jitter + 0.25 * float(k));
                int iter = 0;
                vec3 last_light = vec3(0.0);
                bool has_light = false;
                bool done = idMarchSegment(dir_w, segA.x, segA.y, budget, grow_start, inv_grow_span, step_scale, sjitter,
                                           pixel_angle, cos_theta, phase_w, light_w, light_eye, sunlit, amblit,
                                           iter, last_light, has_light, s_scatter, s_trans, s_w, s_wd);
                if (!done && n > 1)
                {
                    idMarchSegment(dir_w, segB.x, segB.y, budget, grow_start, inv_grow_span, step_scale, sjitter,
                                   pixel_angle, cos_theta, phase_w, light_w, light_eye, sunlit, amblit,
                                   iter, last_light, has_light, s_scatter, s_trans, s_w, s_wd);
                }
            }
        }
        else
        {
            float seg0[ID_MAX_SEGMENTS];
            float seg1[ID_MAX_SEGMENTS];
            int n = idRaySegments(dir_w, t_limit, seg0, seg1);
            if (n > 0)
            {
                if (!lit_ready)
                {
                    idCloudLighting(center_dir, up_eye, light_eye, sunlit, amblit);
                    lit_ready = true;
                }
                float cos_theta = dot(dir_w, light_w);
                vec4 phase_w = idSunPhaseWeights(cos_theta);
                float sjitter = fract(jitter + 0.25 * float(k));
                int iter = 0;
                vec3 last_light = vec3(0.0);
                bool has_light = false;
                for (int sgi = 0; sgi < n; ++sgi)
                {
                    if (idMarchSegment(dir_w, seg0[sgi], seg1[sgi], budget, grow_start, inv_grow_span, step_scale, sjitter,
                                       pixel_angle, cos_theta, phase_w, light_w, light_eye, sunlit, amblit,
                                       iter, last_light, has_light, s_scatter, s_trans, s_w, s_wd))
                    {
                        break;
                    }
                }
            }
        }

        scatter += s_scatter;
        trans += s_trans;
        w_sum += s_w;
        wd_sum += s_wd;
    }
    scatter /= float(samples);
    trans /= float(samples);

    float cloud_dist = 1e9;
    if (w_sum > 1e-5)
    {
        cloud_dist = wd_sum / w_sum;
        vec3 haze_add;
        float haze_att;
        idHaze(center_dir * cloud_dist, light_eye, haze_add, haze_att);
        scatter = scatter * haze_att + (1.0 - trans) * haze_add;
    }

    frag_data[0] = vec4(clampHDRRange(scatter), clamp(trans, 0.0, 1.0));
    frag_data[1] = vec4(cloud_dist, scene_center, 0.0, 1.0);
}
