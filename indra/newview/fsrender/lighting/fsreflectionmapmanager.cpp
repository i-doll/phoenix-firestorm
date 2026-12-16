/**
 * @file fsreflectionmapmanager.cpp
 * @brief Firestorm additions to LLReflectionMapManager: probe slot retention and eviction, cull logging,
 * sky invalidation, manual probe eclipses, SH irradiance projection, realtime face spreading, unchanged-probe
 * skipping, irradiance reuse and probe sampling uniforms. Split from llreflectionmapmanager.cpp
 * (2026-12-11), code moved unchanged. The members are declared in llreflectionmapmanager.h.
 *
 * $LicenseInfo:firstyear=2026&license=viewerlgpl$
 * Phoenix Firestorm Viewer Source Code
 * Copyright (C) 2026, The Phoenix Firestorm Project, Inc.
 *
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
 * The Phoenix Firestorm Project, Inc., 1831 Oakwood Drive, Fairmont, Minnesota 56031-3225 USA
 * http://www.firestormviewer.org
 * $/LicenseInfo$
 */

#include "llviewerprecompiledheaders.h"

#include "fsrender/lighting/fsreflectionmapmanager.h"

#include <map>
#include <sstream>

#include "llreflectionmapmanager.h"

#include "llappviewer.h"
#include "lltexturefetch.h" // FSPerfProbeSkipUnchanged: the pending texture requests
#include "lldrawable.h"
#include "llenvironment.h"
#include "llformat.h"
#include "llglslshader.h"
#include "llrender.h"
#include "llshadermgr.h"
#include "llspatialpartition.h"
#include "llvertexbuffer.h"
#include "llviewercamera.h"
#include "llviewercontrol.h"
#include "llviewerobject.h"
#include "llviewerregion.h"
#include "llviewershadermgr.h"
#include "llvovolume.h"
#include "llworld.h"
#include "pipeline.h"
#include "fsrender/environment/fsfoginterior.h" // FSRenderProbeInteriorMask
#include "fsrender/lighting/fsprobeblend.h" // FSRenderProbeRefreshBlend
#include "fsrender/lighting/fsproberelight.h" // FSPerfProbeRelight
#include "fsrender/budget/fslighterwhilemoving.h" // FSRenderMovingProbeHold
#include "fsrender/budget/fsframebudget.h" // FSRenderFrameBudget
#include "llframetimer.h"

// ProbeCull logging state
namespace
{
    std::map<std::string, U32> sCullCounts;
    F32 sLastCullSummary = 0.f;

    const char* probe_type_name(const LLReflectionMap* probe)
    {
        if (probe->mViewerObject)
        {
            return "manual";
        }
        if (probe->mOrphaned)
        {
            return "orphan";
        }
        return probe->mGroup ? "auto" : "terrain";
    }
}

// Importance-weighted update order (FSPerfProbeUpdatePriority), used by update_score in llreflectionmapmanager.cpp
// How much a refresh of this probe is worth per second of age: probes the camera can see and
// probes close to it go stale visibly, an off-screen probe 100 m away hardly at all. Age is a
// factor, not a term, so a probe nobody looks at still climbs the queue and is never starved.
F32 update_importance(LLReflectionMap* p)
{
    constexpr F32 OFFSCREEN_WEIGHT = 0.25f;
    constexpr F32 DISTANCE_FALLOFF = 32.f; // metres at which importance halves
    F32 w = p->mInView ? 1.f : OFFSCREEN_WEIGHT;
    return w / (1.f + llmax(p->mDistance, 0.f) / DISTANCE_FALLOFF);
}

// Sky change and the ProbeCull summary, once per update() (called from LLReflectionMapManager::update)
void LLReflectionMapManager::updateInvalidationAndCullLog()
{
    // Sky change (see invalidate())
    if (mInvalidate)
    {
        mInvalidate = false;
        mEnvValid = false; // a new sky: the next version check moves the version on (FSPerfProbeReuseIrradiance, FSPerfProbeSlowSky)
        // Any partial cube may contain faces from the old environment.
        mUpdatingProbe = nullptr;
        mUpdatingFace = 0;
        mRadiancePass = false;
        mFSUrgentProbeUpdate = false;
        mRealtimeProbe = nullptr;
        mRealtimeFace = 0;
        mRealtimeRadiancePass = false;
        for (auto& probe : mProbes)
        {
            probe->mLastUpdateTime = 0.f;
        }
        if (cullLogEnabled())
        {
            LL_INFOS("ProbeCull") << "+invalidated " << mProbes.size() << " probes (sky change), regenerating in place" << LL_ENDL;
        }
    }

    if (cullLogEnabled() && (gFrameTimeSeconds - sLastCullSummary) > 5.f)
    {
        sLastCullSummary = gFrameTimeSeconds;
        if (!sCullCounts.empty())
        {
            U32 with_slot = 0, in_view = 0, occluded = 0;
            for (auto& probe : mProbes)
            {
                with_slot += probe->mCubeIndex != -1 ? 1 : 0;
                in_view += probe->mInView ? 1 : 0;
                occluded += probe->mOccluded ? 1 : 0;
            }

            std::ostringstream counts;
            for (const auto& [reason, count] : sCullCounts)
            {
                counts << " [" << reason << ": " << count << "]";
            }
            LL_INFOS("ProbeCull") << "last 5s:" << counts.str() << " -- probes " << mProbes.size() << ", with slot " << with_slot
                << " of " << mReflectionProbeCount << ", in view " << in_view << ", occluded " << occluded << LL_ENDL;
            sCullCounts.clear();
        }
    }
}

