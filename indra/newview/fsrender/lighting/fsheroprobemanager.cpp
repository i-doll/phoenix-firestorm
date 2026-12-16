/**
 * @file fsheroprobemanager.cpp
 * @brief The fork's LLHeroProbeManager members: cube faces behind the mirror plane (FSPerfHeroProbeSkipHiddenFaces)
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

#include "llviewerprecompiledheaders.h"

#include "fsrender/lighting/fsheroprobemanager.h"

#include "llcubemaparray.h"
#include "llheroprobemanager.h"
#include "llreflectionmap.h"
#include "llviewercontrol.h"
#include "llvovolume.h"
#include "fsrender/lighting/fsmirrorplanar.h"

extern U32 gFrameCount;

// The hero probe sits at the camera position reflected through the mirror plane, and every reflection
// ray from the mirror surface leaves it towards the mirror side (dot(dir, mMirrorNormal) > 0).
// A cube face whose whole frustum (including its corners) points away from the mirror side can never
// be hit by those rays. Face order and orientation match LLViewerWindow::cubeSnapshot (+X, -X, +Y, -Y, +Z, -Z).
U32 LLHeroProbeManager::getHiddenFaceMask() const
{
    // margin keeps faces whose edge only just grazes the mirror plane (seamless filtering, normal maps)
    constexpr F32 MARGIN = 0.05f;

    const F32 ax = fabsf(mMirrorNormal.mV[VX]);
    const F32 ay = fabsf(mMirrorNormal.mV[VY]);
    const F32 az = fabsf(mMirrorNormal.mV[VZ]);
    const F32 sum = ax + ay + az;

    // most positive dot(corner direction, normal) for each face: n.look + |n.right| + |n.up|
    const F32 reach[6] = {
         mMirrorNormal.mV[VX] + sum - ax,
        -mMirrorNormal.mV[VX] + sum - ax,
         mMirrorNormal.mV[VY] + sum - ay,
        -mMirrorNormal.mV[VY] + sum - ay,
         mMirrorNormal.mV[VZ] + sum - az,
        -mMirrorNormal.mV[VZ] + sum - az
    };

    U32 mask = 0;
    for (U32 i = 0; i < 6; ++i)
    {
        if (reach[i] < -MARGIN)
        {
            mask |= 1 << i;
        }
    }
    return mask;
}

// The faces renderProbes may leave alone this frame (bit per face), refreshed every FS_HERO_HIDDEN_FACE_REFRESH
// frames; rate drops to 1 when the faces that are read fit in one frame's share
U32 LLHeroProbeManager::fsUpdateHiddenFaces(S32& rate)
{
    static LLCachedControl<bool> skip_hidden_faces(gSavedSettings, "FSPerfHeroProbeSkipHiddenFaces", false);
    constexpr U32 HIDDEN_FACE_REFRESH = FS_HERO_HIDDEN_FACE_REFRESH;
    U32 hidden_mask = 0;
    if (skip_hidden_faces)
    {
        hidden_mask = getHiddenFaceMask();
        // A flat mirror only reflects what lies through it: the faces it misses, seen from the
        // reflected eye, are never read either
        hidden_mask |= FSMirrorPlanar::unreachedCubeFaces(mNearestHero, mMirrorPosition, LLVector3(mProbes[0]->mOrigin.getF32ptr()));
        if (hidden_mask != mHiddenFaceMask || mNearestHero.get() != mHiddenFaceHero || mTexture.get() != mHiddenFaceTexture)
        {
            mHiddenFaceMask = hidden_mask;
            mHiddenFaceHero = mNearestHero.get();
            mHiddenFaceTexture = mTexture.get();
            // force every face to render on its next scheduled frame
            for (U32 i = 0; i < 6; ++i)
            {
                mFaceRenderFrame[i] = gFrameCount - HIDDEN_FACE_REFRESH;
            }
        }
    }
    else
    {
        mHiddenFaceMask = 0;
        mHiddenFaceHero = nullptr;
        mHiddenFaceTexture = nullptr;
    }
    // When the faces that are read fit in the faces per frame the update rate allows, render them
    // all every frame: same cost, no face a frame older than the others (lag, seams)
    if (hidden_mask && rate > 1)
    {
        U32 needed = 0;
        for (U32 i = 0; i < 6; ++i)
        {
            needed += (hidden_mask & (1U << i)) ? 0 : 1;
        }
        if (needed <= 6U / (U32)rate)
        {
            rate = 1;
        }
    }
    return hidden_mask;
}
