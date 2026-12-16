/**
 * @file fsreflectionmap.cpp
 * @brief Firestorm additions to LLReflectionMap: manual probe eclipses, viewer object sync, neighbour staleness and
 * the occlusion handling of doOcclusion (frustum skip, FSRenderThread query reads, cull hysteresis, stale result
 * discard). Split from llreflectionmap.cpp (2026-12-11), code moved unchanged. The members are declared in
 * fsreflectionmapmembers.h, inside class LLReflectionMap.
 *
 * $LicenseInfo:firstyear=2026&license=viewerlgpl$
 * Phoenix Firestorm Viewer Source Code
 * Copyright (C) 2026, The Phoenix Firestorm Project, Inc.
 *
 * Second Life Viewer Source Code
 * Copyright (C) 2022, Linden Research, Inc.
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

#include "llreflectionmap.h"

#include "fsglstream.h"
#include "llglheaders.h"
#include "llreflectionmapmanager.h"
#include "llviewerobject.h"
#include "llvovolume.h"

extern F32SecondsImplicit gFrameTimeSeconds;

// Guard probe sampling against NaN and index overflow
void LLReflectionMap::syncToViewerObject()
{
    if (!mViewerObject || mViewerObject->isDead())
    {
        return;
    }

    mOrigin.load3(mViewerObject->getPositionAgent().mV);

    if (!mViewerObject->getVolumeConst())
    {
        return;
    }

    if (((LLVOVolume*)mViewerObject.get())->getReflectionProbeIsBox())
    {
        LLVector3 scale = mViewerObject->getScale().scaledVec(LLVector3(0.5f, 0.5f, 0.5f));
        mRadius = scale.magVec();
    }
    else
    {
        mRadius = mViewerObject->getScale().mV[0] * 0.5f;
    }
}

bool LLReflectionMap::eclipses(const LLReflectionMap* other, F32 margin) const
{
    if (!other || other == this || !mViewerObject || mViewerObject->isDead())
    {
        return false;
    }

    LLVector4a delta;
    delta.setSub(other->mOrigin, mOrigin);

    const bool is_box = mViewerObject->getVolumeConst()
                     && ((LLVOVolume*)mViewerObject.get())->getReflectionProbeIsBox();

    if (is_box)
    {
        LLVector3 half = mViewerObject->getScale() * 0.5f;
        LLVector3 local(delta.getF32ptr());
        local.rotVec(~mViewerObject->getRenderRotation());

        return fabsf(local.mV[0]) + other->mRadius <= half.mV[0] + margin
            && fabsf(local.mV[1]) + other->mRadius <= half.mV[1] + margin
            && fabsf(local.mV[2]) + other->mRadius <= half.mV[2] + margin;
    }

    const F32 SPHERE_FULL_WEIGHT_FRACTION = 0.5f;
    const F32 distance = delta.getLength3().getF32();
    return distance + other->mRadius <= mRadius * SPHERE_FULL_WEIGHT_FRACTION + margin;
}

bool LLReflectionMap::neighborsAreStale() const
{
    if (mNeighborRadius < 0.f)
    { // never built
        return true;
    }

    // A tenth of the radius. Drift smaller than that cannot change which probes matter by more
    // than the sphere weight's own falloff already blends over, and the threshold is measured
    // against the volume the list was built at rather than against the previous frame, so slow
    // movement still accumulates until it crosses.
    const F32 DRIFT_FRACTION = 0.1f;
    F32 slack = llmax(mRadius * DRIFT_FRACTION, 0.1f);

    if (fabsf(mRadius - mNeighborRadius) > slack)
    {
        return true;
    }

    LLVector4a delta;
    delta.setSub(mOrigin, mNeighborOrigin);

    return delta.getLength3().getF32() > slack;
}

// LLReflectionMap::doOcclusion: a probe out of the frustum is not occluded and issues no query (true: return)
bool LLReflectionMap::fsSkipOcclusionOutOfFrustum(bool in_frustum)
{
    if (!in_frustum)
    {
        mOccluded = false;
        mOccludedResults = 0;
        if (mOcclusionQuery != 0)
        { // whatever is in flight was issued for a view that no longer applies
            mDiscardOcclusionResult = true;
        }
        return true;
    }
    return false;
}

// LLReflectionMap::doOcclusion:
// FSRenderThread: read the result the render thread collected, never with a read that waits for it
// (each one waited for everything queued: up to hundreds a minute after login, single stalls of 300 ms). A
// pending result is "not available yet", as before. A query the stream no longer tracks (issued before a
// shader reload or another pause, which forget every query) is not asked of the driver: the probe shows and a
// new query goes out, as the world occlusion does (LLOcclusionCullingGroup::checkOcclusion).
void LLReflectionMap::fsCheckOcclusionAvailable(GLuint& result, bool& fs_ready, GLuint& fs_result, bool& do_query)
{
    if (FSGLStream::isRecording())
    {
        U64 value = 0;
        const FSGLStream::EQueryState state = FSGLStream::peekQueryState(mOcclusionQuery, value);
        if (state == FSGLStream::QUERY_UNTRACKED)
        {
            mOccluded = false;
            mOccludedResults = 0;
            mOcclusionPendingFrames = 0;
            mDiscardOcclusionResult = false;
            do_query = true;
        }
        else if (state == FSGLStream::QUERY_READY)
        {
            fs_ready = true;
            fs_result = value ? 1 : 0;
            result = 1;
        }
    }
    else
    {
        glGetQueryObjectuiv(mOcclusionQuery, GL_QUERY_RESULT_AVAILABLE, &result);
    }
}

// LLReflectionMap::doOcclusion:
// Cull only once every result for a while has said occluded, and show again on the
// first visible one. Results arrive frames late, so while walking a probe dropped on the
// second occluded result kept popping out and back (several times a second at the edge of
// buildings and foliage). Placed probes hold out longer: they are what a builder lit the
// place with, and an automatic probe dropping out is the smaller change.
void LLReflectionMap::fsApplyOcclusionResult(GLuint result)
{
    constexpr F32 OCCLUDED_HOLD_AUTO = 0.5f;
    constexpr F32 OCCLUDED_HOLD_MANUAL = 2.f;
    if (mDiscardOcclusionResult)
    {
        mDiscardOcclusionResult = false;
    }
    else if (result == 0)
    {
        if (mOccludedResults == 0)
        {
            mOccludedSince = (F32)gFrameTimeSeconds;
        }
        if (mOccludedResults < 255)
        {
            ++mOccludedResults;
        }
        const F32 hold = mViewerObject ? OCCLUDED_HOLD_MANUAL : OCCLUDED_HOLD_AUTO;
        const F32 occluded_for = (F32)gFrameTimeSeconds - mOccludedSince;
        const bool was_occluded = mOccluded;
        mOccluded = mOccludedResults >= 2 && (occluded_for >= hold || occluded_for < 0.f);
        if (mOccluded && !was_occluded)
        {
            LLReflectionMapManager::logCull("occluded", this);
        }
    }
    else
    {
        mOccludedResults = 0;
        mOccluded = false;
    }
}

// LLReflectionMap::doOcclusion: If we reach here, the result is most likely from an old frame, likely needs to be discarded
void LLReflectionMap::fsDiscardStaleOcclusion()
{
    constexpr U32 MAX_TRUSTED_PENDING_FRAMES = 3;
    if (mOcclusionPendingFrames > MAX_TRUSTED_PENDING_FRAMES)
    {
        mOccluded = false;
        // A late result belongs to an old view. Start a new occluded streak only after
        // discarding it, otherwise a previously confirmed streak can hide the probe again
        // as soon as that stale result arrives.
        mOccludedResults = 0;
        mDiscardOcclusionResult = true;
    }
}
