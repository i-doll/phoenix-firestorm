/**
 * @file fsFSRReactiveC.glsl
 * @brief FSRenderFSRReactive: FSR 3.1's reactive mask, where blended alpha changed the scene this frame.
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

// Built with "#version 430 core" (fsfsr.cpp). As the FidelityFX SDK's automatic reactive mask: the largest channel
// difference between the scene without blended alpha (FSTAA's copy) and with it, after a simple tone curve, scaled
// and kept below 0.9 (1 would drop the history outright). Particles, water, glass and blended hair then lean on this
// frame instead of a history their motion vectors don't describe.

layout(local_size_x = 8, local_size_y = 8) in;

layout(binding = 0, r8) uniform writeonly image2D fs_rx_out;
layout(binding = 1, r16f) uniform writeonly image2D fs_rx_contrib_out;  // this frame's alpha contribution, for the next
uniform sampler2D fs_rx_pre;    // the HDR scene before blended alpha
uniform sampler2D fs_rx_post;   // and after it
uniform sampler2D fs_rx_prev;   // last frame's alpha contribution (fs_rx_contrib_out then)
uniform ivec2 fs_rx_size;
uniform float fs_rx_scale;
uniform float fs_rx_still;      // 1: the camera didn't move since last frame and fs_rx_prev is valid
uniform float fs_rx_history;    // 1: fs_rx_prev is last frame's (the camera may have moved): reprojected by the motion vectors
uniform sampler2D fs_rx_motion; // the motion vectors (RG16F, UV), when fs_rx_use_motion
uniform float fs_rx_use_motion;
uniform sampler2D fs_rx_hair;   // FSMotionVectors::riggedAlphaMask, when fs_rx_use_hair
uniform float fs_rx_use_hair;
uniform sampler2D fs_rx_media;  // where media plays (fsfsr.cpp build_media_mask), when fs_rx_media_reactive > 0
uniform float fs_rx_media_reactive;
uniform sampler2D fs_rx_pre_weather; // the scene before the falling rain or snow (fsfsr.cpp capturePreWeather)
uniform float fs_rx_use_weather;
// How strongly the falling weather counts: a faint rain streak changes its pixels by a few percent, which left it
// in FSR's history, where it faded, smeared and lagged
#define FS_RX_WEATHER_GAIN 8.0

vec3 tonemap(vec3 c)
{
    c = max(c, vec3(0.0));
    return c / (1.0 + max(max(c.r, c.g), c.b));
}

void main()
{
    ivec2 p = ivec2(gl_GlobalInvocationID.xy);
    if (p.x >= fs_rx_size.x || p.y >= fs_rx_size.y)
    {
        return;
    }
    vec3 a = tonemap(texelFetch(fs_rx_pre, p, 0).rgb);
    vec3 b = tonemap(texelFetch(fs_rx_post, p, 0).rgb);
    vec3 d = abs(a - b);
    float contrib = max(max(d.r, d.g), d.b);
    if (isnan(contrib))
    {
        contrib = 0.0;
    }
    imageStore(fs_rx_contrib_out, p, vec4(contrib));
    // Only as far as the contribution changed since last frame, where last frame's is found: a pane of glass
    // or still water that stays put is part of the picture FSR can accumulate, and marking it let the raw jittered
    // scene behind it through every frame. Particles, moving alpha and animated water still change it.
    // Not only while the camera stands still: every blended draw writes its own motion now (fsmotionobjects.cpp), so
    // last frame's contribution is fetched where the motion vectors say this pixel was. Turning or walking marked every
    // blended pixel fully reactive instead, and FSR showed trees and hair from the raw jittered frame: they jumped by
    // the jitter every frame the camera moved.
    float r = contrib;
    bool reproject = fs_rx_history > 0.5 && fs_rx_use_motion > 0.5;   // a still camera's pixels have no motion
    if (fs_rx_still > 0.5 || reproject)
    {
        // A change counts only past what the jitter alone moves it by: alpha over alpha (leaves, hair cards, a pane in
        // front of foliage) has fine detail each jitter position samples differently, so its contribution changes a
        // little every frame. That is bounded by its range over the 3x3 neighbourhood (each neighbour is a sample a
        // pixel away; the jitter moves samples by less), so only a change beyond that range is a real one.
        float lo = contrib;
        float hi = contrib;
        for (int i = 0; i < 9; ++i)
        {
            ivec2 q = clamp(p + ivec2(i % 3, i / 3) - 1, ivec2(0), fs_rx_size - 1);
            vec3 qa = tonemap(texelFetch(fs_rx_pre, q, 0).rgb);
            vec3 qb = tonemap(texelFetch(fs_rx_post, q, 0).rgb);
            vec3 qd = abs(qa - qb);
            float qc = max(max(qd.r, qd.g), qd.b);
            if (!isnan(qc))
            {
                lo = min(lo, qc);
                hi = max(hi, qc);
            }
        }
        float prev = -1.0;
        if (!reproject)
        {
            prev = texelFetch(fs_rx_prev, p, 0).r;
        }
        else
        {
            // where this pixel was last frame (the vectors: previous UV - current UV), bilinear over the texels
            vec2 mv = texelFetch(fs_rx_motion, p, 0).rg * vec2(fs_rx_size);
            vec2 q = vec2(p) + mv;
            if (all(greaterThanEqual(q, vec2(0.0))) && all(lessThanEqual(q, vec2(fs_rx_size - 1))))
            {
                ivec2 t = ivec2(floor(q));
                vec2 w = q - vec2(t);
                ivec2 t1 = min(t + 1, fs_rx_size - 1);
                float c00 = texelFetch(fs_rx_prev, t, 0).r;
                float c10 = texelFetch(fs_rx_prev, ivec2(t1.x, t.y), 0).r;
                float c01 = texelFetch(fs_rx_prev, ivec2(t.x, t1.y), 0).r;
                float c11 = texelFetch(fs_rx_prev, t1, 0).r;
                prev = mix(mix(c00, c10, w.x), mix(c01, c11, w.x), w.y);
            }
        }
        if (prev >= 0.0)
        {
            // A rise is capped by this frame's contribution, a fall by last frame's: smoke or a moving pane that
            // just left the pixel has none now, and taking the smaller of that and the change left the pixel it
            // vacated unmarked, where FSR's history still held it
            float rise = max(lo - prev, 0.0);
            float fall = max(prev - hi, 0.0);
            r = max(min(contrib, rise * 4.0), min(prev, fall * 4.0));
        }
        // Where the motion differs across the pixel's neighbours (the outline of something moving otherwise than what
        // is behind it: an avatar turning, its blended hair, a leaf against the sky while walking): fully reactive as
        // before. Blended draws write their motion only where mostly opaque, so the soft tips around them carry what is
        // behind and FSR's history trailed them: the hair jumped as the avatar turned. Not where everything moves alike
        // (the camera turning, or the inside of one moving thing): their history follows them.
        // As far as the motion differs: the trail a wrong vector leaves is that long, and under half a pixel it is less
        // than the jitter the raw frame shakes by. Walking or orbiting moves every leaf a little otherwise than the sky
        // behind it, and a whole tree of leaf outlines went fully reactive and shook; an avatar turning is pixels apart.
        if (fs_rx_use_motion > 0.5)
        {
            vec2 centre_mv = texelFetch(fs_rx_motion, p, 0).rg * vec2(fs_rx_size);
            float spread = 0.0;
            for (int i = 0; i < 9; ++i)
            {
                ivec2 q = clamp(p + ivec2(i % 3, i / 3) - 1, ivec2(0), fs_rx_size - 1);
                vec2 mv = texelFetch(fs_rx_motion, q, 0).rg * vec2(fs_rx_size);
                spread = max(spread, length(mv - centre_mv));
            }
            r = max(r, max(contrib, prev) * smoothstep(0.5, 2.0, spread)); // last frame's too: what moved away
        }
    }
    r *= fs_rx_scale;
    // Rigged alpha (hair) that wrote its own motion, matching its depth: its history is described, so FSR keeps it
    // instead of showing the raw jittered frame (the hair shook as the avatar turned and the camera swung with it).
    // Only where the hair covers the pixel nearly whole (the mask is its layers' total coverage): a soft edge is part
    // background, which moves otherwise, and reprojected with the hair's motion it ghosted and jumped around the
    // outline of hair and blended skirts. Those pixels keep their reactivity, fading to the cap from half to 90% covered.
    if (fs_rx_use_hair > 0.5)
    {
        float cover = texelFetch(fs_rx_hair, p, 0).r;
        r = min(r, mix(1.0, 0.15, smoothstep(0.5, 0.9, cover)));
    }
    // Media playing on a prim: its picture changes without moving, which the history can't follow
    if (fs_rx_media_reactive > 0.0)
    {
        r = max(r, texelFetch(fs_rx_media, p, 0).r * fs_rx_media_reactive);
    }
    // Falling rain and snow: each drop is somewhere else every frame, which no history follows
    if (fs_rx_use_weather > 0.5)
    {
        vec3 dw = abs(tonemap(texelFetch(fs_rx_pre_weather, p, 0).rgb) - b);
        r = max(r, max(max(dw.r, dw.g), dw.b) * FS_RX_WEATHER_GAIN);
    }
    imageStore(fs_rx_out, p, vec4(clamp(r, 0.0, 0.9)));
}
