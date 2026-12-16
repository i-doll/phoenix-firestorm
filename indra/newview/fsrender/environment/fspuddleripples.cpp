/**
 * @file fspuddleripples.cpp
 * @brief Weather: puddle trails, ripples on the rain's puddles where avatars step and objects pass
 *
 * $LicenseInfo:firstyear=2026&license=viewerlgpl$
 * Phoenix Firestorm Viewer Source Code
 * Copyright (C) 2026, The Phoenix Firestorm Project, Inc.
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

#include "fsrender/environment/fspuddleripples.h"
#include "fsrender/core/fsdrawutil.h" // fsDrawScreenTriangle

#include "fsavatarweather.h" // fs_weather_ray_hit
#include "fsshelter.h"
#include "fssnowtrails.h" // fs_avatar_ground
#include "fsweather.h"
#include "fsweathermath.h"
#include "llagent.h"
#include "llavatarjoint.h"
#include "llcharacter.h"
#include "llcontrol.h"
#include "llframetimer.h"
#include "llgl.h"
#include "llglslshader.h"
#include "llrender.h"
#include "llrendertarget.h"
#include "llshadermgr.h"
#include "llvertexbuffer.h"
#include "llviewercamera.h"
#include "llviewercontrol.h"
#include "llviewerobjectlist.h"
#include "llvoavatar.h"
#include "pipeline.h"

#include <algorithm>
#include <cmath>
#include <unordered_map>
#include <vector>

extern bool gCubeSnapshot;
extern bool gSnapshot;

namespace
{
    constexpr S32 RES = fsweather::PUDDLE_GRID_CELLS;
    constexpr F64 CELL = 0.05; // fsweather::PUDDLE_CELL_M, exact in F64 wherever the corner is worked out
    constexpr S32 MAX_SOURCES = 64; // FS_RIPPLE_MAX_SOURCES in fsWaterRippleSimF.glsl
    constexpr S32 MAX_OBJECT_SOURCES = 16;
    constexpr size_t MAX_AVATARS = 32;
    constexpr F32 RANGE_M = 15.f;

    // The open water's fixed step (fswaterripples.cpp): a slow frame runs at most MAX_STEPS and drops the rest
    constexpr F64 STEP = 1.0 / 60.0;
    constexpr S32 MAX_STEPS = 4;
    constexpr F64 GAP_SECONDS = 1.0;

    // A shallow puddle: slower and far more damped than open water (1.4 m/s, 0.6). A ring crosses a 1-2 m
    // puddle in 2-4 s and keeps 0.3 of its height a second, so a dip's rings, spread out and bounced off the
    // puddle's edge, are under a twentieth of their start by 2.5 s (and 0.3^6 when the maps go).
    constexpr F32 WAVE_SPEED = 0.5f;
    constexpr F32 DAMPING = 0.7f;

    // The open water's moving rule (fswaterripples.cpp MOVE_RATE); a dragged foot pushes half of it
    constexpr F32 MOVE_RATE = 0.03f;
    constexpr F32 DRAG_GAIN = 0.5f;

    // Moving objects (as the snow trails take them): faster than this, prims under PRIM_HALF_MAX half
    // size, their underside within PRINT_ALLOW_OBJECT of the linkset's lowest
    constexpr F32 OBJECT_SPEED = 0.2f;
    constexpr F32 PRIM_HALF_MAX = 2.f;

    constexpr F64 POSE_GAP_S = 0.5;    // longer without a pose: the feet start over
    constexpr F64 JUMP_METRES = 6.0;   // further between two frames is a jump, not a path
    constexpr F64 CARRY_METRES = 4.0;  // a foot moved further in a frame was carried (FootTracker's reset, fsweathermath.cpp)
    constexpr F64 TRACK_SECONDS = 2.0; // a track not seen for this long is forgotten
    constexpr F64 LOG_SECONDS = 5.0;
    constexpr F64 FAILED_RETRY_SECONDS = 30.0;
    constexpr S32 SHELTER_UNIT = 1; // after the previous state (0)
    constexpr GLfloat WALL_Z = -1e9f; // fsWaterRippleSimF.glsl: a wall's surface height

    LLGLSLShader sSimProgram; // fsWaterRippleSimF.glsl with FS_WATER_RIPPLE_PUDDLE

    // Two RGBA32F maps in turn (a holds the surface agent z, which 16 bit floats can't keep to the 1 cm
    // wall test). Never destroyed at exit: released with the GL buffers.
    LLRenderTarget* sMaps[2] = { nullptr, nullptr };
    S32 sCurrent = 0;
    bool sValid = false;  // the maps hold a state for the grid below
    S64 sOriginX = 0;     // grid corner, whole cells of global coordinates
    S64 sOriginY = 0;
    F64 sFailedAt = -1.0;

    F64 sLastTime = -1.0;
    F64 sLastStepTime = -1.0;
    F64 sAccum = 0.0;
    U32 sLastFrame = U32_MAX;
    F32 sLastSource = -1e9f; // when a source last touched a puddle
    bool sLoggedProgram = false;

    // The log line every LOG_SECONDS: the step with the most sources, and the steps run
    F64 sLogAt = -1.0;
    S32 sLogSteps = 0;
    S32 sLogPeak = 0;
    S32 sLogFeet = 0;
    S32 sLogObjects = 0;

    struct Source
    {
        LLVector3d mFrom;
        LLVector3d mTo;
        F32 mRadius;
        F32 mAmount; // metres added at the centre (negative pushes down)
        F32 mZ;      // underside, agent z
        F32 mAllow;  // how far above it a surface still takes it
        F64 mDist2;  // horizontal distance to the camera, squared
        bool mFoot;
    };
    // Gathered every frame, splatted at the next step (a frame faster than the step keeps them)
    std::vector<Source> sPending;

    struct Foot
    {
        fsweather::FootTracker mTracker;
        LLVector3d mDragFrom; // where the foot was at its landing or its last drag source
        F64 mDragTime = 0.0;
        LLVector3d mLast;     // where it was last frame
        bool mHasLast = false;
        bool mOpen = false;   // it landed in a puddle under the open sky (one ray per landing)
    };
    struct AvatarTrack
    {
        Foot mFeet[2]; // left, right
        F64 mSeen = -1e9;
        // the foot volumes by index, looked up again only when the avatar's volume array changes
        const void* mVolumes = nullptr;
        S32 mNumVolumes = -1;
        S32 mFootIndex[2] = { -1, -1 }; // left, right; -1 none
    };
    struct ObjectTrack
    {
        LLVector3d mLast;
        F64 mSeen = -1.0;
    };
    std::unordered_map<LLUUID, AvatarTrack> sAvatars;
    std::unordered_map<LLUUID, ObjectTrack> sObjects;

    // Weather active, puddles drawn (as fs_bind_rain_ground draws them), the option on, and a roof map
    bool running()
    {
        if (!FSWeather::instanceExists() || !FSShelterMap::instanceExists())
        {
            return false;
        }
        const FSWeather& weather = FSWeather::instance();
        return weather.active() && weather.groundActive() && weather.wetGround() && weather.puddles() && weather.puddleTrails() &&
               weather.puddleLevel() > 0.f && FSShelterMap::instance().target();
    }

    // The CPU twin of the shader's wall: puddleAt is 0.5 where the pattern (with its fine rim) is fs_puddle_th + 0.02
    bool inPuddle(const LLVector3& agent, const LLVector2& offset, F32 level)
    {
        const F32 gx = agent.mV[VX] + offset.mV[VX];
        const F32 gy = agent.mV[VY] + offset.mV[VY];
        const F32 pattern = fsweather::groundPattern(gx, gy) + fsweather::puddleEdge(gx, gy);
        return fsweather::puddleAt(pattern, level) > 0.5f;
    }

    // fswaterripples.cpp's moving push over dt
    F32 movePush(F32 radius, F32 speed, F32 dt)
    {
        const F32 size = llclamp(sqrtf(radius / 0.35f), 0.5f, 3.f);
        return -MOVE_RATE * speed * llclamp(speed / 1.5f, 0.3f, 4.f) * size * dt;
    }

    F64 horizDist2(const LLVector3d& a, const LLVector3d& b)
    {
        const F64 dx = a.mdV[VX] - b.mdV[VX];
        const F64 dy = a.mdV[VY] - b.mdV[VY];
        return dx * dx + dy * dy;
    }

    void addSource(std::vector<Source>& out, const LLVector3d& from, const LLVector3d& to, F32 radius, F32 amount, F32 z, F32 allow,
                   const LLVector3d& camera, bool foot)
    {
        if (amount == 0.f || !std::isfinite(amount) || !std::isfinite(z))
        {
            return;
        }
        out.push_back({ from, to, radius, amount, z, allow, horizDist2(to, camera), foot });
    }

    // The feet of the nearest MAX_AVATARS posed avatars standing within RANGE_M: a dip where a foot lands
    // in an open puddle, a push along a foot dragged 2 cm or more while down
    void gatherFeet(std::vector<Source>& out, const LLVector3& /*camera: the shared list measured from it*/, const LLVector3d& camera_global, F64 now, U32 frame,
                    const LLVector2& offset, F32 level)
    {
        // from the frame's shared list (FSWeather::nearbyAvatars), into a vector kept across frames (main thread only)
        static std::vector<std::pair<F32, LLVOAvatar*>> nearby;
        nearby.clear();
        for (const FSWeather::NearbyAvatar& nb : FSWeather::instance().nearbyAvatars())
        {
            LLVOAvatar* avatar = nb.avatar;
            if (avatar->isDead() || !avatar->mCollisionVolumes || avatar->isSitting() || avatar->mInAir)
            {
                continue;
            }
            if (nb.dist2 <= RANGE_M * RANGE_M)
            {
                nearby.emplace_back(nb.dist2, avatar);
            }
        }
        if (nearby.size() > MAX_AVATARS)
        {
            std::nth_element(nearby.begin(), nearby.begin() + MAX_AVATARS, nearby.end(),
                             [](const auto& a, const auto& b) { return a.first < b.first; });
            nearby.resize(MAX_AVATARS);
        }

        for (const auto& entry : nearby)
        {
            LLVOAvatar* avatar = entry.second;
            // Posed this frame and drawn as itself; the rest give nothing (their tracks age out)
            if (avatar->mFSPosedFrame != frame || avatar->isImpostor())
            {
                continue;
            }
            AvatarTrack& track = sAvatars[avatar->getID()];
            if (now - track.mSeen > POSE_GAP_S)
            {
                for (Foot& foot : track.mFeet)
                {
                    foot.mTracker.reset();
                    foot.mOpen = false;
                    foot.mHasLast = false;
                }
            }
            track.mSeen = now;

            if (track.mVolumes != avatar->mCollisionVolumes || track.mNumVolumes != avatar->mNumCollisionVolumes)
            {
                track.mVolumes = avatar->mCollisionVolumes;
                track.mNumVolumes = avatar->mNumCollisionVolumes;
                track.mFootIndex[0] = track.mFootIndex[1] = -1;
                for (S32 i = 0; i < avatar->mNumCollisionVolumes; ++i)
                {
                    const std::string& name = avatar->mCollisionVolumes[i].getName();
                    if (name == "L_FOOT")
                    {
                        track.mFootIndex[0] = i;
                    }
                    else if (name == "R_FOOT")
                    {
                        track.mFootIndex[1] = i;
                    }
                }
            }
            LLAvatarJointCollisionVolume* volumes[2] = {
                track.mFootIndex[0] >= 0 ? &avatar->mCollisionVolumes[track.mFootIndex[0]] : nullptr,
                track.mFootIndex[1] >= 0 ? &avatar->mCollisionVolumes[track.mFootIndex[1]] : nullptr };
            const F32 speed = avatar->getVelocity().length();
            for (int f = 0; f < 2; ++f)
            {
                if (!volumes[f])
                {
                    continue;
                }
                // The volume is the unit sphere under its joint's world matrix (fssnowtrails.cpp), x along the foot:
                // its half length, and the sole under its centre
                const LLMatrix4& m = volumes[f]->getWorldMatrix();
                const F32 zz = m.mMatrix[0][2] * m.mMatrix[0][2] + m.mMatrix[1][2] * m.mMatrix[1][2] + m.mMatrix[2][2] * m.mMatrix[2][2];
                F32 half_len = LLVector3(m.mMatrix[0]).length();
                if (!(half_len > 0.01f && half_len < 2.f))
                {
                    half_len = 0.13f;
                }
                const LLVector3 point(m.mMatrix[3][0], m.mMatrix[3][1], m.mMatrix[3][2] - sqrtf(zz));

                Foot& foot = track.mFeet[f];
                const bool was_down = foot.mTracker.down();
                const fsweather::PrintEvent event = foot.mTracker.advance(point, (F32)now);
                const bool down = foot.mTracker.down();
                // A landing; a press while already down is the tracker's drag, which the drag below covers
                const bool landing = event == fsweather::PRESS && !was_down;
                const LLVector3d point_global = gAgent.getPosGlobalFromAgent(point);
                // Carried further than the tracker's reset (a teleport, a sit and stand elsewhere): no drag across
                // the gap, and no puddle until it lands again
                const bool carried = foot.mHasLast && (point_global - foot.mLast).magVecSquared() > CARRY_METRES * CARRY_METRES;
                foot.mLast = point_global;
                foot.mHasLast = true;
                if (carried)
                {
                    foot.mDragFrom = point_global;
                    foot.mDragTime = now;
                    foot.mOpen = false;
                    continue;
                }
                if (landing)
                {
                    // Open sky over it, as the step sound tests: one ray per landing, past this avatar's attachments
                    foot.mOpen = false;
                    if (inPuddle(point, offset, level))
                    {
                        const LLVector3 from(point.mV[VX], point.mV[VY], fs_avatar_ground(avatar, point) + 0.1f);
                        foot.mOpen = !fs_weather_ray_hit(from, from + LLVector3(0.f, 0.f, FS_WEATHER_RAY_LENGTH_M), nullptr, avatar);
                    }
                }
                if (!down || landing)
                {
                    foot.mDragFrom = point_global;
                    foot.mDragTime = now;
                }
                const F32 moved = down && !landing ? (F32)sqrt(horizDist2(point_global, foot.mDragFrom)) : 0.f;
                const fsweather::FootSource kind = fsweather::footSourceKind(landing ? fsweather::PRESS : fsweather::NONE, moved);
                if (!foot.mOpen || kind == fsweather::FOOT_NONE)
                {
                    continue;
                }
                const F32 ground = fs_avatar_ground(avatar, point);
                if (kind == fsweather::FOOT_DIP)
                {
                    addSource(out, point_global, point_global, half_len, fsweather::puddleDip(2.f * half_len, speed), ground,
                              fsweather::PRINT_ALLOW_FOOT, camera_global, true);
                }
                else
                {
                    const F32 dt = (F32)llclamp(now - foot.mDragTime, 1.0 / 240.0, 0.25);
                    addSource(out, foot.mDragFrom, point_global, half_len, DRAG_GAIN * movePush(half_len, moved / dt, dt), ground,
                              fsweather::PRINT_ALLOW_FOOT, camera_global, true);
                    foot.mDragFrom = point_global;
                    foot.mDragTime = now;
                }
            }
        }
        for (auto it = sAvatars.begin(); it != sAvatars.end();)
        {
            it = now - it->second.mSeen > TRACK_SECONDS ? sAvatars.erase(it) : std::next(it);
        }
    }

    // The bottom prims of moving linksets within RANGE_M: a capsule along each one's path while it is over a
    // puddle, the nearest MAX_OBJECT_SOURCES
    void gatherObjects(std::vector<Source>& out, const LLVector3& camera, const LLVector3d& camera_global, F64 now,
                       const LLVector2& offset, F32 level)
    {
        struct Prim
        {
            LLViewerObject* mPrim;
            LLVector3 mCentre;
            F32 mRadius;
            F32 mUnderside;
        };
        static std::vector<Prim> prims;
        static std::vector<Source> found;
        found.clear();
        for (const LLPointer<LLViewerObject>& ptr : gObjectList.getActiveObjects())
        {
            LLViewerObject* root = ptr.get();
            if (!root || root->isDead() || root->isAvatar() || root->getParent() || root->isAttachment() || root->isAnimatedObject() ||
                root->mDrawable.isNull() || !root->getRegion())
            {
                continue;
            }
            const F32 speed = root->getVelocity().length();
            if (!(speed > OBJECT_SPEED) || dist_vec_squared(root->getPositionAgent(), camera) > RANGE_M * RANGE_M)
            {
                continue;
            }
            prims.clear();
            F32 lowest = F32_MAX;
            auto consider = [&](LLViewerObject* prim)
            {
                const LLVector3& scale = prim->getScale();
                if (!(0.5f * llmax(scale.mV[VX], scale.mV[VY], scale.mV[VZ]) < PRIM_HALF_MAX))
                {
                    return;
                }
                // The box's level half extents and its depth under its centre
                const LLQuaternion rot = prim->getRenderRotation();
                const LLVector3 axes[3] = { LLVector3::x_axis * rot * (0.5f * scale.mV[VX]), LLVector3::y_axis * rot * (0.5f * scale.mV[VY]),
                                            LLVector3::z_axis * rot * (0.5f * scale.mV[VZ]) };
                F32 ex = 0.f, ey = 0.f, ez = 0.f;
                for (const LLVector3& a : axes)
                {
                    ex += fabsf(a.mV[VX]);
                    ey += fabsf(a.mV[VY]);
                    ez += fabsf(a.mV[VZ]);
                }
                const LLVector3 centre = prim->getRenderPosition();
                prims.push_back({ prim, centre, llmax(llmin(ex, ey), 0.05f), centre.mV[VZ] - ez });
                lowest = llmin(lowest, prims.back().mUnderside);
            };
            consider(root);
            for (const LLPointer<LLViewerObject>& child : root->getChildren())
            {
                // Seated riders are left out of the prims but not the linkset: they must still make a wake (no
                // "avatar standing on it" filter); platforms are kept out by the half-size cap
                if (child.notNull() && !child->isAvatar() && !child->isDead())
                {
                    consider(child.get());
                }
            }
            for (const Prim& p : prims)
            {
                if (!std::isfinite(p.mUnderside) || p.mUnderside - lowest > fsweather::PRINT_ALLOW_OBJECT)
                {
                    continue; // above the runners
                }
                const LLVector3d pos = gAgent.getPosGlobalFromAgent(p.mCentre);
                ObjectTrack& track = sObjects[p.mPrim->getID()];
                const bool fresh = track.mSeen < 0.0;
                LLVector3d from = fresh ? pos : track.mLast;
                if (horizDist2(pos, from) > JUMP_METRES * JUMP_METRES)
                {
                    from = pos;
                }
                const F32 dt = fresh ? 0.f : (F32)llclamp(now - track.mSeen, 0.0, 0.25);
                track.mLast = pos;
                track.mSeen = now;
                if (dt > 0.f && inPuddle(p.mCentre, offset, level))
                {
                    addSource(found, from, pos, p.mRadius, movePush(p.mRadius, speed, dt), p.mUnderside, fsweather::PRINT_ALLOW_OBJECT,
                              camera_global, false);
                }
            }
        }
        if (found.size() > (size_t)MAX_OBJECT_SOURCES)
        {
            std::nth_element(found.begin(), found.begin() + MAX_OBJECT_SOURCES, found.end(),
                             [](const Source& a, const Source& b) { return a.mDist2 < b.mDist2; });
            found.resize(MAX_OBJECT_SOURCES);
        }
        out.insert(out.end(), found.begin(), found.end());
        for (auto it = sObjects.begin(); it != sObjects.end();)
        {
            it = now - it->second.mSeen > TRACK_SECONDS ? sObjects.erase(it) : std::next(it);
        }
    }

    LLRenderTarget& mapAt(S32 i)
    {
        if (!sMaps[i])
        {
            sMaps[i] = new LLRenderTarget();
        }
        return *sMaps[i];
    }

    bool mapsComplete()
    {
        return sMaps[0] && sMaps[1] && sMaps[0]->isComplete() && sMaps[1]->isComplete();
    }

    void releaseMaps()
    {
        bool had = false;
        for (LLRenderTarget* target : sMaps)
        {
            if (target)
            {
                had = had || target->isComplete();
                target->release();
            }
        }
        if (had)
        {
            LL_DEBUGS("Render") << "puddle ripples: maps released" << LL_ENDL;
        }
        sValid = false;
        sLastStepTime = -1.0;
        sLogAt = -1.0;
    }

    // Anything a release() would free or reset: maps, queued sources, trackers, a clock or a failed allocation
    bool held()
    {
        for (LLRenderTarget* target : sMaps)
        {
            if (target && target->isComplete())
            {
                return true;
            }
        }
        return !sPending.empty() || !sAvatars.empty() || !sObjects.empty() || sLastTime >= 0.0 || sFailedAt >= 0.0;
    }

    // No surface anywhere until a step has worked it out, so no neighbour reads a fake one
    void clearMaps()
    {
        LLGLDisable scissor(GL_SCISSOR_TEST);
        gGL.setColorMask(true, true);
        const GLfloat wall[4] = { 0.f, 0.f, 0.f, WALL_Z };
        for (LLRenderTarget* target : sMaps)
        {
            target->bindTarget();
            glClearBufferfv(GL_COLOR, 0, wall);
            target->flush();
        }
        sCurrent = 0;
    }

    bool ensureMaps(F64 now)
    {
        if (mapsComplete())
        {
            return true;
        }
        if (sFailedAt >= 0.0 && now - sFailedAt < FAILED_RETRY_SECONDS)
        {
            return false;
        }
        releaseMaps();
        if (!mapAt(0).allocate(RES, RES, GL_RGBA32F, false) || !mapAt(1).allocate(RES, RES, GL_RGBA32F, false))
        {
            LL_WARNS("Render") << "puddle ripples: a " << RES << "x" << RES << " grid could not be allocated" << LL_ENDL;
            releaseMaps();
            sFailedAt = now;
            return false;
        }
        LL_DEBUGS("Render") << "puddle ripples: maps allocated" << LL_ENDL;
        sFailedAt = -1.0;
        sValid = false; // cleared before use
        return true;
    }

    // Runs 'steps' steps: the shift and the sources go into the first. False without the roof map bound.
    bool simulate(LLVertexBuffer* screen_triangle, S32 steps, S32 shift_x, S32 shift_y, const std::vector<Source>& sources,
                  F32 level, const LLVector2& offset)
    {
        static LLStaticHashedString s_prev("fs_ripple_prev");
        static LLStaticHashedString s_shift("fs_ripple_shift");
        static LLStaticHashedString s_sim("fs_ripple_sim");
        static LLStaticHashedString s_cell("fs_ripple_cell");
        static LLStaticHashedString s_count("fs_ripple_count");
        static LLStaticHashedString s_seg("fs_ripple_seg");
        static LLStaticHashedString s_src("fs_ripple_src");
        static LLStaticHashedString s_src_z("fs_ripple_src_z");
        static LLStaticHashedString s_wind("fs_ripple_wind");
        static LLStaticHashedString s_wind_o1("fs_ripple_wind_o1");
        static LLStaticHashedString s_wind_o2("fs_ripple_wind_o2");
        static LLStaticHashedString s_wind_s("fs_ripple_wind_s");
        static LLStaticHashedString s_puddle_o("fs_puddle_o");
        static LLStaticHashedString s_puddle_g("fs_puddle_g");
        static LLStaticHashedString s_puddle_th("fs_puddle_th");

        // As fswaterripples.cpp: (speed * step / cell)^2, and the amplitude keeps (1 - damping) a second
        const F64 courant = llmin((F64)WAVE_SPEED * STEP / CELL, 0.67);
        const F32 k = (F32)(courant * courant);
        const F32 keep = (F32)pow(1.0 - (F64)DAMPING, 2.0 * STEP);

        // Sources in cells of the grid as it is after this frame's shift
        GLfloat seg[MAX_SOURCES * 4];
        GLfloat src[MAX_SOURCES * 4];
        GLfloat src_z[MAX_SOURCES * 2];
        const S32 count = llmin((S32)sources.size(), MAX_SOURCES);
        for (S32 i = 0; i < count; ++i)
        {
            const Source& source = sources[i];
            const GLfloat from_x = (GLfloat)(source.mFrom.mdV[VX] / CELL - (F64)sOriginX);
            const GLfloat from_y = (GLfloat)(source.mFrom.mdV[VY] / CELL - (F64)sOriginY);
            const GLfloat axis_x = (GLfloat)(source.mTo.mdV[VX] / CELL - (F64)sOriginX) - from_x;
            const GLfloat axis_y = (GLfloat)(source.mTo.mdV[VY] / CELL - (F64)sOriginY) - from_y;
            const GLfloat radius = (GLfloat)llmax((F64)source.mRadius / CELL, 1.5);
            seg[i * 4 + 0] = from_x;
            seg[i * 4 + 1] = from_y;
            seg[i * 4 + 2] = axis_x;
            seg[i * 4 + 3] = axis_y;
            src[i * 4 + 0] = radius;
            src[i * 4 + 1] = (GLfloat)llclamp(source.mAmount, -0.5f, 0.5f);
            src[i * 4 + 2] = 1.f / llmax(axis_x * axis_x + axis_y * axis_y, 1e-4f);
            src[i * 4 + 3] = 1.f / (radius * radius);
            src_z[i * 2 + 0] = source.mZ;
            src_z[i * 2 + 1] = source.mAllow;
        }

        const LLVector3 corner = gAgent.getPosAgentFromGlobal(LLVector3d((F64)sOriginX * CELL, (F64)sOriginY * CELL, 0.0));
        const GLfloat zero[4] = { 0.f, 0.f, 0.f, 0.f };

        gGL.flush();
        LLGLDepthTest depth(GL_FALSE, GL_FALSE);
        LLGLDisable blend(GL_BLEND);
        LLGLDisable cull(GL_CULL_FACE);
        LLGLDisable scissor(GL_SCISSOR_TEST);
        gGL.setColorMask(true, true);

        sSimProgram.bind();
        if (!FSShelterMap::instance().bindUniforms(sSimProgram, SHELTER_UNIT))
        {
            sSimProgram.unbind();
            return false;
        }
        sSimProgram.uniform1i(s_prev, 0);
        sSimProgram.uniform4f(s_sim, k, keep, 0.f, 0.f); // no foam
        sSimProgram.uniform2f(s_cell, (F32)CELL, (F32)RES);
        sSimProgram.uniform4fv(s_wind, 1, zero); // no wind
        sSimProgram.uniform4fv(s_wind_o1, 1, zero);
        sSimProgram.uniform4fv(s_wind_o2, 1, zero);
        sSimProgram.uniform3fv(s_wind_s, 1, zero);
        sSimProgram.uniform3f(s_puddle_o, corner.mV[VX], corner.mV[VY], (F32)CELL);
        sSimProgram.uniform2f(s_puddle_g, corner.mV[VX] + offset.mV[VX], corner.mV[VY] + offset.mV[VY]);
        sSimProgram.uniform1f(s_puddle_th, fsweather::puddleThreshold(level));
        if (count > 0)
        {
            sSimProgram.uniform4fv(s_seg, count, seg);
            sSimProgram.uniform4fv(s_src, count, src);
            sSimProgram.uniform2fv(s_src_z, count, src_z);
        }
        for (S32 step = 0; step < steps; ++step)
        {
            LLRenderTarget& read = *sMaps[sCurrent];
            LLRenderTarget& write = *sMaps[1 - sCurrent];
            write.bindTarget();
            read.bindTexture(0, 0, LLTexUnit::TFO_POINT); // texelFetch
            sSimProgram.uniform2f(s_shift, step == 0 ? (F32)shift_x : 0.f, step == 0 ? (F32)shift_y : 0.f);
            sSimProgram.uniform1i(s_count, step == 0 ? count : 0);
            fsDrawScreenTriangle(screen_triangle);
            write.flush();
            sCurrent = 1 - sCurrent;
        }
        gGL.getTexUnit(SHELTER_UNIT)->unbind(LLTexUnit::TT_TEXTURE);
        gGL.getTexUnit(0)->unbind(LLTexUnit::TT_TEXTURE);
        sSimProgram.unbind();
        return true;
    }
}

