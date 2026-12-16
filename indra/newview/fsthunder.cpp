/**
 * @file fsthunder.cpp
 * @brief Weather: thunder and lightning strikes, their flash and claps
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

#include "fsthunder.h"

#include "fsweather.h"
#include "llagent.h"
#include "llagentcamera.h" // Weather: thunder shake, milder in mouselook
#include "llenvironment.h"
#include "llfloaterreg.h" // Weather: thunder shake, none with the snapshot window open
#include "llframetimer.h"
#include "llsettingssky.h"
#include "llviewercamera.h"
#include "llviewercontrol.h"
#include "rlvactions.h" // Weather: thunder shake, none while RLV limits or sets the camera
#include "rlvhandler.h"

#include <chrono>
#include <cmath>

extern bool gSnapshot; // Weather: thunder shake, none in snapshots

// Weather: thunder
namespace
{
    constexpr F32 STORM_RAIN = 0.4f;
    constexpr F32 STRIKE_FORGOTTEN = 1.5f; // s, as flashAt
    constexpr F32 STORM_DROP_M = 20.f;     // the strike's ground below the camera
    constexpr size_t MAX_CLAPS = 8;

    // Weather: thunder shake. How hard a strike shakes the view when its clap arrives, 0..1: full at 80 m (the
    // closest strikes), falling off with the square of closeness to none from SHAKE_RANGE_M out.
    constexpr F32 SHAKE_RANGE_M = 1200.f;
    constexpr F32 SHAKE_MIN = 0.03f;          // weaker than this starts no shake
    constexpr F32 SHAKE_MAX_RAD = 0.012f;     // the strongest turn of the view, about 0.7 degrees
    constexpr F32 SHAKE_MOUSELOOK = 0.35f;    // share of it in mouselook, where the view is the avatar's eyes
    constexpr F32 SHAKE_ATTACK_S = 0.04f;     // it rises over this, then
    constexpr F32 SHAKE_DECAY_S = 0.35f;      // dies away with this time constant
    constexpr F32 SHAKE_LENGTH_S = 2.f;       // and stops after this

    F32 shake_strength(F32 distance)
    {
        const F32 x = llclamp((SHAKE_RANGE_M - distance) / (SHAKE_RANGE_M - 80.f), 0.f, 1.f);
        return x * x;
    }

    // The running shake: started at sShakeStart (LLFrameTimer::getElapsedSeconds), sShakeAmp 0 while none runs.
    // Main thread only (the thunder and the camera both update there).
    F64 sShakeStart = 0.0;
    F32 sShakeAmp = 0.f;
    F32 sShakePhase[3] = { 0.f, 0.f, 0.f };

    void shake_kick(F32 strength, fsweather::ThunderRng& rng)
    {
        static LLCachedControl<bool> shake_on(gSavedSettings, "FSWeatherThunderShake", true);
        if (!shake_on || strength < SHAKE_MIN)
        {
            return;
        }
        const F64 now = LLFrameTimer::getElapsedSeconds();
        // what is left of a running shake, so a weaker clap never cuts a stronger one short
        F32 left = 0.f;
        if (sShakeAmp > 0.f)
        {
            left = sShakeAmp * std::exp(-(F32)(now - sShakeStart) / SHAKE_DECAY_S);
        }
        if (strength <= left)
        {
            return;
        }
        sShakeStart = now;
        sShakeAmp = strength;
        for (F32& phase : sShakePhase)
        {
            phase = rng.next() * 6.2831853f;
        }
    }
}

void fs_thunder_camera_shake(const LLVector3& position_agent, LLVector3& focus_agent)
{
    if (sShakeAmp <= 0.f)
    {
        return;
    }
    const F32 t = (F32)(LLFrameTimer::getElapsedSeconds() - sShakeStart);
    static LLCachedControl<bool> shake_on(gSavedSettings, "FSWeatherThunderShake", true);
    if (!shake_on || t >= SHAKE_LENGTH_S || t < 0.f || !FSWeather::instance().active())
    {
        sShakeAmp = 0.f;
        return;
    }
    if (gSnapshot || LLFloaterReg::instanceVisible("snapshot"))
    {
        return; // the picture stays still; the shake runs on unseen
    }
    if (RlvActions::isRlvEnabled() && (RlvActions::isCameraDistanceClamped() || gRlvHandler.hasBehaviour(RLV_BHVR_SETCAM)))
    {
        return; // never fight a camera RLV limits or sets
    }

    // a smooth rise, then a decay: two incommensurate wobbles a side, timed by the clock, never per frame noise
    const F32 envelope = sShakeAmp * llmin(t / SHAKE_ATTACK_S, 1.f) * std::exp(-t / SHAKE_DECAY_S);
    const F32 angle = SHAKE_MAX_RAD * envelope * (gAgentCamera.cameraMouselook() ? SHAKE_MOUSELOOK : 1.f);
    constexpr F32 TAU = 6.2831853f;
    const F32 yaw = angle * (0.65f * std::sin(TAU * 7.3f * t + sShakePhase[0]) + 0.35f * std::sin(TAU * 11.9f * t + sShakePhase[1]));
    const F32 pitch = angle * (0.65f * std::sin(TAU * 8.6f * t + sShakePhase[2]) + 0.35f * std::sin(TAU * 13.1f * t + sShakePhase[0] + 1.7f));

    LLVector3 view = focus_agent - position_agent;
    const F32 dist = view.length();
    if (!(dist > 1.0e-3f))
    {
        return;
    }
    view /= dist;
    LLVector3 right = view % LLVector3::z_axis;
    if (right.lengthSquared() < 1.0e-6f) // looking straight up or down
    {
        right = LLVector3::x_axis;
    }
    right.normVec();
    const LLVector3 up = right % view;
    LLVector3 turned = view + right * yaw + up * pitch;
    turned.normVec();
    focus_agent = position_agent + turned * dist;
}

void FSThunder::drop()
{
    mStrikes.clear();
    mPending.clear();
    mClaps.clear();
}

// 1 at night, 0 in full day: the current sky's total ambient luminance, so an overcast or dim sky counts as darker
// than the sun's height alone would say; 0.1 is a night's ambient, 0.6 a bright day's.
F32 FSThunder::darkness()
{
    LLSettingsSky::ptr_t sky = LLEnvironment::instance().getCurrentSky();
    if (!sky)
    {
        return 0.f;
    }
    const LLColor4 amb = sky->getTotalAmbient();
    const F32 lum = 0.2126f * amb.mV[0] + 0.7152f * amb.mV[1] + 0.0722f * amb.mV[2];
    const F32 x = llclamp((lum - 0.1f) / 0.5f, 0.f, 1.f);
    const F32 dark = 1.f - x * x * (3.f - 2.f * x);
    if (mTime >= mDarkLog)
    {
        mDarkLog = mTime + 60.f;
        LL_DEBUGS("FSThunder") << "dark " << dark << " (ambient luminance " << lum << ")" << LL_ENDL;
    }
    return dark;
}

void FSThunder::strike(F32 distance, const LLVector3& cam_agent)
{
    Active a; // update() seeded mRng
    a.strike = fsweather::makeStrike(mRng, distance);
    if (a.strike.bolt)
    {
        a.segments = fsweather::makeBolt(mRng);
    }
    a.origin_agent = LLVector3(cam_agent.mV[VX], cam_agent.mV[VY], cam_agent.mV[VZ] - STORM_DROP_M);
    a.origin_global = gAgent.getPosGlobalFromAgent(a.origin_agent);

    const F32 d = a.strike.distance;
    Clap clap{ fsweather::thunderClip(d, mRng.next(), a.strike.close), a.strike.close ? 1.f : fsweather::thunderGain(d), LLVector3(a.strike.dir.mV[VX], a.strike.dir.mV[VY], 0.f) };
    const F32 delay = fsweather::thunderDelay(d);
    mPending.push_back({ mTime + delay, clap, shake_strength(d) }); // Weather: thunder shake, with the clap
    LL_DEBUGS("FSThunder") << "strike at " << d << " m, " << a.strike.strokes.size() << " strokes, bolt "
                           << (a.strike.bolt ? "yes" : "no") << ", clap in " << delay << " s" << LL_ENDL;
    mStrikes.push_back(std::move(a));
}

void FSThunder::update(F32 dt)
{
    dt = dt > 0.f ? llmin(dt, 1.f) : 0.f; // NaN takes 0: the clock would stay NaN for good
    mTime += dt;

    FSWeather& weather = FSWeather::instance();
    const bool active = weather.active();
    if (!active && (!mStrikes.empty() || !mPending.empty() || !mClaps.empty()))
    {
        drop(); // weather off: no flash lights the world and no clap plays after it
    }
    const bool thunder_on = weather.thunder(); // the script's while it sets the weather
    // rain, dust and hail bring storms; snow, sleet and drizzle do not
    const F32 rain = weather.thunderKind() ? fsweather::stormRain(weather.amount(), false) : 0.f;
    const bool storm = active && thunder_on && rain >= STORM_RAIN;

    // reset even while weather is off, or it would fire when weather comes back
    static LLCachedControl<bool> strike_now(gSavedSettings, "FSWeatherThunderStrikeNow", false);
    bool now = strike_now;
    if (now)
    {
        gSavedSettings.setBOOL("FSWeatherThunderStrikeNow", false);
        now = active;
    }
    // a held flash shows with no strike too, toward the last strike's glow (or the default, north)
    static LLCachedControl<F32> hold_setting(gSavedSettings, "FSWeatherThunderHold", 0.f);
    const F32 hold = hold_setting;
    if (!now && !storm && mStrikes.empty() && mPending.empty() && mClaps.empty())
    {
        mStorm = false;
        mHasCam = false;
        mFlash = (active && hold > 0.f) ? hold * (0.25f + 1.75f * darkness()) : 0.f;
        return;
    }

    const LLVector3 cam = LLViewerCamera::getInstance()->getOrigin();
    const LLVector3d cam_global = gAgent.getPosGlobalFromAgent(cam);
    if (gAgent.getTeleportState() != LLAgent::TELEPORT_NONE || (mHasCam && (cam_global - mLastCam).length() > 100.0))
    {
        drop();
    }
    mLastCam = cam_global;
    mHasCam = true;

    if (!mSeeded)
    {
        mRng = fsweather::ThunderRng((U64)std::chrono::steady_clock::now().time_since_epoch().count());
        mSeeded = true;
    }

    if (now)
    {
        strike(1000.f, cam);
    }

    if (storm)
    {
        const F32 strikes = weather.thunderStrikes();
        if (!mStorm)
        {
            mNext = fsweather::thunderNextWait(mRng, rain, strikes, true);
        }
        else if (strikes != mStrikesSetting)
        {
            // the slider acts now, not after a wait drawn at the old setting
            mNext = llmin(mNext, fsweather::thunderNextWait(mRng, rain, strikes, false));
        }
        mStrikesSetting = strikes;
        mNext -= dt;
        if (mNext <= 0.f)
        {
            strike(-1.f, cam);
            mNext = fsweather::thunderNextWait(mRng, rain, strikes, false);
        }
    }
    mStorm = storm;

    // Age the strikes, keep where they struck in agent space, find the brightest
    const F32 dark = darkness();
    const F32 scale = 0.25f + 1.75f * dark;
    F32 total = 0.f, best = -1.f;
    for (size_t i = 0; i < mStrikes.size();)
    {
        Active& a = mStrikes[i];
        a.age += dt;
        if (a.age > STRIKE_FORGOTTEN)
        {
            mStrikes.erase(mStrikes.begin() + i);
            continue;
        }
        a.origin_agent = gAgent.getPosAgentFromGlobal(a.origin_global);
        const F32 f = fsweather::flashAt(a.strike, a.age);
        total += f;
        if (f > best && f > 0.f)
        {
            best = f;
            const F32 sine = std::sin(std::atan(1500.f / llmax(a.strike.distance, 1.f)));
            const F32 cosine = std::sqrt(1.f - sine * sine);
            mFlashHeight = sine;
            mFlashDir = LLVector3(a.strike.dir.mV[VX] * cosine, a.strike.dir.mV[VY] * cosine, sine);
        }
        ++i;
    }
    mFlash = (active && hold > 0.f ? hold : total) * scale; // held as a raw flash, so day and night differ as a strike's

    // Claps that came due
    for (size_t i = 0; i < mPending.size();)
    {
        if (mPending[i].due <= mTime)
        {
            LL_DEBUGS("FSThunder") << "clap due: clip " << (S32)mPending[i].clap.clip << ", gain " << mPending[i].clap.gain << LL_ENDL;
            mClaps.push_back(mPending[i].clap);
            shake_kick(mPending[i].shake, mRng); // Weather: thunder shake
            if (mClaps.size() > MAX_CLAPS)
            {
                mClaps.erase(mClaps.begin());
            }
            mPending.erase(mPending.begin() + i);
        }
        else
        {
            ++i;
        }
    }
}

std::vector<FSThunder::Clap> FSThunder::takeClaps()
{
    std::vector<Clap> out;
    out.swap(mClaps);
    return out;
}
