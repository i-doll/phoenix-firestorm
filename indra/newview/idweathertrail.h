/**
 * @file idweathertrail.h
 * @brief <ID> Weather: the prints feet, bodies and moving objects press into the lying snow.
 *
 * Part of Five's custom Firestorm fork.
 */

#ifndef ID_WEATHERTRAIL_H
#define ID_WEATHERTRAIL_H

#include "llquaternion.h"
#include "lluuid.h"
#include "stdtypes.h"
#include "v2math.h"
#include "v3math.h"

#include <deque>
#include <optional>
#include <unordered_map>
#include <vector>

class LLViewerObject;
class LLVOAvatar;

// Agent x, y, heading, half length, z (sole or underside), fallen at press, weight 0..1, shape: 0 a sole,
// above 0 an oval's width over length, below 0 a drag's -(half width over half length).
struct IDSnowPrint
{
    F32 mV[8];
};

class IDWeatherTrail
{
public:
    static constexpr U32 MAX_PRINTS = 16384;
    static constexpr S32 FEET = 2;
    static constexpr S32 BODY = 17;
    static constexpr S32 JOINTS = 14;

    void press(F32 dt, bool on, F32 snowing);
    void clear();
    U32 epoch() const { return mEpoch; }
    U32 total() const { return mTotal; }
    U32 held() const { return mHeld; }
    const IDSnowPrint& print(U32 n) const { return mRing[n % MAX_PRINTS]; }
    F32 fallen() const { return mFallen; }
    LLVector3 centre() const;
    F32 reach() const;

    struct Foot
    {
        bool mActive = false;
        F64 mTime = 0.0;
        F32 mLow = 0.f;
        F32 mOver = 0.f;
        bool mGrounded = false;
        LLVector3 mAt;
        bool mPrinted = false;
        LLVector2 mPrintAt;
        F32 mPrintWeight = 0.f;
        bool mDragging = false;
    };

    struct PartTrail
    {
        bool mActive = false;
        bool mHasLast = false;
        LLVector2 mLast;
        F32 mLastWeight = 0.f;
        std::deque<std::pair<LLVector2, F32>> mRecent;

        void add(const IDSnowPrint& print, F32 spacing, std::vector<IDSnowPrint>& out);
    };

private:
    struct Body
    {
        bool mLookedUp = false;
        S32 mVolume[FEET + BODY];
        F64 mSeen = 0.0;
        U32 mFrame = 0;
        Foot mFeet[FEET];
        PartTrail mParts[BODY + JOINTS];
        std::optional<F32> mRideGround;
        F64 mRideGroundAt = -1.0;
    };

    struct Mover
    {
        LLVector2 mAt;
        LLQuaternion mTurned;
        U32 mFrame = 0;
        F64 mTime = 0.0;
        F32 mOver = 0.f;
        bool mGrounded = false;
        std::unordered_map<LLUUID, IDSnowPrint> mLast;
    };

    void forget();
    void pressAvatar(Body& body, LLVOAvatar& avatar, F64 now, bool riding);
    void pressObjects(const LLVector3& middle, F32 radius, F64 now);
    void pressMover(Mover& mover, bool known, LLViewerObject& root, F64 now);
    void add();

    std::vector<IDSnowPrint> mRing;
    std::vector<IDSnowPrint> mPressed;
    U32 mTotal = 0;
    U32 mHeld = 0;
    U32 mEpoch = 0;
    F32 mFallen = 0.f;
    U32 mFrame = 0;
    U64 mRegion = 0;
    U32 mGroundEpoch = 0;
    std::unordered_map<LLUUID, Body> mBodies;
    std::unordered_map<LLUUID, Mover> mMovers;
};

#endif // ID_WEATHERTRAIL_H
