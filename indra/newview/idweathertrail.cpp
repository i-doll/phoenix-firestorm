/**
 * @file idweathertrail.cpp
 * @brief <ID> Weather: the prints feet, bodies and moving objects press into the lying snow.
 *
 * Part of Five's custom Firestorm fork.
 */

#include "llviewerprecompiledheaders.h"

#include "idweathertrail.h"

#include "idheadless.h"
#include "idweather.h"
#include "idweatheraudio.h"
#include "llagent.h"
#include "llavatarjoint.h"
#include "llcharacter.h"
#include "llframetimer.h"
#include "llgltfmaterial.h"
#include "lltextureentry.h"
#include "llviewercamera.h"
#include "llviewerobject.h"
#include "llviewerobjectlist.h"
#include "llviewerregion.h"
#include "llvoavatarself.h"
#include "llworld.h"


#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <limits>
#include <optional>

namespace
{
    const char* const VOLUME_NAMES[IDWeatherTrail::FEET + IDWeatherTrail::BODY] = {
        "L_FOOT", "R_FOOT",
        "PELVIS", "BUTT", "BELLY", "LOWER_BACK", "UPPER_BACK", "CHEST", "HEAD",
        "L_UPPER_LEG", "R_UPPER_LEG", "L_LOWER_LEG", "R_LOWER_LEG",
        "L_UPPER_ARM", "R_UPPER_ARM", "L_LOWER_ARM", "R_LOWER_ARM", "L_HAND", "R_HAND",
    };

    constexpr F32 BODY_PRESS[IDWeatherTrail::BODY] = {
        0.6f, 0.6f, 0.5f, 0.5f, 0.5f, 0.5f, 0.4f, 0.45f, 0.45f, 0.45f, 0.45f, 0.3f, 0.3f, 0.3f, 0.3f, 0.35f, 0.35f,
    };

    const char* const JOINT_NAMES[IDWeatherTrail::JOINTS][2] = {
        { "L_UPPER_LEG", "L_LOWER_LEG" },
        { "R_UPPER_LEG", "R_LOWER_LEG" },
        { "L_LOWER_LEG", "L_FOOT" },
        { "R_LOWER_LEG", "R_FOOT" },
        { "L_UPPER_ARM", "L_LOWER_ARM" },
        { "R_UPPER_ARM", "R_LOWER_ARM" },
        { "L_LOWER_ARM", "L_HAND" },
        { "R_LOWER_ARM", "R_HAND" },
        { "CHEST", "L_UPPER_ARM" },
        { "CHEST", "R_UPPER_ARM" },
        { "PELVIS", "L_UPPER_LEG" },
        { "PELVIS", "R_UPPER_LEG" },
        { "CHEST", "HEAD" },
        { "CHEST", "PELVIS" },
    };

    constexpr F32 BODY_DOWN = 0.2f;
    constexpr F32 BODY_DOWN_HELD = 0.28f;
    constexpr F32 BODY_SUNK = 0.4f;
    constexpr F32 SUNK_PRESS = 0.021f;
    constexpr F32 JOINT_PRESS = 0.4f;
    constexpr F32 BODY_RESTING = 0.03f;
    constexpr F32 BODY_EVERY = 0.08f;
    constexpr F32 BODY_EVERY_MIN = 0.02f;
    constexpr size_t PART_RECENT = 64;
    constexpr F32 PART_JUMP = 1.f;
    constexpr S32 PART_FILL = 12;
    constexpr F32 OBJECT_PRESS = 0.7f;
    constexpr F32 OBJECT_EVERY = 0.15f;
    constexpr F32 OBJECT_DOWN = 0.3f;
    constexpr F32 OBJECT_WIDEST = 2.f;
    constexpr F32 INVISIBLE_ALPHA = 0.02f;
    constexpr F32 PRINT_EVERY = 0.04f;
    constexpr F32 FOOT_PRESS = 0.8f;
    constexpr F32 FOOT_SCUFF = 0.3f;
    constexpr F32 BURIED = 840.f;
    constexpr F32 DOWN = 0.04f;
    constexpr F32 SCUFF = 0.09f;
    constexpr F32 JUMP = 4.f;
    constexpr F32 SOLE_WIDTH = 0.42f;
    constexpr F32 DRAG_JOIN = 0.3f;
    constexpr size_t GROUND_VEHICLES = 32;
    constexpr F32 MOVER_JUMP = 1.f;
    constexpr F32 MOVING_SPEED = 0.2f;
    constexpr F32 RIDER_REACH = 0.35f;
    constexpr F64 BODY_FORGET_SECONDS = 2.0;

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

