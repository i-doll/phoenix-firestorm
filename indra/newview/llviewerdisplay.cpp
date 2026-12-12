/**
 * @file llviewerdisplay.cpp
 * @brief LLViewerDisplay class implementation
 *
 * $LicenseInfo:firstyear=2004&license=viewerlgpl$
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
 * Linden Research, Inc., 945 Battery Street, San Francisco, CA  94111  USA
 * $/LicenseInfo$
 */

#include "llviewerprecompiledheaders.h"

#include "llviewerdisplay.h"
#include "fsrender/lighting/fsmirrorplanar.h" // <FS:Trish/>
#include "fsreversez.h" // <FS:Trish/> FSRenderReverseZ
#include "fsrender/post/fstaa.h" // <FS:Trish/> FSRenderTAA
#include "fsrender/core/fsframedata.h" // <FS:Trish/> render-architecture
#include "fsrender/core/fsframehooks.h" // <FS:Trish/> render-architecture
#include "fsrender/geometry/fssceneimpostors.h" // <FS:Trish/> FSRenderSceneImpostors
#include "fsrender/shadows/fsphotoshadows.h" // <FS:Trish/> FSRenderPhotoShadows

#include "fsyspath.h"
#include "hexdump.h"
#include "idheadless.h" // <ID> headless
#include "llagent.h"
#include "llagentcamera.h"
#include "llappviewer.h"
#include "llcoord.h"
#include "llcriticaldamp.h"
#include "llcubemap.h"
#include "lldir.h"
#include "lldrawpoolalpha.h"
#include "lldrawpoolbump.h"
#include "lldrawpoolwater.h"
#include "lldynamictexture.h"
#include "llenvironment.h"
#include "llfasttimer.h"
#include "llfeaturemanager.h"
#include "llfloatertools.h"
#include "llfocusmgr.h"
#include "llgl.h"
#include "llglheaders.h"
#include "llgltfmateriallist.h"
#include "llhudmanager.h"
#include "llimagepng.h"
#include "llmachineid.h"
#include "llmemory.h"
#include "llparcel.h"
#include "llperfstats.h"
#include "llrender.h"
#include "llscenemonitor.h"
#include "llsdjson.h"
#include "llselectmgr.h"
#include "llsky.h"
#include "llspatialpartition.h"
#include "llstartup.h"
#include "llstartup.h"
#include "lltooldraganddrop.h"
#include "lltoolfocus.h"
#include "lltoolmgr.h"
#include "lltoolpie.h"
#include "lltracker.h"
#include "lltrans.h"
#include "llui.h"
#include "lluuid.h"
#include "llversioninfo.h"
#include "llviewercamera.h"
#include "llviewermedia.h" // <FS:Trish/> FSRenderUICap
#include "llprogressview.h" // <FS:Trish/> FSRenderUICap
#include "fsgamecontrolhold.h" // <FS:Trish/> Game control: hold to perform action
#include "llviewercontrol.h"
#include "fsglstream.h" // <FS:Trish/> FSRenderMaxFramesQueued
#include "llviewernetwork.h"
#include "llviewerobjectlist.h"
#include "llviewerparcelmgr.h"
#include "llviewerregion.h"
#include "llviewershadermgr.h"
#include "llviewertexturelist.h"
#include "llviewerwindow.h"
#include "llvoavatarself.h"
#include "llvograss.h"
#include "llworld.h"
#include "pipeline.h"

#include <boost/json.hpp>
// [RLVa:KB] - Checked: 2011-05-22 (RLVa-1.3.1a)
#include "llvisualeffect.h"
#include "rlvactions.h"
#include "rlvlocks.h"
// [/RLVa:KB]
#include "llpresetsmanager.h"
#include "fsdata.h"
#include "fsrender/budget/fsdynamicresolution.h" // <FS:Trish/> Dynamic resolution
#include "fsrender/post/fsfsr.h" // <FS:Trish/> FSRenderFSR
#include "fsrender/gbuffer/fsvrs.h" // <FS:Trish/> Variable rate shading
#include "fsrender/geometry/fsgpuocclusion.h" // <FS:Trish/> FSRenderGPUOcclusionCulling
#include "fsblocktimer.h" // <FS:Trish/> FSPerfProfileLogInterval render breakdown
#include "fsrender/geometry/fsskinonce.h" // <FS:Trish/>
#include "fsrender/lighting/fsproberelight.h" // <FS:Trish/> FSPerfProbeRelight

// <FS:PP> Render chat range spheres in 3D world
#include "lfsimfeaturehandler.h"
#include "llrendersphere.h"
#include "lluicolortable.h"
// </FS:PP>

#include <filesystem>
#include <iomanip>
#include <sstream>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/type_ptr.hpp>

extern LLPointer<LLViewerTexture> gStartTexture;
extern bool gShiftFrame;

LLPointer<LLViewerTexture> gDisconnectedImagep = nullptr;

// used to toggle renderer back on after teleport
bool         gTeleportDisplay = false;
LLFrameTimer gTeleportDisplayTimer;
LLFrameTimer gTeleportArrivalTimer;
constexpr F32 RESTORE_GL_TIME = 5.f;  // Wait this long while reloading textures before we raise the curtain
// <FS:Ansariel> Draw Distance stepping; originally based on SpeedRez by Henri Beauchamp, licensed under LGPL
F32         gSavedDrawDistance = 0.0f;
F32         gLastDrawDistanceStep = 0.0f;
// <FS:Ansariel> FIRE-12004: Attachments getting lost on TP
LLFrameTimer gPostTeleportFinishKillObjectDelayTimer;

bool gForceRenderLandFence = false;
bool gDisplaySwapBuffers = false;
bool gDepthDirty = false;
bool gResizeScreenTexture = false;
bool gResizeShadowTexture = false;
bool gWindowResized = false;
bool gSnapshot = false;
bool gCubeSnapshot = false;
bool gSnapshotNoPost = false;
bool gShaderProfileFrame = false;

// This is how long the sim will try to teleport you before giving up.
constexpr F32 TELEPORT_EXPIRY = 15.0f;
// Additional time (in seconds) to wait per attachment
constexpr F32 TELEPORT_EXPIRY_PER_ATTACHMENT = 3.f;

U32 gRecentFrameCount = 0; // number of 'recent' frames
LLFrameTimer gRecentFPSTime;
LLFrameTimer gRecentMemoryTime;
LLFrameTimer gAssetStorageLogTime;

// <FS:Trish> FSPerfProfileLogInterval: the main thread's render phases as block timers, so the
// profile log's "Render breakdown" line shows where display() spends the frame. Per phase only:
// each costs two clock reads a frame.
static LLTrace::BlockTimerStatHandle FTM_FS_RENDER("FS Render");
static LLTrace::BlockTimerStatHandle FTM_FS_RENDER_PICK("FS Render Pick");
static LLTrace::BlockTimerStatHandle FTM_FS_RENDER_DYNAMIC_TEXTURES("FS Render Dynamic Textures");
static LLTrace::BlockTimerStatHandle FTM_FS_RENDER_HERO_PROBES("FS Render Mirrors");
static LLTrace::BlockTimerStatHandle FTM_FS_RENDER_SCENE_UPDATE("FS Render Camera Env HUD Update");
static LLTrace::BlockTimerStatHandle FTM_FS_RENDER_UPDATE_GEOM("FS Render Update Geom");
static LLTrace::BlockTimerStatHandle FTM_FS_RENDER_CULL("FS Render Cull");
static LLTrace::BlockTimerStatHandle FTM_FS_RENDER_SUN_SHADOW("FS Render Shadows");
static LLTrace::BlockTimerStatHandle FTM_FS_RENDER_IMPOSTORS("FS Render Impostors");
static LLTrace::BlockTimerStatHandle FTM_FS_RENDER_UPDATE_IMAGES("FS Render Update Images");
static LLTrace::BlockTimerStatHandle FTM_FS_RENDER_STATESORT("FS Render StateSort");
static LLTrace::BlockTimerStatHandle FTM_FS_RENDER_SKY("FS Render Sky");
static LLTrace::BlockTimerStatHandle FTM_FS_RENDER_GBUFFER("FS Render GBuffer");
static LLTrace::BlockTimerStatHandle FTM_FS_RENDER_LIGHTING("FS Render Lighting");
static LLTrace::BlockTimerStatHandle FTM_FS_RENDER_UI_ALL("FS Render UI and Post");
static LLTrace::BlockTimerStatHandle FTM_FS_RENDER_FINALIZE("FS Render Finalize");
static LLTrace::BlockTimerStatHandle FTM_FS_RENDER_HUD("FS Render HUD");
static LLTrace::BlockTimerStatHandle FTM_FS_RENDER_UI_3D("FS Render UI 3D");
static LLTrace::BlockTimerStatHandle FTM_FS_RENDER_UI_2D("FS Render UI 2D");
static LLTrace::BlockTimerStatHandle FTM_FS_RENDER_SWAP("FS Render Swap");
// </FS:Trish>

// Rendering stuff
void render_ui(F32 zoom_factor = 1.f, int subfield = 0);
void swap();
void render_hud_attachments();
void render_ui_3d();
void render_ui_2d();
void render_disconnected_background();

void getProfileStatsContext(boost::json::object& stats);
std::string getProfileStatsFilename();

void display_startup()
{
    if (   !gViewerWindow
        || !gViewerWindow->getActive()
        || !gViewerWindow->getWindow()->getVisible()
        || gViewerWindow->getWindow()->getMinimized()
        || gNonInteractive
        || gIDHeadless) // <ID> headless
    {
        return;
    }

    gPipeline.updateGL();

    // Written as branch to appease GCC which doesn't like different
    // pointer types across ternary ops
    //
    if (!LLViewerFetchedTexture::sWhiteImagep.isNull())
    {
    LLTexUnit::sWhiteTexture = LLViewerFetchedTexture::sWhiteImagep->getTexName();
    }

    LLGLSDefault gls_default;

    // Required for HTML update in login screen
    static S32 frame_count = 0;

    LLGLState::checkStates();

    if (frame_count++ > 1) // make sure we have rendered a frame first
    {
        LLViewerDynamicTexture::updateAllInstances();
    }
    else
    {
        LL_DEBUGS("Window") << "First display_startup frame" << LL_ENDL;
    }

    LLGLState::checkStates();

    glClear(GL_DEPTH_BUFFER_BIT | GL_COLOR_BUFFER_BIT); // | GL_STENCIL_BUFFER_BIT);
    LLGLSUIDefault gls_ui;
    gPipeline.disableLights();

    if (gViewerWindow)
    gViewerWindow->setup2DRender();
    if (gViewerWindow)
    gViewerWindow->draw();
    gGL.flush();

    LLVertexBuffer::unbind();

    LLGLState::checkStates();

    if (gViewerWindow && gViewerWindow->getWindow())
    gViewerWindow->getWindow()->swapBuffers();

    glClear(GL_DEPTH_BUFFER_BIT);
}

void display_update_camera()
{
    LL_PROFILE_ZONE_NAMED_CATEGORY_DISPLAY("Update Camera");
    // TODO: cut draw distance down if customizing avatar?
    // TODO: cut draw distance on per-parcel basis?

    // Cut draw distance in half when customizing avatar,
    // but on the viewer only.
    F32 final_far = gAgentCamera.mDrawDistance;
    // <FS:TJ> [FIRE-35748] Only enable the LL Draw Distance VRAM optimization when the setting is enabled
    static LLCachedControl<bool> use_vram_optimization(gSavedSettings, "FSDrawDistanceVRAMOptimization", false);
    // </FS:TJ>
    if (gCubeSnapshot)
    {
        static LLCachedControl<F32> reflection_probe_draw_distance(gSavedSettings, "RenderReflectionProbeDrawDistance", 64.f);
        final_far = reflection_probe_draw_distance();
        // <FS:Trish> FSRenderMirrorPlanar: a planar mirror view sees as far as FSRenderMirrorDrawDistance
        if (FSMirrorPlanar::currentView())
        {
            final_far = FSMirrorPlanar::drawDistance(gAgentCamera.mDrawDistance);
        }
        // </FS:Trish>
    }
    else if (CAMERA_MODE_CUSTOMIZE_AVATAR == gAgentCamera.getCameraMode())
    {
        final_far *= 0.5f;
    }
    // When system memory is critically low or recovering, shrink draw distance.
    // <FS:TJ> [FIRE-35748] Only enable the LL Draw Distance VRAM optimization when the setting is enabled
    //else if (const F32 mem_factor = LLMemory::getSystemMemoryBudgetFactor(); mem_factor > 1.f)
    else if (const F32 mem_factor = LLMemory::getSystemMemoryBudgetFactor(); use_vram_optimization && mem_factor > 1.f)
    {
        final_far = llmax(32.f, final_far / mem_factor);
    }
// <FS:CR> Aurora sim
    if (LLWorld::getInstance()->getLockedDrawDistance())
    {
        //Reset the draw distance and do not update with the new val
        final_far = LLViewerCamera::getInstance()->getFar();
    }
// </FS:CR> Aurora sim
    LLViewerCamera::getInstance()->setFar(final_far);
    LLVOAvatar::sRenderDistance = llclamp(final_far, 16.f, 256.f);
    gViewerWindow->setup3DRender();

    if (!gCubeSnapshot)
    {
        // Update land visibility too
        LLWorld::getInstance()->setLandFarClip(final_far);
    }
}

