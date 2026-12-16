/**
 * @file fsIndirectHalfF.glsl
 * @brief Bent normals and screen-space indirect light at half resolution (FSRenderBentNormals, FSRenderSSGI)
 *
 * $LicenseInfo:firstyear=2026&license=viewerlgpl$
 * Phoenix Firestorm Viewer Source Code
 * Copyright (C) 2026, The Phoenix Firestorm Project, Inc.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation;
 * version 2.1 of the License only.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301  USA
 *
 * The Phoenix Firestorm Project, Inc., 1831 Oakwood Drive, Fairmont, Minnesota 56031-3225 USA
 * http://www.firestormviewer.org
 * $/LicenseInfo$
 */

// Runs before the lighting pass, one texel per 2x2 pixels (texel t evaluates full-resolution
// pixel 2t). Walks the depth buffer the way GTAO does (fsGTAOF.glsl): a few slices around the view
// vector, and on both sides of the pixel the highest horizon seen within a radius.
//
// Bent normal: the middle of the open arc between the two horizons is the direction this pixel
// sees the most sky in that slice. Its offset from the unoccluded middle (the normal's own
// direction in the slice), averaged over the slices, is how far the ambient light lookup should
// lean. In a crease or under an arm it leans out of the crease, so the probe's light from inside
// the wall stops leaking in. Stored as an offset, so the lighting pass can add it to the shading
// normal and keep the normal map.
//
// Indirect light (FS_SSGI): every sample that raises a horizon hides a part of the arc that the
// ambient light would have filled, and puts that sample's surface there instead. That surface's
// colour in the last lit frame (sceneMap) is the light it sends this way, if it faces the pixel.
// Weighted by the cosine-weighted share of the arc it covers (the same integral GTAO uses for the
// visibility), the sum is the light that bounces in, in the same units as the ambient irradiance.
// Because the last frame already holds the last bounce, light keeps bouncing over the frames.
//
// Noisy by design (two slices, jittered every frame); fsIndirectTemporalF.glsl blends the frames.
//
// Output 0: rgb indirect light, a positive view depth (0 for sky)
// Output 1: xyz bent normal offset in view space, a positive view depth
//
// GTAO from this walk (FS_IND_AO, FSRenderGTAOFromSSGI): the same depth samples also carry GTAO's
// own horizon search (fsGTAOF.glsl), with its radius, falloff, thickness, angle bias, strength and
// exponent, so the separate half-resolution GTAO pass (fsGTAOHalfF.glsl) is not drawn. Output 2
// takes that pass's layout for the sun program's upsample (fsGTAOUpsampleF.glsl): r visibility,
// g positive view depth (negative for sky), ba octahedral view-space geometric normal. The walk
// then reaches the larger of the two radii on screen, and takes at least GTAO's slice count
// (FS_IND_SLICES set from FSRenderGTAOSlices). Without TAA or FSR the C++ side holds the frame
// offset at 0, so the AO (and the walk) keep a fixed noise pattern for the upsample and the light
// map blur to clean up, as the separate pass did, rather than changing every frame.
//
// Output 2 (FS_IND_AO): r GTAO visibility, g view depth (negative for sky), ba geometric normal
//
// Visibility bitmask (FS_IND_VISBITS, FSRenderVisibilityBitmask): Therrien, Levesque and Gilet 2023 ("Screen
// Space Indirect Lighting with Visibility Bitmask"). A horizon assumes everything under it is solid, so a thin
// pole or a railing hides the whole sky behind it and a light behind a branch never reaches past it. With the
// bitmask each slice's half circle is cut into 32 sectors, and every sample only fills the sectors between its
// front face and its back face (the front pushed away from the camera by a fixed thickness, in metres). Light
// gets through the gaps behind thin things. The sectors are equal shares of the cosine-weighted arc (fsIndArc),
// so the visibility is simply the share of empty bits, and each sample's indirect light is weighted by the
// share of bits it is the first to fill. The AO and the indirect light take it; the bent normal keeps the
// horizons.

/*[EXTRA_CODE_HERE]*/

#ifdef FS_IND_AO
out vec4 frag_data[3];
#else
out vec4 frag_data[2];
#endif

