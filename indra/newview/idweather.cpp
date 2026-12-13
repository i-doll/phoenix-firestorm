/**
 * @file idweather.cpp
 * @brief <ID> Weather settings model and preset files.
 *
 * Part of Five's custom Firestorm fork.
 */

#include "llviewerprecompiledheaders.h"

#include "idweather.h"

#include "fsrender/environment/fsvolumetricfog.h"
#include "idheadless.h"
#include "idweatheraudio.h"
#include "idweatherfog.h"
#include "idweatherrender.h"
#include "llagent.h"
#include "llagentcamera.h"
#include "llappviewer.h"
#include "llavatarjoint.h"
#include "llcharacter.h"
#include "llframetimer.h"
#include "llgl.h"
#include "llglslshader.h"
#include "lldir.h"
#include "lldiriterator.h"
#include "llenvironment.h"
#include "llfile.h"
#include "llsdserialize.h"
#include "llviewercamera.h"
#include "llviewercontrol.h"
#include "llviewerregion.h"
#include "llviewershadermgr.h"
#include "llvoavatar.h"
#include "pipeline.h"
#include "rlvactions.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <optional>

extern bool gCubeSnapshot;

namespace
{
    const char* PRESET_DIR = "weather";
    const S32   FORMAT_VERSION = 1;

    const char* const PRECIPITATION_NAMES[] = { "rain", "snow" };
    const char* const QUALITY_NAMES[]       = { "low", "medium", "high" };
    const char* const AURORA_NAMES[]        = { "green", "violet", "red", "aurora" };
    const char* const FOG_TIER_NAMES[]      = { "height", "volume", "volume_lights" };
    const char* const DEBRIS_NAMES[]        = { "leaves", "sand", "paper", "embers", "motes" };
    const char* const PRESET_NAMES[]        = { "Clear", "Blood rain", "Ash", "Acid rain", "Dust storm", "Autumn" };

    F32 clampF(F32 v, F32 lo, F32 hi)
    {
        if (!std::isfinite(v))
        {
            return lo;
        }
        return std::min(std::max(v, lo), hi);
    }

    F32 wrapDegrees(F32 v)
    {
        F32 d = std::isfinite(v) ? std::fmod(v, 360.f) : 0.f;
        if (d < 0.f)
        {
            d += 360.f;
        }
        return d >= 360.f ? 0.f : d;
    }

    template <typename E, size_t N>
    const char* enumName(E e, const char* const (&names)[N])
    {
        const size_t i = static_cast<size_t>(e);
        return i < N ? names[i] : names[0];
    }

    template <typename E, size_t N>
    E enumFrom(const LLSD& v, const char* const (&names)[N], E fallback)
    {
        if (!v.isString())
        {
            return fallback;
        }
        const std::string s = v.asString();
        for (size_t i = 0; i < N; ++i)
        {
            if (s == names[i])
            {
                return static_cast<E>(i);
            }
        }
        return fallback;
    }

    LLSD colourToLLSD(const LLColor3& c)
    {
        LLSD a = LLSD::emptyArray();
        a.append(c.mV[0]);
        a.append(c.mV[1]);
        a.append(c.mV[2]);
        return a;
    }

    LLColor3 colourFrom(const LLSD& v, const LLColor3& fallback)
    {
        if (!v.isArray() || v.size() != 3)
        {
            return fallback;
        }
        LLColor3 c;
        for (S32 i = 0; i < 3; ++i)
        {
            if (!v[i].isReal() && !v[i].isInteger())
            {
                return fallback;
            }
            c.mV[i] = clampF(static_cast<F32>(v[i].asReal()), 0.f, 1.f);
        }
        return c;
    }

    bool boolFrom(const LLSD& sd, const char* key, bool fallback)
    {
        return sd[key].isBoolean() ? sd[key].asBoolean() : fallback;
    }

    F32 floatFrom(const LLSD& sd, const char* key, F32 fallback, F32 lo, F32 hi)
    {
        const LLSD& v = sd[key];
        if (!v.isReal() && !v.isInteger())
        {
            return clampF(fallback, lo, hi);
        }
        return clampF(static_cast<F32>(v.asReal()), lo, hi);
    }

    F32 degreesFrom(const LLSD& sd, const char* key, F32 fallback)
    {
        const LLSD& v = sd[key];
        if (!v.isReal() && !v.isInteger())
        {
            return fallback;
        }
        return wrapDegrees(static_cast<F32>(v.asReal()));
    }

    std::string presetDir()
    {
        return gDirUtilp->getExpandedFilename(LL_PATH_USER_SETTINGS, PRESET_DIR);
    }

    std::string tidyName(const std::string& raw)
    {
        std::string out;
        for (char c : raw)
        {
            if (static_cast<unsigned char>(c) >= 0x20 && c != 0x7f)
            {
                out.push_back(c);
            }
        }
        const size_t first = out.find_first_not_of(' ');
        if (first == std::string::npos)
        {
            return std::string();
        }
        out = out.substr(first, out.find_last_not_of(' ') - first + 1);
        return out;
    }

    bool validName(const std::string& name)
    {
        return !name.empty() && name == tidyName(name) && name.front() != '.'
            && utf8str_to_wstring(name).size() <= IDWeatherPresets::NAME_LENGTH_MAX
            && name.find_first_of("/\\:*?\"<>|") == std::string::npos;
    }

    std::string presetPath(const std::string& name)
    {
        return gDirUtilp->getExpandedFilename(LL_PATH_USER_SETTINGS, PRESET_DIR, name + ".xml");
    }

    bool ensureDir()
    {
        const std::string dir = presetDir();
        if (LLFile::isdir(dir))
        {
            return true;
        }
        LLFile::mkdir(dir);
        return LLFile::isdir(dir);
    }

    void keepOwn(IDWeatherSettings& s, const IDWeatherSettings& own)
    {
        s.mQuality = own.mQuality;
        s.mPuddleDistance = own.mPuddleDistance;
        s.mSnowDistance = own.mSnowDistance;
        s.mSnowFootprintsReach = own.mSnowFootprintsReach;
        s.mSnowDeep = own.mSnowDeep;
        s.mSnowDeepReach = own.mSnowDeepReach;
        s.mFogTier = own.mFogTier;
    }
}

const char* idWeatherPresetName(IDWeatherPreset p)
{
    return enumName(p, PRESET_NAMES);
}

IDWeatherSettings idWeatherInEffect(const IDWeatherSettings& s)
{
    IDWeatherSettings w = s;
    if (!(w.mEnabled && w.mPrecipitationOn))
    {
        w.mAmount = 0.f;
        w.mThunder = false;
    }
    if (!(w.mEnabled && w.mWindOn))
    {
        w.mWindMin = 0.f;
        w.mWindMax = 0.f;
    }
    if (!w.mEnabled)
    {
        w.mAurora = false;
        w.mFogOn = false;
        w.mDebrisOn = false;
        w.mTumbleweeds = false;
    }
    return w;
}

void idWeatherApplyPreset(IDWeatherSettings& s, IDWeatherPreset p)
{
    const IDWeatherSettings clear;
    s.mRainTint = clear.mRainTint;
    s.mRainOpacity = clear.mRainOpacity;
    s.mLiquidThickness = clear.mLiquidThickness;
    s.mSnowTint = clear.mSnowTint;
    s.mSnowOpacity = clear.mSnowOpacity;
    s.mSnowSize = clear.mSnowSize;
    s.mPuddles = clear.mPuddles;
    s.mFallSpeed = clear.mFallSpeed;
    s.mFlutter = clear.mFlutter;
    s.mFallMelts = clear.mFallMelts;
    s.mFogOn = clear.mFogOn;
    s.mFogFollowsFall = clear.mFogFollowsFall;
    s.mFogFollowSky = clear.mFogFollowSky;
    s.mFogColour = clear.mFogColour;
    s.mFogDensity = clear.mFogDensity;
    s.mFogHeight = clear.mFogHeight;
    s.mFogDrift = clear.mFogDrift;
    s.mWindMin = clear.mWindMin;
    s.mWindMax = clear.mWindMax;
    s.mDebrisOn = clear.mDebrisOn;
    s.mDebrisKind = clear.mDebrisKind;
    s.mDebrisDensity = clear.mDebrisDensity;
    s.mDebrisStream = clear.mDebrisStream;
    s.mTumbleweeds = clear.mTumbleweeds;
    if (p == IDWeatherPreset::Clear)
    {
        return;
    }
    s.mEnabled = true;
    switch (p)
    {
        case IDWeatherPreset::Clear:
            break;
        case IDWeatherPreset::BloodRain:
            s.mPrecipitationOn = true;
            s.mPrecipitation = IDPrecipitation::Rain;
            s.mRainTint = LLColor3(0.42f, 0.02f, 0.03f);
            s.mRainOpacity = 1.3f;
            s.mLiquidThickness = 0.9f;
            s.mFogOn = true;
            s.mFogFollowsFall = true;
            s.mFogDensity = 0.25f;
            break;
        case IDWeatherPreset::Ash:
            s.mPrecipitationOn = true;
            s.mPrecipitation = IDPrecipitation::Snow;
            s.mSnowTint = LLColor3(0.36f, 0.35f, 0.34f);
            s.mSnowSize = 0.75f;
            s.mPuddles = false;
            s.mDebrisOn = true;
            s.mDebrisKind = IDDebrisKind::Embers;
            s.mDebrisDensity = 0.2f;
            s.mFallSpeed = 0.6f;
            s.mFlutter = 1.8f;
            s.mFallMelts = false;
            s.mFogOn = true;
            s.mFogFollowsFall = true;
            s.mFogDensity = 0.35f;
            break;
        case IDWeatherPreset::AcidRain:
            s.mPrecipitationOn = true;
            s.mPrecipitation = IDPrecipitation::Rain;
            s.mRainTint = LLColor3(0.62f, 0.9f, 0.18f);
            s.mRainOpacity = 1.2f;
            s.mLiquidThickness = 0.35f;
            s.mFogOn = true;
            s.mFogFollowsFall = true;
            s.mFogDensity = 0.3f;
            break;
        case IDWeatherPreset::DustStorm:
            s.mPrecipitationOn = false;
            s.mFogOn = true;
            s.mFogFollowsFall = false;
            s.mFogFollowSky = false;
            s.mFogColour = LLColor3(0.78f, 0.62f, 0.42f);
            s.mFogDensity = 0.75f;
            s.mFogHeight = 20.f;
            s.mFogDrift = 1.f;
            s.mWindOn = true;
            s.mWindMin = 0.45f;
            s.mWindMax = 0.85f;
            s.mDebrisOn = true;
            s.mDebrisKind = IDDebrisKind::Sand;
            s.mDebrisDensity = 0.8f;
            s.mTumbleweeds = true;
            break;
        case IDWeatherPreset::Autumn:
            s.mPrecipitationOn = false;
            s.mFogFollowsFall = false;
            s.mWindOn = true;
            s.mWindMin = 0.12f;
            s.mWindMax = 0.45f;
            s.mDebrisOn = true;
            s.mDebrisKind = IDDebrisKind::Leaves;
            s.mDebrisDensity = 0.6f;
            s.mTumbleweeds = false;
            break;
    }
}