// Write some stats to LL_INFOS()
void display_stats()
{
    LL_PROFILE_ZONE_SCOPED;
    constexpr F32 FPS_LOG_FREQUENCY = 10.f;
    if (gRecentFPSTime.getElapsedTimeF32() >= FPS_LOG_FREQUENCY)
    {
        LL_PROFILE_ZONE_NAMED_CATEGORY_DISPLAY("DS - FPS");
        LLTrace::Recording& recording = LLTrace::get_frame_recording().getLastRecording();
        F64 normalized_session_jitter = recording.getLastValue(LLStatViewer::NOTRMALIZED_FRAMETIME_JITTER_SESSION);
        F64 normalized_period_jitter = recording.getLastValue(LLStatViewer::NORMALIZED_FRAMTIME_JITTER_PERIOD);
        F32 fps = gRecentFrameCount / FPS_LOG_FREQUENCY;
        LL_INFOS() << llformat("FPS: %.02f SESSION JITTER: %.4f PERIOD JITTER: %.4f", fps, normalized_session_jitter, normalized_period_jitter) << LL_ENDL;
        gRecentFrameCount = 0;
        gRecentFPSTime.reset();
    }
    static LLCachedControl<F32> mem_log_freq(gSavedSettings, "MemoryLogFrequency", 600.f);
    if (mem_log_freq > 0.f && gRecentMemoryTime.getElapsedTimeF32() >= mem_log_freq)
    {
        LL_PROFILE_ZONE_NAMED_CATEGORY_DISPLAY("DS - Memory");
        gMemoryAllocated = U64Bytes(LLMemory::getCurrentRSS());
        U32Megabytes memory = gMemoryAllocated;
        LL_INFOS() << "MEMORY: " << memory << LL_ENDL;
        LLMemory::logMemoryInfo(true) ;
        gRecentMemoryTime.reset();
    }
    constexpr F32 ASSET_STORAGE_LOG_FREQUENCY = 60.f;
    if (gAssetStorageLogTime.getElapsedTimeF32() >= ASSET_STORAGE_LOG_FREQUENCY)
    {
        LL_PROFILE_ZONE_NAMED_CATEGORY_DISPLAY("DS - Asset Storage");
        gAssetStorageLogTime.reset();
        gAssetStorage->logAssetStorageInfo();
    }
}

static void update_tp_display(bool minimized)
{
    static LLCachedControl<F32> teleport_arrival_delay(gSavedSettings, "TeleportArrivalDelay");
    static LLCachedControl<F32> teleport_local_delay(gSavedSettings, "TeleportLocalDelay");

    // <FS:PP> Speed optimisation
    static LLCachedControl<bool> disable_teleport_screens(gSavedSettings, "FSDisableTeleportScreens");
    static LLCachedControl<bool> reset_camera_on_tp(gSavedSettings, "FSResetCameraOnTP");
    static LLCachedControl<LLVector3> nacl_ml_fov_values(gSavedSettings, "_NACL_MLFovValues");
    // </FS:PP>

    S32 attach_count = 0;
    if (isAgentAvatarValid())
    {
        attach_count = gAgentAvatarp->getAttachmentCount();
    }
    F32 teleport_save_time = TELEPORT_EXPIRY + TELEPORT_EXPIRY_PER_ATTACHMENT * attach_count;
    F32 teleport_elapsed = gTeleportDisplayTimer.getElapsedTimeF32();
    F32 teleport_percent = teleport_elapsed * (100.f / teleport_save_time);
    if (gAgent.getTeleportState() != LLAgent::TELEPORT_START && teleport_percent > 100.f)
    {
        // Give up.  Don't keep the UI locked forever.
        LL_WARNS("Teleport") << "Giving up on teleport. elapsed time " << teleport_elapsed << " exceeds max time " << teleport_save_time << LL_ENDL;
        gAgent.setTeleportState(LLAgent::TELEPORT_NONE);
        gAgent.setTeleportMessage(std::string());
    }

    // Make sure the TP progress panel gets hidden in case the viewer window
    // is minimized *during* a TP. HB
    if (minimized)
    {
        gViewerWindow->setShowProgress(false, false);
    }

    const std::string& message = gAgent.getTeleportMessage();
    switch (gAgent.getTeleportState())
    {
        case LLAgent::TELEPORT_PENDING:
        {
            gTeleportDisplayTimer.reset();
            const std::string& msg = LLAgent::sTeleportProgressMessages["pending"];
            if (!minimized)
            {
                // <FS:PP> Speed optimisation
                // gViewerWindow->setShowProgress(true, !gSavedSettings.getBOOL("FSDisableTeleportScreens"));
                gViewerWindow->setShowProgress(true, !disable_teleport_screens());
                // </FS:PP>
                gViewerWindow->setProgressPercent(llmin(teleport_percent, 0.0f));
                gViewerWindow->setProgressString(msg);
            }
            gAgent.setTeleportMessage(msg);
            break;
        }

        case LLAgent::TELEPORT_START:
        {
            // Transition to REQUESTED.  Viewer has sent some kind
            // of TeleportRequest to the source simulator

            // Reset view angle if in mouselook. Fixes camera angle getting stuck on teleport. -Zi
            if (gAgentCamera.cameraMouselook())
            {
                // If someone knows how to call "View.ZoomDefault" by hand, we should do that instead of
                // replicating the behavior here. -Zi
                LLViewerCamera::instance().setDefaultFOV(DEFAULT_FIELD_OF_VIEW);
                // <FS:PP> Speed optimisation
                // if (gSavedSettings.getBOOL("FSResetCameraOnTP"))
                if (reset_camera_on_tp())
                // </FS:PP>
                {
                    gSavedSettings.setF32("CameraAngle", LLViewerCamera::instance().getView()); // FS:LO Dont reset rightclick zoom when we teleport however. Fixes FIRE-6246.
                }
                // also, reset the marker for "currently zooming" in the mouselook zoom settings. -Zi
                // <FS:PP> Speed optimisation
                // LLVector3 vTemp = gSavedSettings.getVector3("_NACL_MLFovValues");
                LLVector3 vTemp = nacl_ml_fov_values();
                // </FS:PP>
                vTemp.mV[VZ] = 0.0f;
                gSavedSettings.setVector3("_NACL_MLFovValues", vTemp);
            }

            gTeleportDisplayTimer.reset();
            const std::string& msg = LLAgent::sTeleportProgressMessages["requesting"];
            LL_INFOS("Teleport") << "A teleport request has been sent, setting state to TELEPORT_REQUESTED" << LL_ENDL;
            gAgent.setTeleportState(LLAgent::TELEPORT_REQUESTED);
            gAgent.setTeleportMessage(msg);
            FSData::instance().selectNextMOTD();
            if (!minimized)
            {
                // <FS:PP> Speed optimisation
                // gViewerWindow->setShowProgress(true, !gSavedSettings.getBOOL("FSDisableTeleportScreens"));
                gViewerWindow->setShowProgress(true, !disable_teleport_screens());
                // </FS:PP>
                gViewerWindow->setProgressPercent(llmin(teleport_percent, 0.0f));
                gViewerWindow->setProgressString(msg);
                gViewerWindow->setProgressMessage(gAgent.mMOTD);
            }
            break;
        }

        case LLAgent::TELEPORT_REQUESTED:
            // Waiting for source simulator to respond
            if (!minimized)
            {
                gViewerWindow->setProgressPercent(llmin(teleport_percent, 37.5f));
                gViewerWindow->setProgressString(message);
            }
            break;

        case LLAgent::TELEPORT_MOVING:
            // Viewer has received destination location from source simulator
            if (!minimized)
            {
                gViewerWindow->setProgressPercent(llmin(teleport_percent, 75.f));
                gViewerWindow->setProgressString(message);
            }
            break;

        case LLAgent::TELEPORT_START_ARRIVAL:
            // Transition to ARRIVING.  Viewer has received avatar update, etc.,
            // from destination simulator
            gTeleportArrivalTimer.reset();
            LL_INFOS("Teleport") << "Changing state to TELEPORT_ARRIVING" << LL_ENDL;
            gAgent.setTeleportState(LLAgent::TELEPORT_ARRIVING);
            gAgent.setTeleportMessage(LLAgent::sTeleportProgressMessages["arriving"]);
            gAgent.sheduleTeleportIM();
            gTextureList.mForceResetTextureStats = true;
            gAgentCamera.resetView(true, true);
            if (!minimized)
            {
                gViewerWindow->setProgressCancelButtonVisible(false, LLTrans::getString("Cancel"));
                gViewerWindow->setProgressPercent(75.f);
            }

            // <FS:Ansariel> FIRE-12004: Attachments getting lost on TP
            gPostTeleportFinishKillObjectDelayTimer.reset();
            break;

        case LLAgent::TELEPORT_ARRIVING:
        // Make the user wait while content "pre-caches"
        {
            F32 arrival_fraction = (gTeleportArrivalTimer.getElapsedTimeF32() / teleport_arrival_delay());
            if (arrival_fraction > 1.f)
            {
                arrival_fraction = 1.f;
                //LLFirstUse::useTeleport();
                LL_INFOS("Teleport") << "arrival_fraction is " << arrival_fraction << " changing state to TELEPORT_NONE" << LL_ENDL;
                gAgent.setTeleportState(LLAgent::TELEPORT_NONE);
            }
            if (!minimized)
            {
                gViewerWindow->setProgressCancelButtonVisible(false, LLTrans::getString("Cancel"));
                gViewerWindow->setProgressPercent(arrival_fraction * 25.f + 75.f);
                gViewerWindow->setProgressString(message);
            }
            break;
        }

        case LLAgent::TELEPORT_LOCAL:
        // Short delay when teleporting in the same sim (progress screen active but not shown - did not
        // fall-through from TELEPORT_START)
        {
            // <FS:CR> FIRE-8721 - Remove local teleport delay
            //if (gTeleportDisplayTimer.getElapsedTimeF32() > teleport_local_delay())
            // </FS:CR>
            {
                //LLFirstUse::useTeleport();
                LL_INFOS("Teleport") << "State is local and gTeleportDisplayTimer " << gTeleportDisplayTimer.getElapsedTimeF32()
                                     << " exceeds teleport_local_delete " << teleport_local_delay
                                     << "; setting state to TELEPORT_NONE"
                                     << LL_ENDL;
                gAgent.setTeleportState(LLAgent::TELEPORT_NONE);
            }
            break;
        }

        case LLAgent::TELEPORT_NONE:
            // No teleport in progress
            gViewerWindow->setShowProgress(false, false);
            gTeleportDisplay = false;
    }
}

void display_update_teleport_headless() // <ID> headless
{ // <ID> headless
    if (gTeleportDisplay) // <ID> headless
    { // <ID> headless
        update_tp_display(true); // <ID> headless
    } // <ID> headless
} // <ID> headless