uniform vec2 fs_ind_full_res;   // full resolution in pixels
uniform mat4 inv_proj;
uniform sampler2D sceneMap;     // the last frame, lit
uniform mat4 fs_ind_prev_clip;  // projection * inv_modelview_delta: this frame's view space to the last frame's clip space, one product
uniform vec4 fs_ind_params;     // x: radius (m), y: max radius in full-resolution pixels, z: frame offset 0-1, w: 1 fixed 4x4 pattern
// FSRenderSSGIDisocclusionSlices: last frame's blended result (a: its view depth) and how many slices a pixel takes where
// it has no history to blend with (newly uncovered, or brought in at the edge as the camera turns), so it settles in a
// frame or two instead of showing the two-slice noise. 0 history: none this frame (every pixel takes the boost).
uniform sampler2D fs_ind_hist;
uniform int fs_ind_hist_valid;
uniform int fs_ind_boost_slices;
// 1 when sceneMap holds last frame's picture of this place: 0 after a teleport, cut or resize, or when the scene map
// was not refreshed last frame. Without it the bounce takes no colour (the AO and bent normals stay).
uniform int fs_ind_scene_valid;

// Whether a bounce sample, at ptc in last frame's image and prev_w from last frame's camera, was what that image
// showed there, by last frame's blended result's view depth: the colour of whatever stood in front of it (a moving
// avatar, an object now gone) went into this frame's light, where no history check could take it out again. Without
// a history bound, as before.
// The view depth last frame's blended result holds nearest to ptc (last frame's UV). Its texel t was taken at full
// pixel 2t, as fsIndirectTemporalF.glsl's history read places it: a plain UV read picked a texel half a full pixel off.
float fsIndHistZ(vec2 ptc)
{
    vec2 hp = (ptc * fs_ind_full_res - 0.5) * 0.5;
    ivec2 ht = clamp(ivec2(floor(hp + 0.5)), ivec2(0), textureSize(fs_ind_hist, 0) - 1);
    return texelFetch(fs_ind_hist, ht, 0).a;
}

bool fsIndSenderSeen(vec2 ptc, float prev_w)
{
    if (fs_ind_hist_valid == 0)
    {
        return true;
    }
    float hz = fsIndHistZ(ptc);
    return hz > 0.0 && abs(hz - prev_w) < 0.1 * prev_w + 0.05;
}

#ifdef FS_IND_AO
// As the half-resolution GTAO pass takes them (fsGTAOF.glsl)
uniform float ssao_max_radius;   // RenderSSAOMaxScale: ceiling on GTAO's search radius in pixels
uniform float ssao_factor;       // RenderSSAOFactor: AO strength
uniform float fs_gtao_radius;    // FSRenderGTAORadius: search radius in metres
uniform float fs_gtao_intensity; // FSRenderGTAOIntensity: exponent on the visibility

// fsGTAOF.glsl's constants: keep them in step
#define FS_IND_AO_THICKNESS  0.1
#define FS_IND_AO_FALLOFF    0.615
#define FS_IND_AO_ANGLE_BIAS 0.15
#endif

float getDepth(vec2 pos_screen);
bool isFarDepth(float d);
vec4 getPositionWithDepth(vec2 pos_screen, float depth);
vec3 fsPositionWithDepthPersp(vec2 pos_screen, float depth); // deferredUtil.glsl: the camera's perspective inverse, seven terms
vec4 getNorm(vec2 pos_screen);
vec3 getGeoNorm(vec2 pos_screen);

#ifndef FS_IND_SLICES
#define FS_IND_SLICES 2
#endif

#ifdef FS_IND_VISBITS
uniform float fs_ind_vb_thickness; // FSRenderVisibilityBitmaskThickness: how deep each sample is taken to be (m)
#endif
#define FS_IND_STEPS 8

#define FS_IND_PI      3.14159265
#define FS_IND_HALF_PI 1.57079633

float fsIndAcos(float x)
{
    float ax = abs(x);
    float r = (-0.156583 * ax + FS_IND_HALF_PI) * sqrt(max(1.0 - ax, 0.0));
    return x >= 0.0 ? r : FS_IND_PI - r;
}

