/**
 * @file fsweatherscript.cpp
 * @brief Weather: RLVa sets the weather (@setweather, @getweather)
 *
 * $LicenseInfo:firstyear=2026:license=fsviewerlgpl$
 * Phoenix Firestorm Viewer Source Code
 * Copyright (C) 2026, Trish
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

#include "fsweatherscript.h"

#include "fsweather.h"
#include "llviewercontrol.h"
#include "llviewerobjectlist.h"
#include "rlvhandler.h"

#include <algorithm>

using namespace fsweather;

FSWeatherScript::Result FSWeatherScript::force(const std::string& option, const LLUUID& id_object)
{
    std::string words = option;
    std::replace(words.begin(), words.end(), ';', ' ');
    std::replace(words.begin(), words.end(), '/', ' ');
    LLStringUtil::trim(words);
    LLStringUtil::toLower(words);
    if (words == "clear")
    {
        if (!mHasWeather)
        {
            return Result::Done; // nothing set: nothing to log or release
        }
        if (logNow())
        {
            LL_INFOS("FSWeather") << "FSWeatherScript: cleared through RLVa" << LL_ENDL;
        }
        mHasWeather = false;
        release();
        return Result::Done;
    }
    // Ground actions: done at once on the lying cover or the wet ground; the weather (and @getweather's reply) stays
    const fsweather::WeatherAction action = fsweather::parseWeatherAction(words);
    if (action != fsweather::WeatherAction::NoAction)
    {
        FSWeather& weather = FSWeather::instance();
        switch (action)
        {
            case fsweather::WeatherAction::ClearSnow: weather.clearSnowNow(); break;
            case fsweather::WeatherAction::FillSnow: weather.fillSnowNow(); break;
            case fsweather::WeatherAction::FillPuddles: weather.fillPuddlesNow(); break;
            case fsweather::WeatherAction::ClearPuddles: weather.clearPuddlesNow(); break;
            default: break;
        }
        if (logNow())
        {
            LL_INFOS("FSWeather") << "FSWeatherScript: " << words << " through RLVa" << LL_ENDL;
        }
        return Result::Done;
    }
    ScriptWeather w;
    if (words.empty() || words.find_first_of("\r\n") != std::string::npos ||
        parseWeatherCommand("weather: " + words, w) != CommandParse::Valid)
    {
        return Result::BadOption;
    }
    // The same weather again from the same object (a script repeating its command on a timer): nothing changes
    if (mHasWeather && mApplied && mHoldDropAt == 0.0 && id_object == mSource && w == mWeather)
    {
        return Result::Done;
    }
    mWeather = w;
    mHasWeather = true;
    mSource = id_object;
    mSinceCheck = 0.f;
    mSourceGone = 0.f;
    apply();
    return Result::Done;
}

bool FSWeatherScript::logNow()
{
    constexpr F64 LOG_INTERVAL_S = 10.0;
    const F64 now = LLFrameTimer::getElapsedSeconds();
    if (now - mLastLog < LOG_INTERVAL_S)
    {
        ++mUnlogged;
        return false;
    }
    if (mUnlogged > 0)
    {
        LL_INFOS("FSWeather") << "FSWeatherScript: " << mUnlogged << " more changes through RLVa since the last line, not logged" << LL_ENDL;
    }
    mLastLog = now;
    mUnlogged = 0;
    return true;
}

void FSWeatherScript::idle(F32 dt)
{
    if (mHoldDropAt > 0.0 && LLFrameTimer::getElapsedSeconds() >= mHoldDropAt)
    {
        dropHold(); // no new weather came in the linger: the shaders may unload now
    }
    if (!mHasWeather || mSource.isNull())
    {
        return;
    }
    mSinceCheck += llclamp(dt, 0.f, 1.f);
    if (mSinceCheck < 1.f)
    {
        return;
    }
    // Gone: not in the object list (detached, deleted, out of reach) and RLVa holds no restriction for it. A few
    // seconds' grace covers a teleport or region crossing, where an attachment can be missing for a moment.
    constexpr F32 GONE_GRACE_S = 5.f;
    const bool present = gObjectList.findObject(mSource) != nullptr || gRlvHandler.hasBehaviour(mSource);
    mSourceGone = present ? 0.f : mSourceGone + mSinceCheck;
    mSinceCheck = 0.f;
    if (mSourceGone >= GONE_GRACE_S)
    {
        LL_INFOS("FSWeather") << "FSWeatherScript: the object that set the weather is gone; cleared" << LL_ENDL;
        mHasWeather = false;
        mSource.setNull();
        release();
    }
}

void FSWeatherScript::clearByUser()
{
    if (mRestricted || !mHasWeather)
    {
        return;
    }
    LL_INFOS("FSWeather") << "FSWeatherScript: cleared by the user" << LL_ENDL;
    mHasWeather = false;
    mSource.setNull();
    release();
}

void FSWeatherScript::onRestricted(bool restricted)
{
    if (mRestricted == restricted)
    {
        return;
    }
    mRestricted = restricted;
    if (!restricted)
    {
        // the last lock went (released, or its object gone): the user's own weather comes back
        mHasWeather = false;
        release();
    }
    else if (mHasWeather)
    {
        apply(); // held now: shows even with the user's weather off
    }
}

std::string FSWeatherScript::reply() const
{
    return mHasWeather ? formatWeatherCommand(mWeather) : std::string("clear");
}

void FSWeatherScript::onHoldLoadFailed()
{
    LL_WARNS("FSWeather") << "FSWeatherScript: the weather shaders failed to load for an RLVa weather; it is no longer held this session" << LL_ENDL;
    mHoldFailed = true;
    if (mHoldDropAt > 0.0)
    {
        dropHold(); // lingering after a release: nothing set to keep
        return;
    }
    if (FSWeather::instance().hold())
    {
        FSWeather::instance().setHold(false); // the override stays: it still shows while the user's weather is on
    }
}

void FSWeatherScript::apply()
{
    LLSD s;
    if (mWeather.kind == ScriptWeather::OFF)
    {
        s["off"] = true; // the shaders stay loaded, nothing falls; with fog, the fog alone shows (FSWeather::setOverride)
    }
    else
    {
        s["precipitation"] = mWeather.kind == ScriptWeather::SNOW      ? "snow"
                             : mWeather.kind == ScriptWeather::DUST    ? "dust"
                             : mWeather.kind == ScriptWeather::SLEET   ? "sleet"
                             : mWeather.kind == ScriptWeather::HAIL    ? "hail"
                             : mWeather.kind == ScriptWeather::DRIZZLE ? "drizzle"
                                                                       : "rain";
        s["amount"] = mWeather.amount;
    }
    s["fog"] = mWeather.fog; // no fog word: none, not the user's
    if (mWeather.has_wind)
    {
        s["wind_min"] = mWeather.wind_min;
        s["wind_max"] = mWeather.wind_max;
    }
    if (mWeather.has_from)
    {
        s["wind_from"] = mWeather.from;
    }
    s["thunder"] = mWeather.thunder > 0; // no thunder word: none, not the user's
    if (mWeather.thunder > 0)
    {
        s["strikes"] = thunderStrikes(mWeather.thunder);
    }
    // Weather: the tint, the fall's motion and the northern lights, only when the script names them (the user's own
    // otherwise)
    if (mWeather.tint >= 0)
    {
        LLSD tint = LLSD::emptyArray();
        tint.append(((mWeather.tint >> 16) & 0xff) / 255.0);
        tint.append(((mWeather.tint >> 8) & 0xff) / 255.0);
        tint.append((mWeather.tint & 0xff) / 255.0);
        s["tint"] = tint;
    }
    if (mWeather.tint_strength >= 0)
    {
        s["tint_strength"] = llclamp(mWeather.tint_strength, 0, 100) / 100.0;
    }
    if (mWeather.fall_speed >= 0)
    {
        s["fall_speed"] = mWeather.fall_speed / 100.0;
    }
    if (mWeather.flutter >= 0)
    {
        s["flutter"] = llclamp(mWeather.flutter, 0, 100) / 100.0;
    }
    if (mWeather.northern_lights >= 0)
    {
        s["northern_lights"] = llclamp(mWeather.northern_lights, 0, 100) / 100.0;
    }
    // Weather: the lying cover and the puddles held at the script's level
    if (mWeather.snow_depth >= 0)
    {
        s["snow_depth"] = llclamp(mWeather.snow_depth, 0, 100) / 100.0;
    }
    if (mWeather.puddles >= 0)
    {
        s["puddles"] = llclamp(mWeather.puddles, 0, 100) / 100.0;
    }
    // Weather: the fog and dust haze's colour
    if (mWeather.fog_tint >= 0)
    {
        LLSD fog_tint = LLSD::emptyArray();
        fog_tint.append(((mWeather.fog_tint >> 16) & 0xff) / 255.0);
        fog_tint.append(((mWeather.fog_tint >> 8) & 0xff) / 255.0);
        fog_tint.append((mWeather.fog_tint & 0xff) / 255.0);
        s["fog_tint"] = fog_tint;
        s["fog_tint_strength"] = llclamp(mWeather.fog_tint_strength, 0, 100) / 100.0;
    }
    FSWeather& weather = FSWeather::instance();
    if (logNow())
    {
        LL_INFOS("FSWeather") << "FSWeatherScript: RLVa sets " << s << (mRestricted ? " (held)" : "") << LL_ENDL;
    }
    mHoldDropAt = 0.0; // a new weather during a linger keeps the hold it had
    weather.setOverride(s);
    const bool hold = mRestricted && !mHoldFailed;
    if (weather.hold() != hold)
    {
        weather.setHold(hold);
    }
    mApplied = true;
}

void FSWeatherScript::release()
{
    if (!mApplied || mHoldDropAt > 0.0)
    {
        return;
    }
    FSWeather& weather = FSWeather::instance();
    // The hold alone keeps the weather shaders loaded (the user's weather off and not kept ready): dropping it now
    // unloads them, and a script that sets a weather again a moment later loads them again, a stall each time. Show
    // nothing instead (the user's weather is off, so nothing is what shows without the override) and drop the hold
    // only if no new weather comes within a few seconds.
    if (weather.hold() && !gSavedSettings.getBOOL("FSWeatherEnabled") && !gSavedSettings.getBOOL("FSWeatherKeepReady"))
    {
        constexpr F64 HOLD_LINGER_S = 3.0;
        LLSD off;
        off["off"] = true;
        weather.setOverride(off);
        mHoldDropAt = LLFrameTimer::getElapsedSeconds() + HOLD_LINGER_S;
        return;
    }
    dropHold();
}

void FSWeatherScript::dropHold()
{
    if (logNow())
    {
        LL_INFOS("FSWeather") << "FSWeatherScript: released" << LL_ENDL;
    }
    mHoldDropAt = 0.0;
    FSWeather& weather = FSWeather::instance();
    weather.clearOverride();
    if (weather.hold())
    {
        weather.setHold(false);
    }
    mApplied = false;
}