// Paint the display!
void display(bool rebuild, F32 zoom_factor, int subfield, bool for_snapshot)
{
    LL_PROFILE_ZONE_NAMED_CATEGORY_DISPLAY("Render");
    LL_PROFILE_GPU_ZONE("Render");
    FS_RECORD_BLOCK_TIME(FTM_FS_RENDER); // <FS:Trish/>

    LLPerfStats::RecordSceneTime T (LLPerfStats::StatType_t::RENDER_DISPLAY); // render time capture - This is the main stat for overall rendering.

    LLViewerCamera& camera = LLViewerCamera::instance(); // <FS:Ansariel> Factor out calls to getInstance

    // <FS:Trish> FSRenderFSRFrameGen: a frame that draws into the back buffer without the frame points (teleport and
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
    // </FS:Trish>

    if (gWindowResized)
    { //skip render on frames where window has been resized
        LL_DEBUGS("Window") << "Resizing window" << LL_ENDL;
        LL_PROFILE_ZONE_NAMED_CATEGORY_DISPLAY("Resize Window");
        gGL.flush();
        glClear(GL_COLOR_BUFFER_BIT);
        gViewerWindow->getWindow()->swapBuffers();
        LLPipeline::refreshCachedSettings();
        gPipeline.resizeScreenTexture();
        gResizeScreenTexture = false;
        gWindowResized = false;
        return;
    }

    if (gResizeShadowTexture)
    { //skip render on frames where window has been resized
        gPipeline.resizeShadowTexture();
        // gResizeShadowTexture = false; // <FS:Beq/> This prevents the deferred resize from working properly.
    }

    gSnapshot = for_snapshot;

    if (LLPipeline::sRenderDeferred)
    { //hack to make sky show up in deferred snapshots
        for_snapshot = false;
    }

    LLGLSDefault gls_default;
    LLGLDepthTest gls_depth(GL_TRUE, GL_TRUE, GL_LEQUAL);

    LLVertexBuffer::unbind();

    LLGLState::checkStates();

    gPipeline.disableLights();

    // Don't draw if the window is hidden or minimized.
    // In fact, must explicitly check the minimized state before drawing.
    // Attempting to draw into a minimized window causes a GL error. JC
    if (   !gViewerWindow->getWindow()->getVisible() // <ID> headless
        || gNonInteractive // <ID> headless
        || (!(gIDHeadless && gSnapshot) // <ID> headless
            && (!gViewerWindow->getActive() || gViewerWindow->getWindow()->getMinimized()))) // <ID> headless
    {
        // Clean up memory the pools may have allocated
        if (rebuild)
        {
            stop_glerror();
            gPipeline.rebuildPools();
            stop_glerror();
        }

        // <FS:ND> FIRE-15789; Make sure there's not backlog for thousands and thousands of beam objects
        LLHUDObject::renderAllForTimer();
        // </FS:ND>

        stop_glerror();
        gViewerWindow->returnEmptyPicks();
        stop_glerror();

        // We still need to update the teleport progress (to get changes done
        // in TP states, else the sim does not get the messages signaling the
        // agent's arrival). This fixes BUG-230616. HB
        if (gTeleportDisplay)
        {
            // true = minimized, do not show/update the TP screen. HB
            update_tp_display(true);
        }

        // Run texture subsystem to discard memory while backgrounded
        if (!gNonInteractive)
        {
            LL_PROFILE_ZONE_NAMED("Update Images");
            FS_RECORD_BLOCK_TIME(FTM_FS_RENDER_UPDATE_IMAGES); // <FS:Trish/>

            {
                LL_PROFILE_ZONE_NAMED_CATEGORY_DISPLAY("Class");
                LLViewerTexture::updateClass();
            }

            {
                LL_PROFILE_ZONE_NAMED_CATEGORY_DISPLAY("Image Update Bump");
                gBumpImageList.updateImages();  // must be called before gTextureList version so that it's textures are thrown out first.
            }

            {
                LL_PROFILE_ZONE_NAMED_CATEGORY_DISPLAY("List");
                F32 max_image_decode_time = 0.050f * gFrameIntervalSeconds.value();          // 50 ms/second decode time
                max_image_decode_time     = llclamp(max_image_decode_time, 0.002f, 0.005f);  // min 2ms/frame, max 5ms/frame)
                gTextureList.updateImages(max_image_decode_time);
            }

            {
                LL_PROFILE_ZONE_NAMED_CATEGORY_DISPLAY("GLTF Materials Cleanup");
                // remove dead gltf materials
                gGLTFMaterialList.flushMaterials();
            }
        }
        return;
    }

    gViewerWindow->checkSettings();
    process_deferred_shader_reload(); // <FS:Trish/> coalesced shader reloads for settings changes

    {
        LL_PROFILE_ZONE_NAMED_CATEGORY_DISPLAY("Picking");
        FS_RECORD_BLOCK_TIME(FTM_FS_RENDER_PICK); // <FS:Trish/>
        gViewerWindow->performPick();
    }

    LLAppViewer::instance()->pingMainloopTimeout("Display:CheckStates");
    LLGLState::checkStates();

    //////////////////////////////////////////////////////////
    //
    // Logic for forcing window updates if we're in drone mode.
    //

    // *TODO: Investigate running display() during gHeadlessClient.  See if this early exit is needed DK 2011-02-18
    if (gHeadlessClient)
    {
#if LL_WINDOWS
        static F32 last_update_time = 0.f;
        if ((gFrameTimeSeconds - last_update_time) > 1.f)
        {
            InvalidateRect((HWND)gViewerWindow->getPlatformWindow(), NULL, false);
            last_update_time = gFrameTimeSeconds;
        }
#elif LL_DARWIN
        // MBW -- Do something clever here.
#endif
        // Not actually rendering, don't bother.
        return;
    }


    //
    // Bail out if we're in the startup state and don't want to try to
    // render the world.
    //
    // <FS:Ansariel> Revert to original state to prevent flickering if login progress screen is disabled
    //if (LLStartUp::getStartupState() < STATE_PRECACHE)
    if (LLStartUp::getStartupState() < STATE_STARTED)
    // </FS:Ansariel>
    {
        LLAppViewer::instance()->pingMainloopTimeout("Display:Startup");
        display_startup();
        return;
    }


    if (gShaderProfileFrame)
    {
        LLGLSLShader::initProfile();
    }

    //LLGLState::verify(false);

    /////////////////////////////////////////////////
    //
    // Update GL Texture statistics (used for discard logic?)
    //

    LLAppViewer::instance()->pingMainloopTimeout("Display:TextureStats");
    stop_glerror();

    LLImageGL::updateStats(gFrameTimeSeconds);

    static LLCachedControl<S32> avatar_name_tag_mode(gSavedSettings, "AvatarNameTagMode", 1);
    static LLCachedControl<S32> name_tag_show_group_titles(gSavedSettings, "GroupTitlesTagMode", 2 /*all group tags*/);
// <FS:CR> Aurora sim
    //LLVOAvatar::sRenderName = avatar_name_tag_mode;
    //LLVOAvatar::sRenderGroupTitles = avatar_name_tag_mode > 0 ? name_tag_show_group_titles : 0;;
    auto& world_instance = LLWorld::instance();
    LLVOAvatar::sRenderName = avatar_name_tag_mode > world_instance.getAllowRenderName() ? world_instance.getAllowRenderName() : avatar_name_tag_mode;
    LLVOAvatar::sRenderGroupTitles = LLVOAvatar::sRenderName > 0 ? name_tag_show_group_titles : 0;
// <FS:CR> Aurora sim

    gPipeline.mBackfaceCull = true;
    gFrameCount++;
    gRecentFrameCount++;
    if (gFocusMgr.getAppHasFocus())
    {
        gForegroundFrameCount++;
    }

    //////////////////////////////////////////////////////////
    //
    // Display start screen if we're teleporting, and skip render
    //

    if (gTeleportDisplay)
    {
        LL_PROFILE_ZONE_NAMED_CATEGORY_DISPLAY("Teleport Display");
        LLAppViewer::instance()->pingMainloopTimeout("Display:Teleport");
        // Note: false = not minimized, do update the TP screen. HB
        update_tp_display(false);
    }
    else if(LLAppViewer::instance()->logoutRequestSent())
    {
        LLAppViewer::instance()->pingMainloopTimeout("Display:Logout");
        F32 percent_done = gLogoutTimer.getElapsedTimeF32() * 100.f / gLogoutMaxTime;
        if (percent_done > 100.f)
        {
            percent_done = 100.f;
        }

        if( LLApp::isExiting() )
        {
            percent_done = 100.f;
        }

        gViewerWindow->setProgressPercent( percent_done );
        gViewerWindow->setProgressMessage(std::string());
    }
    else
    if (gRestoreGL)
    {
        LLAppViewer::instance()->pingMainloopTimeout("Display:RestoreGL");
        F32 percent_done = gRestoreGLTimer.getElapsedTimeF32() * 100.f / RESTORE_GL_TIME;
        if( percent_done > 100.f )
        {
            gViewerWindow->setShowProgress(false,false);
            gRestoreGL = false;
        }
        else
        {

            if( LLApp::isExiting() )
            {
                percent_done = 100.f;
            }

            gViewerWindow->setProgressPercent( percent_done );
        }
        gViewerWindow->setProgressMessage(std::string());
    }

    // <FS::Ansariel> Draw Distance stepping; originally based on SpeedRez by Henri Beauchamp, licensed under LGPL
    // Progressively increase draw distance after TP when required.
    static LLCachedControl<F32> renderFarClip(gSavedSettings, "RenderFarClip");
    if (gSavedDrawDistance > 0.0f && gAgent.getTeleportState() == LLAgent::TELEPORT_NONE)
    {
        if (gLastDrawDistanceStep != renderFarClip())
        {
            LLPresetsManager::instance().setIsDrawDistanceSteppingActive(false);
            gSavedDrawDistance = 0.0f;
            gLastDrawDistanceStep = 0.0f;
            gSavedSettings.setF32("FSSavedRenderFarClip", 0.0f);
        }

        if (gTeleportArrivalTimer.getElapsedTimeF32() >=
            (F32)gSavedSettings.getU32("FSRenderFarClipSteppingInterval"))
        {
            gTeleportArrivalTimer.reset();
            F32 current = gSavedSettings.getF32("RenderFarClip");
            if (gSavedDrawDistance > current)
            {
                current *= 2.0f;
                if (current > gSavedDrawDistance)
                {
                    current = gSavedDrawDistance;
                }
                gSavedSettings.setF32("RenderFarClip", current);
                gLastDrawDistanceStep = current;
            }
            if (current >= gSavedDrawDistance)
            {
                LLPresetsManager::instance().setIsDrawDistanceSteppingActive(false);
                gSavedDrawDistance = 0.0f;
                gLastDrawDistanceStep = 0.0f;
                gSavedSettings.setF32("FSSavedRenderFarClip", 0.0f);
            }
        }
    }
    // </FS::Ansariel>

    //////////////////////////
    //
    // Prepare for the next frame
    //

    /////////////////////////////
    //
    // Update the camera
    //
    //

    LLAppViewer::instance()->pingMainloopTimeout("Display:Camera");
    if (LLViewerCamera::instanceExists())
    {
        LLViewerCamera::getInstance()->setZoomParameters(zoom_factor, subfield);
        LLViewerCamera::getInstance()->setNear(MIN_NEAR_PLANE);
    }

    //////////////////////////
    //
    // clear the next buffer
    // (must follow dynamic texture writing since that uses the frame buffer)
    //

    if (gDisconnected)
    {
        LLAppViewer::instance()->pingMainloopTimeout("Display:Disconnected");
        render_ui();
        swap();
    }

    //////////////////////////
    //
    // Set rendering options
    //
    //
    LLAppViewer::instance()->pingMainloopTimeout("Display:RenderSetup");
    stop_glerror();

    ///////////////////////////////////////
    //
    // Slam lighting parameters back to our defaults.
    // Note that these are not the same as GL defaults...

    stop_glerror();
    gGL.setAmbientLightColor(LLColor4::white);
    stop_glerror();

    /////////////////////////////////////
    //
    // Render
    //
    // Actually push all of our triangles to the screen.
    //

    // <FS:Trish> FSRenderReverseZ: the clip convention, depth clear value and depth function before anything
    // draws this frame (dynamic textures, mirrors), not only before the main view: after a context restore the
    // mirror faces were drawn once with GL's defaults
    FSReverseZ::applyState();
    // </FS:Trish>
    // do render-to-texture stuff here
    if (gPipeline.hasRenderDebugFeatureMask(LLPipeline::RENDER_DEBUG_FEATURE_DYNAMIC_TEXTURES))
    {
        LLAppViewer::instance()->pingMainloopTimeout("Display:DynamicTextures");
        LL_PROFILE_ZONE_NAMED_CATEGORY_DISPLAY("Update Dynamic Textures");
        FS_RECORD_BLOCK_TIME(FTM_FS_RENDER_DYNAMIC_TEXTURES); // <FS:Trish/>
        if (LLViewerDynamicTexture::updateAllInstances())
        {
            gGL.setColorMask(true, true);
            glClear(GL_DEPTH_BUFFER_BIT);
        }
    }

    gViewerWindow->setup3DViewport();

    gPipeline.resetFrameStats();    // Reset per-frame statistics.

    if (!gDisconnected && !LLApp::isExiting())
    {
        // Render mirrors and associated hero probes before we render the rest of the scene.
        // This ensures the scene state in the hero probes are exactly the same as the rest of the scene before we render it.
        // <FS:Trish> FSRenderMirrorPlanar: the planar view also renders for snapshots
        //if (gPipeline.RenderMirrors && !gSnapshot)
        if (gPipeline.RenderMirrors && (!gSnapshot || FSMirrorPlanar::updateDuringSnapshot()))
        // </FS:Trish>
        {
            LL_PROFILE_ZONE_NAMED_CATEGORY_DISPLAY("Update hero probes");
            LL_PROFILE_GPU_ZONE("hero manager")
            FS_RECORD_BLOCK_TIME(FTM_FS_RENDER_HERO_PROBES); // <FS:Trish/>
            gPipeline.mHeroProbeManager.update();
            gPipeline.mHeroProbeManager.renderProbes();
        }

        LL_PROFILE_ZONE_NAMED_CATEGORY_DISPLAY("display - 1");
        LLAppViewer::instance()->pingMainloopTimeout("Display:Update");
        if (gPipeline.hasRenderType(LLPipeline::RENDER_TYPE_HUD))
        { //don't draw hud objects in this frame
            gPipeline.toggleRenderType(LLPipeline::RENDER_TYPE_HUD);
        }

        if (gPipeline.hasRenderType(LLPipeline::RENDER_TYPE_HUD_PARTICLES))
        { //don't draw hud particles in this frame
            gPipeline.toggleRenderType(LLPipeline::RENDER_TYPE_HUD_PARTICLES);
        }

        // <FS:Trish> FSPerfProfileLogInterval
        {
        FS_RECORD_BLOCK_TIME(FTM_FS_RENDER_SCENE_UPDATE);
        // </FS:Trish>
        stop_glerror();
        display_update_camera();
        stop_glerror();

        {
            LL_PROFILE_ZONE_NAMED_CATEGORY_DISPLAY("Env Update");
            // update all the sky/atmospheric/water settings
            LLEnvironment::instance().update(&camera); // <FS:Ansariel> Factor out calls to getInstance
        }

        // *TODO: merge these two methods
        {
            LL_PROFILE_ZONE_NAMED_CATEGORY_DISPLAY("HUD Update");
            LLHUDManager::getInstance()->updateEffects();
            LLHUDObject::updateAll();
            stop_glerror();
        }
        } // <FS:Trish/> FSPerfProfileLogInterval

        {
            LL_PROFILE_ZONE_NAMED_CATEGORY_DISPLAY("Update Geom");
            FS_RECORD_BLOCK_TIME(FTM_FS_RENDER_UPDATE_GEOM); // <FS:Trish/>
            const F32 max_geom_update_time = 0.005f*10.f*gFrameIntervalSeconds.value(); // 50 ms/second update time
            gPipeline.createObjects(max_geom_update_time);
            gPipeline.processPartitionQ();
            gPipeline.updateGeom(max_geom_update_time);
            stop_glerror();
            gPipeline.updateGL(); // <FS:Trish/> FSPerfProfileLogInterval: moved into this block for its timer
        // <FS:Trish>
        }
        // </FS:Trish>

        //gPipeline.updateGL(); // <FS:Trish/> moved into the block above

        stop_glerror();

        LLAppViewer::instance()->pingMainloopTimeout("Display:Cull");

        //Increment drawable frame counter
        LLDrawable::incrementVisible();

        LLSpatialGroup::sNoDelete = true;
        LLTexUnit::sWhiteTexture = LLViewerFetchedTexture::sWhiteImagep->getTexName();

        S32 occlusion = LLPipeline::sUseOcclusion;
        if (gDepthDirty)
        { //depth buffer is invalid, don't overwrite occlusion state
            LLPipeline::sUseOcclusion = llmin(occlusion, 1);
        }
        gDepthDirty = false;

        LLGLState::checkStates();

        static LLCullResult result;
        LLViewerCamera::sCurCameraID = LLViewerCamera::CAMERA_WORLD;
        LLPipeline::sUnderWaterRender = LLViewerCamera::getInstance()->cameraUnderWater();
        // <FS:Trish> FSPerfProfileLogInterval
        //gPipeline.updateCull(*LLViewerCamera::getInstance(), result);
        {
            FS_RECORD_BLOCK_TIME(FTM_FS_RENDER_CULL);
            gPipeline.updateCull(*LLViewerCamera::getInstance(), result);
        }
        // </FS:Trish>
        FSSkinOnce::beginFrame(); // <FS:Trish/> FSRenderSkinOnce: rigged meshes skinned once, before the first pass
        stop_glerror();

        LLGLState::checkStates();

        LLAppViewer::instance()->pingMainloopTimeout("Display:Swap");

        {
            LL_PROFILE_ZONE_NAMED_CATEGORY_DISPLAY("display - 2")
            FSDynamicResolution::beginScene(for_snapshot); // <FS:Trish/> Dynamic resolution: may resize the screen targets, starts the GPU timing
            FSFSR::beginFrame(for_snapshot); // <FS:Trish/> FSRenderFSR: its render scale, a resize when that changed
            if (gResizeScreenTexture)
            {
                gPipeline.resizeScreenTexture();
                gResizeScreenTexture = false;
            }

            gGL.setColorMask(true, true);
            glClearColor(0.f, 0.f, 0.f, 0.f);

            // <FS:Trish> FSRenderReverseZ: the clip convention, depth clear value and depth function, set again
            // each frame (a restored context starts from GL's defaults)
            FSReverseZ::applyState();
            // </FS:Trish>
            FSFrameData::beginFrame(gPipeline.mRT->screen, for_snapshot); // <FS:Trish/> render-architecture: the main view's camera history, resolutions
            FSTAA::beginFrame(gPipeline.mRT->screen); // <FS:Trish/> FSRenderTAA: whether it runs this frame, and its jitter
            FSPhotoShadows::beginFrame(gPipeline.mRT->screen); // <FS:Trish/> FSRenderPhotoShadows: whether this frame blends, its sun disc point
            FSFrameHooks::run(FSFramePoint::BeforeShadows, gPipeline, FSFrameData::get().mActive); // <FS:Trish/> render-architecture

            LLGLState::checkStates();

            if (!for_snapshot)
            {
                if (gFrameCount > 1 && !for_snapshot)
                { //for some reason, ATI 4800 series will error out if you
                  //try to generate a shadow before the first frame is through
                    FS_RECORD_BLOCK_TIME(FTM_FS_RENDER_SUN_SHADOW); // <FS:Trish/>
                    gPipeline.generateSunShadow(*LLViewerCamera::getInstance());
                // <FS:Trish>
                }
                // </FS:Trish>
                FSFrameHooks::run(FSFramePoint::AfterShadows, gPipeline, FSFrameData::get().mActive); // <FS:Trish/> render-architecture

                LLVertexBuffer::unbind();

                LLGLState::checkStates();

                glm::mat4 proj = get_current_projection();
                glm::mat4 mod = get_current_modelview();
                glViewport(0,0,512,512);

                // <FS:Trish> FSPerfProfileLogInterval
                //LLVOAvatar::updateImpostors();
                {
                    FS_RECORD_BLOCK_TIME(FTM_FS_RENDER_IMPOSTORS);
                    LLVOAvatar::updateImpostors();
                    FSSceneImpostors::update(); // FSRenderSceneImpostors: the cards the last frame asked for
                }
                // </FS:Trish>

                set_current_projection(proj);
                set_current_modelview(mod);
                gGL.matrixMode(LLRender::MM_PROJECTION);
                gGL.loadMatrix(glm::value_ptr(proj));
                gGL.matrixMode(LLRender::MM_MODELVIEW);
                gGL.loadMatrix(glm::value_ptr(mod));
                gViewerWindow->setup3DViewport();

                LLGLState::checkStates();
            }
            glClear(GL_DEPTH_BUFFER_BIT);
        }

        //////////////////////////////////////
        //
        // Update images, using the image stats generated during object update/culling
        //
        // Can put objects onto the retextured list.
        //
        // Doing this here gives hardware occlusion queries extra time to complete
        LLAppViewer::instance()->pingMainloopTimeout("Display:UpdateImages");

        {
            LL_PROFILE_ZONE_NAMED("Update Images");
            FS_RECORD_BLOCK_TIME(FTM_FS_RENDER_UPDATE_IMAGES); // <FS:Trish/>

            {
                LL_PROFILE_ZONE_NAMED_CATEGORY_DISPLAY("Class");
                LLViewerTexture::updateClass();
            }

            {
                LL_PROFILE_ZONE_NAMED_CATEGORY_DISPLAY("Image Update Bump");
                gBumpImageList.updateImages();  // must be called before gTextureList version so that it's textures are thrown out first.
            }

            {
                LL_PROFILE_ZONE_NAMED_CATEGORY_DISPLAY("List");
                F32 max_image_decode_time = 0.050f*gFrameIntervalSeconds.value(); // 50 ms/second decode time
                max_image_decode_time = llclamp(max_image_decode_time, 0.002f, 0.005f ); // min 2ms/frame, max 5ms/frame)
                // <FS:Trish>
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
                // </FS:Trish>
                gTextureList.updateImages(max_image_decode_time);
            }

            {
                LL_PROFILE_ZONE_NAMED_CATEGORY_DISPLAY("GLTF Materials Cleanup");
                //remove dead gltf materials
                gGLTFMaterialList.flushMaterials();
            }
        }

        LLGLState::checkStates();

        ///////////////////////////////////
        //
        // StateSort
        //
        // Responsible for taking visible objects, and adding them to the appropriate draw orders.
        // In the case of alpha objects, z-sorts them first.
        // Also creates special lists for outlines and selected face rendering.
        //
        LLAppViewer::instance()->pingMainloopTimeout("Display:StateSort");
        {
            LL_PROFILE_ZONE_NAMED_CATEGORY_DISPLAY("display - 4")
            FS_RECORD_BLOCK_TIME(FTM_FS_RENDER_STATESORT); // <FS:Trish/>
            LLViewerCamera::sCurCameraID = LLViewerCamera::CAMERA_WORLD;
            gPipeline.stateSort(camera, result); // <FS:Ansariel> Factor out calls to getInstance
            stop_glerror();

            if (rebuild)
            {
                //////////////////////////////////////
                //
                // rebuildPools
                //
                //
                gPipeline.rebuildPools();
                stop_glerror();
            }
        }

        LLSceneMonitor::getInstance()->fetchQueryResult();

        LLGLState::checkStates();

        LLPipeline::sUseOcclusion = occlusion;

        {
            LLAppViewer::instance()->pingMainloopTimeout("Display:Sky");
            LL_PROFILE_ZONE_NAMED_CATEGORY_ENVIRONMENT("update sky"); //LL_RECORD_BLOCK_TIME(FTM_UPDATE_SKY);
            FS_RECORD_BLOCK_TIME(FTM_FS_RENDER_SKY); // <FS:Trish/>
            gSky.updateSky();
        }

        if(gUseWireframe)
        {
            glClearColor(0.5f, 0.5f, 0.5f, 0.f);
            glClear(GL_COLOR_BUFFER_BIT);
        }

        LLAppViewer::instance()->pingMainloopTimeout("Display:RenderStart");

        //// render frontmost floater opaque for occlusion culling purposes
        //LLFloater* frontmost_floaterp = gFloaterView->getFrontmost();
        //// assumes frontmost floater with focus is opaque
        //if (frontmost_floaterp && gFocusMgr.childHasKeyboardFocus(frontmost_floaterp))
        //{
        //  gGL.matrixMode(LLRender::MM_MODELVIEW);
        //  gGL.pushMatrix();
        //  {
        //      gGL.getTexUnit(0)->unbind(LLTexUnit::TT_TEXTURE);

        //      glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_TRUE);
        //      gGL.loadIdentity();

        //      LLRect floater_rect = frontmost_floaterp->calcScreenRect();
        //      // deflate by one pixel so rounding errors don't occlude outside of floater extents
        //      floater_rect.stretch(-1);
        //      LLRectf floater_3d_rect((F32)floater_rect.mLeft / (F32)gViewerWindow->getWindowWidthScaled(),
        //                              (F32)floater_rect.mTop / (F32)gViewerWindow->getWindowHeightScaled(),
        //                              (F32)floater_rect.mRight / (F32)gViewerWindow->getWindowWidthScaled(),
        //                              (F32)floater_rect.mBottom / (F32)gViewerWindow->getWindowHeightScaled());
        //      floater_3d_rect.translate(-0.5f, -0.5f);
        //      gGL.translatef(0.f, 0.f, -LLViewerCamera::getInstance()->getNear());
        //      gGL.scalef(LLViewerCamera::getInstance()->getNear() * LLViewerCamera::getInstance()->getAspect() / sinf(LLViewerCamera::getInstance()->getView()), LLViewerCamera::getInstance()->getNear() / sinf(LLViewerCamera::getInstance()->getView()), 1.f);
        //      gGL.color4fv(LLColor4::white.mV);
        //      gGL.begin(LLVertexBuffer::QUADS);
        //      {
        //          gGL.vertex3f(floater_3d_rect.mLeft, floater_3d_rect.mBottom, 0.f);
        //          gGL.vertex3f(floater_3d_rect.mLeft, floater_3d_rect.mTop, 0.f);
        //          gGL.vertex3f(floater_3d_rect.mRight, floater_3d_rect.mTop, 0.f);
        //          gGL.vertex3f(floater_3d_rect.mRight, floater_3d_rect.mBottom, 0.f);
        //      }
        //      gGL.end();
        //      glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        //  }
        //  gGL.popMatrix();
        //}

        LLPipeline::sUnderWaterRender = LLViewerCamera::getInstance()->cameraUnderWater();

// <FS:CR> Aurora Sim
        if (!LLWorld::getInstance()->getAllowRenderWater())
        {
            LLPipeline::sUnderWaterRender = false;
        }
// </FS:CR> Aurora Sim
        LLGLState::checkStates();

        stop_glerror();

        gGL.setColorMask(true, true);

        gPipeline.mRT->deferredScreen.bindTarget();
        if (gUseWireframe)
        {
            constexpr F32 g = 0.5f;
            glClearColor(g, g, g, 1.f);
        }
        else
        {
            glClearColor(1, 0, 1, 1);
        }
        gPipeline.mRT->deferredScreen.clear();

        gGL.setColorMask(true, false);

        LLAppViewer::instance()->pingMainloopTimeout("Display:RenderGeom");

        if (!(LLAppViewer::instance()->logoutRequestSent() && LLAppViewer::instance()->hasSavedFinalSnapshot())
                && !gRestoreGL)
        {
            LL_PROFILE_ZONE_NAMED_CATEGORY_DISPLAY("display - 5")
            FS_RECORD_BLOCK_TIME(FTM_FS_RENDER_GBUFFER); // <FS:Trish/>
            LLViewerCamera::sCurCameraID = LLViewerCamera::CAMERA_WORLD;

            static LLCachedControl<bool> render_depth_pre_pass(gSavedSettings, "RenderDepthPrePass", false);
            if (render_depth_pre_pass)
            {
                FSFrameData::captureCamera(); // <FS:Trish/> render-architecture: the camera as culling saw it
                FSTAA::JitterScope fs_taa_jitter(true); // <FS:Trish/> FSRenderTAA: the same jitter as the G-buffer it lays depth for
                gGL.setColorMask(false, false);

                constexpr U32 types[] = {
                    LLRenderPass::PASS_SIMPLE,
                    LLRenderPass::PASS_FULLBRIGHT,
                    LLRenderPass::PASS_SHINY
                };

                U32 num_types = LL_ARRAY_SIZE(types);
                gOcclusionProgram.bind();
                for (U32 i = 0; i < num_types; i++)
                {
                    gPipeline.renderObjects(types[i], LLVertexBuffer::MAP_VERTEX, false);
                }

                gOcclusionProgram.unbind();

            }

            gGL.setColorMask(true, true);
            FSVRS::beginGBuffer(for_snapshot); // <FS:Trish/> Variable rate shading: main camera G-buffer only
            FSGPUOcclusion::beginFrame(for_snapshot); // <FS:Trish/> FSRenderGPUOcclusionCulling: main camera G-buffer only
            gPipeline.renderGeomDeferred(*LLViewerCamera::getInstance(), true);
            FSGPUOcclusion::endFrame(); // <FS:Trish/> FSRenderGPUOcclusionCulling
            FSVRS::endGBuffer(); // <FS:Trish/> Variable rate shading
            FSFrameHooks::run(FSFramePoint::AfterGBuffer, gPipeline, FSFrameData::get().mActive); // <FS:Trish/> render-architecture
        }

        {
            LL_PROFILE_ZONE_NAMED_CATEGORY_DISPLAY("Texture Unbind");
            for (S32 i = 0; i < gGLManager.mNumTextureImageUnits; i++)
            { //dummy cleanup of any currently bound textures
                if (gGL.getTexUnit(i)->getCurrType() != LLTexUnit::TT_NONE)
                {
                    gGL.getTexUnit(i)->unbind(gGL.getTexUnit(i)->getCurrType());
                    gGL.getTexUnit(i)->disable();
                }
            }
        }

        LLAppViewer::instance()->pingMainloopTimeout("Display:RenderFlush");

        LLRenderTarget &rt = (gPipeline.sRenderDeferred ? gPipeline.mRT->deferredScreen : gPipeline.mRT->screen);
        rt.flush();

        if (LLPipeline::sRenderDeferred)
        {
            FS_RECORD_BLOCK_TIME(FTM_FS_RENDER_LIGHTING); // <FS:Trish/>
            // <FS:Trish> FSRenderTAA, FSRenderFSR: the screen-space and lighting passes rebuild positions from the
            // G-buffer's jittered depth, so they get its jittered projection (inv_proj). With the plain one, a
            // surface lying on a reflection probe's box face moved in and out of the box with the jitter, and the
            // probe's light strobed on it at grazing angles.
            FSTAA::JitterScope fs_taa_lighting_jitter(FSFrameData::get().mActive);
            // </FS:Trish>
            // <FS:Trish> GCP: the screen-space reflections, traced into the SSR buffer before the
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
            // </FS:Trish>
            FSFrameHooks::run(FSFramePoint::BeforeLighting, gPipeline, FSFrameData::get().mActive); // <FS:Trish/> render-architecture
            gPipeline.renderDeferredLighting();
        }

        LLPipeline::sUnderWaterRender = false;

        {
            //capture the frame buffer.
            LLSceneMonitor::getInstance()->capture();
        }

        LLAppViewer::instance()->pingMainloopTimeout("Display:RenderUI");
        if (!for_snapshot)
        {
            // <FS:Trish> FSPerfProfileLogInterval
            //render_ui();
            //swap();
            {
                FS_RECORD_BLOCK_TIME(FTM_FS_RENDER_UI_ALL);
                render_ui();
            }
            {
                FS_RECORD_BLOCK_TIME(FTM_FS_RENDER_SWAP);
                swap();
            }
            // </FS:Trish>
        // <FS:Trish>
        }
        // </FS:Trish>


        LLSpatialGroup::sNoDelete = false;

        gPipeline.clearReferences();
    }

    LLAppViewer::instance()->pingMainloopTimeout("Display:FrameStats");

    stop_glerror();

    display_stats();

    LLAppViewer::instance()->pingMainloopTimeout("Display:Done");

    gShiftFrame = false;

    if (gShaderProfileFrame)
    {
        gShaderProfileFrame = false;
        boost::json::value stats{ boost::json::object_kind };
        getProfileStatsContext(stats.as_object());
        LLGLSLShader::finishProfile(stats);

        auto report_name = getProfileStatsFilename();
        llofstream outf(report_name);
        if (! outf)
        {
            LL_WARNS() << "Couldn't write to " << std::quoted(report_name) << LL_ENDL;
        }
        else
        {
            outf << stats;
            LL_INFOS() << "(also dumped to " << std::quoted(report_name) << ")" << LL_ENDL;
        }
    }
}

