/**
 * @file fsviewertexture.cpp
 * @brief Firestorm additions to llviewertexture.cpp: the video memory controller (live VRAM target,
 * paging, settle floor, bias steps, upload inflow), downscale tests, scene and explicit texture demand,
 * disk thread fast cache reads, texture thread upload pacing and deferred commits, fetch retries and
 * back-off, nametag full resolution, asynchronous readbacks and the LOD texture's shrink and deadband.
 * Split from llviewertexture.cpp (2026-12-11), code moved unchanged. The members are declared in
 * fsviewertexturemembers.h, fsfetchedtexturemembers.h and llviewertexture.h.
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

#include "fsrender/textures/fsviewertexture.h"

#include "llviewertexture.h"

#include "fsassetblacklist.h"
#include "fsdiskthread.h"
#include "fsrender/budget/fslighterwhilemoving.h"
#include "fsrender/budget/fsvrampaging.h"
#include "fsrender/gpudriven/fsgddarena.h"
#include "fsrender/textures/fstexturerelease.h"
#include "llagent.h"
#include "llagentcamera.h"
#include "llapp.h"
#include "llappviewer.h"
#include "llcallbacklist.h"
#include "llface.h"
#include "llfocusmgr.h"
#include "llgl.h"
#include "llhttpconstants.h"
#include "llimagegl.h"
#include "llimageworker.h"
#include "llrender.h"
#include "lltexturecache.h"
#include "lltexturefetch.h"
#include "lltimer.h"
#include "llvertexbuffer.h"
#include "llviewercontrol.h"
#include "llviewerobject.h"
#include "llviewertexturelist.h"
#include "llviewerwindow.h"
#include "llvovolume.h"
#include "llwindow.h"
#include "pipeline.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <deque>
#include <functional>
#include <memory>
#include <thread>
#include <vector>

// See the declaration
namespace
{
    constexpr F32 FS_DOWNSCALE_MIN_BIAS = 1.15f;     // below: VRAM is at most in the soft zone
    constexpr F32 FS_DOWNSCALE_RECENT_BIAS = 2.f;    // from here, recently drawn textures go too
}

//static
bool LLViewerTexture::fsUnderDownscalePressure()
{
    // The bias can be held up for a while after memory ran out; shrinking textures then only
    // makes them load again, so it also takes memory being tight now
    return sFSVRAMTight && sDesiredDiscardBias > FS_DOWNSCALE_MIN_BIAS;
}

//static
bool LLViewerTexture::fsMayDownscale(const LLImageGL* gl)
{
    if (!fsUnderDownscalePressure())
    {
        return false;
    }
    return sDesiredDiscardBias >= FS_DOWNSCALE_RECENT_BIAS || !gl || !gl->getBoundRecently();
}

//static
bool LLViewerTexture::fsShouldDownscale(S32 current_discard, S32 desired_discard, const LLImageGL* gl)
{
    if (current_discard < 0 || current_discard >= desired_discard)
    {
        return false;
    }
    // A whole level or more too fine: at once, whatever the pressure (one level of hysteresis, as the
    // Alchemy viewer has, on top of the drop deadband in processTextureStats). At the cap and over
    // target 9.2 GB of unboosted textures sat at full size because nothing shrank below bias 1.15.
    if (current_discard < desired_discard - 1)
    {
        return sDesiredDiscardBias >= FS_DOWNSCALE_RECENT_BIAS || !gl || !gl->getBoundRecently();
    }
    // One level too fine: only while memory is tight
    return fsMayDownscale(gl);
}
S32 LLViewerTexture::sSnapshotDiscardBoost = 0;
F32 LLViewerTexture::sVRAMUsedMegabytes = 0.f;
F32 LLViewerTexture::sVRAMTargetMegabytes = 0.f;
bool LLViewerTexture::sSystemMemoryLow = false;
bool LLViewerTexture::sFSVRAMTight = false;
bool LLViewerTexture::sFSBiasAtCap = false;
bool LLViewerTexture::sFSHoldSharpening = false;
S32 LLViewerTexture::sVRAMLiveFreeMegabytes = -1;
S32 LLViewerTexture::sVRAMSource = LLViewerTexture::VRAM_SOURCE_ESTIMATE; // FSTextureUseDXGIVRAM
S32 LLViewerTexture::sVRAMLiveUsedMegabytes = -1;
S32 LLViewerTexture::sVRAMLiveBudgetMegabytes = -1;
F32 LLViewerTexture::sFSTexturePressure = 0.f; // FSObjectRetentionFollowsTextureBudget
F32 LLViewerTexture::sFSInflowScale = 1.f;          // texture console
F32 LLViewerTexture::sFSBiasHoldSecondsLeft = 0.f;

//static
const char* LLViewerTexture::vramSourceName()
{
    switch (sVRAMSource)
    {
    case VRAM_SOURCE_DXGI:   return "DXGI";
    case VRAM_SOURCE_DRIVER: return "driver";
    default:                 return "estimate";
    }
}

// FSPerfTextureUploadFullRoomMB: how fast decoded textures may reach the GPU, set by
// LLViewerTexture::updateClass from the room left above the reserve and read by the texture thread
// (fs_pace_thread_upload) and the decode pool (LLImageDecodeThread::setMaxRunning)
namespace FSTextureInflow
{
    std::atomic<F32> sScale{ 1.f }; // 1 with plenty of room, down to 1/8 close to the reserve, 0 while paging
}

// FSTextureVRAMPagingFloorMB, with FSTextureUseLiveVRAM
bool fs_paging = false;             // free video memory is down at the driver's floor
namespace
{
    F32 fs_live_reserve = -1.f;         // video memory kept free in MB, -1 while the live figure isn't used
    bool fs_paging_started = false;     // paging began on this read: off screen textures are let go at once
    F32 fs_paging_cap = -1.f;           // texture target in MB while paging
    F64 fs_paging_since = 0.0;
    F64 fs_paging_cap_time = 0.0;       // when the cap was last set
    F64 fs_paging_clear_since = -1.0;   // since when free memory has been clearly above the floor
    F32 fs_paging_tracked_start = 0.f;
    F64 fs_view_switch_time = -1.0e9;   // last camera mode change or teleport, for the log
    S32 live_vram_free = -1;

    void fs_end_paging()
    {
        if (fs_paging)
        {
            const F32 tracked = (F32)((LLImageGL::getTextureBytesAllocated() + LLVertexBuffer::getBytesAllocated()) / 1024.0 / 1024.0);
            LL_INFOS("FSTextureBias") << llformat("Video memory paging over after %.1f s: textures and buffers %.0f MB (%.0f MB when it began), bias %.2f",
                                                  LLTimer::getTotalSeconds() - fs_paging_since, tracked, fs_paging_tracked_start,
                                                  LLViewerTexture::sDesiredDiscardBias) << LL_ENDL;
        }
        fs_paging = false;
        fs_paging_started = false;
        fs_paging_cap = -1.f;
        fs_paging_clear_since = -1.0;
        FSTextureRelease::setUrgent(false);
    }

    // Called on every read of the free figure
    void fs_update_paging(S32 free_mb, F32 tracked, F32 reserve, F32 total, F64 now)
    {
        static LLCachedControl<U32> floor_setting(gSavedSettings, "FSTextureVRAMPagingFloorMB", 1536);
        if (floor_setting() == 0)
        {
            fs_end_paging();
            return;
        }
        constexpr F32 PAGING_MARGIN = 256.f;    // MB beyond what gets back to the reserve, so it is clearly over
        constexpr F64 PAGING_STEP_WAIT = 3.0;   // seconds at the cap still at the floor before lowering it
        constexpr F32 PAGING_STEP = 0.04f;      // of the card, each further lowering
        constexpr F32 PAGING_EXIT = 512.f;      // MB above the floor...
        constexpr F64 PAGING_EXIT_TIME = 2.0;   // ...for this long ends it
        // Kept a little under the reserve: the controller holds usage right at the reserve, and reaching
        // it is no sign of paging on its own (an 8 GB card's reserve is 1536 MB, the default floor)
        constexpr F32 FLOOR_BELOW_RESERVE = 256.f;
        const F32 floor = llmin((F32)floor_setting(), reserve - FLOOR_BELOW_RESERVE);
        if (floor <= 0.f)
        {
            fs_end_paging();
            return;
        }
        const F32 free = (F32)free_mb;
        if (free <= floor)
        {
            fs_paging_clear_since = -1.0;
            if (!fs_paging)
            {
                fs_paging = true;
                fs_paging_started = true;
                fs_paging_since = now;
                fs_paging_cap_time = now;
                fs_paging_tracked_start = tracked;
                fs_paging_cap = llmax(tracked - (reserve - free) - PAGING_MARGIN, 1.f);
                LL_WARNS("FSTextureBias") << llformat("Video memory paging: %.0f MB free of %.0f MB (floor %.0f, reserve %.0f), textures and buffers %.0f MB, bias %.2f; cutting textures and buffers to %.0f MB",
                                                      free, total, floor, reserve, tracked, LLViewerTexture::sDesiredDiscardBias, fs_paging_cap) << LL_ENDL;
            }
            else if (now - fs_paging_cap_time > PAGING_STEP_WAIT && tracked <= fs_paging_cap + 64.f)
            {
                // That much has gone and memory is still at the floor: something we don't track grew
                fs_paging_cap = llmax(fs_paging_cap - PAGING_STEP * total, 1.f);
                fs_paging_cap_time = now;
                LL_INFOS("FSTextureBias") << llformat("Video memory still paging at %.0f MB free: cutting textures and buffers to %.0f MB, bias %.2f",
                                                      free, fs_paging_cap, LLViewerTexture::sDesiredDiscardBias) << LL_ENDL;
            }
        }
        else if (fs_paging)
        {
            if (free > floor + PAGING_EXIT)
            {
                if (fs_paging_clear_since < 0.0)
                {
                    fs_paging_clear_since = now;
                }
                else if (now - fs_paging_clear_since >= PAGING_EXIT_TIME)
                {
                    fs_end_paging();
                }
            }
            else
            {
                fs_paging_clear_since = -1.0;
            }
        }
        // Textures on no face go after the shortest delay while paging
        FSTextureRelease::setUrgent(fs_paging);
    }

}

// LLViewerTextureManager::init
void fsInitNeutralORMImage()
{
    // LL #5701: PBR linear packed occlusion (R), roughness (G), metallic (B): unoccluded, fully
    // rough, not metallic. Neither shiny nor darkened, close to a Blinn-Phong surface without a specular map.
    {
        LLPointer<LLImageRaw> raw = new LLImageRaw(1,1,3);
        raw->clear(0xFF, 0xFF, 0x00, 0xFF);
        LLViewerTexture::sNeutralORMImagep = LLViewerTextureManager::getLocalTexture(raw.get(), true);
    }
}

// LLViewerTexture::updateClass
//static
void LLViewerTexture::fsUpdateLiveVRAM(F32& used, F32& target, bool max_vram_budget_enabled)
{
    // When the driver reports free video memory, use that instead of the estimate
    // above. The tracked bytes miss render targets, shadow and reflection maps, driver overhead
    // and other programs on the GPU, and how much they miss changes with the scene, window size
    // and settings, so no fixed bias or divisor fits. Here the target is what we hold plus what
    // is actually free, minus a reserve, so going over means the GPU itself is running out.
    // A manually set budget (FSLimitTextureVRAMUsage) still wins.
    //
    // The free figure can only be trusted while the GPU isn't under pressure: once it fills up,
    // the driver moves allocations out to system memory to keep some free, so the figure stays
    // above the reserve while the viewer keeps loading and everything starts paging. So while
    // there is clearly room, also measure how much of the GPU is taken by things we don't track,
    // and under pressure take the last measurement as what is still taken. That part mostly
    // doesn't grow with our textures, so it is kept as an amount rather than a ratio, which
    // would shrink the target by the same factor and leave too little room after a teleport.
    static LLCachedControl<bool> use_live_vram(gSavedSettings, "FSTextureUseLiveVRAM", true);
    // FSAutoSizeResources: 0 (the default) sizes the reserve from the card, see below
    static LLCachedControl<U32> live_vram_reserve(gSavedSettings, "FSTextureVRAMReserveMB", 0);
    static LLCachedControl<bool> fs_auto_size(gSavedSettings, "FSAutoSizeResources", true);
    //
    // The driver hands freed memory back late. Right after the bias drops textures, what we
    // track has already shrunk but the free figure hasn't grown yet, so for a moment it looks as
    // if something else took that memory: the target fell with our own usage, the bias kept
    // rising, far too much was dropped, then the memory showed up as free all at once and it all
    // loaded back in, over and over. So the target is worked out only when the free figure is
    // read, from what we held at that moment, a drop only counts once it has lasted a few
    // seconds, and what is taken outside of us is the largest seen over a longer window, not
    // sampled right after our own freeing (FSTextureVRAMTargetFraction).
    static LLFrameTimer live_vram_timer;
    // FSTextureUseDXGIVRAM: with DXGI the live figures are this process's use and the budget the OS
    // grants it (which already leaves out other programs), and "free" is what is left of the budget;
    // what is held outside our textures is then the process use minus what we track, instead of the
    // card minus free minus tracked. -1 while the figure comes from the driver's free memory instead.
    static S32 live_vram_used = -1;
    static S32 live_vram_budget = -1;
    static LLCachedControl<bool> use_dxgi(gSavedSettings, "FSTextureUseDXGIVRAM", true);
    static F32 live_vram_untracked = -1.f; // GPU MB in use outside of what we track, measured without pressure
    static F32 live_vram_target = -1.f;    // held between reads
    static F32 live_target_smoothed = -1.f; // what the bias controller sees (see below)
    static std::deque<std::pair<F64, F32>> live_untracked_samples; // (time, untracked MB)
    static std::deque<std::pair<F64, F32>> live_target_samples;    // (time, target MB)
    constexpr F64 UNTRACKED_WINDOW = 20.0;  // seconds
    constexpr F64 TARGET_DROP_DELAY = 4.0;  // seconds
    if (use_live_vram && !max_vram_budget_enabled)
    {
        const F32 tracked = (F32)ll_round((LLImageGL::getTextureBytesAllocated() + LLVertexBuffer::getBytesAllocated()) / 1024.0 / 1024.0);
        // The query is cheap, but the answer only needs to keep up with the bias ramp
        // FSTextureVRAMPagingFloorMB: near the reserve, read it four times as often, so a burst
        // of loads (entering mouselook, a teleport) is seen before it reaches the driver's floor
        const bool live_near_reserve = live_vram_free >= 0 && fs_live_reserve > 0.f && (F32)live_vram_free < fs_live_reserve + 1024.f;
        if (live_vram_free < 0 || live_vram_timer.getElapsedTimeF32() > (live_near_reserve ? 0.25f : 1.f))
        {
            // FSTextureUseDXGIVRAM: DXGI first (this process against its budget), the driver's
            // free memory (NVX, ATI) when DXGI can't report. Logged once, and again if the source changes.
            U64 dx_used_bytes = 0;
            U64 dx_budget_bytes = 0;
            S32 source = VRAM_SOURCE_ESTIMATE;
            if (use_dxgi && gViewerWindow && gViewerWindow->getWindow() &&
                gViewerWindow->getWindow()->getVideoMemoryInfo(dx_used_bytes, dx_budget_bytes))
            {
                live_vram_used = (S32)(dx_used_bytes >> 20);
                live_vram_budget = (S32)(dx_budget_bytes >> 20);
                live_vram_free = llmax(live_vram_budget - live_vram_used, 0);
                source = VRAM_SOURCE_DXGI;
            }
            else
            {
                live_vram_used = -1;
                live_vram_budget = -1;
                live_vram_free = gGLManager.getAvailableVRAMMegabytes();
                source = live_vram_free >= 0 ? VRAM_SOURCE_DRIVER : VRAM_SOURCE_ESTIMATE;
            }
            if (source != sVRAMSource)
            {
                sVRAMSource = source;
                LL_INFOS("FSTextureBias") << "Live video memory source: "
                                          << (source == VRAM_SOURCE_DXGI ? "DXGI, this process's use against the budget the OS grants it"
                                              : source == VRAM_SOURCE_DRIVER ? "the driver's free memory on the card (NVX or ATI)"
                                              : "none, the stock estimate")
                                          << (source == VRAM_SOURCE_DXGI ? llformat(" (%d MB used of %d MB budget)", live_vram_used, live_vram_budget) : "")
                                          << LL_ENDL;
            }
            live_vram_timer.reset();
            if (live_vram_free >= 0)
            {
                const F64 now = LLTimer::getTotalSeconds();
                // FSAutoSizeResources. A fixed 2 GB reserve was a quarter of an 8 GB card and a
                // twelfth of a 24 GB one. Left at 0 the reserve is 12% of the card with the
                // setting on, between 1.5 and 3 GB: 8 GB -> 1.5 GB, 12 GB -> 1.5 GB, 16 GB -> 1.9 GB,
                // 24 GB -> 2.9 GB. Not below 1.5 GB: when the GPU fills up the driver moves memory out to
                // keep about 1-1.5 GB free (see FSTextureVRAMReserveMB), so a smaller reserve is never
                // reached and paging starts first. Not above 3 GB: what else runs beside the viewer (the
                // desktop, a browser, a stream) doesn't grow with the card. With the setting off, 0 is 2048
                // as before; any other value is the user's and is used as it is.
                const F32 total = (F32)(gGLManager.mVRAMDetected > 0 ? gGLManager.mVRAMDetected : (S32)gGLManager.mVRAM);
                F32 reserve = (F32)live_vram_reserve();
                if (reserve <= 0.f)
                {
                    reserve = fs_auto_size && total > 0.f ? llclamp(total * 0.12f, 1536.f, 3072.f) : 2048.f;
                }
                static F32 s_logged_reserve = -1.f;
                if (reserve != s_logged_reserve)
                {
                    s_logged_reserve = reserve;
                    LL_INFOS("FSTextureBias") << "Live video memory: keeping " << (S32)reserve << " MB free of " << (S32)total << " MB"
                                              << (live_vram_reserve() > 0 ? " (FSTextureVRAMReserveMB)"
                                                  : fs_auto_size ? " (sized from the card, FSAutoSizeResources)" : " (the fixed default)")
                                              << LL_ENDL;
                }
                fs_live_reserve = reserve; // FSTextureVRAMPagingFloorMB, FSPerfTextureUploadFullRoomMB
                // FSTextureVRAMPagingFloorMB: what is taken outside of our textures used to be measured
                // only above twice the reserve (about 4 GB free on a 16 GB card). Once textures filled
                // more than that it was never measured again, so render targets and other programs that
                // grew later were missing from the target. Clearly above the driver's floor is enough.
                // The hold further down is only for drops that follow our own freeing (what we track
                // went down since the last read): those are the driver handing memory back late. While
                // we are loading, a drop in free memory is real and counts at once, or usage ran on
                // to 100% before the target followed and a big batch had to go all at once.
                static F32 live_last_tracked = -1.f;
                static F64 live_last_shrink = -1.0e9;
                constexpr F32 SHRINK_MB = 32.f;
                if (live_last_tracked >= 0.f && tracked < live_last_tracked - SHRINK_MB)
                {
                    live_last_shrink = now;
                }
                live_last_tracked = tracked;
                // FSTextureVRAMTargetFraction: what is taken outside of our textures is the largest seen
                // over the window, so render targets, the desktop and other programs that grew are in the
                // target at once, not only once the smallest sample has aged out. Not measured right after
                // our own freeing (the driver hands that memory back late, so for a few seconds it looks
                // taken by something else), which is what the smallest-of-window used to guard against.
                // FSTextureUseDXGIVRAM: with DXGI, what is held outside our textures is the process use
                // minus what we track; with the driver's free memory, the card minus free minus tracked
                const bool from_dxgi = live_vram_used >= 0 && live_vram_budget > 0;
                const F32 untracked_now = from_dxgi ? llmax((F32)live_vram_used - tracked, 0.f)
                                                    : llmax(total - (F32)live_vram_free - tracked, 0.f);
                if ((F32)live_vram_free > reserve + 1024.f && (from_dxgi || total > (F32)live_vram_free) && now - live_last_shrink > TARGET_DROP_DELAY)
                {
                    live_untracked_samples.emplace_back(now, untracked_now);
                    while (live_untracked_samples.size() > 1 && now - live_untracked_samples.front().first > UNTRACKED_WINDOW)
                    {
                        live_untracked_samples.pop_front();
                    }
                    live_vram_untracked = live_untracked_samples.front().second;
                    for (const auto& sample : live_untracked_samples)
                    {
                        live_vram_untracked = llmax(live_vram_untracked, sample.second);
                    }
                }

                F32 sample_target = tracked + (F32)live_vram_free - reserve;
                if (live_vram_untracked >= 0.f)
                {
                    // FSTextureUseDXGIVRAM: the process budget stands in for the card with DXGI
                    sample_target = llmin(sample_target, (from_dxgi ? (F32)live_vram_budget : total) - reserve - live_vram_untracked);
                }
                // FSTextureVRAMTargetFraction: at most this share of the card. The stock budget counts
                // every texture byte twice, so on a 16 GB card it stops textures and buffers at about
                // 6.5 GB; the live target let them reach 12.2 GB, which 16 decode threads filled 25 s
                // after login, faster than the free figure (read every 0.25-1 s) and the bias could
                // follow, and the driver paged for 39 s with 300-900 ms frames.
                static LLCachedControl<F32> target_fraction(gSavedSettings, "FSTextureVRAMTargetFraction", 0.7f);
                if (target_fraction() > 0.f)
                {
                    sample_target = llmin(sample_target, total * llclamp((F32)target_fraction, 0.1f, 1.f));
                }
                if (now - live_last_shrink > TARGET_DROP_DELAY)
                {
                    live_target_samples.clear();
                }
                live_target_samples.emplace_back(now, sample_target);
                while (live_target_samples.size() > 1 && now - live_target_samples.front().first > TARGET_DROP_DELAY)
                {
                    live_target_samples.pop_front();
                }
                live_vram_target = sample_target;
                for (const auto& sample : live_target_samples)
                {
                    live_vram_target = llmax(live_vram_target, sample.second);
                }
                // FSTextureVRAMPagingFloorMB: the target above follows the free figure, but once the GPU
                // is full the driver keeps that figure at about 1-1.5 GB by moving memory out to system
                // RAM. Whatever the bias then frees is filled by memory paged back in, so the free figure
                // doesn't grow: the hold above took that for the driver handing memory back late and kept
                // the target up, and without the hold the target would sink with every texture dropped.
                // Either way the bias crept up by hundredths a second while every frame waited on paging
                // (seen entering mouselook in a busy place on a 16 GB card: 120-240 ms frames, the GPU
                // busy and the main thread idle). Free memory at that floor means paging has started: the
                // target is then fixed at what has to go to get back to the reserve, and lowered further
                // only if memory stays at the floor after that much has gone.
                fs_update_paging(live_vram_free, tracked, reserve, total, now);
                if (fs_paging)
                {
                    live_target_samples.clear();
                    live_vram_target = fs_paging_cap;
                }
            }
        }
        if (live_vram_free >= 0 && live_vram_target >= 0.f)
        {
            used = tracked;
            target = llmax(live_vram_target, MIN_VRAM_BUDGET);
            // The live target moves on its own while nothing happens in the scene: the budget the OS grants
            // follows other programs and the desktop, and what we hold outside our textures reads high each
            // time the driver is late handing back what the bias just freed. Followed as it is, sitting
            // still swung the target by 2 GB within a minute (11.2 to 13.3 GB on a 20 GB card), the bias
            // hunted between 1.2 and 2.0, and textures were shrunk and loaded back without end. The bias
            // now sees it smoothed over about 8 s. Paging is the emergency and is followed at once.
            constexpr F32 TARGET_SMOOTH_SECONDS = 8.f;
            if (live_target_smoothed < 0.f || fs_paging)
            {
                live_target_smoothed = target;
            }
            else
            {
                const F32 k = 1.f - expf(-llmax(gFrameIntervalSeconds.value(), 0.f) / TARGET_SMOOTH_SECONDS);
                live_target_smoothed += (target - live_target_smoothed) * k;
            }
            target = live_target_smoothed;
        }
        else
        {
            live_target_smoothed = -1.f;
        }
    }
    else
    {
        live_vram_free = -1;
        live_vram_used = -1;   // FSTextureUseDXGIVRAM
        live_vram_budget = -1;
        live_vram_untracked = -1.f;
        live_vram_target = -1.f;
        live_untracked_samples.clear();
        live_target_samples.clear();
        fs_end_paging(); // FSTextureVRAMPagingFloorMB
        fs_live_reserve = -1.f;
        live_target_smoothed = -1.f;
        if (sVRAMSource != VRAM_SOURCE_ESTIMATE)
        {
            sVRAMSource = VRAM_SOURCE_ESTIMATE;
            LL_INFOS("FSTextureBias") << "Live video memory source: none, the stock estimate" << LL_ENDL;
        }
    }
    sVRAMLiveFreeMegabytes = live_vram_free;
    sVRAMLiveUsedMegabytes = live_vram_used;     // FSTextureUseDXGIVRAM
    sVRAMLiveBudgetMegabytes = live_vram_budget;
}

//static
void LLViewerTexture::fsReleaseOffscreenOnPagingStart()
{
    // FSTextureVRAMPagingFloorMB: paging just began, let textures off screen go at once
    // instead of waiting for the bias to reach them
    if (fs_paging_started)
    {
        fs_paging_started = false;
        for (auto& image : gTextureList)
        {
            gTextureList.updateImageDecodePriority(image, false /*will modify gTextureList otherwise!*/);
        }
    }
}

