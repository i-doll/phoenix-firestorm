/**
 * @file llreflectionmapmanager.cpp
 * @brief LLReflectionMapManager class implementation
 *
 * $LicenseInfo:firstyear=2022&license=viewerlgpl$
 * Second Life Viewer Source Code
 * Copyright (C) 2022, Linden Research, Inc.
 *
 * Alchemy Viewer Source Code
 * Copyright © 2026, Rye <rye@alchemyviewer.org>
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

#include "llreflectionmapmanager.h"

#include <vector>

#include "llviewercamera.h"
#include "llspatialpartition.h"
#include "llviewerregion.h"
#include "pipeline.h"
#include "llviewershadermgr.h"
#include "llviewercontrol.h"
#include "llenvironment.h"
#include "llstartup.h"
#include "llviewermenufile.h"
#include "llnotificationsutil.h"
// <FS:Trish>
#include "llappviewer.h"
#include "lltexturefetch.h"
// </FS:Trish>

#if LL_WINDOWS
#pragma warning (push)
#pragma warning (disable : 4702) // compiler complains unreachable code
#endif
#define TINYEXR_USE_MINIZ 0
#include "zlib.h"
#define TINYEXR_IMPLEMENTATION
#include "tinyexr/tinyexr.h"
#if LL_WINDOWS
#pragma warning (pop)
#endif
#include "fsrender/budget/fslighterwhilemoving.h" // <FS:Trish/> FSRenderMovingProbeHold
#include "fsrender/lighting/fsprobeblend.h" // <FS:Trish/> FSRenderProbeRefreshBlend
#include "fsrender/lighting/fsproberelight.h" // <FS:Trish/> FSPerfProbeRelight
#include "fsrender/lighting/fsreflectionmapmanager.h" // <FS:Trish/> fork helpers and state

LLPointer<LLImageGL> gEXRImage;

void load_exr(const std::string& filename)
{
    // reset reflection maps when previewing a new HDRI
    gPipeline.mReflectionMapManager.reset();
    gPipeline.mReflectionMapManager.initReflectionMaps();

    float* out; // width * height * RGBA
    int width;
    int height;
    const char* err = NULL; // or nullptr in C++11

    int ret =  LoadEXRWithLayer(&out, &width, &height, filename.c_str(), /* layername */ nullptr, &err);
    if (ret == TINYEXR_SUCCESS)
    {
        U32 texName = 0;
        LLImageGL::generateTextures(1, &texName);

        gEXRImage = new LLImageGL(texName, 4, GL_TEXTURE_2D, GL_RGB16F, GL_RGB16F, GL_FLOAT, LLTexUnit::TAM_CLAMP);
        gEXRImage->setHasMipMaps(true);
        gEXRImage->setUseMipMaps(true);
        gEXRImage->setFilteringOption(LLTexUnit::TFO_TRILINEAR);

        gGL.getTexUnit(0)->bind(gEXRImage);

        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB16F, width, height, 0, GL_RGBA, GL_FLOAT, out);
        LLImageGLMemory::alloc_tex_image(width, height, GL_RGB16F, 1);

        free(out); // release memory of image data

        glGenerateMipmap(GL_TEXTURE_2D);

        gGL.getTexUnit(0)->unbind(LLTexUnit::TT_TEXTURE);

    }
    else
    {
        LLSD notif_args;
        notif_args["WHAT"] = filename;
        notif_args["REASON"] = "Unknown";
        if (err)
        {
            notif_args["REASON"] = std::string(err);
            FreeEXRErrorMessage(err); // release memory of error message.
        }
        LLNotificationsUtil::add("CannotLoad", notif_args);
    }
}

void hdri_preview()
{
    LLFilePickerReplyThread::startPicker(
        [](const std::vector<std::string>& filenames, LLFilePicker::ELoadFilter load_filter, LLFilePicker::ESaveFilter save_filter)
        {
            if (LLAppViewer::instance()->quitRequested())
            {
                return;
            }
            if (filenames.size() > 0)
            {
                load_exr(filenames[0]);
            }
        },
        LLFilePicker::FFLOAD_HDRI,
        true);
}

extern bool gCubeSnapshot;
extern bool gTeleportDisplay;

static U32 sUpdateCount = 0;

// get the next highest power of two of v (or v if v is already a power of two)
//defined in llvertexbuffer.cpp
extern U32 nhpo2(U32 v);

static void touch_default_probe(LLReflectionMap* probe)
{
    if (LLViewerCamera::getInstance())
    {
        LLVector3 origin = LLViewerCamera::getInstance()->getOrigin();
        origin.mV[2] += 64.f;

        probe->mOrigin.load3(origin.mV);
    }
}

LLReflectionMapManager::LLReflectionMapManager()
{
    mDynamicProbeCount = LL_MAX_REFLECTION_PROBE_COUNT;
    initCubeFree();
}

void LLReflectionMapManager::initCubeFree()
{
    // start at 1 because index 0 is reserved for mDefaultProbe
    for (U32 i = 1; i < mDynamicProbeCount; ++i)
    {
        mCubeFree.push_back(i);
    }
}

// <FS:Trish> Reflections: Fuse probe walks, gate the hero probe and hoist radiance prefilter setup
// Order probes for the cube-slot handout below: placed probes first, then by distance.
//
// This order decides which probes exist in VRAM at all, so it is where artist intent has to be
// honoured. Distance alone did the opposite: mDistance is (distance to origin - radius), so a
// large influence volume reads as nearer than a small one the camera is equally far inside --
// an automatic probe covering a 16m octree node has a radius of about 13.9, and a manual probe
// on a 2m prim standing in the same spot has 1. The placed probe lost the slot every time.
//
// A probe's radius is not a statement about its importance when the octree chose it and is
// exactly that when a person did, so priority leads and distance orders within each group.
// Automatic probes are a fallback for space nobody placed a probe in; they should be what gives
// when there is not enough room for everything.
// </FS:Trish>

struct CompareProbeDistance
{
    // <FS:Trish> Reflections: Guard probe sampling and SSR tracing against NaN and index overflow
    //LLReflectionMap* mDefaultProbe;
//
    //bool operator()(const LLPointer<LLReflectionMap>& lhs, const LLPointer<LLReflectionMap>& rhs)
    bool operator()(const LLPointer<LLReflectionMap>& lhs, const LLPointer<LLReflectionMap>& rhs) const
    // </FS:Trish>
    {
        // <FS:Trish> Reflections: Guard probe sampling and SSR tracing against NaN and index overflow
        if (lhs->mPriority != rhs->mPriority)
        {
            return lhs->mPriority > rhs->mPriority;
        }
        // </FS:Trish>

        // <FS:Trish> Within each kind, probes in view first: in a wide view more probes are on screen than there
        // are slots, and the ones behind the camera were keeping slots that visible ones went without.
        // By recently in view, not in view this frame: going by this frame made every turn of the camera take
        // the slots of the probes behind it (their maps thrown away) for the ones coming into view, each then
        // captured anew at several cube faces a frame, and again on turning back, which tanked the frame rate
        // while camming around.
        //if (lhs->mInView != rhs->mInView)
        //{
        //    return lhs->mInView;
        //}
        if (lhs->mFSRecentlyInView != rhs->mFSRecentlyInView)
        {
            return lhs->mFSRecentlyInView;
        }
        // </FS:Trish>

        return lhs->mDistance < rhs->mDistance;
    }
};

static F32 update_score(LLReflectionMap* p)
{
    // <FS:Trish>
    if (sImportancePriority)
    {
        return (gFrameTimeSeconds - p->mLastUpdateTime) * update_importance(p);
    }
    // </FS:Trish>
    return gFrameTimeSeconds - p->mLastUpdateTime  - p->mDistance*0.1f;
}

// return true if a is higher priority for an update than b
static bool check_priority(LLReflectionMap* a, LLReflectionMap* b)
{
    if (a->mCubeIndex == -1)
    { // not a candidate for updating
        return false;
    }
    else if (b->mCubeIndex == -1)
    { // b is not a candidate for updating, a is higher priority by default
        return true;
    }
    else if (!a->mComplete && !b->mComplete)
    // <FS:Trish> Reflections: Guard probe sampling and SSR tracing against NaN and index overflow
    //{ //neither probe is complete, use distance
    { //neither probe is complete, generate the placed one first, then use distance
    // </FS:Trish>
        // <FS:Trish> A missing probe on screen is filled before one off screen
        if (a->mInView != b->mInView)
        {
            return a->mInView;
        }
        // </FS:Trish>
        // <FS:Trish> Reflections: Guard probe sampling and SSR tracing against NaN and index overflow
        if (a->mPriority != b->mPriority)
        {
            return a->mPriority > b->mPriority;
        }
        // </FS:Trish>
        return a->mDistance < b->mDistance;
    }
    else if (a->mComplete && b->mComplete)
    { //both probes are complete, use update_score metric
        return update_score(a) > update_score(b);
    }

    // a or b is not complete,
    // <FS:Trish> Attempt to make proves less flaky from culling
    //if (sUpdateCount % 3 == 0)
    // </FS:Trish>
    if (!sMissingInView && sUpdateCount % 3 == 0) // <FS:Trish/> not while a probe on screen has no map yet
    { // every third update, allow complete probes to cut in line in front of non-complete probes to avoid spammy probe generators from deadlocking scheduler (SL-20258))
        return !b->mComplete;
    }

    // prioritize incomplete probe
    return b->mComplete;
}

