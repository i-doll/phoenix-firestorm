/**
 * @file fsfoginterior.cpp
 * @brief Keeps the height fog out of rooms around the camera (FSRenderHeightFogInteriors)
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

#include "fsrender/environment/fsfoginterior.h"
#include "fsrender/core/fsframedata.h" // render-architecture: FSFrameData::isScenePass
#include "fsrender/environment/fsvolumetricfog.h"
#include "idweatherfog.h" // <ID:Weather/>

#include "llagent.h"
#include "lldrawable.h"
#include "llenvironment.h"
#include "llface.h"
#include "llframetimer.h"
#include "llgl.h"
#include "llglslshader.h"
#include "llrender.h"
#include "llsmoothstep.h"
#include "llspatialpartition.h"
#include "lltextureentry.h"
#include "lltimer.h"
#include "llviewercamera.h"
#include "llviewercontrol.h"
#include "llviewerregion.h"
#include "llvolume.h"
#include "llvovolume.h"
#include "llworld.h"
#include "pipeline.h"

#include <algorithm>
#include <climits>
#include <cmath>
#include <vector>

namespace
{
    const LLStaticHashedString sInterior("fs_height_fog_interior");

    // Rays around the camera, agent frame (z up): one straight up, eight level ones every 45
    // degrees and four 45 degrees up between them. Fixed in the world, so turning the camera
    // does not change the result.
    constexpr S32 NUM_LEVEL = 8;
    constexpr S32 NUM_DIAGONAL = 4;
    constexpr S32 NUM_SUN = 3;  // toward the sun or moon, from the camera and 0.75 m to each side

    constexpr size_t MAX_CANDIDATES = 2048; // objects tested per cast, a guard for dense builds
    constexpr F32 MIN_OBJECT_SIZE = 0.4f;   // smaller static objects are clutter, not walls
    constexpr F32 SMOOTH_TIME = 0.2f;       // time constant: about 0.5 s to settle after a doorway
    constexpr F32 MIN_INTERVAL = 0.25f;     // casts per second at most 4
    constexpr F32 MAX_INTERVAL = 1.f;
    constexpr F32 MOVE_RECAST = 4.f;        // moved this far since the last cast: cast again sooner
    constexpr F32 JUMP_SNAP = 16.f;         // moved this far (teleport, camera jump): no smoothing
    constexpr F32 CAST_BUDGET = 0.004f;     // a cast past this (s) stops and keeps the last result (a dense build)

    struct Candidate
    {
        LLDrawable* mDrawable;
        LLVOVolume* mVolume;
        bool mHasBox;           // static drawables: agent space box to skip most rays early
        LLVector4a mCenter;
        LLVector4a mHalfSize;
    };

    struct Values
    {
        F32 mIndoor = 0.f;      // 0 outdoors, 1 in a closed room (strength applied)
        F32 mRoom = 0.f;        // room radius (m)
        F32 mShelter = 0.f;     // length of the sheltered stretch of air around the camera (m)
        F32 mAmbient = 0.f;     // ambient light the sheltered air does not get, 0-1
        F32 mSun = 0.f;         // sun or moon light it does not get, 0-1
    };

    struct State
    {
        Values mTarget;
        Values mSmoothed;
        LLVector3 mLastCastPos;
        LLTimer mCastTimer;
        LLTimer mFrameTimer;
        F32 mInterval = MIN_INTERVAL;
        U32 mLastFrame = 0;
        bool mHaveCast = false;
        bool mSnap = true;
    };

    State sState;

    // Whether a box overlaps the box of half size radius (per axis) around pos
    bool box_overlaps(const LLVector4a& center, const LLVector4a& half_size, const LLVector3& pos, const LLVector3& radius)
    {
        const F32* c = center.getF32ptr();
        const F32* s = half_size.getF32ptr();
        for (S32 i = 0; i < 3; ++i)
        {
            if (fabsf(c[i] - pos.mV[i]) > s[i] + radius.mV[i])
            {
                return false;
            }
        }
        return true;
    }

    void add_candidate(LLDrawable* drawable, bool in_bridge, const LLVector3& pos, const LLVector3& radius, std::vector<Candidate>& out)
    {
        if (!drawable || drawable->isDead() || !gPipeline.hasRenderType(drawable->getRenderType())
            || drawable->isState(LLDrawable::RIGGED))
        {
            return;
        }

        LLViewerObject* vobj = drawable->getVObj();
        if (!vobj || vobj->isDead() || vobj->getPCode() != LL_PCODE_VOLUME || vobj->isAvatar()
            || vobj->isAttachment() || vobj->isHUDAttachment() || vobj->isReflectionProbe())
        {
            return;
        }

        Candidate cand;
        cand.mDrawable = drawable;
        cand.mVolume = (LLVOVolume*)vobj;
        cand.mHasBox = !in_bridge && !drawable->isActive();
        if (cand.mHasBox)
        {
            // Static drawables keep agent space extents
            const LLVector4a* ext = drawable->getSpatialExtents();
            cand.mCenter.setAdd(ext[0], ext[1]);
            cand.mCenter.mul(0.5f);
            cand.mHalfSize.setSub(ext[1], ext[0]);
            cand.mHalfSize.mul(0.5f);
            const F32* hs = cand.mHalfSize.getF32ptr();
            if (2.f * llmax(hs[0], hs[1], hs[2]) < MIN_OBJECT_SIZE || !box_overlaps(cand.mCenter, cand.mHalfSize, pos, radius))
            {
                return;
            }
        }
        out.push_back(cand);
    }

    // Static drawables (and spatial bridges, the moving linksets) of a partition's octree within
    // radius of pos. Group bounds are in agent space in the region partitions; inside a bridge
    // they are in the bridge's own frame, so the whole bridge (culled by its agent space box) is
    // taken.
    void collect(const OctreeNode* node, bool in_bridge, const LLVector3& pos, const LLVector3& radius, std::vector<Candidate>& out)
    {
        if (!node || out.size() >= MAX_CANDIDATES)
        {
            return;
        }

        if (!in_bridge)
        {
            const LLSpatialGroup* group = (const LLSpatialGroup*)node->getListener(0);
            if (group)
            {
                const LLVector4a* bounds = group->getBounds();
                if (!box_overlaps(bounds[0], bounds[1], pos, radius))
                {
                    return;
                }
            }
        }

        for (OctreeNode::const_element_iter it = node->getDataBegin(); it != node->getDataEnd() && out.size() < MAX_CANDIDATES; ++it)
        {
            LLViewerOctreeEntry* entry = *it;
            LLDrawable* drawable = entry ? (LLDrawable*)entry->getDrawable() : nullptr;
            if (!drawable || drawable->isDead())
            {
                continue;
            }

            if (drawable->isSpatialBridge())
            {
                LLSpatialPartition* part = drawable->asPartition();
                LLSpatialBridge* bridge = part ? part->asBridge() : nullptr;
                if (!bridge || !gPipeline.hasRenderType(bridge->mDrawableType) || bridge->mDrawableType == LLPipeline::RENDER_TYPE_AVATAR
                    || bridge->mDrawableType == LLPipeline::RENDER_TYPE_CONTROL_AV)
                {
                    continue;
                }
                const LLVector4a* ext = drawable->getSpatialExtents();
                LLVector4a center, half_size;
                center.setAdd(ext[0], ext[1]);
                center.mul(0.5f);
                half_size.setSub(ext[1], ext[0]);
                half_size.mul(0.5f);
                if (box_overlaps(center, half_size, pos, radius))
                {
                    collect(part->mOctree, true, pos, radius, out);
                }
            }
            else
            {
                add_candidate(drawable, in_bridge, pos, radius, out);
            }
        }

        for (U32 i = 0; i < node->getChildCount(); ++i)
        {
            collect(node->getChild(i), in_bridge, pos, radius, out);
        }
    }

    // Distance from start to the nearest opaque face on the way to end, or a negative value if
    // there is none. Faces drawn by the alpha pools (glass, blended textures) and faces with any
    // transparency in their colour let the ray through.
    F32 cast_ray(const std::vector<Candidate>& cands, const LLVector3& start, const LLVector3& end)
    {
        LLVector3 cur_end = end;
        bool hit = false;

        LLVector4a start4a;
        start4a.load3(start.mV);

        for (const Candidate& cand : cands)
        {
            if (cand.mHasBox)
            {
                LLVector4a end4a;
                end4a.load3(cur_end.mV);
                if (!LLLineSegmentBoxIntersect(start4a, end4a, cand.mCenter, cand.mHalfSize))
                {
                    continue;
                }
            }

            LLVOVolume* vovol = cand.mVolume;
            LLVolume* volume = vovol->getVolume();
            if (!volume)
            {
                continue;
            }

            LLVector4a local_start, local_end;
            local_start.load3(vovol->agentPositionToVolume(start).mV);
            local_end.load3(vovol->agentPositionToVolume(cur_end).mV);

            bool obj_hit = false;
            const S32 num_faces = llmin(volume->getNumVolumeFaces(), (S32)cand.mDrawable->getNumFaces());
            for (S32 i = 0; i < num_faces; ++i)
            {
                const LLFace* face = cand.mDrawable->getFace(i);
                const LLTextureEntry* te = vovol->getTE(i);
                if (!face || !te || face->isInAlphaPool() || te->getColor().mV[VALPHA] < 0.999f)
                {
                    continue;
                }

                LLVector4a p;
                if (volume->lineSegmentIntersect(local_start, local_end, i, &p) >= 0)
                {
                    local_end = p; // only nearer hits from here on
                    obj_hit = true;
                }
            }

            if (obj_hit)
            {
                cur_end = vovol->volumePositionToAgent(LLVector3(local_end.getF32ptr()));
                hit = true;
            }
        }

        return hit ? (cur_end - start).length() : -1.f;
    }

    // Casts every ray from pos and turns the hits into the target values
    void cast(const LLVector3& pos, F32 range, F32 strength)
    {
        LL_PROFILE_ZONE_SCOPED_CATEGORY_PIPELINE;

        LLTimer cost;

        static std::vector<Candidate> cands;
        cands.clear();
        // The sun rays reach twice as far: a roof's shadow can come from a high eave
        const F32 radius = range * 2.f;
        const LLVector3 radius3(radius, radius, radius);
        for (LLViewerRegion* region : LLWorld::getInstance()->getRegionList())
        {
            for (U32 j : { (U32)LLViewerRegion::PARTITION_VOLUME, (U32)LLViewerRegion::PARTITION_BRIDGE })
            {
                LLSpatialPartition* part = region->getSpatialPartition(j);
                if (part && gPipeline.hasRenderType(part->mDrawableType))
                {
                    collect(part->mOctree, false, pos, radius3, cands);
                }
            }
        }

        Values target;

        // Every ray checks the time first: past CAST_BUDGET the cast stops, its partial result is dropped and the
        // last one stays (one frame's hitch at most, in a dense build where the 16 rays each walk thousands of faces)
        bool aborted = cost.getElapsedTimeF32() > CAST_BUDGET;
        auto ray = [&](const LLVector3& start, const LLVector3& end) -> F32
        {
            if (aborted || cost.getElapsedTimeF32() > CAST_BUDGET)
            {
                aborted = true;
                return -1.f;
            }
            return cast_ray(cands, start, end);
        };

        if (!cands.empty() && !aborted)
        {
            // Straight up
            const F32 up = ray(pos, pos + LLVector3(0.f, 0.f, range));

            // Level and 45 degrees up
            F32 level[NUM_LEVEL];
            S32 level_hits = 0;
            F32 hit_sum = 0.f;
            for (S32 i = 0; i < NUM_LEVEL; ++i)
            {
                const F32 a = F_TWO_PI * (F32)i / (F32)NUM_LEVEL;
                level[i] = ray(pos, pos + LLVector3(cosf(a), sinf(a), 0.f) * range);
                if (level[i] >= 0.f)
                {
                    ++level_hits;
                    hit_sum += level[i];
                }
            }
            S32 diag_hits = 0;
            for (S32 i = 0; i < NUM_DIAGONAL; ++i)
            {
                const F32 a = F_TWO_PI * ((F32)i + 0.5f) / (F32)NUM_DIAGONAL;
                LLVector3 dir(cosf(a), sinf(a), 1.f);
                dir.normalize();
                const F32 d = ray(pos, pos + dir * range);
                if (d >= 0.f)
                {
                    ++diag_hits;
                    hit_sum += d;
                }
            }

            // A ceiling: the up ray hits within 20 m, or most of the rays 45 degrees up do
            // (a skylight or an atrium straight overhead)
            const F32 ceil_max = llmin(range, 20.f);
            F32 ceiling = (up >= 0.f) ? 1.f - llsmoothstep(0.6f * ceil_max, ceil_max, up) : 0.f;
            ceiling = llmax(ceiling, llsmoothstep(0.5f, 1.f, (F32)diag_hits / (F32)NUM_DIAGONAL));

            // Walls: most of the level rays hit something
            const F32 walls = llsmoothstep(0.4f, 0.85f, (F32)level_hits / (F32)NUM_LEVEL);

            // Room radius: median level distance, misses at the range (a door or a window does
            // not shrink it)
            F32 sorted[NUM_LEVEL];
            for (S32 i = 0; i < NUM_LEVEL; ++i)
            {
                sorted[i] = (level[i] >= 0.f) ? level[i] : range;
            }
            std::sort(sorted, sorted + NUM_LEVEL);
            const F32 room = 0.5f * (sorted[NUM_LEVEL / 2 - 1] + sorted[NUM_LEVEL / 2]);

            // Sky seen from the camera: up counts twice, the 45 degree rays once, level rays a
            // quarter (the sky's light comes from above)
            const F32 sky_seen = (2.f * (up < 0.f ? 1.f : 0.f) + (F32)(NUM_DIAGONAL - diag_hits)
                                  + 0.25f * (F32)(NUM_LEVEL - level_hits))
                                 / (2.f + (F32)NUM_DIAGONAL + 0.25f * (F32)NUM_LEVEL);

            // The sheltered air: as far as the walls and posts around, or under a roof with
            // nothing around (a porch) about three times its height
            F32 shelter = 0.f;
            const S32 hit_count = level_hits + diag_hits;
            if (hit_count > 0)
            {
                shelter = hit_sum / (F32)hit_count;
            }
            else if (up >= 0.f)
            {
                shelter = 3.f * up;
            }

            // Sun or moon, whichever lights the fog (the shader's sun_up_factor)
            LLEnvironment& environment = LLEnvironment::instance();
            LLVector3 light = environment.getIsSunUp() ? environment.getSunDirection() : environment.getMoonDirection();
            light.normalize();
            LLVector3 side = light % LLVector3::z_axis;
            if (side.normalize() < 1e-3f)
            {
                side = LLVector3::x_axis;
            }
            S32 sun_hits = 0;
            for (S32 i = 0; i < NUM_SUN; ++i)
            {
                const LLVector3 start = pos + side * (0.75f * (F32)(i - 1));
                if (ray(start, start + light * radius) >= 0.f)
                {
                    ++sun_hits;
                }
            }

            target.mIndoor = llclamp(ceiling * walls * strength, 0.f, 1.f);
            target.mRoom = llclamp(room, 0.f, range);
            target.mShelter = llclamp(shelter, 0.f, range);
            target.mAmbient = llclamp((1.f - sky_seen) * strength, 0.f, 0.9f);
            target.mSun = llclamp((F32)sun_hits / (F32)NUM_SUN * strength, 0.f, 1.f);
        }

        if (aborted)
        {
            // over budget: the last result stays (outdoors before any), tried again after the longest interval
            // (mLastCastPos too, so moving on doesn't retry it every few frames)
            LL_WARNS_ONCE("Rendering") << "FSRenderHeightFogInteriors: a cast ran past its budget (" << cands.size()
                                       << " objects near the camera); the last result is kept" << LL_ENDL;
            sState.mLastCastPos = pos;
            sState.mCastTimer.reset();
            sState.mHaveCast = true;
            sState.mInterval = MAX_INTERVAL;
            return;
        }
        sState.mTarget = target;
        sState.mLastCastPos = pos;
        sState.mCastTimer.reset();
        sState.mHaveCast = true;

        // A cast that took t seconds is repeated no sooner than 100 t later (clamped to 0.25 s to 1 s). With the
        // interval's cap that is about 1% of the time only for casts under 10 ms; CAST_BUDGET bounds the rest.
        sState.mInterval = llclamp(cost.getElapsedTimeF32() * 100.f, MIN_INTERVAL, MAX_INTERVAL);
    }

    void update_frame()
    {
        const U32 frame = LLFrameTimer::getFrameCount();
        if (frame == sState.mLastFrame && sState.mHaveCast)
        {
            return;
        }
        sState.mLastFrame = frame;

        static LLCachedControl<F32> range_setting(gSavedSettings, "FSRenderHeightFogInteriorRange", 30.f);
        static LLCachedControl<F32> strength_setting(gSavedSettings, "FSRenderHeightFogInteriorStrength", 1.f);
        const F32 range = llclamp((F32)range_setting, 5.f, 64.f);
        const F32 strength = llclamp((F32)strength_setting, 0.f, 1.f);

        // A long gap since the last update (the feature was off, or the main view was not
        // rendered) snaps to the new values instead of fading
        F32 dt = sState.mFrameTimer.getElapsedTimeAndResetF32();
        if (dt > 1.f)
        {
            sState.mSnap = true;
        }

        const LLVector3 pos = LLViewerCamera::getInstance()->getOrigin();
        const F32 moved = (pos - sState.mLastCastPos).length();
        const F32 since = sState.mCastTimer.getElapsedTimeF32();
        if (moved > JUMP_SNAP)
        {
            sState.mSnap = true;
        }

        // Moving recasts sooner, but still no more often than half the cost-based interval
        if (!sState.mHaveCast || sState.mSnap || since >= sState.mInterval ||
            (moved > MOVE_RECAST && since >= llmax(0.1f, 0.5f * sState.mInterval)))
        {
            cast(pos, range, strength);
        }

        const F32 k = sState.mSnap ? 1.f : 1.f - expf(-llmax(dt, 0.f) / SMOOTH_TIME);
        sState.mSnap = false;

        Values& s = sState.mSmoothed;
        const Values& t = sState.mTarget;
        s.mIndoor += (t.mIndoor - s.mIndoor) * k;
        s.mRoom += (t.mRoom - s.mRoom) * k;
        s.mShelter += (t.mShelter - s.mShelter) * k;
        s.mAmbient += (t.mAmbient - s.mAmbient) * k;
        s.mSun += (t.mSun - s.mSun) * k;
    }

}

void FSFogInterior::uploadUniforms(LLGLSLShader& shader)
{
    if (!LLGLSLShader::sFSHeightFog)
    {
        return;
    }

    // The volumetric fog's grid (FSRenderVolumetricFog) is the other per pass, main view only fog value
    FSVolumetricFog::uploadUniforms(shader);

    static LLCachedControl<bool> enabled(gSavedSettings, "FSRenderHeightFogInteriors", false);
    // <ID:Weather>
    //if (!enabled || !FSFrameData::isScenePass())
    if (!enabled || !FSFrameData::isScenePass() || idWeatherFogWanted())
    // </ID:Weather>
    {
        // The plain fog: zero start, no sheltered stretch
        shader.uniform4f(sInterior, 0.f, 0.f, 0.f, 0.f);
        if (!enabled)
        {
            sState.mHaveCast = false; // snap to fresh values when turned back on
            sState.mSnap = true;
        }
        return;
    }

    update_frame();

    const Values& s = sState.mSmoothed;
    const F32 start = s.mIndoor * s.mRoom;
    // The sheltered stretch only matters while some light is kept out of it
    const F32 shelter_end = (s.mAmbient > 0.001f || s.mSun > 0.001f) ? llmax(s.mShelter, start) : start;
    shader.uniform4f(sInterior, start, shelter_end, s.mAmbient, s.mSun);
}

// FSRenderProbeInteriorMask: the roof map (see fsfoginterior.h and fsProbeInteriorMask in
// reflectionProbeF.glsl).
//
// GPU data: one R32F 2D texture of ROOF_SIZE x ROOF_SIZE texels, linear, repeating, read by the
// programs that sample the reflection probes on texture unit 48. The unit lies outside what LLRender
// and the shader manager hand out; the shader names it with a layout binding (and gets it as a sampler
// uniform too, for GLSL below 4.20). The other raw texture units are listed in fsaerialperspective.cpp.
//
// The map is toroidal in global coordinates: the cell at global metres (x, y) is texel (x mod 128,
// y mod 128), so as the camera moves only the tiles that come into the window are cleared and cast.
// Each texel holds the global height of the topmost opaque static surface over its cell within 64 m
// of the camera's height (or the land, if higher), or -10000 while not cast yet.
namespace
{
    const LLStaticHashedString sProbeInterior("fs_probe_interior");
    const LLStaticHashedString sProbeInteriorMat("fs_probe_interior_mat");
    const LLStaticHashedString sProbeInteriorWin("fs_probe_interior_win");
    const LLStaticHashedString sProbeInteriorMap("fs_probe_interior_map");

    constexpr GLuint ROOF_UNIT = 48;            // reflectionProbeF.glsl layout binding
    constexpr S32 ROOF_TILE = 8;                // cells per tile side
    constexpr S32 ROOF_TILES = 16;              // tiles per map side
    constexpr S32 ROOF_SIZE = ROOF_TILE * ROOF_TILES; // cells per map side, 1 m each
    constexpr F32 ROOF_MAP_M = (F32)ROOF_SIZE;  // the map's side in metres
    constexpr F32 ROOF_HALF_RANGE = 64.f;       // the down rays start this far above the camera's height and end as far below
    constexpr F64 ROOF_BAND_MOVE = 24.0;        // the camera moved this far up or down: the map starts over
    constexpr F32 ROOF_OPEN = -10000.f;         // not cast yet: nothing above anything
    constexpr F32 ROOF_FILL_BUDGET = 0.0008f;   // seconds per frame for casting while tiles are missing (at least one tile)
    constexpr F32 ROOF_REFRESH_AGE = 8.f;       // a cast tile is cast again after this many seconds, one tile per frame
    // The window reaches at least 56 m from the camera on every side (the camera's tile and 7 more, or 8);
    // the mask fades out before that, measured along x or y, whichever is farther
    constexpr F32 ROOF_FADE_START = 40.f;
    constexpr F32 ROOF_FADE_END = 52.f;
    constexpr F32 ROOF_NORMAL_OFFSET = 0.75f;   // the point looked up is moved this far off the surface, out of a wall's own cell
    constexpr F32 ROOF_FALLBACK = 0.2f;         // brightness of the fallback in a fully masked interior, relative to the sky probe's ambient

    struct RoofTile
    {
        S32 mX = INT_MIN;   // global tile coordinates it holds
        S32 mY = INT_MIN;
        F32 mCastTime = 0.f;
        bool mCast = false;
    };

    struct RoofState
    {
        std::vector<F32> mHeights;
        RoofTile mTiles[ROOF_TILES * ROOF_TILES];
        bool mTileDirty[ROOF_TILES * ROOF_TILES] = {};  // changed since the last upload (roof_upload sends only these)
        LLTimer mClock;
        LLVector3d mCamGlobal;
        F64 mBandZ = 0.0;
        U32 mLastFrame = U32_MAX;
        GLuint mTexture = 0;
        bool mHaveBand = false;
        bool mDirty = false;
        bool mFailed = false;
    };

    RoofState sRoof;

    S32 positive_mod(S32 a, S32 n)
    {
        const S32 r = a % n;
        return r < 0 ? r + n : r;
    }

    // Binds name on a unit LLRender doesn't track, leaving its own active unit as it was
    void roof_bind_untracked(GLuint name)
    {
        glActiveTexture(GL_TEXTURE0 + ROOF_UNIT);
        glBindTexture(GL_TEXTURE_2D, name);
        glActiveTexture(GL_TEXTURE0 + gGL.getCurrentTexUnitIndex());
    }

    void roof_reset()
    {
        if (sRoof.mTexture)
        {
            roof_bind_untracked(0);
            glDeleteTextures(1, &sRoof.mTexture);
        }
        sRoof.mTexture = 0;
        sRoof.mHeights.clear();
        for (RoofTile& tile : sRoof.mTiles)
        {
            tile = RoofTile();
        }
        std::fill(std::begin(sRoof.mTileDirty), std::end(sRoof.mTileDirty), false);
        sRoof.mHaveBand = false;
        sRoof.mDirty = false;
        sRoof.mLastFrame = U32_MAX;
    }

    // An unpack buffer left bound (texture streaming) would turn a data pointer into an offset:
    // unbound around the uploads, put back after
    GLint roof_unbind_unpack_buffer()
    {
        GLint unpack_buffer = 0;
        glGetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING, &unpack_buffer);
        if (unpack_buffer)
        {
            glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
        }
        return unpack_buffer;
    }

    void roof_restore_unpack_buffer(GLint unpack_buffer)
    {
        if (unpack_buffer)
        {
            glBindBuffer(GL_PIXEL_UNPACK_BUFFER, (GLuint)unpack_buffer);
        }
    }

    bool roof_ensure_texture()
    {
        if (sRoof.mTexture)
        {
            return true;
        }
        if (sRoof.mFailed)
        {
            return false;
        }
        if (sRoof.mHeights.size() != (size_t)(ROOF_SIZE * ROOF_SIZE))
        {
            sRoof.mHeights.assign((size_t)(ROOF_SIZE * ROOF_SIZE), ROOF_OPEN);
        }

        glGenTextures(1, &sRoof.mTexture);
        if (!sRoof.mTexture)
        {
            sRoof.mFailed = true;
            LL_WARNS("Rendering") << "FSRenderProbeInteriorMask: could not create the roof map" << LL_ENDL;
            return false;
        }

        const GLint unpack_buffer = roof_unbind_unpack_buffer();
        glActiveTexture(GL_TEXTURE0 + ROOF_UNIT);
        glBindTexture(GL_TEXTURE_2D, sRoof.mTexture);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_R32F, ROOF_SIZE, ROOF_SIZE, 0, GL_RED, GL_FLOAT, sRoof.mHeights.data());
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
        glActiveTexture(GL_TEXTURE0 + gGL.getCurrentTexUnitIndex());
        roof_restore_unpack_buffer(unpack_buffer);

        sRoof.mDirty = false;
        std::fill(std::begin(sRoof.mTileDirty), std::end(sRoof.mTileDirty), false);
        return true;
    }

    void roof_upload()
    {
        if (!sRoof.mDirty || !sRoof.mTexture)
        {
            return;
        }
        // Only the tiles that changed (a frame casts a few, the window's edge clears a row): each a ROOF_TILE square
        // read out of the whole map through the unpack row length. Past a quarter of the map, the map at once.
        S32 dirty = 0;
        for (bool d : sRoof.mTileDirty)
        {
            dirty += d ? 1 : 0;
        }
        const GLint unpack_buffer = roof_unbind_unpack_buffer();
        glActiveTexture(GL_TEXTURE0 + ROOF_UNIT);
        glBindTexture(GL_TEXTURE_2D, sRoof.mTexture);
        if (dirty == 0 || dirty > ROOF_TILES * ROOF_TILES / 4)
        {
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, ROOF_SIZE, ROOF_SIZE, GL_RED, GL_FLOAT, sRoof.mHeights.data());
        }
        else
        {
            glPixelStorei(GL_UNPACK_ROW_LENGTH, ROOF_SIZE);
            for (S32 slot = 0; slot < ROOF_TILES * ROOF_TILES; ++slot)
            {
                if (!sRoof.mTileDirty[slot])
                {
                    continue;
                }
                const S32 x = (slot % ROOF_TILES) * ROOF_TILE;
                const S32 y = (slot / ROOF_TILES) * ROOF_TILE;
                glTexSubImage2D(GL_TEXTURE_2D, 0, x, y, ROOF_TILE, ROOF_TILE, GL_RED, GL_FLOAT,
                                &sRoof.mHeights[(size_t)(y * ROOF_SIZE + x)]);
            }
            glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
        }
        glActiveTexture(GL_TEXTURE0 + gGL.getCurrentTexUnitIndex());
        roof_restore_unpack_buffer(unpack_buffer);
        sRoof.mDirty = false;
        std::fill(std::begin(sRoof.mTileDirty), std::end(sRoof.mTileDirty), false);
    }

    void roof_clear_tile(S32 slot_x, S32 slot_y)
    {
        for (S32 cy = 0; cy < ROOF_TILE; ++cy)
        {
            F32* row = &sRoof.mHeights[(size_t)((slot_y * ROOF_TILE + cy) * ROOF_SIZE + slot_x * ROOF_TILE)];
            std::fill(row, row + ROOF_TILE, ROOF_OPEN);
        }
        sRoof.mTileDirty[slot_y * ROOF_TILES + slot_x] = true;
        sRoof.mDirty = true;
    }

    // Casts the 64 down rays of one tile: the topmost opaque static surface over each cell, or the land
    void roof_cast_tile(S32 slot)
    {
        LL_PROFILE_ZONE_SCOPED_CATEGORY_PIPELINE;

        RoofTile& tile = sRoof.mTiles[slot];
        const S32 slot_x = slot % ROOF_TILES;
        const S32 slot_y = slot / ROOF_TILES;
        const F64 x0 = (F64)tile.mX * ROOF_TILE;
        const F64 y0 = (F64)tile.mY * ROOF_TILE;
        const F64 top_z = sRoof.mBandZ + ROOF_HALF_RANGE;

        // Static drawables over the tile (they keep agent space bounds), the whole height band.
        // Moving linksets (the bridge partition) are left out: vehicles are not roofs.
        const LLVector3d centre_global(x0 + 0.5 * ROOF_TILE, y0 + 0.5 * ROOF_TILE, sRoof.mBandZ);
        const LLVector3 centre = gAgent.getPosAgentFromGlobal(centre_global);
        const LLVector3 radius(0.5f * ROOF_TILE + 0.5f, 0.5f * ROOF_TILE + 0.5f, ROOF_HALF_RANGE);
        static std::vector<Candidate> cands;
        cands.clear();
        for (LLViewerRegion* region : LLWorld::getInstance()->getRegionList())
        {
            LLSpatialPartition* part = region->getSpatialPartition(LLViewerRegion::PARTITION_VOLUME);
            if (part && gPipeline.hasRenderType(part->mDrawableType))
            {
                collect(part->mOctree, false, centre, radius, cands);
            }
        }

        LLWorld* world = LLWorld::getInstance();
        for (S32 cy = 0; cy < ROOF_TILE; ++cy)
        {
            F32* row = &sRoof.mHeights[(size_t)((slot_y * ROOF_TILE + cy) * ROOF_SIZE + slot_x * ROOF_TILE)];
            for (S32 cx = 0; cx < ROOF_TILE; ++cx)
            {
                const LLVector3d top_global(x0 + (F64)cx + 0.5, y0 + (F64)cy + 0.5, top_z);
                F64 height = (F64)world->resolveLandHeightGlobal(top_global);
                if (!cands.empty())
                {
                    const LLVector3 top = gAgent.getPosAgentFromGlobal(top_global);
                    const LLVector3 bottom = top - LLVector3(0.f, 0.f, 2.f * ROOF_HALF_RANGE);
                    const F32 dist = cast_ray(cands, top, bottom);
                    if (dist >= 0.f)
                    {
                        height = llmax(height, top_z - (F64)dist);
                    }
                }
                row[cx] = (F32)height;
            }
        }

        tile.mCast = true;
        tile.mCastTime = sRoof.mClock.getElapsedTimeF32();
        sRoof.mTileDirty[slot] = true;
        sRoof.mDirty = true;
    }

    struct RoofPending
    {
        S32 mDist2;
        S32 mSlot;
    };

    // Once per frame, main view only: moves the window with the camera and casts what is missing
    void roof_update()
    {
        const U32 frame = LLFrameTimer::getFrameCount();
        if (frame == sRoof.mLastFrame)
        {
            return;
        }
        sRoof.mLastFrame = frame;

        if (!roof_ensure_texture() || LLWorld::getInstance()->getRegionList().empty())
        {
            return;
        }

        const LLVector3d cam = gAgent.getPosGlobalFromAgent(LLViewerCamera::getInstance()->getOrigin());
        sRoof.mCamGlobal = cam;

        // A height band of its own: from a skybox down to the ground (or back) the old roofs are wrong
        if (!sRoof.mHaveBand || fabs(cam.mdV[VZ] - sRoof.mBandZ) > ROOF_BAND_MOVE)
        {
            sRoof.mBandZ = cam.mdV[VZ];
            sRoof.mHaveBand = true;
            for (RoofTile& tile : sRoof.mTiles)
            {
                tile.mX = INT_MIN; // cleared below
            }
        }

        // The window: the camera's tile, 8 tiles before it and 7 after, on both axes
        const S32 cam_tx = (S32)floor(cam.mdV[VX] / ROOF_TILE);
        const S32 cam_ty = (S32)floor(cam.mdV[VY] / ROOF_TILE);
        const S32 tx0 = cam_tx - ROOF_TILES / 2;
        const S32 ty0 = cam_ty - ROOF_TILES / 2;
        for (S32 sy = 0; sy < ROOF_TILES; ++sy)
        {
            for (S32 sx = 0; sx < ROOF_TILES; ++sx)
            {
                const S32 tx = tx0 + positive_mod(sx - tx0, ROOF_TILES);
                const S32 ty = ty0 + positive_mod(sy - ty0, ROOF_TILES);
                RoofTile& tile = sRoof.mTiles[sy * ROOF_TILES + sx];
                if (tile.mX != tx || tile.mY != ty)
                {
                    tile.mX = tx;
                    tile.mY = ty;
                    tile.mCast = false;
                    roof_clear_tile(sx, sy);
                }
            }
        }

        // Missing tiles nearest the camera first, within the time budget; when none are missing,
        // the oldest tile once it is old enough (objects rezzed, moved or deleted)
        static std::vector<RoofPending> pending;
        pending.clear();
        S32 oldest = -1;
        F32 oldest_time = 0.f;
        for (S32 slot = 0; slot < ROOF_TILES * ROOF_TILES; ++slot)
        {
            const RoofTile& tile = sRoof.mTiles[slot];
            if (!tile.mCast)
            {
                const S32 dx = tile.mX - cam_tx;
                const S32 dy = tile.mY - cam_ty;
                pending.push_back({ dx * dx + dy * dy, slot });
            }
            else if (oldest < 0 || tile.mCastTime < oldest_time)
            {
                oldest = slot;
                oldest_time = tile.mCastTime;
            }
        }

        if (!pending.empty())
        {
            std::sort(pending.begin(), pending.end(),
                      [](const RoofPending& a, const RoofPending& b) { return a.mDist2 < b.mDist2; });
            LLTimer budget;
            for (const RoofPending& p : pending)
            {
                roof_cast_tile(p.mSlot);
                if (budget.getElapsedTimeF32() > ROOF_FILL_BUDGET)
                {
                    break;
                }
            }
        }
        else if (oldest >= 0 && sRoof.mClock.getElapsedTimeF32() - oldest_time > ROOF_REFRESH_AGE)
        {
            roof_cast_tile(oldest);
        }

        roof_upload();
    }
}

void FSFogInterior::uploadProbeInteriorMask(LLGLSLShader& shader)
{
    static LLCachedControl<bool> enabled(gSavedSettings, "FSRenderProbeInteriorMask", false);
    static LLCachedControl<F32> strength_setting(gSavedSettings, "FSRenderProbeInteriorMaskStrength", 0.8f);
    const F32 strength = llclamp((F32)strength_setting, 0.f, 1.f);
    if (!enabled || strength <= 0.f)
    {
        shader.uniform4f(sProbeInterior, 0.f, 0.f, 0.f, 0.f);
        if (!enabled && (sRoof.mTexture || !sRoof.mHeights.empty()))
        {
            roof_reset(); // frees the map; it is cast anew when turned back on
        }
        return;
    }

    if (FSFrameData::isScenePass())
    {
        roof_update();
    }

    if (!sRoof.mTexture || !sRoof.mHaveBand)
    {
        shader.uniform4f(sProbeInterior, 0.f, 0.f, 0.f, 0.f);
        return;
    }

    // View space to (map u, map v, global height): u and v in map repeats, so the texture's own wrap
    // finds the cell. The agent frame's origin is taken modulo the map in double precision first.
    const LLVector3d origin = gAgent.getPosGlobalFromAgent(LLVector3::zero);
    F64 off_x = fmod(origin.mdV[VX], (F64)ROOF_MAP_M);
    F64 off_y = fmod(origin.mdV[VY], (F64)ROOF_MAP_M);
    if (off_x < 0.0)
    {
        off_x += ROOF_MAP_M;
    }
    if (off_y < 0.0)
    {
        off_y += ROOF_MAP_M;
    }
    glm::mat4 to_map(1.f);
    to_map[0][0] = 1.f / ROOF_MAP_M;
    to_map[1][1] = 1.f / ROOF_MAP_M;
    to_map[3][0] = (F32)(off_x / ROOF_MAP_M);
    to_map[3][1] = (F32)(off_y / ROOF_MAP_M);
    to_map[3][2] = (F32)origin.mdV[VZ];
    // the inverse once per view: this runs for every program that samples the probes, in every pass
    static glm::mat4 s_view(0.f);
    static glm::mat4 s_inv_view(1.f);
    const glm::mat4 view = glm::make_mat4(gGLModelView);
    if (view != s_view)
    {
        s_view = view;
        s_inv_view = glm::inverse(view);
    }
    const glm::mat4 view_to_map = to_map * s_inv_view;

    // The main camera in the same units: the window is centred on it, in reflection probe passes too
    const F32 cam_u = (F32)((sRoof.mCamGlobal.mdV[VX] - origin.mdV[VX] + off_x) / ROOF_MAP_M);
    const F32 cam_v = (F32)((sRoof.mCamGlobal.mdV[VY] - origin.mdV[VY] + off_y) / ROOF_MAP_M);

    roof_bind_untracked(sRoof.mTexture);
    shader.uniform1i(sProbeInteriorMap, (GLint)ROOF_UNIT);
    shader.uniformMatrix4fv(sProbeInteriorMat, 1, GL_FALSE, glm::value_ptr(view_to_map));
    shader.uniform4f(sProbeInteriorWin, cam_u, cam_v, ROOF_FADE_START / ROOF_MAP_M, ROOF_FADE_END / ROOF_MAP_M);
    shader.uniform4f(sProbeInterior, strength, ROOF_FALLBACK, ROOF_MAP_M, ROOF_NORMAL_OFFSET);
}

void FSFogInterior::releaseGL()
{
    roof_reset();
    sRoof.mFailed = false;
}
