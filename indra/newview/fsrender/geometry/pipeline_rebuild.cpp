/**
 * @file pipeline_rebuild.cpp
 * @brief Rendering pipeline: geometry rebuild queues and dirty marking. Split from pipeline.cpp (2026-12-03, render-architecture), code moved unchanged.
 *
 * $LicenseInfo:firstyear=2005&license=viewerlgpl$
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

#include "fsrender/core/pipeline_internal.h"
#include "fsrender/geometry/fsvovolume.h" // FSRenderEffectiveDrawDistance

// ---- pipeline.cpp lines 3551-4252 (from LLPipeline::updateDrawableGeom) ----

bool LLPipeline::updateDrawableGeom(LLDrawable* drawablep)
{
    bool update_complete = drawablep->updateGeometry();
    if (update_complete && assertInitialized())
    {
        drawablep->setState(LLDrawable::BUILT);
    }
    return update_complete;
}

void LLPipeline::updateGL()
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_PIPELINE;
    {
        while (!LLGLUpdate::sGLQ.empty())
        {
            LLGLUpdate* glu = LLGLUpdate::sGLQ.front();
            glu->updateGL();
            glu->mInQ = false;
            LLGLUpdate::sGLQ.pop_front();
        }
    }
}

void LLPipeline::clearRebuildGroups()
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_PIPELINE;
    LLSpatialGroup::sg_vector_t hudGroups;

    mGroupQ1Locked = true;
    // Iterate through all drawables on the priority build queue,
    for (LLSpatialGroup::sg_vector_t::iterator iter = mGroupQ1.begin();
         iter != mGroupQ1.end(); ++iter)
    {
        LLSpatialGroup* group = *iter;

        if (!group || group->isDead())
        {
            continue;
        }
        // If the group contains HUD objects, save the group
        if (group->isHUDGroup())
        {
            hudGroups.push_back(group);
        }
        // Else, no HUD objects so clear the build state
        else
        {
            group->clearState(LLSpatialGroup::IN_BUILD_Q1);
        }
    }

    // Clear the group
    mGroupQ1.clear();

    // Copy the saved HUD groups back in
    mGroupQ1.assign(hudGroups.begin(), hudGroups.end());
    mGroupQ1Locked = false;
}

void LLPipeline::clearRebuildDrawables()
{
    // Clear all drawables on the priority build queue,
    //for (LLDrawable::drawable_list_t::iterator iter = mBuildQ1.begin();
    for (LLDrawable::drawable_vector_t::iterator iter = mBuildQ1.begin(); // <FS:Trish/>
         iter != mBuildQ1.end(); ++iter)
    {
        LLDrawable* drawablep = *iter;
        if (drawablep && !drawablep->isDead())
        {
            drawablep->clearState(LLDrawable::IN_REBUILD_Q);
        }
    }
    mBuildQ1.clear();

    //clear all moving bridges
    for (LLDrawable::drawable_vector_t::iterator iter = mMovedBridge.begin();
         iter != mMovedBridge.end(); ++iter)
    {
        LLDrawable *drawablep = *iter;
        drawablep->clearState(LLDrawable::EARLY_MOVE | LLDrawable::MOVE_UNDAMPED | LLDrawable::ON_MOVE_LIST | LLDrawable::ANIMATED_CHILD);
    }
    mMovedBridge.clear();

    //clear all moving drawables
    for (LLDrawable::drawable_vector_t::iterator iter = mMovedList.begin();
         iter != mMovedList.end(); ++iter)
    {
        LLDrawable *drawablep = *iter;
        drawablep->clearState(LLDrawable::EARLY_MOVE | LLDrawable::MOVE_UNDAMPED | LLDrawable::ON_MOVE_LIST | LLDrawable::ANIMATED_CHILD);
    }
    mMovedList.clear();

    for (LLDrawable::drawable_vector_t::iterator iter = mShiftList.begin();
        iter != mShiftList.end(); ++iter)
    {
        LLDrawable *drawablep = *iter;
        drawablep->clearState(LLDrawable::EARLY_MOVE | LLDrawable::MOVE_UNDAMPED | LLDrawable::ON_MOVE_LIST | LLDrawable::ANIMATED_CHILD | LLDrawable::ON_SHIFT_LIST);
    }
    mShiftList.clear();
}

// <FS:Trish> Rebuild budget helpers (FSPerfRebuildTimeBudget)
// A group whose rebuild can wait until it comes into view: not a HUD group, not in a spatial bridge
// (avatars, attachments, selected or moving linksets, and every group whose draw infos point at a
// drawable's own matrix) and not seen by any camera, shadow cameras included, this frame or the last.
// postSort runs after this frame's world and shadow culls, so a group coming into view is rebuilt
// before the world camera draws it.
static bool fs_can_defer_group_rebuild(LLSpatialGroup* group)
{
    if (!group || group->isDead() || group->isHUDGroup())
    {
        return false;
    }
    LLSpatialPartition* part = group->getSpatialPartition();
    if (!part || part->isBridge())
    {
        return false;
    }
    return !group->isAnyRecentlyVisible();
}

// FSPerfGroupRebuildBudgetMs: time this frame spent rebuilding groups in view (their geometry, and the
// vertex fills after it). A detail change of one object rebuilds its whole group, so while the camera
// moves and many objects change detail, these rebuilds cost several milliseconds a frame. updateGeom
// reads it and, when it ran over the budget, applies fewer drawable updates (detail changes) the next
// frame, so they spread over more frames. A group in view is never drawn from stale geometry: only the
// change that would dirty it waits.
F32 sFSGroupRebuildMs = 0.f;
// FSRenderMovingRebuildBudget: time the last updateGeom spent applying drawable updates, which cause those rebuilds
static F32 sFSDrawableUpdateMs = 0.f;

// Drawables that must be updated this frame even when the rebuild queue is over its time budget.
static bool fs_is_priority_drawable_rebuild(LLDrawable* drawablep)
{
    // A snapshot's passes must all see the same geometry: an avatars only snapshot compares its
    // black and white passes, and a selected static linkset made active for it gets the bridge it
    // is drawn from in the first pass's rebuild (LLPipeline::beginAvatarOnlySnapshot), its root and
    // unselected parts too. Nothing waits during a snapshot.
    if (gSnapshot)
    {
        return true;
    }
    LLViewerObject* vobj = drawablep->getVObj();
    if (!vobj || vobj->isAvatar() || vobj->isSelected() || vobj->isHUDAttachment())
    {
        return true;
    }
    LLVOAvatar* avatar = vobj->getAvatar();
    return avatar && avatar->isSelf();
}
// </FS:Trish>

void LLPipeline::rebuildPriorityGroups()
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_PIPELINE;
    LL_PROFILE_GPU_ZONE("rebuildPriorityGroups");

    LLTimer update_timer;
    assertInitialized();

    // <FS:Trish> its own time in the long frame log, apart from the caller's
    //gMeshRepo.notifyLoadedMeshes();
    {
        FS_RECORD_BLOCK_TIME(FTM_FS_MESH_REPO_NOTIFY);
        gMeshRepo.notifyLoadedMeshes();
    }
    // </FS:Trish>

    // <FS:Trish> Keep groups that are out of view queued until they come into view
    static LLCachedControl<bool> rebuild_budget(gSavedSettings, "FSPerfRebuildTimeBudget", false);
    // postSort runs this for the camera and again for every shadow pass. Once a frame's scan left only
    // deferred groups, the next passes would scan the same list again: skip that until something new is
    // queued. A group comes into view in the camera cull, which runs before the shadow passes and so
    // before the frame's first scan, and the groups a shadow pass sees are rebuilt by its own postSort loop.
    static U32 s_fs_scan_frame = U32_MAX;
    static size_t s_fs_left_queued = 0;
    const U32 fs_frame = LLFrameTimer::getFrameCount();
    if (rebuild_budget && fs_frame == s_fs_scan_frame && mGroupQ1.size() == s_fs_left_queued)
    {
        return;
    }
    LLSpatialGroup::sg_vector_t deferred_groups;
    // </FS:Trish>

    mGroupQ1Locked = true;
    LLTimer fs_rebuild_timer; // <FS:Trish/> FSPerfGroupRebuildBudgetMs
    // Iterate through all drawables on the priority build queue,
    for (LLSpatialGroup::sg_vector_t::iterator iter = mGroupQ1.begin();
         iter != mGroupQ1.end(); ++iter)
    {
        LLSpatialGroup* group = *iter;
        // <FS:Trish> still IN_BUILD_Q1, so markRebuild won't queue it twice
        if (rebuild_budget && fs_can_defer_group_rebuild(group))
        {
            deferred_groups.push_back(group);
            continue;
        }
        // </FS:Trish>
        group->rebuildGeom();
        group->clearState(LLSpatialGroup::IN_BUILD_Q1);
    }
    sFSGroupRebuildMs += fs_rebuild_timer.getElapsedTimeF32().value() * 1000.f; // <FS:Trish/>

    // <FS:Trish> Swap instead of copying the pointers, the old saved groups are released by the clear just the same
    //mGroupSaveQ1 = mGroupQ1;
    mGroupSaveQ1.swap(mGroupQ1);
    // </FS:Trish>
    mGroupQ1.clear();
    mGroupQ1.swap(deferred_groups); // <FS:Trish/>
    mGroupQ1Locked = false;
    // <FS:Trish> what is left queued now is all deferred
    s_fs_scan_frame = fs_frame;
    s_fs_left_queued = mGroupQ1.size();
    // </FS:Trish>

}

void LLPipeline::updateGeom(F32 max_dtime)
{
    LLTimer update_timer;
    LLPointer<LLDrawable> drawablep;

    LL_RECORD_BLOCK_TIME(FTM_GEO_UPDATE);
    if (gCubeSnapshot)
    {
        return;
    }

    assertInitialized();

    fs_flush_distance_cull(); // <FS:Trish/> FSRenderEffectiveDrawDistance: groups of objects that went past their distance or came back

    // <FS:Trish> Avatars only snapshot: the preview session's selected linksets go back to static
    // once it is over, before this frame's rebuilds
    if (!gSnapshot && !mAvatarOnlyActivated.empty())
    {
        fs_check_avatar_only_session();
    }
    // </FS:Trish>

    // notify various object types to reset internal cost metrics, etc.
    // for now, only LLVOVolume does this to throttle LOD changes
    LLVOVolume::preUpdateGeom();

    // <FS:Trish> Respect max_dtime: once over budget, leave the remaining non-priority drawables queued for the next frame
    static LLCachedControl<bool> rebuild_budget(gSavedSettings, "FSPerfRebuildTimeBudget", false);
    U32 num_updated = 0;
    bool over_budget = false;
    fs_update_camera_motion();
    bool fs_throttling = false;
    F32 fs_loop_cap_s = 0.f; // FSRenderMovingRebuildBudget: the drawable loop's own time cap, 0 for none
    // FSPerfGroupRebuildBudgetMs: fewer drawable updates while the group rebuilds they cause run over
    // budget, only while the camera moves fast: once it settles, detail catches up at full speed.
    // Smoothed over a few frames, so one heavy frame doesn't stall detail changes. Independent of
    // FSPerfRebuildTimeBudget, whose time limit it uses while it throttles.
    {
        static LLCachedControl<F32> group_budget_ms(gSavedSettings, "FSPerfGroupRebuildBudgetMs", 4.f);
        static F32 s_group_ms_avg = 0.f;
        const F32 last_group_ms = sFSGroupRebuildMs; // FSRenderMovingRebuildBudget
        s_group_ms_avg = s_group_ms_avg * 0.6f + sFSGroupRebuildMs * 0.4f;
        sFSGroupRebuildMs = 0.f;
        // FSRenderMovingRebuildBudget: also while walking (FSRenderLighterWhileMoving), with a budget of what the
        // last frame left of the target frame time, between 1 ms and FSPerfGroupRebuildBudgetMs
        // and for a moment after the camera settles, so the backlog of the walk spreads over a few frames
        // instead of landing in the first still one
        FSMoving::noteGroupRebuildMs(last_group_ms);
        const bool walk_budget = (FSMoving::rebuildBudget() || FSMoving::rebuildSettling()) && group_budget_ms > 0.f;
        F32 budget_ms = group_budget_ms;
        if (walk_budget)
        {
            budget_ms = FSMoving::frameRebuildBudgetMs(group_budget_ms, (F32)gFrameIntervalSeconds.value() * 1000.f, last_group_ms);
        }
        static U32 s_frames = 0;
        static U32 s_throttled = 0;
        static F32 s_peak_ms = 0.f;
        static LLFrameTimer s_log_timer;
        ++s_frames;
        s_peak_ms = llmax(s_peak_ms, s_group_ms_avg);
        if ((sFSCameraMovingFast || walk_budget) && group_budget_ms > 0.f && s_group_ms_avg > budget_ms)
        {
            max_dtime *= llclamp(budget_ms / s_group_ms_avg, 0.1f, 1.f);
            fs_throttling = true;
            ++s_throttled;
        }
        // FSRenderMovingRebuildBudget: the throttle above reacts a frame late, after a burst of detail changes
        // already cost a 20-30 ms frame. While moving, the drawable updates are also capped up front to what
        // should cause about the budget's worth of group rebuilds, from how many ms of rebuilds a ms of updates
        // has been causing lately. At least one drawable is always updated.
        // The cap is timed from the start of the drawable loop (fs_loop_cap_s), not from the start of updateGeom:
        // the queue's sort alone could use it up, and then one drawable a frame was all that went. The frame's
        // group rebuilds are not all caused by the drawable updates (shadow passes, groups coming into view, new
        // objects), so the ratio is held to at most 4, and the cap never drops below 1 ms.
        static F32 s_rebuild_ratio = 0.f; // group rebuild ms per ms of drawable updates
        if (sFSDrawableUpdateMs > 0.05f)
        {
            const F32 ratio = llmin(last_group_ms / sFSDrawableUpdateMs, 4.f);
            s_rebuild_ratio = s_rebuild_ratio > 0.f ? s_rebuild_ratio * 0.8f + ratio * 0.2f : ratio;
        }
        if (walk_budget && s_rebuild_ratio > 0.f)
        {
            const F32 cap = llmax(budget_ms / s_rebuild_ratio, 1.f) * 0.001f;
            if (cap < max_dtime)
            {
                fs_loop_cap_s = cap;
                fs_throttling = true;
            }
        }
        if (walk_budget)
        {
            FSMoving::Stats& motion_stats = FSMoving::stats();
            ++motion_stats.mBudgetFrames;
            motion_stats.mBudgetThrottled += fs_throttling ? 1 : 0;
            motion_stats.mBudgetMsSum += budget_ms;
            motion_stats.mGroupMsSum += last_group_ms;
            motion_stats.mGroupMsPeak = llmax(motion_stats.mGroupMsPeak, last_group_ms);
        }
        if (s_log_timer.getElapsedTimeF32() > 10.f)
        {
            if (s_throttled > 0)
            {
                LL_INFOS("FSRebuild") << "Group rebuilds over " << (F32)group_budget_ms << " ms while the camera moved fast in "
                                      << s_throttled << " of " << s_frames << " frames (peak " << llformat("%.1f", s_peak_ms)
                                      << " ms): detail changes spread over more frames" << LL_ENDL;
            }
            s_frames = 0;
            s_throttled = 0;
            s_peak_ms = 0.f;
            s_log_timer.reset();
        }
    }
    const bool fs_budget_active = rebuild_budget || fs_throttling;
    // When the queue may be cut short, what is in view and nearest goes first: coming back to where you
    // were, the objects around you sharpen before the distant ones (as the viewer used to sort it)
    static LLCachedControl<bool> nearest_first(gSavedSettings, "FSPerfRebuildNearestFirst", false);
    if (fs_budget_active && nearest_first && mBuildQ1.size() > 1)
    {
        LL_PROFILE_ZONE_NAMED_CATEGORY_PIPELINE("fs sort build queue");
        // The keys are taken once, before sorting: isVisible() needs the drawable to be in the octree
        // (a queued drawable may not be yet, or any more) and marks it visible as it goes, which a
        // comparison must not do. Null and dead entries go last.
        struct FSQueuedDrawable
        {
            LLPointer<LLDrawable> mDrawable;
            bool mVisible;
            F32 mDistance;
        };
        static std::vector<FSQueuedDrawable> s_keyed;
        s_keyed.clear();
        s_keyed.reserve(mBuildQ1.size());
        for (LLPointer<LLDrawable>& drawable : mBuildQ1)
        {
            const bool alive = drawable.notNull() && !drawable->isDead();
            const bool visible = alive && drawable->getEntry() && drawable->isVisible();
            const F32 distance = alive ? drawable->mDistanceWRTCamera : F32_MAX;
            s_keyed.push_back({ std::move(drawable), visible, distance });
        }
        std::stable_sort(s_keyed.begin(), s_keyed.end(),
            [](const FSQueuedDrawable& lhs, const FSQueuedDrawable& rhs)
            {
                if (lhs.mVisible != rhs.mVisible)
                {
                    return lhs.mVisible;
                }
                return lhs.mDistance < rhs.mDistance;
            });
        for (size_t i = 0; i < s_keyed.size(); ++i)
        {
            mBuildQ1[i] = std::move(s_keyed[i].mDrawable);
        }
        s_keyed.clear();
    }
    // </FS:Trish>

    // Iterate through all drawables on the priority build queue,
    // <FS:Trish> Compacted in place, indexed because updateDrawableGeom() can append to the queue
    //for (LLDrawable::drawable_list_t::iterator iter = mBuildQ1.begin();
    //     iter != mBuildQ1.end();)
    //{
    //    LLDrawable::drawable_list_t::iterator curiter = iter++;
    //    LLDrawable* drawablep = *curiter;
    size_t write_idx = 0;
    LLTimer fs_loop_timer; // FSRenderMovingRebuildBudget: the drawable updates alone
    for (size_t read_idx = 0; read_idx < mBuildQ1.size(); ++read_idx)
    {
        LLPointer<LLDrawable> drawablep = mBuildQ1[read_idx];
        bool keep = false;
    // </FS:Trish>
        // <FS:Trish> Always update at least one drawable, then stop once the time budget is used up
        if (fs_budget_active && drawablep && !drawablep->isDead() && num_updated > 0 && !over_budget)
        {
            // <FS:Trish> 2026-12-05: queue preparation must not consume the drawable-update budget.
            //over_budget = update_timer.getElapsedTimeF32() > max_dtime ||
            over_budget = fs_loop_timer.getElapsedTimeF32() > max_dtime ||
                          (fs_loop_cap_s > 0.f && fs_loop_timer.getElapsedTimeF32() > fs_loop_cap_s);
            // </FS:Trish>
        }
        // What only moves (child prims moving against their root, scale changes, snaps) never waits: it is
        // cheap, and a group rebuilt before it would take the object's old transform. Animated children
        // don't wait for the FSRenderMovingRebuildBudget cap: they would lag or jump until the camera stops
        // Only a drawable built before waits (a detail change of something already drawn): one never built yet, new
        // from the object cache or a region just entered, has nothing to draw until it is. With thousands queued after
        // a few mainland crossings and the cut at 5 % of a frame (a tenth of it while moving), new objects and
        // neighbours' ground appeared minutes late; a right click (priority) or turning the budget off showed them.
        if (over_budget && drawablep && !drawablep->isDead() && drawablep->isState(LLDrawable::BUILT) &&
            !fs_is_priority_drawable_rebuild(drawablep) &&
            !(drawablep->isState(LLDrawable::REBUILD_POSITION) && !drawablep->isState(LLDrawable::REBUILD_VOLUME)) &&
            !(fs_loop_cap_s > 0.f && drawablep->isState(LLDrawable::ANIMATED_CHILD)))
        {
            keep = true;
        }
        else
        // </FS:Trish>
        if (drawablep && !drawablep->isDead())
        {
            ++num_updated; // <FS:Trish/>
            if (drawablep->isUnload())
            {
                drawablep->unload();
                drawablep->clearState(LLDrawable::FOR_UNLOAD);
            }

            if (updateDrawableGeom(drawablep))
            {
                drawablep->clearState(LLDrawable::IN_REBUILD_Q);
                //mBuildQ1.erase(curiter); // <FS:Trish/>
            }
            // <FS:Trish>
            else
            {
                keep = true;
            }
            // </FS:Trish>
        }
        // <FS:Trish>
        //else
        //{
        //    mBuildQ1.erase(curiter);
        //}
        if (keep)
        {
            if (write_idx != read_idx)
            {
                mBuildQ1[write_idx] = drawablep;
            }
            ++write_idx;
        }
        // </FS:Trish>
    }
    mBuildQ1.resize(write_idx); // <FS:Trish/>
    sFSDrawableUpdateMs = fs_loop_timer.getElapsedTimeF32().value() * 1000.f; // <FS:Trish/> FSRenderMovingRebuildBudget

    updateMovedList(mMovedBridge);
}

void LLPipeline::markVisible(LLDrawable *drawablep, LLCamera& camera)
{
    if(drawablep && !drawablep->isDead())
    {
        if (drawablep->isSpatialBridge())
        {
            const LLDrawable* root = ((LLSpatialBridge*) drawablep)->mDrawable;
            llassert(root); // trying to catch a bad assumption

            if (root && //  // this test may not be needed, see above
                    root->getVObj()->isAttachment())
            {
                LLDrawable* rootparent = root->getParent();
                if (rootparent) // this IS sometimes NULL
                {
                    LLViewerObject *vobj = rootparent->getVObj();
                    llassert(vobj); // trying to catch a bad assumption
                    if (vobj) // this test may not be needed, see above
                    {
                        LLVOAvatar* av = vobj->asAvatar();
                        // <FS:Trish> Avatar-wide checks cached once per avatar per frame instead of per attachment and pass
                        //if (av &&
                        //    ((!sImpostorRender && av->isImpostor()) //ignore impostor flag during impostor pass
                        //     //|| av->isInMuteList() // <FS:Ansariel> Partially undo MAINT-5700: Draw imposter for muted avatars
                        //     || (LLVOAvatar::AOA_JELLYDOLL == av->getOverallAppearance() && !av->needsImpostorUpdate()) ))
                        if (av &&
                            ((!sImpostorRender && av->isImpostorThisFrame()) //ignore impostor flag during impostor pass
                             || (LLVOAvatar::AOA_JELLYDOLL == av->getOverallAppearanceThisFrame() && !av->needsImpostorUpdate()) ))
                        // </FS:Trish>
                        {
                            return;
                        }
                    }
                }
            }
            sCull->pushBridge((LLSpatialBridge*) drawablep);
        }
        else
        {

            sCull->pushDrawable(drawablep);
        }

        drawablep->setVisible(camera);
    }
}

void LLPipeline::markMoved(LLDrawable *drawablep, bool damped_motion)
{
    if (!drawablep)
    {
        //LL_ERRS() << "Sending null drawable to moved list!" << LL_ENDL;
        return;
    }

    if (drawablep->isDead())
    {
        LL_WARNS() << "Marking NULL or dead drawable moved!" << LL_ENDL;
        return;
    }

    if (drawablep->getParent())
    {
        //ensure that parent drawables are moved first
        markMoved(drawablep->getParent(), damped_motion);
    }

    assertInitialized();

    if (!drawablep->isState(LLDrawable::ON_MOVE_LIST))
    {
        if (drawablep->isSpatialBridge())
        {
            mMovedBridge.push_back(drawablep);
        }
        else
        {
            mMovedList.push_back(drawablep);
        }
        drawablep->setState(LLDrawable::ON_MOVE_LIST);
    }
    if (! damped_motion)
    {
        drawablep->setState(LLDrawable::MOVE_UNDAMPED); // UNDAMPED trumps DAMPED
    }
    else if (drawablep->isState(LLDrawable::MOVE_UNDAMPED))
    {
        drawablep->clearState(LLDrawable::MOVE_UNDAMPED);
    }
}

void LLPipeline::markShift(LLDrawable *drawablep)
{
    if (!drawablep || drawablep->isDead() || !drawablep->getVObj())
    {
        return;
    }

    assertInitialized();

    if (!drawablep->isState(LLDrawable::ON_SHIFT_LIST))
    {
        drawablep->getVObj()->setChanged(LLXform::SHIFTED | LLXform::SILHOUETTE);
        if (drawablep->getParent())
        {
            markShift(drawablep->getParent());
        }
        mShiftList.push_back(drawablep);
        drawablep->setState(LLDrawable::ON_SHIFT_LIST);
    }
}

void LLPipeline::shiftObjects(const LLVector3 &offset)
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_PIPELINE;
    assertInitialized();

    glClear(GL_DEPTH_BUFFER_BIT);
    gDepthDirty = true;

    LLVector4a offseta;
    offseta.load3(offset.mV);

    for (LLDrawable::drawable_vector_t::iterator iter = mShiftList.begin();
            iter != mShiftList.end(); iter++)
    {
        LLDrawable *drawablep = *iter;
        if (drawablep->isDead() || !drawablep->getVObj())
        {
            continue;
        }
        drawablep->shiftPos(offseta);
        drawablep->clearState(LLDrawable::ON_SHIFT_LIST);
    }
    mShiftList.resize(0);

    for (LLWorld::region_list_t::const_iterator iter = LLWorld::getInstance()->getRegionList().begin();
            iter != LLWorld::getInstance()->getRegionList().end(); ++iter)
    {
        LLViewerRegion* region = *iter;
        for (U32 i = 0; i < LLViewerRegion::NUM_PARTITIONS; i++)
        {
            LLSpatialPartition* part = region->getSpatialPartition(i);
            if (part)
            {
                part->shift(offseta);
            }
        }
    }

    mReflectionMapManager.shift(offseta);

    LLHUDText::shiftAll(offset);
    LLHUDNameTag::shiftAll(offset);

    display_update_camera();
}

void LLPipeline::markTextured(LLDrawable *drawablep)
{
    if (drawablep && !drawablep->isDead() && assertInitialized())
    {
        mRetexturedList.insert(drawablep);
    }
}

void LLPipeline::markGLRebuild(LLGLUpdate* glu)
{
    if (glu && !glu->mInQ)
    {
        LLGLUpdate::sGLQ.push_back(glu);
        glu->mInQ = true;
    }
}

void LLPipeline::markPartitionMove(LLDrawable* drawable)
{
    if (!drawable->isState(LLDrawable::PARTITION_MOVE) &&
        !drawable->getPositionGroup().equals3(LLVector4a::getZero()))
    {
        drawable->setState(LLDrawable::PARTITION_MOVE);
        mPartitionQ.push_back(drawable);
    }
}

void LLPipeline::processPartitionQ()
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_PIPELINE;

    // <FS:ND> A vector is much better suited for the use case of mPartitionQ
    // for (LLDrawable::drawable_list_t::iterator iter = mPartitionQ.begin(); iter != mPartitionQ.end(); ++iter)
    for (LLDrawable::drawable_vector_t::iterator iter = mPartitionQ.begin(); iter != mPartitionQ.end(); ++iter)
    // </FS:ND>
    {
        LLDrawable* drawable = *iter;
        if (!drawable->isDead())
        {
            drawable->updateBinRadius();
            drawable->movePartition();
        }
        drawable->clearState(LLDrawable::PARTITION_MOVE);
    }

    mPartitionQ.clear();
}

void LLPipeline::markMeshDirty(LLSpatialGroup* group)
{
    mMeshDirtyGroup.push_back(group);
}

void LLPipeline::markRebuild(LLSpatialGroup* group)
{
    if (group && !group->isDead() && group->getSpatialPartition())
    {
        // <FS:Trish> FSPerfRegionTeardownBudgetMs: a dying region's groups lose their objects over several
        // frames (LLWorld::fsUpdateDyingRegions), each loss marking the group for a rebuild nothing would draw.
        // Only a region's own partitions: a spatial bridge (an avatar, its attachments, a moving object) keeps the
        // region it was made in, never updated as it crosses, so that region may be dying or already deleted
        // while the bridge is drawn elsewhere (it left the agent's attachments unbuilt).
        LLSpatialPartition* fs_part = group->getSpatialPartition();
        if (!fs_part->isBridge() && fs_part->mRegionp && fs_part->mRegionp->fsIsDead())
        {
            return;
        }
        // </FS:Trish>
        if (!group->hasState(LLSpatialGroup::IN_BUILD_Q1))
        {
            llassert_always(!mGroupQ1Locked);

            mGroupQ1.push_back(group);
            group->setState(LLSpatialGroup::IN_BUILD_Q1);
        }
    }
}

void LLPipeline::markRebuild(LLDrawable *drawablep, LLDrawable::EDrawableFlags flag)
{
    if (drawablep && !drawablep->isDead() && assertInitialized())
    {
        if (!drawablep->isState(LLDrawable::IN_REBUILD_Q))
        {
            mBuildQ1.push_back(drawablep);
            drawablep->setState(LLDrawable::IN_REBUILD_Q); // mark drawable as being in priority queue
        }

        // <FS:Ansariel> FIRE-16485: Crash when calling texture refresh on an object that has a blacklisted copy
        //if (flag & (LLDrawable::REBUILD_VOLUME | LLDrawable::REBUILD_POSITION))
        if ((flag & (LLDrawable::REBUILD_VOLUME | LLDrawable::REBUILD_POSITION)) && drawablep->getVObj().notNull())
        // </FS:Ansariel>
        {
            drawablep->getVObj()->setChanged(LLXform::SILHOUETTE);
        }
        drawablep->setState(flag);
    }
}