// Occlusion reset, manual probe eclipses, and each probe's distance and in-view state, once per update()
// before the probes are sorted (called from LLReflectionMapManager::update)
void LLReflectionMapManager::updateProbeVisibility(const LLVector4a& camera_pos)
{
    // Reflections: Guard probe sampling and SSR tracing against NaN and index overflow
    // Occlusion state only means anything for as long as the queries that produce it keep
    // running, and they stop whenever LLPipeline::sUseOcclusion drops out of its "query"
    // level -- the UseOcclusion setting, a feature-table veto, or simply turning on wireframe.
    // Nothing used to clear mOccluded when that happened, so every probe that was occluded at
    // that instant stayed occluded for the rest of the session: dropped by getReflectionMaps,
    // skipped by the neighbour packer, and unable to recover, because recovering needs a query
    // result and no query would ever run again. The one probe that escaped was whichever one
    // the camera stood inside, since that path answers false before issuing anything.
    if (LLPipeline::sUseOcclusion <= 1)
    {
        for (auto& probe : mProbes)
        {
            probe->mOccluded = false;
        }
    }

    // Make probes track the viewer objects they are attached to, then work out which automatic
    // probes a manual probe has made redundant.
    //
    // An automatic probe is a fallback for space nobody placed a probe in. Where a placed probe
    // has swallowed its whole influence volume it can no longer change a single pixel -- see
    // eclipses() for what "swallowed" has to mean for that to be true of each volume shape --
    // so the cube slot and the place in the update queue it holds are pure waste. Only probes
    // that are actually rendering get to evict anything, or a probe still generating would
    // leave a hole where the one it displaced used to be.
    {
        LL_PROFILE_ZONE_NAMED_CATEGORY_DISPLAY("rmmu - manual eclipse");

        // Slack, applied in whichever direction preserves the current state: a probe sitting on
        // the boundary of a manual probe that is moving would otherwise flip every frame, and
        // each flip costs it a full twelve-pass regeneration.
        const F32 ECLIPSE_HYSTERESIS = 0.5f;

        std::vector<LLReflectionMap*> manual_probes;

        // Every automatic probe against every manual one each frame showed up in idle profiles.
        // Probes move slowly and the hysteresis absorbs a short delay, so classify a few times a second,
        // or right away when probes come or go. Following the viewer objects stays per frame.
        constexpr F32 ECLIPSE_CHECK_INTERVAL = 0.25f;
        static F32 last_eclipse_check = -1.f;
        static size_t last_probe_count = 0;
        const bool check_eclipses = mProbes.size() != last_probe_count ||
            gFrameTimeSeconds - last_eclipse_check >= ECLIPSE_CHECK_INTERVAL || gFrameTimeSeconds < last_eclipse_check;
        if (check_eclipses)
        {
            last_eclipse_check = gFrameTimeSeconds;
            last_probe_count = mProbes.size();
        }

        // Reflections: Guard probe sampling and SSR tracing against NaN and index overflow
        for (auto& probe : mProbes)
        {
            probe->syncToViewerObject();

            if (check_eclipses &&
                // Reflections: Guard probe sampling and SSR tracing against NaN and index overflow
                probe != mDefaultProbe && probe->mViewerObject && probe->mComplete &&
                probe->mCubeIndex != -1 && probe->mFadeIn >= 1.f && probe->isRelevant())
            {
                manual_probes.push_back(probe);
            }
        }

        for (auto& probe : mProbes)
        {
            if (!check_eclipses)
            {
                break;
            }
            // Reflections: Guard probe sampling and SSR tracing against NaN and index overflow
            if (probe == mDefaultProbe || probe->mViewerObject)
            { // only automatic probes are ever displaced
                continue;
            }

            F32 margin = probe->mInsideManualProbe ? ECLIPSE_HYSTERESIS : -ECLIPSE_HYSTERESIS;

            bool eclipsed = false;
            for (auto* manual : manual_probes)
            {
                if (manual->eclipses(probe, margin))
                {
                    eclipsed = true;
                    break;
                }
            }

            if (eclipsed != probe->mInsideManualProbe)
            {
                logCull(eclipsed ? "eclipsed by manual probe" : "+un-eclipsed (manual probe gone)", probe);
            }
            // Reflections: Guard probe sampling and SSR tracing against NaN and index overflow
            probe->mInsideManualProbe = eclipsed;
        }
    }

    // Update distance to camera for all probes.
    //
    // This has to happen before the sort below, before the cube slot handout that follows it,
    // and before check_priority's tie-break -- all three consume mDistance. It used to be done
    // inside the scheduling loop further down, one frame after the sort that reads it, and only
    // for probes that loop did not skip: an irrelevant probe, or any probe at all while paused,
    // kept whatever value it last held and sorted on that. A newly created probe holds -1, which
    // is nearer than anything real.
    LLViewerCamera* camera = LLViewerCamera::getInstance();
    // Reflections: Guard probe sampling and SSR tracing against NaN and index overflow
    for (auto& probe : mProbes)
    {
        // On screen! Spare the poor probe. A few meters of margin, so a probe at the edge of the view
        // doesn't jump between the front and the back of the slot order as the camera turns a little.
        constexpr F32 IN_VIEW_MARGIN = 8.f;
        probe->mInView = probe == mDefaultProbe ||
            camera->sphereInFrustum(LLVector3(probe->mOrigin.getF32ptr()), probe->mRadius + IN_VIEW_MARGIN) != 0;
        // The cube slot order holds a probe as in view for a while after it leaves the view (see CompareProbeDistance)
        constexpr F32 FS_PROBE_IN_VIEW_HOLD = 10.f;
        if (probe->mInView)
        {
            probe->mFSLastInViewTime = gFrameTimeSeconds;
        }
        probe->mFSRecentlyInView = probe->mInView || (gFrameTimeSeconds - probe->mFSLastInViewTime) < FS_PROBE_IN_VIEW_HOLD;

        // Reflections: Guard probe sampling and SSR tracing against NaN and index overflow
        if (probe == mDefaultProbe)
        {
            // 64m for the purposes of prioritization once it has been generated once, and a
            // hard boost while it has not
            probe->mDistance = probe->mComplete ? 64.f : -4096.f;
            continue;
        }

        if (!probe->isRelevant())
        { // sorts to the very back, so the release pass below reclaims its cube slot -- that
          // pass only ever looks past mReflectionProbeCount, so a probe that stopped mattering
          // while close to the camera used to hold its slot indefinitely
            probe->mDistance = FLT_MAX;
            probe->mInView = false; // or the in-view ordering would sort it ahead of relevant ones
            probe->mFSRecentlyInView = false;
            // Reflections: Guard probe sampling and SSR tracing against NaN and index overflow
            continue;
        }

        LLVector4a d;
        d.setSub(camera_pos, probe->mOrigin);
        probe->mDistance = d.getLength3().getF32() - probe->mRadius;
    }
}

// Probe culling stability
//static
bool LLReflectionMapManager::cullLogEnabled()
{
    static LLCachedControl<bool> enabled(gSavedSettings, "FSDebugReflectionProbeCulls", false);
    return enabled;
}

//static
void LLReflectionMapManager::logCull(const char* reason, const LLReflectionMap* probe)
{
    if (!probe || !cullLogEnabled())
    {
        return;
    }

    ++sCullCounts[reason];

    if (!probe->mInView)
    { 
        return;
    }

    const F32* o = probe->mOrigin.getF32ptr();
    LL_INFOS("ProbeCull") << reason << ": " << probe_type_name(probe) << " probe " << (const void*)probe
        << " at <" << o[0] << ", " << o[1] << ", " << o[2] << "> radius " << probe->mRadius
        << " distance " << probe->mDistance << " slot " << probe->mCubeIndex
        << " complete " << probe->mComplete << LL_ENDL;
}

void LLReflectionMapManager::invalidate()
{
    mInvalidate = true;
}

void LLReflectionMapManager::clearSlotOwners()
{
    for (auto& probe : mProbes)
    {
        probe->mRetainedCubeIndex = -1;
        probe->mRetainedComplete = false;
    }
    mSlotOwner.assign(mReflectionProbeCount + 2, nullptr);
}

void LLReflectionMapManager::assignCubeIndex(LLReflectionMap* probe)
{
    S32 idx = -1;
    bool reclaimed = false;

    // Retake same slot if no one took it.
    const S32 retained = probe->mRetainedCubeIndex;
    if (retained > 0 && retained < (S32)mSlotOwner.size() && mSlotOwner[retained] == probe)
    {
        auto iter = std::find(mCubeFree.begin(), mCubeFree.end(), retained);
        if (iter != mCubeFree.end())
        {
            mCubeFree.erase(iter);
            idx = retained;
            reclaimed = true;
        }
    }

    if (idx == -1)
    {
        idx = allocateCubeIndex();
        if (idx <= 0)
        {
            return;
        }
        if (idx < (S32)mSlotOwner.size() && mSlotOwner[idx] && mSlotOwner[idx] != probe)
        { // the probe that held this slot loses what it left in it
            mSlotOwner[idx]->mRetainedCubeIndex = -1;
            mSlotOwner[idx]->mRetainedComplete = false;
        }
    }

    probe->mCubeArray = mTexture;
    probe->mCubeIndex = idx;
    if (idx < (S32)mSlotOwner.size())
    {
        mSlotOwner[idx] = probe;
    }

    if (reclaimed)
    {
        probe->mComplete = probe->mRetainedComplete;
        if (probe->mComplete)
        { // The probe was always correct, so don't fade it back in from nothing!
            probe->mFadeIn = 1.f;
        }
        logCull("+slot reclaimed", probe);
    }
    else
    {
        logCull("+slot assigned (regenerating)", probe);
    }

    probe->mRetainedCubeIndex = -1;
    probe->mRetainedComplete = false;
}

void LLReflectionMapManager::releaseCubeIndex(LLReflectionMap* probe, const char* reason)
{
    logCull(reason, probe);

    // Pushed to the back
    mCubeFree.push_back(probe->mCubeIndex);
    probe->mRetainedCubeIndex = probe->mCubeIndex;
    probe->mRetainedComplete = probe->mComplete;

    probe->mCubeArray = nullptr;
    probe->mCubeIndex = -1;
    probe->mComplete = false;
    probe->mFadeIn = 0;
    // Cleared with the rest of the render.
    probe->mOccluded = false;
    probe->mOccludedResults = 0;
}

