/**
 * @file fsweathermath.cpp
 * @brief Weather: wind, rain fall speed and shelter math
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

#include "fsweathermath.h"

#include <algorithm>
#include <cmath>
#include <cctype>
#include <cstdio>
#include <cstdlib>

namespace fsweather
{
    namespace
    {
        const F32 NO_SURFACE = -1e9f;
        const F32 TWO_PI = 6.2831853f;

        F32 wrapPi(F32 a)
        {
            a = std::fmod(a + 3.1415927f, TWO_PI);
            if (a < 0.f) a += TWO_PI;
            return a - 3.1415927f;
        }
    }

    F32 gustiness(F64 t)
    {
        // Periods in seconds, deliberately not multiples of each other.
        static const F64 period[] = {60.0, 27.0, 13.0, 7.3, 4.1};
        static const F64 weight[] = {1.0, 0.8, 0.6, 0.4, 0.3};
        F64 sum = 0., total = 0.;
        for (int i = 0; i < 5; ++i)
        {
            sum += weight[i] * std::sin(TWO_PI * t / period[i] + i * 1.7);
            total += weight[i];
        }
        const F64 n = 0.5 + 0.5 * sum / total;
        return (F32)std::pow(std::min(1.0, std::max(0.0, n)), 1.4);
    }

    LLVector2 windDirFromCompass(F32 from_deg)
    {
        const F32 r = from_deg * DEG_TO_RAD;
        return LLVector2(-std::sin(r), -std::cos(r));
    }

    LLVector2 wrapDrift(const LLVector2& drift, F32 period_m)
    {
        return LLVector2(std::fmod(drift.mV[VX], period_m), std::fmod(drift.mV[VY], period_m));
    }

    void advanceWind(WindState& s, const WindParams& p, F32 dt, F32 target_heading_rad)
    {
        dt = std::min(1.f, std::max(0.f, dt));
        s.time += dt;
        const F32 g = gustiness(s.time);
        const F32 level = p.lull + (p.gust - p.lull) * g;
        const F32 speed = 18.f * std::pow(std::max(0.f, level), 1.5f);

        const F32 tau = p.follow_region ? 20.f : 3.f;
        s.heading_rad = wrapPi(s.heading_rad + wrapPi(target_heading_rad - s.heading_rad) * (1.f - std::exp(-dt / tau)));
        const F32 swing = 0.18f * g * std::sin((F32)(s.time * 0.9));
        const F32 h = s.heading_rad + swing;
        s.velocity = LLVector2(std::cos(h), std::sin(h)) * speed;
        s.drift = wrapDrift(s.drift + s.velocity * dt, DRIFT_PERIOD_M);
    }

    F32 rainFallSpeed(F32 diameter_mm)
    {
        return std::max(0.f, 9.65f - 10.3f * std::exp(-0.6f * diameter_mm));
    }

    LLVector2 shelterCentre(const LLVector2& prev, const LLVector2& camera, F32 texel_m, F32 follow_m)
    {
        if (std::fabs(camera.mV[VX] - prev.mV[VX]) < follow_m && std::fabs(camera.mV[VY] - prev.mV[VY]) < follow_m)
        {
            return prev;
        }
        return LLVector2(std::floor(camera.mV[VX] / texel_m + 0.5f) * texel_m,
                         std::floor(camera.mV[VY] / texel_m + 0.5f) * texel_m);
    }

    bool shelterNeedsRedraw(bool valid, const LLVector3& drawn_at, const LLVector3& camera, F32 seconds_since_draw, bool changed,
                            F32 move_m, F32 max_age_s)
    {
        const F32 dx = camera.mV[VX] - drawn_at.mV[VX];
        const F32 dy = camera.mV[VY] - drawn_at.mV[VY];
        return !valid || changed || seconds_since_draw >= max_age_s
            || dx * dx + dy * dy >= move_m * move_m
            || std::fabs(camera.mV[VZ] - drawn_at.mV[VZ]) >= move_m;
    }

    bool shelterCountsBlended(F32 alpha, bool fullbright, F32 glow)
    {
        return alpha >= SHELTER_MIN_ALPHA && !fullbright && glow <= 0.f;
    }

    F32 HeightGrid::heightAt(const LLVector2& xy) const
    {
        const S32 ix = (S32)std::floor((xy.mV[VX] - origin.mV[VX]) / texel);
        const S32 iy = (S32)std::floor((xy.mV[VY] - origin.mV[VY]) / texel);
        if (ix < 0 || iy < 0 || ix >= size || iy >= size) return NO_SURFACE;
        return top[(size_t)iy * size + ix];
    }

    F32 windSlope(F32 wind_speed, bool snow)
    {
        const F32 s = wind_speed / (snow ? 1.f : 6.5f);
        return std::min(s, snow ? 5.5f : 2.75f);
    }

    // Shared with fs_sheltered_slanted (app_settings/shaders/class3/deferred/fsShelterF.glsl), which
    // mirrors this function line for line. Keep both in step:
    //   no surface        -1e9
    //   bias              0.05 m (a surface counts when higher than the point or path + bias)
    //   slope cap         rain 2.75, snow 5.5 (horizontal metres per metre of fall)
    //   covered           a surface above the point (bias included): sheltered, whatever the wind. The map
    //                     holds only the topmost surface, so a doorway and a wall under the eave look the same;
    //                     treating the roof's upwind edge as open let rain and snow into closed rooms.
    //   calm              slope < 1e-4: only the column above the point counts
    //   reach upwind      rain 8 m, snow 12 m, the last sample clamped to the reach
    //   step              max(texel, 0.05 m), one map texel (80 m / 512 = 0.156 m)
    //   first sample      one step upwind
    //   path height       z + min(d / slope, 12 m)
    //   heights           nearest texel, floor((xy - map origin) / texel), nothing outside the map
    bool shelteredSlanted(const HeightGrid& g, const LLVector3& pos, const LLVector2& wind_dir, F32 slope, bool snow)
    {
        // Horizontal reach upwind: rain 8 m, snow 12 m. The path climbs 1/slope metres per metre upwind, capped at 12 m up.
        const F32 reach = snow ? 12.f : 8.f;
        const F32 bias = 0.05f;
        const F32 z0 = pos.mV[VZ];
        const LLVector2 xy(pos.mV[VX], pos.mV[VY]);
        slope = std::min(std::max(slope, 0.f), snow ? 5.5f : 2.75f);

        if (g.heightAt(xy) > z0 + bias) return true; // covered: a wall under the eave looks like a doorway in the map
        if (slope < 1e-4f) return false;             // calm and open

        // The walk is dense, so a thin wall between two samples still blocks.
        const F32 step = std::max(g.texel, 0.05f);
        for (F32 d = step; d < reach + step * 0.5f; d += step)
        {
            const F32 dd = std::min(d, reach);
            const F32 path_z = z0 + std::min(dd / slope, 12.f);
            if (g.heightAt(xy - wind_dir * dd) > path_z + bias) return true;
        }
        return false;
    }

    void advanceGround(GroundState& g, F32 dt, bool raining, F32 amount, F32 melt, bool cold)
    {
        if (!(dt > 0.f)) return; // NaN, zero or negative: leave the levels alone
        dt = std::min(dt, 1.f);
        amount = std::min(std::max(amount, 0.f), 1.f);
        // Weather: ice on puddles (ideas from i-doll's weather work, https://github.com/i-doll/phoenix-firestorm,
        // feat/weather). Standing water freezes over while it is cold and thaws after, quickly in rain. Frozen water
        // hardly drains or dries: the puddles' fall below is slowed by the ice there was at the start of this step.
        const F32 ice_before = g.ice > 0.f ? std::min(g.ice, 1.f) : 0.f; // NaN takes 0
        {
            const F32 ice_target = (cold && g.puddle > 0.01f) ? 1.f : 0.f;
            const F32 ice_tau = ice_target > ice_before ? ICE_FREEZE_TAU : (raining && !cold ? ICE_THAW_RAIN_TAU : ICE_THAW_TAU);
            g.ice = ice_before + (ice_target - ice_before) * (1.f - std::exp(-dt / ice_tau));
            if (g.ice < 1.0e-4f) g.ice = 0.f;
        }
        const F32 puddle_before = g.puddle;
        // Weather: snow melting into puddles. The melt as a rain of its own, by how fast the snow goes.
        const F32 melt_rain = melt > 0.f ? std::min(melt / dt * SNOW_MELT_WET, 1.f) : 0.f; // NaN takes 0
        if (melt_rain > 0.f)
        {
            const F32 rain = raining ? amount : 0.f;
            const F32 target = std::max(rain, melt_rain);
            // up as rain fills them, down at the drying rate once the melt slows below what is there
            const F32 wet_tau = target > g.wet ? 8.f : (raining ? 8.f : 120.f);
            const F32 puddle_tau = target > g.puddle ? 25.f / (0.5f + target) : (raining ? 25.f / (0.5f + amount) : 150.f);
            g.wet += (target - g.wet) * (1.f - std::exp(-dt / wet_tau));
            g.puddle += (target - g.puddle) * (1.f - std::exp(-dt / puddle_tau));
        }
        else
        {
            const F32 wet_target = raining ? amount : 0.f;
            const F32 wet_tau = raining ? 8.f : 120.f;
            const F32 puddle_tau = raining ? 25.f / (0.5f + amount) : 150.f;
            g.wet += (wet_target - g.wet) * (1.f - std::exp(-dt / wet_tau));
            g.puddle += (wet_target - g.puddle) * (1.f - std::exp(-dt / puddle_tau));
        }
        // frozen water hardly drains or dries: a fall of the puddles is slowed by the ice (none without ice, as before)
        if (g.puddle < puddle_before)
        {
            g.puddle = puddle_before + (g.puddle - puddle_before) * (1.f - 0.9f * ice_before);
        }
    }

    // Mirrored by fs_puddle_threshold (app_settings/shaders/class3/deferred/fsSnowPassF.glsl); keep both in step
    F32 puddleThreshold(F32 puddle_level)
    {
        return 0.78f - 0.25f * std::sqrt(std::min(std::max(puddle_level, 0.f), 1.f));
    }
    // Weather: lying snow
    // snowMelt, snowRate, snowShare, snowSurfaceChanged and snowCellStep are mirrored by the snow memory pass
    // (app_settings/shaders/class3/deferred/fsSnowMemoryF.glsl, fs_snow_*); keep both in step (rate amount/200
    // per s, so at full snow the cover reaches the 0.6 "full" depth in about 3 minutes; the melt straight down at the
    // rate snowMeltRate gives, lee 0.05..1.0 m, surface change 0.3 m, dt capped at 1 s).
    namespace
    {
        F32 snowMelt(F32 v, F32 dt, F32 rate)
        {
            if (!(rate > 0.f)) return v; // NaN too
            return std::max(v - rate * dt, 0.f);
        }
        F32 snowRate(F32 dt, F32 amount)
        {
            if (!(amount > 0.f)) amount = 0.f; // NaN too
            return 1.f - std::exp(-dt * std::min(amount, 1.f) / 200.f);
        }
    }

    F32 snowMeltRate(bool raining, F32 sun, F32 sand, F32 wind_speed)
    {
        sun = sun > 0.f ? std::min(sun, 1.f) : 0.f; // NaN takes 0
        sand = sand > 0.f ? std::min(sand, 1.f) : 0.f;
        wind_speed = wind_speed > 0.f ? wind_speed : 0.f;
        const F32 dry = 1.f / SNOW_MELT_DRY_S;
        const F32 snow_rate = raining ? 1.f / SNOW_MELT_RAIN_S : dry + (1.f / SNOW_MELT_SUN_S - dry) * sun;
        const F32 sand_rate = raining ? dry : dry * std::clamp(wind_speed / 6.f, 0.15f, 2.f);
        return snow_rate + (sand_rate - snow_rate) * sand;
    }

    void advanceSnow(F32& level, F32 dt, bool snowing, F32 melt_rate, F32 amount, F32 cap)
    {
        if (!(dt > 0.f)) return;
        dt = std::min(dt, 1.f);
        cap = cap > 0.f ? std::min(cap, 1.f) : 0.f; // NaN takes 0
        if (!snowing)
        {
            level = snowMelt(level, dt, melt_rate);
        }
        else if (level < cap)
        {
            level = level + (cap - level) * snowRate(dt, amount);
        }
        else
        {
            level = std::max(cap, snowMelt(level, dt, melt_rate)); // a thin cover's kind on deeper snow: down to it
        }
    }

    void fillSnow(F32& level)
    {
        level = 1.f;
    }

    LLVector2 snowHexSkewed(const LLVector2& w)
    {
        const F32 st_x = w.mV[VX] / 1.5f * 1.75f;
        const F32 st_y = w.mV[VY] / 1.5f * 1.7320508f;
        return LLVector2(st_x - 0.57735027f * st_y, 1.15470054f * st_y);
    }

    LLVector2 snowHexId(const LLVector2& vtx)
    {
        const F32 k = std::floor(vtx.mV[VY] / 1024.f);
        const F32 x = vtx.mV[VX] + 512.f * k;
        return LLVector2(x - 896.f * std::floor(x / 896.f), vtx.mV[VY] - 1024.f * k);
    }

    F32 snowShare(F32 lee)
    {
        if (!(lee > 0.05f)) return 1.f;
        const F32 t = std::min((lee - 0.05f) / 0.95f, 1.f);
        return 1.f - t * t * (3.f - 2.f * t);
    }

    F32 snowNewCell(F32 general)
    {
        return general;
    }

    bool snowSurfaceChanged(F32 stored, F32 now)
    {
        return std::fabs(now - stored) > 0.3f;
    }

    F32 snowCellStep(F32 depth, F32 share, F32 dt, F32 amount, bool snowing, F32 melt_rate, F32 cap)
    {
        if (!(dt > 0.f)) return depth;
        dt = std::min(dt, 1.f);
        if (snowing)
        {
            share *= cap > 0.f ? std::min(cap, 1.f) : 0.f; // fs_snow_cap
            const F32 rate = snowRate(dt, amount);
            return depth + (share > depth ? (share - depth) * rate : (share - depth) * 0.25f * rate);
        }
        return snowMelt(depth, dt, melt_rate);
    }

    // Same march as shelteredSlanted (reach, slope cap, step, nearest texel); keep both and the GLSL twin
    // fs_reached_height (app_settings/shaders/class3/deferred/fsShelterF.glsl, reach 12 m for snow) in step.
    F32 reachedHeight(const HeightGrid& g, const LLVector2& xy, const LLVector2& wind_dir, F32 slope, bool snow)
    {
        const F32 own = g.heightAt(xy);
        if (own < NO_SURFACE * 0.5f) return own; // no surface here: nothing lies on it
        slope = std::min(std::max(slope, 0.f), snow ? 5.5f : 2.75f);
        if (slope < 1e-4f) return own;
        const F32 reach = snow ? 12.f : 8.f;
        const F32 step = std::max(g.texel, 0.05f);
        F32 best = own;
        for (F32 d = step; d < reach + step * 0.5f; d += step)
        {
            const F32 dd = std::min(d, reach);
            const F32 h = g.heightAt(xy - wind_dir * dd);
            if (h > NO_SURFACE * 0.5f) best = std::max(best, h - std::min(dd / slope, 12.f));
        }
        return best;
    }

    // Weather: snow trails
    namespace
    {
        constexpr F32 FOOT_DOWN_TOL = 0.04f;
        constexpr F32 FOOT_WINDOW_S = 0.5f;
        constexpr F32 FOOT_DRAG_M = 0.04f;
        constexpr F32 JUMP_RESET_M = 4.f;
        constexpr F32 STRIDE_M = 0.7f;
        F32 horizDist(const LLVector3& a, const LLVector3& b)
        {
            return std::hypot(a.mV[VX] - b.mV[VX], a.mV[VY] - b.mV[VY]);
        }
    }

    void FootTracker::reset()
    {
        mHistory.clear();
        mHasLast = false;
        mDown = false;
        mPressed = false;
    }

    F32 footPrintUnderside(F32 foot_low, F32 ground)
    {
        return foot_low >= ground && foot_low - ground <= 0.35f ? ground : foot_low;
    }

    bool footPlaneHeight(const F32 plane[4], F32 x, F32 y, F32& z)
    {
        if (!(plane[2] >= 0.3f))
        {
            return false; // none (0, 0, 0, 0), a wall or worse, or NaN
        }
        z = (plane[3] - plane[0] * x - plane[1] * y) / plane[2];
        return true;
    }

    F32 foliageTentWeight(S32 offset)
    {
        return (F32)(6 + 2 - std::abs(offset));
    }

    F32 foliageThrough(F32 cover)
    {
        return 1.f - 0.8f * std::clamp(cover, 0.f, 1.f);
    }

    F32 foliageOnTop(F32 solid_on_top, F32 cover, F32 leaves_on_top)
    {
        return std::max(solid_on_top * foliageThrough(cover), leaves_on_top);
    }

    bool printReaches(F32 underside, F32 allowance, F32 texel_top)
    {
        return underside <= texel_top + allowance && underside >= texel_top - 0.3f;
    }

    PrintEvent FootTracker::advance(const LLVector3& foot, F32 now)
    {
        if (mHasLast && (foot - mLast).length() > JUMP_RESET_M)
        {
            reset(); // carried: starts over
        }
        if (mHistory.empty())
        {
            mStart = now;
        }
        mHistory.emplace_back(now, foot.mV[VZ]);
        while (mHistory.front().first < now - FOOT_WINDOW_S) mHistory.pop_front();
        F32 lowest = foot.mV[VZ];
        for (const auto& h : mHistory) lowest = std::min(lowest, h.second);
        const bool down = foot.mV[VZ] - lowest <= FOOT_DOWN_TOL;
        PrintEvent ev = NONE;
        if (down && now - mStart < FOOT_WINDOW_S)
        {
            mAnchor = foot; // warming up: a foot that is down now is not a new press later
        }
        else if (down && (!mDown || !mPressed || horizDist(foot, mAnchor) >= FOOT_DRAG_M))
        {
            ev = PRESS; // !mPressed: down when the warm-up ended, the spot it stands on
            mAnchor = foot;
            mPressed = true;
        }
        mDown = down;
        mLast = foot;
        mHasLast = true;
        return ev;
    }

    int StrideTracker::advance(const LLVector3& root, F32 now)
    {
        (void)now;
        if (!mHasLast || (root - mLast).length() > JUMP_RESET_M)
        {
            mTravel = 0.f;
            mLast = root;
            mHasLast = true;
            return 0;
        }
        mTravel += horizDist(root, mLast);
        mLast = root;
        if (mTravel < STRIDE_M) return 0;
        mTravel -= STRIDE_M;
        const int side = mSide;
        mSide = -mSide;
        return side;
    }

    bool bodyPartPresses(F32 underside, F32 lowest_volume_underside)
    {
        return underside - lowest_volume_underside <= 0.2f;
    }

    bool lowerLegPresses(F32 underside, F32 lowest_volume_underside)
    {
        return underside - lowest_volume_underside <= LOWER_LEG_REACH;
    }

    bool objectPresses(F32 speed, bool physical, bool ridden, F32 half_size_max)
    {
        return (physical || speed > 0.2f || ridden) && half_size_max < 2.f;
    }

    F32 printStrength(F32 fallen_now, F32 fallen_at)
    {
        return std::exp(-std::max(fallen_now - fallen_at, 0.f) / 240.f);
    }

    bool printGone(F32 strength)
    {
        return strength < 0.03f;
    }

    void PrintStore::add(U64 region, const SnowPrint& p)
    {
        auto& d = mRegions[region];
        d.push_back(p);
        while (d.size() > MAX_PER_REGION) d.pop_front();
    }

    void PrintStore::keepRegions(const std::vector<U64>& keep_sorted)
    {
        for (auto it = mRegions.begin(); it != mRegions.end();)
            it = std::binary_search(keep_sorted.begin(), keep_sorted.end(), it->first) ? std::next(it) : mRegions.erase(it);
    }

    void PrintStore::clear()
    {
        mRegions.clear();
    }

    const std::deque<SnowPrint>* PrintStore::region(U64 r) const
    {
        auto it = mRegions.find(r);
        return it == mRegions.end() ? nullptr : &it->second;
    }

    void PrintStore::dropBuried(U64 region, F32 fallen_now)
    {
        auto it = mRegions.find(region);
        if (it == mRegions.end()) return;
        auto& d = it->second;
        d.erase(std::remove_if(d.begin(), d.end(), [&](const SnowPrint& p) { return printGone(printStrength(fallen_now, p.fallen_at)); }), d.end());
    }

    void PrintStore::pruneFar(U64 region, F32 cx, F32 cy, F32 radius)
    {
        auto it = mRegions.find(region);
        if (it == mRegions.end()) return;
        if (!(radius >= 0.f) || !std::isfinite(cx) || !std::isfinite(cy)) return; // NaN keeps all
        const F32 r2 = radius * radius;
        auto& d = it->second;
        d.erase(std::remove_if(d.begin(), d.end(), [&](const SnowPrint& p)
                               {
                                   const F32 dx = p.x - cx;
                                   const F32 dy = p.y - cy;
                                   return dx * dx + dy * dy > r2;
                               }),
                d.end());
    }

    void PrintStore::capTotal(size_t max_total)
    {
        size_t n = total();
        while (n > max_total)
        {
            std::deque<SnowPrint>* most = nullptr;
            size_t next = 0; // the second largest region's count
            for (auto& [handle, d] : mRegions)
            {
                if (!most || d.size() > most->size())
                {
                    next = most ? most->size() : 0;
                    most = &d;
                }
                else
                {
                    next = std::max(next, d.size());
                }
            }
            // the oldest of the largest, down to the next largest's count (at least one) or as many as are too many
            const size_t drop = std::min(n - max_total, std::max<size_t>(most->size() - next, 1));
            most->erase(most->begin(), most->begin() + drop);
            n -= drop;
        }
    }

    size_t PrintStore::total() const
    {
        size_t n = 0;
        for (const auto& [handle, d] : mRegions) n += d.size();
        return n;
    }

    // Mirrored by fs_snow_thickness and fs_print_depth (app_settings/shaders/class3/deferred/fsSnowCoverF.glsl); keep both in step
    F32 snowThickness(F32 level)
    {
        return level * 0.25f;
    }

    F32 printDepth(F32 pressed, F32 thickness)
    {
        return pressed * std::min(thickness, 0.15f);
    }

    // Weather: the trail map's channels. Ideas from i-doll's weather work
    // (https://github.com/i-doll/phoenix-firestorm, feat/weather), done our own way.
    static F32 trailSmooth(F32 e0, F32 e1, F32 x)
    {
        const F32 t = std::clamp((x - e0) / (e1 - e0), 0.f, 1.f);
        return t * t * (3.f - 2.f * t);
    }

    // Mirrored by fsSnowTrailV.glsl and fsSnowTrailF.glsl; keep both in step
    F32 printWallWidth(F32 min_radius)
    {
        return std::clamp(0.6f * min_radius, 0.04f, 0.07f);
    }

    F32 printPressProfile(F32 d, F32 wall)
    {
        return 1.f - trailSmooth(-0.5f * wall, 0.5f * wall, d);
    }

    F32 printRimWidth(F32 min_radius)
    {
        return std::clamp(0.8f * min_radius + 0.03f, 0.06f, 0.16f);
    }

    F32 printRimProfile(F32 d, F32 rim_width)
    {
        const F32 peak = 0.35f * rim_width;
        return trailSmooth(-0.2f * rim_width, peak, d) * (1.f - trailSmooth(peak, rim_width, d));
    }

    F32 printSmoothMin(F32 a, F32 b, F32 k)
    {
        const F32 h = std::clamp(0.5f + 0.5f * (b - a) / k, 0.f, 1.f);
        return b + (a - b) * h - k * h * (1.f - h);
    }

    F32 printOvalDistance(F32 x, F32 y, F32 rx, F32 ry)
    {
        const F32 k0 = std::sqrt((x / rx) * (x / rx) + (y / ry) * (y / ry));
        const F32 k1 = std::sqrt((x / (rx * rx)) * (x / (rx * rx)) + (y / (ry * ry)) * (y / (ry * ry)));
        return k1 > 1e-6f ? k0 * (k0 - 1.f) / k1 : -std::min(rx, ry);
    }

    F32 printSoleDistance(F32 x, F32 y, F32 rx, F32 ry)
    {
        const F32 heel = printOvalDistance(x + 0.55f * rx, y, 0.45f * rx, 0.8f * ry);
        const F32 ball = printOvalDistance(x - 0.2f * rx, y, 0.8f * rx, ry);
        return printSmoothMin(heel, ball, 0.35f * ry);
    }

    F32 printCapsuleDistance(F32 x, F32 y, F32 rx, F32 ry)
    {
        const F32 ax = std::max(std::fabs(x) - std::max(rx - ry, 0.f), 0.f);
        return std::sqrt(ax * ax + y * y) - ry;
    }

    F32 printOnLevel(F32 surface_z, F32 sole_z, F32 extra_below)
    {
        const F32 d = sole_z - surface_z; // above the surface: positive
        if (std::isnan(d))
        {
            return 0.f;
        }
        const F32 below = PRINT_LEVEL_BELOW + std::max(extra_below, 0.f);
        return (1.f - trailSmooth(PRINT_LEVEL_ABOVE, PRINT_LEVEL_ABOVE + PRINT_LEVEL_SOFT, d))
             * (1.f - trailSmooth(below, below + PRINT_LEVEL_SOFT, -d));
    }

    S32 printDragSteps(F32 dist, F32 step, S32 max_steps)
    {
        if (!(dist > step) || !(step > 0.f))
        {
            return 1;
        }
        const S32 most = std::max(max_steps, 1);
        if (dist >= step * (F32)most)
        {
            return most; // also infinity, which no cast to an integer takes
        }
        return std::clamp((S32)std::ceil(dist / step), 1, most);
    }

    bool seatedFootPresses(F32 foot_low, F32 land_z)
    {
        return foot_low - land_z <= SEATED_FOOT_REACH;
    }

    // Mirrored by the deep snow GLSL twins; keep both in step
    static F32 dsSmoothstep(F32 a, F32 b, F32 x)
    {
        F32 t = std::min(std::max((x - a) / (b - a), 0.f), 1.f);
        return t * t * (3.f - 2.f * t);
    }

    constexpr F32 DEEP_SNOW_NONE = -1.0e9f; // FS_SHELTER_NONE

    DeepSnowGrid deepSnowGrid(U32 quality, F32 range)
    {
        const F32 reach = std::min(std::max(range, 5.f), DEEP_SNOW_REACH_MAX); // the FSWeatherDeepSnowRange slider's span
        if (quality == 0) return { 128, reach };
        if (quality == 1) return { 192, reach };
        return { 256, reach };
    }

    F32 deepSnowFineCell(const DeepSnowGrid& g)
    {
        // the finest detail spreads over the range up to DEEP_SNOW_DETAIL_MAX; past it the extension rings carry it out
        return std::min(g.reach, DEEP_SNOW_DETAIL_MAX) * 0.25f * 2.f / (F32)g.n;
    }

    LLVector3d deepSnowCentre(const LLVector3d& avatar_global, const DeepSnowGrid& g)
    {
        const F64 cell = (F64)deepSnowFineCell(g);
        return LLVector3d(std::floor(avatar_global.mdV[VX] / cell) * cell,
                          std::floor(avatar_global.mdV[VY] / cell) * cell,
                          avatar_global.mdV[VZ]);
    }

    namespace
    {
        // node counts of rings 1..4 in 32nds of N/2 (ring 0: 11); rings 5..8, the extension, N/32 each
        constexpr S32 DS_RING_32NDS[4] = { 8, 6, 4, 3 };
        constexpr S32 DS_RINGS = 8;

        S32 dsRingNodes(S32 k, S32 half)
        {
            return k <= 4 ? half * DS_RING_32NDS[k - 1] / 32 : std::max(half / 16, 1);
        }

        // lowest: each ring starting at the first cell past the ring inside, the least any phase gives
        F32 dsAxisPos(S32 m, S32 ph, S32 half, bool lowest = false)
        {
            const S32 m0 = half * 11 / 32;
            if (m <= m0) return (F32)m;
            S32 e = m0;   // offset of the last node of the ring inside
            S32 idx = m0; // and its node
            for (S32 k = 1; k <= DS_RINGS; ++k)
            {
                const S32 step = 1 << k;
                const S32 mk = dsRingNodes(k, half);
                const S32 start = lowest ? e + 1 : e + step - (((ph + e) % step) + step) % step;
                if (m <= idx + mk || k == DS_RINGS) return (F32)(start + (m - idx - 1) * step);
                e = start + (mk - 1) * step;
                idx += mk;
            }
            return (F32)m; // not reached
        }
    }

    F32 deepSnowAxis(S32 m, S32 phase, S32 half)
    {
        return m >= 0 ? dsAxisPos(m, phase, half) : -dsAxisPos(-m, (256 - phase) % 256, half);
    }

    S32 deepSnowExtension(const DeepSnowGrid& g, F32 outer)
    {
        const S32 half = std::max(g.n, 2) / 2;
        const F32 fine = deepSnowFineCell(g);
        if (!(outer > 0.f) || !(fine > 0.f)) return 0; // NaN too
        const F32 cells = outer / fine;
        S32 x = 0;
        while (x < DEEP_SNOW_MAX_EXTENSION && dsAxisPos(half + x, 0, half, true) < cells) ++x;
        return x;
    }

    F32 deepSnowSpacing(F32 p, S32 half)
    {
        F32 b = (F32)(half * 11 / 32);
        if (p <= b) return 1.f + p / b;
        for (S32 k = 1; k <= DS_RINGS; ++k)
        {
            const F32 step = (F32)(1 << k);
            const F32 nb = b + step * (F32)dsRingNodes(k, half);
            if (p <= nb || k == DS_RINGS) return step * std::min(1.f + (p - b) / (nb - b), 2.f);
            b = nb;
        }
        return 512.f; // not reached
    }

    S32 deepSnowPhase(F64 centre_global, const DeepSnowGrid& g)
    {
        const F64 idx = std::floor(centre_global / (F64)deepSnowFineCell(g) + 0.5);
        const F64 ph = std::fmod(idx, 256.0);
        return (S32)(ph < 0.0 ? ph + 256.0 : ph);
    }

    F32 deepSnowThickness(F32 level)
    {
        return level * 0.25f * dsSmoothstep(0.65f, 0.9f, level);
    }

    F32 deepSnowHeight(F32 level, F32 pressed, F32 edge, F32 rim, F32 facing)
    {
        return deepSnowThickness(level) * (1.f - 0.9f * pressed) * edge * rim * facing + 0.008f;
    }

    F32 deepSnowRim(F32 u, F32 v)
    {
        return 1.f - dsSmoothstep(0.67f, 0.95f, std::max(std::fabs(u), std::fabs(v)));
    }

    F32 deepSnowMapFade(F32 dist_to_map_edge)
    {
        return dsSmoothstep(0.f, 3.f, dist_to_map_edge);
    }

    F32 deepSnowFade(F32 u, F32 v, F32 dist_to_map_edge)
    {
        return deepSnowRim(u, v) * deepSnowMapFade(dist_to_map_edge);
    }

    bool deepSnowJump(F32 dz, F32 slope_dz)
    {
        return std::fabs(dz - slope_dz) > 0.10f;
    }

    bool deepSnowEdgeEnd(F32 surface, F32 water_z, F32 eff_level, bool upper_of_jump)
    {
        return !(surface > DEEP_SNOW_NONE) || surface < water_z + 0.05f || !deepSnowCovers(eff_level) || upper_of_jump;
    }

    // Twin of fs_deep_erfinv_share: erfinv(1 - 2 share), share in (0, 1), single precision (M. Giles, 2010), from the
    // share itself so the tails keep their precision
    static F32 dsErfinvShare(F32 share)
    {
        F32 w = -std::log(4.f * share * (1.f - share));
        F32 p;
        if (w < 5.f)
        {
            w -= 2.5f;
            p = 2.81022636e-08f;
            p = 3.43273939e-07f + p * w;
            p = -3.5233877e-06f + p * w;
            p = -4.39150654e-06f + p * w;
            p = 0.00021858087f + p * w;
            p = -0.00125372503f + p * w;
            p = -0.00417768164f + p * w;
            p = 0.246640727f + p * w;
            p = 1.50140941f + p * w;
        }
        else
        {
            w = std::sqrt(w) - 3.f;
            p = -0.000200214257f;
            p = 0.000100950558f + p * w;
            p = 0.00134934322f + p * w;
            p = -0.00367342844f + p * w;
            p = 0.00573950773f + p * w;
            p = -0.0076224613f + p * w;
            p = 0.00943887047f + p * w;
            p = 1.00167406f + p * w;
            p = 2.83297682f + p * w;
        }
        return p * (1.f - 2.f * share);
    }

    // the roof map's top at texel (x, y), no surface outside it (fs_shelter_texel_height)
    static F32 dsTop(const std::vector<F32>& top, S32 size, S32 x, S32 y)
    {
        return x < 0 || y < 0 || x >= size || y >= size ? DEEP_SNOW_NONE : top[(size_t)y * size + x];
    }

    static bool dsHas(F32 h)
    {
        return h > 0.5f * DEEP_SNOW_NONE;
    }

    // twin of fs_deep_pair_jumps
    static bool dsPairJumps(F32 a0, F32 a, F32 b, F32 b1)
    {
        if (!dsHas(a) || !dsHas(b))
        {
            return true;
        }
        const F32 dz = b - a;
        if (!dsHas(a0) && !dsHas(b1))
        {
            return deepSnowJump(dz, 0.f);
        }
        return (!dsHas(a0) || deepSnowJump(dz, a - a0)) && (!dsHas(b1) || deepSnowJump(dz, b1 - b));
    }

    // twin of fs_deep_slope
    static F32 dsSlope(F32 sm, F32 s0, F32 sp, F32 step_m)
    {
        const F32 dm = s0 - sm;
        const F32 dp = sp - s0;
        const F32 d = dsHas(sm) && dsHas(sp) ? (std::fabs(dm) < std::fabs(dp) ? dm : dp)
                                             : (dsHas(sm) ? dm : (dsHas(sp) ? dp : 0.f));
        return d / step_m;
    }

    // twin of fs_deep_steep_slope
    static F32 dsSteepSlope(F32 smm, F32 sm, F32 s0, F32 sp, F32 spp, F32 step_m)
    {
        const F32 dm = dsHas(sm) && !dsPairJumps(sp, s0, sm, smm) ? s0 - sm : 0.f;
        const F32 dp = dsHas(sp) && !dsPairJumps(sm, s0, sp, spp) ? sp - s0 : 0.f;
        return (std::fabs(dm) > std::fabs(dp) ? dm : dp) / step_m;
    }

    // twin of fs_deep_soft_end_texel
    static bool dsSoftEnd(const std::vector<F32>& top, const std::vector<F32>& level, S32 size, S32 x, S32 y, F32 texel,
                          bool steep)
    {
        const F32 h = dsTop(top, size, x, y);
        if (!dsHas(h))
        {
            return false;
        }
        auto at = [&](S32 dx, S32 dy) { return dsTop(top, size, x + dx, y + dy); };
        const F32 gx = steep ? dsSteepSlope(at(-2, 0), at(-1, 0), h, at(1, 0), at(2, 0), texel)
                             : dsSlope(at(-1, 0), h, at(1, 0), texel);
        const F32 gy = steep ? dsSteepSlope(at(0, -2), at(0, -1), h, at(0, 1), at(0, 2), texel)
                             : dsSlope(at(0, -1), h, at(0, 1), texel);
        const F32 facing = dsSmoothstep(0.55f, 0.85f, 1.f / std::sqrt(1.f + gx * gx + gy * gy));
        return !deepSnowCovers(deepSnowEffectiveLevel(level[(size_t)y * size + x], facing));
    }

    bool deepSnowEndTexel(const std::vector<F32>& top, const std::vector<F32>& level, S32 size, S32 x, S32 y, F32 texel,
                          F32 water_z)
    {
        auto at = [&](S32 dx, S32 dy) { return dsTop(top, size, x + dx, y + dy); };
        const F32 h = at(0, 0);
        const bool jump = (h > at(1, 0) && dsPairJumps(at(-1, 0), h, at(1, 0), at(2, 0)))
                  || (h > at(-1, 0) && dsPairJumps(at(1, 0), h, at(-1, 0), at(-2, 0)))
                  || (h > at(0, 1) && dsPairJumps(at(0, -1), h, at(0, 1), at(0, 2)))
                  || (h > at(0, -1) && dsPairJumps(at(0, 1), h, at(0, -1), at(0, -2)));
        static const S32 d[4][2] = { { -1, 0 }, { 1, 0 }, { 0, -1 }, { 0, 1 } };
        bool crease = false;
        for (const auto& o : d)
        {
            crease = crease || (h - at(o[0], o[1]) > 0.05f && dsSoftEnd(top, level, size, x + o[0], y + o[1], texel, true));
        }
        return deepSnowEdgeEnd(h, water_z, dsSoftEnd(top, level, size, x, y, texel, false) ? 0.f : 1.f, jump || crease);
    }

    F32 deepSnowEdgeField(const std::vector<U8>& end, S32 size, S32 x, S32 y, F32 texel)
    {
        F32 share = 0.f;
        F32 wsum = 0.f;
        for (S32 j = -4; j <= 4; ++j)
        {
            for (S32 i = -4; i <= 4; ++i)
            {
                const F32 w = std::exp(-0.5f * (F32)(i * i + j * j));
                const S32 tx = std::min(std::max(x + i, 0), size - 1);
                const S32 ty = std::min(std::max(y + j, 0), size - 1);
                share += w * (end[(size_t)ty * size + tx] ? 1.f : 0.f);
                wsum += w;
            }
        }
        share = std::min(std::max(share / wsum, 1.0e-6f), 1.f - 1.0e-6f);
        return 1.41421356f * dsErfinvShare(share) * texel; // sigma 1 texel
    }

    F32 deepSnowBank(F32 dist)
    {
        return dsSmoothstep(0.f, DEEP_SNOW_BANK, dist);
    }

    F32 deepSnowLeeEdge(F32 lee_level, F32 grad_len, F32 width, F32 eff_level)
    {
        const F32 cap = std::min(dsSmoothstep(0.65f, 0.9f, lee_level) / std::max(dsSmoothstep(0.65f, 0.9f, eff_level), 1.0e-4f), 1.f);
        return std::min(dsSmoothstep(0.f, width, (lee_level - 0.65f) / std::max(grad_len, 1.0e-4f)), cap);
    }

    bool deepSnowValid(F32 surface, F32 water_z, F32 level, bool in_maps)
    {
        return surface > DEEP_SNOW_NONE && surface >= water_z + 0.05f && level > 0.65f && in_maps;
    }

    bool deepSnowHardInvalid(F32 r)
    {
        return r < 0.f && r > -1.5f;
    }

    bool deepSnowRoughNode(F32 r)
    {
        return r < -2.5f;
    }

    bool deepSnowRoughDrops(F32 r, bool lowered)
    {
        return deepSnowRoughNode(r) && !lowered;
    }

    bool deepSnowTriangle(F32 r0, F32 r1, F32 r2)
    {
        if (deepSnowHardInvalid(r0) || deepSnowHardInvalid(r1) || deepSnowHardInvalid(r2)) return false;
        return r0 >= 0.f || r1 >= 0.f || r2 >= 0.f;
    }

    F32 deepSnowSlopeAllow(const F32 r[3], const F32 sx[3], const F32 sy[3], F32 ex, F32 ey)
    {
        F32 allow = 0.f;
        for (S32 i = 0; i < 3; ++i)
        {
            if (r[i] >= 0.f)
            {
                allow = std::max(allow, std::min(std::fabs(sx[i]), DEEP_SNOW_HOLD_SLOPE) * ex +
                                        std::min(std::fabs(sy[i]), DEEP_SNOW_HOLD_SLOPE) * ey);
            }
        }
        return allow;
    }

    bool deepSnowLowered(F32 s, F32 s_min, F32 slope_allow)
    {
        return s - s_min > 0.10f + slope_allow;
    }

    bool deepSnowStands(F32 h, F32 top, F32 slope, F32 texel)
    {
        return h - top > 0.05f + std::min(slope * texel * 1.5f, 0.15f);
    }

    bool deepSnowCovers(F32 eff_level)
    {
        return eff_level > 0.65f;
    }

    bool deepSnowRough(S32 jumping_mask)
    {
        const S32 m = jumping_mask & 15;
        const S32 count = (m & 1) + ((m >> 1) & 1) + ((m >> 2) & 1) + ((m >> 3) & 1);
        return count >= 3 || m == 3 || m == 12;
    }

    F32 deepSnowEffectiveLevel(F32 level, F32 facing)
    {
        return level * facing;
    }

    F32 deepSnowRoughProbe(S32 probe)
    {
        static const F32 dist[3] = { 0.06f, 0.15f, 0.30f };
        return dist[std::min(std::max(probe, 0), 2)];
    }

    F32 deepSnowLeeWidth(F32 mem_cell)
    {
        return std::max(DEEP_SNOW_BANK, 2.f * mem_cell);
    }

    bool deepSnowLiftsNeighbour(F32 r)
    {
        return deepSnowHardInvalid(r) || deepSnowRoughNode(r);
    }

    bool deepSnowLowNode(F32 r)
    {
        return r <= -1.5f && r >= -2.5f;
    }

    F32 deepSnowGridHeight(F32 r, bool lifted)
    {
        if (lifted || (r < 0.f && !deepSnowLowNode(r)))
        {
            return 0.008f;
        }
        return r < 0.f ? 0.008f + std::min(r - DEEP_SNOW_LOW, 0.f) : r;
    }

    F32 avatarSnowStep(F32 snow, F32 dt, F32 snowing, F32 raining, bool covered)
    {
        if (std::isnan(dt)) return snow;
        dt = std::min(std::max(dt, 0.f), 1.f);
        F32 rate;
        if (snowing > 0.f && !covered) rate = (0.2f + std::min(snowing, 1.f)) / 180.f;
        else if (raining > 0.f) rate = -1.f / 60.f;
        else rate = covered ? -1.f / 120.f : -1.f / 600.f;
        return std::min(std::max(snow + rate * dt, 0.f), 1.f);
    }

    F32 avatarWetStep(F32 wet, F32 dt, F32 raining, F32 snow_melted, bool covered)
    {
        if (std::isnan(dt)) return wet;
        dt = std::min(std::max(dt, 0.f), 1.f);
        snow_melted = std::max(snow_melted, 0.f);
        wet += snow_melted;
        if (raining > 0.f && !covered) wet += (0.2f + std::min(raining, 1.f)) / 75.f * dt;
        else if (snow_melted <= 0.f) wet -= (covered ? 1.f / 300.f : 1.f / 180.f) * dt;
        return std::min(std::max(wet, 0.f), 1.f);
    }

    void assignSlots(std::vector<SlotCandidate>& c, F32 margin)
    {
        bool used[AVATAR_SLOTS + 1] = {};
        // kept between calls: this runs every frame, and a fresh list allocated each time
        static thread_local std::vector<SlotCandidate*> waiting;
        waiting.clear();
        for (SlotCandidate& x : c)
        {
            if (x.slot >= 1 && x.slot <= AVATAR_SLOTS && !used[x.slot])
            {
                used[x.slot] = true;
            }
            else
            {
                x.slot = 0;
                waiting.push_back(&x);
            }
        }
        std::sort(waiting.begin(), waiting.end(), [](const SlotCandidate* a, const SlotCandidate* b) { return a->dist < b->dist; });

        S32 next = 1;
        for (SlotCandidate* x : waiting)
        {
            while (next <= AVATAR_SLOTS && used[next]) ++next;
            if (next <= AVATAR_SLOTS)
            {
                x->slot = next;
                used[next] = true;
                continue;
            }
            SlotCandidate* farthest = nullptr;
            for (SlotCandidate& y : c)
            {
                if (y.slot > 0 && (!farthest || y.dist > farthest->dist)) farthest = &y;
            }
            if (!farthest || x->dist + margin > farthest->dist) break; // the rest wait farther still
            x->slot = farthest->slot;
            farthest->slot = 0;
        }
    }
    F32 stormRain(F32 amount, bool snow)
    {
        return snow ? 0.f : std::clamp(3.f * amount, 0.f, 1.f);
    }

    F32 stormBoost(F32 amount, bool thunder_on, bool snow, F32 max)
    {
        return thunder_on && !snow ? std::min(amount * 1.2f, max) : amount;
    }

    F32 thunderMeanInterval(F32 rain, F32 strikes)
    {
        const F32 t = std::clamp((rain - 0.4f) / 0.6f, 0.f, 1.f);
        return 70.f * std::pow(10.f / 70.f, t) * std::pow(4.f, 1.f - 2.f * strikes);
    }

    F32 ThunderRng::next()
    {
        s ^= s << 13;
        s ^= s >> 7;
        s ^= s << 17;
        return (F32)(s >> 40) / 16777216.f;
    }

    F32 thunderNextWait(ThunderRng& rng, F32 rain, F32 strikes, bool storm_begun)
    {
        if (storm_begun)
        {
            return 3.f + 5.f * rng.next();
        }
        return std::clamp(-thunderMeanInterval(rain, strikes) * std::log(1.f - rng.next()), 2.f, 480.f);
    }

    F32 ThunderRng::signedNext()
    {
        return next() * 2.f - 1.f;
    }

    Strike makeStrike(ThunderRng& rng, F32 distance)
    {
        Strike k;
        if (distance >= 0.f)
        {
            k.distance = distance;
        }
        else if (rng.next() < 1.f / 15.f)
        {
            k.close = true;
            k.distance = 80.f + 170.f * rng.next();
        }
        else
        {
            k.distance = 300.f * std::pow(20.f, rng.next());
        }
        const F32 a = rng.next() * 6.2831853f;
        k.dir = LLVector2(std::cos(a), std::sin(a));
        k.leader = 0.05f + 0.07f * rng.next();
        const F32 amp0 = std::clamp(1400.f / (400.f + k.distance), 0.15f, k.close ? 2.4f : 1.6f);
        const S32 n = 2 + (S32)(rng.next() * 3.f) % 3; // 2..4
        F32 at = k.leader;
        for (S32 i = 0; i < n; ++i)
        {
            if (i > 0) at += 0.04f + 0.14f * rng.next();
            k.strokes.push_back({ at, i == 0 ? amp0 : amp0 * (0.4f + 0.6f * rng.next()) });
        }
        k.bolt = rng.next() < 0.85f && k.distance <= 4500.f;
        return k;
    }

    F32 flashAt(const Strike& s, F32 t)
    {
        if (t > 1.5f) return 0.f;
        F32 sum = 0.f;
        for (const Stroke& k : s.strokes)
        {
            if (t < k.at) continue;
            const F32 d = t - k.at;
            sum += k.amp * (std::exp(-d / 0.06f) + 0.25f * std::exp(-d / 0.4f));
        }
        return sum;
    }

    F32 boltLight(const Strike& s, F32 t, bool fork)
    {
        if (s.strokes.empty()) return 0.f;
        F32 sum = 0.f;
        for (const Stroke& k : s.strokes)
        {
            if (t < k.at) continue;
            const F32 d = t - k.at;
            sum += (k.amp / s.strokes[0].amp) * (std::exp(-d / 0.045f) + 0.15f * std::exp(-d / 0.25f));
            if (fork) break;
        }
        return sum;
    }

    F32 thunderDelay(F32 d)
    {
        return d / 343.f;
    }

    F32 thunderGain(F32 d)
    {
        return std::clamp(900.f / (500.f + d), 0.12f, 0.6f);
    }

    ThunderClip thunderClip(F32 d, F32 r, bool close)
    {
        if (close) return r < 0.5f ? CLIP_CRACK1 : CLIP_CRACK2;
        if (d < 1200.f) return r < 1.f / 3.f ? CLIP_CRACK1 : (r < 2.f / 3.f ? CLIP_CRACK2 : CLIP_DOUBLE);
        if (d < 3000.f) return r < 0.5f ? CLIP_ROLL : CLIP_CRACK2;
        return r < 0.6f ? CLIP_FAR : CLIP_ROLL;
    }

    namespace
    {
        // Midpoint displacement of the polyline a..b; each midpoint is pushed (+-1, +-0.6, +-0.25) x length x rough
        std::vector<LLVector3> displace(ThunderRng& rng, const LLVector3& a, const LLVector3& b, S32 levels, F32 rough)
        {
            std::vector<LLVector3> p{ a, b };
            for (S32 l = 0; l < levels; ++l)
            {
                std::vector<LLVector3> q;
                q.reserve(p.size() * 2);
                for (size_t i = 0; i + 1 < p.size(); ++i)
                {
                    const F32 len = (p[i + 1] - p[i]).length();
                    LLVector3 m = (p[i] + p[i + 1]) * 0.5f;
                    m += LLVector3(rng.signedNext(), rng.signedNext() * 0.6f, rng.signedNext() * 0.25f) * (len * rough);
                    q.push_back(p[i]);
                    q.push_back(m);
                }
                q.push_back(p.back());
                p.swap(q);
            }
            return p;
        }
    }

    std::vector<BoltSegment> makeBolt(ThunderRng& rng)
    {
        std::vector<BoltSegment> out;
        const LLVector3 top(rng.signedNext() * 150.f, rng.signedNext() * 100.f, 1200.f + 800.f * rng.next());
        const LLVector3 foot(rng.signedNext() * 200.f, 0.f, 0.f);
        const std::vector<LLVector3> main = displace(rng, top, foot, 6, 0.22f);
        for (size_t i = 0; i + 1 < main.size(); ++i) out.push_back({ main[i], main[i + 1], 1.f, false });

        const S32 n = 2 + (S32)(rng.next() * 4.f) % 4; // 2..5
        for (S32 k = 0; k < n; ++k)
        {
            // from the upper two thirds: the first 42 of the 64 segments
            const LLVector3 from = main[(size_t)(rng.next() * 42.f) % 42];
            const F32 len = top.mV[VZ] * (0.15f + 0.3f * rng.next());
            LLVector3 dir(rng.signedNext(), rng.signedNext() * 0.6f, -(0.3f + 0.7f * rng.next()));
            dir.normalize();
            LLVector3 end = from + dir * len;
            end.mV[VZ] = std::max(end.mV[VZ], 0.f);
            const std::vector<LLVector3> f = displace(rng, from, end, 4, 0.25f);
            const F32 w = 0.55f * (1.f - 0.7f * (F32)k / (F32)n);
            for (size_t i = 0; i + 1 < f.size(); ++i) out.push_back({ f[i], f[i + 1], w, true });
        }
        return out;
    }

    RainMix rainMix(F32 rain, F32 openness, F32 roof_cover, F32 roof_dist, F32 height_above, F32 underwater_depth)
    {
        const F32 level = 0.55f * std::sqrt(std::max(rain, 0.f));
        const F32 open = (0.15f + 0.85f * std::clamp(openness, 0.f, 1.f)) * (1.f - 0.75f * std::clamp((height_above - 6.f) / 32.f, 0.f, 1.f));
        const F32 a = rain * 1.5707963f;
        const F32 c = std::clamp((roof_cover - 0.35f) / 0.5f, 0.f, 1.f);
        RainMix m;
        m.light = std::cos(a) * level * open * 0.49f;
        m.heavy = std::sin(a) * level * open;
        m.roof = level * c * c * (3.f - 2.f * c) * std::clamp(3.f / std::max(roof_dist, 0.01f), 0.2f, 1.f) * 0.49f;
        if (underwater_depth > 0.f)
        {
            const F32 f = std::exp(-underwater_depth / 3.f) * 0.7f;
            m.light *= f;
            m.heavy *= f;
            m.roof = 0.f;
        }
        return m;
    }

    // Mirrors fs_rain_hash / fs_rain_noise (fsRainNoiseF.glsl) in floats; keep both in step
    static F32 fractf(F32 x) { return x - std::floor(x); }
    F32 rainHash(F32 x, F32 y)
    {
        F32 qx = fractf(x * 0.1031f), qy = fractf(y * 0.1031f), qz = fractf(x * 0.1031f);
        const F32 d = qx * (qy + 33.33f) + qy * (qz + 33.33f) + qz * (qx + 33.33f);
        qx += d; qy += d; qz += d;
        return fractf((qx + qy) * qz);
    }

    F32 rainNoise(F32 x, F32 y, F32 period)
    {
        const F32 ix = std::floor(x), iy = std::floor(y);
        F32 fx = x - ix, fy = y - iy;
        fx = fx * fx * (3.f - 2.f * fx);
        fy = fy * fy * (3.f - 2.f * fy);
        auto m = [period](F32 v) { return v - period * std::floor(v / period); };
        const F32 a = rainHash(m(ix), m(iy));
        const F32 b = rainHash(m(ix + 1.f), m(iy));
        const F32 c = rainHash(m(ix), m(iy + 1.f));
        const F32 d = rainHash(m(ix + 1.f), m(iy + 1.f));
        const F32 top = a + (b - a) * fx, bot = c + (d - c) * fx;
        return top + (bot - top) * fy;
    }

    // Mirrors fs_ground_grad / fs_ground_gnoise / fs_ground_pattern (fsRainNoiseF.glsl); keep them in step
    static F32 wrapf(F32 v, F32 period) { return v - period * std::floor(v / period); }
    F32 groundGradNoise(F32 x, F32 y, F32 period, F32 salt)
    {
        const F32 ix = std::floor(x), iy = std::floor(y);
        const F32 fx = x - ix, fy = y - iy;
        const F32 ux = fx * fx * fx * (fx * (fx * 6.f - 15.f) + 10.f);
        const F32 uy = fy * fy * fy * (fy * (fy * 6.f - 15.f) + 10.f);
        auto corner = [&](F32 i, F32 j)
        {
            const F32 a = 6.2831853f * rainHash(wrapf(ix + i, period) + salt, wrapf(iy + j, period));
            return std::cos(a) * (fx - i) + std::sin(a) * (fy - j);
        };
        const F32 a = corner(0.f, 0.f), b = corner(1.f, 0.f), c = corner(0.f, 1.f), d = corner(1.f, 1.f);
        const F32 top = a + (b - a) * ux, bot = c + (d - c) * ux;
        return top + (bot - top) * uy;
    }

    F32 groundPattern(F32 gx, F32 gy)
    {
        const F32 sx = gx / 24.f, sy = gy / 24.f; // the warp's lattice, turned by (2, 1; -1, 2)
        const F32 px = 2.f * sx + sy, py = 2.f * sy - sx;
        const F32 wx = gx + 2.f * groundGradNoise(px, py, 32.f, 11.f);
        const F32 wy = gy + 2.f * groundGradNoise(px, py, 32.f, 23.f);
        const F32 ax = wx / 12.f, ay = wy / 12.f; // big blobs, turned by (2, 1; -1, 2)
        const F32 cx = wx / 4.8f, cy = wy / 4.8f; // small blobs, turned by (1, 2; -2, 1)
        const F32 n1 = groundGradNoise(2.f * ax + ay, 2.f * ay - ax, 64.f, 0.f);
        const F32 n2 = groundGradNoise(cx + 2.f * cy, cy - 2.f * cx, 160.f, 37.f);
        return std::clamp(0.5f + 0.65f * n1 + 0.35f * n2, 0.f, 1.f);
    }

    static F32 smoothstepf(F32 e0, F32 e1, F32 x)
    {
        const F32 t = std::clamp((x - e0) / (e1 - e0), 0.f, 1.f);
        return t * t * (3.f - 2.f * t);
    }

    // Mirrors fs_puddle_edge (fsRainNoiseF.glsl) up close (detail 1); keep both in step
    F32 puddleEdge(F32 gx, F32 gy)
    {
        const F32 ex = gx / 0.96f, ey = gy / 0.96f; // turned by (2, -1; 1, 2): 800 nodes per 768 m
        return 0.06f * groundGradNoise(2.f * ex - ey, ex + 2.f * ey, 800.f, 53.f);
    }

    // Mirrors fs_puddle_slope_bias (fsRainNoiseF.glsl); keep both in step
    F32 puddleSlopeBias(F32 normal_z)
    {
        return -6.f * std::max(0.996f - std::clamp(normal_z, 0.f, 1.f), 0.f); // nothing below about 5 degrees
    }

    // Mirrors fs_puddle_share (fsRainNoiseF.glsl) at its close rim width (0.12); keep both in step
    F32 puddleAt(F32 pattern, F32 puddle_level)
    {
        const F32 th = puddleThreshold(puddle_level);
        return smoothstepf(th - 0.04f, th + 0.08f, pattern);
    }

    // Weather: ice on puddles. Mirrors fs_puddle_frozen (fsSnowPassF.glsl) at its close edge width (0.12); keep both
    // in step. The freeze front: ice x 0.6 - 0.04 against how far the pattern lies above the puddle's edge, so the
    // shallow rims freeze first and at ice 1 every puddle (pattern at most 1, threshold at least 0.53) is frozen.
    F32 puddleFrozenAt(F32 pattern, F32 puddle_level, F32 ice)
    {
        if (!(ice > 0.f)) return 0.f; // NaN too
        ice = std::min(ice, 1.f);
        const F32 above = pattern - puddleThreshold(puddle_level) - 0.02f;
        const F32 front = ice * 0.6f - 0.04f - above;
        return smoothstepf(0.f, 0.08f, ice) * smoothstepf(-0.06f, 0.06f, front);
    }

    F32 snowCoverAt(F32 pattern, F32 snow_level)
    {
        const F32 field = 0.7f * pattern + 0.15f;
        const F32 t = 1.f - 1.12f * std::clamp(snow_level / 0.6f, 0.f, 1.f);
        return smoothstepf(t, t + 0.12f, field);
    }

    F32 snowBounce(F32 snow_level, F32 sand)
    {
        const F32 share = std::clamp(snow_level / 0.6f, 0.f, 1.f);
        const F32 albedo = 0.8f + (0.35f - 0.8f) * std::clamp(sand, 0.f, 1.f);
        return share * albedo * 0.6f;
    }

    F32 blowStrength(F32 wind_speed, F32 snow_level)
    {
        if (!(wind_speed > 0.f) || !(snow_level > 0.f)) return 0.f;
        return smoothstepf(5.f, 12.f, wind_speed) * smoothstepf(0.2f, 0.5f, snow_level);
    }

    StepSurface chooseStep(const StepInputs& in)
    {
        if (!in.weather_on || !in.outdoors || in.below_water) return STEP_NORMAL;
        if (in.lying_snow && in.snow_level >= 0.15f && in.normal_z > 0.7f && snowCoverAt(in.pattern, in.snow_level) > 0.5f)
            return STEP_SNOW;
        // the puddle field as fs_pass_rain takes it: the pattern, its fine rim, lowered by the slope
        const F32 field = in.pattern + in.puddle_edge + puddleSlopeBias(in.normal_z);
        if (in.puddles_on && puddleAt(field, in.puddle_level) > 0.5f)
            return puddleFrozenAt(field, in.puddle_level, in.ice_level) > 0.5f ? STEP_NORMAL : STEP_PUDDLE; // ice: hard ground
        if (in.wet_level > 0.3f) return STEP_WET;
        return STEP_NORMAL;
    }

    U32 TakePicker::pick(U32 count, F32 r)
    {
        if (count == 0) return 0;
        U32 t;
        if (count < 2 || last >= count)
            t = std::min((U32)(r * count), count - 1);
        else
        {
            t = std::min((U32)(r * (count - 1)), count - 2);
            if (t >= last) ++t;
        }
        last = t;
        return t;
    }

    F32 hushGain(F32 snow, F32 openness)
    {
        return 0.25f * std::clamp(snow, 0.f, 1.f) * (0.35f + 0.65f * std::clamp(openness, 0.f, 1.f));
    }

    F32 FootfallDetector::baseline() const
    {
        return std::max(std::min(min_now, min_before), 0.f);
    }

    bool FootfallDetector::update(F32 elev, F64 now)
    {
        constexpr F64 BUCKET_S = 0.75;
        constexpr F32 LAND_M = 0.05f;
        constexpr F32 LIFT_M = 0.08f;
        if (bucket_start < 0.0 || now - bucket_start > 2.0 * BUCKET_S)
        {
            min_now = min_before = elev;
            bucket_start = now;
            raised = false;
        }
        else if (now - bucket_start >= BUCKET_S)
        {
            min_before = std::min(min_now, elev);
            min_now = elev;
            bucket_start = now;
        }
        else
        {
            min_now = std::min(min_now, elev);
        }
        const F32 base = baseline();
        // flat feet raise above 0.05 m as before; the margin grows smoothly to 0.08 m with a raised baseline (heels, hover)
        if (elev > base + LAND_M + std::min(LIFT_M - LAND_M, std::max(0.f, base)))
        {
            raised = true;
            return false;
        }
        if (raised && elev <= base + LAND_M)
        {
            raised = false;
            return true;
        }
        return false;
    }

    GridShift gridShift(S64 old_x, S64 old_y, S64 new_x, S64 new_y, S32 cells)
    {
        const S64 dx = new_x - old_x;
        const S64 dy = new_y - old_y;
        if (std::llabs(dx) >= cells || std::llabs(dy) >= cells)
        {
            return { 0, 0, true };
        }
        return { (S32)dx, (S32)dy, false };
    }

    S64 gridCorner(F64 camera_global, F64 cell, S32 cells)
    {
        return (S64)std::floor(camera_global / cell) - cells / 2;
    }

    F32 puddleDip(F32 foot_length, F32 speed)
    {
        return -0.015f * std::min(std::max(foot_length / 0.25f, 0.5f), 2.f)
            * std::min(std::max(0.7f + 0.3f * speed, 0.7f), 1.6f);
    }

    FootSource footSourceKind(PrintEvent press, F32 moved_while_down)
    {
        if (press == PRESS) return FOOT_DIP;
        return moved_while_down >= 0.02f ? FOOT_DRAG : FOOT_NONE;
    }

    bool keepMaps(bool feature_on, F32 now, F32 last_source)
    {
        return feature_on && now - last_source <= 6.f;
    }
    // <FS:Trish> Weather: script control rules
    namespace
    {
        bool parseNumber(const std::string& tok, F64& v)
        {
            char* end = nullptr;
            v = std::strtod(tok.c_str(), &end);
            return !tok.empty() && end == tok.c_str() + tok.size() && std::isfinite(v);
        }

        // "#rrggbb" (lower case already): 0xRRGGBB, or -1
        S32 parseHexColour(const std::string& tok)
        {
            if (tok.size() != 7 || tok[0] != '#')
            {
                return -1;
            }
            S32 v = 0;
            for (size_t k = 1; k < 7; ++k)
            {
                const char c = tok[k];
                const S32 d = (c >= '0' && c <= '9') ? c - '0' : (c >= 'a' && c <= 'f') ? c - 'a' + 10 : -1;
                if (d < 0)
                {
                    return -1;
                }
                v = v * 16 + d;
            }
            return v;
        }

        S32 clampRound(F64 v, F64 lo, F64 hi)
        {
            return (S32)std::lround(std::min(std::max(v, lo), hi));
        }
    }

    WeatherAction parseWeatherAction(const std::string& words)
    {
        if (words == "clearsnow") return WeatherAction::ClearSnow;
        if (words == "fillsnow") return WeatherAction::FillSnow;
        if (words == "fillpuddles") return WeatherAction::FillPuddles;
        if (words == "clearpuddles") return WeatherAction::ClearPuddles;
        return WeatherAction::NoAction;
    }

    CommandParse parseWeatherCommand(const std::string& text, ScriptWeather& out)
    {
        static const std::string prefix = "weather:";
        // check the prefix before allocating anything
        size_t p = 0;
        while (p < text.size() && text[p] != '\r' && text[p] != '\n' && std::isspace((unsigned char)text[p])) ++p;
        if (text.size() - p < prefix.size()) return CommandParse::NotController;
        for (size_t k = 0; k < prefix.size(); ++k)
        {
            if (std::tolower((unsigned char)text[p + k]) != prefix[k]) return CommandParse::NotController;
        }

        const std::string line = text.substr(0, text.find_first_of("\r\n"));
        std::vector<std::string> tok;
        std::string cur;
        for (char ch : line)
        {
            if (std::isspace((unsigned char)ch)) { if (!cur.empty()) { tok.push_back(cur); cur.clear(); } }
            else cur += (char)std::tolower((unsigned char)ch);
        }
        if (!cur.empty()) tok.push_back(cur);

        if (tok.empty() || tok[0].compare(0, prefix.size(), prefix) != 0) return CommandParse::NotController;
        if (tok[0].size() > prefix.size()) tok[0] = tok[0].substr(prefix.size());
        else tok.erase(tok.begin());
        if (tok.empty()) return CommandParse::Invalid;

        ScriptWeather r;
        if (tok[0] == "rain") r.kind = ScriptWeather::RAIN;
        else if (tok[0] == "snow") r.kind = ScriptWeather::SNOW;
        else if (tok[0] == "dust") r.kind = ScriptWeather::DUST;
        else if (tok[0] == "sleet") r.kind = ScriptWeather::SLEET;
        else if (tok[0] == "hail") r.kind = ScriptWeather::HAIL;
        else if (tok[0] == "drizzle") r.kind = ScriptWeather::DRIZZLE;
        else if (tok[0] == "off") r.kind = ScriptWeather::OFF;
        else return CommandParse::Invalid;

        size_t i = 1;
        F64 v;
        if (i < tok.size() && parseNumber(tok[i], v))
        {
            r.amount = (F32)std::min(std::max(v, 0.0), 100.0) / 100.f;
            ++i;
        }
        while (i < tok.size())
        {
            const std::string& w = tok[i++];
            F64 a, b;
            if (w == "wind")
            {
                if (i + 1 >= tok.size() || !parseNumber(tok[i], a) || !parseNumber(tok[i + 1], b)) return CommandParse::Invalid;
                i += 2;
                a = std::min(std::max(a, 0.0), 100.0) / 100.0;
                b = std::min(std::max(b, 0.0), 100.0) / 100.0;
                r.has_wind = true;
                r.wind_min = (F32)a;
                r.wind_max = (F32)std::max(a, b);
            }
            else if (w == "from")
            {
                if (i >= tok.size() || !parseNumber(tok[i], a)) return CommandParse::Invalid;
                ++i;
                a = std::fmod(a, 360.0);
                if (a < 0) a += 360.0;
                r.has_from = true;
                r.from = (F32)a;
            }
            else if (w == "thunder")
            {
                if (i >= tok.size() || !parseNumber(tok[i], a)) return CommandParse::Invalid;
                ++i;
                r.thunder = (U32)std::min(std::max(a, 0.0), 3.0);
            }
            else if (w == "fog")
            {
                if (i >= tok.size() || !parseNumber(tok[i], a)) return CommandParse::Invalid;
                ++i;
                r.fog = (F32)(std::min(std::max(a, 0.0), 100.0) / 100.0);
            }
            else if (w == "tint" || w == "fogtint")
            {
                // "#rrggbb", or three numbers 0-255
                if (i >= tok.size()) return CommandParse::Invalid;
                S32& colour = w == "tint" ? r.tint : r.fog_tint;
                const S32 hex = parseHexColour(tok[i]);
                if (hex >= 0)
                {
                    colour = hex;
                    ++i;
                }
                else
                {
                    F64 c;
                    if (i + 2 >= tok.size() || !parseNumber(tok[i], a) || !parseNumber(tok[i + 1], b) || !parseNumber(tok[i + 2], c))
                    {
                        return CommandParse::Invalid;
                    }
                    i += 3;
                    colour = (clampRound(a, 0.0, 255.0) << 16) | (clampRound(b, 0.0, 255.0) << 8) | clampRound(c, 0.0, 255.0);
                }
            }
            else if (w == "tintstrength" || w == "fogtintstrength")
            {
                if (i >= tok.size() || !parseNumber(tok[i], a)) return CommandParse::Invalid;
                ++i;
                (w == "tintstrength" ? r.tint_strength : r.fog_tint_strength) = clampRound(a, 0.0, 100.0);
            }
            else if (w == "fallspeed")
            {
                if (i >= tok.size() || !parseNumber(tok[i], a)) return CommandParse::Invalid;
                ++i;
                r.fall_speed = clampRound(a, 100.0 * FALL_SPEED_MIN, 100.0 * FALL_SPEED_MAX);
            }
            else if (w == "flutter")
            {
                if (i >= tok.size() || !parseNumber(tok[i], a)) return CommandParse::Invalid;
                ++i;
                r.flutter = clampRound(a, 0.0, 100.0);
            }
            else if (w == "look")
            {
                // shorthand for a tint, its strength, the fall speed and flutter; a word, not a number: an unknown
                // look is a typo
                if (i >= tok.size()) return CommandParse::Invalid;
                const TintPreset* preset = tintPreset(tok[i]);
                if (!preset) return CommandParse::Invalid;
                ++i;
                r.tint = (preset->r << 16) | (preset->g << 8) | preset->b;
                r.tint_strength = preset->strength;
                r.fall_speed = preset->fall_percent;
                r.flutter = preset->flutter;
            }
            else if (w == "northernlights")
            {
                if (i >= tok.size() || !parseNumber(tok[i], a)) return CommandParse::Invalid;
                ++i;
                r.northern_lights = clampRound(a, 0.0, 100.0);
            }
            else if (w == "snowdepth" || w == "puddles")
            {
                if (i >= tok.size() || !parseNumber(tok[i], a)) return CommandParse::Invalid;
                ++i;
                (w == "snowdepth" ? r.snow_depth : r.puddles) = clampRound(a, 0.0, 100.0);
            }
            else
            {
                // unknown word: skip its numbers, but a word with none is a typo
                if (i >= tok.size() || !parseNumber(tok[i], a)) return CommandParse::Invalid;
                while (i < tok.size() && parseNumber(tok[i], a)) ++i;
            }
        }
        if (r.kind != ScriptWeather::RAIN && r.kind != ScriptWeather::DUST && r.kind != ScriptWeather::HAIL) r.thunder = 0;
        if (r.tint >= 0 && r.tint_strength < 0) r.tint_strength = 100; // a colour named means it: full strength
        if (r.fog_tint >= 0 && r.fog_tint_strength < 0) r.fog_tint_strength = 100;
        out = r;
        return CommandParse::Valid;
    }

    F32 thunderStrikes(U32 thunder)
    {
        return thunder >= 3 ? 1.f : thunder == 2 ? 0.5f : 0.f;
    }

    namespace
    {
        // the tint, the fall's motion, "northernlights", "snowdepth", "puddles" and the fog tint, after the rest, only
        // when the script set them ("look" is read back as what it set)
        std::string extraWords(const ScriptWeather& w)
        {
            std::string out;
            if (w.tint >= 0)
            {
                char hex[8];
                std::snprintf(hex, sizeof(hex), "#%06x", (unsigned)(w.tint & 0xffffff));
                out += std::string(" tint ") + hex;
            }
            if (w.tint_strength >= 0)
            {
                out += " tintstrength " + std::to_string(std::min(w.tint_strength, 100));
            }
            if (w.fall_speed >= 0)
            {
                out += " fallspeed " + std::to_string(w.fall_speed);
            }
            if (w.flutter >= 0)
            {
                out += " flutter " + std::to_string(std::min(w.flutter, 100));
            }
            if (w.northern_lights >= 0)
            {
                out += " northernlights " + std::to_string(std::min(w.northern_lights, 100));
            }
            if (w.snow_depth >= 0)
            {
                out += " snowdepth " + std::to_string(std::min(w.snow_depth, 100));
            }
            if (w.puddles >= 0)
            {
                out += " puddles " + std::to_string(std::min(w.puddles, 100));
            }
            if (w.fog_tint >= 0)
            {
                char hex[8];
                std::snprintf(hex, sizeof(hex), "#%06x", (unsigned)(w.fog_tint & 0xffffff));
                out += std::string(" fogtint ") + hex;
            }
            if (w.fog_tint_strength >= 0)
            {
                out += " fogtintstrength " + std::to_string(std::min(w.fog_tint_strength, 100));
            }
            return out;
        }
    }

    std::string formatWeatherCommand(const ScriptWeather& w)
    {
        const long fog = std::lround(w.fog * 100.f);
        if (w.kind == ScriptWeather::OFF)
        {
            return (fog > 0 ? "off fog " + std::to_string(fog) : std::string("off")) + extraWords(w);
        }
        const char* kind = w.kind == ScriptWeather::SNOW      ? "snow "
                           : w.kind == ScriptWeather::DUST    ? "dust "
                           : w.kind == ScriptWeather::SLEET   ? "sleet "
                           : w.kind == ScriptWeather::HAIL    ? "hail "
                           : w.kind == ScriptWeather::DRIZZLE ? "drizzle "
                                                              : "rain ";
        std::string out = std::string(kind) + std::to_string(std::lround(w.amount * 100.f));
        if (w.has_wind)
        {
            out += " wind " + std::to_string(std::lround(w.wind_min * 100.f)) + " " + std::to_string(std::lround(w.wind_max * 100.f));
        }
        if (w.has_from)
        {
            out += " from " + std::to_string(std::lround(w.from) % 360);
        }
        if (w.thunder > 0)
        {
            out += " thunder " + std::to_string(w.thunder);
        }
        if (fog > 0)
        {
            out += " fog " + std::to_string(fog);
        }
        return out + extraWords(w);
    }
    // </FS:Trish>
    // <FS:Trish> Weather: gates
    WeatherGates weatherGates(bool user_on, bool keep_ready, bool script_hold, bool script_off)
    {
        return { user_on || keep_ready || script_hold, script_hold ? !script_off : user_on };
    }
    // </FS:Trish>
    // <FS:Trish> Weather: fog and dust
    namespace
    {
        constexpr F32 NO_HAZE_M = 1.0e9f; // a visibility so long nothing shows
    }

    F32 fogVisibility(F32 fog)
    {
        if (!(fog > 0.f)) return NO_HAZE_M; // NaN too
        return 1200.f * std::pow(0.02f, std::min(fog, 1.f));
    }

    F32 dustVisibility(F32 amount, F32 wind_speed)
    {
        if (!(amount > 0.f)) return NO_HAZE_M;
        const F32 wind = wind_speed > 0.f ? wind_speed : 0.f;
        return 2000.f * std::pow(0.03f, std::min(amount, 1.f)) / (1.f + wind / 9.f);
    }

    F32 combineVisibility(F32 a, F32 b)
    {
        const F32 ea = a > 0.f ? 1.f / a : 0.f;
        const F32 eb = b > 0.f ? 1.f / b : 0.f;
        const F32 e = ea + eb;
        return e > 1.f / NO_HAZE_M ? 1.f / e : NO_HAZE_M;
    }

    F32 combineFog(F32 a, F32 b)
    {
        a = std::min(std::max(a, 0.f), 1.f);
        b = std::min(std::max(b, 0.f), 1.f);
        return 1.f - (1.f - a) * (1.f - b);
    }

    F32 mistStep(F32 mist, F32 dt, bool raining, F32 wet)
    {
        if (!(dt > 0.f)) return mist;
        dt = std::min(dt, 1.f);
        const F32 target = raining ? 0.f : MIST_AFTER_RAIN_SHARE * std::min(std::max(wet, 0.f), 1.f);
        return mist + (target - mist) * (1.f - std::exp(-dt / 20.f));
    }

    F32 lyingMaterial(F32 material, F32 level_before, F32 level_after, F32 falling, F32 dt, F32 amount)
    {
        falling = std::min(std::max(falling, 0.f), 1.f);
        if (!(level_before > 0.001f))
        {
            return falling; // nothing lies yet: it is what falls
        }
        const F32 added = level_after - level_before;
        F32 share = added > 0.f ? added / level_after : 0.f;
        // the top renewed at the rate an empty cover fills, so a full cover still turns over
        if (dt > 0.f)
        {
            share = std::max(share, snowRate(std::min(dt, 1.f), amount));
        }
        return material + (falling - material) * std::min(share, 1.f);
    }
    // </FS:Trish>

    // Weather: rainbow
    F32 rainbowStrength(F32 sun_elevation_deg, F32 rain, F32 since_rain, F32 cloud)
    {
        if (!(sun_elevation_deg > -1.f) || !(sun_elevation_deg < 42.f)) return 0.f; // NaN too
        const F32 sun = smoothstepf(-1.f, 3.f, sun_elevation_deg) * (1.f - smoothstepf(32.f, 42.f, sun_elevation_deg));
        F32 wet;
        if (rain > 0.f)
        {
            wet = smoothstepf(0.f, 0.05f, rain) * (1.f - smoothstepf(0.35f, 0.7f, rain));
        }
        else
        {
            wet = since_rain >= 0.f ? 1.f - smoothstepf(10.f, 75.f, since_rain) : 0.f;
        }
        const F32 clear = 1.f - 0.85f * std::min(std::max(cloud, 0.f), 1.f);
        return std::min(std::max(sun * wet * clear, 0.f), 1.f);
    }

    // Weather: the tint and the fall's motion. Ideas from i-doll's weather work
    // (https://github.com/i-doll/phoenix-firestorm, feat/weather), done our own way.
    namespace
    {
        F32 srgbToLinear(F32 c)
        {
            return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
        }
        F32 clampUnit(F32 v, F32 neutral)
        {
            return v == v ? std::min(std::max(v, 0.f), 1.f) : neutral; // NaN takes the neutral value
        }
    }

    WeatherTint weatherTint(const LLVector3& colour, F32 strength, F32 fall_speed, F32 flutter)
    {
        WeatherTint t;
        t.fall = fall_speed == fall_speed ? std::min(std::max(fall_speed, FALL_SPEED_MIN), FALL_SPEED_MAX) : 1.f;
        t.flutter = FLUTTER_MAX_M * clampUnit(flutter, 0.f);
        const F32 s = clampUnit(strength, 0.f);
        const LLVector3 srgb(clampUnit(colour.mV[VX], 1.f), clampUnit(colour.mV[VY], 1.f), clampUnit(colour.mV[VZ], 1.f));
        const LLVector3 lin(srgbToLinear(srgb.mV[VX]), srgbToLinear(srgb.mV[VY]), srgbToLinear(srgb.mV[VZ]));
        // how far the colour is from white: 0 white (nothing changes), 1 black
        const F32 lum = 0.2126f * lin.mV[VX] + 0.7152f * lin.mV[VY] + 0.0722f * lin.mV[VZ];
        const F32 away = s * std::min(std::max(1.f - lum, 0.f), 1.f);
        if (s <= 0.f || away <= 0.f)
        {
            return t; // white or no strength: the colours exactly as they are
        }
        t.tint = lin;
        t.tint_amount = s;
        t.opacity = 1.f + 0.6f * away; // a coloured fall shows a little more, as the old looks did
        // the lying cover in the tint's colour, gentled (the sRGB value used as a linear multiplier): blood pinks the
        // snow, ash greys it
        t.cover = srgb;
        t.cover_amount = 0.7f * s;
        // a faint film of the colour on the open water, darker than the colour, more for a deeper colour
        t.puddle = lin * 0.25f;
        t.puddle_amount = 0.25f * away;
        return t;
    }

    const TintPreset* tintPreset(const std::string& word)
    {
        // the old looks' colours, now sRGB tints
        static const TintPreset presets[] = {
            { "normal", 255, 255, 255, 0, 100, 0 },
            { "blood", 179, 40, 40, 90, 100, 0 },   // dark red drops, a red film on puddles, pink snow
            { "ash", 153, 151, 149, 85, 45, 50 },   // grey flakes falling slowly with a flutter, a grey cover
            { "acid", 225, 250, 108, 70, 100, 0 },  // a sickly yellow-green
            { "autumn", 237, 179, 97, 80, 70, 70 }, // orange-brown, falling slower with a leaf's flutter
        };
        const std::string w = word == "bloodrain" ? "blood" : word == "acidrain" ? "acid" : word;
        for (const TintPreset& p : presets)
        {
            if (w == p.name)
            {
                return &p;
            }
        }
        return nullptr;
    }

    // Weather: northern lights. Ideas from i-doll's weather work (https://github.com/i-doll/phoenix-firestorm,
    // feat/weather), done our own way.
    F32 northernLightsStrength(U32 mode, F32 strength, F32 sun_elevation_deg, F32 cloud, F32 amount, F32 fog)
    {
        if (mode == 0 || mode > 2 || !(strength > 0.f) || !(sun_elevation_deg < -6.f)) return 0.f; // NaN too
        F32 s = std::min(strength, 2.f) * smoothstepf(-6.f, -15.f, sun_elevation_deg);
        if (mode == 1)
        {
            const F32 c = cloud > 0.f ? std::min(cloud, 1.f) : 0.f; // NaN takes 0
            const F32 a = amount > 0.f ? std::min(amount, 1.f) : 0.f;
            const F32 f = fog > 0.f ? std::min(fog, 1.f) : 0.f;
            s *= (1.f - smoothstepf(0.3f, 0.7f, c)) * (1.f - smoothstepf(0.05f, 0.3f, a)) * (1.f - smoothstepf(0.2f, 0.6f, f));
        }
        return s > 1.0e-4f ? s : 0.f;
    }

    // Weather: debris. Ideas from i-doll's weather work (https://github.com/i-doll/phoenix-firestorm, feat/weather),
    // done our own way.
    U32 debrisLeafCount(F32 amount, F32 wind_speed, F32 quality_share)
    {
        if (!(amount > 0.f) || !(quality_share > 0.f)) return 0; // NaN too
        const F32 wind = wind_speed > 0.f ? wind_speed : 0.f;
        const F32 share = (1.f / 3.f) + (2.f / 3.f) * smoothstepf(0.f, 8.f, std::min(wind, 100.f));
        const F32 n = std::min(amount, 1.f) * std::min(quality_share, 1.f) * share * (F32)DEBRIS_MAX_LEAVES;
        return std::min((U32)(n + 0.5f), DEBRIS_MAX_LEAVES);
    }

    F32 leafLieFade(F32 lie_s)
    {
        if (!(lie_s > LEAF_LIE_S)) return lie_s == lie_s ? 1.f : 0.f; // falling or lying; NaN takes 0
        const F32 t = std::min((lie_s - LEAF_LIE_S) / LEAF_FADE_S, 1.f);
        return 1.f - t * t * (3.f - 2.f * t);
    }

    F32 tumbleweedTarget(F32 wind_speed, bool dust, F32 cover)
    {
        if (!(wind_speed > 6.f) || cover > 0.2f) return 0.f; // NaN too
        return smoothstepf(6.f, 11.f, std::min(wind_speed, 100.f)) * (dust ? 1.f : 0.5f);
    }

    F32 easeToward(F32 value, F32 target, F32 dt, F32 tau)
    {
        if (!(dt > 0.f)) return value; // NaN too
        if (!(tau > 0.f)) return target;
        const F32 step = std::min(dt, 1.f) / tau;
        return target > value ? std::min(value + step, target) : std::max(value - step, target);
    }

    // Weather: storms push flexible prims harder
    LLVector3 stormFlexiWind(const LLVector3& region, const LLVector3& add, F32 cap)
    {
        if (add.isExactlyZero())
        {
            return region; // off: the region's wind, untouched
        }
        LLVector3 v = region + add;
        const F32 speed = v.length();
        if (speed > cap && speed > 0.f)
        {
            v *= cap / speed;
        }
        return v;
    }

    // Weather: drops on the camera lens
    F32 LensDrop::stretch() const
    {
        return std::min(std::max(vy / 0.12f, 0.f), 1.f);
    }

    void LensDrops::step(F32 dt, F32 rain, F32 aspect, ThunderRng& rng)
    {
        if (!(dt > 0.f)) return;
        dt = std::min(dt, 0.25f);
        rain = rain > 0.f ? std::min(rain, 1.f) : 0.f;
        aspect = aspect > 0.1f ? aspect : 1.f;

        // new drops land at random: mostly small, some middling, now and then a large one that slides at once
        mSpawn += rain * 6.f * dt;
        while (mSpawn >= 1.f)
        {
            mSpawn -= 1.f;
            if (mDrops.size() >= MAX)
            {
                continue;
            }
            const F32 s = rng.next();
            LensDrop d;
            d.x = rng.next();
            d.y = 0.1f + 0.9f * rng.next();
            d.r = rng.next() < 0.06f ? 0.02f + 0.014f * rng.next() : 0.004f + 0.02f * s * s * std::sqrt(s);
            d.wet = 1.f;
            d.vy = 0.f;
            d.seed = rng.next();
            d.lump = 0.45f + 0.45f * rng.next();
            d.trail = 0.f;
            mDrops.push_back(d);
        }
        if (rain <= 0.f)
        {
            mSpawn = 0.f;
        }

        // slide, leave a trail, dry
        for (LensDrop& d : mDrops)
        {
            if (d.r >= SLIDE_R)
            {
                const F32 target = 0.04f + 3.f * (d.r - SLIDE_R);
                d.vy += (target - d.vy) * std::min(dt * 4.f, 1.f);
                d.y -= d.vy * dt;
                d.trail = std::min(d.trail + d.vy * dt, TRAIL_MAX);
            }
            else
            {
                d.trail = std::max(d.trail - 0.05f * dt, 0.f); // the trail dries from its far end
            }
            // in rain a drop lasts about 25 s, out of it about 3 s
            d.wet -= dt / (rain > 0.f ? 25.f : 3.f);
        }

        // merge: two that touch become one of their joint area, where the larger was, wetter of the two; the
        // larger one's outline, lumpier for the merge
        for (size_t i = 0; i < mDrops.size(); ++i)
        {
            for (size_t j = i + 1; j < mDrops.size(); ++j)
            {
                LensDrop& a = mDrops[i];
                LensDrop& b = mDrops[j];
                const F32 dx = (a.x - b.x) * aspect;
                const F32 dy = a.y - b.y;
                const F32 reach = (a.r + b.r) * 0.8f;
                if (dx * dx + dy * dy < reach * reach)
                {
                    const F32 wa = a.r * a.r, wb = b.r * b.r;
                    const F32 w = wa + wb;
                    a.x = (a.x * wa + b.x * wb) / w;
                    a.y = (a.y * wa + b.y * wb) / w;
                    a.r = std::sqrt(w);
                    a.wet = std::max(a.wet, b.wet);
                    a.vy = std::max(a.vy, b.vy);
                    if (wb > wa)
                    {
                        a.seed = b.seed;
                    }
                    a.lump = std::min(std::max(a.lump, b.lump) + 0.3f, 1.5f);
                    a.trail = std::max(a.trail, b.trail);
                    mDrops.erase(mDrops.begin() + j);
                    --j;
                }
            }
        }

        // gone when dry or off the bottom
        mDrops.erase(std::remove_if(mDrops.begin(), mDrops.end(),
                                    [](const LensDrop& d) { return d.wet <= 0.f || d.y + d.r < 0.f; }),
                     mDrops.end());
    }

    // Weather: what the weather leaves on the whole lens. Builds toward the target with a time constant, goes
    // linearly once the target is below it, so it is gone in a known time.
    void LensFilm::step(F32 dt, F32 rain, F32 snow, F32 dust_hit)
    {
        if (!(dt > 0.f)) return;
        dt = std::min(dt, 0.25f);
        auto level = [dt](F32& v, F32 target, F32 build_s, F32 gone_s)
        {
            target = target > 0.f ? std::min(target, 1.f) : 0.f; // NaN too
            if (target > v)
            {
                v += (target - v) * (1.f - std::exp(-dt / build_s));
            }
            else
            {
                v = std::max(target, v - dt / gone_s);
            }
            if (v < 0.001f)
            {
                v = 0.f;
            }
        };
        level(wet, rain, 6.f, 10.f);
        level(frost, snow, 20.f, 15.f);
        level(dust, dust_hit, 25.f, 45.f);
    }
}