//static
void LLViewerTexture::fsSettleFloor(F32 fs_bias_in, bool recent_teleport, bool is_low, F32 over_pct)
{
    // Settle floor. A bias that has to rise again soon after coming down came down too far: the
    // textures it let back in didn't fit. It used to head for 1 every time, so in a scene that needs a bias
    // above 1 it hunted (1.2 to 2.0 and back while sitting still), shrinking and reloading textures without
    // end. The level it came down to, plus a step, becomes a floor that lowering stops at. The floor is
    // tried a step lower after a minute on it with plenty of room, and forgotten after a teleport or a move
    // of more than 128 m, as the scene and what it needs change: a bias that can afford to come down does.
    {
        constexpr F32 FLOOR_STEP = 0.15f;         // one step of the applied bias
        constexpr F32 RISE_AFTER_LOWER = 30.f;    // seconds: a rise this soon after lowering counts
        constexpr F32 FLOOR_RELAX_SECONDS = 60.f; // on the floor with plenty of room this long: try lower
        constexpr F64 FLOOR_FORGET_DISTANCE = 128.0;
        static F32 s_floor = 1.f;
        static F32 s_last_lower_time = -1000.f;
        static bool s_was_lowering = false;
        static F32 s_lowest_since_rise = 1000.f;   // how far the last lowering went
        static LLFrameTimer s_floor_room_timer;
        static LLVector3d s_floor_pos;

        const F32 now = gFrameTimeSeconds;
        const LLVector3d agent_pos = gAgent.getPositionGlobal();
        if (s_floor > 1.f && (recent_teleport || dist_vec(agent_pos, s_floor_pos) > FLOOR_FORGET_DISTANCE))
        {
            LL_INFOS("FSTextureBias") << llformat("Texture bias settle floor %.2f forgotten (%s)", s_floor,
                                                  recent_teleport ? "teleport" : "moved away") << LL_ENDL;
            s_floor = 1.f;
        }

        const F32 moved = sDesiredDiscardBias - fs_bias_in;
        if (moved < 0.f)
        {
            // Lowering stops at the floor; a bias already below it (the floor was just raised) isn't pushed up
            if (fs_bias_in >= s_floor)
            {
                sDesiredDiscardBias = llmax(sDesiredDiscardBias, s_floor);
            }
            if (sDesiredDiscardBias < fs_bias_in)
            {
                s_was_lowering = true;
                s_last_lower_time = now;
                s_lowest_since_rise = llmin(s_lowest_since_rise, sDesiredDiscardBias);
            }
        }
        else if (moved > 0.f)
        {
            if (s_was_lowering && now - s_last_lower_time < RISE_AFTER_LOWER && s_lowest_since_rise < 1000.f)
            {
                const F32 floor = llclamp(s_lowest_since_rise + FLOOR_STEP, 1.f, 4.f);
                if (floor > s_floor + 0.01f)
                {
                    LL_INFOS("FSTextureBias") << llformat("Texture bias settle floor %.2f: it had to rise again %.0f s after coming down to %.2f",
                                                          floor, now - s_last_lower_time, s_lowest_since_rise) << LL_ENDL;
                    s_floor = floor;
                    s_floor_pos = agent_pos;
                }
            }
            s_was_lowering = false;
            s_lowest_since_rise = 1000.f;
        }

        // Sitting on the floor with plenty of room for a while: try a step lower
        // "plenty": below the soft zone with a quarter of the target to spare beyond it
        static LLCachedControl<F32> floor_soft_zone(gSavedSettings, "FSTextureBiasSoftZone", 0.1f);
        const F32 plenty = -llmax(llclamp((F32)floor_soft_zone, 0.f, 0.5f), 0.1f) - 0.25f;
        const bool on_floor = s_floor > 1.f && sDesiredDiscardBias <= s_floor + 0.01f;
        if (on_floor && !is_low && over_pct < plenty && isSystemMemoryRecovered())
        {
            if (s_floor_room_timer.getElapsedTimeF32() > FLOOR_RELAX_SECONDS)
            {
                s_floor = llmax(s_floor - FLOOR_STEP, 1.f);
                s_floor_room_timer.reset();
                LL_INFOS("FSTextureBias") << llformat("Texture bias settle floor lowered to %.2f: plenty of room for a minute", s_floor) << LL_ENDL;
            }
        }
        else
        {
            s_floor_room_timer.reset();
        }
    }
}