// The cosine-weighted visible arc from the view vector to horizon angle h on one side of a
// slice (Jimenez 2016, eq. 10, one side); the difference between two horizons is the share of
// the hemisphere between them
float fsIndArc(float h, float n_ang, float cos_n, float sin_n)
{
    return 0.25 * (cos_n + 2.0 * h * sin_n - cos(2.0 * h - n_ang));
}

#ifdef FS_IND_VISBITS
// The cosine-weighted share of the slice's half circle from its edge at n_ang - pi/2 to angle h, 0 to 1.
// fsIndArc(h) is the integral from the view vector to h, positive on both sides of it.
float fsIndVBShare(float h, float n_ang, float cos_n, float sin_n, float arc_lo, float inv_total)
{
    float a = fsIndArc(h, n_ang, cos_n, sin_n);
    return clamp((arc_lo + (h < 0.0 ? -a : a)) * inv_total, 0.0, 1.0);
}

// The sectors from share u0 to u1. Both ends round to the nearest sector boundary, so a sample lying along
// the surface's own plane (the shares near 0 or 1 at its edge) fills nothing.
uint fsIndVBBits(float u0, float u1)
{
    uint first = uint(floor(min(u0, u1) * 32.0 + 0.5));
    uint last = uint(floor(max(u0, u1) * 32.0 + 0.5));
    if (last <= first)
    {
        return 0u;
    }
    uint count = last - first;
    uint run = count >= 32u ? 0xFFFFFFFFu : ((1u << count) - 1u);
    return run << first;
}

// Set bits in a 32-bit word (bitCount needs GLSL 4.00)
float fsIndVBCount(uint x)
{
    x = x - ((x >> 1u) & 0x55555555u);
    x = (x & 0x33333333u) + ((x >> 2u) & 0x33333333u);
    x = (x + (x >> 4u)) & 0x0F0F0F0Fu;
    return float((x * 0x01010101u) >> 24u);
}

// A sample's angle from the view vector within the slice, signed by side and clamped to the normal's half circle
float fsIndVBAngle(vec3 d, vec3 v, float sgn, float n_ang)
{
    float h = sgn * fsIndAcos(clamp(dot(d, v) / max(length(d), 1e-5), -1.0, 1.0));
    return n_ang + clamp(h - n_ang, -FS_IND_HALF_PI, FS_IND_HALF_PI);
}
#endif

float fsIndNoise(vec2 frag)
{
    return fract(52.9829189 * fract(0.06711056 * frag.x + 0.00583715 * frag.y));
}

// A 4x4 ordered (Bayer) offset, (0.5 .. 15.5) / 16: every 4x4 block holds all 16, so the temporal pass's 5x5
// spatial filter averages the fixed pattern evenly where interleaved gradient noise left a residual grain
float fsIndBayer4(ivec2 p)
{
    int x = p.x & 3;
    int y = p.y & 3;
    int xy = x ^ y;
    int idx = ((xy & 1) << 3) | ((y & 1) << 2) | (((xy >> 1) & 1) << 1) | ((y >> 1) & 1);
    return (float(idx) + 0.5) / 16.0;
}

// View-space position of a neighbour, false for sky (which unprojects to infinity under reverse-Z)
bool fsIndNeighbour(vec2 tc, out vec3 p)
{
    float d = getDepth(tc);
    if (isFarDepth(d))
    {
        p = vec3(0.0);
        return false;
    }
    p = fsPositionWithDepthPersp(tc, d);
    return true;
}

