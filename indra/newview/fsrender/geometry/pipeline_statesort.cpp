/**
 * @file pipeline_statesort.cpp
 * @brief Rendering pipeline: state sort and post sort. Split from pipeline.cpp (2026-12-03, render-architecture), code moved unchanged.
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
#include "fsrender/geometry/pipeline_postsort.h"
#include "fsrender/geometry/fssceneimpostors.h" // FSRenderSceneImpostors

// ---- pipeline.cpp lines 4253-4569 (from LLPipeline::stateSort) ----

void LLPipeline::stateSort(LLCamera& camera, LLCullResult &result)
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_PIPELINE;
    LL_PROFILE_GPU_ZONE("stateSort");

    if (hasAnyRenderType(LLPipeline::RENDER_TYPE_AVATAR,
                      LLPipeline::RENDER_TYPE_CONTROL_AV,
                      LLPipeline::RENDER_TYPE_TERRAIN,
                      LLPipeline::RENDER_TYPE_TREE,
                      LLPipeline::RENDER_TYPE_SKY,
                      LLPipeline::RENDER_TYPE_VOIDWATER,
                      LLPipeline::RENDER_TYPE_WATER,
                      LLPipeline::END_RENDER_TYPES))
    {
        //clear faces from face pools
        gPipeline.resetDrawOrders();
    }

    //LLVertexBuffer::unbind();

    grabReferences(result);
    {
        LL_PROFILE_ZONE_NAMED_CATEGORY_PIPELINE("checkOcclusionAndRebuildMesh");
    for (LLCullResult::sg_iterator iter = sCull->beginDrawableGroups(); iter != sCull->endDrawableGroups(); ++iter)
    {
        LLSpatialGroup* group = *iter;
        if (group->isDead())
        {
            continue;
        }
        group->checkOcclusion();
        if (sUseOcclusion > 1 && group->isOcclusionState(LLSpatialGroup::OCCLUDED))
        {
            markOccluder(group);
        }
        else
        {
            group->setVisible();
            for (LLSpatialGroup::element_iter i = group->getDataBegin(); i != group->getDataEnd(); ++i)
            {
                LLDrawable* drawablep = (LLDrawable*)(*i)->getDrawable();
                markVisible(drawablep, camera);
            }

            { //rebuild mesh as soon as we know it's visible
                group->rebuildMesh();
            }
        }
    }
    }

    if (LLViewerCamera::sCurCameraID == LLViewerCamera::CAMERA_WORLD && !gCubeSnapshot)
    {
        LL_PROFILE_ZONE_NAMED_CATEGORY_PIPELINE("WorldCamera");
        LLSpatialGroup* last_group = NULL;
        bool fov_changed = LLViewerCamera::getInstance()->isDefaultFOVChanged();
        for (LLCullResult::bridge_iterator i = sCull->beginVisibleBridge(); i != sCull->endVisibleBridge(); ++i)
        {
            LLCullResult::bridge_iterator cur_iter = i;
            LLSpatialBridge* bridge = *cur_iter;
            LLSpatialGroup* group = bridge->getSpatialGroup();

            if (last_group == NULL)
            {
                last_group = group;
            }

            if (!bridge->isDead() && group && !group->isOcclusionState(LLSpatialGroup::OCCLUDED))
            {
                stateSort(bridge, camera, fov_changed);
            }

            if (LLViewerCamera::sCurCameraID == LLViewerCamera::CAMERA_WORLD &&
                last_group != group && last_group->changeLOD())
            {
                last_group->mLastUpdateDistance = last_group->mDistance;
            }

            last_group = group;
        }

        if (LLViewerCamera::sCurCameraID == LLViewerCamera::CAMERA_WORLD &&
            last_group && last_group->changeLOD())
        {
            last_group->mLastUpdateDistance = last_group->mDistance;
        }
    }
    {
        LL_PROFILE_ZONE_NAMED_CATEGORY_PIPELINE("StateSort: visible groups");
    for (LLCullResult::sg_iterator iter = sCull->beginVisibleGroups(); iter != sCull->endVisibleGroups(); ++iter)
    {
        LLSpatialGroup* group = *iter;
        if (group->isDead())
        {
            continue;
        }
        group->checkOcclusion();
        if (sUseOcclusion > 1 && group->isOcclusionState(LLSpatialGroup::OCCLUDED))
        {
            markOccluder(group);
        }
        else
        {
            group->setVisible();
            stateSort(group, camera);

            { //rebuild mesh as soon as we know it's visible
                group->rebuildMesh();
            }
        }
    }}

    {
        LL_PROFILE_ZONE_NAMED_CATEGORY_DRAWABLE("stateSort"); // LL_RECORD_BLOCK_TIME(FTM_STATESORT_DRAWABLE);
        for (LLCullResult::drawable_iterator iter = sCull->beginVisibleList();
             iter != sCull->endVisibleList(); ++iter)
        {
            LLDrawable *drawablep = *iter;
            if (!drawablep->isDead())
            {
                stateSort(drawablep, camera);
            }
        }
    }

    postSort(camera);
}

void LLPipeline::stateSort(LLSpatialGroup* group, LLCamera& camera)
{
    // <FS:Trish> FSTextureNewlyVisibleFirst: a group the main camera didn't see last frame (the shared
    // visibility stamps can't tell: shadow, probe and reflection passes set them too). Its drawables'
    // textures are updated first next frame. Here rather than in the drawables' state sort, which only
    // runs when the group's distance changed, not when the camera turns.
    if (LLViewerCamera::sCurCameraID == LLViewerCamera::CAMERA_WORLD && !gCubeSnapshot)
    {
        const U32 frame = (U32)LLFrameTimer::getFrameCount();
        if (group->mFSMainVisibleFrame + 1 < frame)
        {
            for (LLSpatialGroup::element_iter i = group->getDataBegin(); i != group->getDataEnd(); ++i)
            {
                LLDrawable* drawablep = (LLDrawable*)(*i)->getDrawable();
                if (drawablep && !drawablep->isDead())
                {
                    gTextureList.fsNoteNewlyVisible(drawablep);
                }
            }
        }
        group->mFSMainVisibleFrame = frame;
    }
    // </FS:Trish>

    if (group->changeLOD())
    {
        for (LLSpatialGroup::element_iter i = group->getDataBegin(); i != group->getDataEnd(); ++i)
        {
            LLDrawable* drawablep = (LLDrawable*)(*i)->getDrawable();
            stateSort(drawablep, camera);
        }

        if (LLViewerCamera::sCurCameraID == LLViewerCamera::CAMERA_WORLD && !gCubeSnapshot)
        { //avoid redundant stateSort calls
            group->mLastUpdateDistance = group->mDistance;
        }
    }
}

void LLPipeline::stateSort(LLSpatialBridge* bridge, LLCamera& camera, bool fov_changed)
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_PIPELINE;
    if (bridge->getSpatialGroup()->changeLOD() || fov_changed)
    {
        bool force_update = false;
        bridge->updateDistance(camera, force_update);
    }
}

void LLPipeline::stateSort(LLDrawable* drawablep, LLCamera& camera)
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_PIPELINE;
    if (!drawablep
        || drawablep->isDead()
        || !hasRenderType(drawablep->getRenderType()))
    {
        return;
    }

    // SL-11353
    // ignore our own geo when rendering spotlight shadowmaps...
    //
    if (RenderSpotLight && drawablep == RenderSpotLight)
    {
        return;
    }

    // <FS:Trish> getInstance() takes the singleton mutex, this runs per drawable in every pass
    //if (LLSelectMgr::getInstance()->mHideSelectedObjects)
    static LLSelectMgr* select_mgr = LLSelectMgr::getInstance();
    if (select_mgr->mHideSelectedObjects)
    // </FS:Trish>
    {
//      if (drawablep->getVObj().notNull() &&
//          drawablep->getVObj()->isSelected())
// [RLVa:KB] - Checked: 2010-09-28 (RLVa-1.2.1f) | Modified: RLVa-1.2.1f
        const LLViewerObject* pObj = drawablep->getVObj();
        if ( (pObj) && (pObj->isSelected()) &&
             ( (!RlvActions::isRlvEnabled()) ||
               ( ((!pObj->isHUDAttachment()) || (!gRlvAttachmentLocks.isLockedAttachment(pObj->getRootEdit()))) &&
                 (RlvActions::canEdit(pObj)) ) ) )
// [/RVLa:KB]
        {
            return;
        }
    }

    if (drawablep->isAvatar())
    { //don't draw avatars beyond render distance or if we don't have a spatial group.
        if ((drawablep->getSpatialGroup() == NULL) ||
            (drawablep->getSpatialGroup()->mDistance > LLVOAvatar::sRenderDistance))
        {
            return;
        }

        LLVOAvatar* avatarp = (LLVOAvatar*) drawablep->getVObj().get();
        if (!avatarp->isVisible())
        {
            return;
        }

        // <FS:Trish> Avatars only snapshot: an animesh the include options leave out doesn't draw
        // its impostor either (its rigged meshes are dropped with its bridge)
        if (isAvatarOnlyRender() && !isAvatarOnlyObject(avatarp))
        {
            return;
        }
        // </FS:Trish>
    }

    assertInitialized();

    if (hasRenderType(drawablep->mRenderType))
    {
        if (!drawablep->isState(LLDrawable::INVISIBLE|LLDrawable::FORCE_INVISIBLE))
        {
            drawablep->setVisible(camera, NULL, false);
        }
    }

    if (LLViewerCamera::sCurCameraID == LLViewerCamera::CAMERA_WORLD && !gCubeSnapshot)
    {
        //if (drawablep->isVisible()) isVisible() check here is redundant, if it wasn't visible, it wouldn't be here
        {
            if (!drawablep->isActive())
            {
                bool force_update = false;
                drawablep->updateDistance(camera, force_update);
            }
            else if (drawablep->isAvatar())
            {
                bool force_update = false;
                drawablep->updateDistance(camera, force_update); // calls vobj->updateLOD() which calls LLVOAvatar::updateVisibility()
            }
        }
    }

    if (!drawablep->getVOVolume())
    {
        for (LLDrawable::face_list_t::iterator iter = drawablep->mFaces.begin();
                iter != drawablep->mFaces.end(); iter++)
        {
            LLFace* facep = *iter;

            if (facep->hasGeometry())
            {
                if (facep->getPool())
                {
                    facep->getPool()->enqueue(facep);
                }
                else
                {
                    break;
                }
            }
        }
    }

    mNumVisibleFaces += drawablep->getNumFaces();
}


void forAllDrawables(LLCullResult::sg_iterator begin,
                     LLCullResult::sg_iterator end,
                     void (*func)(LLDrawable*))
{
    for (LLCullResult::sg_iterator i = begin; i != end; ++i)
    {
        LLSpatialGroup* group = *i;
        if (group->isDead())
        {
            continue;
        }
        for (LLSpatialGroup::element_iter j = group->getDataBegin(); j != group->getDataEnd(); ++j)
        {
            if((*j)->hasDrawable())
            {
                func((LLDrawable*)(*j)->getDrawable());
            }
        }
    }
}

void LLPipeline::forAllVisibleDrawables(void (*func)(LLDrawable*))
{
    forAllDrawables(sCull->beginDrawableGroups(), sCull->endDrawableGroups(), func);
    forAllDrawables(sCull->beginVisibleGroups(), sCull->endVisibleGroups(), func);
}
// ---- pipeline.cpp lines 4749-5336 (from LLPipeline::postSort) ----

void LLPipeline::postSort(LLCamera &camera)
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_PIPELINE;

    assertInitialized();
    sVolumeSAFrame = 0.f; //ZK LBG
    fsGDDNewCull(); // <FS:Trish/> FSPerfGPUDrivenSharedMatrices: the rebuilds below may free matrices the shared tables name

    LL_PUSH_CALLSTACKS();

    if (!gCubeSnapshot)
    {
        // rebuild drawable geometry
        for (LLCullResult::sg_iterator i = sCull->beginDrawableGroups(); i != sCull->endDrawableGroups(); ++i)
        {
            LLSpatialGroup *group = *i;
            if (group->isDead())
            {
                continue;
            }
            if (!sUseOcclusion || !group->isOcclusionState(LLSpatialGroup::OCCLUDED))
            {
                group->rebuildGeom();
            }
        }
        LL_PUSH_CALLSTACKS();
        // rebuild groups
        sCull->assertDrawMapsEmpty();

        rebuildPriorityGroups();
    }

    LL_PUSH_CALLSTACKS();

    // build render map
    {
        LL_PROFILE_ZONE_NAMED_CATEGORY_PIPELINE("build render map");
    // <FS:Trish> FSPerfParallelPostSort: collect the draw infos on worker threads; false = do it here
    if (!postSortBuildRenderMapParallel(camera))
    // </FS:Trish>
    for (LLCullResult::sg_iterator i = sCull->beginVisibleGroups(); i != sCull->endVisibleGroups(); ++i)
    {
        LLSpatialGroup *group = *i;

        if (group->isDead())
        {
            continue;
        }

        if ((sUseOcclusion && group->isOcclusionState(LLSpatialGroup::OCCLUDED)) ||
            (RenderAutoHideSurfaceAreaLimit > 0.f &&
             group->mSurfaceArea > RenderAutoHideSurfaceAreaLimit * llmax(group->mObjectBoxSize, 10.f)))
        {
            continue;
        }

        // <FS:Trish> FSRenderSceneImpostors: a far group drawn by its card this frame (main view only) pushes only
        // the faces the card does not cover; the group whose card is being made pushes only those it covers
        const FSSceneImpostors::Passes si_passes = FSSceneImpostors::passes(group, camera);
        // </FS:Trish>

        if (group->hasState(LLSpatialGroup::NEW_DRAWINFO) && group->hasState(LLSpatialGroup::GEOM_DIRTY) && !gCubeSnapshot)
        {  // no way this group is going to be drawable without a rebuild
            group->rebuildGeom();
        }

        for (LLSpatialGroup::draw_map_t::iterator j = group->mDrawMap.begin(); j != group->mDrawMap.end(); ++j)
        {
            LLSpatialGroup::drawmap_elem_t &src_vec = j->second;
            //if (!hasRenderType(j->first))
            if (!hasRenderType(j->first) || !FSSceneImpostors::pushes(si_passes, j->first)) // <FS:Trish/>
            {
                continue;
            }

            for (LLSpatialGroup::drawmap_elem_t::iterator k = src_vec.begin(); k != src_vec.end(); ++k)
            {
                LLDrawInfo *info = *k;

                sCull->pushDrawInfo(j->first, info);
                if (!sShadowRender && !sReflectionRender && !gCubeSnapshot)
                {
                    addTrianglesDrawn(info->mCount);
                }
            }
        }

        if (hasRenderType(LLPipeline::RENDER_TYPE_PASS_ALPHA))
        {
            LL_PROFILE_ZONE_NAMED_CATEGORY_PIPELINE("Collect Alpha groups");
            LLSpatialGroup::draw_map_t::iterator alpha = group->mDrawMap.find(LLRenderPass::PASS_ALPHA);

            if (alpha != group->mDrawMap.end())
            {  // store alpha groups for sorting
                LLSpatialBridge *bridge = group->getSpatialPartition()->asBridge();
                if (LLViewerCamera::sCurCameraID == LLViewerCamera::CAMERA_WORLD && !gCubeSnapshot)
                {
                    if (bridge)
                    {
                        LLCamera trans_camera = bridge->transformCamera(camera);
                        group->updateDistance(trans_camera);
                    }
                    else
                    {
                        group->updateDistance(camera);
                    }
                }

                if (hasRenderType(LLDrawPool::POOL_ALPHA))
                {
                    sCull->pushAlphaGroup(group);
                }
            }

            LLSpatialGroup::draw_map_t::iterator rigged_alpha = group->mDrawMap.find(LLRenderPass::PASS_ALPHA_RIGGED);

            if (rigged_alpha != group->mDrawMap.end())
            {  // store rigged alpha groups for LLDrawPoolAlpha prepass (skip distance update, rigged attachments use depth buffer)
                if (hasRenderType(LLDrawPool::POOL_ALPHA))
                {
                    sCull->pushRiggedAlphaGroup(group);
                }
            }
        }
    }
    }

    FSLODFade::pushFadingOut(sCull); // <FS:Trish/> FSRenderFadeLOD: old shapes still fading out (main view only)

    /*bool use_transform_feedback = gTransformPositionProgram.mProgramObject && !mMeshDirtyGroup.empty();

    if (use_transform_feedback)
    { //place a query around potential transform feedback code for synchronization
        mTransformFeedbackPrimitives = 0;

        if (!mMeshDirtyQueryObject)
        {
            glGenQueries(1, &mMeshDirtyQueryObject);
        }

        glBeginQuery(GL_TRANSFORM_FEEDBACK_PRIMITIVES_WRITTEN, mMeshDirtyQueryObject);
    }*/

    {
        LL_PROFILE_ZONE_NAMED_CATEGORY_PIPELINE("rebuild delayed upd groups");
    // pack vertex buffers for groups that chose to delay their updates
    {
        LL_PROFILE_GPU_ZONE("rebuildMesh");
        LLTimer fs_rebuild_timer; // <FS:Trish/> FSPerfGroupRebuildBudgetMs
        for (LLSpatialGroup::sg_vector_t::iterator iter = mMeshDirtyGroup.begin(); iter != mMeshDirtyGroup.end(); ++iter)
        {
            (*iter)->rebuildMesh();
        }
        sFSGroupRebuildMs += fs_rebuild_timer.getElapsedTimeF32().value() * 1000.f; // <FS:Trish/>
    }
    }

    /*if (use_transform_feedback)
    {
        glEndQuery(GL_TRANSFORM_FEEDBACK_PRIMITIVES_WRITTEN);
    }*/

    mMeshDirtyGroup.clear();

    {
        LL_PROFILE_ZONE_NAMED_CATEGORY_PIPELINE("sort alpha groups");
    if (!sShadowRender)
    {
        // order alpha groups by distance
        std::sort(sCull->beginAlphaGroups(), sCull->endAlphaGroups(), LLSpatialGroup::CompareDepthGreater());

        // order rigged alpha groups by avatar attachment order
        std::sort(sCull->beginRiggedAlphaGroups(), sCull->endRiggedAlphaGroups(), LLSpatialGroup::CompareRenderOrder());
    }
    }

    LL_PUSH_CALLSTACKS();
    {
        LL_PROFILE_ZONE_NAMED_CATEGORY_PIPELINE("beacon rendering flags");
    // only render if the flag is set. The flag is only set if we are in edit mode or the toggle is set in the menus
    // <FS:Ansariel> Make beacons also show when beacons floater is closed.
    if (/*LLFloaterReg::instanceVisible("beacons") &&*/ !sShadowRender && !gCubeSnapshot)
    {
        if (sRenderScriptedTouchBeacons)
        {
            // Only show the beacon on the root object.
            forAllVisibleDrawables(renderScriptedTouchBeacons);
        }
        else if (sRenderScriptedBeacons)
        {
            // Only show the beacon on the root object.
            forAllVisibleDrawables(renderScriptedBeacons);
        }

        if (sRenderPhysicalBeacons)
        {
            // Only show the beacon on the root object.
            forAllVisibleDrawables(renderPhysicalBeacons);
        }

        if (sRenderMOAPBeacons)
        {
            forAllVisibleDrawables(renderMOAPBeacons);
        }

        if (sRenderParticleBeacons)
        {
            forAllVisibleDrawables(renderParticleBeacons);
        }

        // If god mode, also show audio cues
        if (sRenderSoundBeacons && gAudiop)
        {
            // Walk all sound sources and render out beacons for them. Note, this isn't done in the ForAllVisibleDrawables function, because
            // some are not visible.
            LLAudioEngine::source_map::iterator iter;
            for (iter = gAudiop->mAllSources.begin(); iter != gAudiop->mAllSources.end(); ++iter)
            {
                LLAudioSource *sourcep = iter->second;

                LLVector3d pos_global = sourcep->getPositionGlobal();
                LLVector3  pos        = gAgent.getPosAgentFromGlobal(pos_global);
                if (gPipeline.sRenderBeacons)
                {
                    // pos += LLVector3(0.f, 0.f, 0.2f);
                    gObjectList.addDebugBeacon(pos, "", LLColor4(1.f, 1.f, 0.f, 0.5f), LLColor4(1.f, 1.f, 1.f, 0.5f), DebugBeaconLineWidth);
                }
            }
            // now deal with highlights for all those seeable sound sources
            forAllVisibleDrawables(renderSoundHighlights);
        }

        // <FS:PP> FIRE-33085 Region corner markers
        if (sRenderRegionCornerBeacons)
        {
            LLViewerRegion* region = gAgent.getRegion();
            if (region)
            {
                LLVector3 origin = region->getOriginAgent();
                F32 width = region->getWidth();

                LLVector3 corner1 = origin; // Southwest
                LLVector3 corner2 = origin + LLVector3(width, 0, 0); // Southeast
                LLVector3 corner3 = origin + LLVector3(0, width, 0); // Northwest
                LLVector3 corner4 = origin + LLVector3(width, width, 0); // Northeast

                corner1.mV[VZ] = region->getLandHeightRegion(LLVector3(0, 0, 0));
                corner2.mV[VZ] = region->getLandHeightRegion(LLVector3(width, 0, 0));
                corner3.mV[VZ] = region->getLandHeightRegion(LLVector3(0, width, 0));
                corner4.mV[VZ] = region->getLandHeightRegion(LLVector3(width, width, 0));

                LLColor4 corner_color(1.0f, 1.0f, 0.0f, 0.8f);
                LLColor4 text_color(1.0f, 1.0f, 1.0f, 1.0f);

                gObjectList.addDebugBeacon(corner1, "SW", corner_color, text_color, DebugBeaconLineWidth);
                gObjectList.addDebugBeacon(corner2, "SE", corner_color, text_color, DebugBeaconLineWidth);
                gObjectList.addDebugBeacon(corner3, "NW", corner_color, text_color, DebugBeaconLineWidth);
                gObjectList.addDebugBeacon(corner4, "NE", corner_color, text_color, DebugBeaconLineWidth);
            }
        }
        // </FS:PP>

    }
    }
    LL_PUSH_CALLSTACKS();
    // If managing your telehub, draw beacons at telehub and currently selected spawnpoint.
    if (LLFloaterTelehub::renderBeacons() && !sShadowRender && !gCubeSnapshot)
    {
        LLFloaterTelehub::addBeacons();
    }

    if (!sShadowRender && !gCubeSnapshot)
    {
        LL_PROFILE_ZONE_NAMED_CATEGORY_PIPELINE("Render face highlights");
        mSelectedFaces.clear();

        bool tex_index_changed = false;
        if (!gNonInteractive)
        {
            LLRender::eTexIndex tex_index = sRenderHighlightTextureChannel;
            // <FS:Zi> switchable edit texture/materials panel
            //setRenderHighlightTextureChannel(gFloaterTools->getPanelFace()->getTextureChannelToEdit());
            setRenderHighlightTextureChannel(gFloaterTools->getTextureChannelToEdit());
            // </FS:Zi>
            tex_index_changed = sRenderHighlightTextureChannel != tex_index;
        }

        // Draw face highlights for selected faces.
        if (LLSelectMgr::getInstance()->getTEMode())
        {
            struct f : public LLSelectedTEFunctor
            {
                virtual bool apply(LLViewerObject *object, S32 te)
                {
                    if (object->mDrawable)
                    {
                        LLFace *facep = object->mDrawable->getFace(te);
                        if (facep)
                        {
                            gPipeline.mSelectedFaces.push_back(facep);
                        }
                    }
                    return true;
                }
            } func;
            LLSelectMgr::getInstance()->getSelection()->applyToTEs(&func);

            if (tex_index_changed)
            {
                // Rebuild geometry for all selected faces with PBR textures
                for (const LLFace* face : gPipeline.mSelectedFaces)
                {
                    if (const LLViewerObject* vobj = face->getViewerObject())
                    {
                        if (const LLTextureEntry* tep = vobj->getTE(face->getTEOffset()))
                        {
                            if (tep->getGLTFRenderMaterial())
                            {
                                gPipeline.markRebuild(face->getDrawable(), LLDrawable::REBUILD_VOLUME);
                            }
                        }
                    }
                }
            }
        }
    }

    LLVertexBuffer::flushBuffers();
    // LLSpatialGroup::sNoDelete = false;
    LL_PUSH_CALLSTACKS();
}

