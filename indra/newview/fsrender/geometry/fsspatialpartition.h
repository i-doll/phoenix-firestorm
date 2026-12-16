/**
 * @file fsspatialpartition.h
 * @brief The fork's spatial group code (fsspatialpartition.cpp), called from llspatialpartition.cpp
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

#ifndef FS_SPATIALPARTITION_H
#define FS_SPATIALPARTITION_H

#include "llvector4a.h"
#include "fsrender/shadows/fsshadowcacheoffenders.h"

class LLCamera;
class LLDrawable;
class LLSpatialGroup;

// FSPerfShadowStaticCache: report static geometry changes (agent space extents) to the far sun cascade cache and the
// projector shadow cache
void fs_note_static_shadow_change(LLSpatialGroup* group, const LLVector4a* extents, bool no_depth_change = false,
                                  bool lod_only = false, const LLDrawable* who = nullptr,
                                  FSShadowCacheOffenders::EKind kind = FSShadowCacheOffenders::KIND_UNKNOWN);
const LLDrawable* fs_group_culprit(LLSpatialGroup* group, FSShadowCacheOffenders::EKind& kind);
bool fs_group_lod_only(LLSpatialGroup* group);
bool fs_extents_close(const LLVector4a* before, const LLVector4a* after);
bool fs_group_moves_vertices(LLSpatialGroup* group);

// LLSpatialGroup::rebuildGeom: what the group was before the rebuild (constructed before it), noted after it
struct FSGroupRebuildNote
{
    explicit FSGroupRebuildNote(LLSpatialGroup* group);
    void after();

    LLSpatialGroup* mGroup;
    bool fs_geom_dirty = false;
    LLVector4a fs_before[2];
    bool fs_moves = true; // FSPerfShadowStaticCacheStable
    bool fs_lod_only = false; // FSRenderMovingShadowCache
    const LLDrawable* fs_who = nullptr; // FSPerfShadowBatchStats, FSPerfShadowStaticCacheFilter
    FSShadowCacheOffenders::EKind fs_kind = FSShadowCacheOffenders::KIND_UNKNOWN;
};

// LLSpatialGroup::rebuildMesh, before the rebuild
void fs_note_mesh_rebuild(LLSpatialGroup* group);

// FSPerfAlphaResortOnly: whether a distance re-sort of the group's blended alpha faces would keep their draw order
bool fs_alpha_sort_order_unchanged(LLSpatialGroup* group, const LLCamera& camera);

#endif // FS_SPATIALPARTITION_H
