/**
 * @file fspipeline.h
 * @brief Firestorm's steps in pipeline.cpp's set up and tear down: the render pass block timers, camera
 * motion, supersampling, and the release of the fork's targets and modules. Moved from pipeline.cpp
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

#ifndef FS_PIPELINE_H
#define FS_PIPELINE_H

#include "stdtypes.h"

// The timers, camera motion state and dust points defined in fspipeline.cpp are declared in
// pipeline_internal.h, with the rest of what the files split from pipeline.cpp share.

// LLPipeline::cleanup: the batched and clustered lights, local light shadows, avatar occlusion
void fs_pipeline_cleanup();
// LLPipeline::destroyGL, after releaseGLBuffers: queries and light buffers
void fs_destroy_gl();

// RenderResolutionMultiplier above 1 supersamples: the scene renders larger and the
// final present's bilinear fetch filters it down (an exact 2x2 box at 2.0). Capped at 2 and at
// the largest texture the GPU can allocate. Returns 1 when no scaling applies.
F32 fs_resolution_multiplier(U32 resX, U32 resY);

// LLPipeline::doAllocateScreenBuffer: FSVRAMSupersampleGuard, the targets' cost per pixel once the
// allocation is done, whichever way it returns
struct FSAfterScreenAllocation
{
    U32 mResX, mResY;
    ~FSAfterScreenAllocation();
};

// LLPipeline::allocateShadowBuffer: spot shadow maps are square at screen width, capped
void fs_cap_spot_shadow_width(U32& width);

// LLPipeline::releaseGLBuffers: the fork's GL resources, first thing
void fs_release_gl_resources();
// LLPipeline::releaseGLBuffers, after releaseLUTBuffers: the fork's render modules
void fs_release_gl_modules();

#endif // FS_PIPELINE_H