    F32 halfHeight(const Volume& v)
    {
        return std::sqrt(v.mAxis[0].mV[VZ] * v.mAxis[0].mV[VZ] + v.mAxis[1].mV[VZ] * v.mAxis[1].mV[VZ] +
                         v.mAxis[2].mV[VZ] * v.mAxis[2].mV[VZ]);
    }

    template <typename V>
    S32 longest(const V (&axes)[3])
    {
        S32 best = 0;
        for (S32 i = 1; i < 3; ++i)
        {
            if (axes[i].lengthSquared() >= axes[best].lengthSquared())
            {
                best = i;
            }
        }
        return best;
    }

    bool upright(const Volume& v)
    {
        const LLVector3& a = v.mAxis[longest(v.mAxis)];
        return std::fabs(a.mV[VZ]) > 0.7f * a.length();
    }

    LLVector3 rotated(const LLVector3& q, F32 w, const LLVector3& v)
    {
        const LLVector3 t = (q % v) * 2.f;
        return v + t * w + (q % t);
    }

    bool jointVolume(const Volume& a, const Volume& b, Volume& out)
    {
        const LLVector3 d = b.mCentre - a.mCentre;
        const F32 len = d.length();
        if (!(len >= 0.02f && len <= 1.f))
        {
            return false;
        }
        auto thin = [](const Volume& v) { return llmin(v.mAxis[0].length(), v.mAxis[1].length(), v.mAxis[2].length()); };
        const F32 r = llclamp(llmin(thin(a), thin(b)), 0.03f, 0.12f);
        const LLVector3 dir = d / len;
        LLVector3 across(0.f, 1.f, 0.f);
        LLVector3 up(0.f, 0.f, -1.f);
        const F32 one_plus_dot = 1.f + dir.mV[VX];
        if (one_plus_dot >= 1e-6f)
        {
            LLVector3 q(0.f, -dir.mV[VZ], dir.mV[VY]);
            F32 w = one_plus_dot;
            const F32 n = std::sqrt(q.lengthSquared() + w * w);
            q /= n;
            w /= n;
            across = rotated(q, w, LLVector3(0.f, 1.f, 0.f));
            up = rotated(q, w, LLVector3(0.f, 0.f, 1.f));
        }
        out.mAxis[0] = dir * llmax(len * 0.5f, r);
        out.mAxis[1] = across * r;
        out.mAxis[2] = up * r;
        out.mCentre = (a.mCentre + b.mCentre) * 0.5f;
        return !upright(out);
    }

    F32 liftingPress(F32 over, F32 down, F32 press)
    {
        const F32 t = llclamp((over - BODY_RESTING) / llmax(down - BODY_RESTING, 1e-3f), 0.f, 1.f);
        return press * (1.f - t * t * (3.f - 2.f * t));
    }

