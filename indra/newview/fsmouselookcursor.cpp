/**
 * @file fsmouselookcursor.cpp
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

#include "llviewerprecompiledheaders.h"

#include "fsmouselookcursor.h"

#include "llagentcamera.h"
#include "llcontrol.h"
#include "lltimer.h"
#include "llviewercontrol.h"

namespace
{
    constexpr F32 TAP_SECONDS = 0.25f;  // a longer press is a hold (Alt+click, Alt+key), not a tap

    bool sFree = false;     // the latch: the pointer stays free until the next tap
    bool sArmed = false;    // Alt is down on its own and no other input came yet
    LLTimer sTapTimer;

    bool enabled()
    {
        static LLCachedControl<bool> toggle(gSavedSettings, "FSMouselookAltToggle", false);
        return toggle && gAgentCamera.cameraMouselook();
    }
}

bool fs_ml_cursor_free(MASK mask)
{
    return (mask & MASK_ALT) || (sFree && enabled());
}

void fs_ml_key_down(KEY key, MASK mask, bool repeated)
{
    if (key == KEY_ALT)
    {
        if (!repeated)
        {
            // Alt alone: Ctrl+Alt or Shift+Alt are shortcuts (and AltGr arrives as Ctrl+Alt)
            sArmed = enabled() && (mask & ~MASK_ALT) == 0;
            sTapTimer.reset();
        }
        return;
    }
    sArmed = false;
}

void fs_ml_key_up(KEY key, MASK mask)
{
    if (key != KEY_ALT || !sArmed)
    {
        return;
    }
    sArmed = false;
    if (sTapTimer.getElapsedTimeF32() <= TAP_SECONDS && enabled())
    {
        sFree = !sFree;
    }
}

void fs_ml_cancel_tap()
{
    sArmed = false;
}

void fs_ml_reset()
{
    sFree = false;
    sArmed = false;
}
