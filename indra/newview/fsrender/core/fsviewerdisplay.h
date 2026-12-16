/**
 * @file fsviewerdisplay.h
 * @brief Firestorm's steps in llviewerdisplay.cpp's frame, and its render phase block timers. Moved from llviewerdisplay.cpp (2026-12-11), code unchanged.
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

#ifndef FS_VIEWERDISPLAY_H
#define FS_VIEWERDISPLAY_H

#include "llfasttimer.h"

class LLCullResult;

// FSPerfProfileLogInterval: the main thread's render phases as block timers, so the
// profile log's "Render breakdown" line shows where display() spends the frame. Per phase only:
// each costs two clock reads a frame.
// Defined in fsviewerdisplay.cpp, used in llviewerdisplay.cpp.
extern LLTrace::BlockTimerStatHandle FTM_FS_RENDER;
extern LLTrace::BlockTimerStatHandle FTM_FS_RENDER_PICK;
extern LLTrace::BlockTimerStatHandle FTM_FS_RENDER_DYNAMIC_TEXTURES;
extern LLTrace::BlockTimerStatHandle FTM_FS_RENDER_HERO_PROBES;
extern LLTrace::BlockTimerStatHandle FTM_FS_RENDER_SCENE_UPDATE;
extern LLTrace::BlockTimerStatHandle FTM_FS_RENDER_UPDATE_GEOM;
extern LLTrace::BlockTimerStatHandle FTM_FS_RENDER_CULL;
extern LLTrace::BlockTimerStatHandle FTM_FS_RENDER_SUN_SHADOW;
extern LLTrace::BlockTimerStatHandle FTM_FS_RENDER_IMPOSTORS;
extern LLTrace::BlockTimerStatHandle FTM_FS_RENDER_UPDATE_IMAGES;
extern LLTrace::BlockTimerStatHandle FTM_FS_RENDER_STATESORT;
extern LLTrace::BlockTimerStatHandle FTM_FS_RENDER_SKY;
extern LLTrace::BlockTimerStatHandle FTM_FS_RENDER_GBUFFER;
extern LLTrace::BlockTimerStatHandle FTM_FS_RENDER_LIGHTING;
extern LLTrace::BlockTimerStatHandle FTM_FS_RENDER_UI_ALL;
extern LLTrace::BlockTimerStatHandle FTM_FS_RENDER_FINALIZE;
extern LLTrace::BlockTimerStatHandle FTM_FS_RENDER_HUD;
extern LLTrace::BlockTimerStatHandle FTM_FS_RENDER_UI_3D;
extern LLTrace::BlockTimerStatHandle FTM_FS_RENDER_UI_2D;
extern LLTrace::BlockTimerStatHandle FTM_FS_RENDER_SWAP;

namespace FSViewerDisplay
{
    // display(), first thing: FSRenderFSRFrameGen's held frame on the loading screens, FSRenderFSR's prewarm
    void beginDisplay();
    // display(), "Update Images": the texture decode time this frame, raised with a backlog or on teleport arrival
    void adjustImageDecodeTime(F32& max_image_decode_time);
    // display(), before the deferred lighting: the screen-space reflections
    void renderSSR();
    // display_cube_face(): the probe face's G-buffer, restored or rendered (FSPerfProbeRelight)
    void renderCubeFaceGeom();
    // swap(), after the buffers swapped: FSRenderMaxFramesQueued
    void afterSwap();

    // display(): the cull, under its FSPerfProfileLogInterval timer
    void updateCull(LLCullResult& result);
    // display(), "display - 2", after the clear: FSRenderReverseZ state, the frame data, FSRenderTAA and
    // FSRenderPhotoShadows for this frame, then the BeforeShadows frame point
    void beginFrame(bool for_snapshot);
    // display(), "Env Update", after the environment: the weather, avatars' snow and wetness, thunder, the rain heard
    void updateWeather();
    // display(), after the sun shadows and before the main stateSort: the weather's roof map, lying snow, snow trails
    // and deep snow's nodes, whatever RenderShadowDetail says
    void renderWeatherMaps();
    // display(): avatar and scene impostors, under their FSPerfProfileLogInterval timer
    void updateImpostors();
    // display(), around the main camera's renderGeomDeferred: variable rate shading, GPU occlusion culling,
    // then the AfterGBuffer frame point
    void beginGBuffer(bool for_snapshot);
    void endGBuffer();
    // display(): render_ui() and swap(), each under its FSPerfProfileLogInterval timer
    void renderUIAndSwap();
    // render_ui(): renderFinalize under its timer, then the end of dynamic resolution's GPU timing
    void renderFinalize();
    // render_ui(): render_hud_elements under its timer, then FSRenderFSRFrameGen's afterWorldOverlays
    void renderHUDElements();
    // render_ui(): render_hud_attachments under its timer
    void renderHUDAttachments();
    // render_ui(): name tags and floating text against FSRenderTAA's conservative depth
    void renderHUDObjects();
    // render_ui_3d(): the debug beacons against FSRenderTAA's conservative depth
    void renderObjectBeacons();

    // FSRenderShaderReloadBanner: a notice on screen while the shaders reload, so the stall is not a silent freeze.
    // process_deferred_shader_reload (llviewercontrol.cpp) asks shaderReloadReady() once a reload is due: false
    // the first time, so this frame draws the notice and presents it, and true on a later frame, when the reload
    // runs with the notice still on screen. Always true with the setting off.
    bool shaderReloadReady();
    // A due reload waits for a held slider or spinner: the notice says it reloads when the mouse is let go
    void shaderReloadWaiting();
    // A due reload was not needed after all (its settings are back at their loaded values): the notice goes
    void shaderReloadCancelled();
    // The reload ran, taking this long: the notice shows the time for two seconds, then goes
    void shaderReloadDone(F32 seconds);
    // render_ui_2d(), after the UI: draws the notice, if any
    void renderShaderReloadBanner();
}

#endif // FS_VIEWERDISPLAY_H