    bool ovalPrint(const Volume& v, F32 ground, F32 down, F32 sunk, F32 press, F32 widest, F32 fallen, IDSnowPrint& out)
    {
        const F32 under = v.mCentre.mV[VZ] - halfHeight(v);
        F32 weight = liftingPress(under - ground, down, press);
        if (under - ground < sunk)
        {
            weight = llmax(weight, SUNK_PRESS);
        }
        if (under > ground + llmax(down, sunk) || weight < 0.02f)
        {
            return false;
        }
        const LLVector2 level[3] = {
            LLVector2(v.mAxis[0].mV[VX], v.mAxis[0].mV[VY]),
            LLVector2(v.mAxis[1].mV[VX], v.mAxis[1].mV[VY]),
            LLVector2(v.mAxis[2].mV[VX], v.mAxis[2].mV[VY]),
        };
        LLVector2 along = level[longest(level)];
        const F32 along_len = along.length();
        along = along_len > 0.f && std::isfinite(1.f / along_len) ? along / along_len : LLVector2::zero;
        const LLVector2 across(-along.mV[VY], along.mV[VX]);
        auto reach = [&level](const LLVector2& d)
        {
            F32 sum = 0.f;
            for (const LLVector2& l : level)
            {
                const F32 x = l * d;
                sum += x * x;
            }
            return std::sqrt(sum);
        };
        F32 half_length = reach(along);
        if (half_length > widest)
        {
            return false;
        }
        half_length = llmax(half_length, 0.04f);
        const F32 width = llclamp(reach(across) / half_length, 0.3f, 1.f);
        out = { { v.mCentre.mV[VX], v.mCentre.mV[VY], std::atan2(along.mV[VY], along.mV[VX]), half_length, under, fallen, weight, width } };
        return true;
    }

    bool bodyPrint(const Volume& v, F32 ground, F32 press, bool held, F32 fallen, IDSnowPrint& out)
    {
        return ovalPrint(v, ground, held ? BODY_DOWN_HELD : BODY_DOWN, upright(v) ? 0.f : BODY_SUNK, press, 0.5f, fallen, out);
    }

    bool tooWide(const Volume& v)
    {
        for (const LLVector3& a : v.mAxis)
        {
            if (LLVector2(a.mV[VX], a.mV[VY]).length() > OBJECT_WIDEST)
            {
                return true;
            }
        }
        return false;
    }

    bool invisible(const LLViewerObject& prim)
    {
        const U8 faces = prim.getNumTEs();
        for (U8 i = 0; i < faces; ++i)
        {
            const LLTextureEntry* te = prim.getTE(i);
            if (!te)
            {
                continue;
            }
            const LLGLTFMaterial* gltf = te->getGLTFRenderMaterial();
            const F32 alpha = !gltf ? te->getColor().mV[VALPHA]
                              : gltf->mAlphaMode != LLGLTFMaterial::ALPHA_MODE_OPAQUE ? gltf->mBaseColor.mV[VALPHA]
                                                                                      : 1.f;
            if (alpha >= INVISIBLE_ALPHA)
            {
                return false;
            }
        }
        return faces > 0;
    }

    F32 printSpacing(const IDSnowPrint& p)
    {
        return llclamp(p.mV[3] * p.mV[7] * 0.7f, BODY_EVERY_MIN, BODY_EVERY);
    }

    std::optional<F32> footPress(F32 over)
    {
        if (over < DOWN)
        {
            return FOOT_PRESS;
        }
        if (over < SCUFF)
        {
            const F32 t = (over - DOWN) / (SCUFF - DOWN);
            return FOOT_PRESS + (FOOT_SCUFF - FOOT_PRESS) * t;
        }
        return std::nullopt;
    }

    bool dragJoin(const LLVector2& from, const LLVector2& to, F32 half_width, F32 weight, F32 z, F32 fallen, F32 longest, IDSnowPrint& out)
    {
        const LLVector2 d = to - from;
        const F32 len = d.length();
        if (!(len >= 1e-3f && len <= longest))
        {
            return false;
        }
        const LLVector2 mid = (from + to) * 0.5f;
        half_width *= 1.1f;
        const F32 half_length = len * 0.5f + half_width;
        out = { { mid.mV[VX], mid.mV[VY], std::atan2(d.mV[VY], d.mV[VX]), half_length, z, fallen, weight,
                  -llclamp(half_width / half_length, 0.05f, 1.f) } };
        return true;
    }

