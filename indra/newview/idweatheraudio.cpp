/**
 * @file idweatheraudio.cpp
 * @brief <ID> Weather sound: how open the sky is around the listener.
 *
 * Part of Five's custom Firestorm fork.
 */

#include "llviewerprecompiledheaders.h"

#include "idweatheraudio.h"

#include "idweather.h"
#include "llagent.h"
#include "llagentcamera.h"
#include "lldrawable.h"
#include "llframetimer.h"
#include "llspatialpartition.h"
#include "llsurface.h"
#include "lltimer.h"
#include "llviewercontrol.h"
#include "llviewerobject.h"
#include "llviewerregion.h"
#include "llvolume.h"
#include "llworld.h"
#include "pipeline.h"

#include <algorithm>
#include <cmath>
#include <optional>

namespace
{
    // Aurora sound_reverb.rs
    constexpr F64 PERIOD_S = 0.3;
    constexpr F32 RANGE = 40.f;
    constexpr F32 MIN_RADIUS = 0.5f;
    constexpr F32 HORIZON = -0.1f;
    constexpr F32 GOLDEN = 2.399963f;
    constexpr F32 ROOF_RANGE = 15.f;
    constexpr S32 MARCH_STEPS = 10;
    constexpr S32 BISECTIONS = 4;
    constexpr S32 DOWN_STEPS = 3;
    constexpr F32 STEEP = -0.25f;
    constexpr F32 MARCH_TOP = 0.3f;
    constexpr F32 RAIN_HEIGHTS[IDWeatherAudio::RAIN_LEVELS] = { -0.15f, 0.1f, 0.4f };
    constexpr F32 RAIN_SAMPLES[] = { 1.5f, 4.f, 8.f, 15.f, 25.f };

    constexpr F32 BUDGET_S = 0.0015f;

    const LLVector3 SIDES[4] = { LLVector3(1.f, 0.f, 0.f), LLVector3(0.f, 1.f, 0.f), LLVector3(-1.f, 0.f, 0.f), LLVector3(0.f, -1.f, 0.f) };

    const std::array<LLVector3, IDWeatherAudio::RAYS>& latticeDirections()
    {
        static const std::array<LLVector3, IDWeatherAudio::RAYS> dirs = []
        {
            std::array<LLVector3, IDWeatherAudio::RAYS> d;
            const F32 golden = F_PI * (3.f - std::sqrt(5.f));
            for (S32 i = 0; i < IDWeatherAudio::RAYS; ++i)
            {
                const F32 z = 1.f - (F32)(2 * i + 1) / (F32)IDWeatherAudio::RAYS;
                const F32 r = std::sqrt(std::max(1.f - z * z, 0.f));
                const F32 a = golden * (F32)i;
                d[i].set(r * std::cos(a), r * std::sin(a), z);
            }
            return d;
        }();
        return dirs;
    }

    LLVector3d listenerGlobal()
    {
        static LLCachedControl<S32> ear_location(gSavedSettings, "MediaSoundsEarLocation", 0);
        return ear_location() == 1 ? gAgent.getPositionGlobal() : gAgentCamera.getCameraPositionGlobal();
    }

    std::optional<F32> groundHeight(const LLVector3& p)
    {
        LLViewerRegion* region = LLWorld::getInstance()->getRegionFromPosAgent(p);
        if (!region)
        {
            return std::nullopt;
        }
        return region->getLand().resolveHeightRegion(p - region->getOriginAgent());
    }

