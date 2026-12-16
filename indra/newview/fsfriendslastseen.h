/**
 * @file fsfriendslastseen.h
 * @brief When each friend was last seen online, kept per account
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

#ifndef FS_FRIENDSLASTSEEN_H
#define FS_FRIENDSLASTSEEN_H

#include "llcallingcard.h"
#include "lleventtimer.h"
#include "llsingleton.h"
#include "lluuid.h"

#include <map>
#include <set>

// Watches friends' online status from login on and remembers, per account, the last time each was seen online:
// the moment they went offline, or for those still online when the viewer closes, that moment. Only friends who let
// us see their online status are ever seen.
class FSFriendsLastSeen final : public LLSingleton<FSFriendsLastSeen>, public LLFriendObserver, public LLEventTimer
{
    LLSINGLETON(FSFriendsLastSeen);
    ~FSFriendsLastSeen() override;

public:
    void changed(U32 mask) override;

    // Seconds since the epoch the friend was last seen online, 0 if never; now for a friend online now
    time_t getLastSeen(const LLUUID& id) const;
    // "Online", "12 min ago", "3 h ago", "5 d ago", or the date; empty if never seen
    std::string getLastSeenText(const LLUUID& id) const;
    // The full date and time, for a tool tip; empty if never seen or online now
    std::string getLastSeenToolTip(const LLUUID& id) const;

private:
    void initSingleton() override;
    bool tick() override;
    bool isOnline(const LLUUID& id) const;

    void stampOnline();
    void load();
    void save();

    std::map<LLUUID, time_t> mLastSeen;
    std::set<LLUUID> mOnline;
    bool mDirty = false;
};

#endif // FS_FRIENDSLASTSEEN_H