LLSD toLLSD(const IDWeatherSettings& s)
{
    LLSD sd;
    sd["version"] = FORMAT_VERSION;
    sd["enabled"] = s.mEnabled;
    sd["precipitation_on"] = s.mPrecipitationOn;
    sd["precipitation"] = enumName(s.mPrecipitation, PRECIPITATION_NAMES);
    sd["amount"] = s.mAmount;
    sd["wind_on"] = s.mWindOn;
    sd["wind_min"] = s.mWindMin;
    sd["wind_max"] = s.mWindMax;
    sd["wind_follow_region"] = s.mWindFollowRegion;
    sd["wind_from"] = s.mWindFrom;
    sd["puddles"] = s.mPuddles;
    sd["puddle_distance"] = s.mPuddleDistance;
    sd["thunder"] = s.mThunder;
    sd["thunder_frequency"] = s.mThunderFrequency;
    sd["snow_size"] = s.mSnowSize;
    sd["snow_settles"] = s.mSnowSettles;
    sd["snow_distance"] = s.mSnowDistance;
    sd["snow_footprints"] = s.mSnowFootprints;
    sd["snow_footprints_reach"] = s.mSnowFootprintsReach;
    sd["snow_on_avatars"] = s.mSnowOnAvatars;
    sd["ice"] = s.mIce;
    sd["snow_deep"] = s.mSnowDeep;
    sd["snow_deep_reach"] = s.mSnowDeepReach;
    sd["aurora"] = s.mAurora;
    sd["aurora_intensity"] = s.mAuroraIntensity;
    sd["aurora_heading"] = s.mAuroraHeading;
    sd["aurora_height"] = s.mAuroraHeight;
    sd["aurora_colours"] = enumName(s.mAuroraColours, AURORA_NAMES);
    sd["fog_on"] = s.mFogOn;
    sd["fog_density"] = s.mFogDensity;
    sd["fog_height"] = s.mFogHeight;
    sd["fog_drift"] = s.mFogDrift;
    sd["fog_follow_sky"] = s.mFogFollowSky;
    sd["fog_colour"] = colourToLLSD(s.mFogColour);
    sd["fog_from_sky"] = s.mFogFromSky;
    sd["fog_tier"] = enumName(s.mFogTier, FOG_TIER_NAMES);
    sd["fog_anisotropy"] = s.mFogAnisotropy;
    sd["rain_tint"] = colourToLLSD(s.mRainTint);
    sd["rain_opacity"] = s.mRainOpacity;
    sd["liquid_thickness"] = s.mLiquidThickness;
    sd["snow_tint"] = colourToLLSD(s.mSnowTint);
    sd["snow_opacity"] = s.mSnowOpacity;
    sd["fall_speed"] = s.mFallSpeed;
    sd["flutter"] = s.mFlutter;
    sd["fall_melts"] = s.mFallMelts;
    sd["fog_follows_fall"] = s.mFogFollowsFall;
    sd["debris_on"] = s.mDebrisOn;
    sd["debris_kind"] = enumName(s.mDebrisKind, DEBRIS_NAMES);
    sd["debris_density"] = s.mDebrisDensity;
    sd["debris_stream"] = s.mDebrisStream;
    sd["tumbleweeds"] = s.mTumbleweeds;
    sd["quality"] = enumName(s.mQuality, QUALITY_NAMES);
    return sd;
}

IDWeatherSettings fromLLSD(const LLSD& sd)
{
    IDWeatherSettings d;
    if (!sd.isMap() || !sd.has("version") || sd["version"].asInteger() != FORMAT_VERSION)
    {
        return d;
    }

    IDWeatherSettings s;
    s.mEnabled = boolFrom(sd, "enabled", d.mEnabled);
    s.mPrecipitationOn = boolFrom(sd, "precipitation_on", d.mPrecipitationOn);
    s.mPrecipitation = enumFrom(sd["precipitation"], PRECIPITATION_NAMES, d.mPrecipitation);
    s.mAmount = floatFrom(sd, "amount", d.mAmount, 0.f, 1.f);
    s.mWindOn = boolFrom(sd, "wind_on", d.mWindOn);
    s.mWindMin = floatFrom(sd, "wind_min", d.mWindMin, 0.f, 1.f);
    s.mWindMax = floatFrom(sd, "wind_max", d.mWindMax, 0.f, 1.f);
    s.mWindFollowRegion = boolFrom(sd, "wind_follow_region", d.mWindFollowRegion);
    s.mWindFrom = degreesFrom(sd, "wind_from", d.mWindFrom);
    s.mPuddles = boolFrom(sd, "puddles", d.mPuddles);
    s.mPuddleDistance = floatFrom(sd, "puddle_distance", d.mPuddleDistance, 10.f, 256.f);
    s.mThunder = boolFrom(sd, "thunder", d.mThunder);
    s.mThunderFrequency = floatFrom(sd, "thunder_frequency", d.mThunderFrequency, 0.f, 1.f);
    s.mSnowSize = floatFrom(sd, "snow_size", d.mSnowSize, 0.f, 1.f);
    s.mSnowSettles = boolFrom(sd, "snow_settles", d.mSnowSettles);
    s.mSnowDistance = floatFrom(sd, "snow_distance", d.mSnowDistance, 20.f, 256.f);
    s.mSnowFootprints = boolFrom(sd, "snow_footprints", d.mSnowFootprints);
    s.mSnowFootprintsReach = floatFrom(sd, "snow_footprints_reach", d.mSnowFootprintsReach, 32.f, 64.f);
    s.mSnowFootprintsReach = clampF(std::round(s.mSnowFootprintsReach / 8.f) * 8.f, 32.f, 64.f);
    s.mSnowOnAvatars = boolFrom(sd, "snow_on_avatars", d.mSnowOnAvatars);
    s.mIce = boolFrom(sd, "ice", d.mIce);
    s.mSnowDeep = boolFrom(sd, "snow_deep", d.mSnowDeep);
    s.mSnowDeepReach = floatFrom(sd, "snow_deep_reach", d.mSnowDeepReach, 10.f, 40.f);
    s.mAurora = boolFrom(sd, "aurora", d.mAurora);
    s.mAuroraIntensity = floatFrom(sd, "aurora_intensity", d.mAuroraIntensity, 0.f, 1.f);
    s.mAuroraHeading = degreesFrom(sd, "aurora_heading", d.mAuroraHeading);
    s.mAuroraHeight = floatFrom(sd, "aurora_height", d.mAuroraHeight, 0.f, 1.f);
    s.mAuroraColours = enumFrom(sd["aurora_colours"], AURORA_NAMES, d.mAuroraColours);
    s.mFogOn = boolFrom(sd, "fog_on", d.mFogOn);
    s.mFogDensity = floatFrom(sd, "fog_density", d.mFogDensity, 0.f, 1.f);
    s.mFogHeight = floatFrom(sd, "fog_height", d.mFogHeight, 1.f, 60.f);
    s.mFogDrift = floatFrom(sd, "fog_drift", d.mFogDrift, 0.f, 1.f);
    s.mFogFollowSky = boolFrom(sd, "fog_follow_sky", d.mFogFollowSky);
    s.mFogColour = colourFrom(sd["fog_colour"], d.mFogColour);
    s.mFogFromSky = boolFrom(sd, "fog_from_sky", d.mFogFromSky);
    s.mFogTier = enumFrom(sd["fog_tier"], FOG_TIER_NAMES, d.mFogTier);
    s.mFogAnisotropy = floatFrom(sd, "fog_anisotropy", d.mFogAnisotropy, 0.f, 0.9f);
    s.mRainTint = colourFrom(sd["rain_tint"], d.mRainTint);
    s.mRainOpacity = floatFrom(sd, "rain_opacity", d.mRainOpacity, 0.f, 2.f);
    s.mLiquidThickness = floatFrom(sd, "liquid_thickness", d.mLiquidThickness, 0.f, 1.f);
    s.mSnowTint = colourFrom(sd["snow_tint"], d.mSnowTint);
    s.mSnowOpacity = floatFrom(sd, "snow_opacity", d.mSnowOpacity, 0.f, 2.f);
    s.mFallSpeed = floatFrom(sd, "fall_speed", d.mFallSpeed, 0.3f, 1.5f);
    s.mFlutter = floatFrom(sd, "flutter", d.mFlutter, 0.f, 3.f);
    s.mFallMelts = boolFrom(sd, "fall_melts", d.mFallMelts);
    s.mFogFollowsFall = boolFrom(sd, "fog_follows_fall", d.mFogFollowsFall);
    s.mDebrisOn = boolFrom(sd, "debris_on", d.mDebrisOn);
    s.mDebrisKind = enumFrom(sd["debris_kind"], DEBRIS_NAMES, d.mDebrisKind);
    s.mDebrisDensity = floatFrom(sd, "debris_density", d.mDebrisDensity, 0.f, 1.f);
    s.mDebrisStream = boolFrom(sd, "debris_stream", d.mDebrisStream);
    s.mTumbleweeds = boolFrom(sd, "tumbleweeds", d.mTumbleweeds);
    s.mQuality = enumFrom(sd["quality"], QUALITY_NAMES, d.mQuality);
    return s;
}

std::vector<std::string> IDWeatherPresets::list()
{
    std::vector<std::string> names;
    if (!LLFile::isdir(presetDir()))
    {
        return names;
    }
    LLDirIterator iter(presetDir(), "*.xml");
    std::string file;
    while (iter.next(file))
    {
        names.push_back(gDirUtilp->getBaseFileName(file, true));
    }
    std::sort(names.begin(), names.end());
    return names;
}

bool IDWeatherPresets::save(const std::string& raw_name, const IDWeatherSettings& s)
{
    const std::string name = tidyName(raw_name);
    if (!validName(name) || !ensureDir())
    {
        return false;
    }
    if (!LLFile::isfile(presetPath(name)) && list().size() >= SAVED_MAX)
    {
        return false;
    }

    IDWeatherSettings w = s;
    keepOwn(w, IDWeatherSettings());
    w.mEnabled = true;

    llofstream out(presetPath(name).c_str());
    if (!out.is_open())
    {
        return false;
    }
    LLSDSerialize::toPrettyXML(toLLSD(w), out);
    out.flush();
    return out.good();
}

bool IDWeatherPresets::load(const std::string& name, IDWeatherSettings& inout)
{
    if (!validName(name))
    {
        return false;
    }
    llifstream in(presetPath(name).c_str());
    if (!in.is_open())
    {
        return false;
    }
    LLSD sd;
    if (LLSDSerialize::fromXML(sd, in) == LLSDParser::PARSE_FAILURE
        || !sd.isMap() || sd["version"].asInteger() != FORMAT_VERSION)
    {
        return false;
    }
    IDWeatherSettings w = fromLLSD(sd);
    keepOwn(w, inout);
    w.mEnabled = true;
    inout = w;
    return true;
}

bool IDWeatherPresets::remove(const std::string& name)
{
    return validName(name) && LLFile::remove(presetPath(name)) == 0;
}


namespace
{
    constexpr F32 WIND_MAX = 18.f;
    constexpr F32 WIND_MIN_REGION_SQ = 0.09f;

    LLVector2 rotated(const LLVector2& v, F32 a)
    {
        const F32 c = std::cos(a);
        const F32 s = std::sin(a);
        return LLVector2(v.mV[VX] * c - v.mV[VY] * s, v.mV[VX] * s + v.mV[VY] * c);
    }
}