    // Aurora ground_hit: the distance along dir from `from` to the terrain or the water, if within RANGE.
    std::optional<F32> groundHit(const LLVector3& from, std::optional<F32> under_from, bool far, std::optional<F32> water, const LLVector3& dir)
    {
        const F32 dz = dir.mV[VZ];
        const F32 fz = from.mV[VZ];

        std::optional<F32> water_hit;
        if (water && std::abs(dz) > 1e-3f)
        {
            const F32 t = (*water - fz) / dz;
            if (t > 0.f && t < RANGE)
            {
                water_hit = t;
            }
        }

        std::optional<F32> terrain_hit;
        if (far || dz > MARCH_TOP)
        {
        }
        else if (dz < STEEP)
        {
            F32 t = (fz - under_from.value_or(fz)) / -dz;
            for (S32 k = 0; k < DOWN_STEPS; ++k)
            {
                const std::optional<F32> g = groundHeight(from + dir * std::min(t, RANGE));
                if (!g)
                {
                    break;
                }
                t = std::max((fz - *g) / -dz, 0.f);
            }
            if (t < RANGE)
            {
                terrain_hit = t;
            }
        }
        else
        {
            const F32 step = RANGE / (F32)MARCH_STEPS;
            auto under = [&](F32 t)
            {
                const LLVector3 p = from + dir * t;
                const std::optional<F32> g = groundHeight(p);
                return g && *g > p.mV[VZ];
            };
            for (S32 k = 1; k <= MARCH_STEPS; ++k)
            {
                const F32 t = (F32)k * step;
                if (under(t))
                {
                    F32 above = t - step;
                    F32 below = t;
                    for (S32 b = 0; b < BISECTIONS; ++b)
                    {
                        const F32 mid = (above + below) * 0.5f;
                        if (under(mid))
                        {
                            below = mid;
                        }
                        else
                        {
                            above = mid;
                        }
                    }
                    terrain_hit = below;
                    break;
                }
            }
        }

        if (water_hit && terrain_hit)
        {
            return std::min(*water_hit, *terrain_hit);
        }
        return water_hit ? water_hit : terrain_hit;
    }

    // Static objects that stop sound (Aurora Scene::sound_surface): no avatars, nothing worn, no rigged
    // meshes (pick_rigged off), no HUDs, no Linden trees or grass (their own partitions), nothing moving
    // (bridges), nothing under MIN_RADIUS, and no transparent texels (pick_transparent off).
    bool castNode(const OctreeNode* node, const LLVector4a& start, LLVector4a& end)
    {
        bool hit = false;
        for (OctreeNode::const_element_iter it = node->getDataBegin(); it != node->getDataEnd(); ++it)
        {
            LLViewerOctreeEntry* entry = it->get();
            LLDrawable* drawable = entry ? static_cast<LLDrawable*>(entry->getDrawable()) : nullptr;
            if (!drawable || drawable->isDead() || drawable->isSpatialBridge() || drawable->getRadius() < MIN_RADIUS ||
                !gPipeline.hasRenderType(drawable->getRenderType()))
            {
                continue;
            }
            LLViewerObject* vobj = drawable->getVObj().get();
            if (!vobj || vobj->isAvatar() || vobj->isAttachment() || vobj->isHUDAttachment() || vobj->isReflectionProbe())
            {
                continue;
            }
            LLVector4a at;
            if (vobj->lineSegmentIntersect(start, end, -1, false, false, true, nullptr, &at))
            {
                end = at;
                hit = true;
            }
        }

        for (U32 i = 0; i < node->getChildCount(); ++i)
        {
            const OctreeNode* child = node->getChild(i);
            const LLViewerOctreeGroup* group = static_cast<const LLViewerOctreeGroup*>(child->getListener(0));
            const LLVector4a* bounds = group ? group->getBounds() : nullptr;
            if (bounds && LLLineSegmentBoxIntersect(start, end, bounds[0], bounds[1]) && castNode(child, start, end))
            {
                hit = true;
            }
        }
        return hit;
    }

    // Unlike LLSpatialPartition::lineSegmentIntersect this also meets objects outside the view.
    // The distance from `from` along `dir` to the nearest object within `best`, else `best`.
    F32 castObjects(const LLVector3& from, const LLVector3& dir, F32 best)
    {
        LLVector4a start;
        start.load3(from.mV);
        LLVector4a end;
        end.load3((from + dir * best).mV);

        bool hit = false;
        for (LLViewerRegion* region : LLWorld::getInstance()->getRegionList())
        {
            LLSpatialPartition* part = region ? region->getSpatialPartition(LLViewerRegion::PARTITION_VOLUME) : nullptr;
            if (!part || !part->mOctree || !gPipeline.hasRenderType(part->mDrawableType))
            {
                continue;
            }
            LLViewerOctreeGroup* root = static_cast<LLViewerOctreeGroup*>(part->mOctree->getListener(0));
            if (!root)
            {
                continue;
            }
            root->rebound();
            const LLVector4a* bounds = root->getBounds();
            if (LLLineSegmentBoxIntersect(start, end, bounds[0], bounds[1]) && castNode(part->mOctree, start, end))
            {
                hit = true;
            }
        }
        if (!hit)
        {
            return best;
        }
        LLVector4a d;
        d.setSub(end, start);
        return std::min(d.getLength3().getF32(), best);
    }

