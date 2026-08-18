/**
 * @file llaudiosourcevo.cpp
 * @author Douglas Soo, James Cook
 * @brief Audio sources attached to viewer objects
 *
 * $LicenseInfo:firstyear=2006&license=viewerlgpl$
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

#include "llaudiosourcevo.h"

#include "llagent.h"
#include "llagentcamera.h"
#include "llmutelist.h"
#include "llviewercontrol.h"
#include "llviewerparcelmgr.h"
#include "llvoavatarself.h"
// <ID> RLVa sound restriction taper
#include "rlvactions.h"
// </ID>

// <FS:Trish> FSPerfAudioThrottleChecks: mute list changes force an immediate re-check
namespace
{
    U32 sMuteListGeneration = 0;

    class FSAudioSourceMuteObserver : public LLMuteListObserver
    {
    public:
        void onChange() override { ++sMuteListGeneration; }
    };

    FSAudioSourceMuteObserver sMuteObserver;
    bool sMuteObserverAdded = false;
}
// </FS:Trish>

LLAudioSourceVO::LLAudioSourceVO(const LLUUID &sound_id, const LLUUID& owner_id, const F32 gain, LLViewerObject *objectp)
// <FS:CR> FIRE-10512 - Sound explorer fix by Sei Lisa
//  :   LLAudioSource(sound_id, owner_id, gain, LLAudioEngine::AUDIO_TYPE_SFX),
    :   LLAudioSource(sound_id, owner_id, gain, LLAudioEngine::AUDIO_TYPE_SFX, objectp->getID(), false),
// </FS:CR>
    mObjectp(objectp),
    // <ID> RLVa distance taper
    mObjectGain(llclamp(gain, 0.f, 1.f)),
    mRlvGain(1.f)
    // </ID>
{
    update();
}

LLAudioSourceVO::~LLAudioSourceVO()
{
    if (mObjectp)
    {
        mObjectp->clearAttachedSound();
    }
    mObjectp = NULL;
}

void LLAudioSourceVO::setGain(const F32 gain)
{
    // <ID> Remember what the object asked for; update() folds in the RLVa distance taper
    mObjectGain = llclamp(gain, 0.f, 1.f);
    mGain = mObjectGain * mRlvGain;
    // </ID>
}

void LLAudioSourceVO::checkCutOffRadius()
{
    if (mSourceMuted // already muted by something, will be recalculated on update()
        || !mObjectp)
    {
        return;
    }

    F32 cutoff = mObjectp->getSoundCutOffRadius();
    if (cutoff < 0.1f)
    {
        // consider cutoff below 0.1m as off (to avoid near zero comparison)
        return;
    }

    LLVector3d pos_global = getPosGlobal();
    if (!isInCutOffRadius(pos_global, cutoff))
    {
        mSourceMuted = true;
    }
}

LLVector3d LLAudioSourceVO::getPosGlobal() const
{
    if (mObjectp->isAttachment())
    {
        LLViewerObject* parent = mObjectp;
        while (parent && !parent->isAvatar())
        {
            parent = (LLViewerObject*)parent->getParent();
        }
        if (parent)
        {
            return parent->getPositionGlobal();
        }
    }
    else
    {
        return mObjectp->getPositionGlobal();
    }
    return LLVector3d();
}

bool LLAudioSourceVO::isInCutOffRadius(const LLVector3d pos_global, const F32 cutoff) const
{
    static LLCachedControl<S32> ear_mode(gSavedSettings, "MediaSoundsEarLocation", 0);

    LLVector3d pos_ear;

    switch (ear_mode())
    {
        case 0: // camera
            pos_ear = gAgentCamera.getCameraPositionGlobal();
            break;

        case 1: // avatar
            pos_ear = gAgent.getPositionGlobal();
            break;

        default:
            pos_ear = gAgentCamera.getCameraPositionGlobal();
            break;
    }
    LLVector3d to_vec = pos_global - pos_ear;

    F32 dist = (F32)to_vec.magVec();

    return dist < cutoff;
}

void LLAudioSourceVO::updateMute()
{
    if (!mObjectp || mObjectp->isDead())
    {
        mSourceMuted = true;
        return;
    }

    bool mute = false;
    LLVector3d pos_global = getPosGlobal();

    F32 cutoff = mObjectp->getSoundCutOffRadius();
    // Object can specify radius at which it turns off
    // consider cutoff below 0.1m as 'cutoff off'
    if (cutoff > 0.1f && !isInCutOffRadius(pos_global, cutoff))
    {
        mute = true;
    }
    // check if parcel allows sounds to pass border
    else if (!LLViewerParcelMgr::getInstance()->canHearSound(pos_global))
    {
        if (isAgentAvatarValid() && gAgentAvatarp->getParent())
        {
            // Check if agent is riding this object
            // Agent can ride something out of region border and canHearSound
            // will treat object as not being part of agent's parcel.
            LLViewerObject *sound_root = (LLViewerObject*)mObjectp->getRoot();
            LLViewerObject *agent_root = (LLViewerObject*)gAgentAvatarp->getRoot();
            if (sound_root != agent_root)
            {
                mute = true;
            }
            else
            {
                LL_INFOS() << "roots identical" << LL_ENDL;
            }
        }
        else
        {
            mute = true;
        }
    }
    // <ID> Out of range of an RLVa sound restriction: mute rather than stop, so the sound
    //      comes back if the restriction (or the distance) relaxes again
    else if (mRlvGain <= 0.f)
    {
        mute = true;
    }
    // </ID>

    if (!mute)
    {
        if (LLMuteList::getInstance()->isMuted(mObjectp->getID()))
        {
            mute = true;
        }
        else if (LLMuteList::getInstance()->isMuted(mOwnerID, LLMute::flagObjectSounds))
        {
            mute = true;
        }
        else if (mObjectp->isAttachment())
        {
            LLViewerObject* parent = mObjectp;
            while (parent && !parent->isAvatar())
            {
                parent = (LLViewerObject*)parent->getParent();
            }
            if (parent
                && LLMuteList::getInstance()->isMuted(parent->getID()))
            {
                mute = true;
            }
        }
    }

    if (mute != mSourceMuted)
    {
        mSourceMuted = mute;
        if (mSourceMuted)
        {
            // Stop the sound.
            this->play(LLUUID::null);
        }
        else
        {
            // Muted sounds keep there data at all times, because
            // it's the place where the audio UUID is stored.
            // However, it's possible that mCurrentDatap is
            // NULL when this source did only preload sounds.
            if (mCurrentDatap)
            {
                // Restart the sound.
                this->play(mCurrentDatap->getID());
            }
        }
    }
}

void LLAudioSourceVO::update()
{
    // <FS:Trish> Run the mute/parcel check at about 4 Hz per source, staggered, or at once
    // when the mute list, the agent's parcel or region changed, or the source is new.
    // Position, velocity and gain below still update every frame.
    //updateMute();
    // <ID> Recompute the RLVa distance taper before muting decisions - it moves with the
    //      listener, not just when the restriction changes
    mRlvGain = (mObjectp && !mObjectp->isDead()) ? RlvActions::getSoundGain(mObjectp, mOwnerID) : 0.f;
    const bool rlv_blocked = mRlvGain <= 0.f;
    // </ID>
    static LLCachedControl<bool> throttle_checks(gSavedSettings, "FSPerfAudioThrottleChecks", false);
    if (!throttle_checks)
    {
        mNextMuteCheck = 0.0;
        updateMute();
    }
    else
    {
        if (!sMuteObserverAdded)
        {
            LLMuteList::getInstance()->addObserver(&sMuteObserver);
            sMuteObserverAdded = true;
        }
        const F64 now = LLFrameTimer::getElapsedSeconds();
        const S32 parcel_id = LLViewerParcelMgr::getInstance()->getAgentParcelId();
        LLViewerRegion* region = gAgent.getRegion();
        if (!mObjectp || mObjectp->isDead()
            || now >= mNextMuteCheck
            || mMuteCheckGeneration != sMuteListGeneration
            || mMuteCheckParcelId != parcel_id
            || mMuteCheckRegion != region
            || mMuteCheckRlvBlocked != rlv_blocked) // <ID/> RLVa taper reached or left zero
        {
            // A new source starts at a random phase so sources do not all check on one frame
            mNextMuteCheck = now + (mNextMuteCheck == 0.0 ? ll_frand(0.25f) : 0.25);
            mMuteCheckGeneration = sMuteListGeneration;
            mMuteCheckParcelId = parcel_id;
            mMuteCheckRegion = region;
            mMuteCheckRlvBlocked = rlv_blocked; // <ID/>
            updateMute();
        }
    }
    // </FS:Trish>

    if (!mObjectp)
    {
        return;
    }

    if (mObjectp->isDead())
    {
        mObjectp = NULL;
        return;
    }

    if (mSourceMuted)
    {
        return;
    }

    // <ID> Taper the sound off toward the edge of the allowed radius instead of cutting it
    mGain = mObjectGain * mRlvGain;
    // </ID>

    if (mObjectp->isHUDAttachment())
    {
        mPositionGlobal = gAgentCamera.getCameraPositionGlobal();
    }
    else
    {
        mPositionGlobal = mObjectp->getPositionGlobal();
    }
    if (mObjectp->getSubParent())
    {
        mVelocity = mObjectp->getSubParent()->getVelocity();
    }
    else
    {
        mVelocity = mObjectp->getVelocity();
    }

    LLAudioSource::update();
}
