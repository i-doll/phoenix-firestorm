/**
 * @file idweather.h
 * @brief <ID> Weather settings model and preset files.
 *
 * Part of Five's custom Firestorm fork.
 */

#ifndef ID_WEATHER_H
#define ID_WEATHER_H

#include "idweathertrail.h"
#include "llsd.h"
#include "llsingleton.h"
#include "lluuid.h"
#include "v2math.h"
#include "v3color.h"
#include "v3dmath.h"
#include "v3math.h"
#include "v4color.h"
#include "v4math.h"

#include "glm/gtc/quaternion.hpp"

#include <boost/signals2.hpp>

#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

class LLVOAvatar;

enum class IDPrecipitation : U8 { Rain, Snow };
enum class IDWeatherQuality : U8 { Low, Medium, High };
enum class IDAuroraColours : U8 { Green, Violet, Red, Aurora };
enum class IDFogTier : U8 { Height, Volume, VolumeLights };
enum class IDDebrisKind : U8 { Leaves, Sand, Paper, Embers, Motes };
enum class IDWeatherPreset : U8 { Clear, BloodRain, Ash, AcidRain, DustStorm, Autumn };

struct IDWeatherSettings
{
    bool mEnabled = false;
    bool mPrecipitationOn = false;
    IDPrecipitation mPrecipitation = IDPrecipitation::Rain;
    F32 mAmount = 1.f;
    bool mWindOn = false;
    F32 mWindMin = 0.1f;
    F32 mWindMax = 0.35f;
    bool mWindFollowRegion = true;
    F32 mWindFrom = 270.f;
    bool mPuddles = true;
    F32 mPuddleDistance = 38.f;
    bool mThunder = false;
    F32 mThunderFrequency = 0.5f;
    F32 mSnowSize = 0.5f;
    bool mSnowSettles = true;
    F32 mSnowDistance = 60.f;
    bool mSnowFootprints = true;
    F32 mSnowFootprintsReach = 32.f;
    bool mSnowOnAvatars = true;
    bool mIce = true;
    bool mSnowDeep = false;
    F32 mSnowDeepReach = 15.f;
    bool mAurora = false;
    F32 mAuroraIntensity = 0.6f;
    F32 mAuroraHeading = 0.f;
    F32 mAuroraHeight = 0.25f;
    IDAuroraColours mAuroraColours = IDAuroraColours::Green;
    bool mFogOn = false;
    F32 mFogDensity = 0.4f;
    F32 mFogHeight = 6.f;
    F32 mFogDrift = 0.35f;
    bool mFogFollowSky = true;
    LLColor3 mFogColour = LLColor3(0.82f, 0.85f, 0.9f);
    bool mFogFromSky = true;
    IDFogTier mFogTier = IDFogTier::VolumeLights;
    F32 mFogAnisotropy = 0.55f;
    LLColor3 mRainTint = LLColor3(1.f, 1.f, 1.f);
    F32 mRainOpacity = 1.f;
    F32 mLiquidThickness = 0.f;
    LLColor3 mSnowTint = LLColor3(1.f, 1.f, 1.f);
    F32 mSnowOpacity = 1.f;
    F32 mFallSpeed = 1.f;
    F32 mFlutter = 1.f;
    bool mFallMelts = true;
    bool mFogFollowsFall = false;
    bool mDebrisOn = false;
    IDDebrisKind mDebrisKind = IDDebrisKind::Leaves;
    F32 mDebrisDensity = 0.5f;
    bool mDebrisStream = false;
    bool mTumbleweeds = false;
    IDWeatherQuality mQuality = IDWeatherQuality::High;
};

IDWeatherSettings idWeatherInEffect(const IDWeatherSettings& s);
void idWeatherApplyPreset(IDWeatherSettings& s, IDWeatherPreset p);
const char* idWeatherPresetName(IDWeatherPreset p);

LLSD toLLSD(const IDWeatherSettings& s);
IDWeatherSettings fromLLSD(const LLSD& sd);

class IDWeatherPresets
{
public:
    static constexpr size_t NAME_LENGTH_MAX = 40;
    static constexpr size_t SAVED_MAX = 100;

    static std::vector<std::string> list();
    static bool save(const std::string& name, const IDWeatherSettings& s);
    static bool load(const std::string& name, IDWeatherSettings& inout);
    static bool remove(const std::string& name);
};

F32 idWeatherGustiness(F32 t);

bool idWeatherSnowing(const IDWeatherSettings& s);
F32 idWeatherFall(const IDWeatherSettings& s);
F32 idWeatherRain(const IDWeatherSettings& s);
F32 idWeatherFlakeScale(const IDWeatherSettings& s);
LLColor4 idWeatherLinearTint(const LLColor3& srgb, F32 opacity);

struct IDRainLook
{
    F32 mFall = 0.f;
    F32 mRain = 0.f;
    bool mSnowing = false;
    F32 mFlakeScale = 0.f;
    LLColor4 mRainTint;
    LLColor4 mSnowTint;
    F32 mThickness = 0.f;
    F32 mFallSpeed = 1.f;
    F32 mFlutter = 1.f;
    F32 mShare = 1.f;
    S32 mQuality = 2;
};