    std::optional<F32> advance(IDWeatherTrail::Foot& foot, const LLVector3& at, std::optional<F32> ground, F64 time)
    {
        const F32 dt = (F32)(time - foot.mTime);
        foot.mTime = time;
        const F32 moved = dist_vec(foot.mAt, at);
        foot.mAt = at;
        const bool fresh = !(dt >= 0.f && dt < 0.5f) || moved > JUMP;
        F32 over;
        if (ground)
        {
            const F32 rel = at.mV[VZ] - *ground;
            if (fresh || !foot.mGrounded)
            {
                foot.mOver = rel;
            }
            foot.mOver = llmin(foot.mOver + dt * 0.25f, rel);
            foot.mLow = *ground + foot.mOver;
            over = rel - foot.mOver;
        }
        else
        {
            if (fresh || foot.mGrounded)
            {
                foot.mLow = at.mV[VZ];
            }
            foot.mLow = llmin(foot.mLow + dt * 0.25f, at.mV[VZ]);
            over = at.mV[VZ] - foot.mLow;
        }
        foot.mGrounded = ground.has_value();
        if (fresh)
        {
            return std::nullopt;
        }
        return footPress(over);
    }

    std::optional<F32> riderStep(IDWeatherTrail::Foot& foot, const LLVector3& at, std::optional<F32> ground, F64 time)
    {
        if (!ground)
        {
            foot.mTime = time;
            foot.mAt = at;
            foot.mGrounded = false;
            return std::nullopt;
        }
        const std::optional<F32> step = advance(foot, at, ground, time);
        return foot.mOver < RIDER_REACH ? step : std::nullopt;
    }

    F32 reachAcross(const IDSnowPrint& p, const LLVector2& across)
    {
        const LLVector2 along(std::cos(p.mV[2]), std::sin(p.mV[2]));
        const LLVector2 side(-along.mV[VY], along.mV[VX]);
        const F32 a = p.mV[3] * (along * across);
        const F32 b = p.mV[3] * p.mV[7] * (side * across);
        return std::sqrt(a * a + b * b);
    }

    std::optional<F32> landHeight(const LLVector3& agent)
    {
        LLViewerRegion* region = LLWorld::getInstance()->getRegionFromPosAgent(agent);
        if (!region)
        {
            return std::nullopt;
        }
        return region->getLandHeightRegion(region->getPosRegionFromAgent(agent));
    }

    S32 slotOf(const char* name)
    {
        for (S32 i = 0; i < IDWeatherTrail::FEET + IDWeatherTrail::BODY; ++i)
        {
            if (!strcmp(VOLUME_NAMES[i], name))
            {
                return i;
            }
        }
        return -1;
    }

    F32 dist2D(const LLVector3& a, const LLVector3& b)
    {
        const F32 dx = a.mV[VX] - b.mV[VX];
        const F32 dy = a.mV[VY] - b.mV[VY];
        return std::sqrt(dx * dx + dy * dy);
    }

    bool ridesSomethingMoving(LLVOAvatar& avatar)
    {
        LLViewerObject* seat = (LLViewerObject*)avatar.getParent();
        return seat && !seat->isAvatar() && seat->getRootEdit()->flagUsePhysics();
    }

    F32 movedSince(const LLVector2& at, const LLQuaternion& turned, const LLVector2& now_at, const LLQuaternion& now_turned, bool linked)
    {
        const F32 moved = dist_vec(at, now_at);
        if (!linked)
        {
            return moved;
        }
        const F32 dot = std::fabs(turned.mQ[VX] * now_turned.mQ[VX] + turned.mQ[VY] * now_turned.mQ[VY] +
                                  turned.mQ[VZ] * now_turned.mQ[VZ] + turned.mQ[VW] * now_turned.mQ[VW]);
        return llmax(moved, 2.f * std::acos(llmin(dot, 1.f)));
    }
}