// helper class to seed octree with probes
void LLReflectionMapManager::update()
{
    // <FS:Trish> Reflections: Guard probe sampling and SSR tracing against NaN and index overflow
    //if (!LLPipeline::sReflectionProbesEnabled || gTeleportDisplay || LLStartUp::getStartupState() < STATE_STARTED)
    if (!LLPipeline::sReflectionProbesEnabled || gTeleportDisplay || LLStartUp::getStartupState() < STATE_PRECACHE)
    // </FS:Trish>
    {
        return;
    }

    LL_PROFILE_ZONE_SCOPED_CATEGORY_DISPLAY;
    LL_PROFILE_GPU_ZONE("reflection manager update");
    llassert(!gCubeSnapshot); // assert a snapshot is not in progress
    if (LLAppViewer::instance()->logoutRequestSent())
    {
        return;
    }

    if (mPaused && gFrameTimeSeconds > mResumeTime)
    {
        resume();
    }

    mResetFade = llmin((F32)(mResetFade + gFrameIntervalSeconds * 2.f), 1.f);

    {
        U32 probe_count_temp = mDynamicProbeCount;
        if (mRenderReflectionProbeDynamicAllocation > -1)
        {
            // <FS:Trish> Reflections: Guard probe sampling and SSR tracing against NaN and index overflow
            //if (LLPipeline::sReflectionProbeLevel == (S32)LLReflectionMap::ProbeLevel::NONE)// <FS:Beq/> No longer required use the pipeline cached version instead
            if (mRenderReflectionProbeLevel == 0)
            // </FS:Trish>
            {
                mDynamicProbeCount = 1;
            }
            // <FS:Trish> Reflections: Guard probe sampling and SSR tracing against NaN and index overflow
            //else if (LLPipeline::sReflectionProbeLevel == (S32)LLReflectionMap::ProbeLevel::MANUAL_ONLY)// <FS:Beq/> No longer required use the pipeline cached version instead
            else if (mRenderReflectionProbeLevel == 1)
            // </FS:Trish>
            {
                mDynamicProbeCount = (U32)mProbes.size();
            }
            // <FS:Trish> Reflections: Guard probe sampling and SSR tracing against NaN and index overflow
            //else if (LLPipeline::sReflectionProbeLevel == (S32)LLReflectionMap::ProbeLevel::MANUAL_AND_TERRAIN)// <FS:Beq/> No longer required use the pipeline cached version instead
            else if (mRenderReflectionProbeLevel == 2)
            // </FS:Trish>
            {
                mDynamicProbeCount = llmax((U32)mProbes.size(), 128);
            }
            else
            {
                mDynamicProbeCount = 256;
            }

            if (mRenderReflectionProbeDynamicAllocation > 1)
            {
                // Round mDynamicProbeCount to the nearest increment of 16
                mDynamicProbeCount = ((mDynamicProbeCount + mRenderReflectionProbeDynamicAllocation / 2) / mRenderReflectionProbeDynamicAllocation) * 16;
                mDynamicProbeCount = llclamp(mDynamicProbeCount, 1, mRenderReflectionProbeCount);
            }
            else
            {
                mDynamicProbeCount = llclamp(mDynamicProbeCount + mRenderReflectionProbeDynamicAllocation, 1, mRenderReflectionProbeCount);
            }
        }
        else
        {
            mDynamicProbeCount = mRenderReflectionProbeCount;
        }

        mDynamicProbeCount = llmin(mDynamicProbeCount, LL_MAX_REFLECTION_PROBE_COUNT);

        if (mDynamicProbeCount != probe_count_temp)
            mResetFade = 1.f;
    }

    initReflectionMaps();

    static LLCachedControl<bool> render_hdr(gSavedSettings, "RenderHDREnabled", true);

    if (!mRenderTarget.isComplete())
    {
        U32 color_fmt = render_hdr ? GL_R11F_G11F_B10F : GL_RGB8;
        U32 targetRes = mProbeResolution * 4; // super sample
        mRenderTarget.allocate(targetRes, targetRes, color_fmt, true);
    }

    if (mMipChain.empty())
    {
        U32 res = mProbeResolution;
        U32 count = (U32)(log2((F32)res) + 0.5f);

        mMipChain.resize(count);
        for (U32 i = 0; i < count; ++i)
        {
            mMipChain[i].allocate(res, res, render_hdr ? GL_R11F_G11F_B10F : GL_RGB8);
            res /= 2;
        }
    }

    FSProbeBlend::step(*this); // <FS:Trish/> FSRenderProbeRefreshBlend: running refresh blends
    FSProbeRelight::frameUpdate(); // <FS:Trish/> FSPerfProbeRelight: storage budget and log

    llassert(mProbes[0] == mDefaultProbe);

    LLVector4a camera_pos;
    camera_pos.load3(LLViewerCamera::instance().getOrigin().mV);

    // process kill list
    for (auto& probe : mKillList)
    {
        auto const & iter = std::find(mProbes.begin(), mProbes.end(), probe);
        if (iter != mProbes.end())
        {
            deleteProbe((U32)(iter - mProbes.begin()));
        }
    }

    mKillList.clear();

    // process create list
    for (auto& probe : mCreateList)
    {
        mProbes.push_back(probe);
    }

    mCreateList.clear();

    if (mProbes.empty())
    {
        return;
    }


    updateInvalidationAndCullLog(); // <FS:Trish/> sky change (see invalidate()) and ProbeCull summary

    const auto [skip_unchanged, fs_max_stale, fs_reuse_irradiance, fs_slow_sky] = fsSchedulingOptions(); // <FS:Trish/> scheduling options (fsreflectionmapmanager.cpp)

    bool did_update = false;
    // <FS:Trish> FSRenderMovingProbeHold: while it holds, complete probes aren't candidates at all, so the update
    // goes to a probe that has no map yet (one the walk brought into range) instead of to nothing
    const bool fs_probe_hold = FSMoving::probeHold();
    // </FS:Trish>

    bool realtime = mRenderReflectionProbeDetail >= (S32)LLReflectionMapManager::DetailLevel::REALTIME;

    LLReflectionMap* closestDynamic = nullptr;

    LLReflectionMap* oldestProbe = nullptr;
    LLReflectionMap* oldestOccluded = nullptr;

    if (mUpdatingProbe != nullptr)
    {
        did_update = true;
        // <FS:Trish> Refreshes of complete probes may go slower (fsreflectionmapmanager.cpp)
        //doProbeUpdate();
        fsContinueProbeUpdate();
        // </FS:Trish>
    }

    updateProbeVisibility(camera_pos); // <FS:Trish/> occlusion reset, manual probe eclipses, probe distances and in-view state

    // <FS:Trish> Reflections: Guard probe sampling and SSR tracing against NaN and index overflow
    //// update distance to camera for all probes
    // </FS:Trish>
    std::sort(mProbes.begin()+1, mProbes.end(), CompareProbeDistance());
    llassert(mProbes[0] == mDefaultProbe);
    llassert(mProbes[0]->mCubeArray == mTexture);
    llassert(mProbes[0]->mCubeIndex == 0);

    // make sure we're assigning cube slots to the closest probes

    // <FS:Trish> Reflections: Guard probe sampling and SSR tracing against NaN and index overflow
    //// first free any cube indices for distant probes
    //for (U32 i = mReflectionProbeCount; i < mProbes.size(); ++i)
    // first free any cube indices for distant probes, and for probes that can no longer affect
    // anything. The second case was unreachable before: relevance had no bearing on the sort, so
    // an irrelevant probe near the camera sat inside the budget and held its slot indefinitely,
    // while still being complete enough for getReflectionMaps to keep handing it to the shader.
    // Index 0 is the default probe and is never released.
    //
    // </FS:Trish>
    // <FS:Trish> In our world we can blow budgets, only evict a probe once another needs a slot while over budget.
    const U32 release_limit = mReflectionProbeCount + llmax(4U, mReflectionProbeCount / 8);
    // </FS:Trish>
    // <FS:Trish> Reflections: Guard probe sampling and SSR tracing against NaN and index overflow
    for (U32 i = 1; i < mProbes.size(); ++i)
    // </FS:Trish>
    {
        LLReflectionMap* probe = mProbes[i];
        llassert(probe != nullptr);

        // <FS:Trish> Reflections: Fuse probe walks, gate the hero probe and hoist radiance prefilter setup
        //if (probe && probe->mCubeIndex != -1 && mUpdatingProbe != probe)
        // </FS:Trish>
        // <FS:Trish>
        //if (probe && probe->mCubeIndex != -1 && mUpdatingProbe != probe &&
        //    (i >= mReflectionProbeCount || !probe->isRelevant()))
        if (probe && probe->mCubeIndex != -1 && mUpdatingProbe != probe &&
            (i >= release_limit || !probe->isRelevant()))
        { // free this index
            // <FS:Trish> Reflections: Fuse probe walks, gate the hero probe and hoist radiance prefilter setup
            //mCubeFree.push_back(probe->mCubeIndex);
//
            //probe->mCubeArray = nullptr;
            //probe->mCubeIndex = -1;
            //probe->mComplete = false;
            //probe->mFadeIn = 0;
            // </FS:Trish>
            releaseCubeIndex(probe, probe->isRelevant() ? "slot released (far past budget)" : "slot released (no longer relevant)");
        }
        // </FS:Trish>
    }

    // next distribute the free indices
    U32 count = llmin(mReflectionProbeCount, (U32)mProbes.size());

    // <FS:Trish> Only a probe clearly inside the budget takes a slot from another. Without the band, two
    // probes either side of the last place traded the slot every time walking swapped their distances, and
    // each lost its capture before it was finished.
    const U32 evict_margin = llmin(16U, count / 8);
    // </FS:Trish>

    // <FS:Trish> Reflections: Fuse probe walks, gate the hero probe and hoist radiance prefilter setup
    //for (U32 i = 1; i < count && !mCubeFree.empty(); ++i)
    // </FS:Trish>
    for (U32 i = 1; i < count; ++i) // <FS:Trish/> evictCubeIndex can make room
    {
        // find the closest probe that needs a cube index
        LLReflectionMap* probe = mProbes[i];

        // <FS:Trish> Reflections: Guard probe sampling and SSR tracing against NaN and index overflow
        //if (probe->mCubeIndex == -1)
        // Relevance checked here as well as in the release pass above. When there are fewer
        // probes than slots every probe is inside the budget, so without this an irrelevant one
        // would be handed a slot and have it taken back on the next frame, forever.
        if (probe->mCubeIndex == -1 && probe->isRelevant())
        // </FS:Trish>
        {
            // <FS:Trish>
            //S32 idx = allocateCubeIndex();
            //llassert(idx > 0); //if we're still in this loop, mCubeFree should not be empty and allocateCubeIndex should be returning good indices
            //probe->mCubeArray = mTexture;
            //probe->mCubeIndex = idx;
            if (mCubeFree.empty() && (i + evict_margin >= count || !evictCubeIndex(count)))
            {
                break;
            }
            assignCubeIndex(probe);
            // </FS:Trish>
        }
    }

    // <FS:Trish> Reflections: Guard probe sampling and SSR tracing against NaN and index overflow
    //mResetFade = llmin((F32)(mResetFade + gFrameIntervalSeconds * 2.f), 1.f);
    // </FS:Trish>
    fsUpdateMissingInView(); // <FS:Trish/> is a probe on screen waiting for its first map?

    for (unsigned int i = 0; i < mProbes.size(); ++i)
    {
        LLReflectionMap* probe = mProbes[i];
        if (probe->getNumRefs() == 1)
        { // no references held outside manager, delete this probe
            if (fsOrphanGrace(probe)) { continue; } // <FS:Trish/> ...unless it is an automatic probe whose octree group was just torn
            deleteProbe(i);
            --i;
            continue;
        }

        if (probe != mDefaultProbe &&
            (!probe->isRelevant() || mPaused))
        { // skip irrelevant probes (or all non-default probes if paused)
            continue;
        }

        // <FS:Trish> Reflections: Guard probe sampling and SSR tracing against NaN and index overflow
        //LLVector4a d;
//
        //if (probe != mDefaultProbe)
        //{
            //if (probe->mViewerObject) //make sure probes track the viewer objects they are attached to
            //{
                //probe->mOrigin.load3(probe->mViewerObject->getPositionAgent().mV);
            //}
            //d.setSub(camera_pos, probe->mOrigin);
            //probe->mDistance = d.getLength3().getF32() - probe->mRadius;
        //}
        //else if (probe->mComplete)
        //{
            //// make default probe have a distance of 64m for the purposes of prioritization (if it's already been generated once)
            //probe->mDistance = 64.f;
        //}
        //else
        //{
            //probe->mDistance = -4096.f; //boost priority of default probe when it's not complete
        //}
//
        // </FS:Trish>
        if (probe->mComplete)
        {
            probe->autoAdjustOrigin();
            probe->mFadeIn = llmin((F32) (probe->mFadeIn + gFrameIntervalSeconds), 1.f);
            fsRefreshStaleNeighbors(probe); // <FS:Trish/> rebuild a drifted neighbour graph
        }
        if (probe->mOccluded && probe->mComplete)
        {
            if (oldestOccluded == nullptr)
            {
                oldestOccluded = probe;
            }
            else if (probe->mLastUpdateTime < oldestOccluded->mLastUpdateTime)
            {
                oldestOccluded = probe;
            }
        }
        else
        {
            const bool recently_refreshed = fs_recently_refreshed(probe); // <FS:Trish/> RenderReflectionProbeMinRefresh (fsreflectionmapmanager.cpp)
            if (!did_update &&
                i < mReflectionProbeCount &&
                !probe->mOrphaned && // <FS:Trish/>
                !recently_refreshed && // <FS:Trish/>
                !(skip_unchanged && probe->mLastUpdateTime > 0.f && isProbeUnchanged(probe, fs_max_stale)) && // <FS:Trish/>
                !(fs_probe_hold && probe->mComplete && probe->mLastUpdateTime > 0.f) && // <FS:Trish/> FSRenderMovingProbeHold
                (oldestProbe == nullptr ||
                    check_priority(probe, oldestProbe)))
            {
               oldestProbe = probe;
            }
        }

        if (realtime &&
            closestDynamic == nullptr &&
            probe->mCubeIndex != -1 &&
            probe->getIsDynamic())
        {
            closestDynamic = probe;
        }

        // <FS:Trish> Reflections: Guard probe sampling and SSR tracing against NaN and index overflow
        //// <FS:Beq> This code is no longer required and this update loop should self-cleanse
        //// However: There appears to be something that causes the reference count to be 2 for some probes that should no longer be in use.
        //// if (mRenderReflectionProbeLevel == 0)
        //// {
        ////     // only update default probe when coverage is set to none
        ////     llassert(probe == mDefaultProbe);
        ////     break;
        //// }
        //// </FS:Beq>
        if (mRenderReflectionProbeLevel == 0)
        {
            // only update default probe when coverage is set to none
            llassert(probe == mDefaultProbe);
            break;
        }
        // </FS:Trish>
    }

    // <FS:Trish> Spread the realtime probe's faces over several frames
    static LLCachedControl<U32> fs_rt_faces(gSavedSettings, "FSPerfProbeRealtimeFacesPerFrame", 6);
    if (realtime && closestDynamic != nullptr && fs_rt_faces < 6)
    {
        updateRealtimeProbeSpread(closestDynamic, fs_rt_faces);
    }
    else
    // </FS:Trish>
    if (realtime && closestDynamic != nullptr)
    {
        LL_PROFILE_ZONE_NAMED_CATEGORY_DISPLAY("rmmu - realtime");
        // update the closest dynamic probe realtime
        // should do a full irradiance pass on "odd" frames and a radiance pass on "even" frames
        closestDynamic->autoAdjustOrigin();

        // store and override the value of "isRadiancePass" -- parts of the render pipe rely on "isRadiancePass" to set
        // lighting values etc
        bool radiance_pass = isRadiancePass();
        mRadiancePass = mRealtimeRadiancePass;
        for (U32 i = 0; i < 6; ++i)
        {
            updateProbeFace(closestDynamic, i);
        }
        mRealtimeRadiancePass = !mRealtimeRadiancePass;

        // restore "isRadiancePass"
        mRadiancePass = radiance_pass;
    }

    static LLCachedControl<F32> sUpdatePeriod(gSavedSettings, "RenderDefaultProbeUpdatePeriod", 2.f);
    if ((gFrameTimeSeconds - mDefaultProbe->mLastUpdateTime) < sUpdatePeriod)
    {
        // <FS:Trish> Reflections: Guard probe sampling and SSR tracing against NaN and index overflow
        //if (LLPipeline::sReflectionProbeLevel == (S32)LLReflectionMap::ProbeLevel::NONE) // <FS:Beq/> No longer required use the pipeline cached version instead
        if (mRenderReflectionProbeLevel == 0)
        // </FS:Trish>
        { // when probes are disabled don't update the default probe more often than the prescribed update period
            oldestProbe = nullptr;
        }
    }
    // <FS:Trish> Reflections: Guard probe sampling and SSR tracing against NaN and index overflow
    //else if (LLPipeline::sReflectionProbeLevel > (S32)LLReflectionMap::ProbeLevel::NONE) // <FS:Beq/> No longer required use the pipeline cached version instead
    else if (mRenderReflectionProbeLevel > 0)
    // </FS:Trish>
    { // when probes are enabled don't update the default probe less often than the prescribed update period
      // <FS:Trish> FSPerfProbeSlowSky, FSRenderMovingProbeHold: the sky probe may wait (fsreflectionmapmanager.cpp)
      //oldestProbe = mDefaultProbe;
      fsPickSkyProbe(oldestProbe, fs_slow_sky, fs_probe_hold);
      // </FS:Trish>
    }

    fsFinalizeOldestProbe(oldestProbe, did_update, fs_probe_hold); // <FS:Trish/> default probe first, FSRenderMovingProbeHold

    // switch to updating the next oldest probe
    if (!did_update && oldestProbe != nullptr)
    {
        LLReflectionMap* probe = oldestProbe;
        llassert(probe->mCubeIndex != -1);

        probe->autoAdjustOrigin();

        sUpdateCount++;
        mFSUrgentProbeUpdate = (probe->mLastUpdateTime <= 0.f); // <FS:Trish/> sky invalidation
        mUpdatingProbe = probe;
        // <FS:Trish> Remember what the world looked like when this capture started (fsreflectionmapmanager.cpp)
        fsBeginProbeCapture(probe, fs_reuse_irradiance);
        //doProbeUpdate();
        fsRunProbeFaces(); // FSRenderProbeNewFacesPerFrame
        // </FS:Trish>
    }

    if (oldestOccluded)
    {
        // as far as this occluded probe is concerned, an origin/radius update is as good as a full update
        oldestOccluded->autoAdjustOrigin();
        if (oldestOccluded->mLastUpdateTime > 0.f) // <FS:Trish/> preserve sky invalidation until recaptured
            // <FS:Trish> Fix reflection probe refresh lighting
        //oldestOccluded->mLastUpdateTime = gFrameTimeSeconds;
            oldestOccluded->mLastUpdateTime = gFrameTimeSeconds;
            // </FS:Trish>
    }
}