//static
void LLViewerTexture::fsUpdateTexturePressure(F32 over_pct)
{
    // FSObjectRetentionFollowsTextureBudget: the pressure before the backgrounded bias (5) is
    // applied, so a minimized viewer doesn't drop its out-of-view objects too
    {
        static LLCachedControl<F32> pressure_max_bias(gSavedSettings, "FSTextureMaxDiscardBias", 4.f);
        const F32 cap = llclamp((F32)pressure_max_bias, 4.f, 6.f);
        const F32 by_bias = (llclamp(sDesiredDiscardBias, 1.f, cap) - 1.f) / (cap - 1.f);
        sFSTexturePressure = llclamp(llmax(over_pct, by_bias), 0.f, 1.f);
    }
}

//static
void LLViewerTexture::fsClampDiscardBias(F32& max_bias)
{
    static LLCachedControl<F32> max_bias_setting(gSavedSettings, "FSTextureMaxDiscardBias", 4.f);
    max_bias = llclamp((F32)max_bias_setting, 4.f, 6.f);
    sDesiredDiscardBias = llclamp(sDesiredDiscardBias, 1.f, max_bias); // backgrounded (5) included
    sFSBiasAtCap = sDesiredDiscardBias >= max_bias - 0.01f;
    // While the GPU pages, a texture shrunk for memory in the last 30 s keeps what it shows (updateFetch);
    // it used to hold at the cap with little room too, and with the inflow now following the room
    // (FSPerfTextureUploadFullRoomMB) that only kept visible textures blurry
    sFSHoldSharpening = fs_paging;
    // Every 30 s while the bias is up: where it is and how full video memory is
    {
        static LLFrameTimer s_bias_log_timer;
        if (sDesiredDiscardBias > 1.f && s_bias_log_timer.getElapsedTimeF32() > 30.f)
        {
            s_bias_log_timer.reset();
            LL_INFOS("FSTextureBias") << llformat("Texture discard bias %.2f (cap %.1f), video memory %.0f of %.0f MB used",
                                                  sDesiredDiscardBias, max_bias, sVRAMUsedMegabytes, sVRAMTargetMegabytes) << LL_ENDL;
            // At the cap: what is holding the memory. Not only when over the target: held at the cap, usage
            // sits just under it, and that is when it matters what the bias can't shrink.
            if (sDesiredDiscardBias >= max_bias - 0.01f)
            {
                LL_INFOS("FSTextureBias") << (sVRAMUsedMegabytes > sVRAMTargetMegabytes ? "At the cap and over target: " : "At the cap: ")
                                          << fs_texture_memory_breakdown() << LL_ENDL;
            }
        }
    }
    fsVertexMemoryTick(); // FSVertexMemory, FSVBOPoolTightKeepSeconds, FSGDDArenaReleaseFreed
    FSVRAMPaging::tick(); // FSVRAMPagingRecovery, FSVRAMSupersampleGuard
}

