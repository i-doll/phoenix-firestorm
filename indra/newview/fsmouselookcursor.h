/**
 * @file fsmouselookcursor.h
 * @brief FSMouselookAltToggle: a quick tap of Alt in mouselook frees the mouse pointer until the next tap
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

#ifndef FS_MOUSELOOKCURSOR_H
#define FS_MOUSELOOKCURSOR_H

#include "llkeyboard.h"

// In mouselook, holding Alt frees the pointer (LLToolCompGun switches from the gun tool, which turns the avatar
// with the mouse, to the grab tool, which shows the pointer for HUDs and touching). With FSMouselookAltToggle on, a
// quick tap of Alt on its own does the same until the next tap, so the HUDs can be used without holding the key.

// Whether the pointer is free: Alt held, or the tap latch set (and the setting on)
bool fs_ml_cursor_free(MASK mask);

// LLViewerWindow's key handlers, for every key before anything else sees it: an Alt press arms a tap, its release
// within the tap time toggles the latch; any other key in between cancels it
void fs_ml_key_down(KEY key, MASK mask, bool repeated);
void fs_ml_key_up(KEY key, MASK mask);

// A mouse click or the window losing focus while Alt is down: not a tap
void fs_ml_cancel_tap();

// Entering or leaving mouselook: the pointer starts captured
void fs_ml_reset();

#endif // FS_MOUSELOOKCURSOR_H
