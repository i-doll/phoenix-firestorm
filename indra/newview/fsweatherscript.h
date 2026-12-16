/**
 * @file fsweatherscript.h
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

#ifndef FS_WEATHERSCRIPT_H
#define FS_WEATHERSCRIPT_H

#include "llsingleton.h"
#include "lluuid.h"
#include "fsweathermath.h"

#include <string>

// Weather set by scripts through RLVa, so RLVa's own consent rules (RestrainedLove on, relays, @setweather locks)
// decide who may set it (handlers in rlvhandler.cpp):
//  - @setweather:<words>=force sets it, with the words of fsweather::parseWeatherCommand ("snow 60 wind 40 70",
//    ';' or '/' may stand for spaces); @setweather:clear=force gives the user's own weather back.
//    Ground actions, done at once without changing the weather: @setweather:clearsnow=force (no lying snow or sand,
//    deep snow or prints), fillsnow (the lying snow full, the lee bare), fillpuddles (the ground soaked, puddles full),
//    clearpuddles (the ground dry). They act on the weather showing: with none showing there is nothing to change.
//    The kinds are rain, snow, dust (a sandstorm), sleet, hail, drizzle and off. "fog <0-100>" adds fog to any of them;
//    without it there is no fog. "off fog 60" is fog alone, nothing falling. "thunder <1-3>" works with rain, dust
//    and hail. "tint <r> <g> <b>" (0-255 each) or "tint #rrggbb" colours what falls (and the ground's cover and
//    puddles a little), "tintstrength <0-100>" says how much (full when a tint is named without it), "fallspeed
//    <25-400>" is the percent of the natural fall speed and "flutter <0-100>" a side to side flutter; each one left out
//    is the user's own. "look <normal|blood|ash|acid|autumn>" is shorthand for a tint, strength, fall speed and
//    flutter (fsweather::tintPreset). "fogtint" and "fogtintstrength" do the same for the fog and dust haze's colour.
//    "northernlights <0-100>" shows the northern lights at night at that
//    share of the default strength whatever the weather (0 none); without it the user's own setting.
//    "snowdepth <0-100>" holds the lying snow (or sand) at that percent of a full cover, and "puddles <0-100>" the
//    ground's wetness and puddles at that percent of full, while the weather stays set, whatever falls; the level
//    moves there over a few seconds. Without them the weather builds and melts them as usual.
//    While nothing holds @setweather=n, the set weather shows only while the user's own weather is on. It goes
//    when the object that set it is gone, or when the user presses "Clear" in the weather floater.
//  - @setweather=n: while any object holds it, the set weather shows (and loads) even with the user's weather off,
//    and the weather floater is closed and locked. Once released, the user's own weather comes back.
//  - @getweather=<channel> replies with the set weather's words, or "clear".
// Works whenever RLVa is on. Runtime only, nothing is saved.
class FSWeatherScript : public LLSingleton<FSWeatherScript>
{
    LLSINGLETON_EMPTY_CTOR(FSWeatherScript);

public:
    enum class Result { Done, BadOption };
    // @setweather:<option>=force from the object id_object (null when it came from no object)
    Result force(const std::string& option, const LLUUID& id_object);
    void onRestricted(bool restricted);             // @setweather=n held by any object, or not any more
    std::string reply() const;                      // @getweather
    void onHoldLoadFailed(); // the shader load our hold asked for failed: drop the hold, and hold no more this session
    // Once a frame (FSViewerDisplay::updateWeather): a set weather goes once the object that set it has been gone
    // for a few seconds (detached, deleted or out of reach, and no longer known to RLVa). Checks once a second.
    void idle(F32 dt);
    bool hasWeather() const { return mHasWeather; } // a script's weather is set (the weather floater's notice)
    bool held() const { return mRestricted; }       // an object holds @setweather=n
    // The weather floater's "Clear" button: the user's own weather comes back. Does nothing while held.
    void clearByUser();

private:
    void apply();
    void release();
    void dropHold(); // clear our override and hold now (also the end of a linger, see mHoldDropAt)
    bool logNow();   // a change may be logged: at most one line every 10 s, so a script sending commands fast fills no log

    fsweather::ScriptWeather mWeather;
    LLUUID mSource;            // the object that set mWeather (null: none to watch)
    F32 mSinceCheck = 0.f;     // seconds since idle() last looked for mSource
    F32 mSourceGone = 0.f;     // seconds mSource has been missing
    bool mHasWeather = false;  // a weather was set and not cleared
    bool mRestricted = false;  // an object holds @setweather=n
    bool mApplied = false;     // our override (and maybe hold) is set on FSWeather
    bool mHoldFailed = false;  // the weather shaders failed to load for a hold: the set weather only shows with the user's weather on
    // Released while the hold alone kept the weather shaders loaded: nothing shows, but the hold stays a few seconds,
    // so a script flipping clear and set does not unload and reload the shaders on every command (0: no linger)
    F64 mHoldDropAt = 0.0;
    F64 mLastLog = -1.0e9;     // when logNow() last allowed a line
    U32 mUnlogged = 0;         // changes not logged since then
};

#endif // FS_WEATHERSCRIPT_H