//static
void LLViewerTexture::fsApplyBiasStep(F32& s_bias_state, F32 max_bias, bool fs_hold_bias, bool was_backgrounded, bool fs_bias_held)
{
    // Textures see the bias in steps. Their thresholds (on and off screen resets, the
    // vsize divisor, the downscale test) are hard cut-offs, so a bias drifting slowly across one
    // flipped thousands of textures at once, and drifting back flipped them back. Back at 1 it
    // follows at once, as that is where everything is allowed full resolution.
    {
        constexpr F32 BIAS_STEP = 0.15f;
        static F32 s_applied_bias = 1.f;
        // Once the state has settled for a while the applied bias catches up with it, otherwise
        // it could sit up to a step away from it indefinitely
        constexpr F32 SETTLE_TIME = 2.f;
        constexpr F32 SETTLE_EPSILON = 0.01f;
        static F32 s_settle_ref = 1.f;
        static LLFrameTimer s_settle_timer;
        s_bias_state = sDesiredDiscardBias;
        if (fabsf(s_bias_state - s_settle_ref) > SETTLE_EPSILON)
        {
            s_settle_ref = s_bias_state;
            s_settle_timer.reset();
        }
        if (s_bias_state <= 1.f || s_bias_state >= max_bias || fabsf(s_bias_state - s_applied_bias) >= BIAS_STEP
            || s_settle_timer.getElapsedTimeF32() > SETTLE_TIME)
        {
            // FSRenderMovingTextureBiasHold: no step up while moving; it is applied once still
            if (fs_hold_bias && !was_backgrounded && s_bias_state > s_applied_bias)
            {
                fs_bias_held = true;
            }
            else
            {
                s_applied_bias = s_bias_state;
            }
        }
        // FSRenderMotionStats
        if (fs_bias_held)
        {
            FSMoving::stats().mBiasHoldSeconds += gFrameIntervalSeconds.value();
        }
        sDesiredDiscardBias = s_applied_bias;
    }
}