bool LLReflectionMapManager::evictCubeIndex(U32 budget)
{
    LLReflectionMap* victim = nullptr;

    // mProbes is sorted placed-first then by distance. 
    // We most certainly never want to kill manually placed probes over all the autoprobes.
    for (U32 i = (U32)mProbes.size(); i-- > budget && i > 0; )
    {
        LLReflectionMap* probe = mProbes[i];
        if (probe->mCubeIndex == -1 || probe == mUpdatingProbe)
        {
            continue;
        }

        if (!victim)
        {
            victim = probe;
        }

        // not seen for a while, rather than just out of view this frame (see CompareProbeDistance)
        if (!probe->mFSRecentlyInView)
        {
            victim = probe;
            break;
        }
    }

    if (!victim)
    {
        return false;
    }

    releaseCubeIndex(victim, "slot evicted (over budget)");
    return true;
}

// The irradiance pass of a probe update, projected onto SH coefficients (called from
// LLReflectionMapManager::updateProbeFace on face 5)
void LLReflectionMapManager::projectIrradianceSH(LLReflectionMap* probe, S32 sourceIdx)
{
    LL_PROFILE_GPU_ZONE("probe sh project");

    // Nine coefficients replace the 16x16x6 irradiance cubemap this used to convolve.
    // The old pass re-integrated the environment once per output texel; this integrates
    // it once, into the only nine numbers irradiance actually has.
    //
    // Integrate a mip whose faces are mSHProjectionRes, not mip 0. Averaging texels
    // before an integral does not change the integral, and the target basis cannot
    // represent anything the finer mip would add.
    S32 sh_mip = 0;
    U32 sh_res = mProbeResolution;
    while (sh_res > mSHProjectionRes && (size_t)(sh_mip + 1) < mMipChain.size())
    {
        sh_res >>= 1;
        ++sh_mip;
    }

    const bool fs_blend = FSProbeBlend::beginIrradiance(*this, probe); // FSRenderProbeRefreshBlend

    gSHProjectionProgram.bind();
    static LLStaticHashedString sSourceIdx("sourceIdx");
    static LLStaticHashedString sMipLevel("mipLevel");
    static LLStaticHashedString sWidth("u_width");
    S32 channel = gSHProjectionProgram.enableTexture(LLShaderMgr::REFLECTION_PROBES, LLTexUnit::TT_CUBE_MAP_ARRAY);
    mTexture->bind(channel);

    gSHProjectionProgram.uniform1i(sSourceIdx, sourceIdx);
    gSHProjectionProgram.uniform1f(sMipLevel, (GLfloat)sh_mip);
    gSHProjectionProgram.uniform1i(sWidth, (S32)sh_res);
    // FSRenderProbeSHBoost and FSRenderProbeSHAdaptiveDering, applied as the probe is projected
    {
        static LLCachedControl<bool> sh_boost(gSavedSettings, "FSRenderProbeSHBoost", false);
        static LLCachedControl<F32> sh_boost_strength(gSavedSettings, "FSRenderProbeSHBoostStrength", 0.25f);
        static LLCachedControl<bool> sh_adaptive(gSavedSettings, "FSRenderProbeSHAdaptiveDering", false);
        static LLStaticHashedString sSHRefine("fs_sh_refine");
        gSHProjectionProgram.uniform2f(sSHRefine, sh_boost ? llclamp((F32)sh_boost_strength, 0.f, 1.f) : 0.f,
                                       sh_adaptive ? 1.f : 0.f);
    }

    mSHCoeffs.bindTarget();
    // This probe owns one row and must not disturb any other, so the viewport is the
    // write mask -- the target is never cleared.
    glViewport(0, probe->mCubeIndex, LL_SH_COEFF_COUNT, 1);

    mVertexBuffer->setBuffer();
    mVertexBuffer->drawArrays(gGL.TRIANGLE_STRIP, 0, 4);

    mSHCoeffs.flush();

    gSHProjectionProgram.unbind();

    // FSRenderProbeRefreshBlend: the new coefficients fade in over the next frames
    if (fs_blend)
    {
        FSProbeBlend::endIrradiance(*this, probe);
    }
}

// Reflections: Guard probe sampling and SSR tracing against NaN and index overflow
void renderReflectionProbe(LLReflectionMap* probe,
                           std::map<LLSpatialGroup*, int> group_count,
                           std::map<LLViewerObject*, int> object_count,
                           std::map<F32*, int> location_count)
{
    renderReflectionProbe(probe);
    if (!probe || !probe->isRelevant())
    {
        return;
    }

    const bool duplicate = (probe->mGroup && group_count[probe->mGroup] > 1)
                        || (probe->mViewerObject && object_count[probe->mViewerObject] > 1)
                        || location_count[probe->mOrigin.getF32ptr()] > 1;
    const bool manual = probe->mViewerObject != nullptr;
    const bool automatic = probe->mGroup != nullptr && !manual;
    gGL.diffuseColor4f(manual ? 1.f : 0.f, automatic ? 0.f : 1.f, automatic ? 1.f : 0.f, 1.f);
    glPointSize(duplicate ? 18.f : 9.f);
    gGL.begin(gGL.POINTS);
    gGL.vertex3fv(probe->mOrigin.getF32ptr());
    gGL.end();
    gGL.flush();
}

// Realtime probe faces spread over frames (FSPerfProbeRealtimeFacesPerFrame)
// Render the realtime probe a few faces per frame instead of all six. The faces collect in
// the realtime scratch cube, and only a finished cube is filtered into the probe's own slot
// (face 5 does that in updateProbeFace), so what the shaders sample is always a whole cube
// from one capture: there is no partly updated state to flicker.
void LLReflectionMapManager::updateRealtimeProbeSpread(LLReflectionMap* probe, U32 faces_per_frame)
{
    LL_PROFILE_ZONE_NAMED_CATEGORY_DISPLAY("rmmu - realtime spread");

    static LLVector4a sCaptureOrigin;

    // Finish a cube in progress before moving to another probe. Two dynamic probes at nearly
    // the same distance can swap places as "closest" from frame to frame, and restarting on
    // every swap would never complete a cube for either.
    if (mRealtimeFace != 0 && mRealtimeProbe && mRealtimeProbe != probe &&
        mRealtimeCubeIndex != -1 && mRealtimeProbe->mCubeIndex == mRealtimeCubeIndex &&
        mRealtimeProbe->getIsDynamic() && mRealtimeProbe->isRelevant())
    {
        probe = mRealtimeProbe;
    }

    // The scratch cube holds faces from earlier frames. They only belong together if they were
    // captured for this probe in this slot, so anything else starts the cube over.
    if (probe != mRealtimeProbe || probe->mCubeIndex != mRealtimeCubeIndex)
    {
        mRealtimeProbe = probe;
        mRealtimeCubeIndex = probe->mCubeIndex;
        mRealtimeFace = 0;
    }

    probe->autoAdjustOrigin();

    // Every face of one cube is captured from where the probe was when the cube began. A probe
    // riding a moving object would otherwise put each face at a different point and seam the
    // cube at the edges.
    if (mRealtimeFace == 0)
    {
        sCaptureOrigin = probe->mOrigin;
    }
    const LLVector4a live_origin = probe->mOrigin;
    probe->mOrigin = sCaptureOrigin;

    // store and override the value of "isRadiancePass", as the six-face path does
    const bool radiance_pass = isRadiancePass();
    mRadiancePass = mRealtimeRadiancePass;
    mRealtimeUpdating = true;

    const U32 faces = llclamp(faces_per_frame, 1U, 6U);
    for (U32 i = 0; i < faces; ++i)
    {
        updateProbeFace(probe, mRealtimeFace);
        if (++mRealtimeFace == 6)
        { // the cube is filtered; the next one is the other pass
            mRealtimeFace = 0;
            mRealtimeRadiancePass = !mRealtimeRadiancePass;
            break;
        }
    }

    mRealtimeUpdating = false;
    mRadiancePass = radiance_pass;
    probe->mOrigin = live_origin;
}

