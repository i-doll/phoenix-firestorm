/**
 * @file fsuicap.h
 * @brief FSRenderUICap: the 2D UI drawn into a buffer of its own and composited over each frame. Moved from llviewerdisplay.cpp (2026-12-11), code unchanged.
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

#ifndef FS_UICAP_H
#define FS_UICAP_H

// render_ui_2d (llviewerdisplay.cpp): whether the capped path draws the UI this frame
bool fs_ui_cap_active();
// render_ui_2d: the UI drawn through the buffer, or straight to the frame while it is in use
void fs_render_ui_cached();
// LLPipeline::releaseGLBuffers (pipeline.cpp, which declares it itself)
void fs_release_ui_buffer();

#endif // FS_UICAP_H