//static
void LLViewerTexture::fsLogViewSwitches()
{
    // Camera mode changes and teleports are logged with the video memory state
    {
        static S32 s_last_camera_mode = -1;
        const F64 now = LLTimer::getTotalSeconds();
        const S32 camera_mode = (S32)gAgentCamera.getCameraMode();
        // Camera mode changes are logged with the video memory state, then again 3 and 10 s later with
        // the frame time since, so a slowdown after entering or leaving mouselook shows what changed
        static S32 s_log_stage = -1;    // next follow-up: 0 at 3 s, 1 at 10 s, -1 none
        static F64 s_frame_sum = 0.0;
        static U32 s_frame_count = 0;
        auto log_view_state = [&](const char* what)
        {
            const F32 tracked_mb = (F32)((LLImageGL::getTextureBytesAllocated() + LLVertexBuffer::getBytesAllocated()) / 1024.0 / 1024.0);
            static LLCachedControl<bool> limit_fps(gSavedSettings, "FSLimitFramerate", false);
            LL_INFOS("FSTextureBias") << what << llformat(": %d MB free (reserve %.0f), textures and buffers %.0f MB, target %.0f MB, bias %.2f, %s, inflow %.2f; app focus %d, frame limit %d; %.1f ms a frame over %u frames",
                                                          live_vram_free, fs_live_reserve, tracked_mb, sVRAMTargetMegabytes, sDesiredDiscardBias,
                                                          fs_paging ? "paging" : "not paging", FSTextureInflow::sScale.load(std::memory_order_relaxed),
                                                          (S32)gFocusMgr.getAppHasFocus(), (S32)limit_fps(),
                                                          s_frame_count > 0 ? s_frame_sum * 1000.0 / (F64)s_frame_count : 0.0, s_frame_count) << LL_ENDL;
            s_frame_sum = 0.0;
            s_frame_count = 0;
        };
        if (camera_mode != s_last_camera_mode)
        {
            if (s_last_camera_mode >= 0)
            {
                log_view_state(llformat("Camera mode %d -> %d", s_last_camera_mode, camera_mode).c_str());
                s_log_stage = 0;
            }
        }
        else if (s_log_stage >= 0 && now - fs_view_switch_time > (s_log_stage == 0 ? 3.0 : 10.0))
        {
            log_view_state(s_log_stage == 0 ? "3 s after the camera mode change" : "10 s after the camera mode change");
            s_log_stage = s_log_stage == 0 ? 1 : -1;
        }
        s_frame_sum += gFrameIntervalSeconds.value();
        ++s_frame_count;
        if (camera_mode != s_last_camera_mode || gAgent.getTeleportState() != LLAgent::TELEPORT_NONE)
        {
            s_last_camera_mode = camera_mode;
            fs_view_switch_time = now;
        }
    }
}

//static
void LLViewerTexture::fsUpdateTextureInflow()
{
    // FSPerfTextureUploadFullRoomMB: decoded textures reach the GPU as fast as the texture thread
    // uploads them and the decode pool decodes them, and 16 decoders filled 12 GB in the first minute after
    // login, faster than the free figure (read every 0.25-1 s) and the bias could follow. The inflow follows
    // the room left above the reserve: the full rate with FSPerfTextureUploadFullRoomMB or more free above
    // it, an eighth of it with 512 MB or less, and none while the GPU is paging. The decode pool runs
    // fewer decodes at once in step, so the decoded images don't pile up in memory waiting to upload.
    {
        static LLCachedControl<U32> full_room(gSavedSettings, "FSPerfTextureUploadFullRoomMB", 4096);
        constexpr F32 MIN_SCALE = 0.125f;
        constexpr F32 NO_ROOM_MB = 512.f;
        const bool live = fs_live_reserve > 0.f && live_vram_free >= 0;
        const F32 room = live ? (F32)live_vram_free - fs_live_reserve : sFreeVRAMMegabytes;
        F32 scale = 1.f;
        if (fs_paging)
        {
            scale = 0.f;
        }
        else if ((F32)full_room() > NO_ROOM_MB)
        {
            scale = llclamp((room - NO_ROOM_MB) / ((F32)full_room() - NO_ROOM_MB), MIN_SCALE, 1.f);
        }
        FSTextureInflow::sScale.store(scale, std::memory_order_relaxed);
        sFSInflowScale = scale; // texture console
        if (LLImageDecodeThread* decoder = LLAppViewer::getImageDecodeThread())
        {
            const U32 width = (U32)decoder->getWidth();
            const U32 running = fs_paging ? 1U : llmax(2U, (U32)ll_round(width * scale));
            LLImageDecodeThread::setMaxRunning(llmin(running, llmax(width, 1U)));
        }
    }
}

// LLViewerTexture::init
void LLViewerTexture::fsInitSceneStats()
{
    // Scene (face) demand and explicit demand tracked apart, see updateSceneTextureStats
    mAdditionalVirtualSize = 0.f;
    mAdditionalStatsTime = sCurrentTime;
    mSceneVirtualSize = 0.f;
    mSceneStatsTime = sCurrentTime;
    mHadSceneFaces = false;
}