// Unchanged-probe skipping (FSPerfProbeSkipUnchanged)
namespace
{
    // Does any geometry inside an axis-aligned box rebuild after a given time? Prunes on each
    // group's extents (this node and all its children), so only the branches that reach the box
    // are walked.
    class FSProbeSceneChangeCheck : public OctreeTraveler
    {
    public:
        FSProbeSceneChangeCheck(const LLVector4a& center, F32 radius, F32 since)
            : mSince(since)
        {
            LLVector4a r;
            r.splat(radius);
            mMin.setSub(center, r);
            mMax.setAdd(center, r);
        }

        void traverse(const OctreeNode* node) override
        {
            if (mChanged || !node || node->getListenerCount() == 0)
            {
                return;
            }

            LLSpatialGroup* group = (LLSpatialGroup*)node->getListener(0);
            if (!group || group->isDead())
            {
                return;
            }

            const LLVector4a* ext = group->getExtents();
            if ((ext[0].greaterThan(mMax).getGatheredBits() & 0x7) ||
                (ext[1].lessThan(mMin).getGatheredBits() & 0x7))
            { // no part of this branch reaches the box
                return;
            }

            if (!group->isEmpty() &&
                (group->mLastUpdateTime > mSince || group->hasState(LLSpatialGroup::GEOM_DIRTY)))
            {
                mChanged = true;
                return;
            }

            OctreeTraveler::traverse(node);
        }

        void visit(const OctreeNode*) override {}

        LLVector4a mMin;
        LLVector4a mMax;
        F32 mSince;
        bool mChanged = false;
    };

    bool scene_changed_near(const LLReflectionMap* probe, F32 since)
    {
        LL_PROFILE_ZONE_SCOPED_CATEGORY_DISPLAY;

        // A probe sees past its influence volume, but what is close to it fills most of the
        // cube. Twice the radius, and never less than 8 m beyond it.
        const F32 reach = llmax(probe->mRadius * 2.f, probe->mRadius + 8.f);

        static const U32 partitions[] =
        {
            LLViewerRegion::PARTITION_TERRAIN,
            LLViewerRegion::PARTITION_TREE,
            LLViewerRegion::PARTITION_GRASS,
            LLViewerRegion::PARTITION_VOLUME,
        };

        for (LLViewerRegion* region : LLWorld::getInstance()->getRegionList())
        {
            if (!region)
            {
                continue;
            }

            for (U32 type : partitions)
            {
                LLSpatialPartition* part = region->getSpatialPartition(type);
                if (!part || !part->mOctree)
                {
                    continue;
                }

                FSProbeSceneChangeCheck check(probe->mOrigin, reach, since);
                check.traverse(part->mOctree);
                if (check.mChanged)
                {
                    return true;
                }
            }
        }

        return false;
    }
}

namespace
{
    // fs_probe_light_signature's rounding
    constexpr F32 LIGHT_SIG_POS_STEP_M = 0.1f;
    constexpr F32 LIGHT_SIG_WORN_POS_STEP_M = 0.5f;
    constexpr F32 LIGHT_SIG_ROT_STEP = 0.01f; // of a quaternion component: about a degree
}

// The local lights a probe's capture can see, as a hash: each light whose radius reaches into twice the probe's
// radius (at least 8 m past it, as scene_changed_near), by drawable, position, colour, intensity, radius, falloff
// and projector. A light switched, recoloured, moved or turned into a projector near the probe changes it; lights
// elsewhere in the scene don't. Unchanged-probe skipping and irradiance reuse used to give up whenever any local
// light existed anywhere, which in practice meant always: every probe in range was captured again on the refresh
// schedule while nothing changed.
// The values are rounded before they are hashed (position to 10 cm, 50 cm for a light worn by an avatar, colour,
// intensity, radius and falloff to about 2 %, a projector's rotation to about a degree): a light that only drifts by
// a hair, as worn lights do every frame while the avatar idles, no longer captures every probe near it again, and
// a probe's blurred reflection can't show a change that small.
U64 fs_probe_light_signature(const LLReflectionMap* probe)
{
    U64 h = 0xcbf29ce484222325ULL;
    auto mix = [&h](const void* data, size_t bytes)
    {
        const U8* p = (const U8*)data;
        for (size_t i = 0; i < bytes; ++i)
        {
            h = (h ^ p[i]) * 0x100000001b3ULL;
        }
    };
    const F32 reach = llmax(probe->mRadius * 2.f, probe->mRadius + 8.f);
    const LLVector3 origin(probe->mOrigin.getF32ptr());
    for (LLDrawable* drawable : gPipeline.getLights())
    {
        if (!drawable || drawable->isDead())
        {
            continue;
        }
        LLVOVolume* light = drawable->getVOVolume();
        if (!light || !light->getIsLight())
        {
            continue;
        }
        const LLVector3 pos = drawable->getPositionAgent();
        const F32 radius = light->getLightRadius();
        if (dist_vec_squared(pos, origin) > (reach + radius) * (reach + radius))
        {
            continue;
        }
        const LLDrawable* id = drawable;
        mix(&id, sizeof(id));
        // a value in whole steps of step (a step of 0 for a value that isn't finite)
        auto steps = [](F32 v, F32 step) -> S32 { return std::isfinite(v) ? (S32)std::floor(v / step + 0.5f) : 0; };
        // a value in steps of about 2 % of itself (64 steps an octave), for colours, intensity and sizes
        auto rel = [](F32 v) -> S32 { return v > 1.e-4f && std::isfinite(v) ? (S32)std::floor(std::log2(v) * 64.f + 0.5f) : -100000; };
        const F32 pos_step = light->isAttachment() ? LIGHT_SIG_WORN_POS_STEP_M : LIGHT_SIG_POS_STEP_M;
        const S32 at[3] = { steps(pos.mV[VX], pos_step), steps(pos.mV[VY], pos_step), steps(pos.mV[VZ], pos_step) };
        mix(at, sizeof(at));
        const LLColor3 color = light->getLightLinearColor();
        const S32 values[] = { rel(color.mV[VRED]), rel(color.mV[VGREEN]), rel(color.mV[VBLUE]), rel(light->getLightIntensity()),
                               rel(radius), rel(light->getLightFalloff()) };
        mix(values, sizeof(values));
        const bool spot = light->isLightSpotlight();
        mix(&spot, sizeof(spot));
        if (spot)
        {
            mix(light->getLightTextureID().mData, UUID_BYTES);
            const LLVector3& params = light->getSpotLightParams();
            const S32 spot_values[3] = { rel(params.mV[0]), rel(params.mV[1]), rel(params.mV[2]) };
            mix(spot_values, sizeof(spot_values));
            const LLQuaternion rot = drawable->getWorldRotation();
            const S32 turn[4] = { steps(rot.mQ[0], LIGHT_SIG_ROT_STEP), steps(rot.mQ[1], LIGHT_SIG_ROT_STEP),
                                  steps(rot.mQ[2], LIGHT_SIG_ROT_STEP), steps(rot.mQ[3], LIGHT_SIG_ROT_STEP) };
            mix(turn, sizeof(turn));
        }
    }
    return h;
}