// The surface normal the depth buffer itself describes, as GTAO takes it (fsGTAODepthNormal): on
// each axis the neighbour whose depth is closer, so a silhouette doesn't bend it. The horizons
// are measured on this depth surface. A legacy surface's G-buffer normal is its normal-mapped
// shading normal, and a PBR one's packed geometric normal is a few degrees coarse; with either,
// a flat floor's own pixels rose above the tilted tangent plane and the floor bounced its own
// image (reflections and all) onto itself in the pattern of its normal map: lines in shiny floors.
vec3 fsIndDepthNormal(vec2 tc, vec3 pos, vec3 fallback)
{
    vec2 px = 1.0 / fs_ind_full_res;
    vec3 pr, pl, pu, pd;
    bool r = fsIndNeighbour(tc + vec2(px.x, 0.0), pr);
    bool l = fsIndNeighbour(tc - vec2(px.x, 0.0), pl);
    bool u = fsIndNeighbour(tc + vec2(0.0, px.y), pu);
    bool d = fsIndNeighbour(tc - vec2(0.0, px.y), pd);
    if (!(r || l) || !(u || d))
    {
        return fallback;
    }
    vec3 dr = pr - pos;
    vec3 dl = pos - pl;
    vec3 du = pu - pos;
    vec3 dd = pos - pd;
    vec3 dx = (r && (!l || abs(dr.z) <= abs(dl.z))) ? dr : dl;
    vec3 dy = (u && (!d || abs(du.z) <= abs(dd.z))) ? du : dd;
    vec3 n = cross(dx, dy);
    float len = length(n);
    if (!(len > 1e-10))
    {
        return fallback;
    }
    return n / len;
}

#ifdef FS_IND_AO
// One depth sample folded into GTAO's running horizon cosine of a slice side, as fsGTAOHorizon
// (fsGTAOF.glsl) does it for a sample on screen and not sky
float fsIndAOHorizon(float raw_cos, float dist, float low_cos, float falloff_mul, float falloff_add, float horizon_cos)
{
    float weight = clamp(dist * falloff_mul + falloff_add, 0.0, 1.0);
    float sample_cos = mix(low_cos, raw_cos, weight);
    if (sample_cos > horizon_cos)
    {
        return sample_cos;
    }
    return raw_cos > horizon_cos ? horizon_cos : max(mix(horizon_cos, sample_cos, FS_IND_AO_THICKNESS), low_cos);
}

vec2 fsIndAOSignNotZero(vec2 v)
{
    return vec2(v.x >= 0.0 ? 1.0 : -1.0, v.y >= 0.0 ? 1.0 : -1.0);
}

// fsGTAOHalfF.glsl's encoding, which the upsample decodes
vec2 fsIndAOOctEncode(vec3 n)
{
    n /= abs(n.x) + abs(n.y) + abs(n.z);
    return n.z >= 0.0 ? n.xy : (1.0 - abs(n.yx)) * fsIndAOSignNotZero(n.xy);
}
#endif

