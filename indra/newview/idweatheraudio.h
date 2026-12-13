/**
 * @file idweatheraudio.h
 * @brief <ID> Weather sound: how open the sky is around the listener, and the rain and thunder heard there.
 *
 * Part of Five's custom Firestorm fork.
 */

#ifndef ID_WEATHERAUDIO_H
#define ID_WEATHERAUDIO_H

#include "idweather.h"
#include "llsingleton.h"
#include "lluuid.h"
#include "v3dmath.h"
#include "v3math.h"

#include <array>
#include <optional>
#include <vector>

// The sky around the listener (Aurora sound_reverb.rs Sky): how open it is toward the east, north,
// west and south, how much of the sky above a roof within 15 m covers and how far that roof is, how
// much of the sky is in sight overall, and (while raining) how far the nearest thing the rain lands on is.
struct IDWeatherSky
{
    F32 mOpen[4] = { 1.f, 1.f, 1.f, 1.f };
    F32 mRoof = 0.f;
    F32 mRoofDistance = 15.f;
    F32 mExposure = 1.f;
    F32 mSurface = 0.f;
};

// Rays through the static objects around the camera, in agent coordinates (Aurora picking.rs): no avatars, nothing worn or
// rigged, no HUDs, nothing moving, no transparent texels; obstacleAhead and groundBelow also pass through physical objects.
namespace IDWeatherRays
{
    bool coveredAbove(const LLVector3& from, F32 far);
    bool obstacleAhead(const LLVector3& from, const LLVector3& dir, F32 far);
    // The terrain or the top of an object, whichever is higher, within far straight below
    std::optional<F32> groundBelow(const LLVector3& from, F32 far);
}

class IDWeatherAudio : public LLSingleton<IDWeatherAudio>
{
    LLSINGLETON_EMPTY_CTOR(IDWeatherAudio);

public:
    static constexpr S32 RAYS = 48;
    static constexpr S32 RAIN_AZIMUTHS = 24;
    static constexpr S32 RAIN_LEVELS = 3;
    static constexpr S32 RAIN_RAYS = RAIN_AZIMUTHS * RAIN_LEVELS + 1;
    static constexpr S32 RAIN_VOICES = 12;
    static constexpr S32 THUNDER_CLIPS = 5;

    void update();
    const IDWeatherSky* sky() const { return mHasSky ? &mSky : nullptr; }
    F32 windOpenness() const;

    // Called after the audio listener has moved this frame.
    void updateRain();
    void stopRain();

private:
    struct RainVoice
    {
        LLUUID mSource;
        F32 mQuiet = 0.f;
        bool mBroken = false;
    };

    struct ThunderVoice
    {
        LLUUID mClear;
        LLUUID mMuffled;
        F32 mGain = 0.f;
        F32 mMuffle = 0.f;
        LLVector3 mDir;
    };

    void updateSky();
    bool registerRainSound(S32 voice);
    bool registerThunderSound(S32 sound);
    void takeThunder();
    void updateThunder();
    void stopThunder();
    void startMeasure(const LLVector3d& from, bool raining);
    void stepMeasure(const LLVector3& from);
    void finishMeasure();

    IDWeatherSky mSky;
    bool mHasSky = false;

    bool mMeasuring = false;
    bool mRaining = false;
    F64 mNextStart = 0.0;
    F32 mTurn = 0.f;
    F32 mRainTurn = 0.f;
    LLVector3d mFrom;
    bool mHasBelow = false;
    F32 mBelow = 0.f;
    bool mFar = true;
    F32 mWater = 0.f;
    S32 mStep = 0;
    F32 mSpent = 0.f;
    S32 mFrames = 0;

    std::array<LLVector3, RAYS> mDirs;
    std::array<F32, RAYS> mHits{};
    std::array<LLVector3, RAIN_RAYS> mRainDirs;
    F32 mHeard[4] = {};
    F32 mWeight[4] = {};
    F32 mAllHeard = 0.f;
    F32 mAllWeight = 0.f;
    F32 mRainSurface = 0.f;
    U64 mMeasureRegion = 0;

    std::array<RainVoice, RAIN_VOICES> mVoices;
    bool mRainPlaying = false;
    IDWeatherSky mRainSky;
    F64 mRainLast = 0.0;

    std::vector<IDThunderClap> mThunderDue;
    std::vector<ThunderVoice> mThunderVoices;
    std::array<bool, THUNDER_CLIPS * 2> mThunderBroken{};
    bool mThunderReady = false;
    F32 mThunderOpen = 1.f;
    F64 mThunderTaken = 0.0;
    F64 mThunderLast = 0.0;
};

#endif // ID_WEATHERAUDIO_H