void IDWeatherTrail::PartTrail::add(const IDSnowPrint& print, F32 spacing, std::vector<IDSnowPrint>& out)
{
    const LLVector2 at(print.mV[0], print.mV[1]);
    const F32 weight = print.mV[6];
    LLVector2 from = at;
    if (mHasLast && dist_vec(mLast, at) <= spacing)
    {
        if (weight <= mLastWeight + 0.1f)
        {
            return;
        }
    }
    else if (mHasLast && dist_vec(mLast, at) <= PART_JUMP)
    {
        from = mLast;
    }
    const S32 n = llclamp((S32)std::ceil(dist_vec(from, at) / spacing), 1, PART_FILL);
    for (S32 i = 1; i <= n; ++i)
    {
        const LLVector2 p = lerp(from, at, (F32)i / (F32)n);
        const bool covered = std::any_of(mRecent.begin(), mRecent.end(),
                                         [&](const std::pair<LLVector2, F32>& r)
                                         { return dist_vec(r.first, p) <= spacing * 0.5f && r.second + 0.05f >= weight; });
        if (covered)
        {
            continue;
        }
        IDSnowPrint q = print;
        q.mV[0] = p.mV[VX];
        q.mV[1] = p.mV[VY];
        out.push_back(q);
        if (mRecent.size() == PART_RECENT)
        {
            mRecent.pop_front();
        }
        mRecent.emplace_back(p, weight);
    }
    mHasLast = true;
    mLast = at;
    mLastWeight = weight;
}

LLVector3 IDWeatherTrail::centre() const
{
    if (isAgentAvatarValid())
    {
        return gAgentAvatarp->getPositionAgent();
    }
    return LLViewerCamera::getInstance()->getOrigin();
}

F32 IDWeatherTrail::reach() const
{
    return IDWeather::instance().inEffect().mSnowFootprintsReach * 0.5f - 1.f;
}

void IDWeatherTrail::clear()
{
    mHeld = 0;
    ++mEpoch;
    forget();
}

void IDWeatherTrail::forget()
{
    mBodies.clear();
    mMovers.clear();
}

void IDWeatherTrail::press(F32 dt, bool on, F32 snowing)
{
    if (gIDHeadless)
    {
        return;
    }
    const U32 ground_epoch = IDWeather::instance().groundEpoch();
    LLViewerRegion* region = gAgent.getRegion();
    if ((region && region->getHandle() != mRegion) || ground_epoch != mGroundEpoch)
    {
        if (region)
        {
            mRegion = region->getHandle();
        }
        mGroundEpoch = ground_epoch;
        clear();
    }
    mFallen += llclamp(dt, 0.f, 1.f) * llclamp(snowing, 0.f, 1.f);
    while (mHeld > 0 && mFallen - mRing[(mTotal - mHeld) % MAX_PRINTS].mV[5] > BURIED)
    {
        --mHeld;
    }
    if (!on)
    {
        forget();
        return;
    }

    ++mFrame;
    mPressed.clear();
    const F64 now = LLFrameTimer::getElapsedSeconds();
    const LLVector3 middle = centre();
    const F32 radius = reach();

    for (LLCharacter* character : LLCharacter::sInstances)
    {
        LLVOAvatar* avatar = static_cast<LLVOAvatar*>(character);
        if (!avatar || avatar->isDead() || avatar->isUIAvatar() || avatar->isControlAvatar() || avatar->mDrawable.isNull() ||
            !avatar->getRegion() || avatar->mNumCollisionVolumes <= 0)
        {
            continue;
        }
        if (!avatar->isSelf() && !avatar->isVisible())
        {
            continue;
        }
        if (dist2D(avatar->getPositionAgent(), middle) > radius)
        {
            continue;
        }
        Body& body = mBodies[avatar->getID()];
        body.mSeen = now;
        body.mFrame = mFrame;
        pressAvatar(body, *avatar, now, ridesSomethingMoving(*avatar));
    }

    for (auto it = mBodies.begin(); it != mBodies.end();)
    {
        Body& body = it->second;
        if (body.mFrame == mFrame)
        {
            ++it;
            continue;
        }
        if (now - body.mSeen > BODY_FORGET_SECONDS)
        {
            it = mBodies.erase(it);
            continue;
        }
        for (Foot& foot : body.mFeet)
        {
            foot = Foot();
        }
        for (PartTrail& part : body.mParts)
        {
            part = PartTrail();
        }
        ++it;
    }

    pressObjects(middle, radius, now);
    add();
}

