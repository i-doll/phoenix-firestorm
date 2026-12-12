/**
 * @file fsvrampaging.cpp
 * @brief Video memory paged out to system memory: seen, undone, and not caused by supersampling
 *
 * $LicenseInfo:firstyear=2026&license=fsviewerlgpl$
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

// Notes
//
// The baseline. The process holds some system memory for the GPU on purpose (persistently mapped
// upload rings, staging), so what counts as paged out is the non-local use above the lowest seen
// this session. A recovery that didn't bring it down raises the baseline to what is left: that
// part isn't anything a recovery can move, and it shouldn't trigger another one.
//
// Room. Recreated targets are allocated where the OS has room; with less free budget than what is
// paged out they would only be paged out again. So a recovery waits until the free budget covers
// the paged-out amount plus a margin, which the texture discard bias makes as it shrinks textures.
//
// The supersampling cap. Each allocation of the main screen targets is measured through
// LLRenderTarget::sBytesAllocated, which counts 4 bytes a pixel whatever the format; most of the
// screen targets are 8 bytes a pixel (RGBA16F), so the count is doubled. That gives what one window
// pixel costs, and the multiplier the free budget can hold before the next allocation is
// sqrt(room / (cost at 1x)). The estimate is rough, so the guard also watches while supersampling
// is on and steps the cap down when video memory fills up or starts paging anyway.

#include "llviewerprecompiledheaders.h"

#include "fsrender/budget/fsvrampaging.h"
#include "fsrender/budget/fsdynamicresolution.h"
#include "fsrender/gpudriven/fsgddarena.h"

#include "fsgeometrystore.h"
#include "fsglstream.h"
#include "lldrawable.h"
#include "llpointer.h"
#include "llgl.h"
#include "llimagegl.h"
#include "llrendertarget.h"
#include "llspatialpartition.h"
#include "llstartup.h"
#include "llviewerobject.h"
#include "llviewerobjectlist.h"
#include "lltimer.h"
#include "llviewercontrol.h"
#include "llviewerdisplay.h"
#include "llviewerwindow.h"
#include "llwindow.h"
#include "pipeline.h"

#include <algorithm>
#include <cmath>
#include <deque>

namespace
{
    constexpr F64 CHECK_INTERVAL = 2.0;         // seconds between DXGI reads
    constexpr F64 LOG_INTERVAL = 300.0;         // the summary line
    constexpr F64 PAGED_LOG_INTERVAL = 30.0;    // while some is paged out
    constexpr F64 PAGED_SUSTAIN = 10.0;         // paged out this long before a recovery
    constexpr F64 MIN_HOLDOFF = 60.0;           // between recoveries
    constexpr F64 MAX_HOLDOFF = 900.0;
    constexpr F64 SETTLE_SECONDS = 6.0;         // after a recovery, before judging it
    constexpr F64 GUARD_STEP_INTERVAL = 5.0;    // between supersampling steps down
    constexpr F32 ROOM_MARGIN_MB = 512.f;       // free budget beyond what is paged out
    constexpr F32 GUARD_PAGING_MB = 128.f;      // paging growth that steps supersampling down
    constexpr F32 CAP_STEP = 0.25f;
    constexpr F32 MAX_MULTIPLIER = 2.f;
    constexpr F32 FORMAT_FACTOR = 2.f;          // sBytesAllocated counts 4 bytes a pixel
    constexpr F32 DEFAULT_BYTES_PER_PIXEL = 96.f; // before any allocation was measured
    constexpr F32 TEXTURE_FLOOR_MB = 2048.f;    // textures the bias isn't expected to shrink below
    constexpr F32 TEXTURE_RECLAIM = 0.5f;       // and the part of the rest counted as room

    F64 sNextCheck = 0.0;
    F64 sNextLog = 0.0;
    F64 sNextPagedLog = 0.0;
    F64 sPagedSince = -1.0;
    F64 sNextRecovery = 0.0;
    F64 sHoldoff = MIN_HOLDOFF;
    F64 sJudgeAt = -1.0;                        // a recovery waiting to be judged
    F32 sExcessBefore = 0.f;                    // paged out when it ran (MB)
    F64 sLastGuardStep = -1.0e9;
    F32 sPendingExcess = 0.f;                   // a recovery tick() decided on, for applyPending (MB)
    F32 sPendingFree = 0.f;

    F32 sBaselineMB = -1.f;                     // lowest non-local use (MB)
    U32 sRecoveries = 0;

    F32 sCap = MAX_MULTIPLIER;                  // supersampling allowed
    F32 sCapForSetting = -1.f;                  // the multiplier setting the cap was worked out for
    F32 sBytesPerPixel = -1.f;                  // the main screen targets, per pixel they cover
    F32 sScreenMB = 0.f;                        // what the last allocation took
    F32 sAppliedMultiplier = 1.f;
    F32 sNonLocalAtAllocation = -1.f;           // when supersampling was last allocated
    U32 sBytesBefore = 0;
    U32 sBytesExcluded = 0;                     // shadow maps, probe targets: allocated meanwhile, not per pixel

    // FSVRAMPagingRecoverTextures: the textures in use when a recovery ran, most recently drawn first, moved to fresh
    // storage a slice a frame (LLImageGL::fsRelocate). Held so none is deleted while queued; one only this holds is
    // dropped instead of moved.
    constexpr F64 TEXTURE_BYTES_PER_FRAME = 96.0 * 1024.0 * 1024.0;
    std::deque<LLPointer<LLImageGL>> sTextureQueue;
    U32 sTexturesMoved = 0;
    U32 sTexturesSkipped = 0;
    F64 sTextureBytesMoved = 0.0;
    U32 sTextureFrames = 0;
    LLTimer sTextureTimer;

    F32 toMB(U64 bytes) { return (F32)((F64)bytes / (1024.0 * 1024.0)); }

    bool readVideoMemory(F32& used_mb, F32& budget_mb, F32& non_local_mb)
    {
        static LLCachedControl<bool> use_dxgi(gSavedSettings, "FSTextureUseDXGIVRAM", true);
        if (!use_dxgi || !gViewerWindow || !gViewerWindow->getWindow())
        {
            return false;
        }
        U64 used = 0, budget = 0, non_local = 0;
        if (!gViewerWindow->getWindow()->getVideoMemoryInfo(used, budget, &non_local))
        {
            return false;
        }
        used_mb = toMB(used);
        budget_mb = toMB(budget);
        non_local_mb = toMB(non_local);
        return true;
    }

    // What the texture system keeps free (FSAutoSizeResources' reserve, see LLViewerTexture::updateClass)
    F32 reserveMB()
    {
        const F32 total = (F32)(gGLManager.mVRAMDetected > 0 ? gGLManager.mVRAMDetected : (S32)gGLManager.mVRAM);
        return total > 0.f ? llclamp(total * 0.12f, 1536.f, 3072.f) : 1536.f;
    }

    F32 settingMultiplier()
    {
        const F32 mult = LLPipeline::RenderResolutionMultiplier;
        return mult > 1.f ? llmin(mult, MAX_MULTIPLIER) : 1.f;
    }

    bool canRecreate()
    {
        return gPipeline.isInit() && LLStartUp::getStartupState() >= STATE_STARTED && !FSDynamicResolution::suspended() &&
               gViewerWindow && gViewerWindow->getWindow() && !gViewerWindow->getWindow()->getMinimized();
    }

    // The geometry store's slices in use (MB): what a recovery moves into new chunks
    F32 storeUsedMB()
    {
        return toMB(FSGeometryStore::bytesInUse());
    }

    // Every volume's group rebuilt (as FSPerfGeometryStore's setting change does), which makes its buffers again:
    // out of sealed geometry store chunks into new ones, or stock buffers. The groups marked.
    U32 rebuild_volume_groups()
    {
        U32 groups = 0;
        for (S32 i = 0; i < gObjectList.getNumObjects(); ++i)
        {
            LLViewerObject* objectp = gObjectList.getObject(i);
            if (!objectp || objectp->isDead() || objectp->getPCode() != LL_PCODE_VOLUME)
            {
                continue;
            }
            LLDrawable* drawable = objectp->mDrawable;
            LLSpatialGroup* group = drawable && !drawable->isDead() ? drawable->getSpatialGroup() : nullptr;
            if (group && !group->hasState(LLSpatialGroup::GEOM_DIRTY))
            {
                group->dirtyGeom();
                gPipeline.markRebuild(group);
                ++groups;
            }
        }
        return groups;
    }

    // As a graphics setting change does (handleReleaseGLBufferChanged, the reflection probe settings): every
    // render target, the shadow maps, the probes, and the GPU-driven arenas, which fill again from their buffers.
    // Geometry as FSPerfGeometryStore's setting change does (handleGeometryStoreChanged): every volume's group is
    // rebuilt, which makes its buffers again, now in new chunks, as the old ones are sealed; those go once empty.
    // What isn't rebuilt (avatar bodies, sky, water, trees) moves over as it is rebuilt for its own reasons.
    void recreate(F32 excess_mb, F32 free_mb)
    {
        LLTimer timer;
        gPipeline.mReflectionMapManager.reset();
        gPipeline.mHeroProbeManager.reset();
        gPipeline.releaseGLBuffers();
        gPipeline.releaseShadowBuffers();
        gPipeline.createGLBuffers();
        FSGDDArena::releaseAll();

        U64 sealed_bytes = 0;
        const U32 sealed = FSGeometryStore::sealChunks(sealed_bytes);
        const U32 groups = rebuild_volume_groups();

        // The textures drawn in the last few seconds (LLImageGL::getBoundRecently): the ones a paged out copy slows
        // down. Which of them the OS moved can't be asked of GL, so all of them move; one in video memory already
        // only costs a copy there.
        static LLCachedControl<bool> textures(gSavedSettings, "FSVRAMPagingRecoverTextures", true);
        F64 queued_bytes = 0.0;
        sTextureQueue.clear();
        if (textures)
        {
            std::vector<LLImageGL*> recent;
            for (LLImageGL* img : LLImageGL::sImageList)
            {
                if (img && img->getTexName() && img->getDiscardLevel() >= 0 && img->getBoundRecently())
                {
                    recent.push_back(img);
                }
            }
            std::sort(recent.begin(), recent.end(), [](const LLImageGL* a, const LLImageGL* b) { return a->mLastBindTime > b->mLastBindTime; });
            for (LLImageGL* img : recent)
            {
                sTextureQueue.emplace_back(img);
                queued_bytes += (F64)img->mTextureMemory.value();
            }
            sTexturesMoved = 0;
            sTexturesSkipped = 0;
            sTextureBytesMoved = 0.0;
            sTextureFrames = 0;
            sTextureTimer.reset();
        }

        ++sRecoveries;
        LL_INFOS("FSVRAMPaging") << llformat("Recovery %u: %.0f MB of video memory was paged out to system memory with %.0f MB of the budget free; "
                                             "render targets, shadow maps, reflection probes and vertex arenas recreated in %.0f ms, %u geometry store "
                                             "chunks (%.0f MB) sealed and %u groups rebuilding into new ones, %u textures in use (%.0f MB) to move",
                                             sRecoveries, excess_mb, free_mb, timer.getElapsedTimeF32() * 1000.f, sealed, toMB(sealed_bytes), groups,
                                             (U32)sTextureQueue.size(), queued_bytes / (1024.0 * 1024.0))
                                 << LL_ENDL;
    }

    // A slice of the queued textures, once a frame from applyPending
    void moveTextures()
    {
        if (sTextureQueue.empty() || !canRecreate())
        {
            return;
        }
        ++sTextureFrames;
        F64 bytes = 0.0;
        while (!sTextureQueue.empty() && bytes < TEXTURE_BYTES_PER_FRAME)
        {
            if (FSGLStream::isRecording() && !FSGLStream::reserveTextures(GL_TEXTURE_2D, 1))
            {
                break; // the render thread refills the pool of texture names; the rest go next frame
            }
            LLPointer<LLImageGL> img = sTextureQueue.front();
            sTextureQueue.pop_front();
            const F64 size = (F64)img->mTextureMemory.value();
            if (img->getNumRefs() > 1 && img->fsRelocate()) // this reference aside, still in use
            {
                ++sTexturesMoved;
                sTextureBytesMoved += size;
                bytes += size;
            }
            else
            {
                ++sTexturesSkipped;
            }
        }
        if (sTextureQueue.empty())
        {
            sJudgeAt = llmax(sJudgeAt, LLTimer::getTotalSeconds().value() + 3.0); // the old copies go about a frame later
            LL_INFOS("FSVRAMPaging") << llformat("Recovery %u: %u textures in use (%.0f MB) moved to fresh storage over %u frames in %.1f s; "
                                                 "%u left as they were (no longer used, or a format that can't be copied)",
                                                 sRecoveries, sTexturesMoved, sTextureBytesMoved / (1024.0 * 1024.0), sTextureFrames,
                                                 sTextureTimer.getElapsedTimeF32(), sTexturesSkipped)
                                     << LL_ENDL;
        }
    }

    // While supersampling: video memory filling up or paging steps the cap down a notch
    void guardSupersampling(F64 now, F32 free_mb, F32 non_local_mb)
    {
        static LLCachedControl<bool> guard(gSavedSettings, "FSVRAMSupersampleGuard", true);
        if (!guard || sAppliedMultiplier <= 1.f || now - sLastGuardStep < GUARD_STEP_INTERVAL)
        {
            return;
        }
        const bool full = free_mb < reserveMB() * 0.5f;
        const bool paging = sNonLocalAtAllocation >= 0.f && non_local_mb > sNonLocalAtAllocation + GUARD_PAGING_MB;
        if (!full && !paging)
        {
            return;
        }
        sLastGuardStep = now;
        sCap = llmax(1.f, std::floor((sAppliedMultiplier - CAP_STEP) / CAP_STEP + 0.001f) * CAP_STEP);
        LL_WARNS("FSVRAMPaging") << llformat("Supersampling at %.2fx %s (%.0f MB of the budget free, %.0f MB paged out since it was allocated): "
                                             "stepping down to %.2fx",
                                             sAppliedMultiplier, paging ? "is paging video memory out" : "has filled video memory", free_mb,
                                             llmax(0.f, non_local_mb - sNonLocalAtAllocation), sCap)
                                 << LL_ENDL;
        gResizeScreenTexture = true;
    }
}

// static
F32 FSVRAMPaging::multiplierCap()
{
    // A new multiplier setting starts from it again
    const F32 setting = settingMultiplier();
    if (setting != sCapForSetting)
    {
        sCapForSetting = setting;
        sCap = MAX_MULTIPLIER;
    }
    return sCap;
}

// static
void FSVRAMPaging::beforeScreenAllocation(U32 res_x, U32 res_y, F32 requested_multiplier)
{
    sBytesBefore = LLRenderTarget::sBytesAllocated;
    sBytesExcluded = 0;

    static LLCachedControl<bool> guard(gSavedSettings, "FSVRAMSupersampleGuard", true);
    F32 used_mb = 0.f, budget_mb = 0.f, non_local_mb = 0.f;
    if (!guard || requested_multiplier <= 1.f || res_x == 0 || res_y == 0 || !readVideoMemory(used_mb, budget_mb, non_local_mb))
    {
        return;
    }

    // The screen targets were released by the caller (resizeScreenTexture, releaseGLBuffers), so what is in use
    // now is everything else. Textures above a floor count partly as room: the bias shrinks them to make it.
    const F32 bytes_per_pixel = sBytesPerPixel > 0.f ? sBytesPerPixel : DEFAULT_BYTES_PER_PIXEL;
    const F32 one_x_mb = bytes_per_pixel * (F32)res_x * (F32)res_y / (1024.f * 1024.f);
    const F32 texture_mb = toMB(LLImageGL::getTextureBytesAllocated());
    const F32 room_mb = budget_mb - reserveMB() - used_mb + TEXTURE_RECLAIM * llmax(0.f, texture_mb - TEXTURE_FLOOR_MB);
    F32 allowed = one_x_mb > 0.f && room_mb > one_x_mb ? std::sqrt(room_mb / one_x_mb) : 1.f;
    allowed = llclamp(std::floor(allowed / 0.05f) * 0.05f, 1.f, MAX_MULTIPLIER);
    multiplierCap(); // picks up a changed setting first
    if (allowed < requested_multiplier && allowed < sCap)
    {
        sCap = allowed;
        LL_WARNS("FSVRAMPaging") << llformat("Supersampling capped at %.2fx instead of %.2fx: the screen targets would take about %.0f MB "
                                             "(%.0f bytes a pixel), with %.0f MB of %.0f MB used and %.0f MB of textures",
                                             allowed, requested_multiplier, one_x_mb * requested_multiplier * requested_multiplier,
                                             bytes_per_pixel, used_mb, budget_mb, texture_mb)
                                 << LL_ENDL;
    }
}

// static
void FSVRAMPaging::excludeFromScreen(U32 bytes)
{
    if (bytes < 0x80000000u) // a resized target's release outweighing its allocation wraps; nothing to leave out then
    {
        sBytesExcluded += bytes;
    }
}

// static
void FSVRAMPaging::afterScreenAllocation(U32 target_x, U32 target_y, F32 applied_multiplier)
{
    sAppliedMultiplier = applied_multiplier;
    const U32 total = LLRenderTarget::sBytesAllocated - sBytesBefore; // wraps safely
    const U32 bytes = total > sBytesExcluded && total < 0x80000000u ? total - sBytesExcluded : 0; // a net release measures nothing
    const F32 pixels = (F32)target_x * (F32)target_y;
    if (pixels > 0.f && bytes > 0)
    {
        sScreenMB = FORMAT_FACTOR * toMB(bytes);
        sBytesPerPixel = FORMAT_FACTOR * (F32)bytes / pixels;
    }
    F32 used_mb = 0.f, budget_mb = 0.f, non_local_mb = 0.f;
    sNonLocalAtAllocation = applied_multiplier > 1.f && readVideoMemory(used_mb, budget_mb, non_local_mb) ? non_local_mb : -1.f;
}

// static
void FSVRAMPaging::tick()
{
    // A geometry store chunk the driver gave no storage was sealed: what was placed in it draws nothing until rebuilt
    if (const U32 failed = FSGeometryStore::takeFailedChunks())
    {
        const U32 groups = rebuild_volume_groups();
        LL_WARNS("FSVRAMPaging") << failed << " geometry store chunk(s) got no video memory; " << groups << " groups rebuilding" << LL_ENDL;
    }

    const F64 now = LLTimer::getTotalSeconds().value();
    if (now < sNextCheck)
    {
        return;
    }
    sNextCheck = now + CHECK_INTERVAL;

    // From login on: the upload rings and staging the floor is made of exist by then
    F32 used_mb = 0.f, budget_mb = 0.f, non_local_mb = 0.f;
    if (LLStartUp::getStartupState() < STATE_STARTED || !readVideoMemory(used_mb, budget_mb, non_local_mb) || budget_mb <= 0.f)
    {
        return;
    }
    if (sBaselineMB < 0.f || non_local_mb < sBaselineMB)
    {
        sBaselineMB = non_local_mb;
    }
    const F32 free_mb = llmax(0.f, budget_mb - used_mb);
    const F32 excess_mb = llmax(0.f, non_local_mb - sBaselineMB);

    static LLCachedControl<S32> recover_mb_setting(gSavedSettings, "FSVRAMPagingRecoverMB", 256);
    const F32 recover_mb = (F32)llmax(32, (S32)recover_mb_setting);

    if (now >= sNextLog || (excess_mb >= recover_mb && now >= sNextPagedLog))
    {
        sNextLog = now + LOG_INTERVAL;
        sNextPagedLog = now + PAGED_LOG_INTERVAL;
        LL_INFOS("FSVRAMPaging") << llformat("Video memory %.0f of %.0f MB budget; in system memory for the GPU %.0f MB (lowest this session %.0f MB, "
                                             "%.0f MB above it); screen targets about %.0f MB at %.2fx; %u recoveries",
                                             used_mb, budget_mb, non_local_mb, sBaselineMB, excess_mb, sScreenMB, sAppliedMultiplier, sRecoveries)
                                 << LL_ENDL;
    }

    guardSupersampling(now, free_mb, non_local_mb);

    // A recovery waiting to be judged: what it didn't bring down is not ours to move
    if (sJudgeAt >= 0.0)
    {
        if (now < sJudgeAt || !sTextureQueue.empty())
        {
            return;
        }
        sJudgeAt = -1.0;
        const F32 recovered = sExcessBefore - excess_mb;
        if (recovered < sExcessBefore * 0.25f)
        {
            sHoldoff = llmin(sHoldoff * 2.0, MAX_HOLDOFF);
            sBaselineMB = non_local_mb;
            LL_INFOS("FSVRAMPaging") << llformat("Recovery %u brought what is paged out from %.0f to %.0f MB: the rest is something it doesn't "
                                                 "recreate (textures, buffers held elsewhere); counted as the new floor, next recovery no sooner than %.0f s",
                                                 sRecoveries, sExcessBefore, excess_mb, sHoldoff)
                                     << LL_ENDL;
        }
        else
        {
            sHoldoff = MIN_HOLDOFF;
            LL_INFOS("FSVRAMPaging") << llformat("Recovery %u brought what is paged out from %.0f to %.0f MB", sRecoveries, sExcessBefore, excess_mb)
                                     << LL_ENDL;
        }
        sNextRecovery = now + sHoldoff;
        sPagedSince = -1.0;
        return;
    }

    static LLCachedControl<bool> recovery(gSavedSettings, "FSVRAMPagingRecovery", true);
    if (excess_mb < recover_mb)
    {
        sPagedSince = -1.0;
        return;
    }
    if (sPagedSince < 0.0)
    {
        sPagedSince = now;
    }
    if (!recovery || now - sPagedSince < PAGED_SUSTAIN || now < sNextRecovery || !canRecreate())
    {
        return;
    }
    // Room for what comes back and for the geometry while it sits in both the old chunks and the new
    if (free_mb < excess_mb + storeUsedMB() + ROOM_MARGIN_MB)
    {
        return; // it would only be paged out again; the texture bias makes room
    }

    sPendingExcess = excess_mb;
    sPendingFree = free_mb;
    sNextCheck = now + 0.1; // judged after applyPending ran (sJudgeAt)
}

// static
void FSVRAMPaging::applyPending()
{
    moveTextures();
    if (sPendingExcess <= 0.f)
    {
        return;
    }
    const F32 excess_mb = sPendingExcess;
    sPendingExcess = 0.f;
    if (!canRecreate())
    {
        return; // tick() decides again
    }
    recreate(excess_mb, sPendingFree);
    sExcessBefore = excess_mb;
    sJudgeAt = LLTimer::getTotalSeconds().value() + SETTLE_SECONDS;
}
