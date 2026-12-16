/**
 * @file fsfloaterweather.cpp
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

#include "llviewerprecompiledheaders.h"

#include "fsfloaterweather.h"

#include "fsweather.h"
#include "fsweatherscript.h"
#include "llbutton.h"
#include "llrender.h"
#include "llviewercontrol.h"
#include "llsliderctrl.h"

// Weather
FSFloaterWeather::FSFloaterWeather(const LLSD& key)
:   LLFloater(key)
{
}

bool FSFloaterWeather::postBuild()
{
    // Dragging the lull above the gust (or the gust below the lull) pulls the other one along
    getChild<LLSliderCtrl>("wind_min_slider")->setCommitCallback([](LLUICtrl* ctrl, const LLSD&)
    {
        F32 value = (F32)ctrl->getValue().asReal();
        if (value > gSavedSettings.getF32("FSWeatherWindMax"))
        {
            gSavedSettings.setF32("FSWeatherWindMax", value);
        }
    });
    getChild<LLSliderCtrl>("wind_max_slider")->setCommitCallback([](LLUICtrl* ctrl, const LLSD&)
    {
        F32 value = (F32)ctrl->getValue().asReal();
        if (value < gSavedSettings.getF32("FSWeatherWindMin"))
        {
            gSavedSettings.setF32("FSWeatherWindMin", value);
        }
    });

    mSimText = getChildView("weather_sim_text");
    mSimClear = getChild<LLButton>("weather_sim_clear_btn");
    mSimClear->setCommitCallback([](LLUICtrl*, const LLSD&) { FSWeatherScript::instance().clearByUser(); });

    mWindFrom = getChild<LLUICtrl>("wind_from_slider");
    mStrikes = getChild<LLUICtrl>("strikes_slider");
    mThunderShake = getChild<LLUICtrl>("thunder_shake_check");
    mPuddles = getChild<LLUICtrl>("puddles_check");
    mPuddleTrails = getChild<LLUICtrl>("puddle_trails_check");
    mPuddleIce = getChild<LLUICtrl>("puddle_ice_check");
    mSnowTrails = getChild<LLUICtrl>("snow_trails_check");
    mDeepSnow = getChild<LLUICtrl>("deep_snow_check");
    mDeepSnowRange = getChild<LLUICtrl>("deep_snow_range_slider");
    mDeepSnowCarve = getChild<LLUICtrl>("deep_snow_carve_check");
    mFlakeSize = getChild<LLUICtrl>("flake_size_slider");
    mSnowDensity = getChild<LLUICtrl>("snow_density_slider");
    mNorthernLightsStrength = getChild<LLUICtrl>("northern_lights_strength_slider");
    mDebrisAmount = getChild<LLUICtrl>("debris_amount_slider");

    // Ground buttons: at once, the weather itself unchanged (they do nothing while the weather is not showing)
    mFillSnow = getChild<LLButton>("fill_snow_btn");
    mFillSnow->setCommitCallback([](LLUICtrl*, const LLSD&) { FSWeather::instance().fillSnowNow(); });
    mClearSnow = getChild<LLButton>("clear_snow_btn");
    mClearSnow->setCommitCallback([](LLUICtrl*, const LLSD&) { FSWeather::instance().clearSnowNow(); });
    mFillPuddles = getChild<LLButton>("fill_puddles_btn");
    mFillPuddles->setCommitCallback([](LLUICtrl*, const LLSD&) { FSWeather::instance().fillPuddlesNow(); });
    mClearPuddles = getChild<LLButton>("clear_puddles_btn");
    mClearPuddles->setCommitCallback([](LLUICtrl*, const LLSD&) { FSWeather::instance().clearPuddlesNow(); });

    updateEnables();
    return true;
}

void FSFloaterWeather::draw()
{
    updateEnables();
    LLFloater::draw();
}

void FSFloaterWeather::updateEnables()
{
    // a script's weather, held or not: the notice, and Clear to give the user's own weather back
    const bool script_weather = FSWeatherScript::instanceExists() && FSWeatherScript::instance().hasWeather();
    FSWeather& weather = FSWeather::instance();
    mSimText->setVisible(script_weather || weather.hold());
    mSimClear->setVisible(script_weather);
    mSimClear->setEnabled(script_weather && !FSWeatherScript::instance().held());

    static LLCachedControl<bool> follow_region(gSavedSettings, "FSWeatherWindFollowRegion", true);
    static LLCachedControl<bool> thunder(gSavedSettings, "FSWeatherThunder", false);
    static LLCachedControl<bool> wet_ground(gSavedSettings, "FSWeatherWetGround", true);
    static LLCachedControl<bool> puddles(gSavedSettings, "FSWeatherPuddles", true);
    static LLCachedControl<bool> lying_snow(gSavedSettings, "FSWeatherLyingSnow", true);
    static LLCachedControl<bool> deep_snow(gSavedSettings, "FSWeatherDeepSnow", true);
    static LLCachedControl<bool> snow_trails(gSavedSettings, "FSWeatherSnowTrails", true);
    static LLCachedControl<U32> precipitation(gSavedSettings, "FSWeatherPrecipitation", 0);

    mWindFrom->setEnabled(!follow_region);
    mStrikes->setEnabled(thunder);
    mThunderShake->setEnabled(thunder);
    mPuddles->setEnabled(wet_ground);
    mPuddleTrails->setEnabled(wet_ground && puddles);
    mPuddleIce->setEnabled(wet_ground && puddles);
    mSnowTrails->setEnabled(lying_snow);
    const bool deep = lying_snow && LLRender::sGBufferNormHDR; // the deep layer needs the HDR G-buffer
    mDeepSnow->setEnabled(deep);
    mDeepSnowRange->setEnabled(deep && deep_snow);
    mDeepSnowCarve->setEnabled(deep && deep_snow && snow_trails); // carves the footprints into the deep snow
    const bool snow = precipitation == 1; // the user's own kind: the snowflake settings only act in snow
    mFlakeSize->setEnabled(snow);
    mSnowDensity->setEnabled(snow);
    static LLCachedControl<U32> northern_lights(gSavedSettings, "FSWeatherNorthernLights", 0);
    static LLCachedControl<bool> debris(gSavedSettings, "FSWeatherDebris", false);
    mNorthernLightsStrength->setEnabled(northern_lights != 0);
    mDebrisAmount->setEnabled(debris);

    // the ground actions act only while the weather shows (FSWeather::active)
    const bool active = weather.active();
    mFillSnow->setEnabled(active && lying_snow);
    mClearSnow->setEnabled(active && lying_snow);
    mFillPuddles->setEnabled(active && wet_ground);
    mClearPuddles->setEnabled(active && wet_ground);
}
