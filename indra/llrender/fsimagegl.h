/**
 * @file fsimagegl.h
 * @brief Firestorm additions to LLImageGL that llimagegl.cpp calls (see fsimagegl.cpp). The LLImageGL
 * members fsimagegl.cpp defines are declared in llimagegl.h.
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

#ifndef FS_IMAGEGL_H
#define FS_IMAGEGL_H

#include "stdtypes.h"
#include "fsglretire.h" // FSGLRetire::finish and frame, called in llimagegl.cpp

#include <vector>

// Defined in llimagegl.cpp. Declared extern here, before that definition (llimagegl.cpp includes this header
// first), so the const has external linkage and fsimagegl.cpp uses the same value.
extern const F32 CONVERSION_SCRATCH_BUFFER_GL_VERSION;

// FSPerfGPUDrivenPBRBindless, for LLImageGL::updateClass(): the names leaving the delete queue this frame.
// Their handles are retired, and locked textures are taken out of free_list and retired behind a GPU fence
// instead of deleted now.
void fsRetireFreedTextures(std::vector<U32>& free_list);

// FSPerfGPUDrivenPBRBindless, for LLImageGL::deleteTextures(): no image holds these names any more
void fsForgetTextureOwners(S32 numTextures, const U32* textures);

#endif // FS_IMAGEGL_H