F32 idWeatherGustiness(F32 t)
{
    const F32 swell = 0.5f * std::sin(t * 0.071f + 0.4f) + 0.3f * std::sin(t * 0.163f + 2.1f);
    const F32 gust = 0.6f * std::sin(t * 0.53f + 1.3f) + 0.4f * std::sin(t * 1.37f + 4.0f);
    const F32 n = 0.5f + 0.5f * (0.6f * swell + 0.4f * gust) / 0.8f;
    return std::pow(std::min(std::max(n, 0.f), 1.f), 1.4f);
}

void IDWeatherWind::advance(F32 dt, F32 lo, F32 hi, const LLVector2* chosen_heading, const LLVector2& region_wind)
{
    dt = std::min(std::max(dt, 0.f), 0.25f);
    mClock += dt;

    bool have_to = false;
    LLVector2 to;
    if (chosen_heading)
    {
        to = *chosen_heading;
        have_to = true;
    }
    else if (region_wind.lengthSquared() > WIND_MIN_REGION_SQ)
    {
        to = region_wind;
        to.normalize();
        have_to = true;
    }
    if (have_to)
    {
        const F32 tau = chosen_heading ? 3.f : 20.f;
        const F32 k = 1.f - std::exp(-dt / tau);
        const F32 a = std::atan2(mHeading.mV[VX] * to.mV[VY] - mHeading.mV[VY] * to.mV[VX],
                                 mHeading.mV[VX] * to.mV[VX] + mHeading.mV[VY] * to.mV[VY]);
        LLVector2 h = rotated(mHeading, a * k);
        if (h.lengthSquared() > 1e-12f)
        {
            h.normalize();
            mHeading = h;
        }
        else
        {
            mHeading = to;
        }
    }

    lo = std::min(std::max(lo, 0.f), 1.f);
    hi = std::min(std::max(hi, 0.f), 1.f);
    const F32 range_lo = std::min(lo, hi);
    const F32 range_hi = std::max(lo, hi);
    const F32 t = mClock;
    mGust = idWeatherGustiness(t);
    const F32 level = range_lo + (range_hi - range_lo) * mGust;
    const F32 speed = WIND_MAX * std::pow(level, 1.5f);
    const F32 swing = (0.12f * std::sin(t * 0.23f + 0.7f) + 0.06f * std::sin(t * 0.71f)) * (0.6f + 0.4f * mGust);
    mNow = rotated(mHeading, swing) * speed;
    mDrift[0] += static_cast<F64>(mNow.mV[VX]) * dt;
    mDrift[1] += static_cast<F64>(mNow.mV[VY]) * dt;
}

IDWeather::IDWeather()
{
}

bool IDWeather::editable() const
{
    return RlvActions::canChangeEnvironment();
}

LLColor3 IDWeather::flashLight() const
{
    const F32 k = mLightningLight.mV[VW];
    if (gIDHeadless || gCubeSnapshot || k <= 0.001f)
    {
        return LLColor3::black;
    }
    return LLColor3(0.8f, 0.85f, 1.f) * k;
}

LLVector4 IDWeather::lightningGlow() const
{
    LLVector4 glow = mLightningLight;
    if (gIDHeadless || gCubeSnapshot)
    {
        glow.mV[VW] = 0.f;
    }
    return glow;
}

LLVector4 IDWeather::auroraLook() const
{
    const IDWeatherSettings& s = inEffect();
    if (gIDHeadless || !s.mAurora)
    {
        return LLVector4(0.f, 0.f, 0.f, 0.f);
    }
    F32 heading = fmodf(s.mAuroraHeading - 90.f, 360.f);
    if (heading < 0.f)
    {
        heading += 360.f;
    }
    return LLVector4(0.08f + 0.92f * llclamp(s.mAuroraIntensity, 0.f, 1.f), heading * DEG_TO_RAD, llclamp(s.mAuroraHeight, 0.f, 1.f),
                     (F32)(U8)s.mAuroraColours);
}

F32 IDWeather::auroraNight() const
{
    LLVector3 sun = LLEnvironment::instance().getSunDirection();
    sun.normalize();
    const F32 t = llclamp((sun.mV[VZ] + 0.2f) / 0.2f, 0.f, 1.f);
    return 1.f - t * t * (3.f - 2.f * t);
}

bool IDWeather::windInEffect() const
{
    if (gIDHeadless)
    {
        return false;
    }
    const IDWeatherSettings& s = inEffect();
    return s.mEnabled && s.mWindOn;
}

F32 IDWeather::weatherGust() const
{
    if (!windInEffect())
    {
        return 0.f;
    }
    const IDWeatherSettings& s = inEffect();
    const F32 lo = llclamp(s.mWindMin, 0.f, 1.f);
    const F32 hi = llclamp(s.mWindMax, 0.f, 1.f);
    return mWind.mGust * llclamp(std::fabs(hi - lo) * 4.f, 0.f, 1.f);
}

F32 IDWeather::sandBlowing() const
{
    const IDWeatherSettings& s = inEffect();
    if (!(s.mEnabled && s.mDebrisOn && s.mDebrisKind == IDDebrisKind::Sand) || mRainLook.mRain > 0.f)
    {
        return 0.f;
    }
    return llclamp(s.mDebrisDensity, 0.f, 1.f);
}

namespace
{
    // AV debris.rs REACH: debris lives this far from the camera, inside the shelter map
    constexpr F32 DEBRIS_REACH = 38.f;

    F32 debrisMeanLife(IDDebrisKind kind)
    {
        switch (kind)
        {
            case IDDebrisKind::Sand: return 3.f;
            case IDDebrisKind::Paper: return 32.f;
            case IDDebrisKind::Embers: return 6.f;
            case IDDebrisKind::Leaves:
            case IDDebrisKind::Motes:
            default: return 30.f;
        }
    }

    F32 debrisWantedShare(IDDebrisKind kind, F32 density, const LLVector2& wind, F32 gust)
    {
        const F32 windy = llclamp(wind.length() / 8.f, 0.f, 1.f);
        F32 base;
        switch (kind)
        {
            case IDDebrisKind::Sand: base = (0.1f + 0.9f * windy) * 0.45f; break;
            case IDDebrisKind::Paper: base = windy; break;
            case IDDebrisKind::Motes: base = 0.1f * (1.f - 0.7f * windy); break;
            default: base = 0.15f + 0.85f * windy; break;
        }
        return llclamp(llclamp(density, 0.f, 1.f) * base * (0.6f + 0.8f * llclamp(gust, 0.f, 1.f)), 0.f, 0.95f);
    }
}

void IDWeather::updateDebrisLook()
{
    const IDWeatherSettings& s = inEffect();
    IDDebrisLook& look = mDebrisLook;
    if (!(s.mEnabled && s.mDebrisOn))
    {
        look = IDDebrisLook();
        return;
    }
    LLVector2 wind = windInEffect() ? mWind.mNow : LLVector2(gWindVec.mV[VX], gWindVec.mV[VY]);
    if (!std::isfinite(wind.mV[VX]) || !std::isfinite(wind.mV[VY]))
    {
        wind.setZero();
    }
    look.mKind = static_cast<U32>(s.mDebrisKind) + 1;
    look.mStream = s.mDebrisStream;
    look.mWind = wind;
    look.mGust = llclamp(weatherGust(), 0.f, 1.f);
    look.mShare = debrisWantedShare(s.mDebrisKind, s.mDebrisDensity, wind, look.mGust);
    look.mLife = debrisMeanLife(s.mDebrisKind);
    switch (s.mDebrisKind)
    {
        case IDDebrisKind::Sand: look.mNear = 1.f; look.mFar = 14.f; break;
        case IDDebrisKind::Motes: look.mNear = 0.8f; look.mFar = 8.f; break;
        default: look.mNear = 8.f; look.mFar = DEBRIS_REACH - 2.f; break;
    }
}

LLVector3 IDWeather::effectWind() const
{
    return LLVector3(mWind.mNow.mV[VX], mWind.mNow.mV[VY], 0.f) * mWindScale;
}

void IDWeather::setSettings(const IDWeatherSettings& s)
{
    if (!editable())
    {
        syncEnabledSetting();
        return;
    }
    const bool switched_off = mSettings.mEnabled && !s.mEnabled;
    mSettings = s;
    if (switched_off)
    {
        cleanGround();
    }
    gSavedSettings.setLLSD("IDWeatherState", toLLSD(s));
    refreshInEffect();
    syncEnabledSetting();
    mChanged();
}

void IDWeather::refreshInEffect()
{
    mInEffect = idWeatherInEffect(mFrozen ? mFrozenSettings : mSettings);
}

void IDWeather::syncEnabledSetting()
{
    if (gSavedSettings.getBOOL("IDWeatherEnabled") == mSettings.mEnabled)
    {
        return;
    }
    mSyncingEnabled = true;
    gSavedSettings.setBOOL("IDWeatherEnabled", mSettings.mEnabled);
    mSyncingEnabled = false;
}

bool idWeatherSnowing(const IDWeatherSettings& s)
{
    return s.mPrecipitation == IDPrecipitation::Snow;
}

F32 idWeatherRain(const IDWeatherSettings& s)
{
    return idWeatherSnowing(s) ? 0.f : llclamp(s.mAmount, 0.f, 1.f);
}

F32 idWeatherFall(const IDWeatherSettings& s)
{
    return idWeatherSnowing(s) ? llclamp(s.mAmount, 0.f, 1.f) : idWeatherRain(s);
}

F32 idWeatherFlakeScale(const IDWeatherSettings& s)
{
    return 0.5f * std::pow(4.f, llclamp(s.mSnowSize, 0.f, 1.f));
}

namespace
{
    F32 srgbToLinear(F32 c)
    {
        c = llclamp(c, 0.f, 1.f);
        return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
    }

    F32 rainShare(IDWeatherQuality q)
    {
        switch (q)
        {
            case IDWeatherQuality::Low: return 0.45f;
            case IDWeatherQuality::Medium: return 0.7f;
            default: return 1.f;
        }
    }
}

LLColor4 idWeatherLinearTint(const LLColor3& srgb, F32 opacity)
{
    return LLColor4(srgbToLinear(srgb.mV[VX]), srgbToLinear(srgb.mV[VY]), srgbToLinear(srgb.mV[VZ]), llclamp(opacity, 0.f, 2.f));
}

namespace
{
    constexpr F32 THUNDER_NEAREST = 300.f;
    constexpr F32 THUNDER_FARTHEST = 6000.f;
    constexpr F32 BOLT_FARTHEST = 4500.f;
    constexpr F32 SHORTEST_WAIT = 2.f;
    constexpr F32 LONGEST_WAIT = 480.f;
    constexpr F32 SOUND_SPEED = 343.f;
    constexpr F32 CRACK_FARTHEST = 700.f;
    constexpr F32 CRACK_MUFFLE = 0.25f;
    constexpr F64 FLASH_LIFE = 1.5;

    F32 thunderMeanInterval(F32 rain, F32 frequency)
    {
        const F32 t = llclamp((rain - IDThunder::MIN_RAIN) / (1.f - IDThunder::MIN_RAIN), 0.f, 1.f);
        const F32 f = llclamp(frequency, 0.f, 1.f);
        return 70.f * std::pow(10.f / 70.f, t) * std::pow(4.f, 1.f - 2.f * f);
    }

    U32 thunderClipFor(F32 d, F32 r)
    {
        if (d < CRACK_FARTHEST)
        {
            return std::min(static_cast<U32>(r * 2.99f), 2u);
        }
        if (d < 3000.f)
        {
            return r < 0.8f ? 3u : 4u;
        }
        return r < 0.6f ? 4u : 3u;
    }