// <FS:Trish> FSPerfParallelPostSort
//
// The "build render map" loop of postSort, split in two:
//  1. a serial pass, in visible group order, with everything that has side effects or reads state
//     that can change: the dead / occluded / auto hide filter, the rebuildGeom of groups that cannot
//     be drawn without one, the alpha distance update (calcDistance can markRebuild the group) and
//     the alpha / rigged alpha group lists. It also records the groups that passed the filter.
//  2. the draw info collection, on the FSParallelCull workers: the passed groups are split into
//     contiguous chunks, each job walks its groups' draw maps (read only) into its own buffer of
//     (pass, draw info) and sums the index counts. The main thread then appends the buffers to the
//     render maps in chunk order.
// The render map of each pass is the concatenation, in visible group order, of that group's draw
// infos for the pass, exactly as the serial loop pushes them. Moving the draw map walk after the
// whole serial pass is safe because rebuildGeom and markRebuild only change the group they are
// called for. Index counts are summed in U32 like sIndicesDrawnCount, so the total is the same.
// FSPerfParallelPostSortVerify also walks each group serially at the original place in the loop and
// compares the sequence and the index count.
// (fs_postsort_infos_t and FSPostSortChunk: pipeline_postsort.h, shared with pipeline_sharedshadowsort.cpp)
std::vector<LLSpatialGroup*> sFSPostSortGroups;
std::vector<FSPostSortChunk> sFSPostSortChunks;
namespace
{
    fs_postsort_infos_t          sFSPostSortReference;
    // FSRenderSceneImpostors: which of each sFSPostSortGroups entry's passes the workers push
    std::vector<FSSceneImpostors::Passes> sFSPostSortPasses;
}