void IDWeatherTrail::pressAvatar(Body& body, LLVOAvatar& avatar, F64 now, bool riding)
{
    if (!body.mLookedUp)
    {
        for (S32 i = 0; i < FEET + BODY; ++i)
        {
            std::string name = VOLUME_NAMES[i];
            body.mVolume[i] = avatar.getCollisionVolumeID(name);
        }
        body.mLookedUp = true;
    }
    auto volume = [&](S32 slot, Volume& out)
    {
        const S32 i = slot >= 0 ? body.mVolume[slot] : -1;
        if (i < 0 || i >= avatar.mNumCollisionVolumes)
        {
            return false;
        }
        LLAvatarJointCollisionVolume& cv = avatar.mCollisionVolumes[i];
        cv.updateWorldMatrix();
        return volumeFrom(cv.getXform()->getWorldMatrix(), out);
    };

    if (riding && (body.mRideGroundAt < 0.0 || now < body.mRideGroundAt || now - body.mRideGroundAt >= 0.25))
    {
        body.mRideGround = IDWeatherRays::groundBelow(avatar.getPositionAgent(), 4.f);
        body.mRideGroundAt = now;
    }

    const F32 fallen = mFallen;
    const bool standing = !avatar.mInAir || avatar.isSitting();
    bool foot_seen[FEET] = {};
    for (S32 k = 0; k < FEET; ++k)
    {
        Volume v;
        if (!volume(k, v))
        {
            continue;
        }
        const LLVector3 at = v.mCentre - LLVector3(0.f, 0.f, halfHeight(v));
        const LLVector2 at2(at.mV[VX], at.mV[VY]);
        foot_seen[k] = true;
        Foot& foot = body.mFeet[k];
        if (!foot.mActive)
        {
            foot = Foot();
            foot.mActive = true;
            foot.mTime = now;
            foot.mLow = at.mV[VZ];
            foot.mAt = at;
        }
        const std::optional<F32> step = riding ? riderStep(foot, at, body.mRideGround, now) : advance(foot, at, landHeight(at), now);
        if (!step || !standing)
        {
            foot.mDragging = false;
            continue;
        }
        const F32 weight = *step;
        if (foot.mPrinted && dist_vec(foot.mPrintAt, at2) <= PRINT_EVERY && weight <= foot.mPrintWeight + 0.1f)
        {
            continue;
        }
        const LLVector2 forward(v.mAxis[0].mV[VX], v.mAxis[0].mV[VY]);
        const F32 half_length = llclamp(forward.length() * 1.1f, 0.08f, 0.2f);
        IDSnowPrint join;
        if (foot.mDragging && foot.mPrinted &&
            dragJoin(foot.mPrintAt, at2, half_length * SOLE_WIDTH, llmin(weight, foot.mPrintWeight), at.mV[VZ], fallen, DRAG_JOIN, join))
        {
            mPressed.push_back(join);
        }
        foot.mPrinted = true;
        foot.mPrintAt = at2;
        foot.mPrintWeight = weight;
        foot.mDragging = true;
        mPressed.push_back({ { at.mV[VX], at.mV[VY], std::atan2(forward.mV[VY], forward.mV[VX]), half_length, at.mV[VZ], fallen, weight, 0.f } });
    }
    for (S32 k = 0; k < FEET; ++k)
    {
        if (!foot_seen[k])
        {
            body.mFeet[k] = Foot();
        }
    }

    bool printed[BODY + JOINTS] = {};
    std::optional<F32> ground;
    for (S32 k = 0; k < FEET; ++k)
    {
        if (foot_seen[k])
        {
            ground = ground ? llmin(*ground, body.mFeet[k].mLow) : body.mFeet[k].mLow;
        }
    }
    if (ground && standing && !riding)
    {
        auto pressPart = [&](S32 k, const Volume& v, F32 press)
        {
            PartTrail& part = body.mParts[k];
            IDSnowPrint print;
            if (!bodyPrint(v, *ground, press, part.mActive, fallen, print))
            {
                return;
            }
            printed[k] = true;
            part.mActive = true;
            part.add(print, printSpacing(print), mPressed);
        };
        for (S32 k = 0; k < BODY; ++k)
        {
            Volume v;
            if (volume(FEET + k, v))
            {
                pressPart(k, v, BODY_PRESS[k]);
            }
        }
        static const auto joint_slots = []
        {
            std::array<std::pair<S32, S32>, JOINTS> slots;
            for (S32 k = 0; k < JOINTS; ++k)
            {
                slots[k] = { slotOf(JOINT_NAMES[k][0]), slotOf(JOINT_NAMES[k][1]) };
            }
            return slots;
        }();
        for (S32 k = 0; k < JOINTS; ++k)
        {
            Volume a, b, m;
            if (volume(joint_slots[k].first, a) && volume(joint_slots[k].second, b) && jointVolume(a, b, m))
            {
                pressPart(BODY + k, m, JOINT_PRESS);
            }
        }
    }
    for (S32 k = 0; k < BODY + JOINTS; ++k)
    {
        if (!printed[k])
        {
            body.mParts[k] = PartTrail();
        }
    }
}