bool FSPuddleRipples::wanted()
{
    static LLCachedControl<bool> trails(gSavedSettings, "FSWeatherPuddleTrails", true);
    return FSWeather::instance().loaded() && trails;
}

void FSPuddleRipples::loadShaders(S32 shader_level)
{
    sSimProgram.unload();
    sLoggedProgram = false; // logged again for the new build
    // fsShelterF.glsl exists only in class3
    if (!wanted() || shader_level < 3)
    {
        release();
        return;
    }

    sSimProgram.mName = "FS Puddle Ripples Simulation";
    sSimProgram.mShaderFiles.clear();
    sSimProgram.clearPermutations();
    sSimProgram.mShaderFiles.push_back(std::make_pair("deferred/postDeferredNoTCV.glsl", GL_VERTEX_SHADER));
    sSimProgram.mShaderFiles.push_back(std::make_pair("environment/fsWaterRippleSimF.glsl", GL_FRAGMENT_SHADER));
    sSimProgram.mShaderFiles.push_back(std::make_pair("deferred/fsShelterF.glsl", GL_FRAGMENT_SHADER));
    sSimProgram.mShaderFiles.push_back(std::make_pair("environment/fsRainNoiseF.glsl", GL_FRAGMENT_SHADER));
    sSimProgram.addPermutation("FS_WATER_RIPPLE_PUDDLE", "1");
    sSimProgram.mShaderLevel = shader_level;
    if (!sSimProgram.createShader())
    {
        LL_WARNS("ShaderLoading") << "FS Puddle Ripples Simulation failed to build, the puddles stay still" << LL_ENDL;
        sSimProgram.unload();
    }
}