// LLViewerTexture::addTextureStats
void LLViewerTexture::fsAddExplicitTextureStats(F32 virtual_size) const
{
    // Explicit demand (UI, projectors, etc.), a 2 s peak kept apart from the faces' demand
    if (sCurrentTime - mAdditionalStatsTime > 2.f)
    {
        mAdditionalVirtualSize = 0.f;
        mAdditionalStatsTime = sCurrentTime;
    }
    mAdditionalVirtualSize = llmax(mAdditionalVirtualSize, virtual_size);
}

// LLViewerTexture::resetTextureStats
void LLViewerTexture::fsResetSceneStats()
{
    // Scene and explicit demand
    mAdditionalVirtualSize = 0.f;
    mSceneVirtualSize = 0.f;
}

// LLViewerFetchedTexture::loadFromFastCache: true when the read went to the disk thread (or is already there)
bool LLViewerFetchedTexture::fsLoadFromFastCacheOnDiskThread()
{
    // FSPerfDiskThread: read on the disk thread, applied on the main thread
    if (FSDiskThread::isEnabled())
    {
        if (mFSFastCachePending)
        {
            return true;
        }
        struct FastCacheRead
        {
            LLPointer<LLImageRaw> mRaw;
            S32 mDiscard = 0;
            F32 mSeconds = 0.f;
        };
        auto result = std::make_shared<FastCacheRead>();
        LLPointer<LLViewerFetchedTexture> self = this;
        const LLUUID id = getID();
        mFSFastCachePending = true;
        const bool posted = FSDiskThread::post(
            [id, result]()
            {
                LLTimer timer;
                result->mRaw = LLAppViewer::getTextureCache()->readFromFastCache(id, result->mDiscard);
                result->mSeconds = timer.getElapsedTimeF32();
            },
            [self, result]()
            {
                LLViewerFetchedTexture* tex = self.get();
                tex->mFSFastCachePending = false;
                if (!tex->mInFastCacheList)
                {
                    return;     // reset meanwhile
                }
                tex->mInFastCacheList = false;
                add(LLTextureFetch::sCacheAttempt, 1.0);
                tex->fsApplyFastCacheRaw(result->mRaw, result->mDiscard, result->mSeconds);
            });
        if (posted)
        {
            return true;
        }
        mFSFastCachePending = false;
    }
    return false;
}

S64 LLViewerFetchedTexture::sFSThreadUploadBytes = 0;
U32 LLViewerFetchedTexture::sFSThreadUploads = 0;
U32 LLViewerFetchedTexture::sFSThreadSkipped = 0;

// FSRenderThread: texture thread uploads whose main thread half waits for a texture object (main thread)
namespace
{
    struct FSDeferredCommit
    {
        std::function<bool()> mReady;
        std::function<void()> mFinish;
        U32 mFrames = 0;
    };
    std::vector<FSDeferredCommit> sFSDeferredCommits;
    // A refill is replayed within a frame or two; past this it makes its object synchronously after all
    constexpr U32 FS_DEFERRED_COMMIT_MAX_FRAMES = 8;
}

void fs_defer_commit(std::function<bool()> ready, std::function<void()> finish)
{
    sFSDeferredCommits.push_back({ std::move(ready), std::move(finish), 0 });
}

// FSPerfTextureThreadUploadRate: at login the decoded texture cache hands thousands of
// textures to the texture thread within seconds (2.8 GB in 10 s was measured), and uploading them
// as fast as they come floods the driver and the GPU, which the desktop shares: the whole PC
// stutters. The texture thread waits before an upload once it is ahead of the rate (bytes per
// second; up to a tenth of a second of it may come at once). Nothing waits on the main thread.
namespace
{
    std::atomic<F32> sFSUploadRateBytes{ 0.f };     // set on the main thread, 0 = no limit

    // No waiting once the viewer is shutting down or the texture thread is switched off: the paging
    // scale and the rate stop being updated then, and the pool would give up on a sleeping thread
    bool fs_pace_stop()
    {
        return LLApp::isExiting() || !LLImageGLThread::sEnabledTextures;
    }
}

// Texture thread only
void fs_pace_thread_upload(S64 bytes)
{
    if (bytes <= 0 || fs_pace_stop())
    {
        return;
    }
    // FSPerfTextureUploadFullRoomMB: close to the reserve the rate scales down, and while the GPU is paging
    // it is at the lowest rate
    // <ID> Paging no longer waits up to 2 s before every texture: the one texture thread then managed about
    // 30 uploads a minute, and paging that couldn't end left textures waiting for many minutes
    F32 scale = FSTextureInflow::sScale.load(std::memory_order_relaxed);
    if (scale <= 0.f)
    {
        scale = 0.125f;
    }
    // </ID>
    const F32 rate = sFSUploadRateBytes.load(std::memory_order_relaxed) * scale;
    if (rate <= 0.f)
    {
        return;
    }
    static F64 tokens = 0.0;
    static LLTimer refill;
    static bool started = false;
    const F64 cap = (F64)rate * 0.1;
    if (!started)
    {
        started = true;
        tokens = cap;
        refill.reset();
    }
    while (true)
    {
        tokens = llmin(cap, tokens + (F64)refill.getElapsedTimeAndResetF64() * rate);
        // a single texture bigger than the burst goes once the bucket is full
        if (tokens >= (F64)bytes || tokens >= cap)
        {
            tokens -= (F64)bytes;
            return;
        }
        if (fs_pace_stop())
        {
            return;
        }
        const F64 wait = ((F64)llmin((F64)bytes, cap) - tokens) / rate;
        std::this_thread::sleep_for(std::chrono::microseconds((S64)llclamp(wait * 1.0e6, 500.0, 50000.0)));
    }
}

// Keep in sync with the redundant_load / unwanted_load tests of
// LLViewerTextureList::updateImagesCreateTextures
bool LLViewerFetchedTexture::fsCreateNotNeeded()
{
    if (hasGLTexture() && getDiscardLevel() <= getDesiredDiscardLevel())
    {
        return true;
    }
    return getDesiredDiscardLevel() > MAX_DISCARD_LEVEL &&
           getBoostLevel() == LLGLTexture::BOOST_NONE &&
           getTotalNumFaces() == 0 &&
           getNumVolumes(LLRender::LIGHT_TEX) == 0 &&
           getNumVolumes(LLRender::SCULPT_TEX) == 0 &&
           !hasCallbacks() &&
           !needsToSaveRawImage() &&
           !forSculpt();
}

// LLViewerFetchedTexture::scheduleCreateTexture
void LLViewerFetchedTexture::fsNoteThreadUpload(const std::shared_ptr<LL::WorkQueue>& mainq)
{
    if (mainq)
    {
        static LLCachedControl<F32> upload_rate_mb(gSavedSettings, "FSPerfTextureThreadUploadRate", 384.f);
        sFSUploadRateBytes.store(llmax((F32)upload_rate_mb, 0.f) * 1048576.f, std::memory_order_relaxed);
    }
    if (mainq && mRawImage.notNull())
    {   // with its mipmaps
        ++sFSThreadUploads;
        sFSThreadUploadBytes += (S64)mRawImage->getDataSize() * 4 / 3;
    }
}

// Uploads waiting for a texture object from the stream (see scheduleCreateTexture)
void LLViewerFetchedTexture::fsRunDeferredCommits(bool force)
{
    if (sFSDeferredCommits.empty())
    {
        return;
    }
    // A commit can queue another (createTexture -> scheduleCreateTexture), so run from a copy
    std::vector<FSDeferredCommit> pending;
    pending.swap(sFSDeferredCommits);
    for (FSDeferredCommit& commit : pending)
    {
        // Each one's own reserve call queues the refill it needs; after a few frames it goes anyway
        if (force || ++commit.mFrames > FS_DEFERRED_COMMIT_MAX_FRAMES || commit.mReady())
        {
            commit.mFinish();
        }
        else
        {
            sFSDeferredCommits.push_back(std::move(commit));
        }
    }
}