    LLColor4 boltTint(const U8 (&near_srgb)[3], const U8 (&far_srgb)[3], F32 air)
    {
        F32 c[3];
        for (S32 i = 0; i < 3; ++i)
        {
            const F32 a = near_srgb[i];
            const F32 b = far_srgb[i];
            c[i] = srgbToLinear(std::floor(b + (a - b) * air) / 255.f);
        }
        return LLColor4(c[0], c[1], c[2], 1.f);
    }
}

IDThunder::IDThunder()
{
    const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    mSeed = (ns > 0 ? static_cast<U64>(ns) : 0x9e3779b9ull) | 1ull;
}

F32 IDThunder::rand()
{
    mSeed ^= mSeed << 13;
    mSeed ^= mSeed >> 7;
    mSeed ^= mSeed << 17;
    return static_cast<F32>(mSeed >> 40) / static_cast<F32>(1u << 24);
}

F32 IDThunder::signed1()
{
    return rand() * 2.f - 1.f;
}

std::vector<LLVector3> IDThunder::jagged(const LLVector3& a, const LLVector3& b, U32 depth, F32 rough)
{
    std::vector<LLVector3> pts{ a, b };
    std::vector<LLVector3> next;
    for (U32 d = 0; d < depth; ++d)
    {
        next.clear();
        next.reserve(pts.size() * 2);
        for (size_t i = 0; i + 1 < pts.size(); ++i)
        {
            const LLVector3& p = pts[i];
            const LLVector3& q = pts[i + 1];
            const F32 len = dist_vec(p, q);
            const F32 x = signed1();
            const F32 y = signed1() * 0.6f;
            const F32 z = signed1() * 0.25f;
            next.push_back(p);
            next.push_back((p + q) * 0.5f + LLVector3(x, y, z) * (len * rough));
        }
        next.push_back(pts.back());
        pts.swap(next);
    }
    return pts;
}

void IDThunder::buildBolt(std::vector<Segment>& out)
{
    const F32 tx = signed1() * 150.f;
    const F32 ty = signed1() * 100.f;
    const F32 tz = 1200.f + rand() * 800.f;
    const LLVector3 top(tx, ty, tz);
    const LLVector3 ground(signed1() * 200.f, 0.f, 0.f);
    const std::vector<LLVector3> channel = jagged(top, ground, 6, 0.22f);
    for (size_t i = 0; i + 1 < channel.size(); ++i)
    {
        out.push_back({ channel[i], channel[i + 1], 1.f, false });
    }
    const S32 forks = 2 + static_cast<S32>(rand() * 3.99f);
    for (S32 n = 0; n < forks; ++n)
    {
        const size_t i = static_cast<size_t>(rand() * static_cast<F32>(channel.size()) * 0.66f);
        const LLVector3 start = channel[std::min(i, channel.size() - 1)];
        const F32 length = tz * (0.15f + rand() * 0.3f);
        const F32 ox = signed1();
        const F32 oy = signed1() * 0.5f;
        const F32 oz = -(0.8f + rand() * 0.8f);
        LLVector3 dir(ox, oy, oz);
        dir.normalize();
        LLVector3 end = start + dir * length;
        end.mV[VZ] = std::max(end.mV[VZ], 0.f);
        const std::vector<LLVector3> path = jagged(start, end, 4, 0.25f);
        const F32 last = static_cast<F32>(path.size() - 1);
        for (size_t k = 0; k + 1 < path.size(); ++k)
        {
            out.push_back({ path[k], path[k + 1], 0.55f * (1.f - 0.7f * static_cast<F32>(k) / last), true });
        }
    }
}

void IDThunder::strike(F64 now, F32 d)
{
    const F32 angle = rand() * F_TWO_PI;
    Flash f;
    f.mAt = now;
    f.mFrom.set(std::cos(angle), std::sin(angle));
    f.mDistance = d;
    const F32 bright = llclamp(1400.f / (400.f + d), 0.15f, 1.6f);
    const S32 n = 2 + static_cast<S32>(rand() * 2.99f);
    f.mLeader = 0.05f + rand() * 0.07f;
    F32 t = f.mLeader;
    for (S32 i = 0; i < n; ++i)
    {
        const F32 amp = i == 0 ? 1.f : 0.4f + rand() * 0.6f;
        f.mStrokes.emplace_back(t, amp * bright);
        t += 0.04f + rand() * 0.14f;
    }
    if (d <= BOLT_FARTHEST && rand() < 0.85f)
    {
        buildBolt(f.mBolt);
    }

    Pending p;
    p.mAt = now + d / SOUND_SPEED;
    p.mClap.mClip = thunderClipFor(d, rand());
    p.mClap.mGain = llclamp(1500.f / (500.f + d), 0.12f, 1.f);
    p.mClap.mMuffle = llclamp((d - 800.f) / 5000.f, 0.f, 0.7f);
    if (p.mClap.mClip <= 2)
    {
        p.mClap.mMuffle = std::max(p.mClap.mMuffle, CRACK_MUFFLE);
    }
    p.mClap.mFrom = f.mFrom;
    mClaps.push_back(p);
    mFlashes.push_back(std::move(f));
}

void IDThunder::strikeAt(F64 now, F32 distance)
{
    strike(now, llclamp(distance, THUNDER_NEAREST, THUNDER_FARTHEST));
}

void IDThunder::update(F64 now, bool enabled, F32 rain, F32 frequency)
{
    const bool active = enabled && rain >= MIN_RAIN;
    if (!active)
    {
        mScheduled = false;
    }
    else if (!mScheduled)
    {
        F32 wait = -std::log(std::max(rand(), 1e-4f)) * thunderMeanInterval(rain, frequency);
        if (!mWasActive)
        {
            wait = std::min(wait, 3.f + rand() * 5.f);
        }
        mNext = now + llclamp(wait, SHORTEST_WAIT, LONGEST_WAIT);
        mScheduled = true;
    }
    else if (now >= mNext)
    {
        mScheduled = false;
        strike(now, THUNDER_NEAREST * std::pow(THUNDER_FARTHEST / THUNDER_NEAREST, rand()));
    }
    mWasActive = active;

    mFlashes.erase(std::remove_if(mFlashes.begin(), mFlashes.end(),
                                  [now](const Flash& f) { return now - f.mAt > FLASH_LIFE; }),
                   mFlashes.end());
    F32 flash = 0.f;
    F32 brightest = 0.f;
    for (const Flash& f : mFlashes)
    {
        const F32 t = static_cast<F32>(std::max(now - f.mAt, 0.0));
        F32 lit = 0.f;
        for (const auto& [at, amp] : f.mStrokes)
        {
            if (t >= at)
            {
                const F32 k = t - at;
                lit += amp * (std::exp(-k / 0.06f) + 0.25f * std::exp(-k / 0.4f));
            }
        }
        if (lit > brightest)
        {
            brightest = lit;
            const F32 height = std::sin(std::atan(1500.f / std::max(f.mDistance, 1.f)));
            mFlashAt.set(f.mFrom.mV[VX], f.mFrom.mV[VY], height);
        }
        flash += lit;
    }
    mFlash = flash;
}

void IDThunder::takeDue(F64 now, std::vector<IDThunderClap>& out)
{
    auto later = std::stable_partition(mClaps.begin(), mClaps.end(), [now](const Pending& p) { return now >= p.mAt; });
    for (auto it = mClaps.begin(); it != later; ++it)
    {
        out.push_back(it->mClap);
    }
    mClaps.erase(mClaps.begin(), later);
}

bool IDThunder::rumbling(F64) const
{
    return !mClaps.empty();
}

void IDThunder::bolts(F64 now, const LLVector3& eye_agent, F32 ground_z, F32 reach, std::vector<IDBoltSegment>& out) const
{
    static const U8 CORE_NEAR[3] = { 240, 242, 255 };
    static const U8 CORE_FAR[3] = { 185, 192, 225 };
    static const U8 HALO_NEAR[3] = { 150, 160, 255 };
    static const U8 HALO_FAR[3] = { 130, 138, 190 };

    for (const Flash& f : mFlashes)
    {
        if (f.mBolt.empty())
        {
            continue;
        }
        const F32 t = static_cast<F32>(std::max(now - f.mAt, 0.0));
        const F32 top = std::max(f.mBolt.front().mA.mV[VZ], 1.f);
        const F32 amp0 = std::max(f.mStrokes.front().second, 1e-3f);
        F32 channel = 0.f;
        F32 fork = 0.f;
        for (size_t i = 0; i < f.mStrokes.size(); ++i)
        {
            const auto& [at, amp] = f.mStrokes[i];
            if (t >= at)
            {
                const F32 k = t - at;
                const F32 lit = (amp / amp0) * (std::exp(-k / 0.045f) + 0.15f * std::exp(-k / 0.25f));
                channel += lit;
                if (i == 0)
                {
                    fork += lit;
                }
            }
        }
        const bool leading = t < f.mLeader;
        if (!leading && channel < 0.02f)
        {
            continue;
        }

        const LLVector2& from = f.mFrom;
        const LLVector2 across(-from.mV[VY], from.mV[VX]);
        const LLVector3 base(eye_agent.mV[VX] + from.mV[VX] * f.mDistance,
                             eye_agent.mV[VY] + from.mV[VY] * f.mDistance, ground_z);
        auto world = [&](const LLVector3& p)
        {
            return base + LLVector3(across.mV[VX] * p.mV[VX] + from.mV[VX] * p.mV[VY],
                                    across.mV[VY] * p.mV[VX] + from.mV[VY] * p.mV[VY], p.mV[VZ]);
        };
        F32 farthest = 1.f;
        for (const Segment& s : f.mBolt)
        {
            farthest = std::max(farthest, std::max(dist_vec(world(s.mA), eye_agent), dist_vec(world(s.mB), eye_agent)));
        }
        const F32 scale = std::min(reach * 0.97f / farthest, 1.f);
        auto place = [&](const LLVector3& p) { return eye_agent + (world(p) - eye_agent) * scale; };

        const F32 air = std::exp(-f.mDistance / 3500.f);
        const F32 dim = 0.35f + 0.65f * air;
        const LLColor4 core = boltTint(CORE_NEAR, CORE_FAR, air);
        const LLColor4 halo = boltTint(HALO_NEAR, HALO_FAR, air);
        const F32 width = (2.f + f.mDistance * 0.0025f) * scale;

        for (const Segment& s : f.mBolt)
        {
            F32 lit;
            if (leading)
            {
                const F32 reached = f.mLeader * (top - std::min(s.mA.mV[VZ], s.mB.mV[VZ])) / top;
                lit = t < reached ? 0.f : 0.25f;
            }
            else
            {
                lit = s.mFork ? fork : channel;
            }
            lit *= s.mWeight * dim;
            if (lit < 0.02f)
            {
                continue;
            }
            const LLVector3 a = place(s.mA);
            const LLVector3 b = place(s.mB);
            const LLVector3 half = (b - a) * 0.54f;
            const LLVector3 mid = (a + b) * 0.5f;
            IDBoltSegment seg;
            seg.mA = mid - half;
            seg.mB = mid + half;
            seg.mCore = core;
            seg.mHalo = halo;
            seg.mWidth = width * std::max(s.mWeight, 0.35f);
            seg.mCoreAlpha = std::min(lit, 1.f);
            seg.mHaloAlpha = std::min(lit, 1.f) * 90.f / 255.f;
            seg.mCoreGlow = 2.f * lit;
            seg.mHaloGlow = 0.5f * lit;
            out.push_back(seg);
        }
    }
}

