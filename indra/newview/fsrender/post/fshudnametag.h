/**
 * @file fshudnametag.h
 * @brief Helpers llhudnametag.cpp calls into fshudnametag.cpp. Split from llhudnametag.cpp (2026-12-11).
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

#ifndef FS_HUDNAMETAG_H
#define FS_HUDNAMETAG_H

// Firestorm's LLHUDNameTag members (setFSPill, fsPillMode, fsRenderPill, fsUpdatePillSize) are declared in
// llhudnametag.h and defined in fshudnametag.cpp, with the pill style helpers they use.

// Pill style name tags: ask for the next profile picture (LLHUDNameTag::updateAll)
void fsNameTagPortraitsIdle();

#endif // FS_HUDNAMETAG_H