void getProfileStatsContext(boost::json::object& stats)
{
    // populate the context with info from LLFloaterAbout
    auto contextit = stats.emplace("context",
                                   LlsdToJson(LLAppViewer::instance()->getViewerInfo())).first;
    auto& context = contextit->value().as_object();

    // then add a few more things
    unsigned char unique_id[MAC_ADDRESS_BYTES]{};
    LLMachineID::getUniqueID(unique_id, sizeof(unique_id));
    context.emplace("machine", stringize(LL::hexdump(unique_id, sizeof(unique_id))));
    context.emplace("grid", LLGridManager::instance().getGrid());
    LLViewerRegion* region = gAgent.getRegion();
    if (region)
    {
        context.emplace("regionid", stringize(region->getRegionID()));
    }
    LLParcel* parcel = LLViewerParcelMgr::instance().getAgentParcel();
    if (parcel)
    {
        context.emplace("parcel", parcel->getName());
        context.emplace("parcelid", parcel->getLocalID());
    }
    context.emplace("time", LLDate::now().toHTTPDateString("%Y-%m-%dT%H:%M:%S"));
}

std::string getProfileStatsFilename()
{
    std::ostringstream basebuff;
    // viewer build
    basebuff << "profile.v" << LLVersionInfo::instance().getBuild();
    // machine ID: zero-initialize unique_id in case LLMachineID fails
    unsigned char unique_id[MAC_ADDRESS_BYTES]{};
    LLMachineID::getUniqueID(unique_id, sizeof(unique_id));
    basebuff << ".m" << LL::hexdump(unique_id, sizeof(unique_id));
    // region ID
    LLViewerRegion *region = gAgent.getRegion();
    basebuff << ".r" << (region? region->getRegionID() : LLUUID());
    // local parcel ID
    LLParcel* parcel = LLViewerParcelMgr::instance().getAgentParcel();
    basebuff << ".p" << (parcel? parcel->getLocalID() : 0);
    // date/time -- omit seconds for now
    auto now = LLDate::now();
    basebuff << ".t" << LLDate::now().toHTTPDateString("%Y-%m-%dT%H-%M-");
    // put this candidate file in our logs directory
    auto base = gDirUtilp->getExpandedFilename(LL_PATH_LOGS, basebuff.str());
    S32 sec;
    now.split(nullptr, nullptr, nullptr, nullptr, nullptr, &sec);
    // Loop over finished filename, incrementing sec until we find one that
    // doesn't yet exist. Should rarely loop (only if successive calls within
    // same second), may produce (e.g.) sec==61, but avoids collisions and
    // preserves chronological filename sort order.
    std::string name;
    do
    {
        // base + missing 2-digit seconds, append ".json"
        // post-increment sec in case we have to try again
        name = stringize(base, std::setw(2), std::setfill('0'), sec++, ".json");
    } while (LLFile::exists(name));
    return name;
}