void FSPuddleRipples::update(LLVertexBuffer* screen_triangle)
{
    // Main view only, once a frame
    if (gCubeSnapshot || LLPipeline::sRenderingHUDs || LLPipeline::sReflectionRender || !screen_triangle)
    {
        return;
    }
    const U32 frame = LLFrameTimer::getFrameCount();
    if (frame == sLastFrame)
    {
        return;
    }
    sLastFrame = frame;

    const bool on = running();
    if (on && !sLoggedProgram)
    {
        sLoggedProgram = true;
        LL_INFOS("Render") << "puddle ripples: simulation program " << (sSimProgram.isComplete() ? "complete" : "NOT complete") << LL_ENDL;
    }
    if (!on || !sSimProgram.isComplete() || !gAgent.getRegion())
    {
        if (held())
        {
            release(); // at once: weather, puddles or the option off, the puddles dried up, no roof map
        }
        return;
    }
    const F64 now = LLFrameTimer::getElapsedSeconds();
    if (gSnapshot)
    {
        sLastTime = now; // frozen for every tile; the time is not owed afterwards
        return;
    }

    LL_PROFILE_ZONE_SCOPED_CATEGORY_DISPLAY;

    const FSWeather& weather = FSWeather::instance();
    const F32 level = weather.puddleLevel();
    const LLVector2 offset = weather.rainOffset();
    const LLVector3 camera = LLViewerCamera::getInstance()->getOrigin();
    const LLVector3d camera_global = gAgent.getPosGlobalFromAgent(camera);
    const size_t before = sPending.size();
    gatherFeet(sPending, camera, camera_global, now, frame, offset, level);
    gatherObjects(sPending, camera, camera_global, now, offset, level);
    if (sPending.size() > before)
    {
        sLastSource = (F32)now;
    }
    // Nobody in a puddle for 6 s: the rings are gone, and so are the maps (the tracks stay)
    if (!fsweather::keepMaps(true, (F32)now, sLastSource))
    {
        releaseMaps();
        sPending.clear();
        sLastTime = now;
        return;
    }
    if (!ensureMaps(now))
    {
        sPending.clear();
        return;
    }

    // Time owed, in whole steps
    const F64 elapsed = sLastTime < 0.0 ? 0.0 : now - sLastTime;
    sLastTime = now;
    if (sLastStepTime < 0.0 || now - sLastStepTime > GAP_SECONDS)
    {
        sAccum = STEP;
    }
    else
    {
        sAccum += llclamp(elapsed, 0.0, 0.25);
    }
    S32 steps = (S32)(sAccum / STEP);
    if (steps > MAX_STEPS)
    {
        steps = MAX_STEPS;
        sAccum = 0.0;
    }
    else
    {
        sAccum -= steps * STEP;
    }
    if (steps <= 0 && sValid)
    {
        return; // faster than the step: the sources wait for the next one
    }

    // The grid follows the camera in whole cells of global coordinates, so the ripples stay put
    const S64 origin_x = fsweather::gridCorner(camera_global.mdV[VX], CELL, RES);
    const S64 origin_y = fsweather::gridCorner(camera_global.mdV[VY], CELL, RES);
    fsweather::GridShift shift = { 0, 0, true };
    if (sValid)
    {
        shift = fsweather::gridShift(sOriginX, sOriginY, origin_x, origin_y, RES);
        if (shift.restart)
        {
            // A jump (teleport): flat at the new place, and no tracks that drag across the gap
            sAvatars.clear();
            sObjects.clear();
        }
    }
    if (shift.restart)
    {
        clearMaps();
        shift.x = 0;
        shift.y = 0;
        sValid = true;
    }
    if (steps <= 0)
    {
        sOriginX = origin_x; // cleared above: nothing to shift
        sOriginY = origin_y;
        return;
    }
    sLastStepTime = now;

    // The nearest MAX_SOURCES, feet first
    std::sort(sPending.begin(), sPending.end(),
              [](const Source& a, const Source& b) { return a.mFoot != b.mFoot ? a.mFoot : a.mDist2 < b.mDist2; });
    if (sPending.size() > (size_t)MAX_SOURCES)
    {
        sPending.resize(MAX_SOURCES);
    }

    // simulate works in the new grid's cells; the origin is kept only once the shift is applied
    const S64 old_x = sOriginX;
    const S64 old_y = sOriginY;
    sOriginX = origin_x;
    sOriginY = origin_y;
    LL_PROFILE_GPU_ZONE("puddle ripples sim");
    if (!simulate(screen_triangle, steps, shift.x, shift.y, sPending, level, offset))
    {
        sOriginX = old_x; // the shift was not applied: the next step shifts from the old corner
        sOriginY = old_y;
        return; // no roof map unit: the sources wait
    }

    const S32 count = (S32)sPending.size();
    const S32 feet = (S32)std::count_if(sPending.begin(), sPending.end(), [](const Source& s) { return s.mFoot; });
    sPending.clear();
    if (sLogAt < 0.0)
    {
        sLogAt = now;
    }
    sLogSteps += steps;
    if (count > sLogPeak)
    {
        sLogPeak = count;
        sLogFeet = feet;
        sLogObjects = count - feet;
    }
    if (now - sLogAt >= LOG_SECONDS)
    {
        // The step with the most sources since the last line, and the steps run
        LL_DEBUGS("Render") << "puddle ripples: " << sLogPeak << " sources (" << sLogFeet << " feet, " << sLogObjects << " objects), "
                            << sLogSteps << " steps" << LL_ENDL;
        sLogAt = now;
        sLogSteps = 0;
        sLogPeak = 0;
        sLogFeet = 0;
        sLogObjects = 0;
    }
}

