/**
 * @file fsTAAOverlayDepthF.glsl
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
 * $/LicenseInfo$
 */

/*[EXTRA_CODE_HERE]*/

// Temporal anti-aliasing (FSRenderTAA, fstaa.h): the depth the selection highlights and debug
// displays are tested against, now that they are drawn after the resolve with the plain
// projection. The scene's depth was rasterised with this frame's jitter, so each texel shows the
// scene up to half a pixel away from where the plain projection puts that pixel. For every pixel
// this writes the nearest of the four texels around the pixel's own centre (where the jitter drew
// it): whatever covers that centre is in front of the overlay, whichever way the jitter fell.

out vec4 frag_color;

uniform sampler2D depthMap;         // the scene's depth, rasterised with the jitter
uniform vec2 screen_res;            // the size of the target written
uniform vec2 fs_taa_jitter_ndc;     // this frame's jitter, NDC
uniform int fs_overlay_far;         // <FS:Trish/> the farthest of a fixed window instead (see main); 1 whenever it is built
// <FS:Trish> With fs_overlay_far: the history that steadies it while the camera holds still (fstaa.cpp build_overlay_depth)
uniform sampler2D fs_overlay_hist;  // last frame's two windows (RG), at this target's size
uniform int fs_overlay_use_hist;    // 1: the camera didn't move and fs_overlay_hist is last frame's
uniform int fs_overlay_phase;       // frames into the windows, 0 to 2 * fs_overlay_period - 1
uniform int fs_overlay_period;      // the jitter's sequence length
uniform sampler2D fs_overlay_motion;    // the motion vectors (RG16F, UV) at the depth's size, when fs_overlay_use_motion
uniform int fs_overlay_use_motion;
// </FS:Trish>

float nearer(float a, float b)
{
#ifdef REVERSE_Z
    return max(a, b);   // depth 1 at the near plane
#else
    return min(a, b);
#endif
}

// <FS:Trish/>
float farther(float a, float b)
{
#ifdef REVERSE_Z
    return min(a, b);
#else
    return max(a, b);
#endif
}