void IDWeatherTrail::pressObjects(const LLVector3& middle, F32 radius, F64 now)
{
    struct Candidate
    {
        LLViewerObject* mRoot;
        F32 mDist;
    };
    std::vector<Candidate> candidates;
    for (const LLPointer<LLViewerObject>& ptr : gObjectList.getActiveObjects())
    {
        LLViewerObject* object = ptr.get();
        if (!object || object->isDead() || object->isAvatar() || object->getParent() || object->isAttachment() ||
            object->isAnimatedObject() || object->mDrawable.isNull() || !object->getRegion() || !object->flagUsePhysics())
        {
            continue;
        }
        if (!(object->getVelocity().length() > MOVING_SPEED))
        {
            continue;
        }
        const LLVector3& at = object->getPositionAgent();
        const F32 dist = dist2D(at, middle);
        if (dist > radius)
        {
            continue;
        }
        const LLVector2 at2(at.mV[VX], at.mV[VY]);
        const LLQuaternion turned = object->getRotationRegion();
        F32 moved = std::numeric_limits<F32>::infinity();
        auto it = mMovers.find(object->getID());
        if (it != mMovers.end())
        {
            it->second.mFrame = mFrame;
            const bool linked = std::any_of(object->getChildren().begin(), object->getChildren().end(),
                                            [](const LLPointer<LLViewerObject>& c) { return c.notNull() && !c->isAvatar(); });
            moved = movedSince(it->second.mAt, it->second.mTurned, at2, turned, linked);
        }
        if (moved > OBJECT_EVERY)
        {
            candidates.push_back({ object, dist });
        }
    }
    std::sort(candidates.begin(), candidates.end(), [](const Candidate& a, const Candidate& b) { return a.mDist < b.mDist; });
    if (candidates.size() > GROUND_VEHICLES)
    {
        candidates.resize(GROUND_VEHICLES);
    }
    for (const Candidate& c : candidates)
    {
        const bool known = mMovers.count(c.mRoot->getID()) > 0;
        pressMover(mMovers[c.mRoot->getID()], known, *c.mRoot, now);
    }
    for (auto it = mMovers.begin(); it != mMovers.end();)
    {
        it = it->second.mFrame == mFrame ? std::next(it) : mMovers.erase(it);
    }
}