namespace
{
    constexpr F32 WET_DRY = 0.02f;
    constexpr F32 WET_SNAP = 8.f;
    constexpr F32 SOAK_SECS = 8.f;
    constexpr F32 DRY_SECS = 120.f;
    constexpr F32 FILL_SECS = 25.f;
    constexpr F32 DRAIN_SECS = 150.f;
    constexpr F32 SNOW_FILL_SECS = 600.f;
    constexpr F32 SNOW_MELT_SECS = 900.f;
    constexpr F32 SNOW_RAIN_MELT_SECS = 120.f;

    F32 wetExtentFor(F32 reach)
    {
        for (const F32 e : { 128.f, 256.f, 512.f })
        {
            if (e * 0.5f - WET_SNAP * 0.5f >= reach)
            {
                return e;
            }
        }
        return 512.f;
    }
}

namespace
{
    // AV tumbleweeds.rs
    constexpr F32 TUMBLEWEED_SPAWN_AT = 36.f;
    constexpr F32 TUMBLEWEED_GONE_AT = 46.f;
    constexpr F32 TUMBLEWEED_STUCK_MAX = 25.f;
    constexpr F32 TUMBLEWEED_CALM = 2.f;
    constexpr F32 TUMBLEWEED_MAX_STEP = 0.1f;

    LLTrace::BlockTimerStatHandle FTM_ID_WEATHER_TUMBLEWEEDS_STEP("ID Weather Tumbleweeds Step");
}

F32 IDWeatherTumbleweeds::rand()
{
    U64 x = llmax(mRng, (U64)1);
    x ^= x >> 12;
    x ^= x << 25;
    x ^= x >> 27;
    mRng = x;
    return (F32)((x * 0x2545f4914f6cdd1dull) >> 40) / (F32)(1u << 24);
}

void IDWeatherTumbleweeds::clear()
{
    mWeeds.clear();
    mLast = -1.0;
}

void IDWeatherTumbleweeds::update(F64 now, bool on, const LLVector2& wind, F32 gust)
{
    if (!on || !gAgent.getRegion())
    {
        clear();
        return;
    }
    LL_RECORD_BLOCK_TIME(FTM_ID_WEATHER_TUMBLEWEEDS_STEP);
    if (mLast < 0.0)
    {
        const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
        mRng = 0x9e3779b97f4a7c15ull ^ (ns > 0 ? static_cast<U64>(ns) : 1ull);
    }
    const F32 dt = mLast >= 0.0 ? llclamp((F32)(now - mLast), 0.f, TUMBLEWEED_MAX_STEP) : 0.f;
    mLast = now;

    const LLViewerCamera& camera = *LLViewerCamera::getInstance();
    const LLVector3d eye = gAgent.getPosGlobalFromAgent(camera.getOrigin());
    const LLVector3 forward = camera.getAtAxis();
    const F32 cos_view = std::cos(camera.getView() * 0.95f);
    auto in_view = [&](const LLVector3d& p)
    {
        const LLVector3 to(p - eye);
        const F32 d = to.length();
        return d < 60.f && to * forward > d * cos_view;
    };

    mNextSpawn -= dt;
    const F32 wind_speed = wind.length();
    if (mWeeds.size() < MAX && wind_speed > TUMBLEWEED_CALM && mNextSpawn <= 0.f)
    {
        mNextSpawn = 2.f + 6.f * rand();
        const LLVector2 dir = wind / wind_speed;
        const F32 across = (rand() - 0.5f) * 30.f;
        const F32 back = TUMBLEWEED_SPAWN_AT * (0.85f + 0.15f * rand());
        const LLVector3d at(eye.mdV[VX] - dir.mV[VX] * back - dir.mV[VY] * across,
                            eye.mdV[VY] - dir.mV[VY] * back + dir.mV[VX] * across, eye.mdV[VZ] + 30.0);
        const F32 radius = 0.25f + 0.25f * rand();
        const LLVector3 at_agent = gAgent.getPosAgentFromGlobal(at);
        if (const std::optional<F32> ground = IDWeatherRays::groundBelow(at_agent, 80.f))
        {
            const LLVector3 pos_agent(at_agent.mV[VX], at_agent.mV[VY], *ground + radius);
            const LLVector3d pos = gAgent.getPosGlobalFromAgent(pos_agent);
            if (!in_view(pos) && !IDWeatherRays::coveredAbove(pos_agent + LLVector3(0.f, 0.f, radius), 60.f))
            {
                Weed w;
                w.mId = mNextId++;
                w.mVariant = (U32)(rand() * (F32)VARIANTS) % VARIANTS;
                w.mRot = glm::angleAxis(rand() * F_TWO_PI, glm::vec3(0.f, 0.f, 1.f));
                w.mPos = pos;
                w.mVel.set(wind.mV[VX] * 0.4f, wind.mV[VY] * 0.4f, 0.f);
                w.mRadius = radius;
                LL_DEBUGS("IDWeather") << "Tumbleweeds: one starts " << LLVector3(pos - eye).length() << " m upwind ("
                                       << pos_agent.mV[VX] << ", " << pos_agent.mV[VY] << "), radius " << radius << " m" << LL_ENDL;
                mWeeds.push_back(w);
            }
        }
    }

    size_t i = 0;
    while (i < mWeeds.size())
    {
        const bool big_bounce = gust > 0.8f && rand() < dt * 0.4f;
        const F32 bounce_up = 2.f + 2.5f * rand();
        const F32 nudge = (rand() - 0.5f) * 2.f;
        Weed& w = mWeeds[i];
        step(w, dt, wind, gust, big_bounce ? &bounce_up : nullptr, nudge);
        const LLVector3d to = w.mPos - eye;
        const F32 off = (F32)std::sqrt(to.mdV[VX] * to.mdV[VX] + to.mdV[VY] * to.mdV[VY]);
        const bool downwind = to.mdV[VX] * wind.mV[VX] + to.mdV[VY] * wind.mV[VY] > 0.0;
        const bool stuck = w.mStuck > TUMBLEWEED_STUCK_MAX;
        if (((off > TUMBLEWEED_GONE_AT && downwind) || off > TUMBLEWEED_GONE_AT * 1.5f || stuck) && !in_view(w.mPos))
        {
            LL_DEBUGS("IDWeather") << "Tumbleweeds: one goes " << off << " m away" << (stuck ? ", stuck against a wall" : "") << LL_ENDL;
            w = mWeeds.back();
            mWeeds.pop_back();
            continue;
        }
        ++i;
    }
}

void IDWeatherTumbleweeds::step(Weed& w, F32 dt, const LLVector2& wind, F32 gust, const F32* bounce, F32 nudge)
{
    if (dt <= 0.f)
    {
        return;
    }
    const F32 r = w.mRadius;
    const LLVector3 from = gAgent.getPosAgentFromGlobal(w.mPos);
    const std::optional<F32> ground = IDWeatherRays::groundBelow(from + LLVector3(0.f, 0.f, r + 1.f), r + 6.f);
    const bool on_ground = ground && from.mV[VZ] - r <= *ground + 0.03f;
    const LLVector2 target = wind * (0.45f + 0.45f * gust);
    const F32 k = on_ground ? 1.2f : 0.4f;
    const F32 ease = 1.f - std::exp(-k * dt);
    LLVector3 v = w.mVel;
    v.mV[VX] += (target.mV[VX] - v.mV[VX]) * ease;
    v.mV[VY] += (target.mV[VY] - v.mV[VY]) * ease;
    v.mV[VZ] -= 9.81f * dt;
    if (on_ground && bounce)
    {
        v.mV[VZ] = *bounce;
    }
    const F32 ahead = std::sqrt(v.mV[VX] * v.mV[VX] + v.mV[VY] * v.mV[VY]);
    if (ahead > 0.05f)
    {
        const LLVector3 dir(v.mV[VX] / ahead, v.mV[VY] / ahead, 0.f);
        if (IDWeatherRays::obstacleAhead(from, dir, r + ahead * dt + 0.05f))
        {
            if (gust > 0.7f)
            {
                const F32 along = std::copysign(1.f, nudge) * ahead * 0.5f;
                v.mV[VX] = -dir.mV[VY] * along;
                v.mV[VY] = dir.mV[VX] * along;
            }
            else
            {
                v.mV[VX] = 0.f;
                v.mV[VY] = 0.f;
            }
            w.mStuck += dt;
        }
        else
        {
            w.mStuck = 0.f;
        }
    }
    LLVector3 pos = from + v * dt;
    const std::optional<F32> below = IDWeatherRays::groundBelow(pos + LLVector3(0.f, 0.f, r + 1.f), r + 6.f);
    if (below && pos.mV[VZ] - r < *below)
    {
        const F32 rise = *below + r - pos.mV[VZ];
        pos.mV[VZ] = *below + r;
        if (v.mV[VZ] < -1.f)
        {
            v.mV[VZ] = -v.mV[VZ] * 0.35f;
        }
        else
        {
            v.mV[VZ] = llmin(rise / dt, 3.f) * 0.5f;
        }
    }
    const F32 speed = std::sqrt(v.mV[VX] * v.mV[VX] + v.mV[VY] * v.mV[VY]);
    if (speed > 1e-3f)
    {
        const glm::vec3 axis(-v.mV[VY] / speed, v.mV[VX] / speed, 0.f);
        w.mRot = glm::normalize(glm::angleAxis(speed * dt / r, axis) * w.mRot);
    }
    w.mPos += LLVector3d(pos - from);
    w.mVel = v;
}

namespace
{
    // AV avatar_snow.rs
    constexpr F32 AVATAR_SNOW_REACH = 64.f;
    constexpr F32 AVATAR_SNOW_COVER = 60.f;
    constexpr F32 AVATAR_SNOW_ABOVE = 0.35f;
    constexpr F64 AVATAR_SNOW_LOOK = 2.0;
    constexpr F32 AVATAR_SNOW_SHARE = 0.3f;
    constexpr size_t AVATAR_SNOW_GATHERING = 16;
    constexpr F32 GATHER_UP = 0.5f;
    constexpr F32 GATHER_FULL = 0.9f;
    constexpr F32 SLIDE_UP = 0.17f;
    constexpr F32 SLIDE_SLOW = 20.f;
    constexpr F32 SLIDE_FAST = 1.5f;
    constexpr S32 AVATAR_SNOW_RAYS_PER_FRAME = 12;

    struct AvatarSnowVolume
    {
        const char* mName;
        U32 mRegion;
        F32 mPad;
    };

    constexpr AvatarSnowVolume AVATAR_SNOW_VOLUMES[IDWeatherAvatarSnow::VOLUMES] = {
        { "PELVIS", 0, 0.05f },       { "BUTT", 0, 0.05f },         { "BELLY", 1, 0.05f },        { "LOWER_BACK", 1, 0.05f },
        { "CHEST", 2, 0.05f },        { "LEFT_PEC", 2, 0.04f },     { "RIGHT_PEC", 2, 0.04f },    { "UPPER_BACK", 2, 0.05f },
        { "NECK", 3, 0.05f },         { "HEAD", 4, 0.12f },         { "L_CLAVICLE", 5, 0.05f },   { "L_UPPER_ARM", 6, 0.05f },
        { "L_LOWER_ARM", 7, 0.04f },  { "L_HAND", 8, 0.03f },       { "R_CLAVICLE", 9, 0.05f },   { "R_UPPER_ARM", 10, 0.05f },
        { "R_LOWER_ARM", 11, 0.04f }, { "R_HAND", 12, 0.03f },      { "L_UPPER_LEG", 13, 0.05f }, { "L_LOWER_LEG", 14, 0.05f },
        { "L_FOOT", 15, 0.05f },      { "R_UPPER_LEG", 16, 0.05f }, { "R_LOWER_LEG", 17, 0.05f }, { "R_FOOT", 18, 0.05f },
    };

