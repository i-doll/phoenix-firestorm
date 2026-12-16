/**
 * @file fsfloaterweather.h
 * @brief Small window for the local rain and snow weather settings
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
 */

#ifndef FS_FLOATERWEATHER_H
#define FS_FLOATERWEATHER_H

#include "llfloater.h"

class LLButton;
class LLUICtrl;

// Weather. The controls are bound to the FSWeather* settings in the XUI. This keeps the lull at or below the gust,
// runs the ground buttons, and greys what does not apply: the compass while following the region wind, controls
// whose parent option is off, the snowflake controls outside snow, and the ground buttons while the weather is not
// showing. The enable states are refreshed every draw, so a setting changed elsewhere (the Experimental tab, Debug
// Settings, an RLV script) shows at once.
class FSFloaterWeather : public LLFloater
{
public:
    FSFloaterWeather(const LLSD& key);

    bool postBuild() override;
    void draw() override;

private:
    void updateEnables();

    LLView* mSimText = nullptr; // "An RLV script set the weather", shown while a script's weather is set or held
    LLButton* mSimClear = nullptr; // "Clear": the user's own weather back (FSWeatherScript::clearByUser)
    LLUICtrl* mWindFrom = nullptr;
    LLUICtrl* mStrikes = nullptr;
    LLUICtrl* mThunderShake = nullptr;
    LLUICtrl* mPuddles = nullptr;
    LLUICtrl* mPuddleTrails = nullptr;
    LLUICtrl* mPuddleIce = nullptr; // FSWeatherPuddleIce
    LLUICtrl* mSnowTrails = nullptr;
    LLUICtrl* mDeepSnow = nullptr;
    LLUICtrl* mDeepSnowRange = nullptr;
    LLUICtrl* mDeepSnowCarve = nullptr;
    LLUICtrl* mFlakeSize = nullptr;
    LLUICtrl* mSnowDensity = nullptr;
    LLUICtrl* mNorthernLightsStrength = nullptr; // FSWeatherNorthernLightsStrength, greyed with the northern lights off
    LLUICtrl* mDebrisAmount = nullptr;           // FSWeatherDebrisAmount, greyed with the debris off
    LLButton* mFillSnow = nullptr;
    LLButton* mClearSnow = nullptr;
    LLButton* mFillPuddles = nullptr;
    LLButton* mClearPuddles = nullptr;
};

#endif // FS_FLOATERWEATHER_H
