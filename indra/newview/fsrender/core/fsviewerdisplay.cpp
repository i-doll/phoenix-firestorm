/**
 * @file fsviewerdisplay.cpp
 * @brief Firestorm's steps in llviewerdisplay.cpp's frame, and its render phase block timers. Moved from llviewerdisplay.cpp (2026-12-11), code unchanged.
 *
 * $LicenseInfo:firstyear=2026&license=viewerlgpl$
 * Phoenix Firestorm Viewer Source Code
 * Copyright (C) 2026, The Phoenix Firestorm Project, Inc.
 *
 * Second Life Viewer Source Code
 * Copyright (C) 2010, Linden Research, Inc.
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

#include "llviewerprecompiledheaders.h"

#include "fsrender/core/fsviewerdisplay.h"

#include "fsglstream.h"
#include "fsrender/lighting/fsproberelight.h"
#include "fsrender/post/fsfsr.h"
#include "llagent.h"
#include "llapp.h"
#include "llstartup.h"
#include "llviewercamera.h"
#include "llviewercontrol.h"
#include "llviewerdisplay.h"
#include "llviewertexturelist.h"
#include "pipeline.h"
#include "fsblocktimer.h" // FSPerfProfileLogInterval
#include "fsreversez.h" // FSRenderReverseZ
#include "fsrender/budget/fsdynamicresolution.h" // Dynamic resolution
#include "fsrender/core/fsframedata.h" // render-architecture
#include "fsrender/core/fsframehooks.h" // render-architecture
#include "fsrender/gbuffer/fsvrs.h" // Variable rate shading
#include "fsrender/geometry/fsgpuocclusion.h" // FSRenderGPUOcclusionCulling
#include "fsrender/geometry/fssceneimpostors.h" // FSRenderSceneImpostors
#include "fsrender/post/fstaa.h" // FSRenderTAA
#include "fsrender/shadows/fsphotoshadows.h" // FSRenderPhotoShadows
#include "llhudobject.h"
#include "llviewerobjectlist.h"
#include "llvoavatar.h"
#include "llappviewer.h" // gFrameCount, gFrameIntervalSeconds
#include "fsweather.h" // Weather
#include "fsavatarweather.h"
#include "fsthunder.h"
#include "fsweathersound.h"
#include "fsweatherscript.h"
#include "fsshelter.h"
#include "fssnowmemory.h"
#include "fssnowtrails.h"
#include "fsrender/environment/fspuddleripples.h"
#include "fsdeepsnow.h"
#include "fsprecipitation.h" // the G-buffer's camera for the weather passes
#include "llfontgl.h" // FSRenderShaderReloadBanner
#include "llglstates.h"
#include "llrender2dutils.h"
#include "llui.h"
#include "lluiimage.h"
#include "llviewerwindow.h"

// llviewerdisplay.cpp
void render_ui(F32 zoom_factor = 1.f, int subfield = 0);
void swap();
void render_hud_attachments();

// FSPerfProfileLogInterval: the main thread's render phases as block timers, so the
// profile log's "Render breakdown" line shows where display() spends the frame. Per phase only:
// each costs two clock reads a frame.
LLTrace::BlockTimerStatHandle FTM_FS_RENDER("FS Render");
LLTrace::BlockTimerStatHandle FTM_FS_RENDER_PICK("FS Render Pick");
LLTrace::BlockTimerStatHandle FTM_FS_RENDER_DYNAMIC_TEXTURES("FS Render Dynamic Textures");
LLTrace::BlockTimerStatHandle FTM_FS_RENDER_HERO_PROBES("FS Render Mirrors");
LLTrace::BlockTimerStatHandle FTM_FS_RENDER_SCENE_UPDATE("FS Render Camera Env HUD Update");
LLTrace::BlockTimerStatHandle FTM_FS_RENDER_UPDATE_GEOM("FS Render Update Geom");
LLTrace::BlockTimerStatHandle FTM_FS_RENDER_CULL("FS Render Cull");
LLTrace::BlockTimerStatHandle FTM_FS_RENDER_SUN_SHADOW("FS Render Shadows");
LLTrace::BlockTimerStatHandle FTM_FS_RENDER_IMPOSTORS("FS Render Impostors");
LLTrace::BlockTimerStatHandle FTM_FS_RENDER_UPDATE_IMAGES("FS Render Update Images");
LLTrace::BlockTimerStatHandle FTM_FS_RENDER_STATESORT("FS Render StateSort");
LLTrace::BlockTimerStatHandle FTM_FS_RENDER_SKY("FS Render Sky");
LLTrace::BlockTimerStatHandle FTM_FS_RENDER_GBUFFER("FS Render GBuffer");
LLTrace::BlockTimerStatHandle FTM_FS_RENDER_LIGHTING("FS Render Lighting");
LLTrace::BlockTimerStatHandle FTM_FS_RENDER_UI_ALL("FS Render UI and Post");
LLTrace::BlockTimerStatHandle FTM_FS_RENDER_FINALIZE("FS Render Finalize");
LLTrace::BlockTimerStatHandle FTM_FS_RENDER_HUD("FS Render HUD");
LLTrace::BlockTimerStatHandle FTM_FS_RENDER_UI_3D("FS Render UI 3D");
LLTrace::BlockTimerStatHandle FTM_FS_RENDER_UI_2D("FS Render UI 2D");
LLTrace::BlockTimerStatHandle FTM_FS_RENDER_SWAP("FS Render Swap");

void FSViewerDisplay::beginDisplay()
{
    // FSRenderFSRFrameGen: a frame that draws into the back buffer without the frame points (teleport and
    // login screens) presents a real frame still held on the render thread first, before anything of it replays;
    // held on, it could fire between this frame's drawing and its swap. (No-op with nothing held.)
    if (gTeleportDisplay || LLStartUp::getStartupState() < STATE_STARTED || gDisconnected)
    {
        FSGLStream::flushScheduledOnRender();
    }
    // FSRenderFSR: its context (every FSR program, the frame generation ones too: about a second of shader builds)
    // made behind the loading screen, not in the first frames in world
    if (LLStartUp::getStartupState() >= STATE_WORLD_INIT && LLStartUp::getStartupState() < STATE_STARTED)
    {
        FSFSR::prewarm();
    }
}

void FSViewerDisplay::adjustImageDecodeTime(F32& max_image_decode_time)
{
    static constexpr size_t TEXTURE_BACKLOG_THRESHOLD = 64;
    if (gTextureList.getMainThreadBacklog() > TEXTURE_BACKLOG_THRESHOLD)
    {
        max_image_decode_time = llmax(max_image_decode_time, 0.005f);
    }
    if (gTeleportDisplay && gAgent.getTeleportState() == LLAgent::TELEPORT_ARRIVING)
    {
        // Only the arrival screen is drawn while ARRIVING, which exists to let the
        // destination's textures fetch, decode and upload. Frame time is not what
        // anyone is looking at, so spend it there.
        max_image_decode_time = 0.015f;
    }
}

void FSViewerDisplay::renderSSR()
{
    // GCP: the screen-space reflections, traced into the SSR buffer before the
    // lighting pass reads them; the scene they trace is copied at the end of the frame
    // (LLPipeline::renderFinalize)
    gPipeline.renderSSRTrace();
    // Not the care package's alpha pass: it wrote each transparent surface's reflection over
    // the SSR buffer, which only the opaque lighting reads, so the wall behind a glass pane
    // showed the glass's reflection (blurred to the wall's roughness, in the pane's dither
    // pattern) under the glass's own, a dark doubled copy that moved with the camera.
    // Transparent surfaces trace their own reflection in the forward alpha pass.
    //gPipeline.renderSSRAlpha();
    gPipeline.renderSSRWater();
    gPipeline.filterSSRBuffer();
}

// FSPerfProbeRelight: a reflection probe face whose scene hasn't changed takes its stored
// G-buffer and draws only the sky into it; a fully rendered one keeps its G-buffer for next time
void FSViewerDisplay::renderCubeFaceGeom()
{
    if (FSProbeRelight::restoreGBuffer(gPipeline.mRT->deferredScreen))
    {
        gPipeline.pushRenderTypeMask();
        gPipeline.andRenderTypeMask(LLPipeline::RENDER_TYPE_SKY, LLPipeline::RENDER_TYPE_WL_SKY, LLPipeline::RENDER_TYPE_CLOUDS,
                                    LLPipeline::END_RENDER_TYPES);
        gPipeline.renderGeomDeferred(*LLViewerCamera::getInstance());
        gPipeline.popRenderTypeMask();
    }
    else
    {
        gPipeline.renderGeomDeferred(*LLViewerCamera::getInstance());
        FSProbeRelight::storeGBuffer(gPipeline.mRT->deferredScreen);
    }
}

void FSViewerDisplay::afterSwap()
{
    // FSRenderMaxFramesQueued: without the render thread the swap just before this (swap()) ran here, on this thread
    // (with it, the render thread applies the limit after its own swap: fsrenderthread.cpp)
    if (!FSGLStream::isRecording())
    {
        static LLCachedControl<U32> max_queued(gSavedSettings, "FSRenderMaxFramesQueued", 2);
        FSGLStream::limitQueuedFrames(max_queued);
    }
}

void FSViewerDisplay::updateCull(LLCullResult& result)
{
    // FSPerfProfileLogInterval
    FS_RECORD_BLOCK_TIME(FTM_FS_RENDER_CULL);
    gPipeline.updateCull(*LLViewerCamera::getInstance(), result);
}

extern bool gSnapshot; // llviewerdisplay.cpp: display() is drawing a snapshot (or one of its tiles)

void FSViewerDisplay::beginFrame(bool for_snapshot)
{
    // FSRenderReverseZ: the clip convention, depth clear value and depth function, set again
    // each frame (a restored context starts from GL's defaults)
    FSReverseZ::applyState();
    FSFrameData::beginFrame(gPipeline.mRT->screen, for_snapshot); // render-architecture: the main view's camera history, resolutions
    FSTAA::beginFrame(gPipeline.mRT->screen); // FSRenderTAA: whether it runs this frame, and its jitter
    FSPhotoShadows::beginFrame(gPipeline.mRT->screen); // FSRenderPhotoShadows: whether this frame blends, its sun disc point
    FSFrameHooks::run(FSFramePoint::BeforeShadows, gPipeline, FSFrameData::get().mActive); // render-architecture
}

void FSViewerDisplay::updateWeather()
{
    // Once a frame: tiled snapshots call display() once per tile, which would step the weather, the avatars' snow,
    // the thunder and the sounds (and cast their rays) again with the same frame time
    // display() counts gFrameCount up on every call, snapshots and their tiles too, so a snapshot is skipped by
    // gSnapshot: it draws the weather as it stands, and the main frame after it steps by the whole frame time
    fsweathersnap::frame(); // the snapshot diagnostic: one line per snapshot (FSWeatherSnapshot)
    static U32 s_last_frame = U32_MAX;
    if (gSnapshot || gFrameCount == s_last_frame)
    {
        return;
    }
    s_last_frame = gFrameCount;
    const F32 dt = gFrameIntervalSeconds.value();
    if (FSWeatherScript::instanceExists())
    {
        FSWeatherScript::instance().idle(dt); // a script's weather goes once the object that set it is gone
    }
    FSWeather::instance().update(dt);
    FSAvatarWeather::instance().update(dt); // avatars gather snow and get wet
    FSThunder::instance().update(dt); // thunder and lightning
    FSWeatherSound::instance().update(dt); // the rain heard, thunder after the lightning
}

void FSViewerDisplay::renderWeatherMaps()
{
    if (gFrameCount > 1)
    {
        // Snapshots (and every tile of a big one) draw the maps as they stand: the lying snow takes no time step and
        // the trails no new prints, so the main frame after them steps once by the whole frame time, not twice
        const F32 dt = gSnapshot ? 0.f : gFrameIntervalSeconds.value();
        FSShelterMap::instance().render();
        FSSnowMemory::instance().update(dt); // lying snow, from the roof map just drawn
        // snow trails: the idle update (the parallel avatar poses joined in LLViewerObjectList::update) is done
        if (!gSnapshot)
        {
            FSSnowTrails::instance().update(dt);
        }
        FSSnowTrails::instance().render(); // the trail map, before soften reads it
        FSPuddleRipples::update(gPipeline.mScreenTriangleVB.get()); // puddle ripples, after the poses and the roof map, before soften
        FSDeepSnow::instance().update(); // deep snow's nodes, from the three maps; outside the G-buffer's shading rate image
    }
}

void FSViewerDisplay::updateImpostors()
{
    // FSPerfProfileLogInterval
    FS_RECORD_BLOCK_TIME(FTM_FS_RENDER_IMPOSTORS);
    LLVOAvatar::updateImpostors();
    FSSceneImpostors::update(); // FSRenderSceneImpostors: the cards the last frame asked for
}

void FSViewerDisplay::beginGBuffer(bool for_snapshot)
{
    FSVRS::beginGBuffer(for_snapshot); // Variable rate shading: main camera G-buffer only
    FSGPUOcclusion::beginFrame(for_snapshot); // FSRenderGPUOcclusionCulling: main camera G-buffer only
    FSPrecipitation::captureSceneCamera(); // Weather: the camera the passes reading this G-buffer's depth use
}

void FSViewerDisplay::endGBuffer()
{
    FSGPUOcclusion::endFrame(); // FSRenderGPUOcclusionCulling
    FSVRS::endGBuffer(); // Variable rate shading
    FSFrameHooks::run(FSFramePoint::AfterGBuffer, gPipeline, FSFrameData::get().mActive); // render-architecture
}

void FSViewerDisplay::renderUIAndSwap()
{
    // FSPerfProfileLogInterval
    {
        FS_RECORD_BLOCK_TIME(FTM_FS_RENDER_UI_ALL);
        render_ui();
    }
    {
        FS_RECORD_BLOCK_TIME(FTM_FS_RENDER_SWAP);
        swap();
    }
}

void FSViewerDisplay::renderFinalize()
{
    // FSPerfProfileLogInterval
    {
        FS_RECORD_BLOCK_TIME(FTM_FS_RENDER_FINALIZE);
        gPipeline.renderFinalize();
    }
    FSDynamicResolution::endScene(); // Dynamic resolution: ends the GPU timing
}

void FSViewerDisplay::renderHUDElements()
{
    // FSPerfProfileLogInterval
    {
        FS_RECORD_BLOCK_TIME(FTM_FS_RENDER_HUD);
        render_hud_elements();
    }
    // FSRenderFSRFrameGen: the world view with its outlines and parcel lines, without the UI: these move with the
    // world, so they are interpolated with it instead of pasted unmoved over the generated frame
    FSFSR::afterWorldOverlays();
}

void FSViewerDisplay::renderHUDAttachments()
{
    // FSPerfProfileLogInterval
    FS_RECORD_BLOCK_TIME(FTM_FS_RENDER_HUD);
    render_hud_attachments();
}

void FSViewerDisplay::renderHUDObjects()
{
    // FSRenderTAA, FSRenderFSR: name tags test against the conservative depth, as the outlines and
    // parcel lines do (render_hud_elements), not the jittered one the present wrote: where something stood in
    // front of a tag, its edge moved by a pixel with the jitter every frame
    FSTAA::PresentedDepthScope fs_taa_depth(!gPipeline.hasRenderDebugMask(LLPipeline::RENDER_DEBUG_PHYSICS_SHAPES));
    LLHUDObject::renderAll();
}

void FSViewerDisplay::renderObjectBeacons()
{
    // FSRenderTAA: tested against the conservative depth, not the jittered one
    {
        FSTAA::PresentedDepthScope fs_taa_depth(false, FSTAA::beaconsPending()); // built only when there are beacons
        gObjectList.renderObjectBeacons();
    }
    FSTAA::beaconsDrawn();
}

// FSRenderShaderReloadBanner: a notice on screen while the shaders reload
namespace
{
    enum class ReloadBanner { Idle, Waiting, Due, Done };
    ReloadBanner sReloadBanner = ReloadBanner::Idle;
    U32 sReloadBannerDueFrame = 0;      // the frame the reload became due
    U32 sReloadBannerDrawnFrame = 0;    // the last frame that drew the "reloading" notice
    F32 sReloadBannerSeconds = 0.f;     // how long the last reload took
    LLTimer sReloadBannerDoneTimer;
    // A due reload waits this many frames at most for the notice to be drawn: with the UI hidden or not drawn
    // (the login and teleport screens, a snapshot frame) it reloads anyway
    constexpr U32 RELOAD_BANNER_MAX_WAIT_FRAMES = 3;
    constexpr F32 RELOAD_BANNER_DONE_SECONDS = 2.f;
    constexpr F32 RELOAD_BANNER_FADE_SECONDS = 0.5f;

    bool reload_banner_on()
    {
        static LLCachedControl<bool> on(gSavedSettings, "FSRenderShaderReloadBanner", true);
        return on;
    }
}

bool FSViewerDisplay::shaderReloadReady()
{
    if (!reload_banner_on())
    {
        sReloadBanner = ReloadBanner::Idle;
        return true;
    }
    if (sReloadBanner != ReloadBanner::Due)
    {
        sReloadBanner = ReloadBanner::Due;
        sReloadBannerDueFrame = gFrameCount;
        sReloadBannerDrawnFrame = 0;
        return false;
    }
    // A frame before this one drew the notice and has been presented, or the notice is not being drawn
    return (sReloadBannerDrawnFrame != 0 && sReloadBannerDrawnFrame < gFrameCount) ||
           gFrameCount - sReloadBannerDueFrame >= RELOAD_BANNER_MAX_WAIT_FRAMES;
}

void FSViewerDisplay::shaderReloadWaiting()
{
    if (reload_banner_on() && sReloadBanner != ReloadBanner::Due)
    {
        sReloadBanner = ReloadBanner::Waiting;
    }
}

void FSViewerDisplay::shaderReloadCancelled()
{
    sReloadBanner = ReloadBanner::Idle;
}

void FSViewerDisplay::shaderReloadDone(F32 seconds)
{
    if (!reload_banner_on())
    {
        sReloadBanner = ReloadBanner::Idle;
        return;
    }
    sReloadBanner = ReloadBanner::Done;
    sReloadBannerSeconds = seconds;
    sReloadBannerDoneTimer.reset();
}

void FSViewerDisplay::renderShaderReloadBanner()
{
    if (sReloadBanner == ReloadBanner::Idle)
    {
        return;
    }
    F32 alpha = 1.f;
    std::string text;
    switch (sReloadBanner)
    {
    case ReloadBanner::Waiting:
        text = "Shaders will reload when you let go of the mouse";
        break;
    case ReloadBanner::Due:
        text = "Reloading shaders...";
        sReloadBannerDrawnFrame = gFrameCount;
        break;
    default:
    {
        const F32 age = sReloadBannerDoneTimer.getElapsedTimeF32();
        if (age >= RELOAD_BANNER_DONE_SECONDS)
        {
            sReloadBanner = ReloadBanner::Idle;
            return;
        }
        alpha = llclamp((RELOAD_BANNER_DONE_SECONDS - age) / RELOAD_BANNER_FADE_SECONDS, 0.f, 1.f);
        text = llformat("Shaders reloaded in %.1f s", sReloadBannerSeconds);
        break;
    }
    }

    const LLFontGL* font = LLFontGL::getFontSansSerifBig();
    if (!font)
    {
        return;
    }
    // In UI units (the UI scale applies), centred near the top of the window, clear of the menu and the
    // navigation bar
    const S32 pad_x = 18;
    const S32 pad_y = 10;
    const S32 text_w = font->getWidth(text);
    const S32 text_h = font->getLineHeight();
    const S32 centre_x = gViewerWindow->getWindowWidthScaled() / 2;
    const S32 top = gViewerWindow->getWindowHeightScaled() - 110;
    const LLRect box(centre_x - text_w / 2 - pad_x, top, centre_x + text_w / 2 + pad_x, top - text_h - 2 * pad_y);

    LLGLSUIDefault gls_ui;
    gUIProgram.bind();
    LLUI::pushMatrix();
    gGL.loadUIIdentity();
    gGL.scaleUI(LLUI::getScaleFactor().mV[VX], LLUI::getScaleFactor().mV[VY], 1.f);
    const LLColor4 back(0.f, 0.f, 0.f, 0.75f * alpha);
    LLUIImagePtr rounded = LLUI::getUIImage("Rounded_Square");
    if (rounded.notNull())
    {
        rounded->draw(box, back);
    }
    else
    {
        gl_rect_2d(box, back);
    }
    LLUI::popMatrix();
    font->renderUTF8(text, 0, (F32)centre_x, (F32)(box.mBottom + pad_y), LLColor4(1.f, 1.f, 1.f, alpha),
                     LLFontGL::HCENTER, LLFontGL::BOTTOM, LLFontGL::NORMAL, LLFontGL::DROP_SHADOW_SOFT);
    gUIProgram.unbind();
}