    struct AvatarSnowFrame
    {
        LLVector3 mAxis[3];
        LLVector3 mOrigin;
        bool mValid = false;
    };

    struct Volume
    {
        LLVector3 mAxis[3];
        LLVector3 mCentre;
    };

    bool volumeFrom(const LLMatrix4& m, Volume& out)
    {
        for (S32 r = 0; r < 4; ++r)
        {
            for (S32 c = 0; c < 3; ++c)
            {
                if (!std::isfinite(m.mMatrix[r][c]))
                {
                    return false;
                }
            }
        }
        for (S32 i = 0; i < 3; ++i)
        {
            out.mAxis[i].set(m.mMatrix[i][0], m.mMatrix[i][1], m.mMatrix[i][2]);
        }
        out.mCentre.set(m.mMatrix[3][0], m.mMatrix[3][1], m.mMatrix[3][2]);
        return true;
    }

    F32 step(F32 amount, F32 dt, F32 up, F32 snow, F32 rain, bool open)
    {
        F32 next;
        if (up < SLIDE_UP)
        {
            const F32 t = llclamp((SLIDE_UP - up) / (SLIDE_UP + 0.5f), 0.f, 1.f);
            next = amount - dt * (1.f / SLIDE_SLOW + t * t * (1.f / SLIDE_FAST - 1.f / SLIDE_SLOW));
        }
        else if (snow > 0.f && open && up > GATHER_UP)
        {
            const F32 w = llclamp((up - GATHER_UP) / (GATHER_FULL - GATHER_UP), 0.f, 1.f);
            next = amount + dt * w * (0.2f + snow) / 72.f;
        }
        else if (rain > 0.f)
        {
            next = amount - dt / 60.f;
        }
        else if (open && up > GATHER_UP)
        {
            next = amount - dt / 300.f;
        }
        else
        {
            next = amount - dt / 120.f;
        }
        return llclamp(next, 0.f, 1.f);
    }

    void regionFrames(LLVOAvatar& avatar, const S32* ids, AvatarSnowFrame (&frames)[IDWeatherAvatarSnow::REGIONS])
    {
        bool done[IDWeatherAvatarSnow::REGIONS] = {};
        for (U32 v = 0; v < IDWeatherAvatarSnow::VOLUMES; ++v)
        {
            const U32 r = AVATAR_SNOW_VOLUMES[v].mRegion;
            if (done[r])
            {
                continue;
            }
            done[r] = true;
            AvatarSnowFrame& f = frames[r];
            f.mValid = false;
            LLJoint* joint = avatar.mCollisionVolumes[ids[v]].getParent();
            if (!joint)
            {
                continue;
            }
            Volume m;
            if (!volumeFrom(joint->getWorldMatrix(), m))
            {
                continue;
            }
            bool ok = true;
            for (S32 k = 0; k < 3; ++k)
            {
                const F32 len = m.mAxis[k].length();
                if (!(len >= 1e-6f))
                {
                    ok = false;
                    break;
                }
                f.mAxis[k] = m.mAxis[k] / len;
            }
            f.mOrigin = m.mCentre;
            f.mValid = ok;
        }
    }

    U64 avatarSnowStagger(const LLUUID& id)
    {
        U64 m = 0;
        for (S32 i = 0; i < UUID_BYTES; ++i)
        {
            m = (m * 256 + id.mData[i]) % 2000;
        }
        return m;
    }

    LLTrace::BlockTimerStatHandle FTM_ID_WEATHER_AVATAR_SNOW("ID Weather Avatar Snow");
}

F32 IDWeatherAvatarSnow::Snowed::most() const
{
    F32 m = 0.f;
    for (const auto& region : mSides)
    {
        for (const F32 side : region)
        {
            m = std::max(m, side);
        }
    }
    return m;
}

void IDWeatherAvatarSnow::clear()
{
    mAvatars.clear();
    mVolumeIds.clear();
    mCandidates.clear();
    mTexels.clear();
    mRows = 0;
    mLast = -1.0;
}

bool IDWeatherAvatarSnow::isClear() const
{
    for (const auto& entry : mAvatars)
    {
        if (entry.second.most() > 0.f)
        {
            return false;
        }
    }
    return true;
}

void IDWeatherAvatarSnow::update(F64 now, F32 snow, F32 rain)
{
    LL_RECORD_BLOCK_TIME(FTM_ID_WEATHER_AVATAR_SNOW);
    const F32 dt = mLast >= 0.0 ? llclamp((F32)(now - mLast), 0.f, 1.f) : 0.f;
    mLast = now;
    ++mFrame;
    const LLVector3 eye = gAgentCamera.getCameraPositionAgent();

    mCandidates.clear();
    for (LLCharacter* character : LLCharacter::sInstances)
    {
        LLVOAvatar* avatar = static_cast<LLVOAvatar*>(character);
        if (!avatar || avatar->isDead())
        {
            continue;
        }
        const LLUUID& id = avatar->getID();
        if (auto found = mAvatars.find(id); found != mAvatars.end())
        {
            found->second.mFrame = mFrame;
        }
        if (avatar->isUIAvatar() || avatar->isControlAvatar() || avatar->mDrawable.isNull() || !avatar->getRegion() ||
            avatar->mNumCollisionVolumes <= 0)
        {
            continue;
        }
        VolumeIds* ids = nullptr;
        if (auto found = mVolumeIds.find(id); found != mVolumeIds.end())
        {
            ids = &found->second;
        }
        else
        {
            VolumeIds looked;
            bool all = true;
            for (U32 v = 0; v < VOLUMES; ++v)
            {
                std::string name = AVATAR_SNOW_VOLUMES[v].mName;
                looked.mId[v] = avatar->getCollisionVolumeID(name);
                all = all && looked.mId[v] >= 0;
            }
            if (!all)
            {
                continue;
            }
            ids = &mVolumeIds.emplace(id, looked).first->second;
        }
        bool complete = true;
        for (U32 v = 0; v < VOLUMES; ++v)
        {
            complete = complete && ids->mId[v] < avatar->mNumCollisionVolumes;
        }
        if (!complete)
        {
            continue;
        }
        ids->mFrame = mFrame;
        const bool full = !avatar->isImpostor() && avatar->getOverallAppearance() == LLVOAvatar::AOA_NORMAL;
        mCandidates.push_back({ avatar, ids, dist_vec(avatar->getPositionAgent(), eye), full });
    }
    std::sort(mCandidates.begin(), mCandidates.end(),
              [](const Candidate& a, const Candidate& b) { return a.mDistance < b.mDistance; });

    S32 rays = AVATAR_SNOW_RAYS_PER_FRAME;
    size_t gathering = 0;
    for (const Candidate& c : mCandidates)
    {
        const LLUUID& id = c.mAvatar->getID();
        if (!c.mFull || c.mDistance > AVATAR_SNOW_REACH || gathering >= AVATAR_SNOW_GATHERING)
        {
            if (snow <= 0.f)
            {
                if (auto found = mAvatars.find(id); found != mAvatars.end())
                {
                    const F32 melt = dt / (rain > 0.f ? 60.f : 120.f);
                    for (auto& region : found->second.mSides)
                    {
                        for (F32& side : region)
                        {
                            side = std::max(side - melt, 0.f);
                        }
                    }
                }
            }
            continue;
        }
        ++gathering;
        auto [it, added] = mAvatars.try_emplace(id);
        Snowed& s = it->second;
        s.mFrame = mFrame;
        if (added)
        {
            s.mNextLook = now + (F64)avatarSnowStagger(id) / 1000.0;
        }
        s.mGathered = mFrame;
        if (snow <= 0.f && s.most() <= 0.f)
        {
            continue;
        }
        AvatarSnowFrame frames[REGIONS];
        regionFrames(*c.mAvatar, c.mIds->mId, frames);
        if (snow > 0.f && now >= s.mNextLook && rays > 0)
        {
            s.mNextLook = now + AVATAR_SNOW_LOOK;
            F32 top = -F32_MAX;
            for (const AvatarSnowFrame& f : frames)
            {
                if (f.mValid)
                {
                    top = std::max(top, f.mOrigin.mV[VZ]);
                }
            }
            LLVector2 asked_at[REGIONS];
            bool asked_open[REGIONS] = {};
            U32 asked = 0;
            for (U32 r = 0; r < REGIONS; ++r)
            {
                s.mOpen[r] = false;
                if (!frames[r].mValid)
                {
                    continue;
                }
                const LLVector2 xy(frames[r].mOrigin.mV[VX], frames[r].mOrigin.mV[VY]);
                bool found = false;
                for (U32 a = 0; a < asked; ++a)
                {
                    if (dist_vec(asked_at[a], xy) <= AVATAR_SNOW_SHARE)
                    {
                        s.mOpen[r] = asked_open[a];
                        found = true;
                        break;
                    }
                }
                if (!found)
                {
                    const bool open = !IDWeatherRays::coveredAbove(LLVector3(xy.mV[VX], xy.mV[VY], top + AVATAR_SNOW_ABOVE),
                                                                   AVATAR_SNOW_COVER);
                    --rays;
                    asked_at[asked] = xy;
                    asked_open[asked] = open;
                    ++asked;
                    s.mOpen[r] = open;
                }
            }
        }
        for (U32 r = 0; r < REGIONS; ++r)
        {
            const AvatarSnowFrame& f = frames[r];
            if (!f.mValid)
            {
                continue;
            }
            const F32 up[6] = { f.mAxis[0].mV[VZ], -f.mAxis[0].mV[VZ], f.mAxis[1].mV[VZ],
                                -f.mAxis[1].mV[VZ], f.mAxis[2].mV[VZ], -f.mAxis[2].mV[VZ] };
            for (U32 side = 0; side < 6; ++side)
            {
                s.mSides[r][side] = step(s.mSides[r][side], dt, up[side], snow, rain, s.mOpen[r]);
            }
        }
    }

    for (auto it = mAvatars.begin(); it != mAvatars.end();)
    {
        if (it->second.mFrame != mFrame || (it->second.mGathered != mFrame && it->second.most() <= 0.f))
        {
            it = mAvatars.erase(it);
        }
        else
        {
            ++it;
        }
    }
    for (auto it = mVolumeIds.begin(); it != mVolumeIds.end();)
    {
        it = it->second.mFrame != mFrame ? mVolumeIds.erase(it) : std::next(it);
    }

    mRows = 0;
    mTexels.clear();
    for (const Candidate& c : mCandidates)
    {
        if (mRows >= ROWS)
        {
            break;
        }
        if (!c.mFull || !(c.mAvatar->isVisible() || c.mAvatar->isSelf()))
        {
            continue;
        }
        auto found = mAvatars.find(c.mAvatar->getID());
        if (found == mAvatars.end())
        {
            continue;
        }
        const Snowed& s = found->second;
        const F32 most = s.most();
        if (most <= 0.f)
        {
            continue;
        }

        const size_t base = mTexels.size();
        mTexels.resize(base + TEXELS * 4, 0.f);
        F32* row = mTexels.data() + base;
        auto texel = [&](U32 t, F32 x, F32 y, F32 z, F32 w)
        {
            F32* p = row + t * 4;
            p[0] = x;
            p[1] = y;
            p[2] = z;
            p[3] = w;
        };

        AvatarSnowFrame frames[REGIONS];
        regionFrames(*c.mAvatar, c.mIds->mId, frames);
        for (U32 r = 0; r < REGIONS; ++r)
        {
            const AvatarSnowFrame& f = frames[r];
            if (!f.mValid)
            {
                continue;
            }
            const U32 t = 2 + 5 * r;
            for (U32 k = 0; k < 3; ++k)
            {
                texel(t + k, f.mAxis[k].mV[VX], f.mAxis[k].mV[VY], f.mAxis[k].mV[VZ], f.mOrigin.mV[k]);
            }
            const F32* a = s.mSides[r];
            texel(t + 3, a[0], a[1], a[2], a[3]);
            texel(t + 4, a[4], a[5], 0.f, 0.f);
        }

        LLVector3 lo(F32_MAX, F32_MAX, F32_MAX);
        LLVector3 hi(-F32_MAX, -F32_MAX, -F32_MAX);
        bool any = false;
        for (U32 v = 0; v < VOLUMES; ++v)
        {
            const U32 t = 2 + REGIONS * 5 + 3 * v;
            LLAvatarJointCollisionVolume& cv = c.mAvatar->mCollisionVolumes[c.mIds->mId[v]];
            Volume vol;
            bool ok = volumeFrom(cv.getWorldMatrix(), vol);
            F32 radius[3] = {};
            for (U32 k = 0; ok && k < 3; ++k)
            {
                radius[k] = vol.mAxis[k].length();
                ok = radius[k] >= 1e-4f;
            }
            if (!ok)
            {
                for (U32 k = 0; k < 3; ++k)
                {
                    texel(t + k, 0.f, 0.f, 0.f, 1e9f);
                }
                continue;
            }
            const F32 pad = AVATAR_SNOW_VOLUMES[v].mPad;
            F32 widest = 0.f;
            for (U32 k = 0; k < 3; ++k)
            {
                const LLVector3 inv = vol.mAxis[k] / (radius[k] * (radius[k] + pad));
                texel(t + k, inv.mV[VX], inv.mV[VY], inv.mV[VZ], -(inv * vol.mCentre));
                widest = std::max(widest, radius[k] + pad);
            }
            for (S32 i = 0; i < 3; ++i)
            {
                lo.mV[i] = std::min(lo.mV[i], vol.mCentre.mV[i] - widest);
                hi.mV[i] = std::max(hi.mV[i], vol.mCentre.mV[i] + widest);
            }
            any = true;
        }
        if (!any)
        {
            mTexels.resize(base);
            continue;
        }
        texel(0, lo.mV[VX], lo.mV[VY], lo.mV[VZ], 0.f);
        texel(1, hi.mV[VX], hi.mV[VY], hi.mV[VZ], most);
        ++mRows;
    }
}

