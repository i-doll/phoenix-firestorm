/**
 * @file idweatheraudio.cpp
 * @brief <ID> Weather sound: how open the sky is around the listener, and the rain and thunder heard there.
 *
 * Part of Five's custom Firestorm fork.
 */

#include "llviewerprecompiledheaders.h"

#include "idweatheraudio.h"

#include "idheadless.h"
#include "idweather.h"
#include "llagent.h"
#include "llagentcamera.h"
#include "llaudioengine.h"
#include "lldir.h"
#include "lldrawable.h"
#include "llfile.h"
#include "llfilesystem.h"
#include "llframetimer.h"
#include "llsmoothstep.h"
#include "llspatialpartition.h"
#include "llstartup.h"
#include "llsurface.h"
#include "lltimer.h"
#include "llviewercamera.h"
#include "llviewercontrol.h"
#include "llviewerobject.h"
#include "llviewerregion.h"
#include "llvoavatarself.h"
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

    // What a ray also passes through: objects under mMinRadius, rigged meshes, physical objects
    struct RaySkip
    {
        F32 mMinRadius = 0.f;
        bool mRigged = false;
        bool mPhysical = false;
    };

    // Static objects that stop sound (Aurora Scene::sound_surface): no avatars, nothing worn, no rigged
    // meshes (pick_rigged off), no HUDs, no Linden trees or grass (their own partitions), nothing moving
    // (bridges), nothing under skip.mMinRadius, and no transparent texels (pick_transparent off).
    bool castNode(const OctreeNode* node, const LLVector4a& start, LLVector4a& end, const RaySkip& skip)
    {
        bool hit = false;
        for (OctreeNode::const_element_iter it = node->getDataBegin(); it != node->getDataEnd(); ++it)
        {
            LLViewerOctreeEntry* entry = it->get();
            LLDrawable* drawable = entry ? static_cast<LLDrawable*>(entry->getDrawable()) : nullptr;
            if (!drawable || drawable->isDead() || drawable->isSpatialBridge() || drawable->getRadius() < skip.mMinRadius ||
                !gPipeline.hasRenderType(drawable->getRenderType()))
            {
                continue;
            }
            LLViewerObject* vobj = drawable->getVObj().get();
            if (!vobj || vobj->isAvatar() || vobj->isAttachment() || vobj->isHUDAttachment() || vobj->isReflectionProbe())
            {
                continue;
            }
            if ((skip.mRigged && vobj->isRiggedMesh()) ||
                (skip.mPhysical && (vobj->flagUsePhysics() || (vobj->getRootEdit() && vobj->getRootEdit()->flagUsePhysics()))))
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
            if (bounds && LLLineSegmentBoxIntersect(start, end, bounds[0], bounds[1]) && castNode(child, start, end, skip))
            {
                hit = true;
            }
        }
        return hit;
    }

    // Unlike LLSpatialPartition::lineSegmentIntersect this also meets objects outside the view.
    // The distance from `from` along `dir` to the nearest object within `best`, else `best`.
    F32 castAll(const LLVector3& from, const LLVector3& dir, F32 best, const RaySkip& skip)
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
            if (LLLineSegmentBoxIntersect(start, end, bounds[0], bounds[1]) && castNode(part->mOctree, start, end, skip))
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

    F32 castObjects(const LLVector3& from, const LLVector3& dir, F32 best)
    {
        RaySkip skip;
        skip.mMinRadius = MIN_RADIUS;
        return castAll(from, dir, best, skip);
    }

    // Aurora open_above: nothing above p within RANGE, so rain falls there.
    bool openAbove(const LLVector3& p)
    {
        const LLVector3 top = p + LLVector3(0.f, 0.f, RANGE);
        return castObjects(top, LLVector3(0.f, 0.f, -1.f), RANGE) >= RANGE;
    }

    // Aurora rain_sound.rs
    constexpr F32 LEVEL = 0.55f;
    constexpr F32 HEAVY_MAKEUP_DB = 6.2f;
    constexpr F32 GLIDE_S = 0.5f;
    constexpr F32 PATTER_GAIN = 1.6f;
    constexpr F32 POUR_GAIN = 0.8f;

    // Inside the engines' 1 m reference distance even after global positions are rounded to floats.
    constexpr F64 SPEAKER_M = 0.8;
    constexpr F32 QUIET_GAIN = 0.002f;
    constexpr F32 QUIET_S = 1.f;
    constexpr S32 MAX_SOUNDING = 10;
    constexpr F32 KEEP_BIAS = 1.25f;

    enum : S32 { V_LIGHT = 0, V_HEAVY = 4, V_ROOF = 8, V_PATTER = 9, V_MUFFLED_LIGHT = 10, V_MUFFLED_HEAVY = 11 };

    struct WeatherSound
    {
        const char* mFile;
        LLUUID mAsset;
    };

    const WeatherSound RAIN_SOUNDS[IDWeatherAudio::RAIN_VOICES] = {
        { "rain-light-0.ogg", LLUUID("3d6da1f5-1d66-4a62-924a-5419b98566d1") },
        { "rain-light-1.ogg", LLUUID("42134b65-95f0-443a-a326-e6e2809cfae9") },
        { "rain-light-2.ogg", LLUUID("4922007a-1b17-47e8-8750-9cb1a320479d") },
        { "rain-light-3.ogg", LLUUID("a7c32d23-9f9f-4da1-b285-aa783c544bca") },
        { "rain-heavy-0.ogg", LLUUID("cd8b233c-dc26-482d-afca-c82c43499d4b") },
        { "rain-heavy-1.ogg", LLUUID("5b09f616-f319-4f02-a025-5824de97d44f") },
        { "rain-heavy-2.ogg", LLUUID("d1041c5d-3966-4776-a9cb-143b0665da99") },
        { "rain-heavy-3.ogg", LLUUID("a8bde8b6-6376-42c0-ad1a-916f8e004a4c") },
        { "rain-roof.ogg", LLUUID("f2790dcc-90f0-4ce1-ba92-c139ee631dca") },
        { "rain-roof-patter.ogg", LLUUID("2e64397a-e883-4649-867f-20f59c034518") },
        { "rain-muffled-light.ogg", LLUUID("edc09af1-1af8-478d-b216-68a2af78d25d") },
        { "rain-muffled-heavy.ogg", LLUUID("445cc7cb-f6f7-4816-b19a-4cb51d1d31ed") },
    };

    // Aurora thunder.rs
    constexpr F32 THUNDER_LEVEL = 0.9f;
    constexpr size_t MAX_RINGING = 4;
    constexpr F32 INDOOR_LEVEL = 0.6f;
    constexpr F32 INDOOR_MUFFLE = 0.95f;
    constexpr F32 OPEN_GLIDE_S = 0.5f;
    constexpr F32 OPEN_SETTLED = 1e-3f;
    constexpr F32 PAN_WIDTH = 0.6f;
    constexpr F32 SKY_ELEVATION = 0.3f;

    constexpr F64 THUNDER_STALE_S = 1.0;

    const WeatherSound THUNDER_SOUNDS[IDWeatherAudio::THUNDER_CLIPS * 2] = {
        { "thunder-crack-1.ogg", LLUUID("ae6eeae8-b75c-4080-acb8-1b8a71e08153") },
        { "thunder-crack-2.ogg", LLUUID("6faff6e7-76c0-4a4a-8874-0332da580dc3") },
        { "thunder-double.ogg", LLUUID("b4d75c3c-82ba-40f0-97ef-aa2489e699c8") },
        { "thunder-roll.ogg", LLUUID("4b6bfbe2-7dfd-4827-9dfa-ed4460558214") },
        { "thunder-far.ogg", LLUUID("42b1da61-ad94-4143-b3b8-8df4ae73b5c7") },
        { "thunder-crack-1-muffled.ogg", LLUUID("35b1c413-72ba-43ff-8a58-d8a0e289769f") },
        { "thunder-crack-2-muffled.ogg", LLUUID("3ac6ffb4-330f-4ab5-80f0-f9b776021b74") },
        { "thunder-double-muffled.ogg", LLUUID("a3cde2d7-a36c-497a-9fc7-505d79c77dd3") },
        { "thunder-roll-muffled.ogg", LLUUID("b3d6ce01-7bd0-47cf-8a3e-db8db4a47045") },
        { "thunder-far-muffled.ogg", LLUUID("eb0b2702-c7d7-42b2-9d84-c40aab236ce7") },
    };

    // Writes a weather sound into the asset cache under its fixed UUID, once.
    bool registerWeatherSound(const WeatherSound& sound, bool& broken)
    {
        if (broken)
        {
            return false;
        }
        if (gAudiop && gAudiop->isCorruptSound(sound.mAsset))
        {
            LL_WARNS("IDWeather") << "weather sound corrupt: " << sound.mFile << LL_ENDL;
            broken = true;
            return false;
        }
        if (LLFileSystem::getExists(sound.mAsset, LLAssetType::AT_SOUND))
        {
            return true;
        }

        const std::string path = gDirUtilp->getExpandedFilename(LL_PATH_APP_SETTINGS, "weather", "sounds", sound.mFile);
        std::error_code ec;
        const std::string data = LLFile::getContents(path, ec);
        if (data.empty())
        {
            LL_WARNS("IDWeather") << "weather sound missing: " << path << LL_ENDL;
            broken = true;
            return false;
        }
        LLFileSystem file(sound.mAsset, LLAssetType::AT_SOUND, LLFileSystem::WRITE);
        if (!file.write(reinterpret_cast<const U8*>(data.data()), static_cast<S32>(data.size())))
        {
            LL_WARNS("IDWeather") << "weather sound not cached: " << sound.mFile << LL_ENDL;
            return false;
        }
        return true;
    }

    // Aurora Ringing::heard, panned: the level and the muffle (0 clear .. 1 muffled) of a clap for a
    // listener with `open` of the sky around them.
    std::pair<F32, F32> thunderHeard(F32 gain, F32 muffle, F32 open, bool under)
    {
        const F32 closed = 1.f - llclamp(open, 0.f, 1.f);
        gain *= 1.f - (1.f - INDOOR_LEVEL) * closed;
        muffle = std::max(muffle, INDOOR_MUFFLE * closed);
        if (under)
        {
            gain *= 0.5f;
            muffle = 1.f;
        }
        return { gain, muffle };
    }

    // Where a clap from `from` is placed around the listener: Aurora's pan (from across the listener's
    // right, 0.6 wide) turned into a direction, straight ahead at pan 0 and fully to one side at +-1,
    // raised to SKY_ELEVATION. Thunder from behind is heard ahead, as with a stereo pan.
    LLVector3 thunderDirection(const LLVector2& from)
    {
        const LLVector3 at = LLViewerCamera::getInstance()->getAtAxis();
        LLVector2 right(at.mV[VY], -at.mV[VX]);
        if (right.normalize() < 1e-3f)
        {
            right.set(1.f, 0.f);
        }
        const LLVector2 ahead(-right.mV[VY], right.mV[VX]);
        const F32 pan = llclamp((from.mV[VX] * right.mV[VX] + from.mV[VY] * right.mV[VY]) * PAN_WIDTH, -1.f, 1.f);
        const LLVector2 flat = right * pan + ahead * std::sqrt(1.f - pan * pan);
        const F32 level = std::sqrt(1.f - SKY_ELEVATION * SKY_ELEVATION);
        return LLVector3(flat.mV[VX] * level, flat.mV[VY] * level, SKY_ELEVATION);
    }

    // The speakers move with the listener, so they carry its velocity: no Doppler shift.
    class IDWeatherVoice : public LLAudioSource
    {
    public:
        using LLAudioSource::LLAudioSource;
        void setVelocity(const LLVector3& v) { mVelocity = v; }
    };

    // As llvieweraudio.cpp get_listener_velocity.
    LLVector3 listenerVelocity()
    {
        if (isAgentAvatarValid())
        {
            LLViewerObject* parent = gAgentAvatarp->getSubParent();
            if (parent)
            {
                return parent->getRootEdit()->getVelocity();
            }
        }
        return gAgent.getVelocity();
    }
}

