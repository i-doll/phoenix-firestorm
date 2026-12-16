/**
 * @file fsweathersound.h
 * @brief Weather: the rain heard and thunder after the lightning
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


#ifndef FS_WEATHERSOUND_H
#define FS_WEATHERSOUND_H

#include "llsingleton.h"
#include "lluuid.h"
#include "v3math.h"
#include "fsthunder.h"

#include <map>
#include <utility>
#include <vector>

class LLVOAvatar;

// Weather: the rain heard and thunder after the lightning, through the viewer's audio engine on the
// Ambient volume. Shipped recordings (app_settings/weather_sounds) are decoded on the disk thread (FSPerfDiskThread;
// else a general worker, else the main thread) into the sound cache under fixed ids, the first time they are needed
// with sound on and again whenever the rain starts or a clip's file has gone. Three rain loops (light, heavy, roof;
// stereo, not placed) play while it rains with FSWeatherSound on, gained by fsweather::rainMix from the listener's sky
// (ten rays every 0.25 s, a few per frame); each FSThunder clap plays as a 3D sound
// 1 m (the engine's reference distance) from the listener toward its strike. Updated once a frame in display(), after
// FSThunder. Footsteps: a foot landing in lying snow, a puddle or on wet ground outdoors plays a take of its own
// instead of the normal step (step(), from LLVOAvatar::updateFootstepSounds). While snow falls a soft stereo hush loop
// plays instead of the rain loops (fsweather::hushGain, faded over 2 s; crossfaded with them when it switches).
class FSWeatherSound : public LLSingleton<FSWeatherSound>
{
    LLSINGLETON_EMPTY_CTOR(FSWeatherSound);

public:
    void update(F32 dt);
    // Stops the rain loops and drops held claps; update() no longer runs once disconnected
    void silence();
    // A foot of `avatar` landed at foot_agent (agent space): plays a snow, puddle or wet step there and returns true,
    // or returns false when the weather has none for it, so the caller plays the normal step. Within 30 m of the
    // camera only. log_always: say the surface (and why not) even when it's the normal step.
    bool step(LLVOAvatar* avatar, const LLVector3& foot_agent, F32 rlv_gain = 1.f, bool log_always = false); // <ID/> rlv_gain: RLVa sound taper

private:
    enum EFiles { FILES_UNCHECKED, FILES_PREPARING, FILES_READY };
    struct Prepared;

    void prepare();
    void onPrepared(const Prepared& result);
    void startLoops(const F32 gains[3]);
    void stopLoops(const char* why);
    void startHush();
    void stopHush(const char* why);
    // The listener's sky, ten rays (up, eight slanted, down) cast a few a frame: startSky begins a round from the
    // ear, stepSky casts up to count of its rays and, after the last, sets the targets from them
    void startSky(const LLVector3& ear);
    void stepSky(S32 count);
    void playClap(const FSThunder::Clap& clap, const LLVector3d& ear_global);
    bool clipReady(const LLUUID& id) const;
    char loopBuffered(S32 i) const; // for the log: '1' a loop's buffer is playing, '0' not yet, '-' no source

    EFiles mFiles = FILES_UNCHECKED;
    LLUUID mLoops[3];                       // the loops' audio source ids, null while stopped
    bool mPlaying = false;
    F32 mLoopLevel = 1.f;                   // the rain loops' fade in and out (rain stopping, a switch to or from snow)
    F32 mLastGains[3] = {};                 // their gains before the rain stopped, faded out from there
    LLUUID mHush;                           // the snowfall hush's source id, null while stopped
    F32 mHushLevel = 0.f;                   // its fade, 0 to 1 over 2 s
    F64 mNextHushLog = 0.0;
    bool mHushWanted = true;
    F32 mHushSnow = 0.f;                    // the snow scale it last played at
    struct Waiting { FSThunder::Clap clap; F64 due; };
    std::vector<Waiting> mWaiting;          // claps held while the files are prepared, and when they came due
    std::vector<std::pair<LLUUID, F64>> mClapsLoading; // claps' sources waiting for their buffer, and since when
    F64 mTime = 0.0;                        // seconds since start, double so it never loses precision (the times below are on it)
    F64 mRetryAt = 0.0;                     // after a loop was lost, not restarted before this
    F64 mNextSky = 0.0;
    S32 mSkyRay = -1;                       // the next ray of the round under way, -1 for none
    LLVector3 mSkyEar;                      // where the round casts from
    bool mSkyRoof = false;                  // the round's results so far
    F32 mSkyRoofDist = 0.f;
    S32 mSkyOpen = 0;
    F32 mSkyBelowDist = -1.f;               // the down ray's hit, -1 for none
    F64 mNextLog = 0.0;
    bool mSkyKnown = false;
    F32 mOpen = 1.f, mOpenTarget = 1.f;     // share of the slanted rays reaching the sky, glided
    F32 mCover = 0.f, mCoverTarget = 0.f;   // straight up hits a roof, glided
    F32 mRoofDist = 60.f;
    F32 mHeight = 0.f;                      // above what lies below
    F32 mDepth = 0.f;                       // under the water
    std::map<LLUUID, fsweather::TakePicker> mStepTakes; // per avatar, so no avatar plays the same take twice running
    F64 mNextStepLog = 0.0;
    F64 mNextStepPrune = 0.0;
};

#endif // FS_WEATHERSOUND_H
