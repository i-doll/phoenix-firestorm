/**
 * @file fsweather.cpp
 * @brief Weather: per-frame rain/snow state (settings, wind)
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

#include "fsweather.h"

#include "fsshelter.h"
#include "fsavatarweather.h" // Weather: "Fill snow now"
#include "fssnowmemory.h" // Weather: "Fill snow now"
#include "fssnowtrails.h" // Weather: "Clear snow now" forgets the prints
#include "fsthunder.h" // Weather: the flash's roof test wants the roof map
#include "fsrender/environment/fswaterripples.h"
#include "llagent.h"
#include "llcharacter.h"
#include "llenvironment.h"
#include "llviewercamera.h"
#include "llviewercontrol.h"
#include "llviewerregion.h"
#include "llvoavatar.h"
#include "llwind.h"
#include "pipeline.h"
#include "v3color.h"

#include <algorithm>
#include <cmath>
#include <sstream>

extern U32 gFrameCount;

extern bool gCubeSnapshot;
extern bool gSnapshot; // Weather: the snapshot diagnostic

bool FSWeather::active() const
{
    return showing() && LLPipeline::sRenderDeferred && !gCubeSnapshot;
}

bool FSWeather::showing() const
{
    static LLCachedControl<bool> enabled(gSavedSettings, "FSWeatherEnabled", false);
    static LLCachedControl<bool> keep_ready(gSavedSettings, "FSWeatherKeepReady", true);
    return fsweather::weatherGates(enabled, keep_ready, mHold, mOverride.off).showing;
}

bool FSWeather::refreshLoaded()
{
    // the settings' own values: this runs from their change listeners, which a cached control may not have seen yet
    const bool loaded = fsweather::weatherGates(gSavedSettings.getBOOL("FSWeatherEnabled"), gSavedSettings.getBOOL("FSWeatherKeepReady"),
                                                mHold, mOverride.off).loaded;
    if (loaded == mLoaded)
    {
        return false;
    }
    mLoaded = loaded;
    LL_INFOS("FSWeather") << "Weather shaders " << (loaded ? "loaded" : "unloaded") << " (hold " << mHold << ")" << LL_ENDL;
    return true;
}

void FSWeather::setHold(bool hold)
{
    mHold = hold;
    if (refreshLoaded())
    {
        if (hold)
        {
            fs_note_weather_hold_reload(); // a failed load then drops the hold, not the user's shader settings
        }
        handleSetShaderChanged(LLSD(true));
    }
}

bool FSWeather::thunder() const
{
    static LLCachedControl<bool> thunder_on(gSavedSettings, "FSWeatherThunder", false);
    return mOverride.has_thunder ? mOverride.thunder : (bool)thunder_on;
}

F32 FSWeather::thunderStrikes() const
{
    static LLCachedControl<F32> strikes(gSavedSettings, "FSWeatherThunderStrikes", 0.5f);
    return llclamp(mOverride.has_strikes ? mOverride.strikes : (F32)strikes, 0.f, 1.f);
}

// Weather: in F64 until wrapped, as agent space moves with the agent's region
LLVector2 FSWeather::rainOffset() const
{
    constexpr F64 PERIOD = 768.0; // metres: 128 cells of 6 m, 384 of 2 m, 1536 of 0.5 m
    const LLVector3d origin = gAgent.getPosGlobalFromAgent(LLVector3::zero);
    return LLVector2((F32)fmod(origin.mdV[VX], PERIOD), (F32)fmod(origin.mdV[VY], PERIOD));
}

// Weather: fog. The agent region's global origin less the wind's drift of the fog, both wrapped at the pattern's period.
LLVector2 FSWeather::fogOffset() const
{
    constexpr F64 PERIOD = 768.0; // FS_FOG_PERIOD in fsWeatherHazeF.glsl
    const LLVector3d origin = gAgent.getPosGlobalFromAgent(LLVector3::zero);
    F64 x = fmod(origin.mdV[VX] - (F64)mFogDrift.mV[VX], PERIOD);
    F64 y = fmod(origin.mdV[VY] - (F64)mFogDrift.mV[VY], PERIOD);
    if (x < 0.0) x += PERIOD;
    if (y < 0.0) y += PERIOD;
    return LLVector2((F32)x, (F32)y);
}

F32 FSWeather::lyingAmount() const
{
    switch (mKind)
    {
    case Kind::Snow: return mAmount;
    case Kind::Dust: return mAmount * fsweather::DUST_BUILD_SHARE;
    case Kind::Sleet: return mAmount; // up to its thin cap (lyingCap)
    case Kind::Hail: return mAmount > 0.f ? llmin(0.5f + mAmount, 1.f) : 0.f; // pellets pile up quickly, thinly
    default: return 0.f;
    }
}

// Weather: each kind's share of the amount where it wets, rings, sounds and splashes
F32 FSWeather::wetAmount() const
{
    switch (mKind)
    {
    case Kind::Rain: return mAmount;
    case Kind::Drizzle: return 0.4f * mAmount; // wets slowly, few puddles
    case Kind::Sleet: return 0.7f * mAmount;
    case Kind::Hail: return 0.25f * mAmount; // the pellets melt
    default: return 0.f;
    }
}

F32 FSWeather::ringAmount() const
{
    switch (mKind)
    {
    case Kind::Rain: return mAmount;
    case Kind::Drizzle: return 0.2f * mAmount; // faint rings only
    case Kind::Sleet: return 0.6f * mAmount;
    case Kind::Hail: return 0.5f * mAmount;
    default: return 0.f;
    }
}

F32 FSWeather::soundRain() const
{
    switch (mKind)
    {
    case Kind::Rain: return mAmount;
    case Kind::Drizzle: return 0.3f * mAmount; // the light loop, quieter
    case Kind::Sleet: return 0.8f * mAmount;
    // Hook: hail has no recording of its own in app_settings/weather_sounds; it plays the rain loops quietly until
    // one is added (a hail loop would start in FSWeatherSound::update where the rain loops do).
    case Kind::Hail: return 0.5f * mAmount;
    default: return 0.f;
    }
}

F32 FSWeather::splashAmount() const
{
    switch (mKind)
    {
    case Kind::Rain: return mAmount;
    case Kind::Sleet: return 0.7f * mAmount;
    case Kind::Hail: return mAmount; // each spot one pellet bouncing (fsPrecipitationV.glsl)
    default: return 0.f; // drizzle's drops are too fine to splash
    }
}

F32 FSWeather::avatarSnowAmount() const
{
    return (mKind == Kind::Snow || mKind == Kind::Dust) ? lyingAmount() : 0.f;
}

F32 FSWeather::lyingCap() const
{
    switch (mKind)
    {
    case Kind::Sleet: return 0.1f + 0.2f * mAmount; // light slush
    case Kind::Hail: return 0.15f + 0.2f * mAmount; // a thin white cover
    default: return 1.f;
    }
}

bool FSWeather::meltsFast() const
{
    return (active() && rain() && mAmount > 0.f) || mSlush;
}

// Weather: ground actions. The general level full and the memory's cells start over from it, the prints kept, the
// avatars out in the open full too.
void FSWeather::fillSnowNow()
{
    if (!active())
    {
        return;
    }
    fsweather::fillSnow(mSnowLevel);
    if (gathers())
    {
        mSand = dust() ? 1.f : 0.f; // filled with what falls; in rain the cover keeps its material
        mSlush = false; // a full cover is snow's or sand's, whatever kind laid it
    }
    FSSnowMemory::instance().clearCells();
    FSAvatarWeather::instance().fillSnow();
}

// No cover: the level and the memory's cells 0 (deep snow stands on them, so it goes too), the prints forgotten.
// What falls builds a fresh cover from bare ground.
void FSWeather::clearSnowNow()
{
    if (!active())
    {
        return;
    }
    mSnowLevel = 0.f;
    mSlush = false;
    FSSnowMemory::instance().clearCells(); // new cells start at the general level, now 0
    FSSnowTrails::instance().clear();
}

void FSWeather::fillPuddlesNow()
{
    if (!active())
    {
        return;
    }
    mGround.wet = 1.f;
    mGround.puddle = 1.f;
}

void FSWeather::clearPuddlesNow()
{
    if (!active())
    {
        return;
    }
    mGround = fsweather::GroundState();
}

F32 FSWeather::meltRate() const
{
    F32 sun = 0.f;
    LLEnvironment& env = LLEnvironment::instance();
    if (env.getIsSunUp())
    {
        sun = llclamp(env.getSunDirection().mV[VZ] * 2.f, 0.f, 1.f); // full from 30 degrees up
    }
    return fsweather::snowMeltRate(meltsFast(), sun, mSand, mWind.velocity.length());
}

bool FSWeather::rainbow() const
{
    static LLCachedControl<bool> v(gSavedSettings, "FSWeatherRainbow", true);
    return v;
}

bool FSWeather::breath() const
{
    static LLCachedControl<bool> v(gSavedSettings, "FSWeatherBreath", true);
    return v;
}

bool FSWeather::lensDrops() const
{
    static LLCachedControl<bool> v(gSavedSettings, "FSWeatherLensDrops", false);
    return v;
}

// Weather: storms push flexible prims harder. The weather's wind to add, set once a frame by FSWeather::update; zero
// while it is off, so the flexible prims take the region's wind as they always did.
namespace
{
    LLVector3 sFlexiWindAdd;
    constexpr F32 FLEXI_WIND_SHARE = 0.6f; // of the weather's wind (up to 18 m/s in a full gale)
    constexpr F32 FLEXI_WIND_CAP = 16.f;   // m/s, the sum's speed: beyond it flexible prims stand straight out
}

LLVector3 fs_weather_flexi_wind(const LLVector3& region_wind)
{
    return fsweather::stormFlexiWind(region_wind, sFlexiWindAdd, FLEXI_WIND_CAP);
}

U32 FSWeather::quality() const
{
    static LLCachedControl<U32> quality(gSavedSettings, "FSWeatherQuality", 2);
    return std::min<U32>(quality, 2);
}

void FSWeather::setOverride(const LLSD& state)
{
    // parsed once here: showing() asks every frame, many times, and update() reads the rest every frame
    mOverride = Override();
    if (!state.isMap())
    {
        return; // as before: a non-map sets no key
    }
    mOverride.valid = true;
    mOverride.off = state["off"].asBoolean();
    mOverride.has_precipitation = state.has("precipitation");
    if (mOverride.has_precipitation)
    {
        const std::string what = state["precipitation"].asString();
        mOverride.kind = what == "snow"      ? Kind::Snow
                         : what == "dust"    ? Kind::Dust
                         : what == "sleet"   ? Kind::Sleet
                         : what == "hail"    ? Kind::Hail
                         : what == "drizzle" ? Kind::Drizzle
                                             : Kind::Rain;
    }
    mOverride.has_fog = state.has("fog");
    mOverride.fog = mOverride.has_fog ? llclamp((F32)state["fog"].asReal(), 0.f, 1.f) : 0.f;
    mOverride.has_amount = state.has("amount");
    mOverride.amount = mOverride.has_amount ? (F32)state["amount"].asReal() : 0.f;
    if (mOverride.off)
    {
        // Off: nothing falls, whether or not the weather shows. Without a lock the weather still shows while the
        // user's is on, so the user's own kind and amount must not come back through it (nor its cold-weather
        // breath): the kind is rain at amount 0.
        mOverride.has_amount = true;
        mOverride.amount = 0.f;
        mOverride.has_precipitation = true;
        mOverride.kind = Kind::Rain;
        // off with fog: the fog alone shows, even while a lock holds it
        mOverride.off = !(mOverride.fog > 0.f);
    }
    mOverride.has_wind_min = state.has("wind_min");
    mOverride.wind_min = mOverride.has_wind_min ? (F32)state["wind_min"].asReal() : 0.f;
    mOverride.has_wind_max = state.has("wind_max");
    mOverride.wind_max = mOverride.has_wind_max ? (F32)state["wind_max"].asReal() : 0.f;
    mOverride.has_wind_from = state.has("wind_from");
    mOverride.wind_from = mOverride.has_wind_from ? (F32)state["wind_from"].asReal() : 0.f;
    mOverride.has_thunder = state.has("thunder");
    mOverride.thunder = mOverride.has_thunder && state["thunder"].asBoolean();
    mOverride.has_strikes = state.has("strikes");
    mOverride.strikes = mOverride.has_strikes ? (F32)state["strikes"].asReal() : 0.f;
    // Weather: the tint, the fall's motion and the northern lights (each the user's own where the script names none)
    const LLSD& tint = state["tint"];
    mOverride.has_tint = tint.isArray() && tint.size() == 3;
    if (mOverride.has_tint)
    {
        mOverride.tint.set((F32)tint[0].asReal(), (F32)tint[1].asReal(), (F32)tint[2].asReal());
    }
    mOverride.has_tint_strength = state.has("tint_strength");
    mOverride.tint_strength = mOverride.has_tint_strength ? (F32)state["tint_strength"].asReal() : 0.f;
    mOverride.has_fall_speed = state.has("fall_speed");
    mOverride.fall_speed = mOverride.has_fall_speed ? (F32)state["fall_speed"].asReal() : 1.f;
    mOverride.has_flutter = state.has("flutter");
    mOverride.flutter = mOverride.has_flutter ? (F32)state["flutter"].asReal() : 0.f;
    // Weather: the fog and dust haze's colour (renderHaze)
    const LLSD& fog_tint = state["fog_tint"];
    mOverride.has_fog_tint = fog_tint.isArray() && fog_tint.size() == 3;
    if (mOverride.has_fog_tint)
    {
        mOverride.fog_tint.set(llclamp((F32)fog_tint[0].asReal(), 0.f, 1.f), llclamp((F32)fog_tint[1].asReal(), 0.f, 1.f),
                               llclamp((F32)fog_tint[2].asReal(), 0.f, 1.f));
    }
    mOverride.fog_tint_strength = mOverride.has_fog_tint ? llclamp((F32)state["fog_tint_strength"].asReal(), 0.f, 1.f) : 0.f;
    mOverride.has_northern_lights = state.has("northern_lights");
    mOverride.northern_lights = mOverride.has_northern_lights ? llclamp((F32)state["northern_lights"].asReal(), 0.f, 1.f) : 0.f;
    // Weather: the lying cover and the puddles held at the script's level (holdSnow, holdPuddles)
    mOverride.has_snow_depth = state.has("snow_depth");
    mOverride.snow_depth = mOverride.has_snow_depth ? llclamp((F32)state["snow_depth"].asReal(), 0.f, 1.f) : 0.f;
    mOverride.has_puddles = state.has("puddles");
    mOverride.puddles = mOverride.has_puddles ? llclamp((F32)state["puddles"].asReal(), 0.f, 1.f) : 0.f;
}

// Weather: "snowdepth". The cover moves to the held level at a full cover in HOLD_SNOW_S, then stays. On the way the
// memory's cells start over from the general level each frame (drifts and lee kept by their share); once there they
// hold (FSSnowMemory passes no time while snowLevelHeld).
void FSWeather::holdSnow(F32 dt)
{
    constexpr F32 HOLD_SNOW_S = 4.f;
    if (!(dt > 0.f) || mSnowLevel == mOverride.snow_depth)
    {
        return;
    }
    const F32 step = llmin(dt, 1.f) / HOLD_SNOW_S;
    const F32 d = mOverride.snow_depth - mSnowLevel;
    if (d > 0.f && mSnowLevel <= 0.001f)
    {
        mSand = dust() ? 1.f : 0.f; // a cover from bare ground is sand in a sandstorm, else snow
        mSlush = false;
    }
    mSnowLevel = llabs(d) <= step ? mOverride.snow_depth : mSnowLevel + (d > 0.f ? step : -step);
    FSSnowMemory::instance().clearCells();
}

// Weather: "puddles". The ground's wetness and the puddles ease to the held level in a couple of seconds; ice still
// follows the cold.
void FSWeather::holdPuddles(F32 dt)
{
    constexpr F32 HOLD_PUDDLE_TAU = 1.5f;
    if (!(dt > 0.f))
    {
        return;
    }
    const F32 k = 1.f - expf(-llmin(dt, 1.f) / HOLD_PUDDLE_TAU);
    mGround.wet += (mOverride.puddles - mGround.wet) * k;
    mGround.puddle += (mOverride.puddles - mGround.puddle) * k;
}

// Weather: the tint and the fall's motion. Ideas from i-doll's weather work (https://github.com/i-doll/phoenix-firestorm,
// feat/weather), done our own way.
void FSWeather::updateTint()
{
    static LLCachedControl<LLColor3> tint(gSavedSettings, "FSWeatherTint", LLColor3::white);
    static LLCachedControl<F32> strength(gSavedSettings, "FSWeatherTintStrength", 0.f);
    static LLCachedControl<F32> fall_speed(gSavedSettings, "FSWeatherFallSpeed", 1.f);
    static LLCachedControl<F32> flutter(gSavedSettings, "FSWeatherFlutter", 0.f);
    const LLColor3 user_tint = tint;
    const LLVector3 colour = mOverride.has_tint ? mOverride.tint : LLVector3(user_tint.mV[0], user_tint.mV[1], user_tint.mV[2]);
    mTint = fsweather::weatherTint(colour, mOverride.has_tint_strength ? mOverride.tint_strength : (F32)strength,
                                   mOverride.has_fall_speed ? mOverride.fall_speed : (F32)fall_speed,
                                   mOverride.has_flutter ? mOverride.flutter : (F32)flutter);
}

// Weather: northern lights. Ideas from i-doll's weather work (https://github.com/i-doll/phoenix-firestorm, feat/weather).
U32 FSWeather::northernLightsMode() const
{
    if (mOverride.has_northern_lights)
    {
        return mOverride.northern_lights > 0.f ? 2U : 0U;
    }
    static LLCachedControl<U32> v(gSavedSettings, "FSWeatherNorthernLights", 0);
    return v <= 2U ? (U32)v : 0U;
}

F32 FSWeather::northernLightsUserStrength() const
{
    if (mOverride.has_northern_lights)
    {
        return mOverride.northern_lights;
    }
    static LLCachedControl<F32> v(gSavedSettings, "FSWeatherNorthernLightsStrength", 1.f);
    return v > 0.f ? llmin((F32)v, 2.f) : 0.f; // NaN takes 0
}

// Weather: debris. Ideas from i-doll's weather work (https://github.com/i-doll/phoenix-firestorm, feat/weather).
bool FSWeather::debris() const
{
    static LLCachedControl<bool> v(gSavedSettings, "FSWeatherDebris", false);
    return v;
}

F32 FSWeather::debrisAmount() const
{
    static LLCachedControl<F32> v(gSavedSettings, "FSWeatherDebrisAmount", 0.5f);
    return v > 0.f ? llmin((F32)v, 1.f) : 0.f; // NaN takes 0
}

const std::vector<FSWeather::NearbyAvatar>& FSWeather::nearbyAvatars() const
{
    if (mNearbyFrame == gFrameCount)
    {
        return mNearby;
    }
    mNearbyFrame = gFrameCount;
    mNearby.clear(); // keeps its capacity: no allocation once it has grown to the crowd
    const LLVector3 camera = LLViewerCamera::getInstance()->getOrigin();
    for (LLCharacter* character : LLCharacter::sInstances)
    {
        LLVOAvatar* av = static_cast<LLVOAvatar*>(character);
        if (!av || av->isDead() || av->isControlAvatar() || av->isUIAvatar() || av->mDrawable.isNull() || !av->getRegion())
        {
            continue;
        }
        const LLVector3 pos = av->getPositionAgent();
        const F32 d2 = dist_vec_squared(pos, camera);
        if (d2 <= NEARBY_AVATAR_RANGE_M * NEARBY_AVATAR_RANGE_M)
        {
            mNearby.push_back({ av, pos, d2 });
        }
    }
    return mNearby;
}

void FSWeather::clearOverride()
{
    mOverride = Override();
}

void FSWeather::update(F32 dt)
{
    FSWaterRipples::idle(); // Weather: the rain rings' maps go when the rain is over, water in view or not
    sActiveThisFrame = active();
    // Weather: weather off dries the ground at once
    if (!sActiveThisFrame)
    {
        mGround = fsweather::GroundState();
        mSnowLevel = 0.f;
        mMist = 0.f; // Weather: fog
        mSlush = false;
        mSinceRain = 1.0e9f; // Weather: rainbow, none after weather that was off
        sFlexiWindAdd.clear(); // Weather: flexible prims take the region's wind alone
    }

    // Weather: "Fill snow now" (testing): fillSnowNow; with the weather off it only resets
    static LLCachedControl<bool> fill(gSavedSettings, "FSWeatherFillSnow", false);
    if (fill)
    {
        fillSnowNow();
        gSavedSettings.setBOOL("FSWeatherFillSnow", false);
    }

    if (!showing()) // an RLV hold shows its override with the user's weather off
    {
        updateShelterWant();
        return;
    }
    static LLCachedControl<U32> precipitation(gSavedSettings, "FSWeatherPrecipitation", 0);
    static LLCachedControl<F32> amount(gSavedSettings, "FSWeatherAmount", 0.2f);
    static LLCachedControl<F32> wind_min(gSavedSettings, "FSWeatherWindMin", 0.1f);
    static LLCachedControl<F32> wind_max(gSavedSettings, "FSWeatherWindMax", 0.35f);
    static LLCachedControl<bool> follow(gSavedSettings, "FSWeatherWindFollowRegion", true);
    static LLCachedControl<F32> wind_from(gSavedSettings, "FSWeatherWindFrom", 270.f);
    static LLCachedControl<F32> fog(gSavedSettings, "FSWeatherFog", 0.f); // Weather: fog
    static LLCachedControl<bool> mist_after_rain(gSavedSettings, "FSWeatherMistAfterRain", true);

    const bool has_override = mOverride.valid;
    // Weather: 0 rain, 1 snow, 2 dust, 3 sleet, 4 hail, 5 drizzle; anything else is rain
    const U32 precipitation_kind = precipitation;
    mKind = precipitation_kind <= 5U ? (Kind)precipitation_kind : Kind::Rain;
    mAmount = amount;
    mFogBase = fog;
    F32 lull = wind_min, gust = wind_max, from = wind_from;
    bool follow_region = follow;
    if (has_override)
    {
        if (mOverride.has_precipitation)
        {
            mKind = mOverride.kind;
        }
        if (mOverride.has_fog) mFogBase = mOverride.fog;
        if (mOverride.has_amount) mAmount = mOverride.amount;
        if (mOverride.has_wind_min) lull = mOverride.wind_min;
        if (mOverride.has_wind_max) gust = mOverride.wind_max;
        if (mOverride.has_wind_from)
        {
            from = mOverride.wind_from;
            follow_region = false; // a script that names a direction means it
        }
    }
    mAmount = llclamp(mAmount, 0.f, 1.f);
    mFogBase = mFogBase > 0.f ? llmin(mFogBase, 1.f) : 0.f; // NaN takes 0
    // A storm (thunder on) rains 20 % harder; every reader of amount() follows, the setting stays. Dust stays as set,
    // and so do the kinds that bring no thunder; hail comes with storms and falls harder in them too.
    mAmount = fsweather::stormBoost(mAmount, thunder(), !(mKind == Kind::Rain || mKind == Kind::Hail), 1.f);
    updateShelterWant(); // with this frame's amount, so the map is drawn the first frame anything falls
    updateTint();

    LLViewerRegion* region = gAgent.getRegion();
    if (follow_region && region)
    {
        const LLVector3 pos = region->getPosRegionFromAgent(LLViewerCamera::getInstance()->getOrigin());
        const LLVector3 v = region->mWind.getVelocity(pos); // +x east, +y north, the way it blows to
        if (v.mV[VX] * v.mV[VX] + v.mV[VY] * v.mV[VY] > 1e-4f)
        {
            mTargetHeading = std::atan2(v.mV[VY], v.mV[VX]);
        }
    }
    else
    {
        const LLVector2 d = fsweather::windDirFromCompass(from);
        mTargetHeading = std::atan2(d.mV[VY], d.mV[VX]);
    }

    // the wind moves once per frame: update() runs once per main frame, never per snapshot tile
    // (FSViewerDisplay::updateWeather)
    const fsweather::WindParams p{ lull, std::max(lull, gust), follow_region };
    fsweather::advanceWind(mWind, p, dt, mTargetHeading);
    // Weather: storms push flexible prims harder, with the wind the rain shows
    static LLCachedControl<bool> storm_wind(gSavedSettings, "FSWeatherStormWind", true);
    if (active() && storm_wind)
    {
        sFlexiWindAdd.set(mWind.velocity.mV[VX] * FLEXI_WIND_SHARE, mWind.velocity.mV[VY] * FLEXI_WIND_SHARE, 0.f);
    }
    else
    {
        sFlexiWindAdd.clear();
    }
    // Weather: ground wetness. Each kind wets at its own share (drizzle slowly, hail as its pellets melt).
    const F32 wet_amount = wetAmount();
    const bool wetting = active() && wet_amount > 0.f;
    // Weather: the rainbow after rain: rain or drizzle, not sleet
    if (active() && (mKind == Kind::Rain || mKind == Kind::Drizzle) && mAmount > 0.f)
    {
        mSinceRain = 0.f;
    }
    else if (dt > 0.f)
    {
        mSinceRain = llmin(mSinceRain + llmin(dt, 1.f), 1.0e9f);
    }
    // Weather: the lying cover builds while snow, dust, sleet or hail falls (sand slower, sleet and hail thin) and
    // melts or blows away after it; sleet's and hail's slush melts at rain's rate
    const bool gathering_now = gathering();
    if (gathering_now)
    {
        mSlush = mKind == Kind::Sleet || mKind == Kind::Hail;
    }
    const F32 level_before = mSnowLevel;
    if (sActiveThisFrame && mOverride.has_snow_depth)
    {
        holdSnow(dt); // Weather: a script's "snowdepth"
    }
    else
    {
        fsweather::advanceSnow(mSnowLevel, dt, gathering_now, meltRate(), lyingAmount(), lyingCap());
    }
    if (gathering_now)
    {
        mSand = fsweather::lyingMaterial(mSand, level_before, mSnowLevel, dust() ? 1.f : 0.f, dt, lyingAmount());
    }
    if (mSnowLevel <= 0.001f && !gathering_now)
    {
        mSlush = false; // melted away
    }
    // Weather: snow melting into puddles. Snow's share of what melted (sand blows away dry) wets the ground.
    const F32 melt = llmax(level_before - mSnowLevel, 0.f) * (1.f - llclamp(mSand, 0.f, 1.f));
    // Weather: ice on puddles. Cold while snow, sleet or hail falls or snow (not sand) lies, unless rain or drizzle
    // falls, which thaws them; with FSWeatherPuddleIce off never cold, so any ice thaws and the puddles dry as before.
    // Ideas from i-doll's weather work (https://github.com/i-doll/phoenix-firestorm, feat/weather).
    const bool raining_warm = active() && (mKind == Kind::Rain || mKind == Kind::Drizzle) && mAmount > 0.f;
    const bool cold_falling = active() && cold() && mAmount > 0.f;
    const bool snow_lies = mSnowLevel > 0.001f && mSand < 0.5f;
    const bool freezing = puddleIce() && active() && !raining_warm && (cold_falling || snow_lies);
    fsweather::advanceGround(mGround, dt, wetting, wet_amount, active() ? melt : 0.f, freezing);
    if (sActiveThisFrame && mOverride.has_puddles)
    {
        holdPuddles(dt); // Weather: a script's "puddles"
    }
    // Weather: fog. The mist after rain, and the fog's pattern drifting with the wind at a third of its speed.
    mMist = (active() && mist_after_rain) ? fsweather::mistStep(mMist, dt, wetting, mGround.wet) : 0.f;
    if (dt > 0.f)
    {
        constexpr F32 FOG_PERIOD = 768.f;
        mFogDrift += mWind.velocity * (0.33f * llmin(dt, 1.f));
        mFogDrift.mV[VX] = fmodf(mFogDrift.mV[VX], FOG_PERIOD);
        mFogDrift.mV[VY] = fmodf(mFogDrift.mV[VY], FOG_PERIOD);
    }
}

void FSWeather::updateShelterWant()
{
    // The roofs are needed while something falls (the drops, the lying cover building), while a cover lies, while a
    // lightning flash lights the world (its roof test) and while the ground is wet. Not for fog or a rainbow alone:
    // the haze takes the camera's shelter from a ray (fsprecipitation.cpp).
    const bool flash = FSThunder::instanceExists() && FSThunder::instance().flash() > 0.f;
    const bool wants_shelter = (sActiveThisFrame && (mAmount > 0.f || mSnowLevel > 0.001f || flash)) || groundActive();
    if (wants_shelter != mWantsShelter)
    {
        mWantsShelter = wants_shelter;
        FSShelterMap::instance().want(mWantsShelter);
    }
}

bool FSWeather::groundActive() const
{
    // Weather: also while drawing a cube snapshot, so the reflection probes see the wet ground.
    // update() runs outside snapshots and zeroes the levels whenever the weather is off.
    return showing() && LLPipeline::sRenderDeferred && std::max(mGround.wet, mGround.puddle) > 0.001f;
}

// Weather: lying snow; true during cube snapshots too, like groundActive()
bool FSWeather::snowLying() const
{
    return showing() && LLPipeline::sRenderDeferred && mSnowLevel > 0.001f;
}

bool FSWeather::lyingSnow() const
{
    static LLCachedControl<bool> v(gSavedSettings, "FSWeatherLyingSnow", true);
    return v;
}

// Weather: snow trails
bool FSWeather::snowTrails() const
{
    static LLCachedControl<bool> v(gSavedSettings, "FSWeatherSnowTrails", true);
    return v;
}

// Weather: deep snow
bool FSWeather::deepSnow() const
{
    static LLCachedControl<bool> v(gSavedSettings, "FSWeatherDeepSnow", true);
    return v;
}

// Weather: on avatars
bool FSWeather::onAvatars() const
{
    static LLCachedControl<bool> v(gSavedSettings, "FSWeatherOnAvatars", true);
    return active() && v;
}

// Weather: deep snow range
F32 FSWeather::deepSnowRange() const
{
    static LLCachedControl<F32> v(gSavedSettings, "FSWeatherDeepSnowRange", 15.f);
    return v >= 5.f ? llmin((F32)v, fsweather::DEEP_SNOW_REACH_MAX) : 5.f; // NaN takes the low end
}

// Weather: snowflake size and count, times the defaults, 0.5 to 3
F32 FSWeather::flakeSize() const
{
    static LLCachedControl<F32> v(gSavedSettings, "FSWeatherFlakeSize", 1.f);
    return v > 0.5f ? llmin((F32)v, 3.f) : 0.5f; // NaN takes the low end
}

F32 FSWeather::snowDensity() const
{
    static LLCachedControl<F32> v(gSavedSettings, "FSWeatherSnowDensity", 1.f);
    return v > 0.5f ? llmin((F32)v, 3.f) : 0.5f; // NaN takes the low end
}

bool FSWeather::wetGround() const
{
    static LLCachedControl<bool> v(gSavedSettings, "FSWeatherWetGround", true);
    return v;
}

bool FSWeather::puddles() const
{
    static LLCachedControl<bool> v(gSavedSettings, "FSWeatherPuddles", true);
    return v;
}

// Weather: ice on puddles. Ideas from i-doll's weather work (https://github.com/i-doll/phoenix-firestorm, feat/weather).
bool FSWeather::puddleIce() const
{
    static LLCachedControl<bool> v(gSavedSettings, "FSWeatherPuddleIce", true);
    return v;
}

bool FSWeather::puddleTrails() const
{
    static LLCachedControl<bool> v(gSavedSettings, "FSWeatherPuddleTrails", true);
    return v;
}

bool FSWeather::splashes() const
{
    static LLCachedControl<bool> v(gSavedSettings, "FSWeatherSplashes", true);
    return v;
}

bool FSWeather::rainRings() const
{
    static LLCachedControl<bool> v(gSavedSettings, "FSWeatherRainRings", true);
    return v;
}

// Weather: the snapshot diagnostic (fsweather.h). Main thread only.
namespace fsweathersnap
{
namespace
{
    struct PassLog
    {
        const char* last = "not reached";
        U32 drawn = 0;
        S32 value = -1;
    };
    bool sRecording = false;
    U32 sFrames = 0;
    U32 sWidth = 0;
    U32 sHeight = 0;
    PassLog sPass[PASS_COUNT];
    const char* const NAMES[PASS_COUNT] = { "drops", "haze", "ground layer", "deep snow", "roof map", "lee map", "snow memory", "ground read by the lighting" };
    // the G-buffer's camera: projection [1][1], [2][2], [3][2], its size; how often a pass found the GL matrices
    // different from it, the first such pass and its projection's terms
    F32 sCamProj[3] = { 0.f, 0.f, 0.f };
    U32 sCamWidth = 0;
    U32 sCamHeight = 0;
    U32 sCameras = 0;
    U32 sStackChecks = 0;
    U32 sStackDiffers = 0;
    const char* sStackPass = "none";
    F32 sStackProj[3] = { 0.f, 0.f, 0.f };
    U32 sDepth[4] = { 0, 0, 0, 0 };
}

void noteCamera(const F32* proj, U32 width, U32 height)
{
    if (!sRecording || !proj)
    {
        return;
    }
    sCamProj[0] = proj[5];  // [1][1]
    sCamProj[1] = proj[10]; // [2][2]
    sCamProj[2] = proj[14]; // [3][2]
    sCamWidth = width;
    sCamHeight = height;
    ++sCameras;
}

void noteStack(const char* pass, bool differs, const F32* stack_proj)
{
    if (!sRecording)
    {
        return;
    }
    ++sStackChecks;
    if (differs && stack_proj)
    {
        if (sStackDiffers == 0)
        {
            sStackPass = pass;
            sStackProj[0] = stack_proj[5];
            sStackProj[1] = stack_proj[10];
            sStackProj[2] = stack_proj[14];
        }
        ++sStackDiffers;
    }
}

void noteDepth(U32 depth_width, U32 depth_height, U32 screen_width, U32 screen_height)
{
    if (sRecording)
    {
        sDepth[0] = depth_width;
        sDepth[1] = depth_height;
        sDepth[2] = screen_width;
        sDepth[3] = screen_height;
    }
}

bool recording()
{
    return sRecording;
}

void note(Pass pass, const char* outcome, bool drawn, S32 value)
{
    if (!sRecording || pass >= PASS_COUNT)
    {
        return;
    }
    PassLog& p = sPass[pass];
    p.last = outcome;
    p.value = value;
    if (drawn)
    {
        ++p.drawn;
    }
}

void noteTarget(U32 width, U32 height)
{
    if (sRecording)
    {
        sWidth = width;
        sHeight = height;
    }
}

void frame()
{
    if (gSnapshot)
    {
        if (!sRecording)
        {
            if (!FSWeather::instanceExists() || !FSWeather::instance().showing())
            {
                return;
            }
            sRecording = true;
            sFrames = 0;
            sWidth = sHeight = 0;
            sCamProj[0] = sCamProj[1] = sCamProj[2] = 0.f;
            sCamWidth = sCamHeight = sCameras = 0;
            sStackChecks = sStackDiffers = 0;
            sStackPass = "none";
            sStackProj[0] = sStackProj[1] = sStackProj[2] = 0.f;
            sDepth[0] = sDepth[1] = sDepth[2] = sDepth[3] = 0;
            for (PassLog& p : sPass)
            {
                p = PassLog();
            }
        }
        ++sFrames;
        return;
    }
    if (!sRecording)
    {
        return;
    }
    sRecording = false;
    if (!FSWeather::instanceExists())
    {
        return;
    }
    const FSWeather& weather = FSWeather::instance();
    const bool shelter = FSShelterMap::instanceExists();
    const bool roof = shelter && FSShelterMap::instance().target();
    const bool far_map = shelter && FSShelterMap::instance().farValid();
    const bool memory = FSSnowMemory::instanceExists() && FSSnowMemory::instance().current();
    std::ostringstream line;
    line << "Weather in the snapshot, " << sFrames << " frames at " << sWidth << "x" << sHeight << ": active "
         << weather.active() << ", kind " << (S32)weather.kind() << ", amount " << weather.amount() << ", fog "
         << weather.fog() << ", wet " << weather.wetLevel() << ", puddles " << weather.puddleLevel() << ", snow "
         << weather.snowLevel() << ", roof map " << (roof ? "valid" : "none") << ", far map "
         << (far_map ? "valid" : "none") << ", snow memory " << (memory ? "valid" : "none");
    for (U32 i = 0; i < PASS_COUNT; ++i)
    {
        const PassLog& p = sPass[i];
        line << "; " << NAMES[i] << ": " << p.last;
        if (p.value >= 0)
        {
            line << " (" << p.value << ")";
        }
        line << ", drawn " << p.drawn << "x";
    }
    line << "; G-buffer camera (" << sCameras << "x): " << sCamWidth << "x" << sCamHeight << ", proj[1][1] " << sCamProj[0]
         << ", proj[2][2] " << sCamProj[1] << ", proj[3][2] " << sCamProj[2] << "; haze depth " << sDepth[0] << "x" << sDepth[1]
         << " into screen " << sDepth[2] << "x" << sDepth[3] << "; GL matrices differed from it in " << sStackDiffers << " of "
         << sStackChecks << " weather passes";
    if (sStackDiffers > 0)
    {
        line << " (first: " << sStackPass << ", its proj[1][1] " << sStackProj[0] << ", proj[2][2] " << sStackProj[1]
             << ", proj[3][2] " << sStackProj[2] << "; the passes used the G-buffer's camera)";
    }
    LL_INFOS("FSWeatherSnapshot") << line.str() << LL_ENDL;
}
} // namespace fsweathersnap