// Nametag portraits can share an existing scene texture. A fresh
// request must override its previous desired discard and wake a completed fetch.
void LLViewerFetchedTexture::fsRequestNameTagFullResolution()
{
    if (!fsNameTagNeedsFullResolution())
    {
        // Retry once when a portrait becomes visible after an earlier fetch
        // stopped at a coarser level; don't reset the failure floor every frame.
        mMinDiscardLevel = 0;
    }
    mFSNameTagFullResolutionUntil = LLFrameTimer::getElapsedSeconds() + 2.0;
    // Also refresh virtual size when this texture was already UI-boosted.
    setBoostLevel(llmax((S32)getBoostLevel(), (S32)LLGLTexture::BOOST_UI));
    mDesiredDiscardLevel = 0;
    if (getDiscardLevel() != 0)
    {
        mFullyLoaded = false;
    }
}

bool LLViewerFetchedTexture::fsNameTagNeedsFullResolution() const
{
    return mFSNameTagFullResolutionUntil > LLFrameTimer::getElapsedSeconds();
}

// LLViewerFetchedTexture::processTextureStats: true when it is done
bool LLViewerFetchedTexture::fsProcessNameTagTextureStats()
{
    // Ignore a shared texture's draw-size or residency bias while
    // a nametag requests it, including 4096-pixel profile images.
    if (fsNameTagNeedsFullResolution())
    {
        updateVirtualSize();
        mDesiredDiscardLevel = 0;
        if (getDiscardLevel() != 0) mFullyLoaded = false;
        return true;
    }
    return false;
}

// Scene demand measured from faces: a 2 s peak hold, so faces crossing mip boundaries don't
// cause downscale and refetch cycles, with explicit demand (addTextureStats) kept separately
void LLViewerFetchedTexture::updateSceneTextureStats(F32 virtual_size)
{
    mNeedsGLTexture = true;
    virtual_size = llmin(virtual_size, sMaxVirtualSize);

    // Explicit consumers must keep their requested resolution even if this
    // texture also happens to be used by a scene face.
    if (getBoostLevel() != BOOST_NONE || !mHadSceneFaces || forSculpt() ||
        hasCallbacks() || needsToSaveRawImage() || mKnownDrawWidth || mKnownDrawHeight ||
        !getUseDiscard() || mMinDesiredDiscardLevel <= getMaxDiscardLevel() || !mMaterialList.empty())
    {
        mMaxVirtualSize = llmax(mMaxVirtualSize, virtual_size);
        return;
    }

    // Hold peaks briefly to avoid repeated downscale/refetch cycles as faces
    // move across mip boundaries. Losing the last face clears scene demand.
    if (!getTotalNumFaces() || sCurrentTime - mSceneStatsTime > 2.f)
    {
        mSceneVirtualSize = 0.f;
        mSceneStatsTime = sCurrentTime;
    }
    mSceneVirtualSize = llmax(mSceneVirtualSize, virtual_size);
    const F32 additional = sCurrentTime - mAdditionalStatsTime <= 2.f ? mAdditionalVirtualSize : 0.f;
    mMaxVirtualSize = llmax(mSceneVirtualSize, additional);
}

// LLViewerFetchedTexture::processFetchResults
void LLViewerFetchedTexture::fsOnTransientFetchFailure()
{
    // Finished without data, but not because the asset is gone: a transient HTTP failure,
    // or a worker aborted before it sent anything (a teleport zeroes every texture's
    // priority, which aborts exactly these). Both branches below are permanent -- one
    // greys the texture out until it is refreshed, the other caps it at whatever blurry
    // level it has now -- so leave the texture as it was. The next updateFetch() visit
    // makes a fresh request at the current desired discard.
    destroyRawImage();
    // Map tiles stay referenced by the world map and minimap, so a tile whose
    // HTTP request failed (e.g. no DNS) was re-requested forever. Back off 30 s, doubling
    // up to 10 min; a successful fetch resets it. Aborted workers (no HTTP status) don't count.
    if (getFTType() == FTT_MAP_TILE && !mLastHttpGetStatus)
    {
        constexpr F32 MAP_TILE_RETRY_MIN = 30.f;
        constexpr F32 MAP_TILE_RETRY_MAX = 600.f;
        mMapTileRetryDelay = mMapTileRetryDelay > 0.f ? llmin(mMapTileRetryDelay * 2.f, MAP_TILE_RETRY_MAX) : MAP_TILE_RETRY_MIN;
        mMapTileRetryTime = LLFrameTimer::getElapsedSeconds() + mMapTileRetryDelay;
        LL_INFOS("Texture") << "Map tile " << mUrl << " failed (" << mLastHttpGetStatus.toString()
                            << "), retrying in " << mMapTileRetryDelay << " s" << LL_ENDL;
    }
    // Any other texture refused by the server (5xx, 429) was asked again at every visit, a 429 making the
    // throttling worse: 2 s, doubling up to a minute. An aborted request (no HTTP status) still goes again at once.
    else if (!mLastHttpGetStatus)
    {
        constexpr F32 HTTP_RETRY_MIN = 2.f;
        constexpr F32 HTTP_RETRY_MAX = 60.f;
        mMapTileRetryDelay = mMapTileRetryDelay > 0.f ? llmin(mMapTileRetryDelay * 2.f, HTTP_RETRY_MAX) : HTTP_RETRY_MIN;
        mMapTileRetryTime = LLFrameTimer::getElapsedSeconds() + mMapTileRetryDelay;
    }
}

// LLViewerFetchedTexture::processFetchResults
void LLViewerFetchedTexture::fsDecideFetchGiveUp(bool& fs_give_up)
{
    // Vulkanstorm 95c781b500, 507dfde3de: both branches below are for good (a texture with
    // nothing yet is greyed out as missing until Refresh Textures; one with a level is held there),
    // and they used to run at the first failure: a 403, an empty or broken reply, an aborted request.
    // Ask again after 1, 2 and 4 s first (transient HTTP failures never get here, see above).
    // With no data yet the asset is still missing at once when the server says so (404), when it
    // can't arrive (a local file, a blacklisted asset), when it arrived and did not decode (the
    // fetcher has retried that already), and for server bakes (their own retry rules) and map tiles
    // (an empty region answers with an HTTP error).
    if (getDiscardLevel() < 0)
    {
        static const LLCore::HttpStatus http_not_found(HTTP_NOT_FOUND);
        bool missing_now = mLastHttpGetStatus == http_not_found
                           || getFTType() == FTT_LOCAL_FILE
                           || getFTType() == FTT_SERVER_BAKE
                           || getFTType() == FTT_MAP_TILE
                           || FSAssetBlacklist::getInstance()->isBlacklisted(getID(), LLAssetType::AT_TEXTURE);
        if (!missing_now)
        {
            S32 requested_discard = -1;
            S32 decoded_discard = -1;
            bool decoded = false;
            LLAppViewer::getTextureFetch()->getLastFetchState(getID(), requested_discard, decoded_discard, decoded);
            missing_now = decoded && decoded_discard < 0;
        }
        fs_give_up = missing_now || !mFSFetchRetry.failed(sCurrentTime);
    }
    else
    {
        fs_give_up = !mFSFetchRetry.failed(sCurrentTime);
    }
    if (!fs_give_up)
    {
        LL_DEBUGS("Texture") << mID << " fetch finished without data, attempt " << mFSFetchRetry.attempts()
                             << " at " << mFSFetchRetry.notBefore() << ", stats " << mLastHttpGetStatus.toHex()
                             << " worker state " << mFetchState << LL_ENDL;
    }
}