void LLReflectionMapManager::refreshSettings()
{
    mRenderReflectionProbeDetail = gSavedSettings.getS32("RenderReflectionProbeDetail");
    // <FS:Trish> Reflections: Guard probe sampling and SSR tracing against NaN and index overflow
    ////mRenderReflectionProbeLevel = gSavedSettings.getS32("RenderReflectionProbeLevel"); // <FS:Beq/> No longer required use the pipeline cached version instead
    mRenderReflectionProbeLevel = gSavedSettings.getS32("RenderReflectionProbeLevel");
    // </FS:Trish>
    mRenderReflectionProbeCount = gSavedSettings.getU32("RenderReflectionProbeCount");
    mRenderReflectionProbeDynamicAllocation = gSavedSettings.getS32("RenderReflectionProbeDynamicAllocation");
    cleanupQueryPool();
}

LLReflectionMap* LLReflectionMapManager::addProbe(LLSpatialGroup* group)
{
    if (gGLManager.mGLVersion < 4.05f || !LLPipeline::sReflectionProbesEnabled)
    {
        return nullptr;
    }

    LLReflectionMap* probe = new LLReflectionMap();
    probe->mGroup = group;

    if (mDefaultProbe.isNull())
    {  //safety check to make sure default probe is always first probe added
        mDefaultProbe = new LLReflectionMap();
        mProbes.push_back(mDefaultProbe);
    }

    llassert(mProbes[0] == mDefaultProbe);

    if (group)
    {
        probe->mOrigin = group->getOctreeNode()->getCenter();
        probe->mGroupCenter = probe->mOrigin; // <FS:Trish/> autoAdjustOrigin moves mOrigin
    }

    if (gCubeSnapshot)
    { //snapshot is in progress, mProbes is being iterated over, defer insertion until next update
        mCreateList.push_back(probe);
    }
    else
    {
        mProbes.push_back(probe);
    }

    return probe;
}

U32 LLReflectionMapManager::probeCount()
{
    return mDynamicProbeCount;
}

U32 LLReflectionMapManager::probeMemory()
{
    // <FS:Trish> Reflections: Probe irradiance as 9 SH coefficients instead of a convolved cubemap
    //return (mDynamicProbeCount * 6 * (mProbeResolution * mProbeResolution) * 4) / 1024 / 1024 + (mDynamicProbeCount * 6 * (LL_IRRADIANCE_MAP_RESOLUTION * LL_IRRADIANCE_MAP_RESOLUTION) * 4) / 1024 / 1024;
    // The SH coefficient strip is 9 x probes x RGBA16F -- tens of kilobytes, below the
    // resolution this reports in.
    return (mDynamicProbeCount * 6 * (mProbeResolution * mProbeResolution) * 4) / 1024 / 1024;
    // </FS:Trish>
}

GLuint LLReflectionMapManager::allocateQuery()
{
    if (mQueryPool.empty())
    {
        GLuint query;
        glGenQueries(1, &query);
        return query;
    }

    GLuint query = mQueryPool.front();
    mQueryPool.pop_front();
    return query;
}

void LLReflectionMapManager::recycleQuery(GLuint query)
{
    mQueryPool.push_back(query);
}

struct CompareProbeDepth
{
    bool operator()(const LLReflectionMap* lhs, const LLReflectionMap* rhs)
    {
        return lhs->mMinDepth < rhs->mMinDepth;
    }
};

void LLReflectionMapManager::getReflectionMaps(std::vector<LLReflectionMap*>& maps)
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_DISPLAY;

    LLMatrix4a modelview;
    modelview.loadu(gGLModelView);
    LLVector4a oa; // scratch space for transformed origin

    // <FS:Trish> Reflections: Guard probe sampling and SSR tracing against NaN and index overflow
    // Occlusion is measured from the main camera, so it says nothing about what a probe capture
    // rendering from somewhere else can see. llviewerdisplay stops the queries for the duration
    // of a snapshot for exactly that reason -- "don't read or write it during cube snapshots" --
    // but only the write half was ever honoured, and this is the read. Without it every capture
    // omits whatever the player happens not to be looking at, and bakes that into the probe.
    const bool honor_occlusion = !gCubeSnapshot;
    // </FS:Trish>

    // <FS:Trish>
    const bool cull_frustum = honor_occlusion && LLViewerCamera::sCurCameraID == LLViewerCamera::CAMERA_WORLD;
    LLViewerCamera* camera = LLViewerCamera::getInstance();
    // </FS:Trish>

    if (fsDefaultProbePending(maps)) { return; } // <FS:Trish/> index zero belongs to the default probe (fsreflectionmapmanager.cpp)
    U32 count = 0;
    U32 lastIdx = 0;
    for (U32 i = 0; count < maps.size() && i < mProbes.size(); ++i)
    {
        // <FS:Trish> Reflections: Fuse probe walks, gate the hero probe and hoist radiance prefilter setup
        //mProbes[i]->mLastBindTime = gFrameTimeSeconds; // something wants to use this probe, indicate it's been requested
        //if (mProbes[i]->mCubeIndex != -1)
        // Every probe that does not make the list gets its index cleared, not just the ones
        // without a cube slot. A probe that is occluded or not yet complete used to keep the
        // index it held on some earlier frame, and that slot now belongs to a different probe:
        // the neighbour packer rejects -1 but has no way to tell a stale index from a live one,
        // so a neighbour entry could point at an unrelated probe.
        // </FS:Trish>
        // <FS:Trish>
        //if (mProbes[i]->mCubeIndex != -1 && mProbes[i]->mComplete &&
        //    !(honor_occlusion && mProbes[i]->mOccluded))
        if (mProbes[i]->mCubeIndex != -1 && mProbes[i]->mComplete &&
            !(honor_occlusion && mProbes[i]->mOccluded) &&
            !(cull_frustum && mProbes[i] != mDefaultProbe &&
              !camera->sphereInFrustum(LLVector3(mProbes[i]->mOrigin.getF32ptr()), mProbes[i]->mRadius)))
        // </FS:Trish>
        {
            // <FS:Trish> Reflections: Guard probe sampling and SSR tracing against NaN and index overflow
            //if (!mProbes[i]->mOccluded && mProbes[i]->mComplete)
            //{
                //maps[count++] = mProbes[i];
                //modelview.affineTransform(mProbes[i]->mOrigin, oa);
                //mProbes[i]->mMinDepth = -oa.getF32ptr()[2] - mProbes[i]->mRadius;
                //mProbes[i]->mMaxDepth = -oa.getF32ptr()[2] + mProbes[i]->mRadius;
            //}
            maps[count++] = mProbes[i];
            modelview.affineTransform(mProbes[i]->mOrigin, oa);
            mProbes[i]->mMinDepth = -oa.getF32ptr()[2] - mProbes[i]->mRadius;
            mProbes[i]->mMaxDepth = -oa.getF32ptr()[2] + mProbes[i]->mRadius;
            // </FS:Trish>
        }
        else
        {
            mProbes[i]->mProbeIndex = -1;
        }
        lastIdx = i;
    }

    // set remaining probe indices to -1
    for (U32 i = lastIdx+1; i < mProbes.size(); ++i)
    {
        mProbes[i]->mProbeIndex = -1;
    }

    if (count > 1)
    {
        std::sort(maps.begin(), maps.begin() + count, CompareProbeDepth());
    }

    for (U32 i = 0; i < count; ++i)
    {
        maps[i]->mProbeIndex = i;
    }

    // null terminate list
    if (count < maps.size())
    {
        maps[count] = nullptr;
    }
}