// Once a frame: has the light the probes were captured under moved on? Sun or moon direction
// past a threshold angle, or sun, moon or ambient colour past 5%, bump the version. Sky swaps
// already go through invalidate().
void LLReflectionMapManager::updateEnvironmentVersion(F32 angle_threshold_deg)
{
    LLEnvironment& env = LLEnvironment::instance();
    LLSettingsSky::ptr_t sky = env.getCurrentSky();
    if (!sky)
    {
        return;
    }

    const LLVector3 sun = env.getSunDirection();
    const LLVector3 moon = env.getMoonDirection();
    const LLColor3 sun_col = sky->getSunDiffuse() + sky->getMoonDiffuse();
    const LLColor4 amb = sky->getTotalAmbient();
    const LLVector3 sun_color(sun_col.mV);
    const LLVector3 ambient(amb.mV[0], amb.mV[1], amb.mV[2]);

    bool changed = !mEnvValid;
    if (!changed)
    {
        const F32 cos_threshold = cosf(llclamp(angle_threshold_deg, 0.f, 90.f) * DEG_TO_RAD);
        changed = sun * mEnvSunDir < cos_threshold || moon * mEnvMoonDir < cos_threshold;

        auto drifted = [](const LLVector3& now, const LLVector3& then)
        {
            const F32 scale = llmax(llmax(then.mV[0], then.mV[1]), then.mV[2]) + 0.05f;
            return (now - then).length() > 0.05f * scale;
        };
        changed = changed || drifted(sun_color, mEnvSunColor) || drifted(ambient, mEnvAmbient);
    }

    if (changed)
    {
        mEnvValid = true;
        ++mEnvVersion;
        mEnvSunDir = sun;
        mEnvMoonDir = moon;
        mEnvSunColor = sun_color;
        mEnvAmbient = ambient;
    }
}

// FSPerfProbeReuseIrradiance: may this refresh keep the probe's irradiance (its spherical harmonics row) and
// render only the radiance faces? Only for a complete probe still in the slot whose row holds that
// irradiance, captured under the current light (environment version), less than
// FSPerfProbeIrradianceMaxAge seconds ago, with no geometry near it rebuilt since. Changes the octree walk
// doesn't see (a light switched, a texture arriving, water) are caught up by the age limit.
bool LLReflectionMapManager::reuseIrradiance(LLReflectionMap* probe)
{
    static LLCachedControl<F32> max_age(gSavedSettings, "FSPerfProbeIrradianceMaxAge", 60.f);
    // Light changes need not rebuild geometry, so recapture when the lights near the probe changed since
    // its irradiance was captured (not whenever any local light exists anywhere, which was always)
    //if (probe != mDefaultProbe && gPipeline.getLightCount() > 0)
    if (probe != mDefaultProbe && probe->mFSLightSig != probe->mFSIrradianceLightSig)
    {
        return false;
    }
    if (!probe->mComplete || probe->mFSIrradianceTime < 0.f || probe->mFSIrradianceIndex != probe->mCubeIndex ||
        probe->mFSIrradianceEnv != mEnvVersion)
    {
        return false;
    }
    const F32 age = gFrameTimeSeconds - probe->mFSIrradianceTime;
    if (age < 0.f || age >= (F32)max_age)
    {
        return false;
    }
    // the sky probe only sees sky, water, terrain and clouds, which the environment version covers
    return probe == mDefaultProbe || !scene_changed_near(probe, probe->mFSIrradianceTime);
}

// Every 30 s while FSPerfProbeReuseIrradiance is on: how many refreshes kept their irradiance
void LLReflectionMapManager::logIrradianceReuse()
{
    static LLCachedControl<bool> fs_reuse_irradiance(gSavedSettings, "FSPerfProbeReuseIrradiance", false);
    if (!fs_reuse_irradiance)
    {
        return;
    }
    static LLFrameTimer timer;
    if (timer.getElapsedTimeF32() < 30.f)
    {
        return;
    }
    timer.reset();
    LL_INFOS("FSProbes") << "Reflection probes, last 30 s: " << mFSIrradianceMade << " irradiance passes rendered, "
                         << mFSIrradianceReused << " refreshes kept their irradiance (6 faces each saved)" << LL_ENDL;
    mFSIrradianceMade = 0;
    mFSIrradianceReused = 0;
}

// True if a complete static probe would capture the same picture again: the light has not
// moved on since its capture began, no geometry near it has rebuilt, and it is younger than
// max_stale (capped at 30 s while textures are still downloading, since a texture arriving
// changes the picture without rebuilding anything).
bool LLReflectionMapManager::isProbeUnchanged(LLReflectionMap* probe, F32 max_stale)
{
    // Geometry checks alone cannot detect every local light change: the lights near the probe are
    // checked with them below, rather than giving up whenever any local light exists anywhere (always)
    //if (gPipeline.getLightCount() > 0)
    //{
    //    return false;
    //}
    if (!probe->mComplete || probe == mDefaultProbe || probe->getIsDynamic() || probe->mFSUpdateStart < 0.f)
    {
        return false;
    }

    constexpr F32 TEXTURE_SETTLE_STALE = 30.f;
    const F32 stale = mTexturesPending ? llmin(max_stale, TEXTURE_SETTLE_STALE) : max_stale;
    if (gFrameTimeSeconds - probe->mLastUpdateTime >= stale || gFrameTimeSeconds < probe->mLastUpdateTime)
    {
        return false;
    }

    if (probe->mFSEnvVersion != mEnvVersion || probe->mFSSceneDirty)
    {
        return false;
    }

    // The octree walk is cached per probe and rate limited per frame. A probe over the frame's
    // budget keeps its last answer for a frame or two.
    constexpr F32 SCENE_CHECK_INTERVAL = 2.f;
    constexpr U32 SCENE_CHECKS_PER_FRAME = 4;
    const F32 since_check = gFrameTimeSeconds - probe->mFSSceneCheckTime;
    if ((since_check >= SCENE_CHECK_INTERVAL || since_check < 0.f) && mSceneChecksThisFrame < SCENE_CHECKS_PER_FRAME)
    {
        ++mSceneChecksThisFrame;
        probe->mFSSceneCheckTime = gFrameTimeSeconds;
        probe->mFSSceneDirty = scene_changed_near(probe, probe->mFSUpdateStart) ||
                               fs_probe_light_signature(probe) != probe->mFSLightSig; // the lights near it
    }

    return !probe->mFSSceneDirty;
}

// Probe sampling uniforms (FSRenderProbeBlendSmooth and FSRenderProbeSHDering).
// These do not live in the UBO and are applied to the bound shader from setUniforms
// (LLPipeline::bindReflectionProbes). The blend-curve uniform retains its lazy update.
void LLReflectionMapManager::applyProbeShaderUniforms()
{
    // FSRenderProbeSHDering: the local probes' irradiance window (evalSHIrradiance in reflectionProbeF.glsl).
    // Set on every bind, before the early return below: a program that never gets it reads 0, the full kernel.
    static LLCachedControl<F32> sh_dering(gSavedSettings, "FSRenderProbeSHDering", 1.f);
    // FSRenderProbeSHAdaptiveDering: the projection windows each probe as much as it needs, so no fixed window here.
    // FSRenderProbeParallaxRoughness and FSRenderHorizonCone ride along: every program that samples the probes
    // (deferred lighting, PBR alpha) binds them through here.
    static LLCachedControl<bool> sh_adaptive(gSavedSettings, "FSRenderProbeSHAdaptiveDering", false);
    static LLCachedControl<bool> parallax_rough(gSavedSettings, "FSRenderProbeParallaxRoughness", false);
    static LLCachedControl<bool> horizon_cone(gSavedSettings, "FSRenderHorizonCone", false);
    static LLCachedControl<F32> horizon_cone_strength(gSavedSettings, "FSRenderHorizonConeStrength", 1.f);
    if (LLGLSLShader* shader = LLGLSLShader::sCurBoundShaderPtr)
    {
        static LLStaticHashedString sSHDering("fs_probe_sh_dering");
        static LLStaticHashedString sParallaxRough("fs_probe_parallax_rough");
        static LLStaticHashedString sHorizonCone("fs_horizon_cone");
        //shader->uniform1f(sSHDering, llclamp((F32)sh_dering, 0.f, 1.f));
        shader->uniform1f(sSHDering, sh_adaptive ? 0.f : llclamp((F32)sh_dering, 0.f, 1.f));
        shader->uniform1f(sParallaxRough, parallax_rough ? 1.f : 0.f);
        shader->uniform1f(sHorizonCone, horizon_cone ? llclamp((F32)horizon_cone_strength, 0.f, 1.f) : 0.f);
        // FSRenderProbeInteriorMask: the roof map and its uniforms (fsfoginterior.cpp)
        FSFogInterior::uploadProbeInteriorMask(*shader);
    }
    static LLCachedControl<F32> blend_smooth(gSavedSettings, "FSRenderProbeBlendSmooth", 0.f);
    const F32 smooth = llclamp((F32)blend_smooth, 0.f, 1.f);
    if (smooth <= 0.f && !mBlendUniformTouched)
    {
        return;
    }
    mBlendUniformTouched = true;

    LLGLSLShader* shader = LLGLSLShader::sCurBoundShaderPtr;
    if (shader)
    {
        static LLStaticHashedString sBlendSmooth("probe_blend_smooth");
        shader->uniform1f(sBlendSmooth, smooth);
    }
}

