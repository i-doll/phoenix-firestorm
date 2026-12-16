/**
 * @file fsviewerwindow.h
 * @brief Firestorm's steps in llviewerwindow.cpp: threaded texture upload choices, the avatars only and
 * photo shadow snapshot passes, and the planar mirror view of cube snapshots. Moved from llviewerwindow.cpp
 * (2026-12-11), code unchanged.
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

#ifndef FS_VIEWERWINDOW_H
#define FS_VIEWERWINDOW_H

#include "llpointer.h"
#include "llsnapshotmodel.h"
#include "v3math.h"

class LLImageRaw;
class LLViewerCamera;
class LLWindow;
namespace FSMirrorPlanar
{
    struct View;
}

namespace FSViewerWindow
{
    // LLViewerWindow's constructor: LLImageGL::initClass with the threaded texture and media upload choices
    // (RenderGLMultiThreadedTexturesNVIDIA, RenderAMDDisableTextureThreading)
    void initImageGL(LLWindow* window);

    // rawSnapshot(), avatars only snapshot: whether one was asked for and can be taken, the type and
    // the UI and HUDs it leaves out
    void avatarsOnlyRequest(bool& avatars_only, LLSnapshotModel::ESnapshotLayerType& type, bool& show_ui, bool& show_hud);
    // rawSnapshot(): the notice that a single-pass snapshot fell back to tiles
    void warnTiledSnapshot(F32 scale_factor, S32 image_width, S32 image_height);
    // rawSnapshot(), avatars only snapshot: the coverage image, and the passes' start
    void avatarsOnlyBegin(LLImageRaw* raw, LLPointer<LLImageRaw>& avatar_alpha, bool& avatars_only);
    // rawSnapshot(), each tile, before its display(): the avatars only snapshot's full scene and black passes
    void avatarsOnlyTilePasses(bool avatars_only, S32 avatars_only_old_occlusion, bool do_rebuild, F32 scale_factor, U32 subfield);
    // rawSnapshot(), each tile, before its display(): FSRenderPhotoShadows' extra frames
    void photoShadowTilePasses(bool avatars_only, bool do_rebuild, F32 scale_factor, U32 subfield);
    // rawSnapshot(), after the tiles: the avatars only snapshot's end and its matte
    void avatarsOnlyEnd(LLImageRaw* raw, LLPointer<LLImageRaw>& avatar_alpha, bool avatars_only, S32 avatars_only_old_occlusion);

    // cubeSnapshot(): the face's camera direction, or FSRenderMirrorPlanar's mirror view
    void cubeLookDir(LLViewerCamera* camera, const FSMirrorPlanar::View* fs_planar_view, const LLVector3& look_dir, const LLVector3& look_upvec);
}

#endif // FS_VIEWERWINDOW_H