// WIP simplified copy of display() that does minimal work
void display_cube_face()
{
    LL_PROFILE_ZONE_NAMED_CATEGORY_DISPLAY("Render Cube Face");
    LL_PROFILE_GPU_ZONE("display cube face");

    llassert(!gSnapshot);
    llassert(!gTeleportDisplay);
    llassert(LLStartUp::getStartupState() >= STATE_PRECACHE);
    llassert(!LLAppViewer::instance()->logoutRequestSent());
    llassert(!gRestoreGL);

    bool rebuild = false;

    LLGLSDefault gls_default;
    LLGLDepthTest gls_depth(GL_TRUE, GL_TRUE, GL_LEQUAL);

    LLVertexBuffer::unbind();

    gPipeline.disableLights();

    gPipeline.mBackfaceCull = true;

    gViewerWindow->setup3DViewport();

    if (gPipeline.hasRenderType(LLPipeline::RENDER_TYPE_HUD))
    { //don't draw hud objects in this frame
        gPipeline.toggleRenderType(LLPipeline::RENDER_TYPE_HUD);
    }

    if (gPipeline.hasRenderType(LLPipeline::RENDER_TYPE_HUD_PARTICLES))
    { //don't draw hud particles in this frame
        gPipeline.toggleRenderType(LLPipeline::RENDER_TYPE_HUD_PARTICLES);
    }

    display_update_camera();

    {
        LL_PROFILE_ZONE_NAMED_CATEGORY_DISPLAY("Env Update");
        // update all the sky/atmospheric/water settings
        LLEnvironment::instance().update(LLViewerCamera::getInstance());
    }

    LLSpatialGroup::sNoDelete = true;

    S32 occlusion = LLPipeline::sUseOcclusion;
    LLPipeline::sUseOcclusion = 0; // occlusion data is from main camera point of view, don't read or write it during cube snapshots
    //gDepthDirty = true; //let "real" render pipe know it can't trust the depth buffer for occlusion data

    static LLCullResult result;
    LLViewerCamera::sCurCameraID = LLViewerCamera::CAMERA_WORLD;
    LLPipeline::sUnderWaterRender = LLViewerCamera::getInstance()->cameraUnderWater();
    gPipeline.updateCull(*LLViewerCamera::getInstance(), result);
    FSSkinOnce::beginFrame(); // <FS:Trish/> FSRenderSkinOnce: once a frame, whichever view draws first

    gGL.setColorMask(true, true);

    glClearColor(0.f, 0.f, 0.f, 0.f);
    gPipeline.generateSunShadow(*LLViewerCamera::getInstance());

    glClear(GL_DEPTH_BUFFER_BIT); // | GL_STENCIL_BUFFER_BIT);

    {
        LLViewerCamera::sCurCameraID = LLViewerCamera::CAMERA_WORLD;
        gPipeline.stateSort(*LLViewerCamera::getInstance(), result);

        if (rebuild)
        {
            //////////////////////////////////////
            //
            // rebuildPools
            //
            //
            gPipeline.rebuildPools();
            stop_glerror();
        }
    }

    LLPipeline::sUseOcclusion = occlusion;

    LLAppViewer::instance()->pingMainloopTimeout("Display:RenderStart");

    LLPipeline::sUnderWaterRender = LLViewerCamera::getInstance()->cameraUnderWater();

    gGL.setColorMask(true, true);

    gPipeline.mRT->deferredScreen.bindTarget();
    if (gUseWireframe)
    {
        glClearColor(0.5f, 0.5f, 0.5f, 1.f);
    }
    else
    {
        glClearColor(1.f, 0.f, 1.f, 1.f);
    }
    gPipeline.mRT->deferredScreen.clear();

    LLViewerCamera::sCurCameraID = LLViewerCamera::CAMERA_WORLD;

    // <FS:Trish> FSPerfProbeRelight: a reflection probe face whose scene hasn't changed takes its stored
    // G-buffer and draws only the sky into it; a fully rendered one keeps its G-buffer for next time
    //gPipeline.renderGeomDeferred(*LLViewerCamera::getInstance());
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
    // </FS:Trish>

    gPipeline.mRT->deferredScreen.flush();

    gPipeline.renderDeferredLighting();

    LLPipeline::sUnderWaterRender = false;

    // Finalize scene
    //gPipeline.renderFinalize();

    LLSpatialGroup::sNoDelete = false;
    gPipeline.clearReferences();
}

void render_hud_attachments()
{
    LLPerfStats::RecordSceneTime T ( LLPerfStats::StatType_t::RENDER_HUDS); // render time capture - Primary contributor to HUDs (though these end up in render batches)
    gGL.matrixMode(LLRender::MM_PROJECTION);
    gGL.pushMatrix();
    gGL.matrixMode(LLRender::MM_MODELVIEW);
    gGL.pushMatrix();

    glm::mat4 current_proj = get_current_projection();
    glm::mat4 current_mod = get_current_modelview();

    // clamp target zoom level to reasonable values
//  gAgentCamera.mHUDTargetZoom = llclamp(gAgentCamera.mHUDTargetZoom, 0.1f, 1.f);
// [RLVa:KB] - Checked: 2010-08-22 (RLVa-1.2.1a) | Modified: RLVa-1.0.0c
    gAgentCamera.mHUDTargetZoom = llclamp(gAgentCamera.mHUDTargetZoom, (!gRlvAttachmentLocks.hasLockedHUD()) ? 0.1f : 0.85f, 1.f);
// [/RLVa:KB]

    // smoothly interpolate current zoom level
    gAgentCamera.mHUDCurZoom = lerp(gAgentCamera.mHUDCurZoom, gAgentCamera.getAgentHUDTargetZoom(), LLSmoothInterpolation::getInterpolant(0.03f));

    if (LLPipeline::sShowHUDAttachments && !gDisconnected && setup_hud_matrices())
    {
        LLPipeline::sRenderingHUDs = true;
        LLCamera hud_cam = *LLViewerCamera::getInstance();
        hud_cam.setOrigin(-1.f, 0.f, 0.f);
        hud_cam.setAxes(LLVector3(1.f, 0.f, 0.f), LLVector3(0.f, 1.f, 0.f), LLVector3(0.f, 0.f, 1.f));
        LLViewerCamera::updateFrustumPlanes(hud_cam, true);

        static LLCachedControl<bool> render_hud_particles(gSavedSettings, "RenderHUDParticles", false);
        bool render_particles = gPipeline.hasRenderType(LLPipeline::RENDER_TYPE_PARTICLES) && render_hud_particles;

        //only render hud objects
        gPipeline.pushRenderTypeMask();

        // turn off everything
        gPipeline.andRenderTypeMask(LLPipeline::END_RENDER_TYPES);
        // turn on HUD
        gPipeline.toggleRenderType(LLPipeline::RENDER_TYPE_HUD);
        // turn on HUD particles
        gPipeline.toggleRenderType(LLPipeline::RENDER_TYPE_HUD_PARTICLES);

        // if particles are off, turn off hud-particles as well
        if (!render_particles)
        {
            // turn back off HUD particles
            gPipeline.toggleRenderType(LLPipeline::RENDER_TYPE_HUD_PARTICLES);
        }

        bool has_ui = gPipeline.hasRenderDebugFeatureMask(LLPipeline::RENDER_DEBUG_FEATURE_UI);
        if (has_ui)
        {
            gPipeline.toggleRenderDebugFeature(LLPipeline::RENDER_DEBUG_FEATURE_UI);
        }

        S32 use_occlusion = LLPipeline::sUseOcclusion;
        LLPipeline::sUseOcclusion = 0;

        //cull, sort, and render hud objects
        static LLCullResult result;
        LLSpatialGroup::sNoDelete = true;

        LLViewerCamera::sCurCameraID = LLViewerCamera::CAMERA_WORLD;
        gPipeline.updateCull(hud_cam, result, true);

        // Toggle render types
        gPipeline.toggleRenderType(LLPipeline::RENDER_TYPE_BUMP);
        gPipeline.toggleRenderType(LLPipeline::RENDER_TYPE_SIMPLE);
        gPipeline.toggleRenderType(LLPipeline::RENDER_TYPE_VOLUME);
        gPipeline.toggleRenderType(LLPipeline::RENDER_TYPE_ALPHA);
        gPipeline.toggleRenderType(LLPipeline::RENDER_TYPE_ALPHA_PRE_WATER);
        gPipeline.toggleRenderType(LLPipeline::RENDER_TYPE_ALPHA_MASK);
        gPipeline.toggleRenderType(LLPipeline::RENDER_TYPE_FULLBRIGHT_ALPHA_MASK);
        gPipeline.toggleRenderType(LLPipeline::RENDER_TYPE_FULLBRIGHT);
        gPipeline.toggleRenderType(LLPipeline::RENDER_TYPE_GLTF_PBR);
        gPipeline.toggleRenderType(LLPipeline::RENDER_TYPE_GLTF_PBR_ALPHA_MASK);

        // Toggle render passes
        gPipeline.toggleRenderType(LLPipeline::RENDER_TYPE_PASS_ALPHA);
        gPipeline.toggleRenderType(LLPipeline::RENDER_TYPE_PASS_ALPHA_MASK);
        gPipeline.toggleRenderType(LLPipeline::RENDER_TYPE_PASS_BUMP);
        gPipeline.toggleRenderType(LLPipeline::RENDER_TYPE_PASS_MATERIAL);
        gPipeline.toggleRenderType(LLPipeline::RENDER_TYPE_PASS_FULLBRIGHT);
        gPipeline.toggleRenderType(LLPipeline::RENDER_TYPE_PASS_FULLBRIGHT_ALPHA_MASK);
        gPipeline.toggleRenderType(LLPipeline::RENDER_TYPE_PASS_FULLBRIGHT_SHINY);
        gPipeline.toggleRenderType(LLPipeline::RENDER_TYPE_PASS_SHINY);
        gPipeline.toggleRenderType(LLPipeline::RENDER_TYPE_PASS_INVISIBLE);
        gPipeline.toggleRenderType(LLPipeline::RENDER_TYPE_PASS_INVISI_SHINY);
        gPipeline.toggleRenderType(LLPipeline::RENDER_TYPE_PASS_GLTF_PBR);
        gPipeline.toggleRenderType(LLPipeline::RENDER_TYPE_PASS_GLTF_PBR_ALPHA_MASK);

        gPipeline.stateSort(hud_cam, result);

        gPipeline.renderGeomPostDeferred(hud_cam);

        LLSpatialGroup::sNoDelete = false;
        //gPipeline.clearReferences();

        render_hud_elements();

        //restore type mask
        gPipeline.popRenderTypeMask();

        if (has_ui)
        {
            gPipeline.toggleRenderDebugFeature(LLPipeline::RENDER_DEBUG_FEATURE_UI);
        }
        LLPipeline::sUseOcclusion = use_occlusion;
        LLPipeline::sRenderingHUDs = false;
    }
    gGL.matrixMode(LLRender::MM_PROJECTION);
    gGL.popMatrix();
    gGL.matrixMode(LLRender::MM_MODELVIEW);
    gGL.popMatrix();

    set_current_projection(current_proj);
    set_current_modelview(current_mod);
}

