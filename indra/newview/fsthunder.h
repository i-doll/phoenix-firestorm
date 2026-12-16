/**
 * @file fsthunder.h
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

#ifndef FS_THUNDER_H
#define FS_THUNDER_H

#include "llsingleton.h"
#include "v2math.h"
#include "v3dmath.h"
#include "v3math.h"
#include "fsweathermath.h"

#include <vector>

// Weather: thunder. Schedules strikes (fsweather::thunderMeanInterval), keeps their strokes and bolts, gives
// the flash's strength and direction each frame and queues the claps. Updated once a frame in display(), after
// FSAvatarWeather. The storm goes with the camera: a strike's ground is the camera's height - 20 m, kept where it
// struck. A teleport or a camera jump over 100 m in one frame drops every strike and pending clap.
class FSThunder : public LLSingleton<FSThunder>
{
    LLSINGLETON_EMPTY_CTOR(FSThunder);

public:
    struct Clap { fsweather::ThunderClip clip; F32 gain; LLVector3 dir; };

    void update(F32 dt);

    // Strength on world and sky, already x (0.25 + 1.75 dark); FSWeatherThunderHold > 0 replaces the strikes' flash
    // (before that scale), with or without a strike, while weather is on
    F32 flash() const { return mFlash; }
    // Agent-space unit vector toward the brightest strike's glow (the horizontal direction tilted up by flashHeight)
    LLVector3 flashDir() const { return mFlashDir; }
    // sin(atan(1500 / d)) of that strike: the cloud base's height seen from here
    F32 flashHeight() const { return mFlashHeight; }

    // The claps that came due since the last call (at most 8 are kept)
    std::vector<Clap> takeClaps();

    // A bolt is drawn this frame (forEachBolt has one to give): the scene part of the drops' pass draws only then
    // when nothing falls
    bool hasBolt() const
    {
        for (const Active& a : mStrikes)
        {
            if (a.strike.bolt && !a.segments.empty())
            {
                return true;
            }
        }
        return false;
    }

    // f(segments, ground origin (agent space), dir (unit, toward the strike), distance, light_main, light_fork,
    //   leader_reach: 0..1 while the leader steps down, -1 after)
    template<class F> void forEachBolt(F f) const
    {
        for (const Active& a : mStrikes)
        {
            if (!a.strike.bolt || a.segments.empty())
            {
                continue;
            }
            const F32 reach = a.age < a.strike.leader ? a.age / a.strike.leader : -1.f;
            f(a.segments, a.origin_agent, a.strike.dir, a.strike.distance,
              fsweather::boltLight(a.strike, a.age, false), fsweather::boltLight(a.strike, a.age, true), reach);
        }
    }

private:
    struct Active
    {
        fsweather::Strike strike;
        std::vector<fsweather::BoltSegment> segments;
        LLVector3d origin_global;
        LLVector3 origin_agent;
        F32 age = 0.f;
    };
    struct Pending { F32 due; Clap clap; F32 shake = 0.f; }; // shake: the view shake its clap starts, 0..1

    void strike(F32 distance, const LLVector3& cam_agent);
    F32 darkness();
    void drop();

    fsweather::ThunderRng mRng;
    bool mSeeded = false;
    std::vector<Active> mStrikes;
    std::vector<Pending> mPending;
    std::vector<Clap> mClaps;
    F32 mTime = 0.f;       // s, wall clock since the first update
    F32 mNext = 0.f;       // s until the next strike
    bool mStorm = false;   // a storm was on last frame
    F32 mStrikesSetting = -1.f; // FSWeatherThunderStrikes the wait was drawn at
    bool mHasCam = false;
    LLVector3d mLastCam;
    F32 mFlash = 0.f;
    // until a strike sets them: north (+Y), tilted up to a 1 km strike's cloud base, sin(atan(1.5))
    LLVector3 mFlashDir = LLVector3(0.f, 0.5547002f, 0.8320503f);
    F32 mFlashHeight = 0.8320503f;
    F32 mDarkLog = 0.f;
};

// Weather: thunder shake (FSWeatherThunderShake). A close strike's clap starts a short wobble of the view when it
// arrives (FSThunder::update); the camera update (LLAgentCamera::updateCamera) calls this with the camera's final
// position and focus, and it turns the focus a little about the position: a smooth decaying wobble timed by the wall
// clock, so it is the same at any frame rate. Milder in mouselook; none in snapshots, with the snapshot window open
// or while RLV limits or sets the camera. Returns at once while no shake runs, so weather off costs one test.
void fs_thunder_camera_shake(const LLVector3& position_agent, LLVector3& focus_agent);

#endif // FS_THUNDER_H