void IDWeatherTrail::pressMover(Mover& mover, bool known, LLViewerObject& root, F64 now)
{
    struct Prim
    {
        LLUUID mID;
        Volume mVolume;
        F32 mLand;
        F32 mUnder;
    };
    std::vector<Prim> prims;
    auto collect = [&prims](const LLViewerObject& prim)
    {
        const LLVector3& at = prim.getPositionAgent();
        LLMatrix4 m;
        m.initAll(prim.getScale() * 0.5f, prim.getRotationRegion(), at);
        Volume v;
        if (!volumeFrom(m, v) || tooWide(v) || invisible(prim))
        {
            return;
        }
        const std::optional<F32> land = landHeight(at);
        if (land)
        {
            prims.push_back({ prim.getID(), v, *land, v.mCentre.mV[VZ] - halfHeight(v) });
        }
    };
    collect(root);
    for (const LLPointer<LLViewerObject>& child : root.getChildren())
    {
        if (child.notNull() && !child->isAvatar() && !child->isDead())
        {
            collect(*child);
        }
    }

    const LLVector3& at = root.getPositionAgent();
    const LLVector2 at2(at.mV[VX], at.mV[VY]);
    const F32 dt = known ? (F32)(now - mover.mTime) : 0.f;
    const bool fresh = !known || !(dt >= 0.f && dt < 0.5f) || dist_vec(mover.mAt, at2) > MOVER_JUMP;
    mover.mAt = at2;
    mover.mTurned = root.getRotationRegion();
    mover.mFrame = mFrame;
    mover.mTime = now;
    std::unordered_map<LLUUID, IDSnowPrint> last;
    last.swap(mover.mLast);
    if (fresh)
    {
        last.clear();
    }
    if (prims.empty())
    {
        mover.mGrounded = false;
        return;
    }

    const Prim& lowest = *std::min_element(prims.begin(), prims.end(), [](const Prim& a, const Prim& b) { return a.mUnder < b.mUnder; });
    const F32 rel = lowest.mUnder - lowest.mLand;
    mover.mOver = fresh || !mover.mGrounded ? rel : llmin(mover.mOver + dt * 0.25f, rel);
    mover.mGrounded = true;
    for (const Prim& prim : prims)
    {
        IDSnowPrint print;
        if (!ovalPrint(prim.mVolume, prim.mLand + mover.mOver, OBJECT_DOWN, 0.f, OBJECT_PRESS, OBJECT_WIDEST, mFallen, print))
        {
            continue;
        }
        auto before = last.find(prim.mID);
        if (before != last.end())
        {
            const IDSnowPrint& was = before->second;
            const LLVector2 from(was.mV[0], was.mV[1]);
            const LLVector2 to(print.mV[0], print.mV[1]);
            const LLVector2 across(from.mV[VY] - to.mV[VY], to.mV[VX] - from.mV[VX]);
            const F32 across_len = across.length();
            IDSnowPrint join;
            if (across_len > 1e-3f &&
                dragJoin(from, to, llmin(reachAcross(was, across / across_len), reachAcross(print, across / across_len)),
                         llmin(was.mV[6], print.mV[6]), print.mV[4], mFallen, MOVER_JUMP, join))
            {
                mPressed.push_back(join);
            }
        }
        mover.mLast[prim.mID] = print;
        mPressed.push_back(print);
    }
}

void IDWeatherTrail::add()
{
    if (mPressed.empty())
    {
        return;
    }
    if (mRing.empty())
    {
        mRing.resize(MAX_PRINTS);
    }
    for (const IDSnowPrint& p : mPressed)
    {
        mRing[mTotal % MAX_PRINTS] = p;
        ++mTotal;
        mHeld = llmin(mHeld + 1, MAX_PRINTS);
    }
    mPressed.clear();
}