// FSDecodedTextureCacheSkipAvatars: a texture of an avatar type (bakes, what is worn), or one
// whose faces are all on avatars and their attachments. One face anywhere else and it is a world texture.
bool fs_is_avatar_only_texture(LLViewerFetchedTexture* tex)
{
    switch (tex->getBoostLevel())
    {
    case LLGLTexture::BOOST_AVATAR:
    case LLGLTexture::BOOST_AVATAR_BAKED:
    case LLGLTexture::BOOST_AVATAR_SELF:
    case LLGLTexture::BOOST_AVATAR_BAKED_SELF:
        return true;
    default:
        break;
    }
    bool on_avatar = false;
    for (U32 ch = 0; ch < LLRender::NUM_TEXTURE_CHANNELS; ++ch)
    {
        const LLViewerTexture::ll_face_list_t* faces = tex->getFaceList(ch);
        const S32 count = llmin(tex->getNumFaces(ch), (S32)faces->size());
        for (S32 i = 0; i < count; ++i)
        {
            const LLFace* face = (*faces)[i];
            const LLViewerObject* obj = face ? face->getViewerObject() : nullptr;
            if (!obj)
            {
                continue;
            }
            if (obj->isAttachment() || obj->isAvatar())
            {
                on_avatar = true;
            }
            else
            {
                return false;
            }
        }
    }
    return on_avatar;
}

// LLViewerFetchedTexture::updateFetch
void LLViewerFetchedTexture::fsUpdateRequestPriority(F32 decode_priority)
{
    // Every visit sent the priority, taking the queue lock and waiting on the worker's,
    // for each texture in flight. Now only a change the fetch order cares about (a quarter, or to
    // or from zero, which lets the fetcher drop the request), and never waiting on a busy worker:
    // what isn't sent goes on the next visit.
    const bool was_zero = mFSSentPriority <= 0.f;
    const bool is_zero = decode_priority <= 0.f;
    const bool changed = mFSSentPriority < 0.f || was_zero != is_zero ||
                         fabsf(decode_priority - mFSSentPriority) > 0.25f * llmax(decode_priority, mFSSentPriority);
    if (changed && LLAppViewer::getTextureFetch()->fsTryUpdateRequestPriority(mID, decode_priority))
    {
        mFSSentPriority = decode_priority;
    }
}

// LLViewerFetchedTexture::updateFetch
void LLViewerFetchedTexture::fsApplyDiscardLevelOverride(S32& desired_discard)
{
    // The TextureDiscardLevel override, moved here from the request below so the comparisons use it
    // Compare against the same target that will be sent to the worker.
    static LLCachedControl<U32> sTextureDiscardLevel(gSavedSettings, "TextureDiscardLevel");
    const U32 override_tex_discard_level = sTextureDiscardLevel();
    if (!fsNameTagNeedsFullResolution() && override_tex_discard_level != 0 && override_tex_discard_level <= MAX_DISCARD_LEVEL) // nametag portraits need full resolution
    {
        desired_discard = override_tex_discard_level;
    }
}

// Keep the texture list's fetching set current
void LLViewerFetchedTexture::setIsFetching(bool fetching)
{
    if (mIsFetching != fetching)
    {
        mIsFetching = fetching;
        gTextureList.onTextureFetchingChanged(this, fetching);
    }
}

// Textures whose readback is in flight, polled once a frame (gIdleCallbacks) until it lands
namespace
{
    std::vector<LLPointer<LLViewerFetchedTexture>> sFSPendingReadbacks;
    bool sFSReadbackPollAdded = false;
}

//static
void LLViewerFetchedTexture::fsClearReadbacks()
{
    if (sFSReadbackPollAdded)
    {
        gIdleCallbacks.deleteFunction(&LLViewerFetchedTexture::fsPollReadbacks, nullptr);
        sFSReadbackPollAdded = false;
    }
    sFSPendingReadbacks.clear(); // left for static destruction, they were released after GL and the fetcher were gone
}

//static
void LLViewerFetchedTexture::fsPollReadbacks(void*)
{
    if (sFSPendingReadbacks.empty())
    {
        return;
    }
    std::vector<LLPointer<LLViewerFetchedTexture>> pending;
    pending.swap(sFSPendingReadbacks);
    for (LLPointer<LLViewerFetchedTexture>& tex : pending)
    {
        // take the result if nobody has (doLoadedCallbacks may have); never ask for a new one from here
        if (tex->mGLTexturep.notNull() && tex->mGLTexturep->fsHasReadback() && !tex->readbackRawImage())
        {
            continue;   // still in flight: it put itself back on the list
        }
        // landed (or gone): sculpt() kept the old shape while it waited, so rebuild, as postCreateTexture does
        for (U32 i = 0; i < tex->mNumVolumes[LLRender::SCULPT_TEX]; ++i)
        {
            LLVOVolume* volume = tex->mVolumeList[LLRender::SCULPT_TEX][i];
            if (volume)
            {
                volume->mSculptChanged = true;
                gPipeline.markRebuild(volume->mDrawable);
            }
        }
    }
}

// LLViewerFetchedTexture::readbackRawImage: wait for the readback in flight
void LLViewerFetchedTexture::fsQueueReadback()
{
    if (std::find(sFSPendingReadbacks.begin(), sFSPendingReadbacks.end(), this) == sFSPendingReadbacks.end())
    {
        sFSPendingReadbacks.push_back(this);
    }
    if (!sFSReadbackPollAdded)
    {
        sFSReadbackPollAdded = true;
        gIdleCallbacks.addFunction(&LLViewerFetchedTexture::fsPollReadbacks, nullptr);
    }
}

// LLViewerLODTexture::processTextureStats
void LLViewerLODTexture::fsShrinkOffscreenTexture(bool fs_release_faceless)
{
    // Faceless textures are not destroyed under memory pressure: in a busy scene that
    // ran on every pass and textures coming back into view paid a full refetch (grey flashes, hitching).
    // Shrunk instead, under the same memory pressure as visible textures and only when not drawn
    // lately: otherwise everything that loaded at full size and then went out of view (thousands
    // after a login in a busy place) kept its memory, the bias stayed at its cap and every new
    // texture loaded small and late until they were released. A shrunk texture still shows at
    // once when it comes back into view, and sharpens as it loads again.
    if (mBoostLevel < LLGLTexture::BOOST_AVATAR_BAKED && // as for visible textures: not bakes or terrain
        getDiscardLevel() < mDesiredDiscardLevel &&
        !mForceToSaveRawImage &&
        mGLTexturep.notNull() && !mGLTexturep->getBoundRecently() &&
        LLViewerTexture::fsUnderDownscalePressure())
    {
        scaleDown();
    }
    // FSTextureReleaseFaceless: on no face for a while and nothing else uses it, so it goes to its
    // smallest size whatever the memory pressure. Not counted as shrunk for memory (mFSDownscaleTime):
    // when it is back on a face it loads again at once.
    else if (fs_release_faceless &&
             getDiscardLevel() < llmin((S32)mDesiredDiscardLevel, mGLTexturep->getMaxDiscardLevel()) &&
             FSTextureRelease::takeBudget(getTextureMemory().value()))
    {
        mFSFacelessRelease = true;
        if (!mDownScalePending)
        {
            mDownScalePending = true;
            gTextureList.mDownScaleQueue.push(this);
        }
    }
}

// LLViewerLODTexture::processTextureStats
void LLViewerLODTexture::fsRoundDiscardLevel(F32& discard_level)
{
    // A deadband on the drop side only: going down a level waits until it is a
    // quarter of a level past the boundary, so a size hovering at a boundary doesn't keep
    // dropping and refetching the texture. Upgrades are never held back: holding them pinned
    // textures at a reduced level (e.g. half resolution, or mid progressive fetch) forever.
    // FSTextureDiscardRoundNearest (off): the level nearest to the need instead of the next sharper
    // one, for a texture sized by its pixel area; a texture with a known draw size (UI images,
    // previews) keeps rounding sharper. The deadband then sits a quarter past the nearest boundary.
    {
        static LLCachedControl<bool> round_nearest(gSavedSettings, "FSTextureDiscardRoundNearest", false);
        const bool fs_nearest = round_nearest && !(mKnownDrawWidth && mKnownDrawHeight);
        const F32 wanted = discard_level;
        discard_level = fs_nearest ? floorf(wanted + 0.5f) : floorf(wanted);
        const S32 current = getDiscardLevel();
        if (current >= 0 && hasGLTexture())
        {
            if (discard_level > (F32)current && wanted < (F32)current + (fs_nearest ? 0.75f : 1.25f))
            {
                discard_level = (F32)current;
            }
        }
    }
}
