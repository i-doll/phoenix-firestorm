/**
 * @file fsviewertexture.h
 * @brief Firestorm additions to llviewertexture.cpp that the Linden file still calls or reads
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

#ifndef FS_VIEWERTEXTURE_H
#define FS_VIEWERTEXTURE_H

#include "stdtypes.h"

#include <functional>

class LLViewerFetchedTexture;

// FSTextureVRAMPagingFloorMB: free video memory is down at the driver's floor (LLViewerTexture::updateClass)
extern bool fs_paging;

// LL #5701: PBR packed occlusion 1, roughness 1, metallic 0 (LLViewerTextureManager::init)
void fsInitNeutralORMImage();

// FSRenderThread: a texture thread upload whose main thread half waits for a texture object
// (LLViewerFetchedTexture::scheduleCreateTexture, run by LLViewerFetchedTexture::fsRunDeferredCommits)
void fs_defer_commit(std::function<bool()> ready, std::function<void()> finish);

// FSPerfTextureThreadUploadRate: texture thread only, waits before an upload once it is ahead of the rate
void fs_pace_thread_upload(S64 bytes);

// FSDecodedTextureCacheSkipAvatars: a texture of an avatar type, or one whose faces are all on avatars
bool fs_is_avatar_only_texture(LLViewerFetchedTexture* tex);

#endif // FS_VIEWERTEXTURE_H