LLReflectionMap* LLReflectionMapManager::registerSpatialGroup(LLSpatialGroup* group)
{
    // <FS:Trish> Reflections: Guard probe sampling and SSR tracing against NaN and index overflow
    //// <FS:Beq> [FIRE-35070] Don't register probes if we're not using them
    //if( LLPipeline::sReflectionProbeLevel == (S32)LLReflectionMap::ProbeLevel::NONE)
    //{
        //return nullptr;
    //}
    //// </FS:Beq>
    // </FS:Trish>
    if (!group)
    {
        return nullptr;
    }
    LLSpatialPartition* part = group->getSpatialPartition();
    if (!part || part->mPartitionType != LLViewerRegion::PARTITION_VOLUME)
    {
        return nullptr;
    }
    OctreeNode* node = group->getOctreeNode();
    F32 size = node->getSize().getF32ptr()[0];
    if (size < 15.f || size > 17.f)
    {
        return nullptr;
    }

    if (LLReflectionMap* fs_orphan = fsAdoptOrphan(group, node->getCenter())) { return fs_orphan; } // <FS:Trish/> a group rebuilt over the same octree node

    return addProbe(group);
}

LLReflectionMap* LLReflectionMapManager::registerViewerObject(LLViewerObject* vobj)
{
    // <FS:Beq> [FIRE-35070] Don't register manual probes if we're not using them
    // if (!LLPipeline::sReflectionProbesEnabled)
    if (!LLPipeline::sReflectionProbesEnabled || LLPipeline::sReflectionProbeLevel == (S32)LLReflectionMap::ProbeLevel::NONE)
    // </FS:Beq>
    {
        return nullptr;
    }

    llassert(vobj != nullptr);

    LLReflectionMap* probe = new LLReflectionMap();
    probe->mViewerObject = vobj;
    // <FS:Trish> Reflections: Guard probe sampling and SSR tracing against NaN and index overflow
    // A placed probe, and it is one from the moment it exists. This used to be derived inside
    // autoAdjustOrigin, which is a placement pass and does not run on a probe until it has
    // already won a cube slot -- so a new manual probe carried an automatic probe's priority
    // through the sort that hands slots out, and in a region with none free it could never
    // reach the code that would have told the sort otherwise.
    probe->mPriority = 1;
    // </FS:Trish>
    probe->mOrigin.load3(vobj->getPositionAgent().mV);

    if (gCubeSnapshot)
    { //snapshot is in progress, mProbes is being iterated over, defer insertion until next update
        mCreateList.push_back(probe);
    }
    else
    {
        mProbes.push_back(probe);
    }

    return probe;
}

S32 LLReflectionMapManager::allocateCubeIndex()
{
    if (!mCubeFree.empty())
    {
        S32 ret = mCubeFree.front();
        mCubeFree.pop_front();
        return ret;
    }

    return -1;
}

void LLReflectionMapManager::deleteProbe(U32 i)
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_DISPLAY;
    LLReflectionMap* probe = mProbes[i];

    llassert(probe != mDefaultProbe);

    if (probe->mCubeIndex != -1)
    { // mark the cube index used by this probe as being free
        mCubeFree.push_back(probe->mCubeIndex);
    }
    fsForgetSlotOwner(probe); // <FS:Trish/>
    if (mUpdatingProbe == probe)
    {
        mUpdatingProbe = nullptr;
        mUpdatingFace = 0;
    }
    fsForgetRealtimeProbe(probe); // <FS:Trish/> its partial realtime faces and stored G-buffers

    // remove from any Neighbors lists
    for (auto& other : probe->mNeighbors)
    {
        auto const & iter = std::find(other->mNeighbors.begin(), other->mNeighbors.end(), probe);
        llassert(iter != other->mNeighbors.end());
        other->mNeighbors.erase(iter);
    }

    // Probes are distance sorted, order matters.
    mProbes.erase(mProbes.begin() + i);
}


void LLReflectionMapManager::doProbeUpdate()
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_DISPLAY;
    llassert(mUpdatingProbe != nullptr);

    updateProbeFace(mUpdatingProbe, mUpdatingFace);

    bool debug_updates = gPipeline.hasRenderDebugMask(LLPipeline::RENDER_DEBUG_PROBE_UPDATES) && mUpdatingProbe->mViewerObject;

    if (++mUpdatingFace == 6)
    {
        if (debug_updates)
        {
            mUpdatingProbe->mViewerObject->setDebugText(llformat("%.1f", (F32)gFrameTimeSeconds), LLColor4(1, 1, 1, 1));
        }
        updateNeighbors(mUpdatingProbe);
        mUpdatingFace = 0;
        if (isRadiancePass())
        {
            mUpdatingProbe->mComplete = true;
            mUpdatingProbe = nullptr;
            mRadiancePass = false;
        }
        else
        {
            fsRecordIrradianceCapture(); // <FS:Trish/> FSPerfProbeReuseIrradiance
            mRadiancePass = true;
        }
    }
    else if (debug_updates)
    {
        mUpdatingProbe->mViewerObject->setDebugText(llformat("%.1f", (F32)gFrameTimeSeconds), LLColor4(1, 1, 0, 1));
    }
}

