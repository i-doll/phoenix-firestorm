/**
 * @file fshovermanager.h
 * @brief Hover height per outfit and while sitting, over the general hover height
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
 * The Phoenix Firestorm Project, Inc., 1831 Oakwood Drive, Fairmont, Minnesota 56031-3225 USA
 * http://www.firestormviewer.org
 * $/LicenseInfo$
 */

#ifndef FS_HOVERMANAGER_H
#define FS_HOVERMANAGER_H

#include "llhandle.h"
#include "llsingleton.h"
#include "lluuid.h"

class LLFloater;

// AvatarHoverOffsetZ stays the hover height in use: the hover floater, quick preferences, the chat command and RLVa
// set it as before. This decides which hover it holds and where a change to it is kept:
//  - while sitting, with FSHoverSitSeparate on: the sitting hover (FSHoverSitOffsetZ)
//  - else, wearing an outfit that remembers its own hover: that outfit's (FSHoverOutfitOffsets, by outfit folder)
//  - else the general hover (FSHoverGeneralOffsetZ)
// Sitting down, standing up and changing outfit put the hover for the new state in AvatarHoverOffsetZ.
class FSHoverManager final : public LLSingleton<FSHoverManager>
{
    LLSINGLETON(FSHoverManager);
    ~FSHoverManager() override;

public:
    // The hover floater's "remember for this outfit" check box and the line saying which hover is being edited
    void attachFloater(LLFloater* floater);

private:
    enum class ESlot
    {
        GENERAL,
        OUTFIT,
        SITTING
    };

    void initSingleton() override;
    static void onIdle(void* user_data);

    ESlot currentSlot() const;
    F32 slotValue(ESlot slot) const;
    bool refreshState();            // sitting and the base outfit as they are now: true if either changed
    void apply();
    void onHoverChanged(const LLSD& value);
    void storeHover(F32 hover);
    void onRememberForOutfit(bool remember);
    void refreshFloater();

    LLUUID mOutfitID;               // the base outfit worn, null for none
    bool mOutfitDirty = true;       // look the base outfit up again (it changed, or the COF wasn't loaded yet)
    bool mSitting = false;
    bool mStarted = false;          // the avatar has been seen: the hover for its state has been put in use
    bool mApplying = false;         // AvatarHoverOffsetZ is being set from a slot, not by the user
    bool mHasPendingHover = false;  // a change made before the outfit was known, kept once it is
    F32 mPendingHover = 0.f;
    LLHandle<LLFloater> mFloater;
};

#endif // FS_HOVERMANAGER_H