LLRenderTarget* FSPuddleRipples::map()
{
    return sValid && mapsComplete() ? sMaps[sCurrent] : nullptr;
}

void FSPuddleRipples::bind(LLGLSLShader& shader, S32 unit)
{
    static LLStaticHashedString s_map("fs_puddle_ripple_map");
    static LLStaticHashedString s_rect("fs_puddle_ripple_rect");
    LLRenderTarget* target = map();
    const bool unit_ok = unit >= 0 && unit < llmin(gGLManager.mNumTextureImageUnits, (S32)LL_NUM_TEXTURE_LAYERS);
    if (!target || !unit_ok)
    {
        // The sampler names a 2D unit of the program, never one of another type
        shader.uniform1i(s_map, llmax(shader.getTextureChannel(LLShaderMgr::DEFERRED_DEPTH), 0));
        shader.uniform4f(s_rect, 0.f, 0.f, 0.f, 0.f);
        return;
    }
    target->bindTexture(0, unit, LLTexUnit::TFO_BILINEAR);
    shader.uniform1i(s_map, unit);
    const LLVector3 corner = gAgent.getPosAgentFromGlobal(LLVector3d((F64)sOriginX * CELL, (F64)sOriginY * CELL, 0.0));
    shader.uniform4f(s_rect, corner.mV[VX], corner.mV[VY], (F32)(CELL * RES), 1.f);
}

void FSPuddleRipples::release()
{
    releaseMaps();
    sPending.clear();
    sAvatars.clear();
    sObjects.clear();
    sAccum = 0.0;
    sLastTime = -1.0;
    sFailedAt = -1.0;
    sLastSource = -1e9f;
    sLogSteps = 0;
    sLogPeak = 0;
    sLogFeet = 0;
    sLogObjects = 0;
}