// Do the reflection map update render passes.
// For every 12 calls of this function, one complete reflection probe radiance map and irradiance map is generated
// First six passes render the scene with direct lighting only into a scratch space cube map at the end of the cube map array and generate
// a simple mip chain (not convolution filter).
// At the end of these passes, an irradiance map is generated for this probe and placed into the irradiance cube map array at the index for this probe
// The next six passes render the scene with both radiance and irradiance into the same scratch space cube map and generate a simple mip chain.
// At the end of these passes, a radiance map is generated for this probe and placed into the radiance cube map array at the index for this probe.
// In effect this simulates single-bounce lighting.
void LLReflectionMapManager::updateProbeFace(LLReflectionMap* probe, U32 face)
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_DISPLAY;
    LL_PROFILE_GPU_ZONE("probe update");
    // hacky hot-swap of camera specific render targets
    gPipeline.mRT = &gPipeline.mAuxillaryRT;

    mLightScale = 1.f;
    static LLCachedControl<F32> max_local_light_ambiance(gSavedSettings, "RenderReflectionProbeMaxLocalLightAmbiance", 8.f);
    if (!isRadiancePass() && probe->getAmbiance() > max_local_light_ambiance)
    {
        mLightScale = max_local_light_ambiance / probe->getAmbiance();
    }

    // <FS:Trish> Capture radiance with the new irradiance, while preserving
    // the old-to-new blend displayed by the main view.
    const bool fs_capture_new_irradiance = isRadiancePass() && FSProbeBlend::beginRadianceCapture(*this, probe);
    // FSPerfProbeRelight: the face display_cube_face is about to capture (regular updates of local probes only)
    FSProbeRelight::beginFace(probe, face, probe != mDefaultProbe && probe == mUpdatingProbe && !mRealtimeUpdating);
    // </FS:Trish>
    if (probe == mDefaultProbe)
    {
        touch_default_probe(probe);

        gPipeline.pushRenderTypeMask();

        //only render sky, water, terrain, and clouds
        gPipeline.andRenderTypeMask(LLPipeline::RENDER_TYPE_SKY, LLPipeline::RENDER_TYPE_WL_SKY,
            LLPipeline::RENDER_TYPE_WATER, LLPipeline::RENDER_TYPE_VOIDWATER, LLPipeline::RENDER_TYPE_CLOUDS, LLPipeline::RENDER_TYPE_TERRAIN, LLPipeline::END_RENDER_TYPES);

        probe->update(mRenderTarget.getWidth(), face);

        gPipeline.popRenderTypeMask();
    }
    else
    {
        llassert(mRenderReflectionProbeLevel > 0); // should never update a probe that's not the default probe if reflection coverage is none
        // <FS:Trish> FSRenderProbeAvatars (fsreflectionmapmanager.cpp)
        //probe->update(mRenderTarget.getWidth(), face);
        fsUpdateLocalProbeFace(probe, face);
        // </FS:Trish>
    }

    FSProbeRelight::endFace(); // <FS:Trish> FSPerfProbeRelight
    if (fs_capture_new_irradiance) // restore the displayed blend
    {
        FSProbeBlend::endRadianceCapture(*this, probe);
    }
    // </FS:Trish>
    gPipeline.mRT = &gPipeline.mMainRT;

    S32 sourceIdx = mReflectionProbeCount;

    // <FS:Trish> Reflections: Spread realtime probe faces over several frames
    //if (probe != mUpdatingProbe)
    // </FS:Trish>
    if (probe != mUpdatingProbe || mRealtimeUpdating) // <FS:Trish/> spread realtime faces must stay in their own scratch cube
    { // this is the "realtime" probe that's updating every frame, use the secondary scratch space channel
        sourceIdx += 1;
    }

    gGL.setColorMask(true, true);
    LLGLDepthTest depth(GL_FALSE, GL_FALSE);
    LLGLDisable cull(GL_CULL_FACE);
    LLGLDisable blend(GL_BLEND);

    // downsample to placeholder map
    {
        gGL.matrixMode(gGL.MM_MODELVIEW);
        gGL.pushMatrix();
        gGL.loadIdentity();

        gGL.matrixMode(gGL.MM_PROJECTION);
        gGL.pushMatrix();
        gGL.loadIdentity();

        gGL.flush();
        U32 res = mProbeResolution * 2;

        // <FS:Trish> Render: Port Alchemy PBR BRDF and occlusion corrections
        //static LLStaticHashedString resScale("resScale");
        //static LLStaticHashedString direction("direction");
        //static LLStaticHashedString znear("znear");
        //static LLStaticHashedString zfar("zfar");
//
        // </FS:Trish>
        LLRenderTarget* screen_rt = &gPipeline.mAuxillaryRT.screen;
        // <FS:Trish> Render: Port Alchemy PBR BRDF and occlusion corrections
        static LLStaticHashedString sResScale("resScale");
        static LLStaticHashedString sDirection("direction");
        // </FS:Trish>

        // perform a gaussian blur on the super sampled render before downsampling
        {
            gGaussianProgram.bind();
            // <FS:Trish> Render: Port Alchemy PBR BRDF and occlusion corrections
            //gGaussianProgram.uniform1f(resScale, 1.f / (mProbeResolution * 2));
            //S32 diffuseChannel = gGaussianProgram.enableTexture(LLShaderMgr::DEFERRED_DIFFUSE, LLTexUnit::TT_TEXTURE);
            gGaussianProgram.uniform1f(sResScale, 1.f / (mProbeResolution * 2));
            S32 diffuseChannel = gGaussianProgram.enableTexture(LLShaderMgr::DEFERRED_DIFFUSE);
            // </FS:Trish>

            // horizontal
            // <FS:Trish> Render: Port Alchemy PBR BRDF and occlusion corrections
            //gGaussianProgram.uniform2f(direction, 1.f, 0.f);
            gGaussianProgram.uniform2f(sDirection, 1.f, 0.f);
            // </FS:Trish>
            gGL.getTexUnit(diffuseChannel)->bind(screen_rt);
            mRenderTarget.bindTarget();
            gPipeline.mScreenTriangleVB->setBuffer();
            gPipeline.mScreenTriangleVB->drawArrays(LLRender::TRIANGLES, 0, 3);
            mRenderTarget.flush();

            // vertical
            // <FS:Trish> Render: Port Alchemy PBR BRDF and occlusion corrections
            //gGaussianProgram.uniform2f(direction, 0.f, 1.f);
            gGaussianProgram.uniform2f(sDirection, 0.f, 1.f);
            // </FS:Trish>
            gGL.getTexUnit(diffuseChannel)->bind(&mRenderTarget);
            screen_rt->bindTarget();
            gPipeline.mScreenTriangleVB->setBuffer();
            gPipeline.mScreenTriangleVB->drawArrays(LLRender::TRIANGLES, 0, 3);
            screen_rt->flush();
        }


        S32 mips = (S32)(log2((F32)mProbeResolution) + 0.5f);

        gReflectionMipProgram.bind();
        // <FS:Trish> Render: Port Alchemy PBR BRDF and occlusion corrections
        //S32 diffuseChannel = gReflectionMipProgram.enableTexture(LLShaderMgr::DEFERRED_DIFFUSE, LLTexUnit::TT_TEXTURE);
        S32 diffuseChannel = gReflectionMipProgram.enableTexture(LLShaderMgr::DEFERRED_DIFFUSE);
        // </FS:Trish>

        for (int i = 0; i < mMipChain.size(); ++i)
        {
            LL_PROFILE_GPU_ZONE("probe mip");
            mMipChain[i].bindTarget();
            if (i == 0)
            {
                gGL.getTexUnit(diffuseChannel)->bind(screen_rt);
            }
            else
            {
                gGL.getTexUnit(diffuseChannel)->bind(&(mMipChain[i - 1]));
            }


            // <FS:Trish> Render: Port Alchemy PBR BRDF and occlusion corrections
            //gReflectionMipProgram.uniform1f(resScale, 1.f/(mProbeResolution*2));
            gReflectionMipProgram.uniform1f(sResScale, 1.f/(mProbeResolution*2));
            // </FS:Trish>

            gPipeline.mScreenTriangleVB->setBuffer();
            gPipeline.mScreenTriangleVB->drawArrays(LLRender::TRIANGLES, 0, 3);

            res /= 2;

            GLint mip = i - (static_cast<GLint>(mMipChain.size()) - mips);

            if (mip >= 0)
            {
                LL_PROFILE_GPU_ZONE("probe mip copy");
                mTexture->bind(0);
                //glCopyTexSubImage3D(GL_TEXTURE_CUBE_MAP_ARRAY, mip, 0, 0, probe->mCubeIndex * 6 + face, 0, 0, res, res);
                glCopyTexSubImage3D(GL_TEXTURE_CUBE_MAP_ARRAY, mip, 0, 0, sourceIdx * 6 + face, 0, 0, res, res);
                //if (i == 0)
                //{
                    //glCopyTexSubImage3D(GL_TEXTURE_CUBE_MAP_ARRAY, mip, 0, 0, probe->mCubeIndex * 6 + face, 0, 0, res, res);
                //}
                mTexture->unbind();
            }
            mMipChain[i].flush();
        }

        gGL.popMatrix();
        gGL.matrixMode(gGL.MM_MODELVIEW);
        gGL.popMatrix();

        gGL.getTexUnit(diffuseChannel)->unbind(LLTexUnit::TT_TEXTURE);
        gReflectionMipProgram.unbind();
    }

    if (face == 5)
    {
        // <FS:Trish> Reflections: Probe irradiance as 9 SH coefficients instead of a convolved cubemap
        //mMipChain[0].bindTarget();
        //static LLStaticHashedString sSourceIdx("sourceIdx");
//
        // </FS:Trish>
        if (isRadiancePass())
        {
            const bool fs_blend = FSProbeBlend::beginRadiance(*this, probe); // <FS:Trish/> FSRenderProbeRefreshBlend

            // <FS:Trish> Reflections: Probe irradiance as 9 SH coefficients instead of a convolved cubemap
            mMipChain[0].bindTarget();
            // </FS:Trish>

            //generate radiance map (even if this is not the irradiance map, we need the mip chain for the irradiance map)
            gRadianceGenProgram.bind();
            mVertexBuffer->setBuffer();

            // <FS:Trish> Reflections: Probe irradiance as 9 SH coefficients instead of a convolved cubemap
            static LLStaticHashedString sSourceIdx("sourceIdx");
            static LLStaticHashedString sMipLevel("mipLevel");
            static LLStaticHashedString sRoughness("roughness");
            static LLStaticHashedString sWidth("u_width");
            // </FS:Trish>
            S32 channel = gRadianceGenProgram.enableTexture(LLShaderMgr::REFLECTION_PROBES, LLTexUnit::TT_CUBE_MAP_ARRAY);
            mTexture->bind(channel);
            gRadianceGenProgram.uniform1i(sSourceIdx, sourceIdx);
            gRadianceGenProgram.uniform1f(LLShaderMgr::REFLECTION_PROBE_MAX_LOD, mMaxProbeLOD);
            gRadianceGenProgram.uniform1f(LLShaderMgr::REFLECTION_PROBE_STRENGTH, 1.f);
            fs_apply_probe_filter_quality(); // <FS:Trish/> FSRenderProbeFilterQuality

            U32 res = mMipChain[0].getWidth();

            for (int i = 0; i < mMipChain.size(); ++i)
            {
                LL_PROFILE_GPU_ZONE("probe radiance gen");
                // <FS:Trish> Reflections: Probe irradiance as 9 SH coefficients instead of a convolved cubemap
                //static LLStaticHashedString sMipLevel("mipLevel");
                //static LLStaticHashedString sRoughness("roughness");
                //static LLStaticHashedString sWidth("u_width");
                // </FS:Trish>

                gRadianceGenProgram.uniform1f(sRoughness, (F32)i / (F32)(mMipChain.size() - 1));
                gRadianceGenProgram.uniform1f(sMipLevel, (GLfloat)i);
                gRadianceGenProgram.uniform1i(sWidth, mProbeResolution);

                for (int cf = 0; cf < 6; ++cf)
                { // for each cube face
                    LLCoordFrame frame;
                    frame.lookAt(LLVector3(0, 0, 0), LLCubeMapArray::sClipToCubeLookVecs[cf], LLCubeMapArray::sClipToCubeUpVecs[cf]);

                    F32 mat[16];
                    frame.getOpenGLRotation(mat);
                    gGL.loadMatrix(mat);

                    mVertexBuffer->drawArrays(gGL.TRIANGLE_STRIP, 0, 4);

                    glCopyTexSubImage3D(GL_TEXTURE_CUBE_MAP_ARRAY, i, 0, 0, probe->mCubeIndex * 6 + cf, 0, 0, res, res);
                }

                if (i != mMipChain.size() - 1)
                {
                    res /= 2;
                    glViewport(0, 0, res, res);
                }
            }

            gRadianceGenProgram.unbind();
            // <FS:Trish> Reflections: Probe irradiance as 9 SH coefficients instead of a convolved cubemap
            mMipChain[0].flush();
            // </FS:Trish>

            // <FS:Trish> FSRenderProbeRefreshBlend: the new maps fade in over the next frames
            if (fs_blend)
            {
                FSProbeBlend::endRadiance(*this, probe);
            }
            // </FS:Trish>
        }
        else
        {
            // <FS:Trish> Reflections: Probe irradiance as 9 SH coefficients instead of a convolved cubemap
            ////generate irradiance map
            //gIrradianceGenProgram.bind();
            //S32 channel = gIrradianceGenProgram.enableTexture(LLShaderMgr::REFLECTION_PROBES, LLTexUnit::TT_CUBE_MAP_ARRAY);
            //mTexture->bind(channel);
//
            //gIrradianceGenProgram.uniform1i(sSourceIdx, sourceIdx);
            //gIrradianceGenProgram.uniform1f(LLShaderMgr::REFLECTION_PROBE_MAX_LOD, mMaxProbeLOD);
//
            //mVertexBuffer->setBuffer();
            //int start_mip = 0;
            //// find the mip target to start with based on irradiance map resolution
            //for (start_mip = 0; start_mip < mMipChain.size(); ++start_mip)
            //{
                //if (mMipChain[start_mip].getWidth() == LL_IRRADIANCE_MAP_RESOLUTION)
                //{
                    //break;
                //}
            //}
//
            ////for (int i = start_mip; i < mMipChain.size(); ++i)
            //{
                //int i = start_mip;
                //LL_PROFILE_GPU_ZONE("probe irradiance gen");
                //glViewport(0, 0, mMipChain[i].getWidth(), mMipChain[i].getHeight());
                //for (int cf = 0; cf < 6; ++cf)
                //{ // for each cube face
                    //LLCoordFrame frame;
                    //frame.lookAt(LLVector3(0, 0, 0), LLCubeMapArray::sClipToCubeLookVecs[cf], LLCubeMapArray::sClipToCubeUpVecs[cf]);
//
                    //F32 mat[16];
                    //frame.getOpenGLRotation(mat);
                    //gGL.loadMatrix(mat);
//
                    //mVertexBuffer->drawArrays(gGL.TRIANGLE_STRIP, 0, 4);
//
                    //S32 res = mMipChain[i].getWidth();
                    //mIrradianceMaps->bind(channel);
                    //glCopyTexSubImage3D(GL_TEXTURE_CUBE_MAP_ARRAY, i - start_mip, 0, 0, probe->mCubeIndex * 6 + cf, 0, 0, res, res);
                    //mTexture->bind(channel);
                //}
            //}
//
            //gIrradianceGenProgram.unbind();
            projectIrradianceSH(probe, sourceIdx); // fsreflectionmapmanager.cpp
            // </FS:Trish>
        }
        // <FS:Trish> Reflections: Probe irradiance as 9 SH coefficients instead of a convolved cubemap
//
        //mMipChain[0].flush();
        // </FS:Trish>
    }
}

void LLReflectionMapManager::reset()
{
    mReset = true;
}

void LLReflectionMapManager::pause(F32 duration)
{
    mPaused = true;
    mResumeTime = gFrameTimeSeconds + duration;
}

void LLReflectionMapManager::resume()
{
    // <FS:Trish> Invalidate again once the new sky is in place.
    if (mPaused)
    {
        invalidate();
    }
    // </FS:Trish>
    mPaused = false;
}

void LLReflectionMapManager::shift(const LLVector4a& offset)
{
    for (auto& probe : mProbes)
    {
        probe->mOrigin.add(offset);
        fs_shift_probe(probe, offset); // <FS:Trish/> neighbour volume and octree node shift with it
    }
}

