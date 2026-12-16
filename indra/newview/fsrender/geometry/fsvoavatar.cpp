/**
 * @file fsvoavatar.cpp
 * @brief Firestorm additions to LLVOAvatar: impostor budget, rank hysteresis and fade, pose signatures,
 * animation LOD skipped frames, deferred attachment moves, skin palette prebuild, reuse and sweep, hidden
 * update period, name tag throttling and pills, keep-self-loaded, animation repair and start order, seat
 * follow-cams, cloud and appearance recovery, profiling timers. Split from llvoavatar.cpp (2026-12-11),
 * code moved unchanged. The members are declared in fsvoavatarmembers.h, inside class LLVOAvatar.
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

#include "fsrender/geometry/fsvoavatar.h"

#include "llvoavatar.h"

#include <algorithm>
#include <atomic>
#include <iterator>
#include <map>
#include <tuple>
#include <unordered_map>
#include <vector>

#include "llagent.h"
#include "llagentcamera.h"
#include "llanimationstates.h"
#include "llappviewer.h"
#include "lldrawable.h"
#include "llfollowcam.h"
#include "llgl.h"
#include "llhudnametag.h"
#include "llkeyframemotion.h"
#include "llmotioncontroller.h"
#include "llskinningutil.h"
#include "llspatialpartition.h"
#include "lluicolortable.h"
#include "llviewercamera.h"
#include "llviewercontrol.h"
#include "llviewershadermgr.h"
#include "pipeline.h"
#include "fsrender/geometry/fslodfade.h"

// The render time query of an avatar that was profiled (performance floater, avatar
// auto-tune) was never deleted: one leaked query object per avatar that ever left the scene
void LLVOAvatar::fsDeleteGPUTimerQuery()
{
    if (mGPUTimerQuery && gGLManager.mInited)
    {
        glDeleteQueries(1, &mGPUTimerQuery);
        mGPUTimerQuery = 0;
        mGPUProfilePending = false;
    }
}

// Object updates no longer force a re-rank, so re-rank the remaining avatars here
void LLVOAvatar::fsReRankAfterMarkDead()
{
    static LLCachedControl<bool> perf_rank_hysteresis(gSavedSettings, "FSPerfAvatarRankHysteresis", false);
    if (perf_rank_hysteresis)
    {
        setCullNeedsUpdate();
    }
}

// getRenderPosition() of an avatar parented at the object level
LLVector3 LLVOAvatar::fsParentedRenderPosition() const
{
    LLDrawable* parentp = mDrawable->getParent();
    if (!parentp)
    {
        // Parented at the object level but the parent drawable doesn't exist (yet)
        return getPositionAgent();
    }
    return getPosition() * parentp->getRenderMatrix();
}

// An impostor's skeleton (the pelvis below) moves only on its throttled updates, while its render
// position follows a vehicle it sits on every frame: following the pelvis left the extents, and so the card
// drawn at their centre, behind until the next update. Between updates they follow the render position.
// Called by updateSpatialExtents() for an impostor between its updates.
void LLVOAvatar::fsExtentsFollowRenderPos()
{
    const LLVector3 render_pos = getRenderPosition();
    const LLVector3 shift = render_pos - mFSExtentRenderPos;
    mLastAnimExtents[0] += shift;
    mLastAnimExtents[1] += shift;
    mFSExtentRenderPos = render_pos;
    mLastAnimBasePos = mPelvisp->getWorldPosition();
}

//------------------------------------------------------------------------
// idleUpdate()
//------------------------------------------------------------------------
// FSPerfProfileLogInterval: where "FS Objects Idle Avatars" goes (nested, so each shows its own time)
LLTrace::BlockTimerStatHandle FTM_FS_AV_OBJECT_IDLE("FS Avatar Object Idle");
LLTrace::BlockTimerStatHandle FTM_FS_AV_CHARACTER("FS Avatar Character");
static LLTrace::BlockTimerStatHandle FTM_FS_AV_MISC("FS Avatar Misc");
static LLTrace::BlockTimerStatHandle FTM_FS_AV_EFFECTS("FS Avatar Effects");
static LLTrace::BlockTimerStatHandle FTM_FS_AV_NAME_TAG("FS Avatar Name Tag");
LLTrace::BlockTimerStatHandle FTM_FS_AV_COMPLEXITY("FS Avatar Complexity");
LLTrace::BlockTimerStatHandle FTM_FS_AV_PREAMBLE("FS Avatar Pixel Area and Textures");

// FSRenderKeepSelfLoaded: your own avatar gets the detailed update (attachment moves, lip sync,
// wind) out of view too, so nothing has to catch up the frame it comes back into view. updateCharacter
// already poses it in full when out of view.
void LLVOAvatar::fsKeepSelfDetailedUpdate(bool& detailed_update)
{
    {
        static LLCachedControl<bool> keep_self_loaded(gSavedSettings, "FSRenderKeepSelfLoaded", true);
        if (keep_self_loaded && isSelf() && mIsBuilt)
        {
            detailed_update = true;
        }
    }
}

// Only needed by the voice dots and an existing name tag. idleUpdateNameTag()
// computes it itself if it is about to create a tag.
void LLVOAvatar::fsCalcNameTagPosition(bool voice_enabled, LLVector3& hud_name_pos)
{
    if (voice_enabled || mNameText.notNull())
    {
        hud_name_pos = idleCalcNameTagPosition(mLastRootPos);
    }
    else
    {
        mNameTagPosSkipped = true;
    }
}

// FSPerfProfileLogInterval: idleUpdate()'s updates, timed in parts
void LLVOAvatar::fsIdleUpdateTimedParts(bool detailed_update, bool voice_enabled, const LLVector3& hud_name_pos)
{
    {
        FS_RECORD_BLOCK_TIME(FTM_FS_AV_MISC);
        idleUpdateMisc( detailed_update );
    }
    {
        FS_RECORD_BLOCK_TIME(FTM_FS_AV_EFFECTS);
        idleUpdateVoiceVisualizer(voice_enabled, hud_name_pos);
        idleUpdateAppearanceAnimation();
        if (detailed_update)
        {
            idleUpdateLipSync( voice_enabled );
            idleUpdateLoadingEffect();
            idleUpdateBelowWater(); // wind effect uses this
            idleUpdateWindEffect();
        }
    }
    {
        FS_RECORD_BLOCK_TIME(FTM_FS_AV_NAME_TAG);
        idleUpdateNameTag(hud_name_pos);
    }
}

// True if override_bbox() would leave the drawable exactly as it is: same extents, same
// position group, same bin radius and already in the right partition.
bool override_bbox_unchanged(LLDrawable* drawable, const LLVector4a* extents)
{
    LLSpatialGroup* group = drawable->getSpatialGroup();
    if (!group || group->getSpatialPartition() != drawable->getSpatialPartition())
    {
        return false;
    }

    const LLVector4a* cur = drawable->getSpatialExtents();
    const LLVector4a& pos = drawable->getPositionGroup();
    for (S32 i = 0; i < 3; ++i)
    {
        if (cur[0][i] != extents[0][i] || cur[1][i] != extents[1][i] || pos[i] != 0.f)
        {
            return false;
        }
    }

    F32 old_radius = drawable->getBinRadius();
    drawable->updateBinRadius();
    return drawable->getBinRadius() == old_radius;
}

// FSPerfParallelAvatarUpdate
// Called by idleUpdateMisc() before it moves the attachments. True when the pose of this avatar
// is still queued, FSParallelAvatar::endIdle() then calls fsMoveDeferredAttachments().
bool LLVOAvatar::fsDeferAttachmentMoves(bool& visible)
{
    if (mFSAttachMovesOnly)
    {
        visible = mFSAttachMovesVisible;
        return false;
    }
    if (mFSPosePending)
    {
        mFSAttachMovesPending = true;
        mFSAttachMovesVisible = visible;
        return true;
    }
    return false;
}

// Main thread, after the queued pose and finishPose()
void LLVOAvatar::fsMoveDeferredAttachments()
{
    if (!mFSAttachMovesPending)
    {
        return;
    }
    mFSAttachMovesPending = false;
    if (isDead() || mDrawable.isNull())
    {
        return;
    }
    mFSAttachMovesOnly = true;
    idleUpdateMisc(true);
    mFSAttachMovesOnly = false;
}

// FSRenderKeepSelfLoaded: your own small attachments follow the joints out of view too, so their
// place in the octree is current and they aren't culled at a stale place when you come back into view
void LLVOAvatar::fsKeepSelfAttachmentsVisible(bool& visible)
{
    {
        static LLCachedControl<bool> keep_self_loaded(gSavedSettings, "FSRenderKeepSelfLoaded", true);
        if (keep_self_loaded && isSelf())
        {
            visible = true;
        }
    }
}

// Status, colors (contact sets, mute, radar, marks), distance and complexity were evaluated
// for every tag every frame. Plain name tags re-check them a few times a second, chat bubbles still
// rebuild every frame and clearNameTag() (mNameIsSet) forces an immediate rebuild.
// True: idleUpdateNameTagText() keeps the tag as it is this frame.
bool LLVOAvatar::fsNameTagStateThrottled(bool new_name)
{
    constexpr F32 NAME_TAG_STATE_REFRESH_SECONDS = 0.25f;
    if (!new_name && mNameIsSet && !mVisibleChat && !mVisibleTyping &&
        mNameTagStateTimer.getElapsedTimeF32() < NAME_TAG_STATE_REFRESH_SECONDS)
    {
        return true;
    }
    mNameTagStateTimer.reset();
    return false;
}

// Pill style name tags (LLHUDNameTag::setFSPill): whose profile picture, and the ring that
// tells the chat range: green within whisper range, yellow within chat range, red within shout range
void LLVOAvatar::fsUpdateNameTagPill(F32 chat_range_whisper_squared, F32 chat_range_say_squared, F32 chat_range_shout_squared)
{
    {
        static LLUIColor ring_whisper = LLUIColorTable::instance().getColor("NameTagRingWhisper", LLColor4(0.30f, 0.85f, 0.35f, 1.f));
        static LLUIColor ring_say = LLUIColorTable::instance().getColor("NameTagRingSay", LLColor4(0.98f, 0.80f, 0.20f, 1.f));
        static LLUIColor ring_shout = LLUIColorTable::instance().getColor("NameTagRingShout", LLColor4(0.95f, 0.30f, 0.25f, 1.f));
        bool has_ring = false;
        LLColor4 ring_color;
        if (!isSelf())
        {
            const F64 distance_squared = dist_vec_squared(getPositionGlobal(), gAgent.getPositionGlobal());
            has_ring = distance_squared <= chat_range_shout_squared;
            ring_color = distance_squared <= chat_range_whisper_squared ? ring_whisper.get()
                       : distance_squared <= chat_range_say_squared ? ring_say.get() : ring_shout.get();
        }
        mNameText->setFSPill(getID(), has_ring, ring_color);
    }
}

// Avatars outside the camera view ran a full character update (root, head, ~200 joint
// matrices) every frame. Their animations still advance through the hidden update in between.
// Visibility only covers the main camera, so keep it short with sun shadows on.
// Kept out of mUpdatePeriod: isImpostor() treats mUpdatePeriod > 1 as impostored, which made every
// avatar coming back into view regenerate an impostor and render as one for a frame.
// Called at the end of computeUpdatePeriod().
void LLVOAvatar::fsComputeHiddenUpdatePeriod()
{
    mHiddenUpdatePeriod = 1;
    if (mUpdatePeriod == 1
        && mDrawable.notNull()
        && !isVisible()
        && !isSelf()
        && !isUIAvatar()
        && !mNeedsAnimUpdate)
    {
        static LLCachedControl<U32> hidden_update_period(gSavedSettings, "RenderHiddenAvatarUpdatePeriod", 1);
        S32 period = llmax(1, (S32)hidden_update_period());
        // ... but only for an avatar that can still cast a sun shadow (FSRenderAvatarShadowDistance,
        // FSRenderAvatarShadowCascades): one too far to cast any kept every 2nd frame for a shadow never drawn.
        // Safe here: outside a shadow pass this is only the distance test.
        if (LLPipeline::RenderShadowDetail > 0 && !LLPipeline::isBeyondAvatarShadowDistance(this))
        {
            period = llmin(period, 2);
        }
        mHiddenUpdatePeriod = period;
    }
}

// Each refresh is a full render of the avatar. An impostor whose pose hasn't moved since it was drawn
// looks the same, so it is only checked every 4 seconds and redrawn when the pose moved, or after 16 seconds
// (lighting, the sky). Moving, turning, distance and appearance changes redraw it through their own reasons.
// Called by computeNeedsUpdate() for its 4 second refresh.
void LLVOAvatar::fsSkipUnchangedImpostorRefresh(bool& needs_update_by_max_time, const F32 MAX_IMPOSTOR_INTERVAL)
{
    constexpr F32 FS_IMPOSTOR_STILL_MAX_AGE = 16.f;
    if (needs_update_by_max_time && !isSelf() && mImpostor.isComplete() &&
        gFrameTimeSeconds - mLastImpostorUpdateFrameTime < FS_IMPOSTOR_STILL_MAX_AGE)
    {
        if (gFrameTimeSeconds < mFSImpostorAgeCheckTime)
        {
            needs_update_by_max_time = false;
        }
        else if (fsPoseSignature() == mFSImpostorPoseSig)
        {
            needs_update_by_max_time = false;
            mFSImpostorAgeCheckTime = gFrameTimeSeconds + MAX_IMPOSTOR_INTERVAL;
        }
    }
}

// FSPerfAnimationLOD (fsanimationlod.cpp): the rest of updateCharacter() on a frame whose pose
// evaluation is skipped
void LLVOAvatar::fsAnimLODSkippedFrame()
{
    mFSAnimLODSkip = false;

    // Keep the animation clock, stops and ease outs going, as for an avatar out of view, so the next
    // evaluated pose is at the right point of every animation
    updateMotions(LLCharacter::HIDDEN_UPDATE);

    // Carry the last pose along with a root that moved or turned. Joints that did not move keep their
    // matrices and serials, so the rigged mesh palettes built from them are reused.
    const S32 joint_updates = LLJoint::sNumUpdates;
    mRoot->updateWorldMatrixChildren();
    if (LLJoint::sNumUpdates != joint_updates)
    {
        // System avatar mesh vertices need to be reskinned.
        mNeedsSkin = true;
    }
    else
    {
        // Nothing moved: idleUpdateMisc() leaves the attachments where they are. The next evaluated pose moves
        // them again, so one that only moves by object updates waits at most the period (up to 4 frames).
        mFSAnimLODStill = true;
    }
}

// FSRenderMotionVectorsObjects: renderImpostor()'s card, for the motion pass (fsmotionobjects.cpp)
void LLVOAvatar::fsImpostorCard(LLVector3& centre, LLVector3& left, LLVector3& up) const
{
    centre = getRenderPosition() + mImpostorOffset;
    LLVector3 at = centre - LLViewerCamera::getInstance()->getOrigin();
    at.normalize();
    left = LLViewerCamera::getInstance()->getUpAxis() % at;
    up = at % left;
    left *= mImpostorDim.mV[0];
    up *= mImpostorDim.mV[1];
}

// FSExperimentalRepairAnimations
void LLVOAvatar::repairAnimations()
{
    constexpr F32 REPAIR_CHECK_PERIOD = 2.f;
    constexpr U32 MAX_REPAIR_ATTEMPTS = 5;

    static LLCachedControl<bool> repair_animations(gSavedSettings, "FSExperimentalRepairAnimations", false);
    if (!repair_animations || isSelf() || isControlAvatar() || isUIAvatar()
        || mAnimRepairTimer.getElapsedTimeF32() < REPAIR_CHECK_PERIOD)
    {
        return;
    }
    mAnimRepairTimer.reset();

    LLMotionController& controller = getMotionController();
    if (controller.isPaused())
    {
        return;
    }

    std::map<LLUUID, U32> attempts;
    for (const auto& [anim_id, sequence] : mPlayingAnimations)
    {
        U32 count = 0;
        if (auto found = mAnimRepairAttempts.find(anim_id); found != mAnimRepairAttempts.end())
        {
            count = found->second;
        }

        // startMotion() plays some animations under another id (female walks and the like)
        const LLUUID motion_id = remapMotionID(anim_id);
        LLMotion* motionp = findMotion(motion_id);
        bool broken = false;
        const char* why = "stopped";
        if (!motionp)
        {
            why = "dropped";
            if (controller.hasMotionFailed(motion_id))
            {
                // Nothing retries a failed load until the sim's animation list changes
                broken = true;
                why = "failed";
            }
            else if (!gAnimLibrary.animStateToString(motion_id))
            {
                // An uploaded animation with no motion at all, though nothing failed: dropped by something
                // else. Unless it is a finished one shot (those may be purged), it should still be playing.
                const LLKeyframeMotion::JointMotionList* data = LLKeyframeDataCache::getKeyframeData(motion_id);
                broken = !data || data->mLoop;
            }
        }
        else if (controller.isMotionLoading(motionp))
        {
            // Keep the count until it is done loading
        }
        else if (controller.isMotionActive(motionp) && !motionp->isStopped())
        {
            count = 0;
        }
        else
        {
            // Finished non-looping animations stay listed until the sim stops them, leave those alone
            LLKeyframeMotion* keyframep = dynamic_cast<LLKeyframeMotion*>(motionp);
            broken = keyframep && keyframep->getLoop();
        }

        if (broken && count < MAX_REPAIR_ATTEMPTS)
        {
            LL_INFOS("FSAnimRepair") << "Restarting " << why << " animation " << anim_id
                                     << " on avatar " << getID() << ", attempt " << (count + 1) << LL_ENDL;
            stopMotion(anim_id, true);
            startMotion(anim_id);
            ++count;
        }

        if (count > 0)
        {
            attempts[anim_id] = count;
        }
    }
    mAnimRepairAttempts.swap(attempts);
}

// Start them in the order the sim started them (its sequence ids), not in the order of
// their UUIDs. Of two animations of the same priority on a joint, the one started last wins
// (LLJointStateBlender), and the motion controller keeps that order however long each takes to
// load (LLMotion::mStartSequence). Started by UUID, a sitting avatar whose AO stand was still
// listed next to the sit could stand on, as it came into view or its list changed, until
// Resync Animations.
// processAnimationStateChanges() starts the new animations here.
void LLVOAvatar::fsStartSignaledAnimations()
{
    // Jump and landing transitions start after the rest of the same update, though. Jumping or
    // landing while moving, the sim swaps walk for stand in the same update as the pre-jump or
    // landing, and the stand may come later in its order; started last, it made the AO's stand
    // the state it played, over its pre-jump or landing (the AO plays the state started last).
    std::vector<std::tuple<bool, S32, LLUUID>> to_start;
    for (const auto& [signaled_id, sequence] : mSignaledAnimations)
    {
        AnimIterator found_anim = mPlayingAnimations.find(signaled_id);

        // signaled but not playing, or different sequence id, start motion
        if (found_anim == mPlayingAnimations.end() || found_anim->second != sequence)
        {
            const bool transition = signaled_id == ANIM_AGENT_PRE_JUMP || signaled_id == ANIM_AGENT_LAND ||
                                    signaled_id == ANIM_AGENT_MEDIUM_LAND || signaled_id == ANIM_AGENT_STANDUP;
            to_start.emplace_back(transition, sequence, signaled_id);
        }
    }
    std::sort(to_start.begin(), to_start.end());
    for (const auto& [transition, sequence, start_id] : to_start)
    {
        if (processSingleAnimationStateChange(start_id, true))
        {
            mPlayingAnimations[start_id] = sequence;
        }
    }
}

// Follow-cam sources belonging to the current seat, retained for missing-parent recovery: sitOnObject()
// remembers them, getOffObject() deactivates them
void LLVOAvatar::fsRememberSitFollowCamSources(LLViewerObject* sit_object)
{
    mSitFollowCamSources.clear();
    mSitFollowCamSources.push_back(sit_object->getID());
    LLViewerObject::const_child_list_t& child_list = sit_object->getChildren();
    for (LLViewerObject::const_child_list_t::const_iterator iter = child_list.begin();
         iter != child_list.end(); ++iter)
    {
        LLViewerObject* child_objectp = *iter;
        if (child_objectp)
        {
            mSitFollowCamSources.push_back(child_objectp->getID());
        }
    }
}

void LLVOAvatar::fsStopSitFollowCams()
{
    // A completely missing parent is the borked-vehicle case. Deactivate only
    // the sources remembered for this seat, leaving unrelated HUD followcams intact.
    for (const LLUUID& source_id : mSitFollowCamSources)
    {
        stopMotionFromSource(source_id);
        LLFollowCamMgr::getInstance()->setCameraActive(source_id, false);
    }

    if (!LLFollowCamMgr::getInstance()->getActiveFollowCamParams())
    {
        gAgentCamera.notifyFollowCamParamsCleared();
    }
}

// Re-request sooner while the shape or a body bake is still missing, backing off
// to the usual timeout. Waiting on textures or attachments keeps the usual timeout.
// updateRuthTimer() passes the usual timeout in timeout.
void LLVOAvatar::fsCloudFastRetryTimeout(F32& timeout)
{
    static LLCachedControl<bool> cloud_fast_retry(gSavedSettings, "FSAvatarCloudFastRetry");
    static const F32 FAST_RETRY_SECONDS[] = { 15.f, 30.f, 60.f };
    if (cloud_fast_retry && mCloudRetryCount < LL_ARRAY_SIZE(FAST_RETRY_SECONDS) && getHasMissingParts())
    {
        timeout = FAST_RETRY_SECONDS[mCloudRetryCount];
    }
}

// Appearance messages are unreliable UDP and can arrive out of order during an
// outfit change. Drop one that is older than the last applied, but only when they arrive
// close together, so a COF that really went backwards (recreated) can't lock out updates.
// Equal versions are resends, e.g. replies to a re-request, and still apply.
// True: processAvatarAppearance() drops the message.
bool LLVOAvatar::fsDropStaleAppearance(S32 appearance_version, S32 thisAppearanceVersion, F32 seconds_since_last_appearance)
{
    static LLCachedControl<bool> drop_stale_appearance(gSavedSettings, "FSAvatarDropStaleAppearance");
    const F32 STALE_APPEARANCE_WINDOW_SECONDS = 10.f;
    if (drop_stale_appearance && appearance_version > 0
        && thisAppearanceVersion > 0 && mLastUpdateReceivedCOFVersion > 0
        && thisAppearanceVersion < mLastUpdateReceivedCOFVersion
        && seconds_since_last_appearance < STALE_APPEARANCE_WINDOW_SECONDS)
    {
        LL_INFOS("Avatar") << "Dropping out of order appearance for " << getID() << ", version " << thisAppearanceVersion
            << " is older than " << mLastUpdateReceivedCOFVersion << LL_ENDL;
        return true;
    }
    return false;
}

// Palette builds happen on the pose workers too (FSPerfParallelSkinPalettes)
U32 fs_next_palette_build_serial()
{
    static std::atomic<U32> sSerial{ 0 };
    return ++sSerial;
}

// FSPerfParallelSkinPalettes. Any thread, for this avatar only, while the main thread waits for the pose
// workers: rebuilds the palettes this avatar used last frame from the joints just posed, as
// updateSkinInfoMatrixPalette() would, and records the joint serials so their first use this frame can
// check nothing moved since. Skins whose joint numbers were never resolved are left to the main thread,
// as resolving writes the shared skin.
void LLVOAvatar::fsPrebuildMatrixPalettes()
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_AVATAR;
    const bool use_local_origin = LLViewerShaderMgr::sRiggedLocalOrigin;
    const LLVector3 skin_origin = use_local_origin ? (mRoot ? mRoot->getWorldPosition() : getPositionAgent()) : LLVector3::zero;
    for (auto& [hash, entry] : mMatrixPaletteCache)
    {
        // The workers run in idle, before display() counts the frame up and renders it: an entry the
        // last render used carries the current count, and the coming render uses the next one. A frame
        // that skips rendering leaves a stamp ahead; its first use then checks the joint serials.
        const LLMeshSkinInfo* skin = entry.mFSSkin.get();
        if (!skin || entry.mFrame != gFrameCount || !skin->mJointNumsInitialized)
        {
            continue;
        }
        const U32 count = LLSkinningUtil::getMeshJointCount(skin);
        if (count == 0 || skin->mInvBindMatrix.size() < count || skin->mJointNums.size() < count)
        {
            continue;
        }
        // No joint of this palette moved since it was built (an animation LOD skipped frame, a still pose): keep it
        // and its build serial, so it isn't uploaded again and skin-once still has it. Its first use this frame
        // checks the serials once more, as for a fresh build.
        if (entry.mUsesLocalOrigin == use_local_origin && entry.mSkinOrigin == skin_origin &&
            entry.mJointSerials.size() == count && entry.mMatrixPalette.size() == count && entry.mGLMp.size() == count * 12)
        {
            bool unchanged = true;
            for (U32 j = 0; unchanged && j < count; ++j)
            {
                LLJoint* joint = getJoint(skin->mJointNums[j]);
                if (!joint)
                {
                    unchanged = false;
                    break;
                }
                joint->getWorldMatrix4a(); // apply any pending update, as the build would
                unchanged = joint->mWorldMatrixSerial == entry.mJointSerials[j];
            }
            if (unchanged)
            {
                entry.mFrame = gFrameCount + 1;
                entry.mFSPrebuilt = true;
                continue;
            }
        }
        entry.mMatrixPalette.resize(count);
        LLSkinningUtil::initSkinningMatrixPalette(&(entry.mMatrixPalette[0]), count, skin, this);
        entry.mJointSerials.resize(count);
        for (U32 j = 0; j < count; ++j)
        {
            LLJoint* joint = getJoint(skin->mJointNums[j]);
            entry.mJointSerials[j] = joint ? joint->mWorldMatrixSerial : 0;
        }
        entry.mSkinOrigin = skin_origin;
        entry.mGLMp.resize(count * 12);
        F32* mp = &(entry.mGLMp[0]);
        for (U32 i = 0; i < count; ++i)
        {
            const F32* m = entry.mMatrixPalette[i].mMatrix[0].getF32ptr();
            const U32 idx = i * 12;
            mp[idx + 0] = m[0];
            mp[idx + 1] = m[1];
            mp[idx + 2] = m[2];
            mp[idx + 3] = m[12] - skin_origin.mV[VX];
            mp[idx + 4] = m[4];
            mp[idx + 5] = m[5];
            mp[idx + 6] = m[6];
            mp[idx + 7] = m[13] - skin_origin.mV[VY];
            mp[idx + 8] = m[8];
            mp[idx + 9] = m[9];
            mp[idx + 10] = m[10];
            mp[idx + 11] = m[14] - skin_origin.mV[VZ];
        }
        entry.mUsesLocalOrigin = use_local_origin;
        entry.mFSBuildSerial = fs_next_palette_build_serial();
        entry.mFrame = gFrameCount + 1;
        entry.mFSPrebuilt = true;
    }
}

// Every few hundred frames, drop the palettes of skins not used for a while (taken off, LOD
// switched, out of view), so they don't keep their skins alive. Signed: prebuilt entries carry the next
// frame. Main thread, before the lookup, so the entry returned below is never the one erased, and only
// entries no draw used for hundreds of frames go.
// Called by updateSkinInfoMatrixPalette() before its lookup.
void LLVOAvatar::fsSweepMatrixPaletteCache()
{
    if ((S32)(gFrameCount - mFSPaletteCacheSweepFrame) >= 256)
    {
        mFSPaletteCacheSweepFrame = gFrameCount;
        for (auto it = mMatrixPaletteCache.begin(); it != mMatrixPaletteCache.end();)
        {
            if ((S32)(gFrameCount - it->second.mFrame) > 600)
            {
                it = mMatrixPaletteCache.erase(it);
            }
            else
            {
                ++it;
            }
        }
    }
}

// FSPerfParallelSkinPalettes: remember the skin for the pose workers, and take a palette
// they built this frame once no joint in it moved since (the main thread may still move joints after
// the workers: deferred visual params, the poser, attachments)
// True: updateSkinInfoMatrixPalette() returns the entry as it is.
bool LLVOAvatar::fsTakePrebuiltPalette(MatrixPaletteCache& entry, const LLMeshSkinInfo* skin, const bool use_local_origin)
{
    if (entry.mFSSkin.get() != skin)
    {
        entry.mFSSkin = skin;
    }
    if (entry.mFSPrebuilt)
    {
        entry.mFSPrebuilt = false;
        if (entry.mFrame == gFrameCount && entry.mUsesLocalOrigin == use_local_origin)
        {
            const U32 count = (U32)entry.mMatrixPalette.size();
            bool unchanged = count > 0 && count == entry.mJointSerials.size() && skin->mJointNums.size() >= count;
            if (unchanged && use_local_origin)
            {
                unchanged = (mRoot ? mRoot->getWorldPosition() : getPositionAgent()) == entry.mSkinOrigin;
            }
            for (U32 j = 0; unchanged && j < count; ++j)
            {
                LLJoint* joint = getJoint(skin->mJointNums[j]);
                if (!joint)
                {
                    unchanged = false;
                    break;
                }
                joint->getWorldMatrix4a(); // apply any pending update, as the build would
                unchanged = joint->mWorldMatrixSerial == entry.mJointSerials[j];
            }
            if (unchanged)
            {
                return true;
            }
            entry.mFrame = gFrameCount - 1; // rebuild below
        }
    }
    return false;
}

// Rebuild only when a joint in the palette was recomputed since the last build
// True: updateSkinInfoMatrixPalette() returns the entry as it is.
bool LLVOAvatar::fsReuseUnchangedPalette(MatrixPaletteCache& entry, const LLMeshSkinInfo* skin, const bool use_local_origin, const bool reuse_palette)
{
    if (reuse_palette && entry.mFrame != gFrameCount && entry.mUsesLocalOrigin == use_local_origin)
    {
        U32 count = LLSkinningUtil::getMeshJointCount(skin);
        bool unchanged = count > 0 && count == entry.mJointSerials.size() && count == entry.mMatrixPalette.size();
        if (unchanged)
        {
            LLSkinningUtil::initJointNums(const_cast<LLMeshSkinInfo*>(skin), this);
            LLVector3 skin_origin = use_local_origin
                ? (mRoot ? mRoot->getWorldPosition() : getPositionAgent()) : LLVector3::zero;
            unchanged = skin_origin == entry.mSkinOrigin && skin->mJointNums.size() >= count;
            for (U32 j = 0; unchanged && j < count; ++j)
            {
                LLJoint* joint = getJoint(skin->mJointNums[j]);
                if (!joint)
                {
                    unchanged = false;
                    break;
                }
                joint->getWorldMatrix4a(); // apply any pending update, as the build would
                unchanged = joint->mWorldMatrixSerial == entry.mJointSerials[j];
            }
        }
        if (unchanged)
        {
            entry.mFrame = gFrameCount;
            return true;
        }
    }
    return false;
}

// Remember which joint state this palette was built from (updateSkinInfoMatrixPalette())
void LLVOAvatar::fsRecordPaletteJointSerials(MatrixPaletteCache& entry, const LLMeshSkinInfo* skin, U32 count, const bool reuse_palette)
{
    if (reuse_palette && skin->mJointNums.size() >= count && skin->mInvBindMatrix.size() >= count) // FSPerfAnimationLOD
    {
        entry.mJointSerials.resize(count);
        for (U32 j = 0; j < count; ++j)
        {
            LLJoint* joint = getJoint(skin->mJointNums[j]);
            entry.mJointSerials[j] = joint ? joint->mWorldMatrixSerial : 0;
        }
    }
}

// A joint's world matrix serial only changes when the matrix is recomputed, so a pose that holds still
// (a static sit or stand, an animation LOD skipped frame) keeps the same signature
U64 LLVOAvatar::fsPoseSignature()
{
    U64 sig = 0xcbf29ce484222325ULL;
    for (LLAvatarJoint* joint : getSkeleton())
    {
        if (joint)
        {
            sig = (sig ^ joint->mWorldMatrixSerial) * 0x100000001b3ULL;
        }
    }
    return sig;
}

// Per drawable frame caches for culling
bool LLVOAvatar::isImpostorThisFrame()
{
    const S32 frame = LLDrawable::getCurrentFrame();
    if (mImpostorCacheFrame != frame)
    {
        mImpostorCache = isImpostor();
        mImpostorCacheFrame = frame;
    }
    return mImpostorCache;
}

LLVOAvatar::AvatarOverallAppearance LLVOAvatar::getOverallAppearanceThisFrame() const
{
    const S32 frame = LLDrawable::getCurrentFrame();
    if (mAppearanceCacheFrame != frame)
    {
        mAppearanceCache = getOverallAppearance();
        mAppearanceCacheFrame = frame;
    }
    return mAppearanceCache;
}

// The cut between fully drawn avatars and impostors with hysteresis. Ranks follow on-screen
// size and are re-sorted at least once a second, so two avatars of about the same size at the cut
// swapped places with every small camera move, and each turn to impostor drew its impostor again.
// An avatar now has to pass the cut by one rank to become an impostor, and keeps its state for two
// seconds after a change. Avatars out of view (ranked far past the cut) still turn at once.
// shouldImpostor()'s last test.
bool LLVOAvatar::fsShouldImpostorByRank(const F32 rank_factor)
{
    if (!sLimitNonImpostors)
    {
        mFSRankImpostor = false;
        return false;
    }
    if (rank_factor != 1.f)
    {   // the slower update tiers of impostors, no visible switch
        return mVisibilityRank > sMaxNonImpostors * rank_factor;
    }
    constexpr F64 HOLD_SECONDS = 2.0;
    const bool past_cut = mVisibilityRank > sMaxNonImpostors;
    const bool well_past_cut = mVisibilityRank > sMaxNonImpostors + 1;
    // Out of view is what the last rank sort found, not a rank of sMaxNonImpostors * 5 or more: in a crowd
    // (14 or more avatars in view with the Low preset's 3 non-impostors) avatars in view get such ranks
    // too, and taken for out of view they never latched impostor and were drawn in full, every frame.
    //const bool out_of_view = mVisibilityRank >= sMaxNonImpostors * 5;
    const bool out_of_view = mFSRankOutOfView;
    // An out of view rank says nothing about the cut, so it doesn't change (or hold) the state. Out of
    // view nothing is drawn; in view, the rank is stale until the next re-sort, as when sitting moves
    // the avatar under the seat and it misses a frame of visibility. Latching impostor from it drew a
    // visible avatar well inside the cut as an impostor for the whole hold.
    if (out_of_view)
    {
        if (mDrawable.notNull() && mDrawable->isVisible())
        {
            // Came into view since the last sort: ask for a sort now, or it would be drawn in full (with a
            // full update every frame) for up to a second, however far past the cut it is
            sAvatarCullNeedsUpdate = true;
            return mFSRankImpostor;
        }
        return true;
    }
    const bool wanted = mFSRankImpostor ? past_cut : well_past_cut;
    if (wanted != mFSRankImpostor)
    {
        const F64 now = LLFrameTimer::getElapsedSeconds();
        if (now - mFSRankImpostorChanged >= HOLD_SECONDS)
        {
            mFSRankImpostor = wanted;
            mFSRankImpostorChanged = now;
        }
    }
    return mFSRankImpostor;
}

// FSRenderFadeLOD: the impostor dissolves away over the avatar now drawn in full, over
// FSRenderFadeInTime from the moment the rank cut changed (shouldImpostor). Never 0 while it lasts,
// which the impostor shader reads as "no dissolve".
F32 LLVOAvatar::fsImpostorFadeOut() const
{
    if (mFSRankImpostor || mFSRankImpostorChanged <= 0.0 || !FSLODFade::active())
    {
        return 0.f;
    }
    static LLCachedControl<F32> fade_time(gSavedSettings, "FSRenderFadeInTime", 0.6f);
    const F32 duration = fade_time;
    const F32 elapsed = (F32)(LLFrameTimer::getElapsedSeconds() - mFSRankImpostorChanged);
    if (duration <= 0.f || elapsed >= duration)
    {
        return 0.f;
    }
    const F32 x = llmax(elapsed, 0.f) / duration;
    return llmax(1.f - x * x * (3.f - 2.f * x), 1.e-4f);
}

// Impostor update budget. In a crowd, animated impostors are redrawn many times a second
// (their animated extents, the view angle and the distance all drift), and each redraw renders
// the full avatar into its texture. The redraws motion asks for (reasons 2 to 5, and the
// maximum age, 11) are limited to FSImpostorUpdateBudget a frame, no avatar more often than
// every FSImpostorMinInterval seconds; until then it keeps showing its current impostor. A
// missing impostor or an appearance change still redraws at once. The scan starts one avatar
// further each frame so none waits behind the others for long. Budget 0: as before.
// updateImpostors() redraws the impostors here.
//static
void LLVOAvatar::fsUpdateImpostors()
{
    static LLCachedControl<U32> fs_budget(gSavedSettings, "FSImpostorUpdateBudget", 1);
    static LLCachedControl<F32> fs_min_interval(gSavedSettings, "FSImpostorMinInterval", 0.25f);
    static size_t fs_start = 0;
    const size_t fs_count = LLCharacter::sInstances.size();
    const size_t fs_first = fs_count ? fs_start % fs_count : 0;
    U32 fs_done = 0;
    // Urgent redraws (a missing impostor, an appearance change) had no limit: after a pipeline reset or on arriving
    // in a crowd every impostor was drawn in the same frame, each a full render of its avatar. At most this many a
    // frame now; the rest follow on the next frames (an avatar without its impostor yet shows nothing until then).
    constexpr U32 FS_URGENT_PER_FRAME = 4;
    U32 fs_urgent_done = 0;
    // Just come into view: an avatar entering the view cone counts as visible before its occlusion query has
    // answered (a frame or two later), behind a wall too, and its impostor, out of date for the new angle and
    // distance, asked for a redraw at once. Motion redraws now wait for the first few frames of visibility; an
    // avatar the occlusion test then hides stops being visible and isn't redrawn at all. Keyed by avatar, with
    // the frame each one was last seen visible and the frame its current run of visibility began.
    constexpr U32 FS_NEWLY_VISIBLE_FRAMES = 3;
    struct FSVisibleRun
    {
        U32 mSince;
        U32 mLastSeen;
    };
    // By id, not pointer: a deleted avatar's address may be reused by a new one, which would inherit its run
    static std::unordered_map<LLUUID, FSVisibleRun> fs_visible_runs;
    const U32 fs_frame = LLFrameTimer::getFrameCount();
    auto fs_newly_visible = [&](const LLVOAvatar* avatar) -> bool
    {
        FSVisibleRun& run = fs_visible_runs[avatar->getID()];
        if (run.mLastSeen + 1 < fs_frame || run.mSince == 0)
        {
            run.mSince = fs_frame; // a new run of visibility (or a new entry)
        }
        run.mLastSeen = fs_frame;
        return fs_frame - run.mSince < FS_NEWLY_VISIBLE_FRAMES;
    };
    auto fs_visit = [&](LLCharacter* character)
    {
        LLVOAvatar* avatar = (LLVOAvatar*)character;
        // Every visible avatar is noted, whether or not it needs a redraw.
        if (avatar->isDead() || !avatar->isVisible())
        {
            return;
        }
        const bool fs_just_visible = fs_newly_visible(avatar);
        if (avatar->isImpostor() && avatar->needsImpostorUpdate())
        {
            const U32 reason = avatar->mLastImpostorUpdateReason;
            const bool from_motion = (reason >= 2 && reason <= 5) || reason == 11;
            const bool urgent = !avatar->mImpostor.isComplete() || !from_motion;
            if (!urgent && fs_just_visible)
            {
                return; // stays dirty: redrawn once its occlusion is known and it is still visible
            }
            if (urgent && fs_budget > 0)
            {
                if (fs_urgent_done >= FS_URGENT_PER_FRAME)
                {
                    return; // stays dirty, redrawn on a later frame
                }
                ++fs_urgent_done;
            }
            if (!urgent && fs_budget > 0)
            {
                if (fs_done >= fs_budget ||
                    gFrameTimeSeconds - avatar->mLastImpostorUpdateFrameTime < llclamp((F32)fs_min_interval, 0.f, 5.f))
                {
                    return; // stays dirty, redrawn on a later frame
                }
                ++fs_done;
            }
            avatar->calcMutedAVColor();
            gPipeline.generateImpostor(avatar);
        }
    };
    size_t fs_index = 0;
    for (LLCharacter* character : LLCharacter::sInstances)   // from fs_first to the end
    {
        if (fs_index++ >= fs_first)
        {
            fs_visit(character);
        }
    }
    fs_index = 0;
    for (LLCharacter* character : LLCharacter::sInstances)   // then the ones before it
    {
        if (fs_index++ >= fs_first)
        {
            break;
        }
        fs_visit(character);
    }
    ++fs_start;
    // forget avatars not seen visible for a while (gone, or out of view: a new run starts when they are back)
    if ((fs_frame & 255) == 0)
    {
        for (auto it = fs_visible_runs.begin(); it != fs_visible_runs.end(); )
        {
            it = (it->second.mLastSeen + 64 < fs_frame) ? fs_visible_runs.erase(it) : std::next(it);
        }
    }
}

// FSRenderKeepSelfLoaded
//static
bool LLVOAvatar::fsIsSelfPart(const LLViewerObject* objp)
{
    if (!objp)
    {
        return false;
    }
    LLViewerObject* obj = const_cast<LLViewerObject*>(objp);
    if (LLVOAvatar* avatar = obj->asAvatar())
    {
        return avatar->isSelf();
    }
    // an attachment's prims (and an animesh worn) have the wearer up their parent chain; a world object has none
    LLVOAvatar* wearer = obj->getAvatarAncestor();
    if (!wearer || !wearer->isSelf())
    {
        return false;
    }
    const LLViewerObject* root = obj->getRootEdit();
    return !(root && root->isHUDAttachment());
}
