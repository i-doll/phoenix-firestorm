/**
 * @file pipeline_sharedshadowsort.cpp
 * @brief Rendering pipeline: the shadow cascades' shared state sort. Split from pipeline.cpp (2026-12-03, render-architecture), code moved unchanged.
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
#include "fsrender/shadows/pipeline_shadows_internal.h"

// ---- pipeline.cpp lines 5337-5694 (from LLPipeline::fsShadowSharedSortBegin) ----
// </FS:Trish>

// <FS:Trish> FSPerfShadowSharedStateSort
//
// In RenderShadowCullMode 1 the sun cascades share one octree cull (the union). Each cascade then took
// the union groups in its own frustum (bucketShadowCull) and ran a full stateSort over them: rebuilding
// meshes and geometry, the priority rebuild queue, the delayed mesh rebuilds, and walking every group's
// draw map into its render map. The rebuilds only find work the first time a group is seen, and a
// group's draw map walk gives the same draw infos in every cascade, so three cascades did most of this
// three times.
// With the option on, fsShadowSharedSortBegin does the rebuild work once over the union, right after
// the union cull, and keeps each union group's draw infos (what postSort's render map loop would push
// for it) in one list. Each cascade then only:
//  - takes the union groups in its frustum, with the same tests as bucketShadowCull, and appends their
//    kept draw infos to its render map (fs_bucket_shared_shadow_cull): the render map stateSort built;
//  - marks its groups visible for its camera, marks the drawables of its drawable groups (avatars,
//    terrain, trees) visible into its cull and puts their faces in the face pools, as stateSort did
//    (fsShadowSharedSortCascade).
// Everything after that (the static cache, single pass recording, alpha and rigged casters, the avatar
// cascade and distance limits) reads the same render map and face pools as before. The draw infos are
// kept as raw pointers for the sun cascade loop only: nothing in the loop rebuilds a group once the
// shared sort ran, and fsShadowSharedSortEnd empties the list at its end.
// (FSSharedShadowGroup: pipeline_shadows_internal.h, with the lists fs_bucket_shared_shadow_cull reads)
std::vector<FSSharedShadowGroup> sFSSharedShadowGroups;    // the union's live visible groups, in cull order
fs_postsort_infos_t              sFSSharedShadowInfos;     // (pass, draw info) of each, group after group
// FSPerfShadowBatchStats
U64 sFSSharedShadowStatCascades = 0;
U64 sFSSharedShadowStatCascadeInfos = 0;
namespace
{
    std::vector<U32>                 sFSSharedShadowChunkCounts; // draw infos per group, filled by the chunk jobs

    // FSPerfShadowBatchStats
    U64 sFSSharedShadowStatUpdates = 0;
    U64 sFSSharedShadowStatGroups = 0;
    U64 sFSSharedShadowStatInfos = 0;
}

void LLPipeline::fsShadowSharedSortBegin(LLCamera& camera, LLCullResult& union_result)
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_PIPELINE;
    FS_RECORD_BLOCK_TIME(FTM_FS_SHADOW_SHARED_SORT);

    sFSSharedShadowGroups.clear();
    sFSSharedShadowInfos.clear();
    mFSShadowSharedSort = false;

    // as renderShadow sets them around stateSort
    const bool saved_shadow_render = sShadowRender;
    const U32 saved_occlusion = sUseOcclusion;
    sShadowRender = true;
    sUseOcclusion = 0;  // checkOcclusion and the occluded tests below are then no-ops, as in the cascades

    grabReferences(union_result);
    sVolumeSAFrame = 0.f; //ZK LBG, as postSort
    fsGDDNewCull(); // the rebuilds below may free matrices the GPU-driven shared tables name

    // The rebuilds below count in the group rebuild time the detail change throttle reads (sFSGroupRebuildMs,
    // FSPerfGroupRebuildBudgetMs): they were left out of it, so while the camera moved this sort's rebuilds,
    // the bulk of "FS Shadow Shared Sort", never slowed the detail changes causing them.
    // (rebuildPriorityGroups and the delayed mesh rebuilds below add their own.)
    LLTimer rebuild_timer;
    F32 rebuild_ms = 0.f;

    // stateSort's part: mesh rebuilds, and the LOD state sort of the render-by-group partitions (its
    // stateSort(drawable) only sets the drawables visible; they have no face pools to fill)
    {
    FS_RECORD_BLOCK_TIME(FTM_FS_SHADOW_SHARED_REBUILD);
    rebuild_timer.reset();
    {
    FS_RECORD_BLOCK_TIME(FTM_FS_SHADOW_SHARED_MESH_LOD);
    for (LLCullResult::sg_iterator i = union_result.beginDrawableGroups(); i != union_result.endDrawableGroups(); ++i)
    {
        LLSpatialGroup* group = *i;
        if (!group->isDead())
        {
            group->rebuildMesh();
        }
    }
    for (LLCullResult::sg_iterator i = union_result.beginVisibleGroups(); i != union_result.endVisibleGroups(); ++i)
    {
        LLSpatialGroup* group = *i;
        if (!group->isDead())
        {
            stateSort(group, camera);
            group->rebuildMesh();
        }
    }
    }

    // postSort's part: geometry rebuilds, the priority queue, then each group's draw infos
    {
    FS_RECORD_BLOCK_TIME(FTM_FS_SHADOW_SHARED_DRAWABLE_GEOM);
    for (LLCullResult::sg_iterator i = union_result.beginDrawableGroups(); i != union_result.endDrawableGroups(); ++i)
    {
        LLSpatialGroup* group = *i;
        if (!group->isDead())
        {
            group->rebuildGeom();
        }
    }
    }
    rebuild_ms += rebuild_timer.getElapsedTimeF32().value() * 1000.f;
    {
    FS_RECORD_BLOCK_TIME(FTM_FS_SHADOW_SHARED_PRIORITY);
    rebuildPriorityGroups();
    }
    }

    // A group with no geometry yet that only the sun sees (the main camera hasn't drawn it lately: off screen,
    // or just come into the shadow's reach as the camera moved) was built here in full, all of them in the frame
    // they appeared: single frames of 10 to 90 ms while camming. Those builds get a budget per update; the rest
    // wait for a later update, their shadow a frame or two late. Groups the camera sees are always built.
    static LLCachedControl<F32> group_budget_ms(gSavedSettings, "FSPerfGroupRebuildBudgetMs", 4.f);
    const U32 frame = (U32)LLFrameTimer::getFrameCount();
    F32 shadow_only_ms = 0.f;

    sFSPostSortGroups.clear();  // the groups whose draw infos count, as postSort's filter passes them
    for (LLCullResult::sg_iterator i = union_result.beginVisibleGroups(); i != union_result.endVisibleGroups(); ++i)
    {
        LLSpatialGroup* group = *i;
        if (group->isDead())
        {
            continue;   // bucketShadowCull drops them too
        }
        // <FS:Trish/> drawn is no longer const: a shadow only build over budget leaves the group undrawn this update
        bool drawn = !(RenderAutoHideSurfaceAreaLimit > 0.f &&
                       group->mSurfaceArea > RenderAutoHideSurfaceAreaLimit * llmax(group->mObjectBoxSize, 10.f));
        if (drawn && group->hasState(LLSpatialGroup::NEW_DRAWINFO) && group->hasState(LLSpatialGroup::GEOM_DIRTY))
        {   // no way this group is going to be drawable without a rebuild
            const bool shadow_only = group->mFSMainVisibleFrame + 1 < frame && !group->isHUDGroup();
            if (shadow_only && group_budget_ms > 0.f && shadow_only_ms >= group_budget_ms)
            {
                drawn = false;  // still GEOM_DIRTY: the next update builds it
            }
            else
            {
                FS_RECORD_BLOCK_TIME(FTM_FS_SHADOW_SHARED_REBUILD);
                rebuild_timer.reset();
                group->rebuildGeom();
                const F32 ms = rebuild_timer.getElapsedTimeF32().value() * 1000.f;
                rebuild_ms += ms;
                if (shadow_only)
                {
                    shadow_only_ms += ms;
                }
            }
        }
        // a group that is not drawn still goes into the cascades' visible groups, without draw infos.
        // mBegin says whether it is drawn until the ranges are set below.
        sFSSharedShadowGroups.push_back({ group, drawn ? 1U : 0U, 0U });
        if (drawn)
        {
            sFSPostSortGroups.push_back(group);
        }
    }

    // the draw map walk, on the FSParallelCull workers with FSPerfParallelPostSort as postSort does it
    const U32 group_count = (U32)sFSPostSortGroups.size();
    sFSSharedShadowChunkCounts.resize(group_count);
    static LLCachedControl<bool> parallel_post_sort(gSavedSettings, "FSPerfParallelPostSort", false);
    static LLCachedControl<U32> min_groups(gSavedSettings, "FSPerfParallelPostSortMinGroups", 128);
    const bool parallel = parallel_post_sort && group_count >= llmax((U32)min_groups, 2U);
    const U32 workers = FSParallelCull::workerCount() ? FSParallelCull::workerCount() : 4U;
    const U32 chunk_count = parallel ? llclamp(group_count / 32U, 1U, (workers + 1U) * 4U) : 1U;
    if (sFSPostSortChunks.size() < chunk_count)
    {
        sFSPostSortChunks.resize(chunk_count);
    }
    LLSpatialGroup* const* groups = sFSPostSortGroups.data();
    U32* counts = sFSSharedShadowChunkCounts.data();
    FSPostSortChunk* chunks = sFSPostSortChunks.data();
    auto collect = [this, groups, counts, chunks, group_count, chunk_count](U32 c)
    {
        FSPostSortChunk& chunk = chunks[c];
        chunk.mInfos.clear();
        const U32 begin = (U32)((U64)group_count * c / chunk_count);
        const U32 end = (U32)((U64)group_count * (c + 1) / chunk_count);
        for (U32 g = begin; g < end; ++g)
        {
            const size_t before = chunk.mInfos.size();
            // references only: no LLPointer copies, their reference counts are not atomic
            const LLSpatialGroup::draw_map_t& draw_map = groups[g]->mDrawMap;
            for (LLSpatialGroup::draw_map_t::const_iterator j = draw_map.begin(); j != draw_map.end(); ++j)
            {
                if (!hasRenderType(j->first))
                {
                    continue;
                }
                for (LLSpatialGroup::drawmap_elem_t::const_iterator k = j->second.begin(); k != j->second.end(); ++k)
                {
                    chunk.mInfos.emplace_back(j->first, k->get());
                }
            }
            counts[g] = (U32)(chunk.mInfos.size() - before);
        }
    };
    if (parallel)
    {
        LL_PROFILE_ZONE_NAMED_CATEGORY_PIPELINE("fs shared shadow sort collect");
        FSParallelCull::run(chunk_count, collect);
    }
    else if (group_count)
    {
        collect(0);
    }

    // one list, and each group's range in it
    size_t total = 0;
    for (U32 c = 0; c < chunk_count && group_count; ++c)
    {
        total += chunks[c].mInfos.size();
    }
    if (!parallel && group_count)
    {
        // The single chunk is already in order. Reuse its storage without copying draw infos.
        sFSSharedShadowInfos.swap(chunks[0].mInfos);
    }
    else
    {
        sFSSharedShadowInfos.reserve(total);
        for (U32 c = 0; c < chunk_count && group_count; ++c)
        {
            sFSSharedShadowInfos.insert(sFSSharedShadowInfos.end(), chunks[c].mInfos.begin(), chunks[c].mInfos.end());
        }
    }
    U32 offset = 0;
    U32 drawn_index = 0;
    for (FSSharedShadowGroup& entry : sFSSharedShadowGroups)
    {
        const U32 count = entry.mBegin ? counts[drawn_index++] : 0U;
        entry.mBegin = offset;
        entry.mEnd = offset + count;
        offset += count;
    }

    sFSGroupRebuildMs += rebuild_ms; // see rebuild_timer above

    // postSort's delayed mesh rebuilds
    {
        FS_RECORD_BLOCK_TIME(FTM_FS_SHADOW_SHARED_REBUILD);
        FS_RECORD_BLOCK_TIME(FTM_FS_SHADOW_SHARED_DELAYED_MESH); // <FS:Trish/>
        LL_PROFILE_ZONE_NAMED_CATEGORY_PIPELINE("rebuild delayed upd groups");
        LL_PROFILE_GPU_ZONE("rebuildMesh");
        LLTimer fs_rebuild_timer; // FSPerfGroupRebuildBudgetMs
        for (LLSpatialGroup::sg_vector_t::iterator iter = mMeshDirtyGroup.begin(); iter != mMeshDirtyGroup.end(); ++iter)
        {
            (*iter)->rebuildMesh();
        }
        sFSGroupRebuildMs += fs_rebuild_timer.getElapsedTimeF32().value() * 1000.f;
    }
    mMeshDirtyGroup.clear();
    LLVertexBuffer::flushBuffers();

    sUseOcclusion = saved_occlusion;
    sShadowRender = saved_shadow_render;

    ++sFSSharedShadowStatUpdates;
    sFSSharedShadowStatGroups += sFSSharedShadowGroups.size();
    sFSSharedShadowStatInfos += sFSSharedShadowInfos.size();
    mFSShadowSharedSort = true;
}

// renderShadow, in place of stateSort, for a cascade whose cull fs_bucket_shared_shadow_cull filled: what
// stateSort did that depends on the cascade's own camera and groups
void LLPipeline::fsShadowSharedSortCascade(LLCamera& camera, LLCullResult& result)
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_PIPELINE;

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
        resetDrawOrders();
    }

    grabReferences(result);
    fsGDDNewCull(); // as postSort, once per cull

    // <ID> markVisible culls attachment and animesh bridges into this cascade's visible groups. The union never
    // holds them, so the groups past this count have no draw infos in the render map yet.
    const size_t shared_visible = sCull->endVisibleGroups() - sCull->beginVisibleGroups();
    // </ID>

    // (sUseOcclusion is 0 here, so stateSort's checkOcclusion and occluded tests did nothing)
    for (LLCullResult::sg_iterator iter = sCull->beginDrawableGroups(); iter != sCull->endDrawableGroups(); ++iter)
    {
        LLSpatialGroup* group = *iter;
        if (group->isDead())
        {
            continue;
        }
        group->setVisible();
        for (LLSpatialGroup::element_iter i = group->getDataBegin(); i != group->getDataEnd(); ++i)
        {
            markVisible((LLDrawable*)(*i)->getDrawable(), camera);
        }
    }
    for (LLCullResult::sg_iterator iter = sCull->beginVisibleGroups(); iter != sCull->endVisibleGroups(); ++iter)
    {
        LLSpatialGroup* group = *iter;
        if (!group->isDead())
        {
            group->setVisible();
        }
    }
    // <ID> the bridge groups, as stateSort's visible group loop
    for (LLCullResult::sg_iterator iter = sCull->beginVisibleGroups() + shared_visible; iter < sCull->endVisibleGroups(); ++iter)
    {
        LLSpatialGroup* group = *iter;
        if (!group->isDead())
        {
            group->setVisible();
            stateSort(group, camera);
            group->rebuildMesh();
        }
    }
    // </ID>
    for (LLCullResult::drawable_iterator iter = sCull->beginVisibleList(); iter != sCull->endVisibleList(); ++iter)
    {
        LLDrawable* drawablep = *iter;
        if (!drawablep->isDead())
        {
            stateSort(drawablep, camera);
        }
    }

    // <ID> and their draw infos into the render map, as postSort
    for (LLCullResult::sg_iterator iter = sCull->beginVisibleGroups() + shared_visible; iter < sCull->endVisibleGroups(); ++iter)
    {
        LLSpatialGroup* group = *iter;
        if (group->isDead() ||
            (RenderAutoHideSurfaceAreaLimit > 0.f &&
             group->mSurfaceArea > RenderAutoHideSurfaceAreaLimit * llmax(group->mObjectBoxSize, 10.f)))
        {
            continue;
        }
        if (group->hasState(LLSpatialGroup::NEW_DRAWINFO) && group->hasState(LLSpatialGroup::GEOM_DIRTY))
        {
            group->rebuildGeom();
        }
        for (LLSpatialGroup::draw_map_t::iterator j = group->mDrawMap.begin(); j != group->mDrawMap.end(); ++j)
        {
            if (!hasRenderType(j->first))
            {
                continue;
            }
            for (LLSpatialGroup::drawmap_elem_t::iterator k = j->second.begin(); k != j->second.end(); ++k)
            {
                sCull->pushDrawInfo(j->first, *k);
            }
        }
    }
    for (LLSpatialGroup::sg_vector_t::iterator iter = mMeshDirtyGroup.begin(); iter != mMeshDirtyGroup.end(); ++iter)
    {
        (*iter)->rebuildMesh();
    }
    mMeshDirtyGroup.clear();
    // </ID>
}

void LLPipeline::fsShadowSharedSortEnd()
{
    if (!mFSShadowSharedSort)
    {
        return;
    }
    mFSShadowSharedSort = false;
    sFSSharedShadowGroups.clear();
    sFSSharedShadowInfos.clear();

    static LLCachedControl<bool> batch_stats(gSavedSettings, "FSPerfShadowBatchStats", false);
    static LLFrameTimer timer;
    if (batch_stats && timer.getElapsedTimeF32() >= 10.f)
    {
        const U64 updates = llmax(sFSSharedShadowStatUpdates, (U64)1);
        const U64 cascades = llmax(sFSSharedShadowStatCascades, (U64)1);
        LL_INFOS("FSShadowBatches") << "Shared shadow state sort: " << sFSSharedShadowStatUpdates << " sun shadow updates sorted once, "
                                    << sFSSharedShadowStatGroups / updates << " union groups and "
                                    << sFSSharedShadowStatInfos / updates << " draw infos an update; "
                                    << sFSSharedShadowStatCascades << " cascades took "
                                    << sFSSharedShadowStatCascadeInfos / cascades << " draw infos each from it" << LL_ENDL;
        sFSSharedShadowStatUpdates = 0;
        sFSSharedShadowStatGroups = 0;
        sFSSharedShadowStatInfos = 0;
        sFSSharedShadowStatCascades = 0;
        sFSSharedShadowStatCascadeInfos = 0;
        timer.reset();
    }
    else if (!batch_stats)
    {
        sFSSharedShadowStatUpdates = 0;
        sFSSharedShadowStatGroups = 0;
        sFSSharedShadowStatInfos = 0;
        sFSSharedShadowStatCascades = 0;
        sFSSharedShadowStatCascadeInfos = 0;
    }
}