void LLReflectionMapManager::updateNeighbors(LLReflectionMap* probe)
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_DISPLAY;
    fs_stamp_neighbor_volume(probe); // <FS:Trish/> the volume this neighbour list describes

    if (mDefaultProbe == probe)
    {
        return;
    }

    //remove from existing neighbors
    {
        LL_PROFILE_ZONE_NAMED_CATEGORY_DISPLAY("rmmun - clear");

        for (auto& other : probe->mNeighbors)
        {
            auto const & iter = std::find(other->mNeighbors.begin(), other->mNeighbors.end(), probe);
            llassert(iter != other->mNeighbors.end()); // <--- bug davep if this ever happens, something broke badly
            other->mNeighbors.erase(iter);
        }

        probe->mNeighbors.clear();
    }

    // search for new neighbors
    if (probe->isRelevant())
    {
        LL_PROFILE_ZONE_NAMED_CATEGORY_DISPLAY("rmmun - search");
        for (auto& other : mProbes)
        {
            if (other != mDefaultProbe && other != probe)
            {
                if (other->isRelevant() && probe->intersects(other))
                {
                    probe->mNeighbors.push_back(other);
                    other->mNeighbors.push_back(probe);
                }
            }
        }
    }
}

void LLReflectionMapManager::updateUniforms()
{
    if (!LLPipeline::sReflectionProbesEnabled)
    {
        return;
    }

    LL_PROFILE_ZONE_SCOPED_CATEGORY_DISPLAY;
    LL_PROFILE_GPU_ZONE("rmmu - uniforms")


    fsSyncProbesToViewerObjects(); // <FS:Trish/> manual probes track their objects before anything derives from them

    mReflectionMaps.resize(mReflectionProbeCount);
    getReflectionMaps(mReflectionMaps);

    // <FS:Trish> Reflections: Water SSR no longer reflects its own previous-frame output
    //F32 minDepth[256];
//
    // </FS:Trish>
    for (int i = 0; i < 256; ++i)
    {
        mProbeData.refBucket[i][0] = mReflectionProbeCount;
        // <FS:Trish> Reflections: Water SSR no longer reflects its own previous-frame output
        //mProbeData.refBucket[i][1] = mReflectionProbeCount;
        mProbeData.refBucket[i][1] = 0;
        // </FS:Trish>
        mProbeData.refBucket[i][2] = mReflectionProbeCount;
        mProbeData.refBucket[i][3] = mReflectionProbeCount;
        // <FS:Trish> Reflections: Water SSR no longer reflects its own previous-frame output
        //minDepth[i] = FLT_MAX;
        // </FS:Trish>
    }

    // load modelview matrix into matrix 4a
    LLMatrix4a modelview;
    modelview.loadu(gGLModelView);
    LLVector4a oa; // scratch space for transformed origin

    S32 count = 0;
    U32 nc = 0; // neighbor "cursor" - index into refNeighbor to start writing the next probe's list of neighbors

    LLEnvironment& environment = LLEnvironment::instance();
    LLSettingsSky::ptr_t psky = environment.getCurrentSky();

    static LLCachedControl<bool> should_auto_adjust(gSavedSettings, "RenderSkyAutoAdjustLegacy", false);
    F32 minimum_ambiance = psky->getReflectionProbeAmbiance(should_auto_adjust);

    bool is_ambiance_pass = gCubeSnapshot && !isRadiancePass();
    F32 ambscale = is_ambiance_pass ? 0.f : 1.f;
    ambscale *= mResetFade;
    ambscale = llmax(0, ambscale);
    F32 radscale = is_ambiance_pass ? 0.5f : 1.f;
    radscale *= mResetFade;
    radscale = llmax(0, radscale);

    for (auto* refmap : mReflectionMaps)
    {
        if (refmap == nullptr)
        {
            break;
        }

        if (refmap != mDefaultProbe)
        {
            // bucket search data
            // theory of operation:
            //      1. Determine minimum and maximum depth of each influence volume and store in mDepth (done in getReflectionMaps)
            //      2. Sort by minimum depth
            //      3. Prepare a bucket for each 1m of depth out to 256m
            // <FS:Trish> Reflections: Water SSR no longer reflects its own previous-frame output
            ////      4. For each bucket, store the index of the nearest probe that might influence pixels in that bucket
            ////      5. In the shader, lookup the bucket for the pixel depth to get the index of the first probe that could possibly influence
            ////          the current pixel.
            //      4. Store the first and one-past-last probe indices for each bucket.
            //      5. Limit the shader's depth-sorted scan to that range. Neighbor lists may
            //         still refer to any active probe, including the overflow fallback.
            // </FS:Trish>
            unsigned int depth_min = llclamp(llfloor(refmap->mMinDepth), 0, 255);
            unsigned int depth_max = llclamp(llfloor(refmap->mMaxDepth), 0, 255);
            for (U32 i = depth_min; i <= depth_max; ++i)
            {
                // <FS:Trish> Reflections: Water SSR no longer reflects its own previous-frame output
                //if (refmap->mMinDepth < minDepth[i])
                if (mProbeData.refBucket[i][0] == mReflectionProbeCount)
                // </FS:Trish>
                {
                    // <FS:Trish> Reflections: Water SSR no longer reflects its own previous-frame output
                    //minDepth[i] = refmap->mMinDepth;
                    // </FS:Trish>
                    mProbeData.refBucket[i][0] = refmap->mProbeIndex;
                }
                // <FS:Trish> Reflections: Water SSR no longer reflects its own previous-frame output
                mProbeData.refBucket[i][1] = refmap->mProbeIndex + 1;
                // </FS:Trish>
            }
        }

        llassert(refmap->mProbeIndex == count);
        llassert(mReflectionMaps[refmap->mProbeIndex] == refmap);

        llassert(refmap->mCubeIndex >= 0); // should always be  true, if not, getReflectionMaps is bugged

        // <FS:Trish> Reflections: Guard probe sampling and SSR tracing against NaN and index overflow
        //{
            //if (refmap->mViewerObject && refmap->mViewerObject->getVolume())
            //{ // have active manual probes live-track the object they're associated with
                //LLVOVolume* vobj = (LLVOVolume*)refmap->mViewerObject.get();
//
                //refmap->mOrigin.load3(vobj->getPositionAgent().mV);
//
                //if (vobj->getReflectionProbeIsBox())
                //{
                    //LLVector3 s = vobj->getScale().scaledVec(LLVector3(0.5f, 0.5f, 0.5f));
                    //refmap->mRadius = s.magVec();
                //}
                //else
                //{
                    //refmap->mRadius = refmap->mViewerObject->getScale().mV[0] * 0.5f;
                //}
            //}
            //modelview.affineTransform(refmap->mOrigin, oa);
            //mProbeData.refSphere[count].set(oa.getF32ptr());
            //mProbeData.refSphere[count].mV[3] = refmap->mRadius;
        //}
        modelview.affineTransform(refmap->mOrigin, oa);
        mProbeData.refSphere[count].set(oa.getF32ptr());
        mProbeData.refSphere[count].mV[3] = refmap->mRadius;
        // </FS:Trish>

        mProbeData.refIndex[count][0] = refmap->mCubeIndex;
        llassert(nc % 4 == 0);
        mProbeData.refIndex[count][1] = nc / 4;
        mProbeData.refIndex[count][3] = refmap->mPriority;

        // for objects that are reflection probes, use the volume as the influence volume of the probe
        // only possibile influence volumes are boxes and spheres, so detect boxes and treat everything else as spheres
        if (refmap->getBox(mProbeData.refBox[count]))
        { // negate priority to indicate this probe has a box influence volume
            // <FS:Trish> Reflections: Guard probe sampling and SSR tracing against NaN and index overflow
            //mProbeData.refIndex[count][3] = -mProbeData.refIndex[count][3];
            // Negated from at least 1, because -0 and 0 are the same integer: a box probe that
            // reached here with priority 0 would be read back as an automatic SPHERE, losing
            // both its shape and its precedence. A box influence volume only exists on a probe
            // attached to a viewer object, which is a manual probe by definition.
            mProbeData.refIndex[count][3] = -llmax(mProbeData.refIndex[count][3], 1);
            // </FS:Trish>
        }

        mProbeData.refParams[count].set(
            llmax(minimum_ambiance, refmap->getAmbiance())*ambscale, // ambiance scale
            radscale, // radiance scale
            refmap->mFadeIn, // fade in weight
            // <FS:Trish> Reflections: Guard probe sampling and SSR tracing against NaN and index overflow
            //oa.getF32ptr()[2] - refmap->mRadius); // z near
            0.f); // unused
            // </FS:Trish>

        S32 ni = nc; // neighbor ("index") - index into refNeighbor to write indices for current reflection probe's neighbors
        // <FS:Trish> Reflections: Water SSR no longer reflects its own previous-frame output
        bool neighbors_truncated = false;
        // </FS:Trish>
        {
            //LL_PROFILE_ZONE_NAMED_CATEGORY_DISPLAY("rmmsu - refNeighbors");
            //pack neghbor list
            const U32 max_neighbors = 64;
            U32 neighbor_count = 0;

            for (auto& neighbor : refmap->mNeighbors)
            {
                // <FS:Trish> Reflections: Guard probe sampling and SSR tracing against NaN and index overflow
                //if (ni >= 4096)
                //{ // out of space
                    //break;
                //}
//
                // mProbeIndex alone decides this. getReflectionMaps clears it on every probe it
                // leaves out, so it already carries occlusion, completeness and the cube slot,
                // and it is the only one of those that agrees with the list the shader will
                // actually index. Re-testing mOccluded here would disagree with it during a
                // cube snapshot, where occlusion measured from the main camera is ignored:
                // the probe would be in the scan list and unreachable as a neighbour.
                // </FS:Trish>
                GLint idx = neighbor->mProbeIndex;
                // <FS:Trish> Reflections: Guard probe sampling and SSR tracing against NaN and index overflow
                //if (idx == -1 || neighbor->mOccluded || neighbor->mCubeIndex == -1)
                if (idx == -1)
                // </FS:Trish>
                {
                    continue;
                }

                // <FS:Trish> Reflections: Water SSR no longer reflects its own previous-frame output
                if (ni >= 4096 || neighbor_count >= max_neighbors)
                {
                    neighbors_truncated = true;
                    break;
                }
                // </FS:Trish>

                // this neighbor may be sampled
                mProbeData.refNeighbor[ni++] = idx;

                neighbor_count++;
                // <FS:Trish> Reflections: Water SSR no longer reflects its own previous-frame output
                //if (neighbor_count >= max_neighbors)
                //{
                    //break;
                //}
                // </FS:Trish>
            }
        }

        // <FS:Trish> Reflections: Water SSR no longer reflects its own previous-frame output
        // A partial list cannot justify ending the shader's probe search. Use a negative
        // count to request a full scan without enlarging the uniform block.
        mProbeData.refIndex[count][2] = neighbors_truncated ? -1 : ni - nc;
        // </FS:Trish>

        if (nc == ni)
        {
            //no neighbors, tag as empty
            mProbeData.refIndex[count][1] = -1;
        }
        else
        {
            // <FS:Trish> Reflections: Water SSR no longer reflects its own previous-frame output
            //mProbeData.refIndex[count][2] = ni - nc;
//
            // </FS:Trish>
            // move the cursor forward
            nc = ni;
            if (nc % 4 != 0)
            { // jump to next power of 4 for compatibility with ivec4
                nc += 4 - (nc % 4);
            }
        }

        count++;
    }

#if 0
    {
        // fill in gaps in refBucket
        S32 probe_idx = mReflectionProbeCount;

        for (int i = 0; i < 256; ++i)
        {
            if (i < count)
            { // for debugging, store depth of mReflectionsMaps[i]
                rpd.refBucket[i][1] = (S32) (mReflectionMaps[i]->mDepth * 10);
            }

            if (rpd.refBucket[i][0] == mReflectionProbeCount)
            {
                rpd.refBucket[i][0] = probe_idx;
            }
            else
            {
                probe_idx = rpd.refBucket[i][0];
            }
        }
    }
#endif

    mProbeData.refmapCount = count;

    gPipeline.mHeroProbeManager.updateUniforms();

    // Get the hero data.

    mProbeData.heroBox = gPipeline.mHeroProbeManager.mHeroData.heroBox;
    mProbeData.heroSphere = gPipeline.mHeroProbeManager.mHeroData.heroSphere;
    mProbeData.heroShape  = gPipeline.mHeroProbeManager.mHeroData.heroShape;
    mProbeData.heroMipCount   = gPipeline.mHeroProbeManager.mHeroData.heroMipCount;
    mProbeData.heroProbeCount = gPipeline.mHeroProbeManager.mHeroData.heroProbeCount;

    // <FS:Trish> Render: Port Alchemy PBR BRDF and occlusion corrections
    ////copy mProbeData into uniform buffer object
    // Copy mProbeData into the uniform buffer object.
    // </FS:Trish>
    if (mUBO == 0)
    {
        glGenBuffers(1, &mUBO);
    }
    // <FS:Trish> Render: Port Alchemy PBR BRDF and occlusion corrections
//
    //{
        //LL_PROFILE_ZONE_NAMED_CATEGORY_DISPLAY("rmmsu - update buffer");
        //glBindBuffer(GL_UNIFORM_BUFFER, mUBO);
        //glBufferData(GL_UNIFORM_BUFFER, sizeof(ReflectionProbeData), &mProbeData, GL_STREAM_DRAW);
        //glBindBuffer(GL_UNIFORM_BUFFER, 0);
    //}
    glBindBuffer(GL_UNIFORM_BUFFER, mUBO);
    glBufferData(GL_UNIFORM_BUFFER, sizeof(ReflectionProbeData), &mProbeData, GL_STREAM_DRAW);
    glBindBuffer(GL_UNIFORM_BUFFER, 0);
    // </FS:Trish>

#if 0
    if (!gCubeSnapshot)
    {
        for (auto& probe : mProbes)
        {
            LLViewerObject* vobj = probe->mViewerObject;
            if (vobj)
            {
                F32 time = (F32)gFrameTimeSeconds - probe->mLastUpdateTime;
                vobj->setDebugText(llformat("%d/%d/%d/%.1f - %.1f/%.1f", probe->mCubeIndex, probe->mProbeIndex, (U32) probe->mNeighbors.size(), probe->mMinDepth, probe->mMaxDepth, time), time > 1.f ? LLColor4::white : LLColor4::green);
            }
        }
    }
#endif
}

