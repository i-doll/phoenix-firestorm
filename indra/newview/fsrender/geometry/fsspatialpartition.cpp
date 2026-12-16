/**
 * @file fsspatialpartition.cpp
 * @brief The fork's spatial group code: static shadow cache change notes and the alpha re-sort check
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

#include "fsrender/geometry/fsspatialpartition.h"

#include "lldrawable.h"
#include "llface.h"
#include "llspatialpartition.h"
#include "llviewerregion.h"
#include "llvertexbuffer.h"
#include "pipeline.h"
#include "fsrender/budget/fslighterwhilemoving.h"

#include <algorithm>
#include <vector>

// FSPerfShadowStaticCache: report static geometry changes (agent space extents) to the
// far sun cascade cache and the projector shadow cache (FSPerfSpotShadowCache). Bridged partitions
// are skipped: their batches are always drawn as dynamic.
// no_depth_change: a rebuild that moved no vertex (FSPerfShadowStaticCacheStable, see fs_group_moves_vertices)
// lod_only: a rebuild for detail changes only (FSRenderMovingShadowCache, see fs_group_lod_only)
// who, kind: what changed, for FSPerfShadowBatchStats and FSPerfShadowStaticCacheDemote (fsshadowcacheoffenders.h)
void fs_note_static_shadow_change(LLSpatialGroup* group, const LLVector4a* extents, bool no_depth_change,
                                  bool lod_only, const LLDrawable* who, FSShadowCacheOffenders::EKind kind)
{
    if ((!gPipeline.mFSShadowCacheInUse && !gPipeline.mFSSpotCacheInUse) || !group || !extents)
    {
        return;
    }
    LLSpatialPartition* part = group->getSpatialPartition();
    if (!part || part->isBridge() ||
        (part->mPartitionType != LLViewerRegion::PARTITION_VOLUME && part->mPartitionType != LLViewerRegion::PARTITION_TERRAIN))
    {
        return;
    }
    // FSPerfShadowStaticCacheFilter: a moving object's spatial bridge entering or leaving a static group changes
    // nothing that is cached: its geometry is drawn with the dynamic casters. The object itself going active or
    // static again is still noted, as its drawable leaves or joins the group.
    if (who && who->isSpatialBridge() && FSShadowCacheOffenders::filterEnabled())
    {
        FSShadowCacheOffenders::noteBridgeSkipped();
        return;
    }
    // FSRenderMovingShadowCache: the group's size as a caster, before or after the change: the sun cascades leave
    // out whole volume groups smaller than their minimum (LLPipeline::isShadowCasterTooSmall). Terrain always casts.
    F32 caster_size = FLT_MAX;
    if (part->mPartitionType == LLViewerRegion::PARTITION_VOLUME)
    {
        LLVector4a lo;
        LLVector4a hi;
        lo.setMin(group->getObjectExtents()[0], extents[0]);
        hi.setMax(group->getObjectExtents()[1], extents[1]);
        LLVector4a size;
        size.setSub(hi, lo);
        caster_size = llmax(size[0], llmax(size[1], size[2]));
        if (!llfinite(caster_size))
        {
            caster_size = FLT_MAX;
        }
    }
    FSShadowCacheOffenders::setCulprit(who, kind);
    gPipeline.fsNoteShadowStaticChange(extents, no_depth_change, caster_size, lod_only);
    FSShadowCacheOffenders::clearCulprit();
}

// The drawable a group rebuild is about, read before the rebuild clears the flags: the first one whose shape,
// detail or vertices changed, else the first one rebuilt otherwise (colour, texture), else none: the group was
// rebuilt only because drawables joined or left it (noted on their own as they did)
const LLDrawable* fs_group_culprit(LLSpatialGroup* group, FSShadowCacheOffenders::EKind& kind)
{
    const LLDrawable* recoloured = nullptr;
    for (LLSpatialGroup::element_iter i = group->getDataBegin(); i != group->getDataEnd(); ++i)
    {
        const LLDrawable* drawablep = (LLDrawable*)(*i)->getDrawable();
        if (!drawablep || drawablep->isSpatialBridge())
        {
            continue;
        }
        if (drawablep->isState(LLDrawable::REBUILD_VOLUME | LLDrawable::REBUILD_POSITION))
        {
            kind = FSShadowCacheOffenders::KIND_REBUILT;
            return drawablep;
        }
        if (!recoloured && drawablep->isState(LLDrawable::REBUILD_ALL))
        {
            recoloured = drawablep;
        }
    }
    kind = recoloured ? FSShadowCacheOffenders::KIND_RECOLOURED : FSShadowCacheOffenders::KIND_REGROUPED;
    return recoloured;
}

// FSRenderMovingShadowCache: whether a group rebuild only applies detail changes, read before the rebuild clears the
// flags: every drawable of it whose volume or position is rebuilt had a detail change and nothing else in its last
// geometry update while the camera moved (LLVOVolume::updateGeometry notes it). Takes those notes.
bool fs_group_lod_only(LLSpatialGroup* group)
{
    if (!gPipeline.mFSShadowCacheInUse || !FSMoving::shadowCacheEnabled() || !FSMoving::moving())
    {
        return false;
    }
    bool any = false;
    bool all_lod = true;
    for (LLSpatialGroup::element_iter i = group->getDataBegin(); i != group->getDataEnd(); ++i)
    {
        LLDrawable* drawablep = (LLDrawable*)(*i)->getDrawable();
        if (!drawablep)
        {
            all_lod = false;
            continue;
        }
        if (drawablep->isState(LLDrawable::REBUILD_VOLUME | LLDrawable::REBUILD_POSITION))
        {
            any = true;
            // taken for every such drawable, so none is left behind
            const bool lod_only = FSMoving::takeLODOnly(drawablep) && !drawablep->isState(LLDrawable::REBUILD_POSITION);
            all_lod = all_lod && lod_only;
        }
    }
    return any && all_lod;
}

// FSRenderMovingShadowCache: whether the group's bounds stayed about the same through a rebuild (within 2% of its
// size): a detail change that grew or shrank the group a lot doesn't wait
bool fs_extents_close(const LLVector4a* before, const LLVector4a* after)
{
    LLVector4a size;
    size.setSub(before[1], before[0]);
    const F32 tolerance = llmax(llmax(size[0], llmax(size[1], size[2])) * 0.02f, 0.01f);
    for (U32 i = 0; i < 3; ++i)
    {
        if (fabsf(before[0][i] - after[0][i]) > tolerance || fabsf(before[1][i] - after[1][i]) > tolerance)
        {
            return false;
        }
    }
    return true;
}

// FSPerfShadowStaticCacheStable: whether a rebuild of the group can move vertices, read before the rebuild
// clears the flags. Only a drawable whose volume (shape, detail, sculpt or mesh) or vertex positions changed
// can; colour, texture coordinate and material changes rebuild the same triangles in the same places.
// Faces that change pass (turning alpha) are seen by the far shadow cache's draw list hash instead.
bool fs_group_moves_vertices(LLSpatialGroup* group)
{
    if (!gPipeline.mFSShadowCacheInUse)
    {
        return true; // nobody asks
    }
    for (LLSpatialGroup::element_iter i = group->getDataBegin(); i != group->getDataEnd(); ++i)
    {
        LLDrawable* drawablep = (LLDrawable*)(*i)->getDrawable();
        if (!drawablep || drawablep->isState(LLDrawable::REBUILD_VOLUME | LLDrawable::REBUILD_POSITION))
        {
            return true;
        }
    }
    return false;
}

FSGroupRebuildNote::FSGroupRebuildNote(LLSpatialGroup* group) : mGroup(group)
{
    fs_geom_dirty = group->hasState(LLSpatialGroup::GEOM_DIRTY);
    if (fs_geom_dirty)
    {
        fs_before[0] = group->getObjectExtents()[0];
        fs_before[1] = group->getObjectExtents()[1];
        fs_moves = fs_group_moves_vertices(group);
        fs_lod_only = fs_group_lod_only(group);
        if (gPipeline.mFSShadowCacheInUse)
        {
            fs_who = fs_group_culprit(group, fs_kind);
        }
    }
}

void FSGroupRebuildNote::after()
{
    if (fs_geom_dirty)
    {
        LLVector4a fs_changed[2] = { mGroup->getObjectExtents()[0], mGroup->getObjectExtents()[1] };
        // FSPerfShadowStaticCacheStable: no vertex moved, and the bounds are the same
        // FSPerfShadowStaticCacheFilter: a rebuild with no drawable of the group changed only re-batches the same
        // triangles after drawables joined or left the group, which were noted as they did (moving objects'
        // bridges aren't drawn into the cache): its bounds may have changed, its static depth has not
        const bool fs_no_depth_change = (!fs_moves && !fs_before[0].equals3(fs_before[1]) &&
                                         fs_before[0].equals3(fs_changed[0]) && fs_before[1].equals3(fs_changed[1])) ||
                                        (fs_kind == FSShadowCacheOffenders::KIND_REGROUPED && FSShadowCacheOffenders::filterEnabled());
        if (!fs_before[0].equals3(fs_before[1]))    // a group never built has empty extents
        {
            fs_changed[0].setMin(fs_before[0], fs_changed[0]);
            fs_changed[1].setMax(fs_before[1], fs_changed[1]);
        }
        // FSRenderMovingShadowCache: detail changes only, with about the same bounds before and after
        fs_lod_only = fs_lod_only && !fs_before[0].equals3(fs_before[1]) && fs_extents_close(fs_before, mGroup->getObjectExtents());
        fs_note_static_shadow_change(mGroup, fs_changed, fs_no_depth_change, fs_lod_only, fs_who, fs_kind);
    }
}

void fs_note_mesh_rebuild(LLSpatialGroup* group)
{
    if (group->hasState(LLSpatialGroup::MESH_DIRTY))
    {
        FSShadowCacheOffenders::EKind fs_kind = FSShadowCacheOffenders::KIND_UNKNOWN;
        const LLDrawable* fs_who = gPipeline.mFSShadowCacheInUse ? fs_group_culprit(group, fs_kind) : nullptr;
        fs_note_static_shadow_change(group, group->getObjectExtents(), !fs_group_moves_vertices(group), false, fs_who, fs_kind); // FSPerfShadowStaticCacheStable
    }
}

// Check whether a distance re-sort of the group's blended alpha faces would keep the current
// draw order. rebuildGeom sorts the alpha faces by LLFace::mDistance (farthest first) and lays them out in
// that order in the alpha vertex buffers, and the alpha pool draws the PASS_ALPHA draw infos in vector
// order. So the current draw order is (buffer order in PASS_ALPHA, geometry index in the buffer), and a
// rebuild would only reproduce it if the current face distances are already non-increasing in that order.
// The distances are worked out here for this camera, as LLDrawable::updateDistance would: LLFace::mDistance
// is only refreshed by the rebuild this check skips, so testing it froze the order while orbiting.
bool fs_alpha_sort_order_unchanged(LLSpatialGroup* group, const LLCamera& camera)
{
    const LLVector3& cam_origin = camera.getOrigin();
    const LLVector3 cam_at = camera.getAtAxis();

    LLSpatialGroup::draw_map_t::const_iterator alpha_it = group->mDrawMap.find(LLRenderPass::PASS_ALPHA);
    if (alpha_it == group->mDrawMap.end())
    {
        return true;
    }

    // vertex buffers used by blended alpha draw infos, with their draw order
    std::vector<std::pair<LLVertexBuffer*, U32> > buffers;
    for (const LLPointer<LLDrawInfo>& info : alpha_it->second)
    {
        LLVertexBuffer* vb = info->mVertexBuffer.get();
        bool found = false;
        for (const auto& entry : buffers)
        {
            if (entry.first == vb)
            {
                found = true;
                break;
            }
        }
        if (!found)
        {
            buffers.emplace_back(vb, (U32)buffers.size());
        }
    }
    std::sort(buffers.begin(), buffers.end());

    struct FaceOrder
    {
        U32 mBuffer;
        U32 mGeomIndex;
        F32 mDistance;
        bool operator<(const FaceOrder& rhs) const
        {
            return mBuffer != rhs.mBuffer ? mBuffer < rhs.mBuffer : mGeomIndex < rhs.mGeomIndex;
        }
    };
    std::vector<FaceOrder> faces;

    for (LLSpatialGroup::element_iter it = group->getDataBegin(); it != group->getDataEnd(); ++it)
    {
        LLDrawable* drawablep = (LLDrawable*)(*it)->getDrawable();
        if (!drawablep || drawablep->isDead())
        {
            continue;
        }
        for (S32 i = 0; i < drawablep->getNumFaces(); ++i)
        {
            LLFace* facep = drawablep->getFace(i);
            if (!facep || !facep->getVertexBuffer() || facep->isState(LLFace::RIGGED))
            {
                continue;
            }
            std::vector<std::pair<LLVertexBuffer*, U32> >::const_iterator buf_it =
                std::lower_bound(buffers.begin(), buffers.end(), std::make_pair(facep->getVertexBuffer(), (U32)0));
            if (buf_it == buffers.end() || buf_it->first != facep->getVertexBuffer())
            {
                continue;
            }
            LLVector4a box;
            box.setSub(facep->mExtents[1], facep->mExtents[0]);
            box.mul(0.25f);
            LLVector3 v = facep->mCenterLocal - cam_origin;
            for (U32 j = 0; j < 3; j++)
            {
                v.mV[j] -= box[j] * cam_at.mV[j];
            }
            faces.push_back({ buf_it->second, facep->getGeomIndex(), v * cam_at });
        }
    }

    std::sort(faces.begin(), faces.end());
    for (size_t i = 1; i < faces.size(); ++i)
    {
        if (faces[i].mDistance > faces[i - 1].mDistance)
        {
            return false;
        }
    }
    return true;
}
