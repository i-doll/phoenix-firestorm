/**
 * @file fsvrampaging.h
 * @brief Video memory paged out to system memory: seen, undone, and not caused by supersampling
 *
 * $LicenseInfo:firstyear=2026&license=fsviewerlgpl$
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

#ifndef FS_VRAMPAGING_H
#define FS_VRAMPAGING_H

#include "stdtypes.h"

// When the viewer goes over the video memory budget Windows grants it, the OS moves some of its
// allocations out to system memory, where the GPU reads them over PCIe. The NVIDIA OpenGL driver
// doesn't move them back once there is room again, so the frame stays several times slower until
// they are freed: in practice until a relog. A render target paged out this way is read and
// written by every frame.
//
// FSVRAMPaging watches what the process holds in system memory for the GPU (DXGI's non-local
// segment) against the lowest it has been this session. Only growth while video memory was near the
// budget counts as paged out: below it, growth is the driver placing buffers in system memory (the
// AMD driver does that a lot as a scene loads), so the baseline rises with it.
//  - logs it ("FSVRAMPaging"), every 5 minutes, and every 30 s while some is paged out;
//  - FSLogMemoryCommit (off by default): logs the process's memory commit ("FSMemoryCommit") every minute next to what the viewer counts
//    (textures, vertex buffers, render targets, images), and every 5 minutes, or when the commit
//    jumps by 2 GB, a walk of the address space on a worker thread (private, mapped and image memory,
//    private memory by allocation size, the largest allocations);
//  - FSVRAMPagingRecovery: once some has stayed paged out for a while and video memory has room
//    for it again, recreates the render targets, the shadow maps, the reflection probes and the
//    GPU-driven vertex arenas (as a graphics setting change does), and moves the geometry store's
//    content into new chunks (FSGeometryStore::sealChunks, then every volume group rebuilt), so
//    they are allocated again in video memory. FSVRAMPagingRecoverTextures: the textures drawn in
//    the last few seconds then move to fresh storage too, a slice a frame (LLImageGL::fsRelocate,
//    a GPU copy of their levels). One short hitch instead of a relog. Rate limited, and backs off when a recovery
//    didn't bring the paged memory down (then it is something it can't recreate, such as textures);
//  - FSVRAMSupersampleGuard: RenderResolutionMultiplier above 1 (supersampling) is capped to what
//    the budget can hold before the screen targets are allocated, and stepped down if video memory
//    fills up or starts paging while it is on. A new multiplier setting starts from it again.
class FSVRAMPaging
{
public:
    // LLViewerTexture::updateClass, once a frame on the main thread: reads video memory, logs, decides
    static void tick();
    // LLAppViewer::idle, outside of the frame (where graphics setting changes recreate the targets too):
    // runs a recovery tick() decided on. updateClass also runs in the middle of display(), after the shadow
    // pass, where releasing the targets would leave that frame drawing into fresh, empty ones.
    static void applyPending();

    // LLPipeline::doAllocateScreenBuffer, around the main screen targets' allocation: before decides
    // the supersampling cap for this allocation, after learns what the targets cost per pixel
    // (res_x, res_y: the window's world view; target_x, target_y: the size the main screen target got)
    static void beforeScreenAllocation(U32 res_x, U32 res_y, F32 requested_multiplier);
    static void afterScreenAllocation(U32 target_x, U32 target_y, F32 applied_multiplier);
    // allocateScreenBufferInternal: bytes allocated meanwhile that don't scale with the window (shadow maps,
    // reflection probe and mirror targets), left out of the per pixel cost
    static void excludeFromScreen(U32 bytes);

    // fs_resolution_multiplier (pipeline.cpp): the highest supersampling multiplier allowed now
    static F32 multiplierCap();
};

#endif // FS_VRAMPAGING_H
