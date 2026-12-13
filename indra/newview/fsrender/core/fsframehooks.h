/**
 * @file fsframehooks.h
 * @brief Named points in the main view's frame where render passes can be added, in order, each timed.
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

#ifndef FS_FRAMEHOOKS_H
#define FS_FRAMEHOOKS_H

#include "stdtypes.h"
#include "llfasttimer.h"

#include <functional>

class LLPipeline;
class LLRenderTarget;

// The main view's frame, in order, with the points new passes attach to. The existing passes stay where
// they are (display(), the lighting and shadow stages, FSPostChain); a new one registers at the point it
// belongs and runs there every main view frame, inside its own CPU block timer and GPU zone, so it shows in
// the long frame log, the profile and FSGPUTimings with no extra code.
//
//   BeforeShadows       culled; FSFrameData has this frame's camera history, resolutions and jitter
//   AfterShadows        sun, projector and point light shadow maps drawn
//   AfterGBuffer        the G-buffer and its depth are complete (motion vectors, caustics)
//   BeforeLighting      screen-space reflections traced and filtered
//   BeforeForward       sun, sky, probes and local lights in the scene buffer; alpha, water and glow next
//   AfterWater          (ID) the water and the haze drawn, the post-water alpha next; the screen target is bound,
//                       jittered, its depth readable in place with depth test and writes off
//   PostHDRScene        the lit HDR scene with its alpha, after TAA's resolve, before bloom, exposure and tone
//                       mapping (*mSource is the screen target; FSR builds its reactive mask here)
//   PostAfterAntiAlias  display encoded and anti-aliased (FXAA, SMAA or TAA); FSR's upscale, after which *mSource and
//                       *mTarget are a window sized pair: later passes size themselves from their target
//   PostAfterFinishing  lens effects, vignette and snapshot frame applied; what present shows next
//   AfterPresent        on the back buffer, before the UI (frame generation)
enum class FSFramePoint : U8
{
    BeforeShadows,
    AfterShadows,
    AfterGBuffer,
    BeforeLighting,
    BeforeForward,
    AfterWater, // <ID:Weather/>
    PostHDRScene,
    PostAfterAntiAlias,
    PostAfterFinishing,
    AfterPresent,
    COUNT
};

struct FSFrameHookContext
{
    LLPipeline& mPipe;
    FSFramePoint mPoint;
    // At the Post* points: the post chain's image and the free target of its ping-pong pair. A pass that
    // writes its result into *mTarget calls swap(), and the chain goes on from that.
    LLRenderTarget** mSource = nullptr;
    LLRenderTarget** mTarget = nullptr;

    void swap();
};

namespace FSFrameHooks
{
    typedef std::function<void(FSFrameHookContext&)> run_t;

    // Registers a pass, normally from a file-scope static:
    //   static LLTrace::BlockTimerStatHandle FTM_FS_MY_PASS("FS My Pass");
    //   static FSFrameHooks::Registration sMyPass(FSFramePoint::AfterGBuffer, 100, "FS My Pass", FTM_FS_MY_PASS,
    //       [](FSFrameHookContext& ctx) { ... });
    // Passes at the same point run by order, low first; the name is also the GPU zone's (it must live as long
    // as the program, as a literal does). The pass decides itself whether its setting is on.
    struct Registration
    {
        // active (optional): whether the pass runs this frame, asked before its timer and GPU zone open, so a pass
        // whose feature is off costs one call
        // <ID:Weather> snapshots: the pass also runs in a snapshot frame's scene view (FSFrameData::isSnapshotView)
        Registration(FSFramePoint point, S32 order, const char* name, LLTrace::BlockTimerStatHandle& timer, run_t run,
                     bool (*active)() = nullptr, bool snapshots = false); // <ID:Weather/>
    };

    // Runs the passes at point. main_view: this is the main view (not a reflection probe, mirror, impostor,
    // snapshot or avatars only render); nothing runs otherwise. One empty check when nothing is registered.
    // <ID:Weather> Passes registered for snapshots also run in a snapshot's scene view.
    void run(FSFramePoint point, LLPipeline& pipe, bool main_view,
             LLRenderTarget** source = nullptr, LLRenderTarget** target = nullptr);

    // The frame's points and what is registered at each, for the log (once at startup) and docs
    std::string describe();
    const char* pointName(FSFramePoint point);
}

#endif // FS_FRAMEHOOKS_H
