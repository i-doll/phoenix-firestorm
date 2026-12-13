/**
 * @file idweather.h
 * @brief <ID> Weather settings model and preset files.
 *
 * Part of Five's custom Firestorm fork.
 */

#ifndef ID_WEATHER_H
#define ID_WEATHER_H

#include "llsd.h"
#include "v3color.h"

#include <string>
#include <vector>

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

#endif // ID_WEATHER_H