struct IDRainWet
{
    bool mActive = false;
    LLVector3d mOrigin;
    U32 mStart = 0;             // counts fresh starts; kept across resets
    F32 mDt = 0.f;
    F32 mExtent = 128.f;
    F32 mLevel = 0.f;
    F32 mSoak = 0.f;
    F32 mSnow = 0.f;
    F32 mSnowRate = 0.f;
    bool mKeeps = false;
    F32 mFlags = 0.f;
    F64 mRainedAt = -1.0;
};

struct IDWeatherWind
{
    LLVector2 mHeading{ 0.94f, 0.34f };
    LLVector2 mNow;
    F32 mGust = 0.f;
    F64 mDrift[2] = { 0.0, 0.0 };
    F32 mClock = 0.f;

    void advance(F32 dt, F32 lo, F32 hi, const LLVector2* chosen_heading, const LLVector2& region_wind);
};

// The debris as the simulation takes it: the kind (1 leaves .. 5 dust, 0 none), the wind it rides (m/s) and its gust,
// the share of the pool wanted alive, the kind's mean life (s) and its spawn ring (m).
struct IDDebrisLook
{
    U32 mKind = 0;
    bool mStream = false;
    LLVector2 mWind;
    F32 mGust = 0.f;
    F32 mShare = 0.f;
    F32 mLife = 0.f;
    F32 mNear = 0.f;
    F32 mFar = 0.f;
};

struct IDFogLook
{
    bool mOn = false;
    IDFogTier mTier = IDFogTier::Height;
    F32 mSigma = 0.f;
    F32 mFalloff = 1.f;
    LLColor3 mColour = LLColor3::white;
    bool mOwnHue = false;
    F32 mAnisotropy = 0.f;
    F32 mGroundZ = 0.f;
    LLVector3 mNoise;
};

bool idWeatherFogOn();

struct IDBoltSegment
{
    LLVector3 mA, mB;
    LLColor4 mCore, mHalo;
    F32 mWidth = 0.f;
    F32 mCoreAlpha = 0.f, mHaloAlpha = 0.f;
    F32 mCoreGlow = 0.f, mHaloGlow = 0.f;
};

struct IDThunderClap
{
    U32 mClip = 0;
    F32 mGain = 0.f;
    F32 mMuffle = 0.f;
    LLVector2 mFrom;
};

class IDThunder
{
public:
    static constexpr F32 MIN_RAIN = 0.4f;

    IDThunder();
    void update(F64 now, bool enabled, F32 rain, F32 frequency);
    F32 flash() const { return mFlash; }
    LLVector3 flashAt() const { return mFlashAt; }
    void bolts(F64 now, const LLVector3& eye_agent, F32 ground_z, F32 reach, std::vector<IDBoltSegment>& out) const;
    void takeDue(F64 now, std::vector<IDThunderClap>& out);
    bool rumbling(F64 now) const;
    void strikeAt(F64 now, F32 distance);

private:
    struct Segment
    {
        LLVector3 mA, mB;
        F32 mWeight;
        bool mFork;
    };
    struct Flash
    {
        F64 mAt;
        F32 mLeader;
        std::vector<std::pair<F32, F32>> mStrokes;
        std::vector<Segment> mBolt;
        LLVector2 mFrom;
        F32 mDistance;
    };
    struct Pending
    {
        F64 mAt;
        IDThunderClap mClap;
    };

    F32 rand();
    F32 signed1();
    std::vector<LLVector3> jagged(const LLVector3& a, const LLVector3& b, U32 depth, F32 rough);
    void buildBolt(std::vector<Segment>& out);
    void strike(F64 now, F32 distance);

    U64 mSeed;
    bool mScheduled = false;
    F64 mNext = 0.0;
    bool mWasActive = false;
    std::vector<Flash> mFlashes;
    std::vector<Pending> mClaps;
    F32 mFlash = 0.f;
    LLVector3 mFlashAt{ 1.f, 0.f, 0.3f };
};

// Up to five tumbleweeds rolling across open ground with the wind (Aurora tumbleweeds.rs), in global coordinates. They start
// upwind and go far downwind or stuck against a wall, both only out of view.
class IDWeatherTumbleweeds
{
public:
    static constexpr U32 MAX = 5;
    static constexpr U32 VARIANTS = 3;

    struct Weed
    {
        U32 mId = 0;
        LLVector3d mPos;
        LLVector3 mVel;
        glm::quat mRot{ 1.f, 0.f, 0.f, 0.f };
        F32 mRadius = 0.f;
        U32 mVariant = 0;
        F32 mStuck = 0.f;
    };

    // wind (m/s) and gust (0..1) as the debris takes them; on false they all go at once
    void update(F64 now, bool on, const LLVector2& wind, F32 gust);
    void clear();
    const std::vector<Weed>& weeds() const { return mWeeds; }

private:
    F32 rand();
    void step(Weed& w, F32 dt, const LLVector2& wind, F32 gust, const F32* bounce, F32 nudge);

