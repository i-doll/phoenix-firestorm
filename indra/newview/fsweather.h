/**
 * @file fsweather.h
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

#ifndef FS_WEATHER_H
#define FS_WEATHER_H

#include "llsd.h"
#include "llsingleton.h"
#include "v3math.h"
#include "fsweathermath.h"

#include <vector>

class LLVOAvatar;

// Holds the weather settings and the smoothed wind for the rain/snow draw pass.
class FSWeather : public LLSingleton<FSWeather>
{
    LLSINGLETON_EMPTY_CTOR(FSWeather);

public:
    void update(F32 dt);

    // Showing, deferred rendering on, and not drawing a cube snapshot.
    bool active() const;
    // active() as of this frame's update(), read without the singleton (no lock, no instance made): for per-avatar
    // hooks in upstream code (footsteps, water wakes). False before the first update and while the weather is off.
    static bool activeThisFrame() { return sActiveThisFrame; }
    // The weather shaders and code paths are present: the user's weather on, kept ready, or an RLV hold (@setweather=n).
    // Cached; refreshLoaded() recomputes it, and a change needs a shader reload.
    bool loaded() const { return mLoaded; }
    // The weather is on screen: the user's weather on, or while RLV holds it, the script's weather unless it says off.
    bool showing() const;
    // RLV holds the weather loaded and showing its override (runtime only, never saved); reloads the shaders when
    // loaded changes.
    void setHold(bool hold);
    bool hold() const { return mHold; }
    // Recomputes loaded from the settings and the hold; true when it changed (the caller reloads the shaders).
    bool refreshLoaded();
    // Thunder on and its strikes (0..1): the override's when it has them, else the settings.
    bool thunder() const;
    F32 thunderStrikes() const;
    // What falls (FSWeatherPrecipitation's values; amount() may still be 0, nothing falling)
    enum class Kind : U8 { Rain = 0, Snow = 1, Dust = 2, Sleet = 3, Hail = 4, Drizzle = 5 };
    Kind kind() const { return mKind; }
    bool snow() const { return mKind == Kind::Snow; }
    bool dust() const { return mKind == Kind::Dust; }
    bool sleet() const { return mKind == Kind::Sleet; }
    bool hail() const { return mKind == Kind::Hail; }
    bool drizzle() const { return mKind == Kind::Drizzle; }
    // Liquid water falls: rain, drizzle, or sleet (rain with wet flakes). Not snow, dust or hail.
    bool rain() const { return mKind == Kind::Rain || mKind == Kind::Drizzle || mKind == Kind::Sleet; }
    // Lays a cover on the ground: snow, dust (sand), and the thin white cover of sleet and hail
    bool gathers() const { return mKind == Kind::Snow || mKind == Kind::Dust || mKind == Kind::Sleet || mKind == Kind::Hail; }
    // Falls slowly, so the wind slants it far: snow, dust and drizzle take snow's slant and lee (windSlope's slow one)
    bool slowFall() const { return mKind == Kind::Snow || mKind == Kind::Dust || mKind == Kind::Drizzle; }
    // Cold enough for breath to show: snow, sleet and hail
    bool cold() const { return mKind == Kind::Snow || mKind == Kind::Sleet || mKind == Kind::Hail; }
    // Thunder can come with it: rain, dust (a sandstorm) and hail
    bool thunderKind() const { return mKind == Kind::Rain || mKind == Kind::Dust || mKind == Kind::Hail; }
    // How hard each kind wets and makes rings, 0 when it doesn't (the amount times the kind's share): ground and
    // avatars (wetAmount), rain rings on water and in puddles (ringAmount), the rain loops heard (soundRain), the
    // splashes (splashAmount)
    F32 wetAmount() const;
    F32 ringAmount() const;
    F32 soundRain() const;
    F32 splashAmount() const;
    // How fast avatars gather snow or sand (0 in the other kinds: sleet and hail wet them, pellets bounce off)
    F32 avatarSnowAmount() const;
    // The most the lying cover builds to: 1 for snow and sand, a thin cover for sleet and hail
    F32 lyingCap() const;
    // The lying cover melts at rain's rate: rain falls, or the cover is sleet's or hail's slush
    bool meltsFast() const;
    // How fast the lying cover goes once nothing falls, level a second (fsweather::snowMeltRate: rain, sun, sand, wind)
    F32 meltRate() const;
    // Ground actions, at once, the weather itself unchanged (buttons in the weather floater, RLVa clearsnow, fillsnow,
    // fillpuddles, clearpuddles). Only while the weather shows (active()); otherwise the ground is bare and dry anyway.
    void clearSnowNow();    // no lying snow or sand, deep snow (it stands on the cover) or prints
    void fillSnowNow();     // the lying cover full of what falls (snow unless sand), the memory's lee forming again
    void fillPuddlesNow();  // the ground soaked and the puddles full; they dry as after rain
    void clearPuddlesNow(); // the ground dry and no puddles
    // Seconds since rain (or drizzle) last fell, a very large number when it never did (the rainbow after rain)
    F32 secondsSinceRain() const { return mSinceRain; }
    F32 amount() const { return mAmount; }
    // Weather: fog 0..1 (the setting or the override's, with the mist after rain), shown by the haze pass
    // (fsprecipitation.cpp, fsWhiteoutF.glsl) with or without anything falling
    F32 fog() const { return fsweather::combineFog(mFogBase, mMist); }
    // The fog's density pattern offset: add it to agent xy for a world-fixed pattern that drifts with the wind,
    // wrapped at 768 m (FS_FOG_PERIOD in fsWhiteoutF.glsl)
    LLVector2 fogOffset() const;
    // The script's fog tint: the haze's colour moves this far (0..1, 0 for none) toward fogTintColour (sRGB 0..1)
    F32 fogTintAmount() const { return mOverride.has_fog_tint ? mOverride.fog_tint_strength : 0.f; }
    LLColor3 fogTintColour() const { return LLColor3(mOverride.fog_tint.mV); }
    // How fast the lying cover builds (the amount fssnowmemory and advanceSnow take): the amount in snow, a share of it
    // in dust (fsweather::DUST_BUILD_SHARE), 0 in rain
    F32 lyingAmount() const;
    // Snow, dust, sleet or hail is falling (the lying cover builds)
    bool gathering() const { return active() && gathers() && mAmount > 0.f; }
    // The lying cover's material: 0 snow, 1 sand (fsweather::lyingMaterial), kept while it lies
    F32 sand() const { return mSand; }
    U32 quality() const;
    const fsweather::WindState& wind() const { return mWind; }

    // Weather: wet ground and puddles (0..1), and the toggles that consumers read
    F32 wetLevel() const { return mGround.wet; }
    F32 puddleLevel() const { return mGround.puddle; }
    // Weather: ice on puddles (FSWeatherPuddleIce): how far they have frozen over, 0..1 (fsweather::advanceGround).
    // Ideas from i-doll's weather work (https://github.com/i-doll/phoenix-firestorm, feat/weather).
    F32 iceLevel() const { return mGround.ice; }
    bool puddleIce() const;
    bool groundActive() const;
    bool wetGround() const;
    bool puddles() const;
    bool puddleTrails() const; // Weather: ripples where avatars step in puddles
    bool splashes() const;
    bool rainRings() const;
    // The ground pattern's offset (fs_rain_offset): agent space's global origin wrapped at 768 m, where the puddle
    // and snow noise repeat; add it to agent xy
    LLVector2 rainOffset() const;
    // Weather: lying snow (general level 0..1)
    F32 snowLevel() const { return mSnowLevel; }
    // A script holds the lying cover's level ("snowdepth"): the snow memory's cells hold too (FSSnowMemory)
    bool snowLevelHeld() const { return mOverride.has_snow_depth; }
    bool snowLying() const;
    bool lyingSnow() const;
    bool snowTrails() const; // Weather: snow trails
    bool deepSnow() const; // Weather: deep snow
    F32 deepSnowRange() const; // Weather: deep snow, metres, 5-200
    bool onAvatars() const; // Weather: avatars gather snow and get wet
    // Weather: snowflake size and count, times the defaults (0.5..3)
    F32 flakeSize() const;
    F32 snowDensity() const;

    // Weather: the new effects' settings, read where they draw
    bool rainbow() const;      // FSWeatherRainbow
    bool breath() const;       // FSWeatherBreath
    bool lensDrops() const;    // FSWeatherLensDrops
    // Weather: the tint over what falls and how it falls (fsweather::weatherTint), worked out once a frame in update():
    // the script's tint, strength, fall speed and flutter where it sets them, else FSWeatherTint, FSWeatherTintStrength,
    // FSWeatherFallSpeed and FSWeatherFlutter. Ideas from i-doll's weather work
    // (https://github.com/i-doll/phoenix-firestorm, feat/weather).
    const fsweather::WeatherTint& tint() const { return mTint; }
    // Weather: northern lights. The mode (0 off, 1 at night under a clear weather sky, 2 at night whatever the weather)
    // and strength (0..2) before the night and sky fade (fsweather::northernLightsStrength): the script's while it
    // sets them ("northernlights N" is mode 2 at N / 100 of the default strength, 0 off), else the settings.
    U32 northernLightsMode() const;
    F32 northernLightsUserStrength() const;
    // Weather: debris, falling leaves and tumbleweeds (FSWeatherDebris, FSWeatherDebrisAmount 0..1)
    bool debris() const;
    F32 debrisAmount() const;

    // Script-triggered weather: keys precipitation ("rain"/"snow"/"dust"/"sleet"/"hail"/"drizzle"), amount, wind_min, wind_max, wind_from,
    // off (bool: the script says off, nothing falls: rain at amount 0, never the user's own kind or amount; while held
    // nothing shows), thunder (bool), strikes (0..1), fog (0..1), tint (an array of three sRGB values 0..1),
    // tint_strength (0..1), fall_speed (times the natural fall), flutter (0..1), northern_lights (0..1 of the default
    // strength, 0 off), snow_depth and puddles (0..1: the lying cover's level and the ground's wetness and puddles held
    // there, see holdLevels), fog_tint (an array of three sRGB values 0..1) and fog_tint_strength (0..1). Off with fog
    // above 0 shows the fog alone.
    // Missing keys fall back to the settings. A "wind_from" key also turns off following the region wind.
    // An override shows weather only while RLV holds it (setHold) or the user's weather is on.
    void setOverride(const LLSD& state);
    void clearOverride();

    // One list of the avatars near the camera per frame, shared by the weather's avatar code (FSAvatarWeather,
    // FSSnowTrails, FSPuddleRipples): built on the first call of a frame (gFrameCount), the vector reused across
    // frames. Real avatars only (not dead, control or UI avatars), with a drawable and a region, within
    // NEARBY_AVATAR_RANGE_M of the camera; each caller applies its own tests and range on top. The pointers are raw
    // and hold no reference: use them on the main thread within the frame only, never keep them, never hand them to
    // a worker.
    struct NearbyAvatar
    {
        LLVOAvatar* avatar;
        LLVector3 pos;  // agent space, as of the build
        F32 dist2;      // squared distance to the camera
    };
    static constexpr F32 NEARBY_AVATAR_RANGE_M = 130.f; // the widest caller's (FSSnowTrails at its longest range)
    const std::vector<NearbyAvatar>& nearbyAvatars() const;

private:
    // Holds or lets go of the roof map (FSShelterMap::want) for what needs it this frame
    void updateShelterWant();
    // mTint from the override and the settings
    void updateTint();
    // The script's "snowdepth" and "puddles", in place of the weather's own step: the levels move to the held ones
    void holdSnow(F32 dt);
    void holdPuddles(F32 dt);

    // The script's override, parsed once in setOverride (it is read every frame, some keys several times)
    struct Override
    {
        bool valid = false; // a map was set
        bool off = false;
        bool has_precipitation = false;
        Kind kind = Kind::Rain;
        bool has_fog = false;
        F32 fog = 0.f;
        bool has_amount = false;
        F32 amount = 0.f;
        bool has_wind_min = false;
        F32 wind_min = 0.f;
        bool has_wind_max = false;
        F32 wind_max = 0.f;
        bool has_wind_from = false;
        F32 wind_from = 0.f;
        bool has_thunder = false;
        bool thunder = false;
        bool has_strikes = false;
        F32 strikes = 0.f;
        bool has_tint = false;
        LLVector3 tint{ 1.f, 1.f, 1.f };
        bool has_tint_strength = false;
        F32 tint_strength = 0.f;
        bool has_fall_speed = false;
        F32 fall_speed = 1.f;
        bool has_flutter = false;
        F32 flutter = 0.f;
        bool has_northern_lights = false;
        F32 northern_lights = 0.f;
        bool has_snow_depth = false;
        F32 snow_depth = 0.f;
        bool has_puddles = false;
        F32 puddles = 0.f;
        bool has_fog_tint = false;
        LLVector3 fog_tint{ 1.f, 1.f, 1.f };
        F32 fog_tint_strength = 0.f;
    };

    fsweather::WindState mWind;
    F32 mTargetHeading = 0.f;
    Kind mKind = Kind::Rain;
    F32 mAmount = 0.f;
    bool mSlush = false; // the lying cover came from sleet or hail (meltsFast)
    F32 mSinceRain = 1.0e9f; // see secondsSinceRain()
    F32 mFogBase = 0.f; // the setting's or the override's fog
    F32 mMist = 0.f; // the mist after rain (fsweather::mistStep)
    LLVector2 mFogDrift; // metres the fog pattern has moved with the wind, wrapped at 768 m
    F32 mSand = 0.f; // see sand()
    fsweather::GroundState mGround; // Weather: ground wetness
    F32 mSnowLevel = 0.f; // Weather: lying snow
    Override mOverride;
    fsweather::WeatherTint mTint; // see tint()
    mutable std::vector<NearbyAvatar> mNearby; // nearbyAvatars()
    mutable U32 mNearbyFrame = U32_MAX;
    bool mWantsShelter = false; // holds a FSShelterMap::want
    bool mHold = false; // RLV holds the weather (@setweather=n)
    bool mLoaded = false; // see loaded()
    static inline bool sActiveThisFrame = false; // see activeThisFrame(); main thread only
};

// Weather: storms push flexible prims harder (llflexibleobject.cpp). The region's wind at a section, plus the weather's
// wind while it shows with FSWeatherStormWind on (fsweather::stormFlexiWind); the region's wind untouched otherwise.
// Main thread only (the flexible prims update there).
LLVector3 fs_weather_flexi_wind(const LLVector3& region_wind);

// Weather: one log line per snapshot (tag FSWeatherSnapshot), while the weather shows, saying what each weather pass
// did in the snapshot's frames (every tile and extra frame of it) and which gate stopped it. Nothing is logged outside
// snapshots. The passes call note(); FSViewerDisplay::updateWeather calls frame() at every display().
namespace fsweathersnap
{
    enum Pass : U8 { DROPS, HAZE, GROUND, DEEP_SNOW, ROOF_MAP, LEE, SNOW_MEMORY, SUN_READ, PASS_COUNT };
    // Recording: inside a snapshot render while the weather shows
    bool recording();
    // The pass's latest outcome (a string literal), drawn counted; value is an optional number for the line (-1: none)
    void note(Pass pass, const char* outcome, bool drawn, S32 value = -1);
    // The main view's G-buffer size in the snapshot
    void noteTarget(U32 width, U32 height);
    // The camera the main G-buffer was drawn with (FSPrecipitation::captureSceneCamera): its projection (16 floats,
    // column major, the usual OpenGL form) and the G-buffer's size
    void noteCamera(const F32* proj, U32 width, U32 height);
    // A weather pass found the GL matrices (stack_proj, its current projection) the same as that camera, or not
    void noteStack(const char* pass, bool differs, const F32* stack_proj);
    // The depth target the haze pass read and the screen it drew into
    void noteDepth(U32 depth_width, U32 depth_height, U32 screen_width, U32 screen_height);
    // Every display(): starts recording at a snapshot's first frame, writes the line at the first frame after it
    void frame();
}

#endif // FS_WEATHER_H