void LLReflectionMapManager::setUniforms()
{
    if (!LLPipeline::sReflectionProbesEnabled)
    {
        return;
    }

    if (mUBO == 0)
    {
        updateUniforms();
    }
    glBindBufferBase(GL_UNIFORM_BUFFER, LLGLSLShader::UB_REFLECTION_PROBES, mUBO);
    applyProbeShaderUniforms(); // <FS:Trish/>
}


// <FS:Trish> Reflections: Guard probe sampling and SSR tracing against NaN and index overflow
//void renderReflectionProbe(LLReflectionMap* probe, std::map<LLSpatialGroup*, int> groupCount, std::map<LLViewerObject*, int> objCount, std::map<F32*, int> locCount)
void renderReflectionProbe(LLReflectionMap* probe)
// </FS:Trish>
{
    if (probe->isRelevant())
    {
        F32* po = probe->mOrigin.getF32ptr();

        //draw orange line from probe to neighbors
        gGL.flush();
        gGL.diffuseColor4f(1, 0.5f, 0, 1);
        gGL.begin(gGL.LINES);
        for (auto& neighbor : probe->mNeighbors)
        {
            if (probe->mViewerObject && neighbor->mViewerObject)
            {
                continue;
            }

            gGL.vertex3fv(po);
            gGL.vertex3fv(neighbor->mOrigin.getF32ptr());
        }
        gGL.end();
        gGL.flush();

        // <FS:Trish> Reflections: Guard probe sampling and SSR tracing against NaN and index overflow
        //gGL.diffuseColor4f(0, 1, 1, 1);
        gGL.diffuseColor4f(1, 1, 0, 1);
        // </FS:Trish>
        gGL.begin(gGL.LINES);
        for (auto& neighbor : probe->mNeighbors)
        {
            if (probe->mViewerObject && neighbor->mViewerObject)
            {
                gGL.vertex3fv(po);
                gGL.vertex3fv(neighbor->mOrigin.getF32ptr());
            }
        }
        gGL.end();
        gGL.flush();
        // <FS:Trish> Reflections: Guard probe sampling and SSR tracing against NaN and index overflow
//
        //// --- New: draw a point at the probe origin color-coded by type ---
        //bool dupByGroup = (probe->mGroup       && groupCount[ probe->mGroup       ] > 1);
        //bool dupByObject= (probe->mViewerObject && objCount[ probe->mViewerObject ] > 1);
        //bool dupByLoc   = (                   locCount[ probe->mOrigin.getF32ptr()] > 1);
//
        //const bool is_manual    = probe->mViewerObject != nullptr;
        //const bool is_automatic = (probe->mGroup != nullptr) && !is_manual;
        //// terrain/water is when neither manual nor automatic
        //// const bool is_terrain   = !is_manual && !is_automatic;
//
        //if (is_manual)
        //{
            //// red dot for manual probes
            //gGL.diffuseColor4f(1.f, 0.f, 0.f, 1.f);
        //}
        //else if (is_automatic)
        //{
            //// blue dot for automatic probes
            //gGL.diffuseColor4f(0.f, 0.f, 1.f, 1.f);
        //}
        //else
        //{
            //// green dot for terrain/water probes
            //gGL.diffuseColor4f(0.f, 1.f, 0.f, 1.f);
        //}
//
        //// use a bigger dot if *any* duplicate condition is true
        //const float normalSize = 9.f;
        //const float bigSize    = 18.f;
        //float pointSize = (dupByGroup || dupByObject || dupByLoc)
                            //? bigSize
                            //: normalSize;
        //glPointSize(pointSize);
        //gGL.begin(gGL.POINTS);
        //gGL.vertex3fv(po);
        //gGL.end();
        //gGL.flush();
        // </FS:Trish>
    }

#if 0
    LLSpatialGroup* group = probe->mGroup;
    if (group)
    { // draw lines from corners of object aabb to reflection probe

        const LLVector4a* bounds = group->getBounds();
        LLVector4a o = bounds[0];

        gGL.flush();
        gGL.diffuseColor4f(0, 0, 1, 1);
        F32* c = o.getF32ptr();

        const F32* bc = bounds[0].getF32ptr();
        const F32* bs = bounds[1].getF32ptr();

        // daaw blue lines from corners to center of node
        gGL.begin(gGL.LINES);
        gGL.vertex3fv(c);
        gGL.vertex3f(bc[0] + bs[0], bc[1] + bs[1], bc[2] + bs[2]);
        gGL.vertex3fv(c);
        gGL.vertex3f(bc[0] - bs[0], bc[1] + bs[1], bc[2] + bs[2]);
        gGL.vertex3fv(c);
        gGL.vertex3f(bc[0] + bs[0], bc[1] - bs[1], bc[2] + bs[2]);
        gGL.vertex3fv(c);
        gGL.vertex3f(bc[0] - bs[0], bc[1] - bs[1], bc[2] + bs[2]);

        gGL.vertex3fv(c);
        gGL.vertex3f(bc[0] + bs[0], bc[1] + bs[1], bc[2] - bs[2]);
        gGL.vertex3fv(c);
        gGL.vertex3f(bc[0] - bs[0], bc[1] + bs[1], bc[2] - bs[2]);
        gGL.vertex3fv(c);
        gGL.vertex3f(bc[0] + bs[0], bc[1] - bs[1], bc[2] - bs[2]);
        gGL.vertex3fv(c);
        gGL.vertex3f(bc[0] - bs[0], bc[1] - bs[1], bc[2] - bs[2]);
        gGL.end();

        //draw yellow line from center of node to reflection probe origin
        gGL.flush();
        gGL.diffuseColor4f(1, 1, 0, 1);
        gGL.begin(gGL.LINES);
        gGL.vertex3fv(c);
        gGL.vertex3fv(po);
        gGL.end();
        gGL.flush();
    }
#endif
}

void LLReflectionMapManager::renderDebug()
{
    gDebugProgram.bind();
    // <FS:Trish> Reflections: Guard probe sampling and SSR tracing against NaN and index overflow
//
    //std::map<LLSpatialGroup*, int>  groupCount;
    //std::map<LLViewerObject*, int>  objCount;
    //std::map<F32*,            int>  locCount;
    // </FS:Trish>

    // <FS:Trish> Reflections: Guard probe sampling and SSR tracing against NaN and index overflow
    //for (LLReflectionMap* probe : mProbes)
    //{
        //if (!probe->isRelevant()) continue;
        //groupCount[ probe->mGroup ]++;
        //objCount[ probe->mViewerObject ]++;
        //locCount[ probe->mOrigin.getF32ptr() ]++;
    //}
    // </FS:Trish>
    for (auto& probe : mProbes)
    {
        // <FS:Trish> Reflections: Guard probe sampling and SSR tracing against NaN and index overflow
        //renderReflectionProbe(probe, groupCount, objCount, locCount);
        renderReflectionProbe(probe);
        // </FS:Trish>
    }

    gDebugProgram.unbind();
}