    std::vector<Weed> mWeeds;
    F64 mLast = -1.0;
    F32 mNextSpawn = 0.f;
    U64 mRng = 0;
    U32 mNextId = 1;
};

// Snow on the nearest avatars (Aurora avatar_snow.rs): six amounts per body region, one per side of the region's leading
// joint, and one row of RGBA32F texels per snowy avatar drawn in full for the wet pass, in agent space.
class IDWeatherAvatarSnow
{
public:
    static constexpr U32 REGIONS = 19;
    static constexpr U32 VOLUMES = 24;
    static constexpr U32 ROWS = 16;
    static constexpr U32 TEXELS = 2 + REGIONS * 5 + VOLUMES * 3;

    void update(F64 now, F32 snow, F32 rain);
    void clear();
    bool isClear() const;
    U32 rows() const { return mRows; }
    const std::vector<F32>& texels() const { return mTexels; }

private:
    struct Snowed
    {
        F32 mSides[REGIONS][6] = {};
        bool mOpen[REGIONS] = {};
        F64 mNextLook = 0.0;
        U32 mFrame = 0;
        U32 mGathered = 0;
        F32 most() const;
    };
    struct VolumeIds
    {
        S32 mId[VOLUMES];
        U32 mFrame = 0;
    };
    struct Candidate
    {
        LLVOAvatar* mAvatar;
        const VolumeIds* mIds;
        F32 mDistance;
        bool mFull;
    };

    std::unordered_map<LLUUID, Snowed> mAvatars;
    std::unordered_map<LLUUID, VolumeIds> mVolumeIds;
    std::vector<Candidate> mCandidates;
    std::vector<F32> mTexels;
    U32 mRows = 0;
    U32 mFrame = 0;
    F64 mLast = -1.0;
};

class IDWeather : public LLSingleton<IDWeather>
{
    LLSINGLETON(IDWeather);
    void initSingleton() override;

public:
    const IDWeatherSettings& settings() const { return mSettings; }
    const IDWeatherSettings& inEffect() const { return mInEffect; }
    void setSettings(const IDWeatherSettings& s);
    bool editable() const;
    void update();
    const IDWeatherWind& wind() const { return mWind; }
    bool windInEffect() const;
    LLVector3 effectWind() const;
    F32 weatherGust() const;
    F32 sandBlowing() const;
    const IDRainLook& rainLook() const { return mRainLook; }
    F64 rainClock() const { return mRainClock; }
    const IDRainWet& rainWet() const { return mRainWet; }
    void cleanGround();
    void fillSnow();
    bool snowLying() const;
    bool lyingSand() const { return mLyingSand; }
    bool groundSettles() const;
    U32 groundEpoch() const { return mGroundEpoch; }
    IDWeatherTrail& trail() { return mTrail; }
    const IDWeatherTrail& trail() const { return mTrail; }
    const IDThunder& thunder() const { return mThunder; }
    IDThunder& thunder() { return mThunder; }
    LLVector4 lightningLight() const { return mLightningLight; }
    LLVector4 lightningGlow() const;
    LLColor3 flashLight() const;
    LLColor3 surfaceFlash() const { return flashLight() * 0.7f; }
    LLVector4 auroraLook() const;
    F32 auroraNight() const;
    const IDFogLook& fogLook() const { return mFogLook; }
    const IDDebrisLook& debrisLook() const { return mDebrisLook; }
    const IDWeatherTumbleweeds& tumbleweeds() const { return mTumbleweeds; }
    const IDWeatherAvatarSnow& avatarSnow() const { return mAvatarSnow; }
    void cleanAvatarSnow();

    boost::signals2::signal<void()> mChanged;

private:
    void syncEnabledSetting();
    void refreshInEffect();
    void advanceWet(F32 dt, F64 now);
    void cleanOnArrival();
    void updateFog(F32 dt);
    void updateDebrisLook();
    void checkFogDefines();

    boost::signals2::scoped_connection mEnabledConnection;
    bool mSyncingEnabled = false;
    IDWeatherSettings mSettings;
    IDWeatherSettings mFrozenSettings;
    IDWeatherSettings mInEffect;
    bool mFrozen = false;
    IDWeatherWind mWind;
    F64 mLastTime = 0.0;
    IDRainLook mRainLook;
    F64 mRainClock = 0.0;
    IDRainWet mRainWet;
    bool mLyingSand = false;
    U32 mGroundEpoch = 0;
    IDWeatherTrail mTrail;
    bool mTeleporting = false;
    U64 mTeleportFrom = 0;
    F32 mWindScale = 1.f;
    IDThunder mThunder;
    LLVector4 mLightningLight{ 0.f, 0.f, 0.f, 0.f };
    IDFogLook mFogLook;
    IDDebrisLook mDebrisLook;
    IDWeatherTumbleweeds mTumbleweeds;
    IDWeatherAvatarSnow mAvatarSnow;
    F64 mFogDrift[2] = { 0.0, 0.0 };
    U8 mFogDefinesAsked = 0xff;
};

#endif // ID_WEATHER_H
