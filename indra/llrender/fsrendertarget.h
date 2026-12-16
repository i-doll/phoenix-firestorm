/**
 * @file fsrendertarget.h
 * @brief Firestorm additions to LLRenderTarget (llrendertarget.cpp): the render thread's
 *        allocation checks, depth and colour mip level binding, depth blits and copies.
 *
 * $LicenseInfo:firstyear=2026&license=fsviewerlgpl$
 * Phoenix Firestorm Viewer Source Code
 * Copyright (C) 2010, Linden Research, Inc.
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

#ifndef FS_RENDERTARGET_H
#define FS_RENDERTARGET_H

#include "stdtypes.h"
#include "fsreversez.h" // FSRenderReverseZ, used by llrendertarget.cpp

#include <atomic>
#include <memory>

// True when the allocation just made failed (while recording, false until a failure has been seen
// once; a failure found later sets flag)
bool fs_alloc_failed(bool depth, const std::shared_ptr<std::atomic<bool>>& flag);

#endif // FS_RENDERTARGET_H