void LLReflectionMapManager::initReflectionMaps()
{
    static LLCachedControl<U32> ref_probe_res(gSavedSettings, "RenderReflectionProbeResolution", 128U);
    U32 probe_resolution = nhpo2(llclamp(ref_probe_res(), (U32)64, (U32)512));
    // <FS:Trish> Reflections: Probe irradiance as 9 SH coefficients instead of a convolved cubemap
    //if (mTexture.isNull() || mReflectionProbeCount != mDynamicProbeCount || mProbeResolution != probe_resolution || mReset)
    // No irradiance resolution to size any more: irradiance is nine SH coefficients whatever
    // the environment looks like, so the setting that used to pick a cubemap edge length is gone.
    // </FS:Trish>
    // <FS:Trish> FSRenderProbeRefreshBlend: the spare cubes it needs at the end of the array (0 while off)
    //if (mTexture.isNull() || mReflectionProbeCount != mDynamicProbeCount || mProbeResolution != probe_resolution ||
    //    !mSHCoeffs.isComplete() || mReset)
    const U32 fs_extra = FSProbeBlend::extraLayers();
    if (mTexture.isNull() || mReflectionProbeCount != mDynamicProbeCount || mProbeResolution != probe_resolution ||
        !mSHCoeffs.isComplete() || mReset || mTexture->getCount() != mDynamicProbeCount + 2 + fs_extra)
    // </FS:Trish>
    {
        FSProbeBlend::cancel(); // <FS:Trish/> the maps it blends are reset or reallocated
        if(mProbeResolution != probe_resolution)
        {
            mRenderTarget.release();
            mMipChain.clear();
        }

        gEXRImage = nullptr;
        mReset = false;
        mReflectionProbeCount = mDynamicProbeCount;
        mProbeResolution = probe_resolution;
        mMaxProbeLOD = log2f((F32)mProbeResolution) - 1.f; // number of mips - 1

        // <FS:Trish> Reflections: Probe irradiance as 9 SH coefficients instead of a convolved cubemap
        // Signed storage: the linear and quadratic bands are negative over half the sphere, so
        // none of the unsigned float formats the radiance chain uses can hold these.
        mSHCoeffs.release();
        mSHCoeffs.allocate(LL_SH_COEFF_COUNT, mReflectionProbeCount + 2, GL_RGBA16F);
        // </FS:Trish>

        if (mTexture.isNull() ||
            mTexture->getWidth() != mProbeResolution ||
            // <FS:Trish> Render: Reflection probes blend in when they refresh instead of jumping
            //mReflectionProbeCount + 2 != mTexture->getCount())
            // </FS:Trish>
            mReflectionProbeCount + 2 + fs_extra != mTexture->getCount()) // <FS:Trish/> FSRenderProbeRefreshBlend
        {
// <FS:Trish> Reflections: Probe irradiance as 9 SH coefficients instead of a convolved cubemap
#if 0 // Cubemap copy critically flawed and overflows
// </FS:Trish>
            if (mTexture)
            {
                mTexture = new LLCubeMapArray(*mTexture, mProbeResolution, mReflectionProbeCount + 2);
                // <FS:Trish> Reflections: Probe irradiance as 9 SH coefficients instead of a convolved cubemap
//
                //mIrradianceMaps = new LLCubeMapArray(*mIrradianceMaps, LL_IRRADIANCE_MAP_RESOLUTION, mReflectionProbeCount);
                // </FS:Trish>
            }
            else
// <FS:Trish> Reflections: Probe irradiance as 9 SH coefficients instead of a convolved cubemap
#endif
// </FS:Trish>
            {
                mTexture = new LLCubeMapArray();

                static LLCachedControl<bool> render_hdr(gSavedSettings, "RenderHDREnabled", true);

                // store mReflectionProbeCount+2 cube maps, final two cube maps are used for render target and radiance map generation
                // source)
                // <FS:Trish> Reflections: Probe irradiance as 9 SH coefficients instead of a convolved cubemap
                //mTexture->allocate(mProbeResolution, 3, mReflectionProbeCount + 2, true, render_hdr);
//
                //mIrradianceMaps = new LLCubeMapArray();
                //mIrradianceMaps->allocate(LL_IRRADIANCE_MAP_RESOLUTION, 3, mReflectionProbeCount, false, render_hdr);
                // </FS:Trish>
                // <FS:Trish> FSRenderProbeRefreshBlend: and its spare cubes
                //mTexture->allocate(mProbeResolution, 3, mReflectionProbeCount + 2, true, render_hdr);
                mTexture->allocate(mProbeResolution, 3, mReflectionProbeCount + 2 + fs_extra, true, render_hdr);
                // </FS:Trish>
            }
        }

        // reset probe state
        mUpdatingFace = 0;
        mUpdatingProbe = nullptr;
        mRadiancePass = false;
        mRealtimeRadiancePass = false;
        // <FS:Trish>
        mRealtimeProbe = nullptr;
        mRealtimeFace = 0;
        // </FS:Trish>

        // if default probe already exists, remember whether or not it's complete (SL-20498)
        //bool default_complete = mDefaultProbe.isNull() ? false : mDefaultProbe->mComplete; // <FS:Trish/> SH storage was reallocated

        for (auto& probe : mProbes)
        {
            probe->mLastUpdateTime = 0.f;
            probe->mComplete = false;
            probe->mProbeIndex = -1;
            probe->mCubeArray = nullptr;
            probe->mCubeIndex = -1;
            probe->mNeighbors.clear();
            // <FS:Trish> Reflections: Guard probe sampling and SSR tracing against NaN and index overflow
            probe->mNeighborRadius = -1.f; // list cleared, so it describes nothing
            // </FS:Trish>
            probe->mFadeIn = 0;
            // <FS:Trish> Reflections: Guard probe sampling and SSR tracing against NaN and index overflow
            // Both of these decide whether a probe is allowed to render, so a reset that left
            // them standing could not clear a probe that was stuck on either -- and this is the
            // path a teleport, a sky change or a probe-count change goes through, which is
            // exactly where someone would expect to get their probes back.
            probe->mOccluded = false;
            probe->mInsideManualProbe = false;
            // </FS:Trish>
            probe->mOccludedResults = 0; // <FS:Trish/>
        }

        fsOnHardReset(); // <FS:Trish/> the cube array may have just been reallocated

        mCubeFree.clear();
        initCubeFree();

        if (mDefaultProbe.isNull())
        {
            llassert(mProbes.empty()); // default probe MUST be the first probe created
            mDefaultProbe = new LLReflectionMap();
            mProbes.push_back(mDefaultProbe);
        }

        llassert(mProbes[0] == mDefaultProbe);

        mDefaultProbe->mCubeIndex = 0;
        mDefaultProbe->mCubeArray = mTexture;
        mDefaultProbe->mDistance = 64.f;
        mDefaultProbe->mRadius = 4096.f;
        mDefaultProbe->mProbeIndex = 0;
        //mDefaultProbe->mComplete = default_complete; // <FS:Trish>
        mDefaultProbe->mComplete = false; // </FS:Trish>

        touch_default_probe(mDefaultProbe);
    }

    if (mVertexBuffer.isNull())
    {
        U32 mask = LLVertexBuffer::MAP_VERTEX;
        LLPointer<LLVertexBuffer> buff = new LLVertexBuffer(mask);
        buff->allocateBuffer(4, 0);

        LLStrider<LLVector3> v;

        buff->getVertexStrider(v);

        // <FS:Trish> Render: Port Alchemy PBR BRDF and occlusion corrections
        // NOTE: z=-1 is load-bearing. radianceGenV/irradianceGenV use this position for BOTH
        // the clip-space gl_Position AND (rotated by modelview) the cubemap SAMPLE DIRECTION,
        // so z is the forward axis of the convolution -- do NOT flatten it. The clip-volume
        // conflict under reverse-Z (z=-1 is outside ZERO_TO_ONE) is resolved in the shaders,
        // which remap only the output clip z while keeping the direction from this raw z=-1.
        // </FS:Trish>
        v[0] = LLVector3(-1, -1, -1);
        v[1] = LLVector3(1, -1, -1);
        v[2] = LLVector3(-1, 1, -1);
        v[3] = LLVector3(1, 1, -1);

        buff->unmapBuffer();

        mVertexBuffer = buff;
    }
}

void LLReflectionMapManager::cleanup()
{
    mVertexBuffer = nullptr;
    mRenderTarget.release();

    mMipChain.clear();

    mTexture = nullptr;
    // <FS:Trish> Reflections: Probe irradiance as 9 SH coefficients instead of a convolved cubemap
    //mIrradianceMaps = nullptr;
    mSHCoeffs.release();
    // </FS:Trish>

    mProbes.clear();
    mKillList.clear();
    mCreateList.clear();

    mReflectionMaps.clear();
    mUpdatingFace = 0;

    mDefaultProbe = nullptr;
    mUpdatingProbe = nullptr;
    fsCleanup(); // <FS:Trish/> realtime probe, FSProbeBlend and FSProbeRelight

    // <FS:Trish> Render: Port Alchemy PBR BRDF and occlusion corrections
    //glDeleteBuffers(1, &mUBO);
    //mUBO = 0;
    if (mUBO != 0)
    {
        glDeleteBuffers(1, &mUBO);
        mUBO = 0;
    }
    // </FS:Trish>

    cleanupQueryPool();

    // note: also called on teleport (not just shutdown), so make sure we're in a good "starting" state
    initCubeFree();
}

void LLReflectionMapManager::cleanupQueryPool()
{
    if (!mQueryPool.empty())
    {
        LL_PROFILE_ZONE_NAMED_CATEGORY_DISPLAY("cleanup query pool");
        std::vector<GLuint> queries(mQueryPool.begin(), mQueryPool.end());
        glDeleteQueries(static_cast<GLsizei>(queries.size()), queries.data());
        mQueryPool.clear();
    }
}

void LLReflectionMapManager::doOcclusion()
{
    LLVector4a eye;
    eye.load3(LLViewerCamera::instance().getOrigin().mV);

    for (auto& probe : mProbes)
    {
        // <FS:Trish> Reflections: Guard probe sampling and SSR tracing against NaN and index overflow
        //if (probe != nullptr && probe != mDefaultProbe)
        if (probe.isNull() || probe == mDefaultProbe)
        // </FS:Trish>
        {
            // <FS:Trish> Reflections: Guard probe sampling and SSR tracing against NaN and index overflow
            continue;
            // </FS:Trish>
        }

        if (fs_probe_not_occludable(probe)) { continue; } // <FS:Trish/> no cube data or not relevant (fsreflectionmapmanager.cpp)

        // <FS:Trish>
        //probe->doOcclusion(eye);
        probe->mInView = LLViewerCamera::getInstance()->sphereInFrustum(LLVector3(probe->mOrigin.getF32ptr()), probe->mRadius) != 0;
        probe->doOcclusion(eye, probe->mInView);
        // </FS:Trish>
    }
}

void LLReflectionMapManager::forceDefaultProbeAndUpdateUniforms(bool force)
{
    // <FS:Trish> Reflections: Guard probe sampling and SSR tracing against NaN and index overflow
    //static std::vector<bool> mProbeWasOccluded;
    // Saved against the probe itself rather than against its position in mProbes. The list can
    // gain or lose entries between the two calls -- the create and kill lists are drained in
    // update(), and a probe can be dropped the moment nothing outside the manager holds it --
    // and an index-keyed restore then hands one probe's occlusion state to another. The
    // LLPointer also keeps every saved probe alive until the restore.
    static std::vector<std::pair<LLPointer<LLReflectionMap>, bool> > sSavedOcclusion;
    // </FS:Trish>

    if (force)
    {
        // <FS:Trish> Reflections: Guard probe sampling and SSR tracing against NaN and index overflow
        //llassert(mProbeWasOccluded.empty());
        llassert(sSavedOcclusion.empty());
        // </FS:Trish>

        // <FS:Trish> Reflections: Guard probe sampling and SSR tracing against NaN and index overflow
        //for (size_t i = 0; i < mProbes.size(); ++i)
        for (auto& probe : mProbes)
        // </FS:Trish>
        {
            // <FS:Trish> Reflections: Guard probe sampling and SSR tracing against NaN and index overflow
            //auto& probe = mProbes[i];
            //mProbeWasOccluded.push_back(probe->mOccluded);
            //if (probe != nullptr && probe != mDefaultProbe)
            sSavedOcclusion.emplace_back(probe, probe->mOccluded);
            if (probe != mDefaultProbe)
            // </FS:Trish>
            {
                probe->mOccluded = true;
            }
        }

        updateUniforms();
    }
    else
    {
        // <FS:Trish> Reflections: Guard probe sampling and SSR tracing against NaN and index overflow
        //llassert(mProbes.size() == mProbeWasOccluded.size());
//
        //const size_t n = llmin(mProbes.size(), mProbeWasOccluded.size());
        //for (size_t i = 0; i < n; ++i)
        for (auto& saved : sSavedOcclusion)
        // </FS:Trish>
        {
            // <FS:Trish> Reflections: Guard probe sampling and SSR tracing against NaN and index overflow
            //auto& probe = mProbes[i];
            //llassert(probe->mOccluded == (probe != mDefaultProbe));
            //probe->mOccluded = mProbeWasOccluded[i];
            saved.first->mOccluded = saved.second;
            // </FS:Trish>
        }
        // <FS:Trish> Reflections: Guard probe sampling and SSR tracing against NaN and index overflow
        //mProbeWasOccluded.clear();
        //mProbeWasOccluded.shrink_to_fit();
        sSavedOcclusion.clear();
        sSavedOcclusion.shrink_to_fit();
        // </FS:Trish>
    }
}
