/**
 * @file fsrender.h
 * @brief Firestorm's LLRender and LLTexUnit helpers, see fsrender.cpp.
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

#ifndef FS_RENDER_H
#define FS_RENDER_H

#include "stdtypes.h"
#include <unordered_map>

#include "fsglstream.h" // FSRenderThread (LLRender::clearErrors)
#include "fsreversez.h" // FSRenderReverseZ (LLRender::syncMatrices)

class LLGLSLShader;

// Filter state of registered render target textures, keyed by GL name.
// Value 0 means unknown; otherwise FILTER_CACHE_VALID | (has mips ? FILTER_CACHE_MIPS : 0) | option.
// thread_local like gGL, since each GL thread has its own LLTexUnit tracking.
constexpr U32 FILTER_CACHE_VALID = 0x100;
constexpr U32 FILTER_CACHE_MIPS = 0x200;
std::unordered_map<U32, U32>& filter_cache_state();

// Material shader uniforms that follow the TAA jitter (LLRender::syncMatrices).
void fsSyncJitterUniforms(LLGLSLShader* shader);

#endif // FS_RENDER_H