// Render: Port Alchemy PBR BRDF and occlusion corrections
#if !LL_RELEASE_FOR_DOWNLOAD
namespace
{
    // Validate the scalar tail against the shader uniform block layout.
    const bool s_probe_layout_registered = []
    {
#define LL_PROBE_LAYOUT(m) \
        { -1, #m, (U32)offsetof(LLReflectionMapManager::ReflectionProbeData, m), false }
        LLGLSLShader::registerEngineBlockLayout("ReflectionProbes",
        {
            LL_PROBE_LAYOUT(refmapCount),
            LL_PROBE_LAYOUT(heroShape),
            LL_PROBE_LAYOUT(heroMipCount),
            LL_PROBE_LAYOUT(heroProbeCount),
        });
#undef LL_PROBE_LAYOUT
        return true;
    }();
}
#endif // !LL_RELEASE_FOR_DOWNLOAD

// Importance-weighted update order (FSPerfProbeUpdatePriority), set once per update()
bool sImportancePriority = false;
// A probe in view has a slot but no map yet: refreshes of complete probes wait (set once per update())
bool sMissingInView = false;

// The rest of this file holds parts of LLReflectionMapManager::update() and the other members of
// llreflectionmapmanager.cpp, moved here unchanged (2026-12-11) and called from where they stood.

// FSRenderProbeNewFacesPerFrame: a probe in view that has no map yet renders several cube faces a
// frame instead of one, so it shows after 2 frames (6 faces) rather than 12. Refreshes of complete probes
// stay at one face a frame.
// (was the run_probe_faces lambda in update())
void LLReflectionMapManager::fsRunProbeFaces()
{
    static LLCachedControl<U32> fs_new_faces(gSavedSettings, "FSRenderProbeNewFacesPerFrame", 1);
    {
        LLReflectionMap* probe = mUpdatingProbe;
        const U32 faces = ((!probe->mComplete || mFSUrgentProbeUpdate) && (probe->mInView || probe == mDefaultProbe)) ?
            llclamp((U32)fs_new_faces, 1U, 12U) : 1U;
        for (U32 k = 0; k < faces && mUpdatingProbe == probe; ++k)
        {
            doProbeUpdate();
        }
    }
}

// Continue the probe update under way (update(), in place of doProbeUpdate())
void LLReflectionMapManager::fsContinueProbeUpdate()
{
        // With many probes the scheduler never runs out of "old" ones, so a face was rendered
        // every frame forever. Refreshing a probe that already has a good map can go slower; new and
        // incomplete probes, the default probe and dynamic ones keep one face per frame.
        //doProbeUpdate();
        static LLCachedControl<U32> refresh_interval(gSavedSettings, "RenderReflectionProbeRefreshFrameInterval", 1);
        // The default (sky) probe and dynamic ones on moving objects refresh the same way once their
        // map is complete: the sky changes slowly, and a moving probe's cube still turns over every
        // 6 x interval frames. A probe still filling its first map keeps one face a frame.
        const bool refreshing = mUpdatingProbe->mComplete;
        // FSRenderFrameBudget: the refresh of complete probes may wait longer
        //if (!refreshing || mFSUrgentProbeUpdate || refresh_interval <= 1 || (LLFrameTimer::getFrameCount() % refresh_interval) == 0)
        const U32 fs_refresh_interval = (U32)FSFrameBudget::applyInterval(FSBudgetKnob::ProbeRefreshInterval, (S32)refresh_interval, 6);
        if (!refreshing || mFSUrgentProbeUpdate || fs_refresh_interval <= 1 || (LLFrameTimer::getFrameCount() % fs_refresh_interval) == 0)
        {
            //doProbeUpdate();
            fsRunProbeFaces(); // FSRenderProbeNewFacesPerFrame
        }
}

// Is a probe on screen waiting for its first map? Set once per update(), after the slots are handed out
void LLReflectionMapManager::fsUpdateMissingInView()
{
    // Is a probe on screen waiting for its first map? Then refreshes of complete probes wait.
    sMissingInView = false;
    for (U32 i = 1; i < mProbes.size() && i < mReflectionProbeCount; ++i)
    {
        const LLReflectionMap* probe = mProbes[i];
        if (probe->mCubeIndex != -1 && !probe->mComplete && probe->mInView && !probe->mOrphaned && probe->isRelevant())
        {
            sMissingInView = true;
            break;
        }
    }
}

// For each complete probe in update()
void LLReflectionMapManager::fsRefreshStaleNeighbors(LLReflectionMap* probe)
{
            // Reflections: Guard probe sampling and SSR tracing against NaN and index overflow
            // Rebuild the neighbour graph once the influence volume has drifted away from the
            // one it was built against.
            //
            // The shader stops its scan at the first probe covering a pixel and then considers
            // only that probe's neighbours, which is sound only while the graph is current: two
            // probes that both contain a point necessarily intersect, so the second is reachable
            // from the first. The graph was only ever rebuilt when a probe finished a full
            // twelve-pass update, so a probe riding a moving object described where it used to
            // be, and a pixel it covered could be skipped outright because whichever probe the
            // scan started from had never heard of it. Rebuilding here also fixes the other
            // side, since the search phase writes into both lists.
            if (probe->neighborsAreStale())
            {
                updateNeighbors(probe);
            }
}

// Whether the sky probe takes this update's turn (update(), in place of "oldestProbe = mDefaultProbe;")
void LLReflectionMapManager::fsPickSkyProbe(LLReflectionMap*& oldestProbe, bool fs_slow_sky, bool fs_probe_hold)
{
      // FSPerfProbeSlowSky: while the sun, moon and sky light haven't moved on since the sky probe's
      // last capture, it is retaken every FSPerfProbeSkyUnchangedPeriod seconds instead (the clouds still drift)
      //oldestProbe = mDefaultProbe;
      static LLCachedControl<F32> fs_sky_period(gSavedSettings, "FSPerfProbeSkyUnchangedPeriod", 10.f);
      const F32 since = gFrameTimeSeconds - mDefaultProbe->mLastUpdateTime;
      const bool sky_unchanged = fs_slow_sky && mDefaultProbe->mComplete && mDefaultProbe->mFSUpdateStart >= 0.f &&
                                 mDefaultProbe->mFSEnvVersion == mEnvVersion && since >= 0.f && since < (F32)fs_sky_period;
      // FSRenderMovingProbeHold: a held sky probe doesn't take the turn of a probe that has no map yet
      const bool sky_held = fs_probe_hold && mDefaultProbe->mComplete && mDefaultProbe->mLastUpdateTime > 0.f;
      // and a complete sky probe doesn't take the turn of a probe on screen that has no map yet
      const bool sky_waits = sMissingInView && mDefaultProbe->mComplete && oldestProbe != nullptr && !oldestProbe->mComplete;
      if (!sky_unchanged && !sky_held && !sky_waits)
      {
          oldestProbe = mDefaultProbe;
      }
}

// The last say on which probe update() starts next
void LLReflectionMapManager::fsFinalizeOldestProbe(LLReflectionMap*& oldestProbe, bool did_update, bool fs_probe_hold)
{
    // The default probe must be ready before local probes can be sampled.
    if (!mDefaultProbe->mComplete)
    {
        oldestProbe = mDefaultProbe;
    }

    // FSRenderMovingProbeHold: while the camera walks, runs or turns (FSRenderLighterWhileMoving), probes
    // that already have a map aren't refreshed; they are once the camera is still. New probes, and probes a sky
    // change invalidated (their update time reset), are still captured, and a refresh already under way finishes.
    // The loop above already passed over complete probes, so only the sky probe (picked after it) can be held here.
    if (!did_update && oldestProbe != nullptr && oldestProbe->mComplete && oldestProbe->mLastUpdateTime > 0.f &&
        fs_probe_hold)
    {
        ++FSMoving::stats().mProbeSkipped;
        oldestProbe = nullptr;
    }
}

// Why probe captures start, counted per capture and logged every 30 s (FSProbes), so a scene that keeps
// capturing while nothing visibly changes shows which test lets it
namespace
{
    enum : U32 { FS_PCR_SKY = 0, FS_PCR_NEW, FS_PCR_DYNAMIC, FS_PCR_ENV, FS_PCR_LIGHTS, FS_PCR_SCENE, FS_PCR_STALE_TEXTURES,
                 FS_PCR_STALE, FS_PCR_OTHER, FS_PCR_COUNT };
    const char* const FS_PCR_NAMES[FS_PCR_COUNT] = { "sky probe", "new or incomplete", "dynamic", "sun or sky changed",
        "lights near it changed", "geometry near it rebuilt", "aged out while textures download (30 s)", "aged out",
        "other (not checked yet, or skipping unchanged probes is off)" };
    U32 sFSCaptureReasons[FS_PCR_COUNT] = {};
    U32 sFSCaptures = 0;
    LLFrameTimer sFSCaptureLogTimer;
}

// A probe update starts (update())
void LLReflectionMapManager::fsBeginProbeCapture(LLReflectionMap* probe, bool fs_reuse_irradiance)
{
        // why it is captured again, from what the last capture remembered (before it is overwritten below)
        {
            const F32 age = gFrameTimeSeconds - probe->mLastUpdateTime;
            U32 reason = FS_PCR_OTHER;
            if (probe == mDefaultProbe)
            {
                reason = FS_PCR_SKY;
            }
            else if (!probe->mComplete || probe->mFSUpdateStart < 0.f || probe->mLastUpdateTime <= 0.f)
            {
                reason = FS_PCR_NEW;
            }
            else if (probe->getIsDynamic())
            {
                reason = FS_PCR_DYNAMIC;
            }
            else if (probe->mFSEnvVersion != mEnvVersion)
            {
                reason = FS_PCR_ENV;
            }
            else if (probe->mFSSceneDirty)
            {
                reason = fs_probe_light_signature(probe) != probe->mFSLightSig ? FS_PCR_LIGHTS : FS_PCR_SCENE;
            }
            else if (mTexturesPending && age >= 30.f)
            {
                reason = FS_PCR_STALE_TEXTURES;
            }
            else if (age >= 30.f)
            {
                reason = FS_PCR_STALE;
            }
            ++sFSCaptureReasons[reason];
            ++sFSCaptures;
            if (sFSCaptureLogTimer.getElapsedTimeF32() >= 30.f)
            {
                std::string line;
                for (U32 i = 0; i < FS_PCR_COUNT; ++i)
                {
                    if (sFSCaptureReasons[i])
                    {
                        line += llformat("%s%s %u", line.empty() ? "" : ", ", FS_PCR_NAMES[i], sFSCaptureReasons[i]);
                    }
                    sFSCaptureReasons[i] = 0;
                }
                LL_INFOS("FSProbes") << "Reflection probe captures, last " << llformat("%.0f", sFSCaptureLogTimer.getElapsedTimeF32())
                                     << " s: " << sFSCaptures << ", why: " << line << LL_ENDL;
                sFSCaptures = 0;
                sFSCaptureLogTimer.reset();
            }
        }
        // Remember what the world looked like when this capture started
        probe->mFSUpdateStart = gFrameTimeSeconds;
        probe->mFSEnvVersion = mEnvVersion;
        probe->mFSSceneCheckTime = gFrameTimeSeconds;
        probe->mFSSceneDirty = false;
        probe->mFSLightSig = fs_probe_light_signature(probe); // the lights near it now
        // FSPerfProbeReuseIrradiance: a refresh of a complete probe whose irradiance was captured under the same
        // light, not too long ago, with nothing near it rebuilt since, keeps that irradiance and renders only
        // the six radiance faces. Its irradiance only feeds the bounce light, which the radiance pass bakes in.
        if (fs_reuse_irradiance && reuseIrradiance(probe))
        {
            mRadiancePass = true;
            ++mFSIrradianceReused;
        }
}

// A probe is deleted (deleteProbe())
void LLReflectionMapManager::fsForgetSlotOwner(LLReflectionMap* probe)
{
    for (auto& owner : mSlotOwner)
    {
        if (owner == probe)
        {
            owner = nullptr;
        }
    }
}

void LLReflectionMapManager::fsForgetRealtimeProbe(LLReflectionMap* probe)
{
    // Its partial realtime faces belong to nobody now
    if (mRealtimeProbe == probe)
    {
        mRealtimeProbe = nullptr;
        mRealtimeFace = 0;
    }
    FSProbeRelight::forget(probe); // FSPerfProbeRelight: and its stored G-buffers
}

// The irradiance pass of mUpdatingProbe is done (doProbeUpdate())
void LLReflectionMapManager::fsRecordIrradianceCapture()
{
            // FSPerfProbeReuseIrradiance: what this irradiance was captured under
            mUpdatingProbe->mFSIrradianceTime = mUpdatingProbe->mFSUpdateStart;
            mUpdatingProbe->mFSIrradianceEnv = mUpdatingProbe->mFSEnvVersion;
            mUpdatingProbe->mFSIrradianceLightSig = mUpdatingProbe->mFSLightSig;
            mUpdatingProbe->mFSIrradianceIndex = mUpdatingProbe->mCubeIndex;
            ++mFSIrradianceMade;
}

// One face of a local probe (updateProbeFace(), in place of probe->update(mRenderTarget.getWidth(), face))
void LLReflectionMapManager::fsUpdateLocalProbeFace(LLReflectionMap* probe, U32 face)
{
        // FSRenderProbeAvatars off: probe captures leave out avatars and animesh, with their
        // attachments. Every face redrew the whole crowd, and as a probe refreshes every few
        // seconds the avatars in it were wherever they stood then.
        //probe->update(mRenderTarget.getWidth(), face);
        static LLCachedControl<bool> probe_avatars(gSavedSettings, "FSRenderProbeAvatars", false);
        if (!probe_avatars)
        {
            gPipeline.pushRenderTypeMask();
            gPipeline.clearRenderTypeMask(LLPipeline::RENDER_TYPE_AVATAR, LLPipeline::RENDER_TYPE_CONTROL_AV, LLPipeline::END_RENDER_TYPES);
            probe->update(mRenderTarget.getWidth(), face);
            gPipeline.popRenderTypeMask();
        }
        else
        {
            probe->update(mRenderTarget.getWidth(), face);
        }
}

// The radiance prefilter program is bound (updateProbeFace())
void fs_apply_probe_filter_quality()
{
            // Prefilter sample count multiplier; log2 so an unset uniform (0) means x1
            static LLCachedControl<F32> fs_filter_quality(gSavedSettings, "FSRenderProbeFilterQuality", 1.f);
            static LLStaticHashedString sSampleScaleLog2("sample_scale_log2");
            gRadianceGenProgram.uniform1f(sSampleScaleLog2, log2f(llclamp((F32)fs_filter_quality, 0.25f, 4.f)));
}

// Start of updateUniforms()
void LLReflectionMapManager::fsSyncProbesToViewerObjects()
{
    // Reflections: Guard probe sampling and SSR tracing against NaN and index overflow
    // Have active manual probes live-track the object they're associated with, BEFORE anything
    // derives from their origin or radius.
    //
    // getReflectionMaps takes mMinDepth/mMaxDepth from these values and sorts the array on
    // mMinDepth, and refBucket -- which is the shader's lower bound for its scan -- is only
    // valid while that sort holds. Refreshing afterwards, as this used to, described where the
    // probe was in the bucket and uploaded where it is in refSphere, and a probe whose bucket
    // entry no longer covers it is one the shader scans straight past. Manual probes are the
    // only ones that get this refresh, so they were the only ones that could vanish from it.
    for (auto& probe : mProbes)
    {
        probe->syncToViewerObject();
    }
}

// initReflectionMaps() has dropped every probe's slot
void LLReflectionMapManager::fsOnHardReset()
{
        // The cube array may have just been reallocated
        clearSlotOwners();
        if (cullLogEnabled())
        {
            LL_INFOS("ProbeCull") << "hard reset: all " << mProbes.size() << " probes dropped (" << mReflectionProbeCount << " slots)" << LL_ENDL;
        }
}

// cleanup()
void LLReflectionMapManager::fsCleanup()
{
    mRealtimeProbe = nullptr;
    mRealtimeFace = 0;
    FSProbeBlend::release(); // FSRenderProbeRefreshBlend: its programs, target and the probes it holds
    FSProbeRelight::release(); // FSPerfProbeRelight: its stored G-buffers and program
}

// Each probe in LLReflectionMapManager::shift()
void fs_shift_probe(LLReflectionMap* probe, const LLVector4a& offset)
{
        // Reflections: Guard probe sampling and SSR tracing against NaN and index overflow
        // Carried along, because a rigid translation of every probe at once leaves the neighbour
        // graph describing exactly the same geometry. Without this a region crossing would mark
        // all of them stale on the same frame and rebuild the whole graph against itself.
        if (probe->mNeighborRadius >= 0.f)
        {
            probe->mNeighborOrigin.add(offset);
        }

        probe->mGroupCenter.add(offset); // octree nodes shift with it
}

// Start of LLReflectionMapManager::updateNeighbors()
void fs_stamp_neighbor_volume(LLReflectionMap* probe)
{
    // Reflections: Guard probe sampling and SSR tracing against NaN and index overflow
    // Recorded whether or not there is a list to build. The default probe never has neighbours,
    // and without this it would report itself stale on every frame forever.
    probe->mNeighborOrigin = probe->mOrigin;
    probe->mNeighborRadius = probe->mRadius;
}

// update(), before the walk over the probes
LLReflectionMapManager::FSProbeScheduling LLReflectionMapManager::fsSchedulingOptions()
{
    // Scheduling options
    static LLCachedControl<bool> fs_update_priority(gSavedSettings, "FSPerfProbeUpdatePriority", false);
    sImportancePriority = fs_update_priority;
    static LLCachedControl<bool> fs_skip_unchanged(gSavedSettings, "FSPerfProbeSkipUnchanged", false);
    static LLCachedControl<F32> fs_max_stale(gSavedSettings, "FSPerfProbeMaxStaleSeconds", 120.f);
    static LLCachedControl<F32> fs_sun_threshold(gSavedSettings, "FSPerfProbeSunAngleThreshold", 2.f);
    const bool skip_unchanged = fs_skip_unchanged;
    // FSPerfProbeReuseIrradiance and FSPerfProbeSlowSky go by the same environment version
    static LLCachedControl<bool> fs_reuse_irradiance(gSavedSettings, "FSPerfProbeReuseIrradiance", false);
    static LLCachedControl<bool> fs_slow_sky(gSavedSettings, "FSPerfProbeSlowSky", false);
    if (skip_unchanged || fs_reuse_irradiance || fs_slow_sky)
    {
        updateEnvironmentVersion(fs_sun_threshold);
    }
    if (skip_unchanged)
    {
        mTexturesPending = LLAppViewer::getTextureFetch() && LLAppViewer::getTextureFetch()->getNumRequests() > 0;
        mSceneChecksThisFrame = 0;
    }
    logIrradianceReuse();
    return { skip_unchanged, fs_max_stale, fs_reuse_irradiance, fs_slow_sky };
}

// update(), for a probe nothing outside the manager references, before it is deleted
bool LLReflectionMapManager::fsOrphanGrace(LLReflectionMap* probe)
{
            // ...unless it is an automatic probe whose octree group was just torn
            constexpr F32 ORPHAN_GRACE_SECONDS = 10.f;
            if (probe->mOrphaned &&
                (probe->mComplete || probe->mRetainedCubeIndex != -1) &&
                (gFrameTimeSeconds - probe->mOrphanTime) < ORPHAN_GRACE_SECONDS)
            {
                return true;
            }
            logCull(probe->mOrphaned ? "deleted (octree group gone, not rebuilt)" : "deleted (no longer referenced)", probe);
            return false;
}

// update(), for a probe that is a candidate for the next refresh
bool fs_recently_refreshed(LLReflectionMap* probe)
{
            // Once every probe is complete the oldest one was re-rendered forever, one cube face every frame.
            // Leave complete static probes alone until they reach a minimum age, sky changes reset their update time.
            static LLCachedControl<F32> sMinRefresh(gSavedSettings, "RenderReflectionProbeMinRefresh", 0.f);
            const bool recently_refreshed = probe->mComplete && probe->mLastUpdateTime > 0.f && !probe->getIsDynamic() &&
                (gFrameTimeSeconds - probe->mLastUpdateTime) < sMinRefresh;
            return recently_refreshed;
}

// getReflectionMaps(), before its walk over the probes
bool LLReflectionMapManager::fsDefaultProbePending(std::vector<LLReflectionMap*>& maps)
{
    // Index zero belongs to the default probe. Wait for its new maps.
    if (mDefaultProbe.isNull() || !mDefaultProbe->mComplete)
    {
        for (auto& probe : mProbes)
        {
            probe->mProbeIndex = -1;
        }
        if (!maps.empty())
        {
            maps[0] = nullptr;
        }
        return true;
    }
    return false;
}

// registerSpatialGroup(), before a new probe is added for the group
LLReflectionMap* LLReflectionMapManager::fsAdoptOrphan(LLSpatialGroup* group, const LLVector4a& center)
{
    // A group rebuilt over the same octree node
    for (auto& probe : mProbes)
    {
        if (probe->mOrphaned && probe->getNumRefs() == 1)
        {
            LLVector4a delta;
            delta.setSub(probe->mGroupCenter, center);
            if (delta.getLength3().getF32() < 0.5f)
            {
                probe->mGroup = group;
                probe->mOrphaned = false;
                logCull("+orphan adopted by rebuilt group", probe);
                return probe;
            }
        }
    }
    return nullptr;
}

// doOcclusion(), for each probe but the default one
bool fs_probe_not_occludable(LLReflectionMap* probe)
{
        // Reflections: Guard probe sampling and SSR tracing against NaN and index overflow
        // A probe holding no cube data, or one relevance has switched off, cannot reach the
        // frame whatever a query says about it -- and each query costs a box draw, so this was
        // up to a couple of hundred of them per frame spent on probes with nothing to show.
        // Cleared rather than left to go stale: a probe that becomes eligible again should be
        // culled by a query taken while it had something to show, not by one taken before.
        if (probe->mCubeIndex == -1 || !probe->isRelevant())
        {
            probe->mOccluded = false;
            return true;
        }
        return false;
}