LLRect get_whole_screen_region()
{
    // <FS:Ansariel> Factor out calls to getInstance
    LLViewerCamera& camera = LLViewerCamera::instance();

    LLRect whole_screen = gViewerWindow->getWorldViewRectScaled();

    // apply camera zoom transform (for high res screenshots)
    F32 zoom_factor = camera.getZoomFactor(); // <FS:Ansariel> Factor out calls to getInstance
    S16 sub_region = camera.getZoomSubRegion(); // <FS:Ansariel> Factor out calls to getInstance
    if (zoom_factor > 1.f)
    {
        S32 num_horizontal_tiles = llceil(zoom_factor);
        S32 tile_width = ll_round((F32)gViewerWindow->getWorldViewWidthScaled() / zoom_factor);
        S32 tile_height = ll_round((F32)gViewerWindow->getWorldViewHeightScaled() / zoom_factor);
        int tile_y = sub_region / num_horizontal_tiles;
        int tile_x = sub_region - (tile_y * num_horizontal_tiles);

        whole_screen.setLeftTopAndSize(tile_x * tile_width, gViewerWindow->getWorldViewHeightScaled() - (tile_y * tile_height), tile_width, tile_height);
    }
    return whole_screen;
}

bool get_hud_matrices(const LLRect& screen_region, glm::mat4 &proj, glm::mat4&model)
{
    if (isAgentAvatarValid() && gAgentAvatarp->hasHUDAttachment())
    {
        F32 zoom_level = gAgentCamera.mHUDCurZoom;
        LLBBox hud_bbox = gAgentAvatarp->getHUDBBox();

        F32 hud_depth = llmax(1.f, hud_bbox.getExtentLocal().mV[VX] * 1.1f);

        // <FS:Ansariel> Factor out calls to getInstance
        //proj = glm::ortho(-0.5f * LLViewerCamera::getInstance()->getAspect(), 0.5f * LLViewerCamera::getInstance()->getAspect(), -0.5f, 0.5f, 0.f, hud_depth);
        //proj[2][2] = -0.01f;

        F32 aspect_ratio = LLViewerCamera::getInstance()->getAspect();
        proj = glm::ortho(-0.5f * aspect_ratio, 0.5f * aspect_ratio, -0.5f, 0.5f, 0.f, hud_depth);
        proj[2][2] = -0.01f;
        // <//FS:Ansariel> Factor out calls to getInstance

        F32 scale_x = (F32)gViewerWindow->getWorldViewWidthScaled() / (F32)screen_region.getWidth();
        F32 scale_y = (F32)gViewerWindow->getWorldViewHeightScaled() / (F32)screen_region.getHeight();

        glm::mat4 mat = glm::identity<glm::mat4>();
        mat = glm::translate(mat,
            glm::vec3(clamp_rescale((F32)(screen_region.getCenterX() - screen_region.mLeft), 0.f, (F32)gViewerWindow->getWorldViewWidthScaled(), 0.5f * scale_x * aspect_ratio, -0.5f * scale_x * aspect_ratio),
                clamp_rescale((F32)(screen_region.getCenterY() - screen_region.mBottom), 0.f, (F32)gViewerWindow->getWorldViewHeightScaled(), 0.5f * scale_y, -0.5f * scale_y),
                0.f));
        mat = glm::scale(mat, glm::vec3(scale_x, scale_y, 1.f));
        proj *= mat;

        glm::mat4 tmp_model = glm::make_mat4(OGL_TO_CFR_ROTATION);
        mat = glm::identity<glm::mat4>();
        mat = glm::translate(mat, glm::vec3(-hud_bbox.getCenterLocal().mV[VX] + (hud_depth * 0.5f), 0.f, 0.f));
        mat = glm::scale(mat, glm::vec3(zoom_level));
        tmp_model *= mat;
        model = tmp_model;

        return true;
    }
    else
    {
        return false;
    }
}

bool get_hud_matrices(glm::mat4 &proj, glm::mat4&model)
{
    LLRect whole_screen = get_whole_screen_region();
    return get_hud_matrices(whole_screen, proj, model);
}

bool setup_hud_matrices()
{
    LLRect whole_screen = get_whole_screen_region();
    return setup_hud_matrices(whole_screen);
}

bool setup_hud_matrices(const LLRect& screen_region)
{
    glm::mat4 proj, model;
    bool result = get_hud_matrices(screen_region, proj, model);
    if (!result) return result;

    // set up transform to keep HUD objects in front of camera
    gGL.matrixMode(LLRender::MM_PROJECTION);
    gGL.loadMatrix(glm::value_ptr(proj));
    set_current_projection(proj);

    gGL.matrixMode(LLRender::MM_MODELVIEW);
    gGL.loadMatrix(glm::value_ptr(model));
    set_current_modelview(model);
    return true;
}

void render_ui(F32 zoom_factor, int subfield)
{
    LLPerfStats::RecordSceneTime T ( LLPerfStats::StatType_t::RENDER_UI ); // render time capture - Primary UI stat can have HUD time overlap (TODO)
    LL_PROFILE_ZONE_SCOPED_CATEGORY_UI; //LL_RECORD_BLOCK_TIME(FTM_RENDER_UI);
    // <FS:Trish> FSRenderGPUTimings: "ui" from after renderFinalize (its own zone), so the post chain isn't counted as UI
    //LL_PROFILE_GPU_ZONE("ui");
    // </FS:Trish>
    LLGLState::checkStates();

    glm::mat4 saved_view = get_current_modelview();

    if (!gSnapshot)
    {
        gGL.pushMatrix();
        gGL.loadMatrix(gGLLastModelView);
        set_current_modelview(glm::make_mat4(gGLLastModelView));
    }

    if(LLSceneMonitor::getInstance()->needsUpdate())
    {
        gGL.pushMatrix();
        gViewerWindow->setup2DRender();
        LLSceneMonitor::getInstance()->compare();
        gViewerWindow->setup3DRender();
        gGL.popMatrix();
    }

    // apply gamma correction and post effects
    // <FS:Trish> FSPerfProfileLogInterval
    //gPipeline.renderFinalize();
    {
        FS_RECORD_BLOCK_TIME(FTM_FS_RENDER_FINALIZE);
        gPipeline.renderFinalize();
    }
    // </FS:Trish>
    FSDynamicResolution::endScene(); // <FS:Trish/> Dynamic resolution: ends the GPU timing

    // <FS:Trish>
    {
    // </FS:Trish>
        LL_PROFILE_GPU_ZONE("ui"); // <FS:Trish/> FSRenderGPUTimings: the HUD and UI only (see above)
        LLGLState::checkStates();


        LL_PROFILE_ZONE_NAMED_CATEGORY_UI("HUD");
    // <FS:Trish> FSPerfProfileLogInterval
    //render_hud_elements();
    {
        FS_RECORD_BLOCK_TIME(FTM_FS_RENDER_HUD);
        render_hud_elements();
    }
    // FSRenderFSRFrameGen: the world view with its outlines and parcel lines, without the UI: these move with the
    // world, so they are interpolated with it instead of pasted unmoved over the generated frame
    FSFSR::afterWorldOverlays();
    // </FS:Trish>
// [RLVa:KB] - Checked: RLVa-2.2 (@setoverlay)
        // <ID:SetOverlay> Hover text and name tags go under the overlay, HUD attachments and the UI stay above it
        const bool render_ui = gPipeline.hasRenderDebugFeatureMask(LLPipeline::RENDER_DEBUG_FEATURE_UI);
        const bool has_overlay = RlvActions::hasBehaviour(RLV_BHVR_SETOVERLAY);
        if (has_overlay)
        {
            if (render_ui)
            {
                LLHUDObject::renderAll();
            }
            LLVfxManager::instance().runEffect(EVisualEffect::RlvOverlay);
        }
        // </ID:SetOverlay>
// [/RLVa:KB]
        LLGLState::checkStates();
        // <FS:Trish> FSPerfProfileLogInterval
        //render_hud_attachments();
        {
            FS_RECORD_BLOCK_TIME(FTM_FS_RENDER_HUD);
            render_hud_attachments();
        }
        // </FS:Trish>

        LLGLState::checkStates();

        LLGLSDefault gls_default;
        LLGLSUIDefault gls_ui;
        {
            gPipeline.disableLights();
        }

        if (render_ui)
        {
            if (!gDisconnected)
            {
                LL_PROFILE_ZONE_NAMED_CATEGORY_UI("UI 3D"); //LL_RECORD_BLOCK_TIME(FTM_RENDER_UI_3D);
                FS_RECORD_BLOCK_TIME(FTM_FS_RENDER_UI_3D); // <FS:Trish/>
                LLGLState::checkStates();
                render_ui_3d();
                LLGLState::checkStates();
            }
            else
            {
                render_disconnected_background();
            }
        }
        else
        {
            // Make sure particle effects disappear
            LLHUDObject::renderAllForTimer();
        }

        if (render_ui)
        {
            LL_PROFILE_ZONE_NAMED_CATEGORY_UI("UI 2D"); //LL_RECORD_BLOCK_TIME(FTM_RENDER_UI_2D);
            FS_RECORD_BLOCK_TIME(FTM_FS_RENDER_UI_2D); // <FS:Trish/>
            // <ID:SetOverlay>
            if (!has_overlay)
            // </ID:SetOverlay>
            // <FS:Trish> FSRenderTAA, FSRenderFSR: name tags test against the conservative depth, as the outlines and
            // parcel lines do (render_hud_elements), not the jittered one the present wrote: where something stood in
            // front of a tag, its edge moved by a pixel with the jitter every frame
            //LLHUDObject::renderAll();
            {
                FSTAA::PresentedDepthScope fs_taa_depth(!gPipeline.hasRenderDebugMask(LLPipeline::RENDER_DEBUG_PHYSICS_SHAPES));
                LLHUDObject::renderAll();
            }
            // </FS:Trish>
            render_ui_2d();
        }
        // <FS:Beq> FIRE-33239 - particles do not sie when UI is disabled
        if (!render_ui)
        {
            // Make sure particle effects disappear
            LLHUDObject::renderAllForTimer();
        }
        // </FS:Beq>

        gViewerWindow->setup2DRender();
        gViewerWindow->updateDebugText();
        gViewerWindow->drawDebugText();
    }

    if (!gSnapshot)
    {
        set_current_modelview(saved_view);
        gGL.popMatrix();
    }
}

void swap()
{
    LLPerfStats::RecordSceneTime T ( LLPerfStats::StatType_t::RENDER_SWAP ); // render time capture - Swap buffer time - can signify excessive data transfer to/from GPU
    LL_PROFILE_ZONE_NAMED_CATEGORY_DISPLAY("Swap");
    LL_PROFILE_GPU_ZONE("swap");
    if (gDisplaySwapBuffers)
    {
        gViewerWindow->getWindow()->swapBuffers();
        // <FS:Trish> FSRenderMaxFramesQueued: without the render thread the swap above ran here, on this thread
        // (with it, the render thread applies the limit after its own swap: fsrenderthread.cpp)
        if (!FSGLStream::isRecording())
        {
            static LLCachedControl<U32> max_queued(gSavedSettings, "FSRenderMaxFramesQueued", 2);
            FSGLStream::limitQueuedFrames(max_queued);
        }
        // </FS:Trish>
    }
    gDisplaySwapBuffers = true;
}

void renderCoordinateAxes()
{
    gGL.getTexUnit(0)->unbind(LLTexUnit::TT_TEXTURE);
    gGL.begin(LLRender::LINES);
        gGL.color3f(1.0f, 0.0f, 0.0f);   // i direction = X-Axis = red
        gGL.vertex3f(0.0f, 0.0f, 0.0f);
        gGL.vertex3f(2.0f, 0.0f, 0.0f);
        gGL.vertex3f(3.0f, 0.0f, 0.0f);
        gGL.vertex3f(5.0f, 0.0f, 0.0f);
        gGL.vertex3f(6.0f, 0.0f, 0.0f);
        gGL.vertex3f(8.0f, 0.0f, 0.0f);
        // Make an X
        gGL.vertex3f(11.0f, 1.0f, 1.0f);
        gGL.vertex3f(11.0f, -1.0f, -1.0f);
        gGL.vertex3f(11.0f, 1.0f, -1.0f);
        gGL.vertex3f(11.0f, -1.0f, 1.0f);

        gGL.color3f(0.0f, 1.0f, 0.0f);   // j direction = Y-Axis = green
        gGL.vertex3f(0.0f, 0.0f, 0.0f);
        gGL.vertex3f(0.0f, 2.0f, 0.0f);
        gGL.vertex3f(0.0f, 3.0f, 0.0f);
        gGL.vertex3f(0.0f, 5.0f, 0.0f);
        gGL.vertex3f(0.0f, 6.0f, 0.0f);
        gGL.vertex3f(0.0f, 8.0f, 0.0f);
        // Make a Y
        gGL.vertex3f(1.0f, 11.0f, 1.0f);
        gGL.vertex3f(0.0f, 11.0f, 0.0f);
        gGL.vertex3f(-1.0f, 11.0f, 1.0f);
        gGL.vertex3f(0.0f, 11.0f, 0.0f);
        gGL.vertex3f(0.0f, 11.0f, 0.0f);
        gGL.vertex3f(0.0f, 11.0f, -1.0f);

        gGL.color3f(0.0f, 0.0f, 1.0f);   // Z-Axis = blue
        gGL.vertex3f(0.0f, 0.0f, 0.0f);
        gGL.vertex3f(0.0f, 0.0f, 2.0f);
        gGL.vertex3f(0.0f, 0.0f, 3.0f);
        gGL.vertex3f(0.0f, 0.0f, 5.0f);
        gGL.vertex3f(0.0f, 0.0f, 6.0f);
        gGL.vertex3f(0.0f, 0.0f, 8.0f);
        // Make a Z
        gGL.vertex3f(-1.0f, 1.0f, 11.0f);
        gGL.vertex3f(1.0f, 1.0f, 11.0f);
        gGL.vertex3f(1.0f, 1.0f, 11.0f);
        gGL.vertex3f(-1.0f, -1.0f, 11.0f);
        gGL.vertex3f(-1.0f, -1.0f, 11.0f);
        gGL.vertex3f(1.0f, -1.0f, 11.0f);
    gGL.end();
}


