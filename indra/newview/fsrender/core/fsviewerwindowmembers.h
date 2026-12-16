/**
 * @file fsviewerwindowmembers.h
 * @brief The fork's LLViewerWindow member declarations, a fragment of the class body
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

// Not a normal header. llviewerwindow.h includes it exactly once, inside class LLViewerWindow, as
// the last thing before the class's closing brace, so the fork's members (defined in
// fsrender/core/fsviewerwindow.cpp and llviewerwindow.cpp) stay out of the Linden file. It has no
// include guard on purpose (no #ifndef, no #pragma once): it must not be included anywhere else,
// and the class it belongs to is defined only once.
//
// Each group keeps the access it had in llviewerwindow.h, under an explicit label. Since the
// include is the last thing in the class, these labels can't change the access of any Linden
// declaration. Groups are in their original order, comments as they were.

public:
    /*virtual*/ LLWindowCallbacks::DragNDropResult handleDropFiles(LLWindow *window, LLCoordGL pos, MASK mask, LLWindowCallbacks::DragNDropAction action, const std::vector<std::string>& files); // Drag and drop files to upload

    // FSRenderUICap: seconds (LLFrameTimer) of the last input aimed at the UI (mouse or
    // wheel over a UI view, keys with a UI control focused), and whether the mouse is over the UI
    F64             getFSLastUIInput() const    { return mFSLastUIInput; }
    bool            getFSUIHover() const        { return mFSUIHover; }
    void            fsNoteUIInput()             { mFSLastUIInput = LLFrameTimer::getElapsedSeconds(); }
    // Screen height (raw pixels) the main view covers at its field of view: the world
    // view height, or during a snapshot larger than the window, the height the window had for
    // the same view. Pixel-sized post effects scale by target height over this.
    F32             getFSScreenEquivalentHeightRaw() const;

private:
    F64             mFSLastUIInput = 0.0;   // see getFSLastUIInput()
    bool            mFSUIHover = false;     // see getFSUIHover()
    F32             mFSSnapshotScreenHeight = 0.f; // see getFSScreenEquivalentHeightRaw(), 0 outside large snapshots