void IDWeather::cleanAvatarSnow()
{
    mAvatarSnow.clear();
}

void IDWeather::cleanGround()
{
    const U32 start = mRainWet.mStart;
    mRainWet = IDRainWet();
    mRainWet.mStart = start;
    mLyingSand = false;
    ++mGroundEpoch;
}

void IDWeather::fillSnow()
{
    const F64 rained_at = mRainWet.mRainedAt;
    const U32 start = mRainWet.mStart;
    mRainWet = IDRainWet();
    mRainWet.mRainedAt = rained_at;
    mRainWet.mStart = start + 1;
    mRainWet.mSnow = 1.f;
    mRainWet.mActive = true;
}

bool IDWeather::snowLying() const
{
    return mRainWet.mSnow > WET_DRY;
}

bool IDWeather::groundSettles() const
{
    return inEffect().mSnowSettles || mLyingSand;
}

void IDWeather::cleanOnArrival()
{
    const bool teleporting = gAgent.getTeleportState() != LLAgent::TELEPORT_NONE;
    LLViewerRegion* region = gAgent.getRegion();
    if (teleporting)
    {
        if (!mTeleporting)
        {
            mTeleportFrom = region ? region->getHandle() : 0;
        }
        mTeleporting = true;
        return;
    }
    if (!mTeleporting)
    {
        return;
    }
    mTeleporting = false;
    if (region && mTeleportFrom != 0 && region->getHandle() != mTeleportFrom && mRainLook.mFall <= 0.f)
    {
        cleanGround();
    }
}

void IDWeather::advanceWet(F32 dt, F64 now)
{
    const IDWeatherSettings& e = inEffect();
    IDRainWet& w = mRainWet;
    dt = std::min(std::max(dt, 0.f), 1.f);

    const F32 rain = llclamp(mRainLook.mRain, 0.f, 1.f);
    const F32 snow_falling = llclamp(mRainLook.mSnowing ? mRainLook.mFall : 0.f, 0.f, 1.f);
    const F32 sand = sandBlowing();
    if (sand > 0.f && snow_falling <= 0.f)
    {
        mLyingSand = true;
    }
    else if (snow_falling > 0.f || !snowLying())
    {
        mLyingSand = false;
    }
    const bool settles = groundSettles();
    const F32 snow = std::max(snow_falling, sand * 0.35f);
    if (!w.mActive && rain <= 0.f && snow <= 0.f)
    {
        return;
    }
    const bool ice = e.mIce && e.mPuddles;
    const bool frozen = ice && rain <= 0.f && (snow > 0.f || w.mSnow > 0.05f);
    w.mKeeps = !e.mFallMelts || sand > 0.f;
    w.mSnowRate = snow;

    if (!frozen)
    {
        if (rain > w.mLevel)
        {
            w.mLevel += (rain - w.mLevel) * (1.f - std::exp(-dt * (0.5f + rain) / FILL_SECS));
        }
        else
        {
            w.mLevel += (rain - w.mLevel) * (1.f - std::exp(-dt / DRAIN_SECS));
        }
    }
    if (rain > 0.f)
    {
        w.mLevel = std::max(w.mLevel, 1e-3f);
        w.mSoak += (1.f - w.mSoak) * (1.f - std::exp(-dt * (0.5f + rain) / SOAK_SECS));
        w.mSoak = std::max(w.mSoak, 1e-3f);
    }
    else if (!frozen)
    {
        w.mSoak *= std::exp(-dt / DRY_SECS);
    }
    if (snow > 0.f)
    {
        w.mSnow += (1.f - w.mSnow) * (1.f - std::exp(-dt * snow / SNOW_FILL_SECS));
        w.mSnow = std::max(w.mSnow, 1e-3f);
    }
    else if (rain > 0.f || !w.mKeeps)
    {
        w.mSnow *= std::exp(-dt / (rain > 0.f ? SNOW_RAIN_MELT_SECS : SNOW_MELT_SECS));
    }

    const F64 rained_at = mRainLook.mFall > 0.f ? now : w.mRainedAt;
    const bool busy = rain > 0.f || snow > 0.f || w.mActive;
    const F32 extent = busy ? wetExtentFor(std::max(e.mPuddleDistance, settles ? e.mSnowDistance : 0.f)) : wetExtentFor(0.f);
    const bool active = rain > 0.f || snow > 0.f || w.mSoak > WET_DRY || w.mLevel > WET_DRY || w.mSnow > WET_DRY;
    if (!active)
    {
        const bool wasActive = w.mActive;
        const F64 keep = rained_at;
        const U32 start = w.mStart;
        mRainWet = IDRainWet();
        mRainWet.mRainedAt = keep;
        mRainWet.mStart = start;
        if (wasActive)
        {
            ++mGroundEpoch;
        }
        return;
    }

    const LLVector3d at = gAgentCamera.getCameraPositionGlobal();
    if (!w.mActive || extent != w.mExtent)
    {
        ++w.mStart;
    }
    w.mActive = true;
    w.mDt = dt;
    w.mExtent = extent;
    w.mOrigin.set(std::round(at.mdV[VX] / WET_SNAP) * WET_SNAP - extent * 0.5f,
                  std::round(at.mdV[VY] / WET_SNAP) * WET_SNAP - extent * 0.5f, 0.0);
    w.mFlags = (rain > 0.f ? 1.f : 0.f) + (ice ? 2.f : 0.f)
                + (!settles ? 8.f : 0.f) + (w.mKeeps ? 16.f : 0.f);
    w.mRainedAt = rained_at;
}

void IDWeather::update()
{
    if (gIDHeadless)
    {
        return;
    }

    const F64 now = LLFrameTimer::getElapsedSeconds();
    const F32 dt = mLastTime > 0.0 ? static_cast<F32>(now - mLastTime) : 0.f;
    mLastTime = now;

    const bool editable_now = editable();
    if (!editable_now && !mFrozen)
    {
        mFrozenSettings = mSettings;
        mFrozen = true;
        refreshInEffect();
    }
    else if (editable_now && mFrozen)
    {
        mFrozen = false;
        refreshInEffect();
    }

    {
        const IDWeatherSettings& e = inEffect();
        IDRainLook& look = mRainLook;
        look.mFall = idWeatherFall(e);
        look.mRain = idWeatherRain(e);
        look.mSnowing = idWeatherSnowing(e);
        look.mFlakeScale = look.mSnowing ? llclamp(idWeatherFlakeScale(e), 0.5f, 2.f) : 0.f;
        look.mRainTint = idWeatherLinearTint(e.mRainTint, e.mRainOpacity);
        look.mSnowTint = idWeatherLinearTint(e.mSnowTint, e.mSnowOpacity);
        look.mThickness = llclamp(e.mLiquidThickness, 0.f, 1.f);
        look.mFallSpeed = llclamp(e.mFallSpeed, 0.1f, 3.f);
        look.mFlutter = llclamp(e.mFlutter, 0.f, 4.f);
        look.mShare = rainShare(e.mQuality);
        look.mQuality = static_cast<S32>(e.mQuality);
        mRainClock += std::min(std::max(dt, 0.f), 0.25f);
    }

    {
        static LLCachedControl<F32> debug_strike(gSavedSettings, "IDWeatherThunderStrike", 0.f);
        if (debug_strike() > 0.f)
        {
            mThunder.strikeAt(now, debug_strike());
            gSavedSettings.setF32("IDWeatherThunderStrike", 0.f);
        }
        const IDWeatherSettings& e = inEffect();
        mThunder.update(now, e.mThunder, mRainLook.mRain, e.mThunderFrequency);

        F32 k = 0.f;
        const F32 flash = mThunder.flash();
        if (!mFrozen && flash > 0.001f)
        {
            F32 lum = 0.f;
            if (const LLSettingsSky::ptr_t sky = LLEnvironment::instance().getCurrentSky())
            {
                const LLColor3 amb = linearColor3(sky->getTotalAmbient());
                lum = 0.2126f * amb.mV[VRED] + 0.7152f * amb.mV[VGREEN] + 0.0722f * amb.mV[VBLUE];
            }
            const F32 t = llclamp((lum - 0.05f) / 0.35f, 0.f, 1.f);
            const F32 dark = 1.f - t * t * (3.f - 2.f * t);
            k = flash * (0.25f + 1.75f * dark);
        }
        mLightningLight = LLVector4(mThunder.flashAt(), k);
    }

    cleanOnArrival();
    advanceWet(dt, now);

    IDWeatherAudio::instance().update();
    mWindScale = 0.15f + 0.85f * IDWeatherAudio::instance().windOpenness();

    if (windInEffect())
    {
        const IDWeatherSettings& s = inEffect();
        LLVector2 chosen;
        const LLVector2* chosen_ptr = nullptr;
        if (!s.mWindFollowRegion)
        {
            const F32 a = s.mWindFrom * F_PI / 180.f;
            chosen.set(-std::sin(a), -std::cos(a));
            chosen_ptr = &chosen;
        }
        const LLVector2 region(gWindVec.mV[VX], gWindVec.mV[VY]);
        mWind.advance(dt, s.mWindMin, s.mWindMax, chosen_ptr, region);
    }

    {
        const IDWeatherSettings& e = inEffect();
        if (e.mEnabled && e.mSnowOnAvatars)
        {
            const F32 snow = mRainLook.mSnowing ? mRainLook.mFall : 0.f;
            if (snow > 0.f || !mAvatarSnow.isClear())
            {
                mAvatarSnow.update(now, snow, mRainLook.mRain);
            }
        }
        else
        {
            mAvatarSnow.clear();
        }
    }

    updateDebrisLook();
    {
        LLVector2 wind = windInEffect() ? mWind.mNow : LLVector2(gWindVec.mV[VX], gWindVec.mV[VY]);
        if (!std::isfinite(wind.mV[VX]) || !std::isfinite(wind.mV[VY]))
        {
            wind.setZero();
        }
        mTumbleweeds.update(now, IDWeatherRender::instance().tumbleweedsWanted(), wind, llclamp(weatherGust(), 0.f, 1.f));
    }
    updateFog(dt);
    checkFogDefines();
}