void draw_axes()
{
    LLGLSUIDefault gls_ui;
    gGL.getTexUnit(0)->unbind(LLTexUnit::TT_TEXTURE);
    // A vertical white line at origin
    LLVector3 v = gAgent.getPositionAgent();
    gGL.begin(LLRender::LINES);
        gGL.color3f(1.0f, 1.0f, 1.0f);
        gGL.vertex3f(0.0f, 0.0f, 0.0f);
        gGL.vertex3f(0.0f, 0.0f, 40.0f);
    gGL.end();
    // Some coordinate axes
    gGL.pushMatrix();
        gGL.translatef( v.mV[VX], v.mV[VY], v.mV[VZ] );
        renderCoordinateAxes();
    gGL.popMatrix();
}

// <FS:PP> Render chat range spheres in 3D world
static void renderChatRangeSphere(const LLVector3& center, F32 radius, const LLColor4& color)
{
    gGL.matrixMode(LLRender::MM_MODELVIEW);
    gGL.pushMatrix();
    {
        gGL.translatef(center.mV[VX], center.mV[VY], center.mV[VZ]);
        gDebugProgram.bind();
        LLGLEnable blend(GL_BLEND);
        LLGLDepthTest depth(GL_TRUE, GL_TRUE);
        gGL.color4fv(color.mV);
        gGL.diffuseColor4fv(color.mV);
        gGL.pushMatrix();
        {
            gGL.scalef(radius, radius, radius);
            glCullFace(GL_FRONT);
            gSphere.render();
            glCullFace(GL_BACK);
            gSphere.render();
        }
        gGL.popMatrix();
        gUIProgram.bind();
    }
    gGL.popMatrix();
}

static void drawChatRangeSpheres()
{
    if (!isAgentAvatarValid())
    {
        return;
    }

    LFSimFeatureHandler& simfeatures = LFSimFeatureHandler::instance();
    F32 whisper_range = (F32)simfeatures.whisperRange();
    F32 say_range = (F32)simfeatures.sayRange();
    F32 shout_range = (F32)simfeatures.shoutRange();

    LLVector3 avatar_pos = gAgent.getPositionAgent();
    static LLUIColor whisper_color = LLUIColorTable::instance().getColor("MapWhisperRingColor", LLColor4::blue);
    static LLUIColor say_color = LLUIColorTable::instance().getColor("MapChatRingColor", LLColor4::yellow);
    static LLUIColor shout_color = LLUIColorTable::instance().getColor("MapShoutRingColor", LLColor4::red);
    renderChatRangeSphere(avatar_pos, whisper_range, whisper_color);
    renderChatRangeSphere(avatar_pos, say_range, say_color);
    renderChatRangeSphere(avatar_pos, shout_range, shout_color);
}
// </FS:PP>

void render_ui_3d()
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_UI;
    LLGLSPipeline gls_pipeline;

    //////////////////////////////////////
    //
    // Render 3D UI elements
    // NOTE: zbuffer is cleared before we get here by LLDrawPoolHUD,
    //       so 3d elements requiring Z buffer are moved to LLDrawPoolHUD
    //

    /////////////////////////////////////////////////////////////
    //
    // Render 2.5D elements (2D elements in the world)
    // Stuff without z writes
    //

    // Debugging stuff goes before the UI.

    stop_glerror();

    gUIProgram.bind();
    gGL.color4f(1.f, 1.f, 1.f, 1.f);

    // Coordinate axes
    static LLCachedControl<bool> show_axes(gSavedSettings, "ShowAxes");
    if (show_axes())
    {
        draw_axes();
    }

    // <FS:PP> Render chat range spheres in 3D world
    static LLCachedControl<bool> show_spheres(gSavedSettings, "FSShowChatRangeSpheres", false);
    if (show_spheres())
    {
        drawChatRangeSpheres();
    }
    // </FS:PP>

    gViewerWindow->renderSelections(false, false, true); // Non HUD call in render_hud_elements

    if (gPipeline.hasRenderDebugFeatureMask(LLPipeline::RENDER_DEBUG_FEATURE_UI))
    {
        // Render debugging beacons.
        // <FS:Trish> FSRenderTAA: tested against the conservative depth, not the jittered one
        //gObjectList.renderObjectBeacons();
        {
            FSTAA::PresentedDepthScope fs_taa_depth(false, FSTAA::beaconsPending()); // built only when there are beacons
            gObjectList.renderObjectBeacons();
        }
        FSTAA::beaconsDrawn();
        // </FS:Trish>
        gObjectList.resetObjectBeacons();
        gSky.addSunMoonBeacons();
    }
    else
    {
        // Make sure particle effects disappear
        LLHUDObject::renderAllForTimer();
    }

    stop_glerror();
}

// <FS:Trish> FSRenderUICap: the 2D UI is drawn into a buffer of its own, only as often as it
// needs, and the buffer is composited over the frame every frame. Redrawn every frame while the
// UI is being used (mouse moved, clicked or scrolled over it, keys typed into it, in the last
// quarter second, or a UI element holding the mouse), at most FSRenderUICap times a second while something marks it dirty, and
// otherwise FSRenderUIIdleRate times a second: most changes (text, counters, chat) mark nothing,
// so that rate is how late they can show. 0 for the cap draws the UI every frame as before.
extern U32 gFSUIDirtyMarks; // llview.cpp: dirtyRect() calls so far
namespace
{
    LLRenderTarget* sFSUIBuffer = nullptr;      // never destroyed at exit: released with the GL buffers
    F64 sFSUILastDraw = -1.0;                   // < 0: the buffer doesn't hold the current UI
    F64 sFSUILastComposite = -1.0;

    // FSRenderUICapStats: what the capped path did, logged every 10 seconds
    struct FSUICapStats
    {
        U32 mComposites = 0;        // frames the buffer was composited
        U32 mRedrawAlloc = 0;       // redrawn after the buffer was (re)allocated
        U32 mRedrawStale = 0;       // redrawn because the UI was drawn some other way since
        U32 mRedrawDirty = 0;       // redrawn for dirty marks (at most FSRenderUICap a second)
        U32 mRedrawIdle = 0;        // redrawn by the FSRenderUIIdleRate timer
        U32 mMarkedWhileDrawn = 0;  // redraws during which views marked themselves dirty
        U32 mDirectInUse = 0;       // drawn straight to the frame: UI in use or animating
        U32 mDirectNoSize = 0;      // drawn straight to the frame: the window has no size
        U32 mDirectFailed = 0;      // drawn straight to the frame: the buffer could not be made
        U32 mBypassed = 0;          // drawn the stock way: mouselook, progress screen, ...
        U32 mAllocs = 0;            // buffer (re)allocations
    };
    FSUICapStats sFSUIStats;
    F64 sFSUIStatsStart = -1.0;

    void fs_ui_log_stats()
    {
        static LLCachedControl<bool> log_stats(gSavedSettings, "FSRenderUICapStats", false);
        if (!log_stats)
        {
            sFSUIStatsStart = -1.0;
            return;
        }
        const F64 now = LLFrameTimer::getElapsedSeconds();
        if (sFSUIStatsStart < 0.0)
        {
            sFSUIStats = FSUICapStats();
            sFSUIStatsStart = now;
            return;
        }
        if (now - sFSUIStatsStart < 10.0)
        {
            return;
        }
        const FSUICapStats& s = sFSUIStats;
        LL_INFOS("FSUICap") << "UI frame cap, last " << llformat("%.1f", now - sFSUIStatsStart) << " s: "
                            << s.mComposites << " frames composited the UI buffer, redrawn "
                            << (s.mRedrawAlloc + s.mRedrawStale + s.mRedrawDirty + s.mRedrawIdle) << " times ("
                            << s.mRedrawAlloc << " after (re)allocation, " << s.mRedrawStale << " stale, "
                            << s.mRedrawDirty << " marked dirty, " << s.mRedrawIdle << " idle timer; "
                            << s.mMarkedWhileDrawn << " changed views while drawn); drawn directly "
                            << s.mDirectInUse << " frames in use, " << s.mDirectNoSize << " with no window size, "
                            << s.mDirectFailed << " with no buffer; cap bypassed " << s.mBypassed
                            << " frames; " << s.mAllocs << " buffer allocations" << LL_ENDL;
        sFSUIStats = FSUICapStats();
        sFSUIStatsStart = now;
    }

    // The UI drawn without the buffer. LLView::drawChildren skips views outside
    // LLView::sDirtyRect, and while sIsRectDirty is clear the first dirtyRect() replaces the
    // rectangle with the one view that changed instead of growing it: a view changing during the
    // draw (shown, hidden, resized or deleted) then left out every view drawn after it. Keep it
    // set, so a change during the draw only grows the rectangle, as it does with the cap off,
    // where it is never cleared. The buffer misses whatever this draw shows.
    void fs_ui_draw_direct()
    {
        if (LLView* root = LLUI::getInstance()->getRootView())
        {
            LLView::sDirtyRect = root->getLocalRect();
        }
        LLView::sIsRectDirty = true;
        sFSUILastDraw = -1.0;
        gViewerWindow->draw();
    }

    bool fs_ui_cap_active()
    {
        static LLCachedControl<U32> cap(gSavedSettings, "FSRenderUICap", 0);
        if (cap == 0 || LLPipeline::RenderUIBuffer || !gViewerWindow)
        {
            return false;
        }
        // Not in mouselook: the crosshair, IFF markers and range text there move with the
        // camera every frame. Not while a progress screen is up (teleport, the fade into the world
        // after login, logout, GL restore): its bar, text and fades change every frame and mark
        // nothing dirty.
        const LLProgressView* progress = gViewerWindow->getProgressView();
        if (gSnapshot || gCubeSnapshot || gAgentCamera.cameraMouselook() || gTeleportDisplay || gRestoreGL ||
            LLAppViewer::instance()->logoutRequestSent() || (progress && progress->getVisible()))
        {
            // Drawn the stock way below: the buffer goes stale, and that draw needs the same
            // protection from views changing while drawn (see fs_ui_draw_direct)
            if (!gSnapshot && !gCubeSnapshot)
            {
                ++sFSUIStats.mBypassed;
                fs_ui_log_stats();
            }
            sFSUILastDraw = -1.0;
            LLView::sIsRectDirty = true;
            return false;
        }
        fs_ui_log_stats();
        return true;
    }

    // Something in the UI changes every frame without any input aimed at it
    bool fs_ui_animating(LLMouseHandler* captor)
    {
        // A tool holding the mouse (drag-select rectangle and other tool overlays); orbiting the
        // camera draws nothing in 2D and stays capped
        if (captor && !dynamic_cast<LLView*>(captor) && LLToolMgr::getInstance()->getCurrentTool() != LLToolCamera::getInstance())
        {
            return true;
        }
        // The game controller hold ring at the cursor fills every frame
        if (FSGameControlHold::isHolding())
        {
            return true;
        }
        // Media playing in a visible UI control (web or video floaters, profiles)
        if (!LLViewerMedia::instanceExists())
        {
            return false;
        }
        for (LLViewerMediaImpl* impl : LLViewerMedia::getInstance()->getPriorityList())
        {
            if (impl && impl->getUsedInUI() && impl->getVisible() && impl->hasMedia() && impl->isMediaPlaying())
            {
                return true;
            }
        }
        return false;
    }

    // The UI is redrawn every frame anyway: input aimed at it just now, a UI element holding the
    // mouse (a floater, scroll bar or colour picker being dragged), or something animating in it.
    // Flying, walking and orbiting the camera don't count.
    bool fs_ui_in_use()
    {
        constexpr F64 INPUT_HOLD = 0.25;    // seconds of every frame redraws after an input event

        const F64 now = LLFrameTimer::getElapsedSeconds();
        LLMouseHandler* captor = gFocusMgr.getMouseCapture();
        const bool interacting = now - gViewerWindow->getFSLastUIInput() < INPUT_HOLD ||
                                 (captor && dynamic_cast<LLView*>(captor) != nullptr);
        return interacting || fs_ui_animating(captor);
    }

    enum class FSUIRedraw { NONE, ALLOC, STALE, DIRTY, IDLE };

    FSUIRedraw fs_ui_redraw_due(bool resized)
    {
        static LLCachedControl<U32> cap(gSavedSettings, "FSRenderUICap", 0);
        static LLCachedControl<F32> idle_rate(gSavedSettings, "FSRenderUIIdleRate", 10.f);

        // No frame composited the buffer for this long (the UI hidden, or frames that didn't
        // draw it): whatever changed meanwhile isn't in it
        constexpr F64 MAX_COMPOSITE_GAP = 0.5;

        const F64 now = LLFrameTimer::getElapsedSeconds();
        const F64 since = now - sFSUILastDraw;
        if (resized)
        {
            return FSUIRedraw::ALLOC;
        }
        if (sFSUILastDraw < 0.0 || sFSUILastComposite < 0.0 || now - sFSUILastComposite > MAX_COMPOSITE_GAP)
        {
            return FSUIRedraw::STALE;
        }
        if (LLView::sIsRectDirty && since >= 1.0 / (F64)llmax((U32)cap, 1u))
        {
            return FSUIRedraw::DIRTY;
        }
        return since >= 1.0 / (F64)llclamp((F32)idle_rate, 0.5f, 120.f) ? FSUIRedraw::IDLE : FSUIRedraw::NONE;
    }

