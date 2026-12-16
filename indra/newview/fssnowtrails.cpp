/**
 * @file fssnowtrails.cpp
 * @brief Weather: snow trails, the footprints and tracks pressed into the lying snow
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

#include "fssnowtrails.h"

#include "fsshelter.h"
#include "fssnowmemory.h"
#include "fsweather.h"
#include "llagent.h"
#include "llavatarjoint.h"
#include "lldrawable.h"
#include "llframetimer.h"
#include "llgl.h"
#include "llglheaders.h"
#include "llglslshader.h"
#include "llglstates.h"
#include "llgltfmaterial.h" // <ID/>
#include "llrender.h"
#include "lltextureentry.h" // <ID/>
#include "llviewercamera.h"
#include "llviewercontrol.h"
#include "llviewerobjectlist.h"
#include "llviewerregion.h"
#include "llviewershadermgr.h"
#include "llvoavatar.h"
#include "llvovolume.h"
#include "llworld.h"
#include "pipeline.h"

#include <algorithm>
#include <cmath>
#include <cstring> // std::memcmp
#include <set>
#include <vector>

extern bool gCubeSnapshot;

namespace
{
    constexpr F32 AVATAR_RANGE_M = 30.f; // at least; a longer FSWeatherSnowTrailRange reaches further
    constexpr size_t MAX_AVATARS = 32;
    constexpr F32 BODY_STEP_M = 0.08f;
    constexpr F32 OBJECT_STEP_M = 0.15f;
    constexpr F32 DRAG_STEP_M = 0.04f;
    constexpr int MAX_DRAG_PRINTS = 10; // per foot and frame
    constexpr F32 STRIDE_SIDE_M = 0.1f;
    constexpr F32 POSE_GAP_S = 0.5f;      // longer without a pose: the feet start over, root strides take over
    constexpr int MAX_OBJECT_PRINTS = 64; // per frame, all objects together
    constexpr F32 RIDDEN_MOVING = 0.05f;  // m/s: a sat-on linkset at rest presses nothing
    constexpr F32 SEAT_FOOT_STEP_M = 0.08f;   // a seated avatar's foot: a print every this much it is carried
    constexpr int MAX_SEAT_FOOT_PRINTS = 4;   // per foot and frame
    constexpr F32 SEAT_FOOT_JUMP_M = 1.5f;    // carried further in a frame: a jump, not filled
    constexpr int MAX_OBJECT_FILL = 4;        // prints filling one prim's path in a frame
    constexpr F32 OBJECT_JUMP_M = 2.f;        // a prim moved further in a frame: a jump, not filled
    constexpr F32 UPKEEP_S = 1.f;
    // The snow filling the prints counts as a change at most this often: a print fills over minutes, so the maps see
    // no step, and standing still while it snows no longer walks every print each frame
    constexpr F32 FILL_REDRAW_S = 0.2f;
    // Prints farther than this from the camera are forgotten at the upkeep (the trail map shows 15 m; avatars print up to
    // 30 m away, so walking back over a trail within this finds it still there)
    constexpr F32 PRINT_KEEP_RADIUS_M = 90.f;

    // The trail map: 2 cm texels (it was 3 cm), so a print's 4 cm wall spans two texels and more and its diagonal edges
    // stay smooth; the same 30.72 m square. RGBA16F: 18 MB (it was 8 MB).
    constexpr S32 TRAIL_RES = 1536;     // texels across
    constexpr F64 TRAIL_TEXEL = 0.02;   // metres
    // The rim's lumps (fsSnowTrailF.glsl) repeat every 2048 cells of 0.12 m: the corner's global position is passed
    // modulo this, so the float stays small and the lumps stay put on the ground
    constexpr F64 TRAIL_NOISE_PERIOD_M = 245.76;
    constexpr F32 TRAIL_FADE_START = 13.f; // metres from the camera, horizontally
    constexpr F32 TRAIL_FADE_END = 15.f;   // inside the square's half side (15.36 m)
    constexpr F32 TRAIL_REF_STEP_M = 4.f;  // the b channel's reference height moves in these steps
    constexpr F32 TRAIL_NO_LEVEL = -60000.f; // the b channel where no print lies (a 16 bit float holds it)
    // The far level (fssnowtrails.h): FAR_RES texels across, its corner snapping every FAR_SNAP of them, so the
    // range plus half a snap always fits inside its half side. Its texels are 2 x range / (FAR_RES - FAR_SNAP).
    constexpr S32 FAR_RES = 2048;
    constexpr S64 FAR_SNAP = 64;
    constexpr F64 FAR_REBUILD_S = 0.25; // the prints' changes redraw it at most this often
    constexpr F32 RANGE_MIN_M = TRAIL_FADE_END;
    constexpr F32 RANGE_MAX_M = 128.f;
    constexpr F32 FAR_PRINT_MARGIN_M = 1.f; // a print's centre this far outside its square still reaches into it
    // 65536 texels, the least GL_MAX_TEXTURE_BUFFER_SIZE allowed
    // shortcut: past it the rest are dropped in region order, not by distance; sort by distance if crowds fill it
    constexpr size_t MAX_TRAIL_PRINTS = 32768;

    // FSWeatherSnowLightMelt (FSSnowTrails::updateLightMelts, fsSnowTrailF.glsl)
    constexpr F32 LIGHT_SCAN_S = 0.5f;
    constexpr F32 LIGHT_MELT_FULL_RADIUS_M = 10.f;   // a light reaching this far counts in full
    constexpr F32 LIGHT_MELT_MIN_POWER = 0.15f;      // dimmer melts nothing
    constexpr F32 LIGHT_MELT_MAX_DEPTH = 0.3f;       // the brightest light's bowl: this share of a full print's depth
    constexpr F32 LIGHT_MELT_REACH_BASE_M = 0.4f;    // how high over the snow a light still melts it: base plus
    constexpr F32 LIGHT_MELT_REACH_PER_POWER_M = 1.6f; // this times the brightness (up to 2 m)
    constexpr F32 LIGHT_MELT_SPREAD_M = 0.3f;        // the bowl's radius: this plus the next times the light's height,
    constexpr F32 LIGHT_MELT_SPREAD_PER_M = 0.35f;   // twins of FS_TRAIL_MELT_SPREAD(_PER_M) in fsSnowTrailF.glsl
    constexpr F32 LIGHT_MELT_STILL_M = 0.1f;         // moved further between scans: moving
    constexpr U8 LIGHT_MELT_STILL_SCANS = 2;         // scans at rest before it melts
    constexpr F32 LIGHT_MELT_POWER_STEP = 0.1f;      // a brightness change this large stamps again
    constexpr F32 LIGHT_MELT_RESTAMP_STRENGTH = 0.75f; // new snow filled the bowl to this strength: stamped again
    constexpr U32 LIGHT_MELT_FORGET_SCANS = 20;      // not found for 10 s: forgotten

    const char* const BODY_VOLUMES[] = { "PELVIS", "BELLY", "CHEST", "L_UPPER_LEG", "R_UPPER_LEG", "L_LOWER_LEG", "R_LOWER_LEG",
                                         "L_UPPER_ARM", "R_UPPER_ARM", "L_LOWER_ARM", "R_LOWER_ARM", "L_HAND", "R_HAND", "HEAD",
                                         "UPPER_BACK", "LOWER_BACK" };

    // An ellipsoid's (or a box's) shadow seen from above: centre, the oval along its longest level
    // axis, and its lowest point. axes are the half axes in agent space.
    struct Shape
    {
        LLVector3 mCentre;
        F32 mHeading = 0.f;
        F32 mHalfLen = 0.f;
        F32 mWidthRatio = 1.f;
        F32 mUnderside = 0.f;
    };

    Shape shape_from_axes(const LLVector3& centre, const LLVector3 axes[3], bool box)
    {
        // The shadow of {A u : |u| <= 1} is the ellipse with matrix A A^T (its level part)
        F32 sxx = 0.f, syy = 0.f, sxy = 0.f, zz = 0.f, zabs = 0.f;
        for (int i = 0; i < 3; ++i)
        {
            const LLVector3& a = axes[i];
            sxx += a.mV[VX] * a.mV[VX];
            syy += a.mV[VY] * a.mV[VY];
            sxy += a.mV[VX] * a.mV[VY];
            zz += a.mV[VZ] * a.mV[VZ];
            zabs += fabsf(a.mV[VZ]);
        }
        const F32 mean = 0.5f * (sxx + syy);
        const F32 half_diff = 0.5f * (sxx - syy);
        const F32 r = sqrtf(half_diff * half_diff + sxy * sxy);
        Shape s;
        s.mCentre = centre;
        s.mHeading = 0.5f * atan2f(2.f * sxy, sxx - syy);
        s.mHalfLen = sqrtf(mean + r);
        s.mWidthRatio = s.mHalfLen > 1e-4f ? sqrtf(llmax(mean - r, 0.f)) / s.mHalfLen : 1.f;
        s.mUnderside = centre.mV[VZ] - (box ? zabs : sqrtf(zz));
        return s;
    }

    // A collision volume is the unit sphere under its joint's world matrix (inherited scale included)
    void volume_axes(LLAvatarJointCollisionVolume& volume, LLVector3& centre, LLVector3 axes[3])
    {
        const LLMatrix4& m = volume.getWorldMatrix();
        for (int i = 0; i < 3; ++i)
        {
            axes[i] = LLVector3(m.mMatrix[i]);
        }
        centre = LLVector3(m.mMatrix[3]);
    }

    // <ID> A prim with every face fully transparent (a vehicle's physics or bounding prim) leaves no print and isn't the
    // linkset's lowest point
    constexpr F32 INVISIBLE_ALPHA = 0.02f;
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
    // </ID>

    F32 heading_of(const LLQuaternion& rot)
    {
        const LLVector3 fwd = LLVector3::x_axis * rot;
        return atan2f(fwd.mV[VY], fwd.mV[VX]);
    }

    // Sole size from the foot volume (local x along the foot, y across it)
    void sole_size(LLAvatarJointCollisionVolume* foot, F32& half_len, F32& width_ratio)
    {
        half_len = 0.13f;
        width_ratio = 0.05f / 0.13f;
        if (foot)
        {
            LLVector3 centre, axes[3];
            volume_axes(*foot, centre, axes);
            const F32 len = axes[0].length();
            const F32 width = axes[1].length();
            if (len > 0.01f && len < 2.f && width > 0.f)
            {
                half_len = len;
                width_ratio = llmin(width / len, 1.f);
            }
        }
    }
}

namespace
{
    // the server's foot plane at an agent space point, while the avatar stands on it
    bool foot_plane_at(LLVOAvatar* avatar, const LLVector3& at_agent, F32& z)
    {
        LLViewerRegion* region = avatar->getRegion();
        if (!region || avatar->isSitting() || avatar->mInAir)
        {
            return false;
        }
        const LLVector3 r = region->getPosRegionFromAgent(at_agent);
        F32 rz = 0.f;
        if (!fsweather::footPlaneHeight(avatar->mFootPlane.mV, r.mV[VX], r.mV[VY], rz))
        {
            return false;
        }
        z = at_agent.mV[VZ] + (rz - r.mV[VZ]); // the same offset in agent z as in region z
        return true;
    }
}

F32 fs_avatar_ground(LLVOAvatar* avatar, const LLVector3& at_agent)
{
    F32 z = 0.f;
    return foot_plane_at(avatar, at_agent, z) ? z : avatar->getPositionAgent().mV[VZ] - avatar->getPelvisToFoot();
}

F32 FSSnowTrails::range()
{
    static LLCachedControl<F32> setting(gSavedSettings, "FSWeatherSnowTrailRange", RANGE_MIN_M);
    const F32 r = setting;
    return std::isfinite(r) ? llclamp(r, RANGE_MIN_M, RANGE_MAX_M) : RANGE_MIN_M;
}

F32 FSSnowTrails::fallen(U64 region) const
{
    const auto it = mFallen.find(region);
    return it != mFallen.end() ? it->second : 0.f;
}

void FSSnowTrails::resetTrackers()
{
    mAvatars.clear();
    mObjects.clear();
    mLightMelts.clear();
}

void FSSnowTrails::updateLightMelts(F32 dt)
{
    static LLCachedControl<bool> melt_on(gSavedSettings, "FSWeatherSnowLightMelt", true);
    if (!melt_on)
    {
        // the bowls already stamped stay until new snow fills them, like footprints
        mLightMelts.clear();
        return;
    }
    mLightScanTimer += dt > 0.f ? dt : 0.f;
    if (mLightScanTimer < LIGHT_SCAN_S)
    {
        return;
    }
    mLightScanTimer = 0.f;
    ++mLightScanSerial;

    const LLVector3 camera = LLViewerCamera::getInstance()->getOrigin();
    const F32 reach = llmax(AVATAR_RANGE_M, range() + 2.f);
    for (LLDrawable* drawable : gPipeline.getLights())
    {
        if (!drawable || drawable->isDead())
        {
            continue;
        }
        LLVOVolume* light = drawable->getVOVolume();
        // worn lights (face lights, torches carried about) never melt a trail
        if (!light || !light->getIsLight() || light->isAttachment())
        {
            continue;
        }
        const LLVector3 pos = drawable->getPositionAgent();
        if (!pos.isFinite() || dist_vec_squared(pos, camera) > reach * reach)
        {
            continue;
        }
        // Brightness 0..1: the light's linear colour (intensity included) as luminance, times how far it reaches, full
        // at LIGHT_MELT_FULL_RADIUS_M; a spotlight by how far down it points
        const LLColor3 colour = light->getLightLinearColor();
        F32 power = llclamp(0.2126f * colour.mV[VRED] + 0.7152f * colour.mV[VGREEN] + 0.0722f * colour.mV[VBLUE], 0.f, 1.f) *
                    llclamp(light->getLightRadius() / LIGHT_MELT_FULL_RADIUS_M, 0.f, 1.f);
        if (light->isLightSpotlight())
        {
            const LLVector3 dir = LLVector3(0.f, 0.f, -1.f) * drawable->getWorldRotation();
            power *= llclamp(-dir.mV[VZ], 0.f, 1.f);
        }
        if (!(power >= LIGHT_MELT_MIN_POWER))
        {
            continue;
        }

        LightMelt& melt = mLightMelts[light->getID()];
        melt.mSeen = mLightScanSerial;
        // a light that moves (a vehicle's lamp, a door's) melts nothing until it comes to rest
        if (dist_vec_squared(pos, melt.mPos) > LIGHT_MELT_STILL_M * LIGHT_MELT_STILL_M)
        {
            melt.mPos = pos;
            melt.mStill = 0;
            melt.mStamped = false;
            continue;
        }
        if (melt.mStill < LIGHT_MELT_STILL_SCANS)
        {
            ++melt.mStill;
            continue;
        }
        LLViewerRegion* region = LLWorld::getInstance()->getRegionFromPosAgent(pos);
        if (!region)
        {
            continue;
        }
        const U64 handle = region->getHandle();
        if (melt.mStamped && melt.mRegion == handle && fabsf(power - melt.mPower) < LIGHT_MELT_POWER_STEP &&
            fsweather::printStrength(fallen(handle), melt.mFallenAt) >= LIGHT_MELT_RESTAMP_STRENGTH)
        {
            continue; // the bowl it melted is still there
        }
        // depth share and reach from the brightness; the quad's radius covers the widest bowl, at the reach
        const F32 depth = LIGHT_MELT_MAX_DEPTH * power;
        const F32 high = LIGHT_MELT_REACH_BASE_M + LIGHT_MELT_REACH_PER_POWER_M * power;
        const F32 radius = LIGHT_MELT_SPREAD_M + LIGHT_MELT_SPREAD_PER_M * high;
        const LLVector3 local = region->getPosRegionFromAgent(pos);
        mStore.add(handle, { local.mV[VX], local.mV[VY], depth, radius, high, pos.mV[VZ], fsweather::PRINT_ALLOW_MELT, fallen(handle) });
        ++mStoreSerial;
        melt.mStamped = true;
        melt.mRegion = handle;
        melt.mFallenAt = fallen(handle);
        melt.mPower = power;
    }
    // lights not found for a while (gone, out of reach) are forgotten; found again, they stamp again
    for (auto it = mLightMelts.begin(); it != mLightMelts.end();)
    {
        if (mLightScanSerial - it->second.mSeen > LIGHT_MELT_FORGET_SCANS)
        {
            it = mLightMelts.erase(it);
        }
        else
        {
            ++it;
        }
    }
}

void FSSnowTrails::clear()
{
    mStore.clear();
    ++mStoreSerial;
    resetTrackers();
}

void FSSnowTrails::update(F32 dt)
{
    if (gCubeSnapshot)
    {
        return;
    }
    // once a frame (tiled snapshots draw several)
    const U32 frame = LLFrameTimer::getFrameCount();
    if (frame == mLastFrame)
    {
        return;
    }
    mLastFrame = frame;

    const FSWeather& weather = FSWeather::instance();
    const bool snowing = weather.gathering(); // snow or dust falling, as FSWeather::update steps the level
    if (!weather.active() || !weather.lyingSnow() || !weather.snowTrails() || !(weather.snowLying() || snowing))
    {
        clear();
        mFallen.clear();
        return;
    }

    // Region upkeep: the connected regions keep their prints, each its own snowfall counter. A sorted list reused
    // from frame to frame (main thread only): no allocation once it has grown to the regions connected.
    static std::vector<U64> regions;
    regions.clear();
    for (LLViewerRegion* region : LLWorld::getInstance()->getRegionList())
    {
        regions.push_back(region->getHandle());
    }
    std::sort(regions.begin(), regions.end());
    for (auto it = mFallen.begin(); it != mFallen.end();)
    {
        if (std::binary_search(regions.begin(), regions.end(), it->first))
        {
            ++it;
        }
        else
        {
            it = mFallen.erase(it);
            ++mStoreSerial;
        }
    }
    if (snowing && dt > 0.f)
    {
        // Prints fill at the rate the cover builds toward its full depth: sand slowly as it builds, sleet's and
        // hail's thin cover in proportion to its thinness (lyingCap), not faster than a blizzard
        const F32 fill = weather.lyingAmount() * llclamp(weather.lyingCap(), 0.f, 1.f) * dt;
        for (U64 handle : regions)
        {
            mFallen[handle] += fill;
        }
        if (fill > 0.f)
        {
            mFillTimer += dt;
            if (mFillTimer >= FILL_REDRAW_S)
            {
                mFillTimer = 0.f;
                ++mStoreSerial;
            }
        }
    }
    const size_t total_before = mStore.total();
    mStore.keepRegions(regions);
    if (mStore.total() != total_before)
    {
        ++mStoreSerial;
    }
    mUpkeepTimer += dt > 0.f ? dt : 0.f;
    if (mUpkeepTimer >= UPKEEP_S)
    {
        mUpkeepTimer = 0.f;
        ++mStoreSerial; // buried, far and surplus prints dropped below
        const LLVector3 camera = LLViewerCamera::getInstance()->getOrigin();
        for (U64 handle : regions)
        {
            mStore.dropBuried(handle, fallen(handle));
            if (LLViewerRegion* region = LLWorld::getInstance()->getRegionFromHandle(handle))
            {
                const LLVector3 c = region->getPosRegionFromAgent(camera);
                mStore.pruneFar(handle, c.mV[VX], c.mV[VY], llmax(PRINT_KEEP_RADIUS_M, range() + 30.f));
            }
        }
        // and never more in all than the trail map can take, the oldest first
        mStore.capTotal(MAX_TRAIL_PRINTS);
    }

    // Snow falling on bare ground keeps no prints
    if (!weather.snowLying())
    {
        resetTrackers();
        return;
    }
    const F32 now = (F32)LLFrameTimer::getElapsedSeconds();
    if (!(now >= mLastNow))
    {
        resetTrackers(); // NaN or the clock went back: the trackers start over
        if (std::isfinite(now))
        {
            mLastNow = now;
        }
        return;
    }
    mLastNow = now;

    updateLightMelts(dt); // FSWeatherSnowLightMelt

    auto add_print =[this](const LLVector3& pos_agent, F32 heading, F32 half_len, F32 width_ratio, F32 underside, F32 allowance)
    {
        LLViewerRegion* region = LLWorld::getInstance()->getRegionFromPosAgent(pos_agent);
        if (!region || !(half_len > 0.01f))
        {
            return;
        }
        const LLVector3 local = region->getPosRegionFromAgent(pos_agent);
        const U64 handle = region->getHandle();
        mStore.add(handle, { local.mV[VX], local.mV[VY], heading, half_len, width_ratio, underside, allowance, fallen(handle) });
        ++mStoreSerial;
    };

    const LLVector3 camera = LLViewerCamera::getInstance()->getOrigin();
    // as far as the prints show (FSWeatherSnowTrailRange), at least AVATAR_RANGE_M; FSWeather's list reaches 130 m
    const F32 print_range = llmax(AVATAR_RANGE_M, range() + 2.f);

    // Avatars: the nearest MAX_AVATARS within print_range of the camera, from the frame's shared list
    // (FSWeather::nearbyAvatars), into a vector kept across frames (main thread only, used within this call)
    static std::vector<std::pair<F32, LLVOAvatar*>> nearby;
    nearby.clear();
    for (const FSWeather::NearbyAvatar& nb : weather.nearbyAvatars())
    {
        if (!nb.avatar->isDead() && nb.avatar->mCollisionVolumes && nb.dist2 <= print_range * print_range)
        {
            nearby.emplace_back(nb.dist2, nb.avatar);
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
        AvatarTrack& track = mAvatars[avatar->getID()];
        track.mSeen = frame;

        // The feet and body volumes by name, looked up once per skeleton: again only when the avatar's volume array
        // was rebuilt (another pointer or count)
        if (track.mVolumes != avatar->mCollisionVolumes || track.mNumVolumes != avatar->mNumCollisionVolumes)
        {
            track.mVolumes = avatar->mCollisionVolumes;
            track.mNumVolumes = avatar->mNumCollisionVolumes;
            track.mFootIndex[0] = track.mFootIndex[1] = -1;
            track.mBody.clear();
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
                else if (std::find_if(std::begin(BODY_VOLUMES), std::end(BODY_VOLUMES), [&](const char* n) { return name == n; }) !=
                         std::end(BODY_VOLUMES))
                {
                    track.mBody.emplace_back(i, name == "L_LOWER_LEG" || name == "R_LOWER_LEG");
                }
            }
        }
        LLAvatarJointCollisionVolume* feet[2] = {
            track.mFootIndex[0] >= 0 ? &avatar->mCollisionVolumes[track.mFootIndex[0]] : nullptr,
            track.mFootIndex[1] >= 0 ? &avatar->mCollisionVolumes[track.mFootIndex[1]] : nullptr };
        const std::vector<std::pair<S32, bool>>& body = track.mBody; // volume index, a lower leg

        const LLQuaternion rot = avatar->getRenderRotation();
        const F32 heading = heading_of(rot);
        F32 sole_half_len, sole_ratio;
        sole_size(feet[0], sole_half_len, sole_ratio);
        const bool sitting = avatar->isSitting();
        // A flying avatar's steady-height feet count as down: the trackers keep advancing, nothing prints
        const bool flying = avatar->mInAir && !sitting;
        // The pose evaluated this frame (not hidden, not skipped by animation detail), drawn as itself
        const bool posed = avatar->mFSPosedFrame == frame && !avatar->isImpostor();

        // Animation detail skips a pose now and then: the feet keep their trackers over short gaps
        const bool recently_posed = now - track.mLastPosed <= POSE_GAP_S;
        if (sitting || (posed && !recently_posed))
        {
            for (Foot& foot : track.mFeet)
            {
                foot.mTracker.reset();
                foot.mLastPrintFrame = 0;
            }
        }
        if (posed || sitting || recently_posed)
        {
            track.mStride = fsweather::StrideTracker();
        }

        if (!posed)
        {
            // Root motion after a longer gap: alternating soles every stride at the feet's height, +1 the left foot
            if (!sitting && !recently_posed)
            {
                const LLVector3 root = avatar->getPositionAgent();
                const int side = track.mStride.advance(root, now);
                if (side != 0 && !flying)
                {
                    LLVector3 left = LLVector3::y_axis * rot;
                    left.mV[VZ] = 0.f;
                    left.normalize();
                    LLVector3 pos = root + left * (STRIDE_SIDE_M * (F32)side);
                    pos.mV[VZ] = fs_avatar_ground(avatar, pos);
                    add_print(pos, heading, sole_half_len, sole_ratio, pos.mV[VZ], fsweather::PRINT_ALLOW_FOOT);
                }
            }
            continue; // body prints wait for a pose
        }
        const U32 prev_posed_frame = track.mLastPosedFrame;
        track.mLastPosed = now;
        track.mLastPosedFrame = frame;

        // Feet: a press when a foot sets down, and along a foot dragged while down
        if (!sitting)
        {
            for (int f = 0; f < 2; ++f)
            {
                if (!feet[f])
                {
                    continue;
                }
                LLVector3 centre, axes[3];
                volume_axes(*feet[f], centre, axes);
                const Shape s = shape_from_axes(centre, axes, false);
                const LLVector3 point(centre.mV[VX], centre.mV[VY], s.mUnderside);
                Foot& foot = track.mFeet[f];
                if (foot.mTracker.advance(point, now) != fsweather::PRESS)
                {
                    continue;
                }
                // A press on the posed frame after the last one is a drag: fill the gap a slow frame left
                const F32 dist = sqrtf(dist_vec_squared2D(point, foot.mLastPrint));
                const int steps = foot.mLastPrintFrame != 0 && foot.mLastPrintFrame == prev_posed_frame
                                      ? fsweather::printDragSteps(dist, DRAG_STEP_M, MAX_DRAG_PRINTS)
                                      : 1;
                // where the avatar stands, not where its skeleton's foot floats: the server's foot plane under the foot
                // (fs_avatar_ground); without one the estimate, which the foot itself must reach (fsweather::footPrintUnderside)
                F32 underside = 0.f;
                if (!foot_plane_at(avatar, point, underside))
                {
                    underside = fsweather::footPrintUnderside(point.mV[VZ], avatar->getPositionAgent().mV[VZ] - avatar->getPelvisToFoot());
                }
                for (int k = 1; k <= steps && !flying; ++k)
                {
                    const LLVector3 p = steps == 1 ? point : lerp(foot.mLastPrint, point, (F32)k / (F32)steps);
                    add_print(p, heading, sole_half_len, sole_ratio, underside, fsweather::PRINT_ALLOW_FOOT);
                }
                foot.mLastPrint = point;
                foot.mLastPrintFrame = frame;
            }
            for (Foot& foot : track.mFeet)
            {
                foot.mSeatHas = false;
            }
        }
        else
        {
            // Seated (a sled, a horse, a vehicle): a foot near the land under it presses where it is and along where it
            // is carried, every SEAT_FOOT_STEP_M; the trail map's surface test decides whether it reaches the snow. A
            // foot high over the land (a seat up in the air, a deck) does not, nor one carried off in a jump (a seat
            // change, a teleport). Ideas from i-doll's weather work (https://github.com/i-doll/phoenix-firestorm,
            // feat/weather), done our own way.
            for (int f = 0; f < 2; ++f)
            {
                Foot& foot = track.mFeet[f];
                if (!feet[f])
                {
                    foot.mSeatHas = false;
                    continue;
                }
                LLVector3 centre, axes[3];
                volume_axes(*feet[f], centre, axes);
                const Shape s = shape_from_axes(centre, axes, false);
                const LLVector3 point(centre.mV[VX], centre.mV[VY], s.mUnderside);
                if (!fsweather::seatedFootPresses(s.mUnderside, LLWorld::getInstance()->resolveLandHeightAgent(point)))
                {
                    foot.mSeatHas = false;
                    continue;
                }
                const F32 dist = foot.mSeatHas ? (point - foot.mSeatLast).length() : 0.f;
                if (foot.mSeatHas && dist < SEAT_FOOT_STEP_M)
                {
                    continue;
                }
                const int steps = foot.mSeatHas && dist <= SEAT_FOOT_JUMP_M
                                      ? fsweather::printDragSteps(dist, SEAT_FOOT_STEP_M, MAX_SEAT_FOOT_PRINTS)
                                      : 1;
                for (int k = 1; k <= steps; ++k)
                {
                    const LLVector3 p = steps == 1 ? point : lerp(foot.mSeatLast, point, (F32)k / (F32)steps);
                    add_print(p, heading, sole_half_len, sole_ratio, p.mV[VZ], fsweather::PRINT_ALLOW_FOOT);
                }
                foot.mSeatLast = point;
                foot.mSeatHas = true;
            }
        }

        // Body: volumes near the avatar's lowest one press every BODY_STEP_M of their movement
        F32 lowest = F32_MAX;
        for (S32 i = 0; i < avatar->mNumCollisionVolumes; ++i)
        {
            LLVector3 centre, axes[3];
            volume_axes(avatar->mCollisionVolumes[i], centre, axes);
            lowest = llmin(lowest, shape_from_axes(centre, axes, false).mUnderside);
        }
        for (const auto& [i, lower_leg] : body)
        {
            LLVector3 centre, axes[3];
            volume_axes(avatar->mCollisionVolumes[i], centre, axes);
            const Shape s = shape_from_axes(centre, axes, false);
            if (lower_leg ? !fsweather::lowerLegPresses(s.mUnderside, lowest) : !fsweather::bodyPartPresses(s.mUnderside, lowest))
            {
                continue;
            }
            const auto last = track.mBodyLast.find(i);
            if (last != track.mBodyLast.end() && dist_vec_squared(last->second, centre) < BODY_STEP_M * BODY_STEP_M)
            {
                continue;
            }
            track.mBodyLast[i] = centre;
            if (!flying)
            {
                add_print(centre, s.mHeading, s.mHalfLen, s.mWidthRatio, s.mUnderside, fsweather::PRINT_ALLOW_BODY);
            }
        }
    }
    for (auto it = mAvatars.begin(); it != mAvatars.end();)
    {
        it = it->second.mSeen == frame ? std::next(it) : mAvatars.erase(it);
    }

    // Moving objects (the active list, as the water ripples read it): the small prims at the bottom of a
    // physical, fast or moving ridden linkset, every OBJECT_STEP_M of their movement, MAX_OBJECT_PRINTS a frame
    int object_budget = MAX_OBJECT_PRINTS;
    for (const LLPointer<LLViewerObject>& ptr : gObjectList.getActiveObjects())
    {
        LLViewerObject* root = ptr.get();
        if (!root || root->isDead() || root->isAvatar() || root->getParent() || root->isAttachment() || root->isAnimatedObject() ||
            root->mDrawable.isNull() || !root->getRegion())
        {
            continue;
        }
        if (dist_vec_squared(root->getPositionAgent(), camera) > print_range * print_range)
        {
            continue;
        }
        const bool physical = root->flagUsePhysics();
        const F32 speed = root->getVelocity().length();
        const LLViewerObject::const_child_list_t& children = root->getChildren();
        const bool ridden = speed > RIDDEN_MOVING &&
                            std::any_of(children.begin(), children.end(), [](const LLPointer<LLViewerObject>& c) { return c.notNull() && c->isAvatar(); });
        if (!fsweather::objectPresses(speed, physical, ridden, 0.f))
        {
            continue;
        }
        struct Candidate
        {
            LLViewerObject* mPrim;
            Shape mShape;
        };
        static std::vector<Candidate> candidates; // kept across frames, main thread only
        candidates.clear();
        F32 lowest = F32_MAX;
        auto consider = [&](LLViewerObject* prim)
        {
            const LLVector3& scale = prim->getScale();
            if (!fsweather::objectPresses(speed, physical, ridden, 0.5f * llmax(scale.mV[VX], scale.mV[VY], scale.mV[VZ])) ||
                invisible(*prim)) // <ID/>
            {
                return;
            }
            const LLQuaternion rot = prim->getRenderRotation();
            const LLVector3 axes[3] = { LLVector3::x_axis * rot * (0.5f * scale.mV[VX]), LLVector3::y_axis * rot * (0.5f * scale.mV[VY]),
                                        LLVector3::z_axis * rot * (0.5f * scale.mV[VZ]) };
            candidates.push_back({ prim, shape_from_axes(prim->getRenderPosition(), axes, true) });
            lowest = llmin(lowest, candidates.back().mShape.mUnderside);
        };
        consider(root);
        for (const LLPointer<LLViewerObject>& child : children)
        {
            if (child.notNull() && !child->isAvatar() && !child->isDead())
            {
                consider(child.get());
            }
        }
        for (const Candidate& c : candidates)
        {
            const Shape& s = c.mShape;
            if (s.mUnderside - lowest > fsweather::PRINT_ALLOW_OBJECT)
            {
                continue; // above the runners, it never reaches the snow
            }
            ObjectTrack& track = mObjects[c.mPrim->getID()];
            const bool fresh = track.mSeen == 0;
            track.mSeen = frame;
            if (object_budget <= 0 || (!fresh && dist_vec_squared(track.mLast, s.mCentre) < OBJECT_STEP_M * OBJECT_STEP_M))
            {
                continue; // over the budget it presses on a later frame, from where it last did
            }
            // A fast vehicle moves a runner or wheel further than its own length between frames: the gap since its last
            // print is filled, every OBJECT_STEP_M, so its track runs on unbroken (at most MAX_OBJECT_FILL a frame, out
            // of the frame's budget; a jump is not filled). Ideas from i-doll's weather work
            // (https://github.com/i-doll/phoenix-firestorm, feat/weather), done our own way.
            const F32 moved = fresh ? 0.f : dist_vec(track.mLast, s.mCentre);
            const int steps = !fresh && moved <= OBJECT_JUMP_M
                                  ? llmin(fsweather::printDragSteps(moved, OBJECT_STEP_M, MAX_OBJECT_FILL), object_budget)
                                  : 1;
            for (int k = 1; k <= steps; ++k)
            {
                const F32 t = (F32)k / (F32)steps;
                const LLVector3 p = steps == 1 ? s.mCentre : lerp(track.mLast, s.mCentre, t);
                const F32 underside = steps == 1 ? s.mUnderside : lerp(track.mLastUnderside, s.mUnderside, t);
                add_print(p, s.mHeading, s.mHalfLen, s.mWidthRatio, underside, fsweather::PRINT_ALLOW_OBJECT);
            }
            object_budget -= steps;
            track.mLast = s.mCentre;
            track.mLastUnderside = s.mUnderside;
        }
    }
    for (auto it = mObjects.begin(); it != mObjects.end();)
    {
        it = it->second.mSeen == frame ? std::next(it) : mObjects.erase(it);
    }
}

LLRenderTarget* FSSnowTrails::target()
{
    return mValid && mTarget.isComplete() ? &mTarget : nullptr;
}

void FSSnowTrails::release()
{
    mTarget.release();
    mQuad = nullptr;
    if (mPrintTexture)
    {
        glDeleteTextures(1, &mPrintTexture);
        mPrintTexture = 0;
    }
    if (mPrintBuffer)
    {
        glDeleteBuffers(1, &mPrintBuffer);
        mPrintBuffer = 0;
    }
    mInstances.clear();
    mBuilt = false; // built again at the next draw
    mInstances.shrink_to_fit();
    mDrawn.clear();
    mDrawn.shrink_to_fit();
    mPrintBufferBytes = 0;
    mValid = false;
    mFailed = false;
    mFarValid = false;
    mFarLayout = false;
    mFarInstances.clear();
    mFarInstances.shrink_to_fit();
}

void FSSnowTrails::render()
{
    if (gCubeSnapshot)
    {
        return;
    }
    const FSWeather& weather = FSWeather::instance();
    // Drawn only while snow lies: snow falling on bare ground keeps the prints in the store, not a map
    if (!weather.active() || !weather.lyingSnow() || !weather.snowTrails() || !weather.snowLying())
    {
        if (mTarget.isComplete() || mFailed)
        {
            release();
        }
        return;
    }

    // No roof map or no snow memory (first frames, context loss, shader reload): not drawn, and no map
    // (target() null, fs_trail_rect.w 0) until drawn again
    FSShelterMap& shelter = FSShelterMap::instance();
    LLGLSLShader& program = gFSSnowTrailProgram;
    if (!shelter.target() || !FSSnowMemory::instance().current() || !program.isComplete() || mFailed)
    {
        mValid = false;
        return;
    }

    // The far level (FSWeatherSnowTrailRange past the near map's radius): the texture is allocated with room for it
    // beside the near map, and allocated again when that changes
    const F32 far_range = range();
    const bool far_on = far_range > TRAIL_FADE_END + 1.f;
    if (mTarget.isComplete() && far_on != mFarLayout)
    {
        release();
    }
    if (!mTarget.isComplete())
    {
        release();
        LLPointer<LLVertexBuffer> quad = new LLVertexBuffer(LLVertexBuffer::MAP_VERTEX);
        if (quad->allocateBuffer(4, 0))
        {
            LLStrider<LLVector3> vert;
            quad->getVertexStrider(vert);
            (vert++)->set(-1.f, -1.f, 0.f);
            (vert++)->set(1.f, -1.f, 0.f);
            (vert++)->set(-1.f, 1.f, 0.f);
            (vert++)->set(1.f, 1.f, 0.f);
            quad->unmapBuffer();
            mQuad = quad;
        }
        glGenBuffers(1, &mPrintBuffer);
        glGenTextures(1, &mPrintTexture);
        const S32 width = far_on ? TRAIL_RES + FAR_RES : TRAIL_RES;
        const S32 height = far_on ? llmax(TRAIL_RES, FAR_RES) : TRAIL_RES;
        if (mQuad.isNull() || !mPrintBuffer || !mPrintTexture || !mTarget.allocate(width, height, GL_RGBA16F))
        {
            LL_WARNS("FSWeather") << "Could not allocate the " << width << "x" << height << " trail map" << LL_ENDL;
            release();
            mFailed = true;
            return;
        }
        mFarLayout = far_on;
        // the whole texture cleared once, so the part no level draws (under the near map, beside the far one) holds
        // no print
        gGL.flush();
        mTarget.bindTarget();
        const GLfloat clear_all[4] = { 0.f, 0.f, TRAIL_NO_LEVEL, 0.f };
        glClearBufferfv(GL_COLOR, 0, clear_all);
        mTarget.flush();
    }

    // The square, centred on the camera, its corner on whole texels in global coordinates
    const LLVector3 camera = LLViewerCamera::getInstance()->getOrigin();
    const LLVector3d camera_global = gAgent.getPosGlobalFromAgent(camera);
    const S64 corner_x_before = mCornerX;
    const S64 corner_y_before = mCornerY;
    mCornerX = (S64)floor(camera_global.mdV[VX] / TRAIL_TEXEL) - TRAIL_RES / 2;
    mCornerY = (S64)floor(camera_global.mdV[VY] / TRAIL_TEXEL) - TRAIL_RES / 2;
    const LLVector3 corner = gAgent.getPosAgentFromGlobal(LLVector3d((F64)mCornerX * TRAIL_TEXEL, (F64)mCornerY * TRAIL_TEXEL, 0.0));
    const F32 side = (F32)(TRAIL_RES * TRAIL_TEXEL);
    // the b channel's heights are relative to the camera's height in whole 4 m steps: within a few metres of it the
    // 16 bit float keeps them to about a centimetre, and the map is drawn again only when the step changes
    const F32 ref_before = mRefZ;
    const F32 ref_z = std::floor(camera.mV[VZ] / TRAIL_REF_STEP_M) * TRAIL_REF_STEP_M;
    mRefZ = std::isfinite(ref_z) ? ref_z : 0.f;

    static LLCachedControl<U32> trail_debug(gSavedSettings, "FSWeatherTrailDebug", 0);
    const size_t region_count = LLWorld::getInstance()->getRegionList().size();

    // The far level: its square and whether it must be drawn again. Its corner moves in steps of FAR_SNAP texels, so
    // walking about redraws it only every few metres; the prints' changes (new prints, snow filling them) redraw it at
    // most every FAR_REBUILD_S.
    bool far_draw = false;
    LLVector3 far_corner;
    F32 far_side = 0.f;
    if (far_on)
    {
        const F64 far_texel = 2.0 * (F64)far_range / (F64)(FAR_RES - FAR_SNAP);
        const S64 far_x = (S64)std::floor(camera_global.mdV[VX] / far_texel / (F64)FAR_SNAP + 0.5) * FAR_SNAP - FAR_RES / 2;
        const S64 far_y = (S64)std::floor(camera_global.mdV[VY] / far_texel / (F64)FAR_SNAP + 0.5) * FAR_SNAP - FAR_RES / 2;
        const F64 now = LLFrameTimer::getElapsedSeconds();
        const bool moved = !mFarValid || far_texel != mFarTexel || far_x != mFarCornerX || far_y != mFarCornerY ||
                           region_count != mFarBuiltRegions || mRefZ != mFarRefZ || far_range != mFarRange;
        const bool changed = mFarBuiltSerial != mStoreSerial || mFarDrawnShelter != shelter.drawSerial() ||
                             mFarDrawnDebug != (U32)trail_debug;
        far_draw = moved || (changed && now - mFarBuiltTime >= FAR_REBUILD_S);
        mFarTexel = far_texel;
        mFarCornerX = far_x;
        mFarCornerY = far_y;
        far_corner = gAgent.getPosAgentFromGlobal(LLVector3d((F64)far_x * far_texel, (F64)far_y * far_texel, 0.0));
        far_side = (F32)(FAR_RES * far_texel);
        if (far_draw)
        {
            mFarBuiltTime = now;
            mFarBuiltSerial = mStoreSerial;
            mFarBuiltRegions = region_count;
            mFarDrawnShelter = shelter.drawSerial();
            mFarDrawnDebug = (U32)trail_debug;
            mFarRefZ = mRefZ;
            mFarRange = far_range;
            // every print within the range whose centre lies in the square (or just outside it), at its strength: the
            // readers fade the level out by distance (fs_trail_weights), so moving the camera changes nothing here
            mFarInstances.clear();
            const F32 reach = far_range + FAR_PRINT_MARGIN_M;
            for (LLViewerRegion* region : LLWorld::getInstance()->getRegionList())
            {
                const U64 handle = region->getHandle();
                const std::deque<fsweather::SnowPrint>* prints = mStore.region(handle);
                if (!prints || prints->empty())
                {
                    continue;
                }
                const LLVector3 origin = region->getOriginAgent();
                const F32 width = region->getWidth();
                const F32 near_x = llclamp(camera.mV[VX], origin.mV[VX], origin.mV[VX] + width) - camera.mV[VX];
                const F32 near_y = llclamp(camera.mV[VY], origin.mV[VY], origin.mV[VY] + width) - camera.mV[VY];
                if (near_x * near_x + near_y * near_y >= reach * reach)
                {
                    continue;
                }
                const F32 fallen_now = fallen(handle);
                for (const fsweather::SnowPrint& p : *prints)
                {
                    const F32 x = origin.mV[VX] + p.x - far_corner.mV[VX];
                    const F32 y = origin.mV[VY] + p.y - far_corner.mV[VY];
                    if (x < -FAR_PRINT_MARGIN_M || y < -FAR_PRINT_MARGIN_M || x > far_side + FAR_PRINT_MARGIN_M ||
                        y > far_side + FAR_PRINT_MARGIN_M)
                    {
                        continue;
                    }
                    const F32 strength = fsweather::printStrength(fallen_now, p.fallen_at);
                    if (fsweather::printGone(strength))
                    {
                        continue;
                    }
                    mFarInstances.emplace_back(x, y, p.heading, p.half_len);
                    mFarInstances.emplace_back(p.width_ratio, p.underside, p.allowance, std::floor(strength * 1024.f + 0.5f) * (1.f / 1024.f));
                    if (mFarInstances.size() >= MAX_TRAIL_PRINTS * 2)
                    {
                        break;
                    }
                }
                if (mFarInstances.size() >= MAX_TRAIL_PRINTS * 2)
                {
                    break;
                }
            }
        }
    }
    else
    {
        mFarValid = false;
        if (!mFarInstances.empty())
        {
            mFarInstances.clear();
            mFarInstances.shrink_to_fit();
        }
    }

    // The near level: the prints within TRAIL_FADE_END of the camera, all in the square (its half side is larger), one
    // pass over each region near enough. Strength and, without the far level, the fade with distance are worked out
    // here (fsSnowTrailV.glsl).
    // Built again only when the prints, the snow fallen on them, the camera or the regions changed since the last
    // build: standing still on lying snow that no longer falls, up to 32768 prints are neither walked nor compared.
    const bool rebuild = !mBuilt || mBuiltSerial != mStoreSerial || mBuiltCamX != camera.mV[VX] || mBuiltCamY != camera.mV[VY] ||
                         mBuiltRegions != region_count;
    bool near_draw = true;
    if (!rebuild && mValid && mCornerX == corner_x_before && mCornerY == corner_y_before && mRefZ == ref_before &&
        mDrawnShelter == shelter.drawSerial() && mDrawnDebug == (U32)trail_debug)
    {
        near_draw = false; // the same instances as last drawn
    }
    if (near_draw && rebuild)
    {
        mBuilt = true;
        mBuiltSerial = mStoreSerial;
        mBuiltCamX = camera.mV[VX];
        mBuiltCamY = camera.mV[VY];
        mBuiltRegions = region_count;
        mInstances.clear();
        for (LLViewerRegion* region : LLWorld::getInstance()->getRegionList())
        {
            const U64 handle = region->getHandle();
            const std::deque<fsweather::SnowPrint>* prints = mStore.region(handle);
            if (!prints || prints->empty())
            {
                continue;
            }
            const LLVector3 origin = region->getOriginAgent();
            const F32 width = region->getWidth();
            const F32 near_x = llclamp(camera.mV[VX], origin.mV[VX], origin.mV[VX] + width) - camera.mV[VX];
            const F32 near_y = llclamp(camera.mV[VY], origin.mV[VY], origin.mV[VY] + width) - camera.mV[VY];
            if (near_x * near_x + near_y * near_y >= TRAIL_FADE_END * TRAIL_FADE_END)
            {
                continue;
            }
            const F32 fallen_now = fallen(handle);
            for (const fsweather::SnowPrint& p : *prints)
            {
                const F32 x = origin.mV[VX] + p.x;
                const F32 y = origin.mV[VY] + p.y;
                const F32 dx = x - camera.mV[VX];
                const F32 dy = y - camera.mV[VY];
                const F32 fade = llclamp((TRAIL_FADE_END - sqrtf(dx * dx + dy * dy)) / (TRAIL_FADE_END - TRAIL_FADE_START), 0.f, 1.f);
                if (!(fade > 0.f))
                {
                    continue;
                }
                const F32 strength = fsweather::printStrength(fallen_now, p.fallen_at);
                if (fsweather::printGone(strength))
                {
                    continue;
                }
                // in steps of 1/1024: as snow fills a print or the camera moves a little, the map is drawn again only
                // when a print visibly changed (the map is 16 bit float). With the far level on, unfaded: the readers
                // hand over to it by distance.
                const F32 shown = std::floor(strength * (far_on ? 1.f : fade) * 1024.f + 0.5f) * (1.f / 1024.f);
                mInstances.emplace_back(x - corner.mV[VX], y - corner.mV[VY], p.heading, p.half_len);
                mInstances.emplace_back(p.width_ratio, p.underside, p.allowance, shown);
                if (mInstances.size() >= MAX_TRAIL_PRINTS * 2)
                {
                    break;
                }
            }
            if (mInstances.size() >= MAX_TRAIL_PRINTS * 2)
            {
                break;
            }
        }
    }

    // Drawn again only when something it shows changed: a print (added, gone, filling with snow, fading with the
    // camera's distance), the square's corner, the roof map its surface test reads, or the debug view
    if (near_draw)
    {
        near_draw = !(mValid && mCornerX == corner_x_before && mCornerY == corner_y_before && mRefZ == ref_before &&
                      mDrawnShelter == shelter.drawSerial() && mDrawnDebug == (U32)trail_debug &&
                      mDrawn.size() == mInstances.size() &&
                      (mInstances.empty() || std::memcmp(mDrawn.data(), mInstances.data(), mInstances.size() * sizeof(LLVector4)) == 0));
    }
    if (!near_draw && !far_draw)
    {
        return;
    }
    ++mDrawSerial;

    LL_PROFILE_ZONE_SCOPED_CATEGORY_PIPELINE;
    LL_PROFILE_GPU_ZONE("snow trails");

    gGL.flush();
    LLGLDepthTest depth(GL_FALSE, GL_FALSE);
    LLGLDisable cull(GL_CULL_FACE);
    LLGLDisable scissor(GL_SCISSOR_TEST);
    LLGLEnable blend(GL_BLEND);
    gGL.setColorMask(true, true);

    mTarget.bindTarget();
    if (near_draw)
    {
        mDrawn = mInstances; // keeps its capacity once grown
        mDrawnShelter = shelter.drawSerial();
        mDrawnDebug = (U32)trail_debug;
        drawLevel(mInstances, 0, TRAIL_RES, corner, side, mCornerX, mCornerY, TRAIL_TEXEL);
        mValid = true;
    }
    if (far_draw)
    {
        drawLevel(mFarInstances, TRAIL_RES, FAR_RES, far_corner, far_side, mFarCornerX, mFarCornerY, mFarTexel);
        mFarValid = true;
    }
    glViewport(0, 0, (GLsizei)mTarget.getWidth(), (GLsizei)mTarget.getHeight());
    mTarget.flush();
}

void FSSnowTrails::drawLevel(const std::vector<LLVector4>& instances, S32 x0, S32 res, const LLVector3& corner, F32 side, S64 corner_x,
                             S64 corner_y, F64 texel)
{
    static LLStaticHashedString s_prints("fs_trail_prints");
    static LLStaticHashedString s_draw("fs_trail_draw");
    static LLStaticHashedString s_world("fs_trail_world");
    static LLStaticHashedString s_texel("fs_trail_texel");
    static LLStaticHashedString s_debug("fs_trail_debug");
    static LLCachedControl<U32> trail_debug(gSavedSettings, "FSWeatherTrailDebug", 0);

    // only this level's part: cleared within a scissor (b to TRAIL_NO_LEVEL, no print's surface, so no reader's level
    // matches it), then drawn into it as its own viewport
    glViewport(x0, 0, res, res);
    glEnable(GL_SCISSOR_TEST);
    glScissor(x0, 0, res, res);
    const GLfloat clear[4] = { 0.f, 0.f, TRAIL_NO_LEVEL, 0.f };
    glClearBufferfv(GL_COLOR, 0, clear);
    glDisable(GL_SCISSOR_TEST);

    const GLsizei count = (GLsizei)(instances.size() / 2);
    if (count <= 0)
    {
        return;
    }
    LLGLSLShader& program = gFSSnowTrailProgram;
    // the buffer reused while the prints fit (no new store each draw); grown by half again when they don't
    const size_t bytes = instances.size() * sizeof(LLVector4);
    glBindBuffer(GL_TEXTURE_BUFFER, mPrintBuffer);
    if (bytes > mPrintBufferBytes)
    {
        mPrintBufferBytes = llmin(bytes + bytes / 2, (size_t)MAX_TRAIL_PRINTS * 2 * sizeof(LLVector4));
        glBufferData(GL_TEXTURE_BUFFER, (GLsizeiptr)mPrintBufferBytes, nullptr, GL_DYNAMIC_DRAW);
    }
    glBufferSubData(GL_TEXTURE_BUFFER, 0, (GLsizeiptr)bytes, instances.data());
    glBindBuffer(GL_TEXTURE_BUFFER, 0);

    program.bind();
    // a buffer texture has a target of its own: unit 0's 2D binding, which LLTexUnit tracks, is left alone
    gGL.getTexUnit(0)->activate();
    glBindTexture(GL_TEXTURE_BUFFER, mPrintTexture);
    glTexBuffer(GL_TEXTURE_BUFFER, GL_RGBA32F, mPrintBuffer); // attached after every upload: the store may have been replaced
    program.uniform1i(s_prints, 0);
    FSShelterMap::instance().bindUniforms(program, 1);
    program.uniform4f(s_draw, corner.mV[VX], corner.mV[VY], side, mRefZ);
    // the corner in global metres, wrapped to the lumps' period (whole texels, so it moves with the map, never within it)
    F64 world_x = std::fmod((F64)corner_x * texel, TRAIL_NOISE_PERIOD_M);
    F64 world_y = std::fmod((F64)corner_y * texel, TRAIL_NOISE_PERIOD_M);
    world_x += world_x < 0.0 ? TRAIL_NOISE_PERIOD_M : 0.0;
    world_y += world_y < 0.0 ? TRAIL_NOISE_PERIOD_M : 0.0;
    program.uniform2f(s_world, (F32)world_x, (F32)world_y);
    program.uniform1f(s_texel, (F32)texel);
    program.uniform1f(s_debug, (F32)trail_debug); // 2: the surface test skipped

    glBlendEquationSeparate(GL_MAX, GL_MAX);
    mQuad->setBuffer();
    glDrawArraysInstanced(GL_TRIANGLE_STRIP, 0, 4, count);
    glBlendEquationSeparate(GL_FUNC_ADD, GL_FUNC_ADD); // what the rest of the viewer expects

    gGL.getTexUnit(1)->unbind(LLTexUnit::TT_TEXTURE);
    gGL.getTexUnit(0)->activate();
    glBindTexture(GL_TEXTURE_BUFFER, 0);
    program.unbind();
}

void FSSnowTrails::bindUniforms(LLGLSLShader& shader, S32 unit)
{
    static LLStaticHashedString s_map("fs_trail_map");
    static LLStaticHashedString s_rect("fs_trail_rect");
    static LLStaticHashedString s_debug("fs_trail_debug");
    static LLStaticHashedString s_ref("fs_trail_ref");
    static LLCachedControl<U32> trail_debug(gSavedSettings, "FSWeatherTrailDebug", 0);
    shader.uniform1f(s_debug, (F32)trail_debug); // 1 and 2: the map's value tints the snow red
    shader.uniform1f(s_ref, mRefZ); // the b channel's heights are relative to it

    LLRenderTarget* map = target();
    if (unit < 0 || unit >= llmin(gGLManager.mNumTextureImageUnits, (S32)LL_NUM_TEXTURE_LAYERS))
    {
        LL_WARNS_ONCE("FSWeather") << "No texture unit left in " << shader.mName << " for the trail map" << LL_ENDL;
        map = nullptr;
    }
    else
    {
        shader.uniform1i(s_map, unit); // always its own unit, so the sampler never shares one with another sampler
    }
    static LLStaticHashedString s_far("fs_trail_far");
    static LLStaticHashedString s_near_box("fs_trail_near_box");
    static LLStaticHashedString s_far_box("fs_trail_far_box");
    if (!map)
    {
        shader.uniform4f(s_rect, 0.f, 0.f, 1.f, 0.f);
        shader.uniform4f(s_far, 0.f, 0.f, 1.f, 0.f);
        shader.uniform4f(s_near_box, 0.f, 0.f, 1.f, 1.f);
        shader.uniform4f(s_far_box, 0.f, 0.f, 1.f, 1.f);
        return;
    }

    LLTexUnit* tex_unit = gGL.getTexUnit(unit);
    tex_unit->bind(map);
    tex_unit->setTextureFilteringOption(LLTexUnit::TFO_BILINEAR);
    tex_unit->setTextureAddressMode(LLTexUnit::TAM_CLAMP);
    gGL.getTexUnit(0)->activate();

    // agent space now: the corner is global, so a region crossing since the draw moves it with the frame
    const LLVector3 corner = gAgent.getPosAgentFromGlobal(LLVector3d((F64)mCornerX * TRAIL_TEXEL, (F64)mCornerY * TRAIL_TEXEL, 0.0));
    shader.uniform4f(s_rect, corner.mV[VX], corner.mV[VY], (F32)(TRAIL_RES * TRAIL_TEXEL), TRAIL_FADE_END);

    // each level's part of the texture, and the far level's square (w 0 while it is off or not drawn yet)
    const F32 w = (F32)map->getWidth();
    const F32 h = (F32)map->getHeight();
    shader.uniform4f(s_near_box, 0.f, 0.f, (F32)TRAIL_RES / w, (F32)TRAIL_RES / h);
    if (mFarLayout && mFarValid)
    {
        shader.uniform4f(s_far_box, (F32)TRAIL_RES / w, 0.f, (F32)FAR_RES / w, (F32)FAR_RES / h);
        const LLVector3 far_corner =
            gAgent.getPosAgentFromGlobal(LLVector3d((F64)mFarCornerX * mFarTexel, (F64)mFarCornerY * mFarTexel, 0.0));
        shader.uniform4f(s_far, far_corner.mV[VX], far_corner.mV[VY], (F32)(FAR_RES * mFarTexel), mFarRange);
    }
    else
    {
        shader.uniform4f(s_far_box, 0.f, 0.f, 1.f, 1.f);
        shader.uniform4f(s_far, 0.f, 0.f, 1.f, 0.f);
    }
}