namespace
{
    constexpr F64 FOG_DRIFT_WRAP = 3072.0;
    constexpr F64 FOG_NOISE_PERIOD = 96.0;
    constexpr F64 FOG_NOISE_RISE = 0.05;
    constexpr F32 FOG_NEAR_WHITE = 0.02f;
    constexpr U8 FOG_DEFINE_HEIGHT = 1;
    constexpr U8 FOG_DEFINE_VOLUME = 2;
    constexpr U8 FOG_DEFINE_WEATHER = 4;
    constexpr U8 FOG_DEFINES_NONE = 0xff;

    bool sFogShadersFailed = false;
    bool sFogLive = false;
    bool sFogOn = false;
    bool sFogVolume = false;
    IDFogTier sFogTier = IDFogTier::Height;

    F64 wrapPositive(F64 v, F64 period)
    {
        const F64 r = std::fmod(v, period);
        return r < 0.0 ? r + period : r;
    }

    bool nearWhite(const LLColor3& c)
    {
        return c.mV[VX] >= 1.f - FOG_NEAR_WHITE && c.mV[VY] >= 1.f - FOG_NEAR_WHITE && c.mV[VZ] >= 1.f - FOG_NEAR_WHITE;
    }

    LLColor3 linearColour(const LLColor3& srgb)
    {
        const LLColor4 c = idWeatherLinearTint(srgb, 1.f);
        return LLColor3(c.mV[VRED], c.mV[VGREEN], c.mV[VBLUE]);
    }

    F64 utcSecondsOfDay()
    {
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
        return static_cast<F64>(((ms % 86400000) + 86400000) % 86400000) / 1000.0;
    }

    const IDWeatherSettings& fogSettings()
    {
        if (IDWeather::instanceExists())
        {
            return IDWeather::instance().inEffect();
        }
        static const IDWeatherSettings stored = []
        {
            IDWeatherSettings s = fromLLSD(gSavedSettings.getLLSD("IDWeatherState"));
            s.mEnabled = gSavedSettings.getBOOL("IDWeatherEnabled");
            return idWeatherInEffect(s);
        }();
        return stored;
    }

    bool fogVolumeCaps()
    {
        return gGLManager.mGLVersion >= 4.3f && glBindImageTexture && glMemoryBarrier && glTexStorage3D;
    }
}

namespace
{
    bool fogWantedNow()
    {
        if (gIDHeadless || sFogShadersFailed)
        {
            return false;
        }
        const IDWeatherSettings& s = fogSettings();
        return s.mEnabled && s.mFogOn;
    }

    bool fogVolumeNow()
    {
        return fogWantedNow() && fogSettings().mFogTier != IDFogTier::Height && fogVolumeCaps();
    }
}

bool idWeatherFogWanted()
{
    return sFogLive ? sFogOn : fogWantedNow();
}

bool idWeatherFogWantsVolume()
{
    return sFogLive ? sFogVolume : fogVolumeNow();
}

bool idWeatherFogOn()
{
    return sFogOn;
}

F32 idWeatherFogLightStrength(F32 user, F32 user_strength)
{
    if (!sFogVolume)
    {
        return user;
    }
    if (sFogTier == IDFogTier::Volume)
    {
        return 0.f;
    }
    const F32 strength = llclamp(user_strength, 0.f, 8.f);
    return strength > 0.f ? strength : 1.f;
}

bool idWeatherFogShaderFailed()
{
    if (sFogShadersFailed || !LLGLSLShader::sGlobalDefines.count("ID_WEATHER_FOG"))
    {
        return false;
    }
    sFogShadersFailed = true;
    sFogOn = false;
    sFogVolume = false;
    LL_WARNS("Weather") << "Shaders failed to load with the weather fog; it stays off until the viewer restarts." << LL_ENDL;
    return true;
}

void IDWeather::updateFog(F32 dt)
{
    IDFogLook& look = mFogLook;
    sFogLive = true;
    sFogOn = fogWantedNow();
    sFogVolume = fogVolumeNow();
    sFogTier = sFogVolume ? inEffect().mFogTier : IDFogTier::Height;
    if (!sFogOn)
    {
        look = IDFogLook();
        return;
    }

    look.mOn = true;
    look.mTier = sFogTier;
    const IDWeatherSettings& e = inEffect();

    LLVector2 wind = windInEffect() ? mWind.mNow : LLVector2(gWindVec.mV[VX], gWindVec.mV[VY]);
    if (!std::isfinite(wind.mV[VX]) || !std::isfinite(wind.mV[VY]))
    {
        wind.setZero();
    }
    const F64 step = static_cast<F64>(llclamp(e.mFogDrift, 0.f, 1.f) * std::min(std::max(dt, 0.f), 0.25f));
    for (S32 i = 0; i < 2; ++i)
    {
        mFogDrift[i] = wrapPositive(mFogDrift[i] + static_cast<F64>(wind.mV[i]) * step, FOG_DRIFT_WRAP);
    }

    LLEnvironment& environment = LLEnvironment::instance();
    const F32 d = llclamp(e.mFogDensity, 0.f, 1.f);
    F32 sigma = 0.0015f + 0.1185f * d * d;
    if (e.mFogFromSky)
    {
        if (const LLSettingsSky::ptr_t sky = environment.getCurrentSky())
        {
            sigma *= llclamp(sqrtf(llmax(sky->getHazeDensity(), 0.f) / 0.7f), 0.5f, 2.f);
        }
    }
    look.mSigma = sigma;
    look.mFalloff = 1.f / llclamp(e.mFogHeight, 1.f, 60.f);

    const LLColor3& fall = idWeatherSnowing(e) ? e.mSnowTint : e.mRainTint;
    if (e.mFogFollowsFall && e.mEnabled && e.mPrecipitationOn && !nearWhite(fall))
    {
        look.mColour = linearColour(fall);
        look.mOwnHue = true;
    }
    else if (!e.mFogFollowSky)
    {
        look.mColour = linearColour(e.mFogColour);
        look.mOwnHue = true;
    }
    else
    {
        look.mColour = LLColor3::white;
        look.mOwnHue = false;
    }
    look.mAnisotropy = llclamp(e.mFogAnisotropy, 0.f, 0.9f);
    const F32 water = environment.getCurrentEnvironmentInstance() ? environment.getWaterHeight() : 0.f;
    look.mGroundZ = IDWeatherRender::instance().fogGroundAt(LLViewerCamera::getInstance()->getOrigin(), water);

    LLVector3d corner;
    if (const LLViewerRegion* region = gAgent.getRegion())
    {
        corner = region->getOriginGlobal();
    }
    look.mNoise.set(static_cast<F32>(wrapPositive(corner.mdV[VX], FOG_NOISE_PERIOD) - mFogDrift[0]),
                    static_cast<F32>(wrapPositive(corner.mdV[VY], FOG_NOISE_PERIOD) - mFogDrift[1]),
                    static_cast<F32>(-wrapPositive(utcSecondsOfDay() * FOG_NOISE_RISE, FOG_NOISE_PERIOD)));
}

void IDWeather::checkFogDefines()
{
    const LLGLSLShader::defines_map_t& loaded = LLGLSLShader::sGlobalDefines;
    const bool loaded_weather = loaded.count("ID_WEATHER_FOG") != 0;
    if (!mFogLook.mOn && !loaded_weather)
    {
        mFogDefinesAsked = FOG_DEFINES_NONE;
        return;
    }

    static LLCachedControl<bool> user_fog(gSavedSettings, "FSRenderHeightFog", false);
    const bool weather = mFogLook.mOn;
    const bool volume = (weather || user_fog) && FSVolumetricFog::wanted();
    const U8 want = ((weather || user_fog) ? FOG_DEFINE_HEIGHT : 0) | (volume ? FOG_DEFINE_VOLUME : 0) |
                    (weather ? FOG_DEFINE_WEATHER : 0);
    const U8 have = (loaded.count("FS_HEIGHT_FOG") ? FOG_DEFINE_HEIGHT : 0) |
                    (loaded.count("FS_VOLUMETRIC_FOG") ? FOG_DEFINE_VOLUME : 0) | (loaded_weather ? FOG_DEFINE_WEATHER : 0);
    if (want == have)
    {
        mFogDefinesAsked = FOG_DEFINES_NONE;
        return;
    }
    if (want == mFogDefinesAsked || !gPipeline.mShadersLoaded || !LLViewerShaderMgr::sInitialized ||
        LLViewerShaderMgr::sSkipReload)
    {
        return;
    }
    mFogDefinesAsked = want;
    handleSetShaderChanged(LLSD());
}

void IDWeather::initSingleton()
{
    const LLSD stored = gSavedSettings.getLLSD("IDWeatherState");
    mSettings = fromLLSD(stored);
    const bool readable = stored.isMap() && stored.has("version") && stored["version"].asInteger() == FORMAT_VERSION;
    if (!stored.isUndefined() && !(stored.isMap() && stored.size() == 0) && !readable)
    {
        LL_WARNS("Weather") << "weather state: defaults (unreadable)" << LL_ENDL;
    }
    mSettings.mEnabled = gSavedSettings.getBOOL("IDWeatherEnabled");
    gSavedSettings.setLLSD("IDWeatherState", toLLSD(mSettings));
    refreshInEffect();

    mEnabledConnection = gSavedSettings.getControl("IDWeatherEnabled")->getCommitSignal()->connect(
        [this](LLControlVariable*, const LLSD& value, const LLSD&)
        {
            if (mSyncingEnabled || value.asBoolean() == mSettings.mEnabled)
            {
                return;
            }
            IDWeatherSettings s = mSettings;
            s.mEnabled = value.asBoolean();
            setSettings(s);
            syncEnabledSetting();
        });
}