void main()
{
    ivec2 full = min(ivec2(gl_FragCoord.xy) * 2, ivec2(fs_ind_full_res) - 1);
    vec2 tc = (vec2(full) + 0.5) / fs_ind_full_res;

    float depth = getDepth(tc);
    if (isFarDepth(depth))
    {
        frag_data[0] = vec4(0);
        frag_data[1] = vec4(0);
#ifdef FS_IND_AO
        frag_data[2] = vec4(1.0, -1.0, 0.0, 0.0); // sky: the upsample skips this texel
#endif
        return;
    }

    vec3 pos = getPositionWithDepth(tc, depth).xyz;
    float view_depth = max(-pos.z, 1e-4);
    vec3 v = normalize(-pos);
    vec3 geo_n = normalize(getGeoNorm(tc));
    vec3 n = fsIndDepthNormal(tc, pos, geo_n);
    if (dot(n, v) < 0.0)
    {
        n = -n;
    }

    // World radius to screen (inv_proj holds 1/P00 and 1/P11), capped in pixels
    vec2 radius_tc = fs_ind_params.x * 0.5 / (view_depth * vec2(inv_proj[0][0], inv_proj[1][1]));
    float radius_px = radius_tc.y * fs_ind_full_res.y;
    float clamp_scale = min(max(fs_ind_params.y, 1.0) / max(radius_px, 1e-4), 1.0);
    radius_tc *= clamp_scale;
    radius_px *= clamp_scale;
    // Under 2 pixels the indirect light and the bend are left at zero (the walk used to stop here)
    bool gi_on = radius_px >= 2.0;
    float radius = fs_ind_params.x * clamp_scale;

#ifdef FS_IND_AO
    // GTAO's own radius, pixel ceiling and falloff on the radius actually searched (fsCalcGTAO)
    vec2 ao_radius_tc = fs_gtao_radius * 0.5 / (view_depth * vec2(inv_proj[0][0], inv_proj[1][1]));
    float ao_radius_px = ao_radius_tc.y * fs_ind_full_res.y;
    float ao_clamp = min(max(ssao_max_radius, 1.0) / max(ao_radius_px, 1e-4), 1.0);
    ao_radius_tc *= ao_clamp;
    ao_radius_px *= ao_clamp;
    bool ao_on = ssao_factor > 0.0 && ao_radius_px >= 1.0;
    float ao_radius = fs_gtao_radius * ao_clamp;
    float ao_falloff_range = FS_IND_AO_FALLOFF * ao_radius;
    float ao_falloff_mul = -1.0 / ao_falloff_range;
    float ao_falloff_add = (ao_radius - ao_falloff_range) / ao_falloff_range + 1.0;
    // One walk serves both: it reaches the farther of the two on screen (both scale the same
    // vector). Samples past the indirect light's radius are left out of it below, and those past
    // GTAO's fade out of the AO through the falloff.
    if (ao_on && (!gi_on || ao_radius_px > radius_px))
    {
        radius_tc = ao_radius_tc;
        radius_px = ao_radius_px;
    }
    float ao_vis = 0.0;
#else
    const bool ao_on = false;
#endif

    if (!gi_on && !ao_on)
    {
        frag_data[0] = vec4(0.0, 0.0, 0.0, view_depth);
        frag_data[1] = vec4(0.0, 0.0, 0.0, view_depth);
#ifdef FS_IND_AO
        frag_data[2] = vec4(1.0, view_depth, fsIndAOOctEncode(geo_n));
#endif
        return;
    }

    // A different rotation and step offset every frame (golden ratio), so the frames blended
    // later cover different directions and distances. With GTAO taken from this walk and neither
    // TAA nor FSR on, the offset stays 0: a fixed pattern, as the separate GTAO pass used.
    vec2 frag_px = gl_FragCoord.xy;
    float slice_noise = fract(fsIndNoise(frag_px) + fs_ind_params.z);
    float step_noise = fract(fsIndNoise(frag_px.yx + 17.0) + fs_ind_params.z * 1.618034);
    if (fs_ind_params.w > 0.5)
    {   // fixed: two 4x4 ordered patterns, the step's turned and shifted so it doesn't follow the slice's
        ivec2 ip = ivec2(frag_px);
        slice_noise = fsIndBayer4(ip);
        step_noise = fsIndBayer4(ivec2(ip.y + 2, ip.x + 1));
    }
    float min_s = 2.0 / radius_px;

    vec3 bend = vec3(0.0);
    vec3 gi = vec3(0.0);

    // FSRenderSSGIDisocclusionSlices: where this point was last frame, and whether the blended result there is of it
    int slices = FS_IND_SLICES;
    if (fs_ind_boost_slices > FS_IND_SLICES)
    {
        bool have_history = false;
        if (fs_ind_hist_valid != 0)
        {
            vec4 prev = fs_ind_prev_clip * vec4(pos, 1.0);
            if (prev.w > 0.0)
            {
                vec2 prev_tc = prev.xy / prev.w * 0.5 + 0.5;
                if (all(greaterThanEqual(prev_tc, vec2(0.0))) && all(lessThanEqual(prev_tc, vec2(1.0))))
                {
                    float hist_z = fsIndHistZ(prev_tc);
                    have_history = hist_z > 0.0 && abs(hist_z - prev.w) < 0.1 * prev.w;
                }
            }
        }
        if (!have_history)
        {
            slices = min(fs_ind_boost_slices, 8);
        }
    }

    for (int slice = 0; slice < slices; ++slice)
    {
        float phi = (float(slice) + slice_noise) * (FS_IND_PI / float(slices));
        vec2 omega = vec2(cos(phi), sin(phi));

        vec3 dir = vec3(omega, 0.0);
        vec3 ortho_dir = normalize(dir - dot(dir, v) * v);
        vec3 axis = normalize(cross(ortho_dir, v));
        vec3 proj_n = n - axis * dot(n, axis);
        float proj_n_len = length(proj_n);

        float sign_n = sign(dot(ortho_dir, proj_n));
        float cos_n = clamp(dot(proj_n, v) / max(proj_n_len, 1e-4), 0.0, 1.0);
        float n_ang = sign_n * fsIndAcos(cos_n);
        float sin_n = sin(n_ang);

        // side 0 runs along +omega (positive angles), side 1 along -omega; each starts at the
        // tangent plane
        float h_side[2];
        h_side[0] = n_ang + FS_IND_HALF_PI;
        h_side[1] = n_ang - FS_IND_HALF_PI;
#ifdef FS_IND_AO
        // GTAO's horizons, as cosines from the view vector like fsGTAOF.glsl keeps them
        float ao_hc[2];
#endif
#ifdef FS_IND_VISBITS
        // the whole half circle's cosine-weighted share, and the sectors filled so far (AO and light apart, as each
        // has its own radius)
        float vb_arc_lo = fsIndArc(n_ang - FS_IND_HALF_PI, n_ang, cos_n, sin_n);
        float vb_total = vb_arc_lo + fsIndArc(n_ang + FS_IND_HALF_PI, n_ang, cos_n, sin_n);
        float vb_inv_total = 1.0 / max(vb_total, 1e-5);
        uint vb_ao = 0u;
        uint vb_gi = 0u;
#endif

        for (int side = 0; side < 2; ++side)
        {
            float sgn = side == 0 ? 1.0 : -1.0;
            float h = h_side[side];
#if defined(FS_SSGI) && !defined(FS_IND_VISBITS)
            // the arc value at the current horizon, carried along with it, so each raise evaluates
            // only the new horizon's
            float arc_h = fsIndArc(h, n_ang, cos_n, sin_n);
#endif
#ifdef FS_IND_AO
            // the tangent plane on this side: cos(n_ang + pi/2) = -sin(n_ang) along +omega,
            // cos(n_ang - pi/2) = sin(n_ang) along -omega
            float ao_low = side == 0 ? -sin_n : sin_n;
            float ao_h = ao_low;
#endif
            for (int i = 0; i < FS_IND_STEPS; ++i)
            {
                float s = (float(i) + step_noise) / float(FS_IND_STEPS);
                s = s * s + min_s;
                vec2 stc = tc + sgn * omega * radius_tc * s;
                if (any(lessThan(stc, vec2(0.0))) || any(greaterThan(stc, vec2(1.0))))
                {
#ifdef FS_IND_AO
                    // This step and every one after it are off screen. GTAO takes each as an
                    // empty sample that eases the horizon down by the thickness share.
                    ao_h = ao_low + (ao_h - ao_low) * pow(1.0 - FS_IND_AO_THICKNESS, float(FS_IND_STEPS - i));
#endif
                    break;
                }
                // On a texel centre: the depth read there is that texel's, and unprojected anywhere
                // else in the texel it lands off the surface, by half a pixel's depth step (a lot on
                // a floor seen at a low angle), above or below it at random
                stc = (min(floor(stc * fs_ind_full_res), fs_ind_full_res - 1.0) + 0.5) / fs_ind_full_res;
                float sd = getDepth(stc);
                if (isFarDepth(sd))
                {
#ifdef FS_IND_AO
                    ao_h = mix(ao_h, ao_low, FS_IND_AO_THICKNESS); // sky: an empty sample, as in GTAO
#endif
                    continue;
                }
                vec3 delta = fsPositionWithDepthPersp(stc, sd) - pos;
                float dist = length(delta);
#ifdef FS_IND_VISBITS
                // the sample's sectors, front face to back face: shared by the AO and the light below. A sample
                // under about 1 degree off this pixel's plane is the same surface, as the light's test has it.
                uint vb_bits = 0u;
                if (dot(delta, n) > 0.02 * dist)
                {
                    vec3 back = delta - v * fs_ind_vb_thickness;
                    float u0 = fsIndVBShare(fsIndVBAngle(delta, v, sgn, n_ang), n_ang, cos_n, sin_n, vb_arc_lo, vb_inv_total);
                    float u1 = fsIndVBShare(fsIndVBAngle(back, v, sgn, n_ang), n_ang, cos_n, sin_n, vb_arc_lo, vb_inv_total);
#ifdef FS_IND_AO
                    if (ao_on)
                    {
                        // GTAO's falloff: past its start the sample thins from its back face towards its front
                        float w = clamp(dist * ao_falloff_mul + ao_falloff_add, 0.0, 1.0);
                        vb_ao |= fsIndVBBits(u0, mix(u0, u1, w));
                    }
#endif
                    vb_bits = fsIndVBBits(u0, u1);
                }
#else
#ifdef FS_IND_AO
                if (ao_on)
                {
                    float ao_dist = max(dist, 1e-5);
                    ao_h = fsIndAOHorizon(dot(delta, v) / ao_dist, ao_dist, ao_low, ao_falloff_mul, ao_falloff_add, ao_h);
                }
#endif
#endif
                if (!gi_on || dist < 1e-4 || dist > radius)
                {
                    continue;
                }
#if defined(FS_IND_VISBITS) && defined(FS_SSGI)
                // the sectors this sample is the first to fill (the walk runs near to far): its share of the light
                uint vb_new = vb_bits & ~vb_gi;
                vb_gi |= vb_bits;
                if (vb_new != 0u)
                {
                    vec4 prev = fs_ind_prev_clip * vec4(pos + delta, 1.0);
                    vec2 ptc = prev.w > 0.0 ? prev.xy / prev.w * 0.5 + 0.5 : vec2(-1.0);
                    if (fs_ind_scene_valid != 0 && all(greaterThanEqual(ptc, vec2(0.0))) && all(lessThanEqual(ptc, vec2(1.0))))
                    {
                        float facing = clamp(dot(getNorm(stc).xyz, -delta / dist), 0.0, 1.0);
                        if (facing > 0.0 && fsIndSenderSeen(ptc, prev.w))
                        {
                            float share = fsIndVBCount(vb_new) * (1.0 / 32.0) * vb_total;
                            float falloff = 1.0 - smoothstep(0.6 * radius, radius, dist);
                            vec3 light = textureLod(sceneMap, ptc, 0.0).rgb;
                            float lum = dot(light, vec3(0.2126, 0.7152, 0.0722));
                            light *= min(1.0, 8.0 / max(lum, 1e-4));
                            gi += light * (share * facing * falloff * proj_n_len);
                        }
                    }
                }
#endif
                // the sample's angle from the view vector within the slice, clamped to the
                // normal's hemisphere
                float sample_h = sgn * fsIndAcos(clamp(dot(delta, v) / dist, -1.0, 1.0));
                sample_h = n_ang + clamp(sample_h - n_ang, -FS_IND_HALF_PI, FS_IND_HALF_PI);
                bool raises = side == 0 ? sample_h < h : sample_h > h;
                if (!raises)
                {
                    continue;
                }
#if defined(FS_SSGI) && !defined(FS_IND_VISBITS)
                // Every rejection below only skips the light: the sample still hides the arc, so
                // the horizon (and its arc value) moves to it all the same (h below), and the bent
                // normal depends on that.
                float arc_s = fsIndArc(sample_h, n_ang, cos_n, sin_n);
                // A sample that barely rises off this pixel's plane (under about 1 degree) is the
                // same surface, within the depth buffer's precision: it sends no light this way,
                // and its colour would only be this surface's own reflection read back. Tested
                // first, as it is the cheapest.
                if (dot(delta, n) > 0.02 * dist)
                {
                    // the sample is fetched where it was in the last frame's image: at its own place in
                    // this frame's, the colour bleed smeared behind the camera as it moved. One matrix
                    // (fs_ind_prev_clip, the product taken on the CPU), not two
                    vec4 prev = fs_ind_prev_clip * vec4(pos + delta, 1.0);
                    vec2 ptc = prev.w > 0.0 ? prev.xy / prev.w * 0.5 + 0.5 : vec2(-1.0);
                    // Off the last frame's image (behind its camera, or past its edge, as camera turns
                    // bring in every frame): no light from it. Reading this frame's position in last
                    // frame's image took whatever was there.
                    if (fs_ind_scene_valid != 0 && all(greaterThanEqual(ptc, vec2(0.0))) && all(lessThanEqual(ptc, vec2(1.0))))
                    {
                        vec3 ldir = -delta / dist;
                        float facing = clamp(dot(getNorm(stc).xyz, ldir), 0.0, 1.0);
                        // a surface turned away sends nothing this way: no colour fetch for it, nor for one that
                        // something else stood in front of last frame
                        if (facing > 0.0 && fsIndSenderSeen(ptc, prev.w))
                        {
                            // the share of the arc this sample now hides, and the light its surface
                            // sends back toward the pixel
                            float share = abs(arc_h - arc_s);
                            // fades out toward the edge of the radius, so the bounce has no hard edge there
                            float falloff = 1.0 - smoothstep(0.6 * radius, radius, dist);
                            vec3 light = textureLod(sceneMap, ptc, 0.0).rgb;
                            // a single very bright sample (a lamp, the sun's glint) would speckle the result
                            float lum = dot(light, vec3(0.2126, 0.7152, 0.0722));
                            light *= min(1.0, 8.0 / max(lum, 1e-4));
                            gi += light * (share * facing * falloff * proj_n_len);
                        }
                    }
                }
                arc_h = arc_s;
#endif
                h = sample_h;
            }
            h_side[side] = h;
#ifdef FS_IND_AO
            ao_hc[side] = ao_h;
#endif
        }

#if defined(FS_IND_AO) && defined(FS_IND_VISBITS)
        // the share of the half circle left empty
        ao_vis += proj_n_len * vb_total * (1.0 - fsIndVBCount(vb_ao) * (1.0 / 32.0));
#elif defined(FS_IND_AO)
        // fsCalcGTAO's end of a slice: horizon angles clamped to the normal's hemisphere, lowered
        // by the angle bias, and the cosine-weighted visible arc
        float ao_h0 = -fsIndAcos(ao_hc[1]);
        float ao_h1 =  fsIndAcos(ao_hc[0]);
        ao_h0 = n_ang + clamp(ao_h0 - n_ang, -FS_IND_HALF_PI, FS_IND_HALF_PI);
        ao_h1 = n_ang + clamp(ao_h1 - n_ang, -FS_IND_HALF_PI, FS_IND_HALF_PI);
        ao_h0 = max(ao_h0 - FS_IND_AO_ANGLE_BIAS, n_ang - FS_IND_HALF_PI);
        ao_h1 = min(ao_h1 + FS_IND_AO_ANGLE_BIAS, n_ang + FS_IND_HALF_PI);
        ao_vis += proj_n_len * (fsIndArc(ao_h0, n_ang, cos_n, sin_n) + fsIndArc(ao_h1, n_ang, cos_n, sin_n));
#endif

        // the middle of the open arc against the middle of the unoccluded one (the normal)
        float h_mid = 0.5 * (h_side[0] + h_side[1]);
        vec3 bent_dir = v * cos(h_mid) + ortho_dir * sin(h_mid);
        vec3 normal_dir = v * cos(n_ang) + ortho_dir * sin_n; // sin_n is sin(n_ang) above
        bend += (bent_dir - normal_dir) * proj_n_len;
    }

    // Both sides of each slice already add up to the whole hemisphere's share, so the slices
    // average
    gi /= float(slices);
    bend /= float(slices);

    frag_data[0] = vec4(max(gi, vec3(0.0)), view_depth);
    frag_data[1] = vec4(bend, view_depth);
#ifdef FS_IND_AO
    float ao = 1.0;
    if (ao_on)
    {
        // fsCalcGTAO's exponent and strength (pow(0, 0) is undefined)
        ao = pow(clamp(ao_vis / float(slices), 0.0, 1.0), max(fs_gtao_intensity, 0.05));
        ao = mix(1.0, ao, clamp(ssao_factor / 0.3, 0.0, 1.0));
    }
    frag_data[2] = vec4(ao, view_depth, fsIndAOOctEncode(geo_n));
#endif
}