void main()
{
    ivec2 size = textureSize(depthMap, 0);
    ivec2 last = max(size - 1, ivec2(0));
    // <FS:Trish> TAA and FSR: the overlays drawn after the resolve or the present (outlines, parcel lines, beacons) are
    // unjittered over a picture that no longer moves, so any choice of depth that follows the jitter shows.
    if (fs_overlay_far != 0)
    {
        // Each of the 3x3 render texels around the pixel's own centre is first put back where the plain projection
        // has it: the bilinear blend of the four jittered texels around that point, which on a surface is its depth
        // there exactly, whatever the jitter. The farthest of them, a hair further still, is what the overlays test:
        // what lies on a surface passes every frame, what stands in front still hides them but for a pixel's fringe.
        vec2 centre = gl_FragCoord.xy * (vec2(size) / max(screen_res, vec2(1.0)));
        vec2 shift = fs_taa_jitter_ndc * 0.5 * vec2(size);
        vec2 base = floor(centre - 0.5) - 1.0;
        float f = -1.0;
        for (int y = 0; y < 3; ++y)
        {
            for (int x = 0; x < 3; ++x)
            {
                vec2 q = base + vec2(x, y) + 0.5 + shift - 0.5;   // the point's position in the jittered texels
                ivec2 t = ivec2(floor(q));
                vec2 w = q - floor(q);
                float a00 = texelFetch(depthMap, clamp(t, ivec2(0), last), 0).r;
                float a10 = texelFetch(depthMap, clamp(t + ivec2(1, 0), ivec2(0), last), 0).r;
                float a01 = texelFetch(depthMap, clamp(t + ivec2(0, 1), ivec2(0), last), 0).r;
                float a11 = texelFetch(depthMap, clamp(t + ivec2(1, 1), ivec2(0), last), 0).r;
                float d = mix(mix(a00, a10, w.x), mix(a01, a11, w.x), w.y);
#ifdef REVERSE_Z
                f = (f < 0.0) ? d : min(f, d);
#else
                f = (f < 0.0) ? d : max(f, d);
#endif
            }
        }
        // <FS:Trish> Next to an edge the window still sees a background texel in some jitter positions and not in
        // others, so what stands in front hid the overlays one frame and not the next (parcel lines, outlines and name
        // tags shook along silhouettes under FSR). While the camera holds still, the farthest over a whole jitter
        // cycle: two windows of twice its length, each restarting a cycle after the other, the older one used, so
        // every pixel always has at least a full cycle in it. Where something moves (a pixel or its neighbours) it
        // starts over, so a passing avatar doesn't leave the overlays showing through where it was.
        vec2 windows = vec2(f);
        if (fs_overlay_use_hist != 0)
        {
            bool moving = false;
            if (fs_overlay_use_motion != 0)
            {
                ivec2 msize = textureSize(fs_overlay_motion, 0);
                ivec2 mc = ivec2(centre);
                for (int i = 0; i < 9; ++i)
                {
                    ivec2 m = clamp(mc + ivec2(i % 3, i / 3) - 1, ivec2(0), msize - 1);
                    moving = moving || length(texelFetch(fs_overlay_motion, m, 0).rg * vec2(msize)) > 0.05;
                }
            }
            if (!moving)
            {
                vec2 h = texelFetch(fs_overlay_hist, ivec2(gl_FragCoord.xy), 0).rg;
                windows.x = (fs_overlay_phase == 0) ? f : farther(h.x, f);
                windows.y = (fs_overlay_phase == fs_overlay_period) ? f : farther(h.y, f);
                bool first_older = fs_overlay_phase >= fs_overlay_period - 1 && fs_overlay_phase <= 2 * fs_overlay_period - 2;
                f = first_older ? windows.x : windows.y;
            }
        }
        frag_color = vec4(windows, 0.0, 0.0);
        // </FS:Trish>
#ifdef REVERSE_Z
        gl_FragDepth = f * 0.999;
#else
        gl_FragDepth = min(f + (1.0 - f) * 0.002, 1.0);
#endif
        //frag_color = vec4(0.0);   // <FS:Trish/> the history, above
        return;
    }
    // </FS:Trish>
    // This pixel's centre in the depth texture's texels (it may be sized differently), moved to
    // where the jittered projection drew that point
    vec2 pos = gl_FragCoord.xy * (vec2(size) / max(screen_res, vec2(1.0))) + fs_taa_jitter_ndc * 0.5 * vec2(size);
    ivec2 base = ivec2(floor(pos - 0.5));   // the 2x2 texels around it

    float d0 = texelFetch(depthMap, clamp(base, ivec2(0), last), 0).r;
    float d1 = texelFetch(depthMap, clamp(base + ivec2(1, 0), ivec2(0), last), 0).r;
    float d2 = texelFetch(depthMap, clamp(base + ivec2(0, 1), ivec2(0), last), 0).r;
    float d3 = texelFetch(depthMap, clamp(base + ivec2(1, 1), ivec2(0), last), 0).r;

    // <FS:Trish> On one plane the depth buffer's value is affine in screen position, so the four texels' bilinear
    // blend at this pixel's centre is that plane's depth exactly, whichever way the jitter fell: lines lying on the
    // ground (parcel lines, outlines) test the same every frame instead of flickering through it. Where the four
    // aren't one plane (d0 + d3 differs from d1 + d2: an edge), the nearest, as before.
    //gl_FragDepth = nearer(nearer(d0, d1), nearer(d2, d3));
    float lo = min(min(d0, d1), min(d2, d3));
    float hi = max(max(d0, d1), max(d2, d3));
    if (abs(d0 + d3 - d1 - d2) <= 0.05 * (hi - lo) + 1e-7)
    {
        vec2 f = clamp(pos - 0.5 - vec2(base), vec2(0.0), vec2(1.0));
        float d = mix(mix(d0, d1, f.x), mix(d2, d3, f.x), f.y);
        // a hair further away (about 0.1% of the distance): a line drawn on the surface itself then passes every
        // frame, instead of by the rounding of the blend, which the jitter changed
#ifdef REVERSE_Z
        gl_FragDepth = d * 0.999;
#else
        gl_FragDepth = min(d + (1.0 - d) * 0.002, 1.0);
#endif
    }
    else
    {
        // An edge: the nearest over the 4x4 texels around the pixel's own (unjittered) centre. The four around the
        // jittered position changed with the jitter, so an outline along the edge was in front some frames and
        // behind others; a window wider than the jitter's reach sees the same surfaces every frame.
        vec2 centre = gl_FragCoord.xy * (vec2(size) / max(screen_res, vec2(1.0)));
        ivec2 b4 = ivec2(floor(centre - 0.5)) - ivec2(1);
        float n = d0;
        for (int y = 0; y < 4; ++y)
        {
            for (int x = 0; x < 4; ++x)
            {
                n = nearer(n, texelFetch(depthMap, clamp(b4 + ivec2(x, y), ivec2(0), last), 0).r);
            }
        }
        gl_FragDepth = n;
    }
    // </FS:Trish>
    frag_color = vec4(0.0);     // the target has no colour attachment
}
