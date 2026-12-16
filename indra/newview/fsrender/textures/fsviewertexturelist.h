/**
 * @file fsviewertexturelist.h
 * @brief Firestorm additions to LLViewerTextureList used by llviewertexturelist.cpp (see fsviewertexturelist.cpp).
 * The class's fork members are declared in fsviewertexturelistmembers.h.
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

#ifndef FS_VIEWERTEXTURELIST_H
#define FS_VIEWERTEXTURELIST_H

#include <atomic>

#include "stdtypes.h"
#include "fsblocktimer.h" // FS_RECORD_BLOCK_TIME and LLTrace::BlockTimerStatHandle, for the timers below

class LLImageGL;
class LLViewerFetchedTexture;
struct FSTexturePriorityFaces;

// FSPerfProfileLogInterval: the parts of FS Render Update Images
extern LLTrace::BlockTimerStatHandle FTM_FS_TEX_FETCH_LANES;
extern LLTrace::BlockTimerStatHandle FTM_FS_TEX_SWEEP;
extern LLTrace::BlockTimerStatHandle FTM_FS_TEX_CREATE;
extern LLTrace::BlockTimerStatHandle FTM_FS_TEX_CALLBACKS;

// FSPerfTextureUpdateSlice: a texture whose priority pass would only confirm what it already has
bool fs_texture_settled(LLViewerFetchedTexture* imagep);

// FSPerfParallelTexturePriority: updateImageDecodePriority takes the face pass done on workers (fs_pre),
// and reports the serial one (fs_out) for the verify mode
void fs_take_precomputed_faces(const FSTexturePriorityFaces* fs_pre, F32& max_vsize, bool& on_screen, U32& face_count);
void fs_report_serial_faces(FSTexturePriorityFaces* fs_out, F32 max_vsize, bool on_screen, U32 face_count, bool fs_only_occluded);

// FSPerfTextureUploadBudgetMB: bytes a texture's GL upload moves
S64 fs_estimate_upload_bytes(LLViewerFetchedTexture* imagep);

// The downscale queue: FSPerfGPUDrivenPBRBindless (true: the rest wait a frame) and FSTextureReleaseFaceless
bool fs_downscale_must_wait(LLImageGL* img);
void fs_scale_down_queued(LLViewerFetchedTexture* image, LLImageGL* img);

// The upload encode settings, readable from any thread (see LLViewerTextureList::fsInitUploadEncodeSettings)
extern std::atomic<bool> sFSUploadLossless;       // LosslessJ2CUpload
extern std::atomic<bool> sFSUploadAdvanced;       // Jpeg2000AdvancedCompression
extern std::atomic<S32>  sFSUploadBlockSize;      // Jpeg2000BlocksSize
extern std::atomic<S32>  sFSUploadPrecinctSize;   // Jpeg2000PrecinctsSize

#endif // FS_VIEWERTEXTURELIST_H