    // Aurora open_above: nothing above p within RANGE, so rain falls there.
    bool openAbove(const LLVector3& p)
    {
        const LLVector3 top = p + LLVector3(0.f, 0.f, RANGE);
        return castObjects(top, LLVector3(0.f, 0.f, -1.f), RANGE) >= RANGE;
    }
}

F32 IDWeatherAudio::windOpenness() const
{
    return mHasSky ? llclamp(mSky.mExposure, 0.f, 1.f) : 1.f;
}

void IDWeatherAudio::update()
{
    updateSky();
}

void IDWeatherAudio::updateSky()
{
    IDWeather& weather = IDWeather::instance();
    const bool raining = weather.rainLook().mRain > 0.f;
    if (!weather.inEffect().mEnabled || !(weather.windInEffect() || raining))
    {
        mHasSky = false;
        mMeasuring = false;
        return;
    }
    if (!gAgent.getRegion())
    {
        mMeasuring = false;
        return;
    }

    const F64 now = LLFrameTimer::getElapsedSeconds();
    if (!mMeasuring)
    {
        if (now < mNextStart)
        {
            return;
        }
        mNextStart = now + PERIOD_S;
        startMeasure(listenerGlobal(), raining);
    }

    const LLVector3 from = gAgent.getPosAgentFromGlobal(mFrom);
    const S32 steps = RAYS + (mRaining ? RAIN_RAYS : 0);
    LLTimer clock;
    do
    {
        stepMeasure(from);
    } while (mStep < steps && clock.getElapsedTimeF32() < BUDGET_S);
    mSpent += clock.getElapsedTimeF32().value();
    ++mFrames;

    if (mStep >= steps)
    {
        finishMeasure();
    }
}

void IDWeatherAudio::startMeasure(const LLVector3d& from_global, bool raining)
{
    mMeasuring = true;
    mRaining = raining;
    mFrom = from_global;
    mStep = 0;
    mSpent = 0.f;
    mFrames = 0;

    const LLVector3 from = gAgent.getPosAgentFromGlobal(mFrom);
    const std::optional<F32> below = groundHeight(from);
    mHasBelow = below.has_value();
    mBelow = below.value_or(0.f);
    mFar = !below || from.mV[VZ] - *below > RANGE;
    mWater = gAgent.getRegion()->getWaterHeight();

    mTurn = std::fmod(mTurn + GOLDEN, F_TWO_PI);
    const F32 c = std::cos(mTurn);
    const F32 s = std::sin(mTurn);
    const std::array<LLVector3, RAYS>& base = latticeDirections();
    for (S32 i = 0; i < RAYS; ++i)
    {
        const LLVector3& d = base[i];
        mDirs[i].set(c * d.mV[VX] - s * d.mV[VY], s * d.mV[VX] + c * d.mV[VY], d.mV[VZ]);
    }

    if (mRaining)
    {
        mRainTurn = std::fmod(mRainTurn + GOLDEN, F_TWO_PI);
        S32 k = 0;
        for (F32 z : RAIN_HEIGHTS)
        {
            const F32 flat = std::sqrt(1.f - z * z);
            for (S32 i = 0; i < RAIN_AZIMUTHS; ++i)
            {
                const F32 a = mRainTurn + (F32)i * F_TWO_PI / (F32)RAIN_AZIMUTHS;
                mRainDirs[k++].set(std::cos(a) * flat, std::sin(a) * flat, z);
            }
        }
        mRainDirs[k].set(0.f, 0.f, -1.f);
        for (S32 i = 0; i < 4; ++i)
        {
            mHeard[i] = 0.f;
            mWeight[i] = 0.f;
        }
        mAllHeard = 0.f;
        mAllWeight = 0.f;
        mRainSurface = RANGE;
    }
}