    void fs_render_ui_cached()
    {
        LL_PROFILE_ZONE_SCOPED_CATEGORY_UI;
        // Redrawn every frame anyway: the buffer saves nothing then, so draw straight to the frame
        // as with the cap off (going through the buffer made the whole UI blink while the colour
        // picker was dragged). The buffer is stale afterwards: redraw it once the UI is idle.
        if (fs_ui_in_use())
        {
            ++sFSUIStats.mDirectInUse;
            fs_ui_draw_direct();
            return;
        }
        const U32 width = (U32)gViewerWindow->getWindowWidthRaw();
        const U32 height = (U32)gViewerWindow->getWindowHeightRaw();
        // A minimised window can be 0x0: allocate(0, 0) then "succeeds" with no framebuffer, and
        // binding that drew into the default one and logged an invalid attachment every frame
        if (!width || !height)
        {
            ++sFSUIStats.mDirectNoSize;
            fs_ui_draw_direct();
            return;
        }
        if (!sFSUIBuffer)
        {
            sFSUIBuffer = new LLRenderTarget();
        }
        bool resized = false;
        if (!sFSUIBuffer->isComplete() || sFSUIBuffer->getWidth() != width || sFSUIBuffer->getHeight() != height)
        {
            ++sFSUIStats.mAllocs;
            sFSUIBuffer->release();
            sFSUILastDraw = -1.0;   // nothing drawn into the new buffer yet
            if (!sFSUIBuffer->allocate(width, height, GL_RGBA, false) || !sFSUIBuffer->isComplete())
            {
                sFSUIBuffer->release();
                ++sFSUIStats.mDirectFailed;
                fs_ui_draw_direct(); // no buffer: draw it directly
                return;
            }
            resized = true;
        }

        const FSUIRedraw redraw = fs_ui_redraw_due(resized);
        if (redraw != FSUIRedraw::NONE)
        {
            LL_PROFILE_ZONE_NAMED_CATEGORY_UI("fs ui redraw");
            switch (redraw)
            {
                case FSUIRedraw::ALLOC: ++sFSUIStats.mRedrawAlloc; break;
                case FSUIRedraw::STALE: ++sFSUIStats.mRedrawStale; break;
                case FSUIRedraw::DIRTY: ++sFSUIStats.mRedrawDirty; break;
                default:                ++sFSUIStats.mRedrawIdle; break;
            }
            // Every draw here is of the whole UI, so the whole screen is dirty. sIsRectDirty stays
            // set during the draw: cleared, the first view to change while drawn (shown, hidden,
            // resized or deleted) replaced LLView::sDirtyRect with its own rectangle, and
            // LLView::drawChildren left out every later view outside it. The buffer then held a
            // UI with parts missing until the next redraw: the random flicker. Marks made during
            // the draw are counted instead, and leave it set for the next redraw.
            if (LLView* root = LLUI::getInstance()->getRootView())
            {
                LLView::sDirtyRect = root->getLocalRect();
            }
            LLView::sIsRectDirty = true;
            const U32 marks = gFSUIDirtyMarks;

            sFSUIBuffer->bindTarget();
            gGL.setColorMask(true, true);
            glClearColor(0.f, 0.f, 0.f, 0.f);
            {
                // The clear must reach the whole buffer: a scissor left on would keep old UI
                LLGLDisable scissor(GL_SCISSOR_TEST);
                sFSUIBuffer->clear(GL_COLOR_BUFFER_BIT);
            }
            gGL.fsSetPremultipliedAlpha(true);
            gViewerWindow->draw();
            gGL.flush();
            gGL.fsSetPremultipliedAlpha(false);
            sFSUIBuffer->flush();
            gGL.setColorMask(true, false);

            sFSUILastDraw = LLFrameTimer::getElapsedSeconds();
            LLView::sIsRectDirty = gFSUIDirtyMarks != marks;
            if (LLView::sIsRectDirty)
            {
                ++sFSUIStats.mMarkedWhileDrawn;
            }
        }

        // Over the frame: the buffer holds premultiplied colour
        LL_PROFILE_ZONE_NAMED_CATEGORY_UI("fs ui composite");
        ++sFSUIStats.mComposites;
        sFSUILastComposite = LLFrameTimer::getElapsedSeconds();
        // Over the whole window, as the UI itself is drawn: the buffer's flush restores
        // gGLViewport, which a view changing it while drawn would leave behind on the frames
        // that redraw, and only on those
        gViewerWindow->setup2DViewport();
        gUIProgram.bind();
        LLGLDisable cull(GL_CULL_FACE);
        LLGLDepthTest depth(GL_FALSE, GL_FALSE);
        LLGLEnable blend(GL_BLEND);
        gGL.blendFunc(LLRender::BF_ONE, LLRender::BF_ONE_MINUS_SOURCE_ALPHA);
        gGL.matrixMode(LLRender::MM_PROJECTION);
        gGL.pushMatrix();
        gGL.loadIdentity();
        gGL.matrixMode(LLRender::MM_MODELVIEW);
        gGL.pushMatrix();
        gGL.loadIdentity();
        gGL.getTexUnit(0)->bind(sFSUIBuffer);
        gGL.color4f(1.f, 1.f, 1.f, 1.f);
        gGL.begin(LLRender::TRIANGLE_STRIP);
        gGL.texCoord2f(0.f, 0.f); gGL.vertex2f(-1.f, -1.f);
        gGL.texCoord2f(1.f, 0.f); gGL.vertex2f(1.f, -1.f);
        gGL.texCoord2f(0.f, 1.f); gGL.vertex2f(-1.f, 1.f);
        gGL.texCoord2f(1.f, 1.f); gGL.vertex2f(1.f, 1.f);
        gGL.end();
        gGL.flush();
        gGL.getTexUnit(0)->unbind(LLTexUnit::TT_TEXTURE);
        gGL.popMatrix();
        gGL.matrixMode(LLRender::MM_PROJECTION);
        gGL.popMatrix();
        gGL.matrixMode(LLRender::MM_MODELVIEW);
        gGL.setSceneBlendType(LLRender::BT_ALPHA);
        gUIProgram.unbind();
    }
}

void fs_release_ui_buffer()
{
    if (sFSUIBuffer)
    {
        sFSUIBuffer->release();
    }
    sFSUILastDraw = -1.0;
}
// </FS:Trish>

void render_ui_2d()
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_UI;
    LLGLSUIDefault gls_ui;

    /////////////////////////////////////////////////////////////
    //
    // Render 2D UI elements that overlay the world (no z compare)

    //  Disable wireframe mode below here, as this is HUD/menus
    glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);

    //  Menu overlays, HUD, etc
    gViewerWindow->setup2DRender();

    // <FS:Ansariel> Factor out instance() call
    //F32 zoom_factor = LLViewerCamera::getInstance()->getZoomFactor();
    //S16 sub_region = LLViewerCamera::getInstance()->getZoomSubRegion();
    LLViewerCamera& camera = LLViewerCamera::instance();
    F32 zoom_factor = camera.getZoomFactor();
    S16 sub_region = camera.getZoomSubRegion();
    LLVector2& ui_scale_factor = LLUI::getScaleFactor();

    if (zoom_factor > 1.f)
    {
        //decompose subregion number to x and y values
        int pos_y = sub_region / llceil(zoom_factor);
        int pos_x = sub_region - (pos_y*llceil(zoom_factor));
        // offset for this tile
        LLFontGL::sCurOrigin.mX -= ll_round((F32)gViewerWindow->getWindowWidthScaled() * (F32)pos_x / zoom_factor);
        LLFontGL::sCurOrigin.mY -= ll_round((F32)gViewerWindow->getWindowHeightScaled() * (F32)pos_y / zoom_factor);
    }

    stop_glerror();

    // render outline for HUD
    if (isAgentAvatarValid() && gAgentCamera.mHUDCurZoom < 0.98f)
    {
        gUIProgram.bind();
        gGL.pushMatrix();
        S32 half_width = (gViewerWindow->getWorldViewWidthScaled() / 2);
        S32 half_height = (gViewerWindow->getWorldViewHeightScaled() / 2);
        gGL.scalef(LLUI::getScaleFactor().mV[VX], LLUI::getScaleFactor().mV[VY], 1.f);
        gGL.translatef((F32)half_width, (F32)half_height, 0.f);
        F32 zoom = gAgentCamera.mHUDCurZoom;
        gGL.scalef(zoom,zoom,1.f);
        gGL.color4fv(LLColor4::white.mV);
        gl_rect_2d(-half_width, half_height, half_width, -half_height, false);
        gGL.popMatrix();
        gUIProgram.unbind();
        stop_glerror();
    }


    // <FS:Trish> FSRenderUICap
    if (fs_ui_cap_active())
    {
        fs_render_ui_cached();
    }
    else
    // </FS:Trish>
    if (LLPipeline::RenderUIBuffer)
    {
        if (LLView::sIsRectDirty)
        {
            LLView::sIsRectDirty = false;
            LLRect t_rect;

            gPipeline.mUIScreen.bindTarget();
            gGL.setColorMask(true, true);
            {
                constexpr S32 pad = 8;

                LLView::sDirtyRect.mLeft -= pad;
                LLView::sDirtyRect.mRight += pad;
                LLView::sDirtyRect.mBottom -= pad;
                LLView::sDirtyRect.mTop += pad;

                LLGLEnable scissor(GL_SCISSOR_TEST);
                static LLRect last_rect = LLView::sDirtyRect;

                //union with last rect to avoid mouse poop
                last_rect.unionWith(LLView::sDirtyRect);

                t_rect = LLView::sDirtyRect;
                LLView::sDirtyRect = last_rect;
                last_rect = t_rect;

                // <FS:Ansariel> Factor out instance() call
                //last_rect.mLeft = LLRect::tCoordType(last_rect.mLeft / LLUI::getScaleFactor().mV[0]);
                //last_rect.mRight = LLRect::tCoordType(last_rect.mRight / LLUI::getScaleFactor().mV[0]);
                //last_rect.mTop = LLRect::tCoordType(last_rect.mTop / LLUI::getScaleFactor().mV[1]);
                //last_rect.mBottom = LLRect::tCoordType(last_rect.mBottom / LLUI::getScaleFactor().mV[1]);
                last_rect.mLeft = LLRect::tCoordType(last_rect.mLeft / ui_scale_factor.mV[0]);
                last_rect.mRight = LLRect::tCoordType(last_rect.mRight / ui_scale_factor.mV[0]);
                last_rect.mTop = LLRect::tCoordType(last_rect.mTop / ui_scale_factor.mV[1]);
                last_rect.mBottom = LLRect::tCoordType(last_rect.mBottom / ui_scale_factor.mV[1]);

                LLRect clip_rect(last_rect);

                glClear(GL_COLOR_BUFFER_BIT);

                gViewerWindow->draw();
            }

            gPipeline.mUIScreen.flush();
            gGL.setColorMask(true, false);

            LLView::sDirtyRect = t_rect;
        }

        LLGLDisable cull(GL_CULL_FACE);
        LLGLDisable blend(GL_BLEND);
        S32 width = gViewerWindow->getWindowWidthScaled();
        S32 height = gViewerWindow->getWindowHeightScaled();
        gGL.getTexUnit(0)->bind(&gPipeline.mUIScreen);
        gUIProgram.bind();
        gGL.begin(LLRender::TRIANGLE_STRIP);
        gGL.color4f(1.f,1.f,1.f,1.f);
        gGL.texCoord2f(0.f, 0.f);         gGL.vertex2i(0, 0);
        gGL.texCoord2f(1.f, 0.f);         gGL.vertex2i(width, 0);
        gGL.texCoord2f(0.f, 1.f);         gGL.vertex2i(0, height);
        gGL.texCoord2f(1.f, 1.f);         gGL.vertex2i(width, height);
        gGL.end();
        gUIProgram.unbind();
    }
    else
    {
        gViewerWindow->draw();
    }

    // reset current origin for font rendering, in case of tiling render
    LLFontGL::sCurOrigin.set(0, 0);
}

void render_disconnected_background()
{
    gUIProgram.bind();

    gGL.color4f(1.f, 1.f, 1.f, 1.f);
    if (!gDisconnectedImagep && gDisconnected)
    {
        LL_INFOS() << "Loading last bitmap..." << LL_ENDL;

        std::string temp_str;
        temp_str = gDirUtilp->getLindenUserDir() + gDirUtilp->getDirDelimiter() + LLStartUp::getScreenLastFilename();

        LLPointer<LLImagePNG> image_png = new LLImagePNG;
        if( !image_png->load(temp_str) )
        {
            //LL_INFOS() << "Bitmap load failed" << LL_ENDL;
            return;
        }

        LLPointer<LLImageRaw> raw = new LLImageRaw;
        if (!image_png->decode(raw, 0.0f))
        {
            LL_INFOS() << "Bitmap decode failed" << LL_ENDL;
            gDisconnectedImagep = NULL;
            return;
        }

        U8 *rawp = raw->getData();
        S32 npixels = (S32)image_png->getWidth()*(S32)image_png->getHeight();
        for (S32 i = 0; i < npixels; i++)
        {
            S32 sum = 0;
            sum = *rawp + *(rawp+1) + *(rawp+2);
            sum /= 3;
            *rawp = ((S32)sum*6 + *rawp)/7;
            rawp++;
            *rawp = ((S32)sum*6 + *rawp)/7;
            rawp++;
            *rawp = ((S32)sum*6 + *rawp)/7;
            rawp++;
        }


        raw->expandToPowerOfTwo();
        gDisconnectedImagep = LLViewerTextureManager::getLocalTexture(raw.get(), false);
        gStartTexture = gDisconnectedImagep;
        gGL.getTexUnit(0)->unbind(LLTexUnit::TT_TEXTURE);
    }

    // Make sure the progress view always fills the entire window.
    S32 width = gViewerWindow->getWindowWidthScaled();
    S32 height = gViewerWindow->getWindowHeightScaled();

    if (gDisconnectedImagep)
    {
        LLGLSUIDefault gls_ui;
        gViewerWindow->setup2DRender();
        gGL.pushMatrix();
        {
            // scale ui to reflect UIScaleFactor
            // this can't be done in setup2DRender because it requires a
            // pushMatrix/popMatrix pair
            const LLVector2& display_scale = gViewerWindow->getDisplayScale();
            gGL.scalef(display_scale.mV[VX], display_scale.mV[VY], 1.f);

            gGL.getTexUnit(0)->bind(gDisconnectedImagep);
            gGL.color4f(1.f, 1.f, 1.f, 1.f);
            gl_rect_2d_simple_tex(width, height);
            gGL.getTexUnit(0)->unbind(LLTexUnit::TT_TEXTURE);
        }
        gGL.popMatrix();
    }
    gGL.flush();

    gUIProgram.unbind();
}

void display_cleanup()
{
    gDisconnectedImagep = nullptr;
}