bool LLPipeline::postSortBuildRenderMapParallel(LLCamera& camera)
{
    static LLCachedControl<bool> parallel_post_sort(gSavedSettings, "FSPerfParallelPostSort", false);
    if (!parallel_post_sort)
    {
        return false;
    }
    static LLCachedControl<U32> min_groups(gSavedSettings, "FSPerfParallelPostSortMinGroups", 128);
    if (sCull->getVisibleGroupsSize() < llmax((U32)min_groups, 2U))
    {
        return false;
    }
    static LLCachedControl<bool> verify(gSavedSettings, "FSPerfParallelPostSortVerify", false);
    const bool do_verify = verify;

    LL_PROFILE_ZONE_SCOPED_CATEGORY_PIPELINE;

    const bool count_indices = !sShadowRender && !sReflectionRender && !gCubeSnapshot;

    // 1. serial pass
    sFSPostSortGroups.clear();
    sFSPostSortPasses.clear();
    sFSPostSortReference.clear();
    U32 reference_indices = 0;
    {
        LL_PROFILE_ZONE_NAMED_CATEGORY_PIPELINE("fs postsort serial pass");
        for (LLCullResult::sg_iterator i = sCull->beginVisibleGroups(); i != sCull->endVisibleGroups(); ++i)
        {
            LLSpatialGroup* group = *i;

            if (group->isDead())
            {
                continue;
            }

            if ((sUseOcclusion && group->isOcclusionState(LLSpatialGroup::OCCLUDED)) ||
                (RenderAutoHideSurfaceAreaLimit > 0.f &&
                 group->mSurfaceArea > RenderAutoHideSurfaceAreaLimit * llmax(group->mObjectBoxSize, 10.f)))
            {
                continue;
            }

            // FSRenderSceneImpostors: a far group drawn by its card this frame (main view only) pushes only the
            // faces the card does not cover; the group whose card is being made pushes only those it covers
            const FSSceneImpostors::Passes si_passes = FSSceneImpostors::passes(group, camera);

            if (group->hasState(LLSpatialGroup::NEW_DRAWINFO) && group->hasState(LLSpatialGroup::GEOM_DIRTY) && !gCubeSnapshot)
            {  // no way this group is going to be drawable without a rebuild
                group->rebuildGeom();
            }

            if (do_verify)
            {   // the serial walk, at its original place
                for (LLSpatialGroup::draw_map_t::iterator j = group->mDrawMap.begin(); j != group->mDrawMap.end(); ++j)
                {
                    if (!hasRenderType(j->first) || !FSSceneImpostors::pushes(si_passes, j->first))
                    {
                        continue;
                    }
                    for (LLSpatialGroup::drawmap_elem_t::iterator k = j->second.begin(); k != j->second.end(); ++k)
                    {
                        LLDrawInfo* info = *k;
                        sFSPostSortReference.emplace_back(j->first, info);
                        if (count_indices)
                        {
                            reference_indices += (U32)(S32)info->mCount;
                        }
                    }
                }
            }

            sFSPostSortGroups.push_back(group);
            sFSPostSortPasses.push_back(si_passes);

            // The alpha group lists are only read by the alpha pool (depth sorted alpha), which shadow passes
            // don't draw: skip the two draw map searches per group in every shadow cascade
            if (!sShadowRender && hasRenderType(LLPipeline::RENDER_TYPE_PASS_ALPHA))
            {
                LLSpatialGroup::draw_map_t::iterator alpha = group->mDrawMap.find(LLRenderPass::PASS_ALPHA);

                if (alpha != group->mDrawMap.end())
                {  // store alpha groups for sorting
                    LLSpatialBridge *bridge = group->getSpatialPartition()->asBridge();
                    if (LLViewerCamera::sCurCameraID == LLViewerCamera::CAMERA_WORLD && !gCubeSnapshot)
                    {
                        if (bridge)
                        {
                            LLCamera trans_camera = bridge->transformCamera(camera);
                            group->updateDistance(trans_camera);
                        }
                        else
                        {
                            group->updateDistance(camera);
                        }
                    }

                    if (hasRenderType(LLDrawPool::POOL_ALPHA))
                    {
                        sCull->pushAlphaGroup(group);
                    }
                }

                LLSpatialGroup::draw_map_t::iterator rigged_alpha = group->mDrawMap.find(LLRenderPass::PASS_ALPHA_RIGGED);

                if (rigged_alpha != group->mDrawMap.end())
                {  // store rigged alpha groups for LLDrawPoolAlpha prepass (skip distance update, rigged attachments use depth buffer)
                    if (hasRenderType(LLDrawPool::POOL_ALPHA))
                    {
                        sCull->pushRiggedAlphaGroup(group);
                    }
                }
            }
        }
    }

    // 2. draw info collection on the workers. Nothing changes the groups, draw maps, draw infos or
    // render type mask while the main thread is inside run().
    const U32 group_count = (U32)sFSPostSortGroups.size();
    if (group_count == 0)
    {
        return true;
    }
    const U32 workers = FSParallelCull::workerCount() ? FSParallelCull::workerCount() : 4U; // 0 before the first run
    // a few chunks per thread so that groups with many draw infos even out
    const U32 chunk_count = llclamp(group_count / 32U, 1U, (workers + 1U) * 4U);
    if (sFSPostSortChunks.size() < chunk_count)
    {
        sFSPostSortChunks.resize(chunk_count);
    }

    LLSpatialGroup* const* groups = sFSPostSortGroups.data();
    const FSSceneImpostors::Passes* group_passes = sFSPostSortPasses.data();
    FSPostSortChunk* chunks = sFSPostSortChunks.data();
    {
        LL_PROFILE_ZONE_NAMED_CATEGORY_PIPELINE("fs postsort collect");
        FSParallelCull::run(chunk_count, [this, groups, group_passes, chunks, group_count, chunk_count, count_indices](U32 c)
        {
            LL_PROFILE_ZONE_NAMED_CATEGORY_PIPELINE("fs postsort collect job");
            FSPostSortChunk& chunk = chunks[c];
            chunk.mInfos.clear();
            U32 indices = 0;
            const U32 begin = (U32)((U64)group_count * c / chunk_count);
            const U32 end = (U32)((U64)group_count * (c + 1) / chunk_count);
            for (U32 g = begin; g < end; ++g)
            {
                // references only: no LLPointer copies, their reference counts are not atomic
                const LLSpatialGroup::draw_map_t& draw_map = groups[g]->mDrawMap;
                const FSSceneImpostors::Passes si_passes = group_passes[g];
                for (LLSpatialGroup::draw_map_t::const_iterator j = draw_map.begin(); j != draw_map.end(); ++j)
                {
                    if (!hasRenderType(j->first) || !FSSceneImpostors::pushes(si_passes, j->first))
                    {
                        continue;
                    }
                    for (LLSpatialGroup::drawmap_elem_t::const_iterator k = j->second.begin(); k != j->second.end(); ++k)
                    {
                        LLDrawInfo* info = k->get();
                        chunk.mInfos.emplace_back(j->first, info);
                        if (count_indices)
                        {
                            indices += (U32)(S32)info->mCount;
                        }
                    }
                }
            }
            chunk.mIndices = indices;
        });
    }

    // 3. append in chunk order
    {
        LL_PROFILE_ZONE_NAMED_CATEGORY_PIPELINE("fs postsort merge");
        for (U32 c = 0; c < chunk_count; ++c)
        {
            const FSPostSortChunk& chunk = chunks[c];
            for (const std::pair<U32, LLDrawInfo*>& entry : chunk.mInfos)
            {
                sCull->pushDrawInfo(entry.first, entry.second);
            }
            if (count_indices)
            {
                addTrianglesDrawn((S32)chunk.mIndices);
            }
        }
    }

    if (do_verify)
    {
        LL_PROFILE_ZONE_NAMED_CATEGORY_PIPELINE("fs postsort verify");
        static U32 sChecks = 0;
        static U32 sMismatches = 0;
        ++sChecks;

        size_t total = 0;
        size_t first_diff = std::string::npos;
        U32 indices = 0;
        for (U32 c = 0; c < chunk_count; ++c)
        {
            const fs_postsort_infos_t& infos = chunks[c].mInfos;
            for (size_t n = 0; n < infos.size(); ++n, ++total)
            {
                if (first_diff == std::string::npos &&
                    (total >= sFSPostSortReference.size() || infos[n] != sFSPostSortReference[total]))
                {
                    first_diff = total;
                }
            }
            indices += chunks[c].mIndices;
        }
        if (first_diff == std::string::npos && total != sFSPostSortReference.size())
        {
            first_diff = total;
        }

        if (first_diff != std::string::npos || indices != reference_indices)
        {
            ++sMismatches;
            if (sMismatches <= 10 || (sMismatches % 1000) == 0)
            {
                LL_WARNS("FSParallelPostSort") << "Parallel postSort differs from serial (mismatch " << sMismatches
                    << " of " << sChecks << " checks): draw infos " << total << " vs " << sFSPostSortReference.size()
                    << ", first difference at " << (S64)(first_diff == std::string::npos ? -1 : (S64)first_diff)
                    << ", indices " << indices << " vs " << reference_indices
                    << ", groups " << group_count << ", chunks " << chunk_count
                    << ", shadow " << sShadowRender << ", cube " << gCubeSnapshot << LL_ENDL;
            }
        }
        else if ((sChecks % 1000) == 1)
        {
            LL_INFOS("FSParallelPostSort") << "Parallel postSort matches serial (" << sChecks << " checks, "
                << sMismatches << " mismatches; this one " << total << " draw infos, " << group_count
                << " groups, " << chunk_count << " chunks)" << LL_ENDL;
        }
    }

    return true;
}
