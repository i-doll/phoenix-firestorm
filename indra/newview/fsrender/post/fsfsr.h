/**
 * @file fsfsr.h
 * @brief FSRenderFSR: AMD FidelityFX Super Resolution 3.1 upscaling (fsr3gl, indra/fsr3gl).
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

#ifndef FS_FSR_H
#define FS_FSR_H

#include "stdtypes.h"

class LLRenderTarget;   // <ID:Weather/>

// FSR 3.1 upscaling of the main view. With FSRenderFSR on:
//  - the main view's screen targets are allocated at 1 / ratio of the window on each axis (FSRenderFSRRatio, in
//    hundredths: 100 native AA, 120, 135, 150, 175, 200, 300), through
//    FSDynamicResolution::scaleMainTarget, multiplied by dynamic resolution's own scale when that is on too;
//  - FSTAA runs without its resolve, only for its jitter (FSR's Halton sequence and phase count) and the
//    overlay depth it builds for a jittered scene; FXAA, SMAA and CAS are skipped (FSR anti-aliases and sharpens);
//  - motion vectors are made (FSMotionVectors::enabled);
//  - at PostAfterAntiAlias (tone mapped, glow and depth of field done; before the lens effects, grain and vignette,
//    which FSR would otherwise accumulate over frames) the image, its depth, its motion vectors and a reactive mask go
//    to fsr3gl's upscaler, which writes a window sized image; the post chain goes on at window size in a pair of
//    window sized targets (the finishing effects, then the present copies it 1:1);
//  - the reactive mask (FSRenderFSRReactive), built at PostHDRScene: where blended alpha changed the HDR scene
//    (TAA's copy before alpha against the scene after it), FSR leans on this frame (particles, water, glass).
// Snapshots render at full resolution without it. Windows only for now (FS_HAVE_FSR3GL): fsr3gl reaches GL
// through the viewer's function pointers, which FSGLStream proxies when the render thread is on.
namespace FSFSR
{
    // Built in, and the GL can run it (4.5 or later)
    bool supported();
    // FSRenderFSR, supported, deferred rendering with HDR
    bool wanted();
    // display(), every frame before the screen texture resize check: the render scale it needs this frame
    // (full for snapshots), and a reallocation of the screen targets when that changed
    void beginFrame(bool for_snapshot);
    // The scale the main view's targets are allocated at on each axis (1 when off)
    F32 appliedScale();
    // FSR upscales this frame (FSTAA's jitter is on for it); false before FSTAA::beginFrame decided
    bool frameActive();
    // FSTAA::beginFrame: whether its jitter should run for FSR, and this frame's offset in render pixels
    // ([-0.5, 0.5], fsr3gl's Halton sequence and phase count for this render to display ratio)
    bool jitterWanted();
    // FSR runs and its reactive mask is on: FSTAA keeps its copy of the scene before blended alpha
    bool reactiveWanted();
    // <ID:Weather> For a PostHDRScene pass before the reactive mask: the media mask, cleared once this frame, where it
    // marks what moves without motion vectors (falling rain), so FSR shows this frame there. Null without FSR this frame.
    LLRenderTarget* idMovingMask(U32 width, U32 height);
    // </ID:Weather>
    void nextJitter(U32 render_width, F32& px_x, F32& px_y);
    // The length of the jitter sequence nextJitter last stepped through (8 before the first)
    U32 jitterPhases();
    // The texture LOD bias for the jittered draws: log2 of the render scale, plus FSRenderTAATextureBias
    F32 lodBias();

    // Frame generation (FSRenderFSRFrameGen): every real frame is shown after a frame interpolated halfway
    // between it and the one before, so the window shows twice the frames rendered. Needs FSR running and the
    // render thread (FSRenderThread).
    // Each real frame: the upscale pass also records fsr3gl's frame generation inputs (depth, motion vectors);
    // at the swap, beforeSwap() (main thread, after the UI is drawn) records, in stream order: a copy of the back
    // buffer (the whole window: W; its world view: F, the frame with UI), the interpolation from FSR's output
    // without UI (H) and F into I (fsr3gl puts the UI of F back over it), I into the world view of the back
    // buffer, first_swap(value) through FSGLStream::recordCall (the render thread presents I, then holds the
    // real frame back by half the frame time without vsync; with vsync the next swap's vblank spaces them),
    // and W back into the back buffer. The caller's own present then shows the real frame. Returns false when
    // nothing was recorded (no interpolation this frame: off, reset, first frame, sizes changed): present as usual.
    bool frameGenWanted();
    // Behind the loading screen (display(), before STATE_STARTED): makes the context for the window's world view now,
    // so its shader builds don't land in the first frames in world. Once; a later size change only resizes it.
    void prewarm();
    // FSRenderFSRFrameGenAdaptive is on with it: dynamic resolution's timer must run for the decision
    bool frameGenNeedsTiming();
    // Frame generation on for every frame (not adaptive) and showing frames: the controllers aim at half the target
    bool frameGenHalvesTarget();
    // FSRenderFSR and supported(), whatever happened at run time: what the shaders are built for (FS_TAA_LOD_BIAS)
    bool configured();
    bool frameGenActive();  // interpolated frames are being shown (real frames are half the displayed ones)
    // FSRenderFSRFrameGenHalveLimit: while frame generation shows frames, the rendered frame rate the limiter holds to
    // (main loop, llappviewer.cpp) so the frames shown meet the cap: half the lowest of the frame budget's target
    // (FSDynamicResolution::targetFPS: FSRenderDynamicResolutionTargetFPS, else the limit), the frame rate limit when
    // on, and the refresh. 0 when it doesn't apply (45 rendered no longer show as 90 under a 60 cap, but as 60).
    F32 frameGenRenderedCap();
    bool frameGenHalvesLimit();     // frameGenRenderedCap() > 0
    // overlap (vsync off): nothing presented here and W isn't copied back; the caller presents the generated frame
    // and schedules the real one (FSGLStream::scheduleOnRender) from W (frameGenWindow), so the render thread replays
    // the next frame while it waits instead of sleeping half a frame
    bool beforeSwap(void (*first_swap)(U64), U64 value, bool overlap);
    // display(), after render_hud_elements (selection outlines, beacons, parcel lines), before the HUDs and the UI:
    // frame generation's copy of the world view without UI, so those lines move with the world in generated frames
    void afterWorldOverlays();
    // The window copy with UI (W) of the frame beforeSwap just handled: its texture and size
    void frameGenWindow(U32& texture, S32& width, S32& height);
    // Frames generated and shown a second since the last call (the status bar's FPS display, once a second)
    F32 takeGeneratedRate();
}

#endif // FS_FSR_H
