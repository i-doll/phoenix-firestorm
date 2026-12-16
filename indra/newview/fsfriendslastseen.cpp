/**
 * @file fsfriendslastseen.cpp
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

#include "llviewerprecompiledheaders.h"

#include "fsfriendslastseen.h"

#include "lldir.h"
#include "llsdserialize.h"
#include "llsdutil.h"
#include "lltrans.h"

namespace
{
    constexpr char LAST_SEEN_FILE[] = "friends_last_seen.xml";
    constexpr F32 SAVE_PERIOD = 300.f;     // online friends are stamped and the file written this often

    std::string format_datetime(const std::string& key, time_t when)
    {
        std::string text = LLTrans::getString(key);
        LLSD substitution;
        substitution["datetime"] = (S32)when;
        LLStringUtil::format(text, substitution);
        return text;
    }

    std::string format_count(const std::string& key, S64 count)
    {
        LLStringUtil::format_map_t args;
        args["[COUNT]"] = llformat("%lld", (long long)count);
        return LLTrans::getString(key, args);
    }
}

FSFriendsLastSeen::FSFriendsLastSeen()
    : LLEventTimer(SAVE_PERIOD)
{
}

FSFriendsLastSeen::~FSFriendsLastSeen()
{
    LLAvatarTracker::instance().removeObserver(this);
    stampOnline();
    save();
}

void FSFriendsLastSeen::initSingleton()
{
    load();

    // Friends already online when this starts (it starts once the friends list is in)
    LLAvatarTracker& tracker = LLAvatarTracker::instance();
    LLAvatarTracker::buddy_map_t buddies;
    tracker.copyBuddyList(buddies);
    for (const auto& [id, relationship] : buddies)
    {
        if (tracker.isBuddyOnline(id))
        {
            mOnline.insert(id);
        }
    }
    stampOnline();
    tracker.addObserver(this);
}

void FSFriendsLastSeen::changed(U32 mask)
{
    LLAvatarTracker& tracker = LLAvatarTracker::instance();
    if (mask & LLFriendObserver::REMOVE)
    {
        // No longer a friend: forgotten, and not stamped as online any more
        for (auto it = mOnline.begin(); it != mOnline.end();)
        {
            it = tracker.getBuddyInfo(*it) ? std::next(it) : mOnline.erase(it);
        }
        for (auto it = mLastSeen.begin(); it != mLastSeen.end();)
        {
            if (tracker.getBuddyInfo(it->first))
            {
                ++it;
            }
            else
            {
                it = mLastSeen.erase(it);
                mDirty = true;
            }
        }
    }
    if (!(mask & (LLFriendObserver::ONLINE | LLFriendObserver::ADD)))
    {
        return;
    }

    std::set<LLUUID> ids;
    if (mask & LLFriendObserver::ADD)
    {
        LLAvatarTracker::buddy_map_t buddies;
        tracker.copyBuddyList(buddies);
        for (const auto& [id, relationship] : buddies)
        {
            ids.insert(id);
        }
    }
    else
    {
        ids = tracker.getChangedIDs();
    }

    const time_t now = time_corrected();
    for (const LLUUID& id : ids)
    {
        if (tracker.isBuddyOnline(id))
        {
            mOnline.insert(id);
            mLastSeen[id] = now;
            mDirty = true;
        }
        else if (mOnline.erase(id))
        {
            mLastSeen[id] = now;    // just went offline
            mDirty = true;
        }
    }
}

// The friend's status as the tracker has it now, not as changed() last saw it: the contacts list is an observer
// too, registered earlier, so it redraws a friend's row on a status change before changed() here has run
bool FSFriendsLastSeen::isOnline(const LLUUID& id) const
{
    return LLAvatarTracker::instance().isBuddyOnline(id);
}

time_t FSFriendsLastSeen::getLastSeen(const LLUUID& id) const
{
    // Online now, or gone offline just now and not stamped yet
    if (isOnline(id) || mOnline.contains(id))
    {
        return time_corrected();
    }
    const auto found = mLastSeen.find(id);
    return found != mLastSeen.end() ? found->second : 0;
}

std::string FSFriendsLastSeen::getLastSeenText(const LLUUID& id) const
{
    if (isOnline(id))
    {
        return LLTrans::getString("FSLastSeenOnline");
    }
    const time_t when = getLastSeen(id);
    if (!when)
    {
        return std::string();
    }

    const S64 ago = llmax((S64)time_corrected() - (S64)when, (S64)0);
    if (ago < 60)
    {
        return LLTrans::getString("FSLastSeenJustNow");
    }
    if (ago < 3600)
    {
        return format_count("FSLastSeenMinutes", ago / 60);
    }
    if (ago < 86400)
    {
        return format_count("FSLastSeenHours", ago / 3600);
    }
    if (ago < 30 * 86400)
    {
        return format_count("FSLastSeenDays", ago / 86400);
    }
    return format_datetime("FSLastSeenDate", when);
}

std::string FSFriendsLastSeen::getLastSeenToolTip(const LLUUID& id) const
{
    if (isOnline(id))
    {
        return std::string();
    }
    const time_t when = getLastSeen(id);
    return when ? format_datetime("FSLastSeenToolTip", when) : std::string();
}

bool FSFriendsLastSeen::tick()
{
    stampOnline();
    save();
    return false;
}

void FSFriendsLastSeen::stampOnline()
{
    const time_t now = time_corrected();
    for (const LLUUID& id : mOnline)
    {
        mLastSeen[id] = now;
        mDirty = true;
    }
}

void FSFriendsLastSeen::load()
{
    const std::string filename = gDirUtilp->getExpandedFilename(LL_PATH_PER_SL_ACCOUNT, LAST_SEEN_FILE);
    llifstream file(filename.c_str());
    if (!file.is_open())
    {
        return;
    }
    LLSD data;
    if (LLSDSerialize::fromXMLDocument(data, file) == LLSDParser::PARSE_FAILURE || !data.isMap())
    {
        LL_WARNS("FriendsLastSeen") << "Could not read " << filename << LL_ENDL;
        return;
    }
    for (const auto& [key, value] : llsd::inMap(data))
    {
        const LLUUID id(key);
        if (id.notNull() && value.asReal() > 0.0)
        {
            mLastSeen[id] = (time_t)value.asReal();
        }
    }
}

void FSFriendsLastSeen::save()
{
    if (!mDirty)
    {
        return;
    }
    if (gDirUtilp->getExpandedFilename(LL_PATH_PER_SL_ACCOUNT, "").empty())
    {
        return;
    }
    const std::string filename = gDirUtilp->getExpandedFilename(LL_PATH_PER_SL_ACCOUNT, LAST_SEEN_FILE);
    LLSD data = LLSD::emptyMap();
    for (const auto& [id, when] : mLastSeen)
    {
        data[id.asString()] = (F64)when;
    }
    llofstream file(filename.c_str());
    if (!file.is_open())
    {
        LL_WARNS("FriendsLastSeen") << "Could not write " << filename << LL_ENDL;
        return;
    }
    LLSDSerialize::toPrettyXML(data, file);
    mDirty = false;
}