void IDWeatherAudio::stepMeasure(const LLVector3& from)
{
    const std::optional<F32> below = mHasBelow ? std::optional<F32>(mBelow) : std::nullopt;
    const std::optional<F32> water = mWater;

    if (mStep < RAYS)
    {
        // Aurora measure(): the nearest thing the ray meets, terrain and water included
        const LLVector3& dir = mDirs[mStep];
        const F32 ground = groundHit(from, below, mFar, water, dir).value_or(RANGE);
        mHits[mStep] = castObjects(from, dir, ground);
        ++mStep;
        return;
    }

    const S32 j = mStep - RAYS;
    ++mStep;

    // Aurora rain_exposure, one rain ray
    const LLVector3& dir = mRainDirs[j];
    const F32 reach = castObjects(from, dir, groundHit(from, below, mFar, water, dir).value_or(RANGE));
    mRainSurface = std::min(mRainSurface, reach);
    if (j == RAIN_RAYS - 1)
    {
        return;
    }
    F32 exposed = 0.f;
    F32 total = 0.f;
    for (F32 d : RAIN_SAMPLES)
    {
        const F32 w = 1.f / (1.f + d / 4.f);
        total += w;
        if (d < reach - 0.3f && openAbove(from + dir * d))
        {
            exposed += w;
        }
    }
    const F32 e = exposed / total;
    mAllHeard += e;
    mAllWeight += 1.f;
    for (S32 i = 0; i < 4; ++i)
    {
        const F32 w = std::max(dir.mV[VX] * SIDES[i].mV[VX] + dir.mV[VY] * SIDES[i].mV[VY], 0.f);
        mHeard[i] += e * w;
        mWeight[i] += w;
    }
}

void IDWeatherAudio::finishMeasure()
{
    mMeasuring = false;

    // Aurora Sky::of
    F32 open[4] = {};
    F32 count[4] = {};
    U32 up = 0;
    U32 roofed = 0;
    U32 upper = 0;
    U32 enclosed = 0;
    F32 roof_sum = 0.f;
    for (S32 k = 0; k < RAYS; ++k)
    {
        const LLVector3& dir = mDirs[k];
        const F32 dz = dir.mV[VZ];
        if (dz < HORIZON)
        {
            continue;
        }
        const bool hit = mHits[k] < RANGE;
        ++upper;
        enclosed += hit ? 1 : 0;
        if (dz > 0.3f)
        {
            ++up;
            if (hit && mHits[k] < ROOF_RANGE)
            {
                ++roofed;
                roof_sum += mHits[k];
            }
        }
        for (S32 i = 0; i < 4; ++i)
        {
            const F32 w = std::max(dir.mV[VX] * SIDES[i].mV[VX] + dir.mV[VY] * SIDES[i].mV[VY], 0.f) + 0.25f * std::max(dz, 0.f);
            count[i] += w;
            if (!hit)
            {
                open[i] += w;
            }
        }
    }

    IDWeatherSky sky;
    for (S32 i = 0; i < 4; ++i)
    {
        sky.mOpen[i] = count[i] > 0.f ? open[i] / count[i] : 1.f;
    }
    sky.mRoof = (F32)roofed / (F32)std::max(up, 1u);
    sky.mRoofDistance = roofed > 0 ? roof_sum / (F32)roofed : ROOF_RANGE;
    sky.mExposure = 1.f - (F32)enclosed / (F32)std::max(upper, 1u);
    sky.mSurface = 0.f;

    if (mRaining)
    {
        for (S32 i = 0; i < 4; ++i)
        {
            sky.mOpen[i] = mWeight[i] > 0.f ? mHeard[i] / mWeight[i] : 0.f;
        }
        sky.mExposure = mAllWeight > 0.f ? mAllHeard / mAllWeight : 0.f;
        sky.mSurface = mRainSurface;
    }

    mSky = sky;
    mHasSky = true;
    LL_DEBUGS("IDWeather") << "sky measure: " << mSpent * 1000.f << " ms over " << mFrames << " frames, exposure " << sky.mExposure
                           << ", roof " << sky.mRoof << LL_ENDL;
}
