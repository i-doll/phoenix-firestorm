/**
 * @file pipeline_cull.cpp
 * @brief Rendering pipeline: culling and occlusion. Split from pipeline.cpp (2026-12-03, render-architecture), code moved unchanged.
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

// ---- pipeline.cpp lines 3086-3550 (from LLPipeline::visibleObjectsInFrustum) ----


bool LLPipeline::visibleObjectsInFrustum(LLCamera& camera)
{
    for (LLWorld::region_list_t::const_iterator iter = LLWorld::getInstance()->getRegionList().begin();
            iter != LLWorld::getInstance()->getRegionList().end(); ++iter)
    {
        LLViewerRegion* region = *iter;

        for (U32 i = 0; i < LLViewerRegion::NUM_PARTITIONS; i++)
        {
            LLSpatialPartition* part = region->getSpatialPartition(i);
            if (part)
            {
                if (hasRenderType(part->mDrawableType))
                {
                    if (part->visibleObjectsInFrustum(camera))
                    {
                        return true;
                    }
                }
            }
        }
    }

    return false;
}

bool LLPipeline::getVisibleExtents(LLCamera& camera, LLVector3& min, LLVector3& max)
{
    const F32 X = 65536.f;

    min = LLVector3(X,X,X);
    max = LLVector3(-X,-X,-X);

    LLViewerCamera::eCameraID saved_camera_id = LLViewerCamera::sCurCameraID;
    LLViewerCamera::sCurCameraID = LLViewerCamera::CAMERA_WORLD;

    bool res = true;

    for (LLWorld::region_list_t::const_iterator iter = LLWorld::getInstance()->getRegionList().begin();
            iter != LLWorld::getInstance()->getRegionList().end(); ++iter)
    {
        LLViewerRegion* region = *iter;

        for (U32 i = 0; i < LLViewerRegion::NUM_PARTITIONS; i++)
        {
            LLSpatialPartition* part = region->getSpatialPartition(i);
            if (part)
            {
                if (hasRenderType(part->mDrawableType))
                {
                    if (!part->getVisibleExtents(camera, min, max))
                    {
                        res = false;
                    }
                }
            }
        }
    }

    LLViewerCamera::sCurCameraID = saved_camera_id;
    return res;
}

static LLTrace::BlockTimerStatHandle FTM_CULL("Object Culling");

// <FS:Trish> FSRenderKeepSelfLoaded: your own avatar and its world attachments are never occlusion culled by the
// main camera, and keep their detail current while out of view. Out of the view they are not drawn; in it they
// are drawn the frame they come into it, whatever a query from a frame or two before found.
// The groups of the region partitions holding your avatar's bridge and its attachments' bridges, with all their
// parents (an occluded parent culls its whole branch), for the main camera this frame. LLPipeline::doOcclusion
// issues no query for them. Only compared, never followed; sorted once filled, for a binary search per group there.
static std::vector<const LLSpatialGroup*> sFSKeepSelfGroups;

static void fs_keep_self_group(LLDrawable* drawable)
{
    if (!drawable || drawable->isDead())
    {
        return;
    }
    LLSpatialBridge* bridge = drawable->getSpatialBridge();
    LLSpatialGroup* group = bridge ? bridge->getSpatialGroup() : drawable->getSpatialGroup();
    for (; group; group = group->getParent())
    {
        if (std::find(sFSKeepSelfGroups.begin(), sFSKeepSelfGroups.end(), group) != sFSKeepSelfGroups.end())
        {
            break; // its parents are in already
        }
        sFSKeepSelfGroups.push_back(group);
        if (group->isDead() || LLPipeline::sUseOcclusion < 2)
        {
            continue;
        }
        // Drop a query in flight (its answer may be "hidden"), as LLOcclusionCullingGroup::doOcclusion does for a
        // group around the camera: checkOcclusion then releases it without reading it. And clear the hidden state
        // of this group alone (its other branches keep theirs).
        if (group->isOcclusionState(LLSpatialGroup::QUERY_PENDING))
        {
            group->setOcclusionState(LLSpatialGroup::DISCARD_QUERY);
        }
        group->clearOcclusionState(LLSpatialGroup::OCCLUDED);
    }
}

static void fs_keep_self_loaded(LLCamera& camera)
{
    // Only the main camera's cull refills the list: the shadow, probe and impostor culls run between it and
    // doOcclusion, and clearing it there left the list empty by the time doOcclusion read it
    if (gCubeSnapshot || LLViewerCamera::sCurCameraID != LLViewerCamera::CAMERA_WORLD || LLPipeline::sShadowRender ||
        LLPipeline::sReflectionRender || LLPipeline::sImpostorRender)
    {
        return;
    }
    sFSKeepSelfGroups.clear();
    static LLCachedControl<bool> keep_self_loaded(gSavedSettings, "FSRenderKeepSelfLoaded", true);
    if (!keep_self_loaded || !isAgentAvatarValid() || gAgentAvatarp->mDrawable.isNull() || gShiftFrame)
    {
        return;
    }
    LLVOAvatarSelf* self = gAgentAvatarp;
    // Out of view, the detail of your avatar and attachments follows the camera as in view (stateSort only
    // updates it for what it sees), so a mesh LOD the camera moved to is built before you look back
    const bool update_detail = !self->mDrawable->isRecentlyVisible();
    if (update_detail)
    {
        LLSpatialBridge* bridge = self->mDrawable->getSpatialBridge();
        if (bridge && !bridge->isDead())
        {
            bridge->updateDistance(camera, false);
        }
    }
    fs_keep_self_group(self->mDrawable);
    for (const auto& [attachment_point_id, attachment] : self->mAttachmentPoints)
    {
        if (!attachment || attachment->getIsHUDAttachment())
        {
            continue;
        }
        for (const LLPointer<LLViewerObject>& attached_object : attachment->mAttachedObjects)
        {
            if (attached_object.isNull() || attached_object->isDead() || attached_object->mDrawable.isNull())
            {
                continue;
            }
            LLDrawable* drawable = attached_object->mDrawable;
            if (update_detail)
            {
                LLSpatialBridge* bridge = drawable->getSpatialBridge();
                if (bridge && !bridge->isDead())
                {
                    bridge->updateDistance(camera, false);
                }
            }
            fs_keep_self_group(drawable);
            // an animesh worn is drawn from its control avatar's bridge
            LLControlAvatar* control_avatar = attached_object->getControlAvatar();
            if (control_avatar && control_avatar->mDrawable.notNull())
            {
                fs_keep_self_group(control_avatar->mDrawable);
            }
        }
    }
    std::sort(sFSKeepSelfGroups.begin(), sFSKeepSelfGroups.end());
}
// </FS:Trish>

// static
bool LLPipeline::isWaterClip()
{
    // We always pretend that we're not clipping water when rendering mirrors.
    return (gPipeline.mHeroProbeManager.isMirrorPass()) ? false : (!sRenderTransparentWater || gCubeSnapshot) && !sRenderingHUDs;
}

void LLPipeline::updateCull(LLCamera& camera, LLCullResult& result, bool hud_attachments)
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_PIPELINE; //LL_RECORD_BLOCK_TIME(FTM_CULL);
    LL_PROFILE_GPU_ZONE("updateCull"); // should always be zero GPU time, but drop a timer to flush stuff out

    bool water_clip = isWaterClip();

    if (water_clip)
    {

        LLVector3 pnorm;

        F32 water_height = LLEnvironment::instance().getWaterHeight();

        if (sUnderWaterRender)
        {
            //camera is below water, cull above water
            pnorm.setVec(0, 0, 1);
        }
        else
        {
            //camera is above water, cull below water
            pnorm = LLVector3(0, 0, -1);
        }

        LLPlane plane;
        plane.setVec(LLVector3(0, 0, water_height), pnorm);

        camera.setUserClipPlane(plane);
    }
    // <FS:Trish> FSRenderMirrorPlanar: the mirror's world view culls what is behind the mirror (its shadow
    // cameras don't, casters behind it still shadow what is in front)
    else if (LLPlane fs_mirror_plane; FSMirrorPlanar::cullPlane(fs_mirror_plane))
    {
        camera.setUserClipPlane(fs_mirror_plane);
    }
    // </FS:Trish>
    else
    {
        camera.disableUserClipPlane();
    }

    grabReferences(result);

    sCull->clear();

    // <FS:Trish> FSRenderKeepSelfLoaded
    if (!hud_attachments)
    {
        fs_keep_self_loaded(camera);
    }
    // </FS:Trish>

    const bool avatars_only = !hud_attachments && isAvatarOnlyRender(); // <FS:Trish/> Avatars only snapshot

    // <FS:Trish> FSPerfParallelMainCull: the walks below on worker threads, see fsparallelcull.cpp
    // ...and FSPerfParallelShadowCull for a projector's shadow camera
    //if (!fsParallelMainCull(camera, result, hud_attachments, avatars_only))
    if (!fsParallelMainCull(camera, result, hud_attachments, avatars_only) &&
        (hud_attachments || !fsParallelSpotShadowCull(camera, result, avatars_only)))
    {
    // </FS:Trish>
    // <FS:Trish> Resolve the singleton once rather than on every region iteration.
    const LLWorld::region_list_t& fs_regions = LLWorld::getInstance()->getRegionList();
    for (LLWorld::region_list_t::const_iterator iter = fs_regions.begin(); iter != fs_regions.end(); ++iter)
    // </FS:Trish>
    {
        LLViewerRegion* region = *iter;

        for (U32 i = 0; i < LLViewerRegion::NUM_PARTITIONS; i++)
        {
            // <FS:Trish> Avatars only snapshot: avatars, animesh, and the bridges attachments live in
            // (LLSpatialBridge::setVisible drops the bridges that belong to neither)
            if (avatars_only && !isAvatarOnlyPartition(i))
            {
                continue;
            }
            // </FS:Trish>
            // <FS:Trish> FSPerfSpotShadowSplit: the static pass walks only the region object and terrain
            // partitions, the dynamic pass everything else (fsShadowPassSkipsPartition)
            if (fsShadowPassSkipsPartition(i))
            {
                continue;
            }
            // </FS:Trish>
            LLSpatialPartition* part = region->getSpatialPartition(i);
            if (part)
            {
                if (!hud_attachments ? LLViewerRegion::PARTITION_BRIDGE == i || hasRenderType(part->mDrawableType) : hasRenderType(part->mDrawableType))
                {
                    part->cull(camera);
                }
            }
        }

        //scan the VO Cache tree
        LLVOCachePartition* vo_part = region->getVOCachePartition();
        if(vo_part)
        {
            // <FS:Beq> Fix area search again
            //vo_part->cull(camera, sUseOcclusion > 0);
            vo_part->cull(camera, sUseOcclusion > 0 && !gAgent.getFSAreaSearchActive());
        }
    }
    } // <FS:Trish/> FSPerfParallelMainCull

    // <FS:Trish> Avatars only snapshot: no sky
    //if (hasRenderType(LLPipeline::RENDER_TYPE_SKY) &&
    if (!avatars_only &&
        hasRenderType(LLPipeline::RENDER_TYPE_SKY) &&
    // </FS:Trish>
        gSky.mVOSkyp.notNull() &&
        gSky.mVOSkyp->mDrawable.notNull())
    {
        gSky.mVOSkyp->mDrawable->setVisible(camera);
        sCull->pushDrawable(gSky.mVOSkyp->mDrawable);
        gSky.updateCull();
        stop_glerror();
    }

    // <FS:Trish> Avatars only snapshot: no sky
    //if (hasRenderType(LLPipeline::RENDER_TYPE_WL_SKY) &&
    if (!avatars_only &&
        hasRenderType(LLPipeline::RENDER_TYPE_WL_SKY) &&
    // </FS:Trish>
        gPipeline.canUseWindLightShaders() &&
        gSky.mVOWLSkyp.notNull() &&
        gSky.mVOWLSkyp->mDrawable.notNull())
    {
        gSky.mVOWLSkyp->mDrawable->setVisible(camera);
        sCull->pushDrawable(gSky.mVOWLSkyp->mDrawable);
    }
}

// <FS:Trish> FSPerfSpotShadowSplit: the static pass walks only the region object and terrain partitions, the
// dynamic pass everything else. Shared by updateCull and fsParallelSpotShadowCull.
bool LLPipeline::fsShadowPassSkipsPartition(U32 i) const
{
    if (mFSShadowParts == FS_SHADOW_PARTS_ALL || !sShadowRender)
    {
        return false;
    }
    const bool is_static = i == LLViewerRegion::PARTITION_VOLUME || i == LLViewerRegion::PARTITION_TERRAIN;
    if (is_static != (mFSShadowParts == FS_SHADOW_PARTS_STATIC))
    {
        return true;
    }
    // Nor partitions that cast nothing into a shadow map. The dynamic pass's results say whether the
    // light has moving casters (mHasDynamic), and the region's water drawable alone kept that set for
    // every projector or point light face reaching down to the water, so their maps redrew every
    // frame instead of reusing the still capture
    return mFSShadowParts == FS_SHADOW_PARTS_DYNAMIC &&
           (i == LLViewerRegion::PARTITION_WATER || i == LLViewerRegion::PARTITION_VOIDWATER ||
            i == LLViewerRegion::PARTITION_PARTICLE || i == LLViewerRegion::PARTITION_HUD ||
            i == LLViewerRegion::PARTITION_HUD_PARTICLE);
}
// </FS:Trish>

void LLPipeline::markNotCulled(LLSpatialGroup* group, LLCamera& camera)
{
    if (group->isEmpty())
    {
        return;
    }

    group->setVisible();

    if (LLViewerCamera::sCurCameraID == LLViewerCamera::CAMERA_WORLD && !gCubeSnapshot)
    {
        group->updateDistance(camera);
    }

    assertInitialized();

    if (!group->getSpatialPartition()->mRenderByGroup)
    { //render by drawable
        sCull->pushDrawableGroup(group);
    }
    else
    {   //render by group
        sCull->pushVisibleGroup(group);
    }

    if (group->needsUpdate() ||
        group->getVisible(LLViewerCamera::sCurCameraID) < LLDrawable::getCurrentFrame() - 1)
    {
        // include this group in occlusion groups, not because it is an occluder, but because we want to run
        // an occlusion query to find out if it's an occluder
        markOccluder(group);
    }
    mNumVisibleNodes++;
}

void LLPipeline::markOccluder(LLSpatialGroup* group)
{
    if (sUseOcclusion > 1 && group && !group->isOcclusionState(LLSpatialGroup::ACTIVE_OCCLUSION))
    {
        LLSpatialGroup* parent = group->getParent();

        if (!parent || !parent->isOcclusionState(LLSpatialGroup::OCCLUDED))
        { //only mark top most occluders as active occlusion
            sCull->pushOcclusionGroup(group);
            group->setOcclusionState(LLSpatialGroup::ACTIVE_OCCLUSION);

            if (parent &&
                parent->getParent() && // <FS:Trish/> never the root: its cull doesn't check occlusion, so an occluded result hid the whole partition for good
                !parent->isOcclusionState(LLSpatialGroup::ACTIVE_OCCLUSION) &&
                parent->getElementCount() == 0 &&
                parent->needsUpdate())
            {
                // <FS:Trish> Queue the parent, not the group again: only queued groups get ACTIVE_OCCLUSION cleared
                // in doOcclusion, so the parent stayed marked for good and never got a query of its own
                //sCull->pushOcclusionGroup(group);
                sCull->pushOcclusionGroup(parent);
                // </FS:Trish>
                parent->setOcclusionState(LLSpatialGroup::ACTIVE_OCCLUSION);
            }
        }
    }
}

void LLPipeline::doOcclusion(LLCamera& camera)
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_PIPELINE;
    LL_PROFILE_GPU_ZONE("doOcclusion");
    llassert(!gCubeSnapshot);

    if (sReflectionProbesEnabled && sUseOcclusion > 1 && !LLPipeline::sShadowRender && !gCubeSnapshot)
    {
        gGL.setColorMask(false, false);
        LLGLDepthTest depth(GL_TRUE, GL_FALSE);
        LLGLDisable cull(GL_CULL_FACE);
        FSRepresentativeFragmentScope representative_fragment; // <FS:Trish/> query-only draws from here

        gOcclusionCubeProgram.bind();

        if (mCubeVB.isNull())
        { //cube VB will be used for issuing occlusion queries
            mCubeVB = ll_create_cube_vb(LLVertexBuffer::MAP_VERTEX);
        }
        mCubeVB->setBuffer();

        mReflectionMapManager.doOcclusion();
        mHeroProbeManager.doOcclusion();
        gOcclusionCubeProgram.unbind();

        gGL.setColorMask(true, true);
    }

    if (LLPipeline::sUseOcclusion > 1 &&
        (sCull->hasOcclusionGroups() || LLVOCachePartition::sNeedsOcclusionCheck))
    {
        LLVertexBuffer::unbind();

        gGL.setColorMask(false, false);

        LLGLDisable blend(GL_BLEND);
        gGL.getTexUnit(0)->unbind(LLTexUnit::TT_TEXTURE);
        LLGLDepthTest depth(GL_TRUE, GL_FALSE);

        LLGLDisable cull(GL_CULL_FACE);
        FSRepresentativeFragmentScope representative_fragment; // <FS:Trish/> query-only draws from here

        gOcclusionCubeProgram.bind();

        if (mCubeVB.isNull())
        { //cube VB will be used for issuing occlusion queries
            mCubeVB = ll_create_cube_vb(LLVertexBuffer::MAP_VERTEX);
        }
        mCubeVB->setBuffer();

        for (LLCullResult::sg_iterator iter = sCull->beginOcclusionGroups(); iter != sCull->endOcclusionGroups(); ++iter)
        {
            LLSpatialGroup* group = *iter;
            if (!group->isDead())
            {
                // <FS:Trish> FSRenderKeepSelfLoaded: no query for the groups holding your own avatar
                //group->doOcclusion(&camera);
                if (sFSKeepSelfGroups.empty() || LLViewerCamera::sCurCameraID != LLViewerCamera::CAMERA_WORLD ||
                    !std::binary_search(sFSKeepSelfGroups.begin(), sFSKeepSelfGroups.end(), (const LLSpatialGroup*)group))
                {
                    group->doOcclusion(&camera);
                }
                // </FS:Trish>
                group->clearOcclusionState(LLSpatialGroup::ACTIVE_OCCLUSION);
            }
        }

        //apply occlusion culling to object cache tree
        for (LLWorld::region_list_t::const_iterator iter = LLWorld::getInstance()->getRegionList().begin();
            iter != LLWorld::getInstance()->getRegionList().end(); ++iter)
        {
            LLVOCachePartition* vo_part = (*iter)->getVOCachePartition();
            if(vo_part)
            {
                vo_part->processOccluders(&camera);
            }
        }

        gGL.setColorMask(true, true);
    }
}