F32 IDWeatherAudio::windOpenness() const
{
    return mHasSky ? llclamp(mSky.mExposure, 0.f, 1.f) : 1.f;
}

void IDWeatherAudio::update()
{
    updateSky();
    takeThunder();
}

void IDWeatherAudio::updateSky()
{
    IDWeather& weather = IDWeather::instance();
    const bool raining = weather.rainLook().mRain > 0.f;
    const bool thunder = !mThunderVoices.empty() || weather.thunder().rumbling(LLFrameTimer::getElapsedSeconds());
    if (!weather.inEffect().mEnabled || !(weather.windInEffect() || raining || thunder))
    {
        mHasSky = false;
        mMeasuring = false;
        return;
    }
    if (!gAgent.getRegion() || gAgent.getTeleportState() != LLAgent::TELEPORT_NONE)
    {
        mHasSky = false;
        mMeasuring = false;
        return;
    }
    if (mMeasuring && gAgent.getRegion()->getHandle() != mMeasureRegion)
    {
        mMeasuring = false;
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
    mMeasureRegion = gAgent.getRegion()->getHandle();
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

bool IDWeatherAudio::registerRainSound(S32 voice)
{
    return registerWeatherSound(RAIN_SOUNDS[voice], mVoices[voice].mBroken);
}

bool IDWeatherAudio::registerThunderSound(S32 sound)
{
    return registerWeatherSound(THUNDER_SOUNDS[sound], mThunderBroken[sound]);
}

void IDWeatherAudio::stopRain()
{
    for (RainVoice& v : mVoices)
    {
        if (v.mSource.notNull() && gAudiop)
        {
            if (LLAudioSource* source = gAudiop->findAudioSource(v.mSource))
            {
                gAudiop->cleanupAudioSource(source);
            }
        }
        v.mSource.setNull();
        v.mQuiet = 0.f;
    }
    mRainPlaying = false;
}

void IDWeatherAudio::updateRain()
{
    updateThunder();

    if (gIDHeadless || !gAudiop)
    {
        stopRain();
        return;
    }
    IDWeather& weather = IDWeather::instance();
    const F32 rain = llclamp(weather.rainLook().mRain, 0.f, 1.f);
    if (rain <= 0.f || !weather.inEffect().mEnabled || LLStartUp::getStartupState() != STATE_STARTED ||
        gAgent.getTeleportState() != LLAgent::TELEPORT_NONE)
    {
        stopRain();
        return;
    }

    const F64 now = LLFrameTimer::getElapsedSeconds();
    if (!mRainPlaying)
    {
        mRainPlaying = true;
        mRainSky = IDWeatherSky{};
        mRainLast = now;
    }
    const F32 dt = std::max(static_cast<F32>(now - mRainLast), 0.f);
    mRainLast = now;

    // Aurora RainSound::update
    const IDWeatherSky target = mHasSky ? mSky : IDWeatherSky{};
    const F32 k = 1.f - std::exp(-dt / GLIDE_S);
    for (S32 q = 0; q < 4; ++q)
    {
        mRainSky.mOpen[q] += (target.mOpen[q] - mRainSky.mOpen[q]) * k;
    }
    mRainSky.mRoof += (target.mRoof - mRainSky.mRoof) * k;
    mRainSky.mRoofDistance += (target.mRoofDistance - mRainSky.mRoofDistance) * k;
    mRainSky.mExposure += (target.mExposure - mRainSky.mExposure) * k;
    mRainSky.mSurface += (target.mSurface - mRainSky.mSurface) * k;

    const LLVector3d listener = listenerGlobal();
    F32 underwater = 0.f;
    if (LLViewerRegion* region = gAgent.getRegion())
    {
        underwater = std::max(region->getWaterHeight() - gAgent.getPosAgentFromGlobal(listener).mV[VZ], 0.f);
    }
    const bool under = underwater > 0.f;

    const F32 aloft = under ? 0.f : llsmoothstep(6.f, 38.f, mRainSky.mSurface);
    const F32 depth_fade = under ? std::exp(-underwater / 3.f) * 0.7f : 1.f;
    const F32 level = LEVEL * std::sqrt(rain) * depth_fade * (1.f - 0.75f * aloft);
    const F32 angle = rain * (1.f - 0.6f * aloft) * F_PI_BY_TWO;
    const F32 light = std::cos(angle) * level;
    const F32 heavy = std::sin(angle) * std::pow(10.f, HEAVY_MAKEUP_DB / 20.f) * level;
    const F32 occ = under ? 1.f : std::max(1.f - llsmoothstep(0.03f, 0.3f, mRainSky.mExposure), 0.5f * aloft);

    F32 gains[RAIN_VOICES];
    F32 power = 0.f;
    for (S32 q = 0; q < 4; ++q)
    {
        const F32 g = 0.5f * (0.15f + 0.85f * (under ? 1.f : mRainSky.mOpen[q]));
        power += g * g;
        gains[V_LIGHT + q] = light * g * (1.f - occ);
        gains[V_HEAVY + q] = heavy * g * (1.f - occ);
    }
    const F32 spread = std::sqrt(power);
    const F32 cover = llsmoothstep(0.35f, 0.85f, mRainSky.mRoof);
    const F32 nearness = llclamp(3.f / std::max(mRainSky.mRoofDistance, 0.5f), 0.2f, 1.f);
    const F32 drum = under ? 0.f : LEVEL * std::sqrt(rain) * cover * nearness;
    gains[V_ROOF] = drum * std::sin(angle) * POUR_GAIN;
    gains[V_PATTER] = drum * std::cos(angle) * PATTER_GAIN;
    gains[V_MUFFLED_LIGHT] = light * occ * spread;
    gains[V_MUFFLED_HEAVY] = heavy * occ * spread;

    // Up to MAX_SOUNDING voices, the loudest; a playing voice is kept over a slightly louder silent one.
    bool sounding[RAIN_VOICES];
    S32 order[RAIN_VOICES];
    S32 wanted = 0;
    for (S32 i = 0; i < RAIN_VOICES; ++i)
    {
        RainVoice& v = mVoices[i];
        if (v.mSource.notNull() && !gAudiop->findAudioSource(v.mSource))
        {
            v.mSource.setNull();
        }
        sounding[i] = v.mSource.notNull();
        v.mQuiet = gains[i] >= QUIET_GAIN ? 0.f : v.mQuiet + dt;
        if (!v.mBroken && (gains[i] >= QUIET_GAIN || (sounding[i] && v.mQuiet < QUIET_S)))
        {
            order[wanted++] = i;
        }
    }
    auto rank = [&](S32 i) { return gains[i] * (sounding[i] ? KEEP_BIAS : 1.f); };
    std::stable_sort(order, order + wanted, [&](S32 a, S32 b) { return rank(a) > rank(b); });
    bool keep[RAIN_VOICES] = {};
    for (S32 n = 0; n < std::min(wanted, MAX_SOUNDING); ++n)
    {
        keep[order[n]] = true;
    }

    const LLVector3 velocity = listenerVelocity();
    for (S32 i = 0; i < RAIN_VOICES; ++i)
    {
        RainVoice& v = mVoices[i];
        const bool speaker = i < V_ROOF;
        if (!keep[i])
        {
            if (sounding[i])
            {
                gAudiop->cleanupAudioSource(gAudiop->findAudioSource(v.mSource));
                v.mSource.setNull();
            }
            continue;
        }

        IDWeatherVoice* source = sounding[i] ? static_cast<IDWeatherVoice*>(gAudiop->findAudioSource(v.mSource)) : nullptr;
        const bool start = !source;
        if (start)
        {
            if (!registerRainSound(i))
            {
                continue;
            }
            v.mSource.generate();
            source = new IDWeatherVoice(v.mSource, gAgent.getID(), gains[i], LLAudioEngine::AUDIO_TYPE_AMBIENT, LLUUID::null, false);
            source->setLoop(true);
            source->setForcedPriority(!speaker);
            gAudiop->addAudioSource(source);
        }
        source->setGain(gains[i]);
        if (speaker)
        {
            source->setPositionGlobal(listener + LLVector3d(SIDES[i % 4]) * SPEAKER_M);
            source->setVelocity(velocity);
        }
        if (start)
        {
            source->updatePriority();
            source->play(RAIN_SOUNDS[i].mAsset);
        }
    }
}

void IDWeatherAudio::takeThunder()
{
    // Claps the audio update did not play since the last call are dropped, as are claps after a pause.
    const F64 now = LLFrameTimer::getElapsedSeconds();
    mThunderDue.clear();
    IDWeather::instance().thunder().takeDue(now, mThunderDue);
    if (now - mThunderTaken > THUNDER_STALE_S)
    {
        mThunderDue.clear();
    }
    mThunderTaken = now;
}

void IDWeatherAudio::stopThunder()
{
    for (const ThunderVoice& v : mThunderVoices)
    {
        for (const LLUUID& id : { v.mClear, v.mMuffled })
        {
            if (LLAudioSource* source = gAudiop ? gAudiop->findAudioSource(id) : nullptr)
            {
                gAudiop->cleanupAudioSource(source);
            }
        }
    }
    mThunderVoices.clear();
    mThunderDue.clear();
}

void IDWeatherAudio::updateThunder()
{
    IDWeather& weather = IDWeather::instance();
    if (gIDHeadless || !gAudiop || !weather.inEffect().mEnabled || LLStartUp::getStartupState() != STATE_STARTED ||
        gAgent.getTeleportState() != LLAgent::TELEPORT_NONE)
    {
        stopThunder();
        mThunderReady = false;
        return;
    }

    const F64 now = LLFrameTimer::getElapsedSeconds();
    if (!weather.inEffect().mThunder && !weather.thunder().rumbling(now))
    {
        mThunderReady = false;
    }
    if (!mThunderReady && ((weather.inEffect().mThunder && weather.rainLook().mRain >= IDThunder::MIN_RAIN) || weather.thunder().rumbling(now)))
    {
        mThunderReady = true;
        for (S32 i = 0; i < THUNDER_CLIPS * 2; ++i)
        {
            if (registerThunderSound(i))
            {
                gAudiop->preloadSound(THUNDER_SOUNDS[i].mAsset);
            }
        }
    }

    const F32 dt = mThunderLast > 0.0 ? std::max(static_cast<F32>(now - mThunderLast), 0.f) : 0.f;
    mThunderLast = now;

    mThunderVoices.erase(std::remove_if(mThunderVoices.begin(), mThunderVoices.end(),
                                        [](const ThunderVoice& v)
                                        { return !gAudiop->findAudioSource(v.mClear) && !gAudiop->findAudioSource(v.mMuffled); }),
                         mThunderVoices.end());

    // Aurora: the sky around the listener glides while thunder rolls and is taken at once otherwise.
    const F32 measured = mHasSky ? llclamp(mSky.mExposure, 0.f, 1.f) : 1.f;
    if (mThunderVoices.empty())
    {
        mThunderOpen = measured;
    }
    else
    {
        const F32 glided = mThunderOpen + (measured - mThunderOpen) * (1.f - std::exp(-dt / OPEN_GLIDE_S));
        mThunderOpen = std::abs(measured - glided) < OPEN_SETTLED ? measured : glided;
    }

    if (mThunderDue.empty() && mThunderVoices.empty())
    {
        return;
    }

    const LLVector3d listener = listenerGlobal();
    bool under = false;
    if (LLViewerRegion* region = gAgent.getRegion())
    {
        under = region->getWaterHeight() > gAgent.getPosAgentFromGlobal(listener).mV[VZ];
    }
    const LLVector3 velocity = listenerVelocity();

    auto place = [&](IDWeatherVoice* source, const ThunderVoice& v, F32 gain)
    {
        source->setGain(gain);
        source->setPositionGlobal(listener + LLVector3d(v.mDir) * SPEAKER_M);
        source->setVelocity(velocity);
    };

    for (ThunderVoice& v : mThunderVoices)
    {
        const auto [gain, muffle] = thunderHeard(v.mGain, v.mMuffle, mThunderOpen, under);
        if (LLAudioSource* clear = gAudiop->findAudioSource(v.mClear))
        {
            place(static_cast<IDWeatherVoice*>(clear), v, gain * (1.f - muffle));
        }
        if (LLAudioSource* muffled = gAudiop->findAudioSource(v.mMuffled))
        {
            place(static_cast<IDWeatherVoice*>(muffled), v, gain * muffle);
        }
    }

    if (gAudiop->getMuted())
    {
        mThunderDue.clear();
    }
    for (const IDThunderClap& clap : mThunderDue)
    {
        if (clap.mClip >= static_cast<U32>(THUNDER_CLIPS))
        {
            continue;
        }
        const S32 clear_sound = static_cast<S32>(clap.mClip);
        const S32 muffled_sound = clear_sound + THUNDER_CLIPS;
        if (!registerThunderSound(clear_sound) || !registerThunderSound(muffled_sound))
        {
            continue;
        }

        if (mThunderVoices.size() >= MAX_RINGING)
        {
            auto quietest = std::min_element(mThunderVoices.begin(), mThunderVoices.end(),
                                             [](const ThunderVoice& a, const ThunderVoice& b) { return a.mGain < b.mGain; });
            for (const LLUUID& id : { quietest->mClear, quietest->mMuffled })
            {
                if (LLAudioSource* source = gAudiop->findAudioSource(id))
                {
                    gAudiop->cleanupAudioSource(source);
                }
            }
            mThunderVoices.erase(quietest);
        }

        ThunderVoice v;
        v.mGain = clap.mGain * THUNDER_LEVEL;
        v.mMuffle = clap.mMuffle;
        v.mDir = thunderDirection(clap.mFrom);
        const auto [gain, muffle] = thunderHeard(v.mGain, v.mMuffle, mThunderOpen, under);
        auto start = [&](LLUUID& id, S32 sound, F32 level)
        {
            id.generate();
            IDWeatherVoice* source = new IDWeatherVoice(id, gAgent.getID(), level, LLAudioEngine::AUDIO_TYPE_AMBIENT, LLUUID::null, false);
            gAudiop->addAudioSource(source);
            place(source, v, level);
            source->updatePriority();
            source->play(THUNDER_SOUNDS[sound].mAsset);
        };
        start(v.mClear, clear_sound, gain * (1.f - muffle));
        start(v.mMuffled, muffled_sound, gain * muffle);
        mThunderVoices.push_back(v);
    }
    mThunderDue.clear();
}

namespace IDWeatherRays
{
    bool coveredAbove(const LLVector3& from, F32 far)
    {
        RaySkip skip;
        skip.mRigged = true;
        return castAll(from, LLVector3(0.f, 0.f, 1.f), far, skip) < far;
    }

    bool obstacleAhead(const LLVector3& from, const LLVector3& dir, F32 far)
    {
        RaySkip skip;
        skip.mRigged = true;
        skip.mPhysical = true;
        return castAll(from, dir, far, skip) < far;
    }

    std::optional<F32> groundBelow(const LLVector3& from, F32 far)
    {
        std::optional<F32> best;
        if (LLWorld::getInstance()->getRegionFromPosAgent(from))
        {
            const F32 land = LLWorld::getInstance()->resolveLandHeightAgent(from);
            if (land <= from.mV[VZ] && from.mV[VZ] - land <= far)
            {
                best = land;
            }
        }
        RaySkip skip;
        skip.mRigged = true;
        skip.mPhysical = true;
        const F32 hit = castAll(from, LLVector3(0.f, 0.f, -1.f), far, skip);
        if (hit < far)
        {
            const F32 z = from.mV[VZ] - hit;
            best = best ? std::max(*best, z) : z;
        }
        return best;
    }
}
