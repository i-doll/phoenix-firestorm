/**
 * @file fssceneimpostors.cpp
 * @brief Impostors for the far parts of the scene (FSRenderSceneImpostors)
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

#include "fsrender/geometry/fssceneimpostors.h"

#include "fsrender/core/pipeline_internal.h" // set_current_projection, addDeferredAttachments, the pipeline's includes
#include "fsrender/core/fsframedata.h"
#include "fsrender/core/fsrenderlifecycle.h"
#include "fsreversez.h"

#include "lldrawpool.h"
#include "llrendertarget.h"
#include "llspatialpartition.h"
#include "llviewercamera.h"
#include "llviewercontrol.h"
#include "llviewerregion.h"
#include "llviewershadermgr.h"
#include "llviewerwindow.h"

#include <algorithm>
#include <memory>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace
{
    // The states of a group being rebuilt: no card is made from it or drawn for it. Not IMAGE_DIRTY: LLSpatialGroup sets
    // it whenever a drawable over a metre joins the group, and nothing clears it (what used to, the image queue, is
    // gone), so it ruled out nearly every group for good. A rebuild changes the draw map, which the card's signature
    // follows, and the textures are taken again by the refresh (FSRenderSceneImpostorRefresh).
    constexpr U32 FS_SI_REBUILDING = LLSpatialGroup::GEOM_DIRTY | LLSpatialGroup::MESH_DIRTY | LLSpatialGroup::NEW_DRAWINFO |
                                     LLSpatialGroup::ALPHA_DIRTY;

    // A card is kept while it is wanted; one not drawn for this long is freed
    constexpr U32 FS_SI_UNUSED_FRAMES = 300;
    // Resolution of a card, in pixels on each side
    constexpr U32 FS_SI_MIN_RES = 32;
    constexpr U32 FS_SI_MAX_RES = 256;
    // The first card of a group is made again this long after it, for the textures that were still loading
    constexpr F32 FS_SI_FIRST_REFRESH = 4.f;

    struct Entry
    {
        LLPointer<LLSpatialGroup> mGroup;
        std::unique_ptr<LLRenderTarget> mTarget;
        LLVector3 mDir;             // unit direction from the camera to the group's centre when made
        F32 mDistance = 0.f;        // and the distance
        F32 mRadius = 0.f;          // the card's half size (the group's bounding sphere)
        F32 mDepthA = 0.f;          // the capture's depth row (impostorF.glsl's fs_imp_depth.xy)
        F32 mDepthB = 0.f;
        U64 mSignature = 0;         // the draw map it was made from
        F32 mMadeAt = 0.f;          // gFrameTimeSeconds
        U32 mCaptures = 0;
        U32 mWantedFrame = 0;       // the last frame the main view drew it or asked for it
        U32 mDrawnFrame = 0;        // the frame it is in the draw list for
        F32 mCost = 0.f;            // what the card saves (fs_si_signature), as of the last frame it was wanted
        glm::mat3 mViewRot{ 1.f };  // the capture's rotation from agent space to its eye space, the normals' space
        bool mValid = false;
    };

    struct Want
    {
        LLPointer<LLSpatialGroup> mGroup;
        F32 mPriority;
    };

    std::unordered_map<LLSpatialGroup*, std::unique_ptr<Entry>> sEntries;
    std::vector<Entry*> sDrawList;              // this frame's cards, in postSort's order
    U32 sDrawListFrame = 0;
    std::vector<Want> sWanted;                  // groups the last main view wanted a card made for
    std::unordered_set<LLSpatialGroup*> sWantedSet;
    LLSpatialGroup* sCapturing = nullptr;       // the group whose card fs_si_capture is making

    // What the main view did with the far groups it was given, summed and logged every few seconds
    struct Stats
    {
        U64 mFrames = 0;
        U64 mDrawn = 0;         // drawn by their card
        U64 mMixed = 0;         //   of which some faces were still drawn as geometry
        U64 mNear = 0;          // nearer than the distance
        U64 mDirty = 0;         // being rebuilt
        U64 mLarge = 0;         // too large on screen for a card that turns around its centre
        U64 mBlocked = 0;       // glow, water exclusion or rigged faces, or nothing the card covers
        U64 mPending = 0;       // no card yet, or one made from older geometry
        U64 mTurned = 0;        // the card is too far off the current view and its new one waits
        U64 mMade = 0;          // cards made
        U64 mFull = 0;          // frames a new card found every kept one in use by a group costing about as much
        F32 mSince = 0.f;
    };
    Stats sStats;
    constexpr F32 FS_SI_LOG_PERIOD = 10.f;

    void fs_si_log_stats()
    {
        if (sStats.mSince <= 0.f)
        {
            sStats.mSince = gFrameTimeSeconds;
            return;
        }
        if (gFrameTimeSeconds - sStats.mSince < FS_SI_LOG_PERIOD || sStats.mFrames == 0)
        {
            return;
        }
        const F64 f = (F64)sStats.mFrames;
        LL_INFOS("FSSceneImpostors") << "Per frame over " << sStats.mFrames << " frames: groups drawn by a card "
                                     << sStats.mDrawn / f << " (" << sStats.mMixed / f << " with some geometry kept), "
                                     << "cards made " << sStats.mMade / f << ", cards kept " << sEntries.size()
                                     << "; drawn as geometry: nearer than the distance " << sStats.mNear / f
                                     << ", being rebuilt " << sStats.mDirty / f << ", too large on screen "
                                     << sStats.mLarge / f << ", glow/water exclusion/rigged faces " << sStats.mBlocked / f
                                     << ", waiting for a card " << sStats.mPending / f << ", card turned too far "
                                     << sStats.mTurned / f << ", no room for a card " << sStats.mFull / f << LL_ENDL;
        sStats = Stats();
        sStats.mSince = gFrameTimeSeconds;
    }

    enum PassKind
    {
        PASS_COVERED,   // a lit opaque G-buffer pass: drawn into the card, and not drawn by the main view with it
        PASS_KEPT,      // faces of their own the card does not carry, still drawn as geometry beside it
        PASS_BLOCKING   // drawn over faces the card replaces, or not a static volume's: the group keeps its geometry
    };

    // Fullbright, blended alpha and the legacy emissive and blend materials are faces of their own, depth tested
    // against the card as against the geometry. Glow and the bump overlay draw over the same faces as their lit
    // pass, which the card no longer has at that exact depth; water exclusion surfaces cut the water.
    PassKind fs_si_pass_kind(U32 pass)
    {
        switch (pass)
        {
        case LLRenderPass::PASS_SIMPLE:
        case LLRenderPass::PASS_SHINY:
        case LLRenderPass::PASS_BUMP:
        case LLRenderPass::PASS_MATERIAL:
        case LLRenderPass::PASS_MATERIAL_ALPHA_MASK:
        case LLRenderPass::PASS_SPECMAP:
        case LLRenderPass::PASS_SPECMAP_MASK:
        case LLRenderPass::PASS_NORMMAP:
        case LLRenderPass::PASS_NORMMAP_MASK:
        case LLRenderPass::PASS_NORMSPEC:
        case LLRenderPass::PASS_NORMSPEC_MASK:
        case LLRenderPass::PASS_ALPHA_MASK:
        case LLRenderPass::PASS_GLTF_PBR:
        case LLRenderPass::PASS_GLTF_PBR_ALPHA_MASK:
            return PASS_COVERED;
        case LLRenderPass::PASS_FULLBRIGHT:
        case LLRenderPass::PASS_FULLBRIGHT_SHINY:
        case LLRenderPass::PASS_FULLBRIGHT_ALPHA_MASK:
        case LLRenderPass::PASS_ALPHA:
        case LLRenderPass::PASS_MATERIAL_ALPHA:
        case LLRenderPass::PASS_MATERIAL_ALPHA_EMISSIVE:
        case LLRenderPass::PASS_SPECMAP_BLEND:
        case LLRenderPass::PASS_SPECMAP_EMISSIVE:
        case LLRenderPass::PASS_NORMMAP_BLEND:
        case LLRenderPass::PASS_NORMMAP_EMISSIVE:
        case LLRenderPass::PASS_NORMSPEC_BLEND:
        case LLRenderPass::PASS_NORMSPEC_EMISSIVE:
            return PASS_KEPT;
        default:
            return PASS_BLOCKING;
        }
    }

    // The covered part of the draw map's shape, and whether the group can have a card at all (something covered,
    // nothing blocking). mixed: it has faces the card does not carry. Any rebuild of the group's geometry gives
    // new draw infos, so a card made from an older map is not used.
    // What a draw call costs, in triangles: the state changes and the driver's work per call. A far group of many
    // small faces costs more than its triangles alone
    constexpr F32 FS_SI_DRAW_COST = 1000.f;

    // Also what a card saves: the triangles and draws of the faces it covers
    bool fs_si_signature(LLSpatialGroup* group, U64& signature, bool& mixed, F32& cost)
    {
        U64 sig = 1469598103934665603ULL;
        bool any = false;
        mixed = false;
        cost = 0.f;
        for (LLSpatialGroup::draw_map_t::const_iterator it = group->mDrawMap.begin(); it != group->mDrawMap.end(); ++it)
        {
            if (it->second.empty())
            {
                continue;
            }
            const PassKind kind = fs_si_pass_kind(it->first);
            if (kind == PASS_BLOCKING)
            {
                return false;
            }
            if (kind == PASS_KEPT)
            {
                mixed = true;
                continue;
            }
            any = true;
            sig = (sig ^ (U64)it->first) * 1099511628211ULL;
            for (const LLPointer<LLDrawInfo>& info : it->second)
            {
                sig = (sig ^ (U64)(uintptr_t)info.get()) * 1099511628211ULL;
                sig = (sig ^ (U64)info->mCount) * 1099511628211ULL;
                cost += (F32)info->mCount / 3.f + FS_SI_DRAW_COST;
            }
        }
        signature = sig;
        return any;
    }

    U32 fs_si_resolution(F32 pixels, U32 current)
    {
        pixels = llclamp(pixels, (F32)FS_SI_MIN_RES, (F32)FS_SI_MAX_RES);
        if (current && (F32)current >= pixels * 0.85f && (F32)current <= pixels * 1.6f)
        {
            return current;
        }
        const U32 up = nhpo2((U32)ceilf(pixels));
        return llclamp((up > FS_SI_MIN_RES && (F32)(up / 2) >= pixels * 0.85f) ? up / 2 : up, FS_SI_MIN_RES, FS_SI_MAX_RES);
    }

    void fs_si_release(Entry& entry)
    {
        if (entry.mTarget)
        {
            entry.mTarget->release();
            entry.mTarget.reset();
        }
        entry.mValid = false;
    }

    // Entries taken out of sEntries this frame: postSort already handed this frame's draw list their cards (and left
    // their groups' own geometry out), and the cards are drawn after update, so they live until the next update
    std::vector<std::unique_ptr<Entry>> sRetired;

    void fs_si_retire(std::unique_ptr<Entry> entry)
    {
        if (std::find(sDrawList.begin(), sDrawList.end(), entry.get()) != sDrawList.end())
        {
            sRetired.push_back(std::move(entry));
        }
        else
        {
            fs_si_release(*entry);
        }
    }

    void fs_si_want(LLSpatialGroup* group, F32 priority)
    {
        if (sWantedSet.insert(group).second)
        {
            sWanted.push_back({ LLPointer<LLSpatialGroup>(group), priority });
        }
    }

    // Renders the group alone into the entry's G-buffer from the viewer camera's position, as generateImpostor does
    // an avatar: its draw infos only, through the same deferred pools, so the materials are the scene's own
    bool fs_si_capture(Entry& entry, LLSpatialGroup* group, const LLVector3& centre, F32 radius, const U64 signature)
    {
        LLPipeline& pipe = gPipeline;
        LLViewerCamera* viewer_camera = LLViewerCamera::getInstance();
        const LLVector3 origin = viewer_camera->getOrigin();
        LLVector3 to_centre = centre - origin;
        const F32 distance = to_centre.normalize();
        if (distance <= radius * 1.5f)
        {
            return false;
        }

        // pixels on screen across the card now, and a target that size
        const F32 pixels_per_radian = (F32)gViewerWindow->getWindowHeightRaw() / llmax(viewer_camera->getView(), 0.01f);
        const F32 half_angle = atanf(radius / distance);
        const U32 current = entry.mTarget && entry.mTarget->isComplete() ? entry.mTarget->getWidth() : 0;
        const U32 res = fs_si_resolution(2.f * half_angle * pixels_per_radian, current);
        if (!entry.mTarget)
        {
            entry.mTarget = std::make_unique<LLRenderTarget>();
        }
        LLRenderTarget& target = *entry.mTarget;
        if (!target.isComplete())
        {
            if (!target.allocate(res, res, GL_RGBA, true) || !addDeferredAttachments(target, true))
            {
                fs_si_release(entry);
                return false;
            }
        }
        else if (res != target.getWidth())
        {
            target.resize(res, res);
        }

        static LLCullResult result;
        result.clear();
        pipe.grabReferences(result);

        pipe.pushRenderTypeMask();
        // everything but the volumes: the group's draw map is all that is pushed, this keeps the face pools out
        pipe.clearRenderTypeMask(
            LLPipeline::RENDER_TYPE_SKY,
            LLPipeline::RENDER_TYPE_WL_SKY,
            LLPipeline::RENDER_TYPE_TERRAIN,
            LLPipeline::RENDER_TYPE_GRASS,
            LLPipeline::RENDER_TYPE_AVATAR,
            LLPipeline::RENDER_TYPE_CONTROL_AV,
            LLPipeline::RENDER_TYPE_TREE,
            LLPipeline::RENDER_TYPE_VOIDWATER,
            LLPipeline::RENDER_TYPE_WATER,
            LLPipeline::RENDER_TYPE_ALPHA_PRE_WATER,
            LLPipeline::RENDER_TYPE_PASS_GRASS,
            LLPipeline::RENDER_TYPE_HUD,
            LLPipeline::RENDER_TYPE_PARTICLES,
            LLPipeline::RENDER_TYPE_CLOUDS,
            LLPipeline::RENDER_TYPE_HUD_PARTICLES,
            LLPipeline::END_RENDER_TYPES);

        const S32 occlusion = LLPipeline::sUseOcclusion;
        LLPipeline::sUseOcclusion = 0;
        LLPipeline::sReflectionRender = false;
        LLPipeline::sShadowRender = true;
        LLPipeline::sImpostorRender = true;

        result.pushVisibleGroup(group);
        sCapturing = group; // postSort pushes only the passes the card covers
        pipe.stateSort(*viewer_camera, result);
        sCapturing = nullptr;

        LLCamera camera = *viewer_camera;
        camera.lookAt(origin, centre, viewer_camera->getUpAxis());

        // a square frustum just around the group's bounding sphere, near and far planes hugging it for the depth
        const F32 fov = half_angle * 2.f * RAD_TO_DEG;
        const F32 near_clip = llmax(distance - radius * 1.05f, 0.5f);
        const F32 far_clip = distance + radius * 1.05f;
        const glm::mat4 persp = glm::perspective(glm::radians(fov), 1.f, near_clip, far_clip);

        gGL.matrixMode(LLRender::MM_PROJECTION);
        gGL.pushMatrix();
        set_current_projection(persp);
        gGL.loadMatrix(glm::value_ptr(persp));
        const glm::mat4 depth_proj = FSReverseZ::depthProjection(persp);

        gGL.matrixMode(LLRender::MM_MODELVIEW);
        gGL.pushMatrix();
        F32 ogl_mat[16];
        camera.getOpenGLTransform(ogl_mat);
        const glm::mat4 mat = glm::make_mat4((GLfloat*)OGL_TO_CFR_ROTATION) * glm::make_mat4(ogl_mat);
        gGL.loadMatrix(glm::value_ptr(mat));
        set_current_modelview(mat);

        glClearColor(0.f, 0.f, 0.f, 0.f);
        gGL.setColorMask(true, true);
        target.bindTarget();
        target.clear();
        pipe.renderGeomDeferred(camera);
        target.flush();

        LLPipeline::sUseOcclusion = occlusion;
        LLPipeline::sReflectionRender = false;
        LLPipeline::sImpostorRender = false;
        LLPipeline::sShadowRender = false;
        pipe.popRenderTypeMask();

        gGL.matrixMode(LLRender::MM_PROJECTION);
        gGL.popMatrix();
        gGL.matrixMode(LLRender::MM_MODELVIEW);
        gGL.popMatrix();

        LLVertexBuffer::unbind();
        LLGLState::checkStates();

        entry.mDir = to_centre;
        entry.mDistance = distance;
        entry.mRadius = radius;
        entry.mDepthA = depth_proj[2][2];
        entry.mDepthB = depth_proj[3][2];
        entry.mViewRot = glm::mat3(mat);
        entry.mSignature = signature;
        entry.mMadeAt = gFrameTimeSeconds;
        ++entry.mCaptures;
        entry.mValid = true;
        return true;
    }

    FSRenderLifecycle::Registration sLifecycle("FSSceneImpostors", nullptr, &FSSceneImpostors::releaseAll);
}

bool FSSceneImpostors::enabled()
{
    static LLCachedControl<bool> scene_impostors(gSavedSettings, "FSRenderSceneImpostors", false);
    return scene_impostors && LLPipeline::sRenderDeferred;
}

bool FSSceneImpostors::covers(U32 pass)
{
    return fs_si_pass_kind(pass) == PASS_COVERED;
}

FSSceneImpostors::Passes FSSceneImpostors::passes(LLSpatialGroup* group, LLCamera& camera)
{
    if (sCapturing && group == sCapturing)
    {
        return Passes::Covered;
    }
    if (!enabled() || !FSFrameData::isMainView(gPipeline, camera) || LLViewerCamera::sCurCameraID != LLViewerCamera::CAMERA_WORLD)
    {
        return Passes::All;
    }

    const U32 frame = LLFrameTimer::getFrameCount();
    if (sDrawListFrame != frame)
    {
        sDrawList.clear();
        sDrawListFrame = frame;
        ++sStats.mFrames;
    }

    LLSpatialPartition* part = group->getSpatialPartition();
    if (!part || part->isBridge() || part->mPartitionType != LLViewerRegion::PARTITION_VOLUME)
    {
        return Passes::All;
    }

    // the nearest point of the group's objects must be past the distance
    static LLCachedControl<F32> min_distance(gSavedSettings, "FSRenderSceneImpostorDistance", 256.f);
    const LLVector4a* ext = group->getObjectExtents();
    LLVector4a eye;
    eye.load3(camera.getOrigin().mV);
    LLVector4a nearest;
    nearest.setMax(ext[0], eye);
    nearest.setMin(nearest, ext[1]);
    nearest.sub(eye);
    const F32 near_dist = nearest.getLength3().getF32();
    if (near_dist < llmax((F32)min_distance, 32.f))
    {
        ++sStats.mNear;
        return Passes::All;
    }
    if (group->hasState(FS_SI_REBUILDING))
    {
        ++sStats.mDirty;
        return Passes::All;
    }

    const LLVector4a* bounds = group->getObjectBounds();
    const F32 radius = bounds[1].getLength3().getF32();
    LLVector3 centre(bounds[0].getF32ptr());
    LLVector3 to_centre = centre - camera.getOrigin();
    const F32 distance = to_centre.normalize();
    // a card turns with the camera around its centre: only for groups small on screen
    if (radius < 0.25f || radius > distance * 0.3f || radius > 256.f)
    {
        ++sStats.mLarge;
        return Passes::All;
    }

    U64 signature = 0;
    bool mixed = false;
    F32 cost = 0.f;
    if (!fs_si_signature(group, signature, mixed, cost))
    {
        ++sStats.mBlocked;
        return Passes::All;
    }

    // the groups that cost the most to draw first: the cards are few, and the far groups many
    const F32 priority = cost;

    auto found = sEntries.find(group);
    Entry* entry = found != sEntries.end() ? found->second.get() : nullptr;
    if (!entry || !entry->mValid || entry->mSignature != signature || !entry->mTarget || !entry->mTarget->isComplete())
    {
        if (entry)
        {
            entry->mValid = entry->mValid && entry->mSignature == signature;
            entry->mWantedFrame = frame;
            entry->mCost = cost;
        }
        fs_si_want(group, priority);
        ++sStats.mPending;
        return Passes::All;
    }

    static LLCachedControl<F32> angle_deg(gSavedSettings, "FSRenderSceneImpostorAngle", 2.f);
    static LLCachedControl<F32> refresh(gSavedSettings, "FSRenderSceneImpostorRefresh", 30.f);
    const F32 angle = llclamp((F32)angle_deg, 0.25f, 15.f) * DEG_TO_RAD;
    const F32 cos_turn = to_centre * entry->mDir;
    const F32 ratio = distance / llmax(entry->mDistance, 0.01f);
    const F32 age = gFrameTimeSeconds - entry->mMadeAt;

    const bool stale = cos_turn < cosf(angle) || ratio < 0.9f || ratio > 1.1f ||
                       (entry->mCaptures == 1 && age > FS_SI_FIRST_REFRESH) || (refresh > 0.f && age > (F32)refresh);
    // past twice the turn, or a quarter nearer or further, the card no longer stands in for the group
    const bool usable = cos_turn >= cosf(llmin(angle * 2.f, F_PI_BY_TWO)) && ratio >= 0.8f && ratio <= 1.25f;

    entry->mWantedFrame = frame;
    entry->mCost = cost;
    if (stale)
    {
        fs_si_want(group, priority);
    }
    if (!usable)
    {
        ++sStats.mTurned;
        return Passes::All;
    }
    if (entry->mDrawnFrame != frame)
    {
        entry->mDrawnFrame = frame;
        sDrawList.push_back(entry);
        ++sStats.mDrawn;
        sStats.mMixed += mixed ? 1 : 0;
    }
    return Passes::Uncovered;
}

void FSSceneImpostors::update()
{
    for (std::unique_ptr<Entry>& entry : sRetired)
    {
        fs_si_release(*entry);
    }
    sRetired.clear();

    if (!enabled())
    {
        if (!sEntries.empty())
        {
            releaseAll();
        }
        sWanted.clear();
        sWantedSet.clear();
        return;
    }

    LL_PROFILE_ZONE_SCOPED_CATEGORY_PIPELINE;
    LL_PROFILE_GPU_ZONE("FS scene impostors");

    fs_si_log_stats();

    const U32 frame = LLFrameTimer::getFrameCount();

    // groups gone, or not wanted for a while
    for (auto it = sEntries.begin(); it != sEntries.end();)
    {
        Entry& entry = *it->second;
        if (entry.mGroup.isNull() || entry.mGroup->isDead() || frame - entry.mWantedFrame > FS_SI_UNUSED_FRAMES)
        {
            fs_si_retire(std::move(it->second));
            it = sEntries.erase(it);
        }
        else
        {
            ++it;
        }
    }

    if (sWanted.empty())
    {
        return;
    }

    static LLCachedControl<U32> max_cards(gSavedSettings, "FSRenderSceneImpostorMax", 128);
    static LLCachedControl<U32> per_frame(gSavedSettings, "FSRenderSceneImpostorUpdates", 2);
    const size_t cap = llclamp((U32)max_cards, 8U, 1024U);
    U32 budget = llclamp((U32)per_frame, 1U, 16U);

    std::sort(sWanted.begin(), sWanted.end(), [](const Want& a, const Want& b) { return a.mPriority > b.mPriority; });

    const LLVector3 origin = LLViewerCamera::getInstance()->getOrigin();
    bool full = false;      // no room for another new card this frame: only the kept ones are made again
    for (const Want& want : sWanted)
    {
        if (budget == 0)
        {
            break;
        }
        LLSpatialGroup* group = want.mGroup.get();
        if (!group || group->isDead() || group->hasState(FS_SI_REBUILDING))
        {
            continue;
        }
        auto found = sEntries.find(group);
        if (found == sEntries.end() && full)
        {
            continue;
        }
        U64 signature = 0;
        bool mixed = false;
        F32 cost = 0.f;
        if (!fs_si_signature(group, signature, mixed, cost))
        {
            continue;
        }

        if (found == sEntries.end())
        {
            if (sEntries.size() >= cap)
            {
                // Room from a card not wanted this frame or the last (the one wanted longest ago), else from the
                // cheapest group's, if this one costs clearly more: by a quarter, so two near alike don't take
                // turns. Wanted in cost order, so once that fails, no later group's does: the kept cards are still
                // made again (break stopped those too, and the cards went stale on screen).
                auto victim = sEntries.end();
                bool unwanted = false;
                for (auto it = sEntries.begin(); it != sEntries.end(); ++it)
                {
                    const Entry& e = *it->second;
                    const bool idle = frame - e.mWantedFrame >= 2;
                    if (victim == sEntries.end() || (idle && !unwanted) ||
                        (idle == unwanted && (idle ? e.mWantedFrame < victim->second->mWantedFrame
                                                   : e.mCost < victim->second->mCost)))
                    {
                        victim = it;
                        unwanted = idle;
                    }
                }
                if (victim == sEntries.end() || (!unwanted && cost < victim->second->mCost * 1.25f))
                {
                    ++sStats.mFull;
                    full = true;
                    continue;
                }
                fs_si_retire(std::move(victim->second));
                sEntries.erase(victim);
            }
            std::unique_ptr<Entry> created = std::make_unique<Entry>();
            created->mGroup = group;
            created->mWantedFrame = frame;
            created->mCost = cost;
            found = sEntries.emplace(group, std::move(created)).first;
        }

        const LLVector4a* bounds = group->getObjectBounds();
        const F32 radius = bounds[1].getLength3().getF32();
        const LLVector3 centre(bounds[0].getF32ptr());
        if ((centre - origin).length() <= radius * 1.5f)
        {
            continue;
        }
        if (fs_si_capture(*found->second, group, centre, radius, signature))
        {
            --budget;
            ++sStats.mMade;
        }
    }

    sWanted.clear();
    sWantedSet.clear();
}

void FSSceneImpostors::render(LLCamera& camera)
{
    if (sDrawList.empty() || sDrawListFrame != LLFrameTimer::getFrameCount() || !enabled() ||
        !FSFrameData::isMainView(gPipeline, camera))
    {
        return;
    }

    LLGLSLShader& shader = gDeferredImpostorProgram;
    if (!shader.isComplete())
    {
        return;
    }

    LL_PROFILE_ZONE_SCOPED_CATEGORY_PIPELINE;
    LL_PROFILE_GPU_ZONE("FS scene impostor cards");

    static LLStaticHashedString s_depth_map("fs_impostor_depth");
    static LLStaticHashedString s_imp_depth("fs_imp_depth");
    static LLStaticHashedString s_keep("fs_imp_keep_gbuffer");
    static LLStaticHashedString s_fade("fs_impostor_fade");
    static LLStaticHashedString s_normal_rot("fs_imp_normal_rot");

    const S32 specular_channel = shader.enableTexture(LLViewerShaderMgr::SPECULAR_MAP);
    const S32 normal_channel = shader.enableTexture(LLViewerShaderMgr::NORMAL_MAP);
    const S32 diffuse_channel = shader.enableTexture(LLViewerShaderMgr::DIFFUSE_MAP);
    shader.bind();
    shader.setMinimumAlpha(0.01f);

    const S32 depth_unit = shader.mActiveTextureChannels;
    const bool have_depth_unit = depth_unit < llmin(gGLManager.mNumTextureImageUnits, (S32)LL_NUM_TEXTURE_LAYERS) &&
                                 shader.getUniformLocation(s_imp_depth) >= 0 && shader.getUniformLocation(s_keep) >= 0;
    if (have_depth_unit && specular_channel > -1 && normal_channel > -1)
    {
        shader.uniform1i(s_depth_map, depth_unit);
        shader.uniform1f(s_keep, 1.f);
        shader.uniform1f(s_fade, 0.f);

        gGL.matrixMode(LLRender::MM_MODELVIEW);
        gGL.loadMatrix(gGLModelView);
        gGLLastMatrix = NULL;

        LLGLDepthTest depth(GL_TRUE, GL_TRUE);
        LLGLDisable blend(GL_BLEND);
        LLGLDisable cull(GL_CULL_FACE);

        LLViewerCamera* viewer_camera = LLViewerCamera::getInstance();
        const LLVector3 origin = viewer_camera->getOrigin();
        const LLVector3 up_axis = viewer_camera->getUpAxis();
        gGL.color4f(1.f, 1.f, 1.f, 1.f);
        const glm::mat3 view_rot = glm::mat3(glm::make_mat4(gGLModelView));
        const GLint normal_rot_loc = shader.getUniformLocation(s_normal_rot);

        for (Entry* entry : sDrawList)
        {
            if (!entry->mValid || !entry->mTarget || !entry->mTarget->isComplete() || entry->mGroup.isNull() ||
                entry->mGroup->isDead() || entry->mTarget->getNumTextures() < 3 || !entry->mTarget->getDepth())
            {
                continue;
            }
            LLRenderTarget& target = *entry->mTarget;
            const LLVector3 pos(entry->mGroup->getObjectBounds()[0].getF32ptr());
            LLVector3 at = pos - origin;
            at.normalize();
            LLVector3 left = up_axis % at;
            left.normalize();
            LLVector3 up = at % left;
            left *= entry->mRadius;
            up *= entry->mRadius;

            // point sampled like the others: about a texel a pixel, and filtered, the edges took in the black around
            target.bindTexture(0, diffuse_channel, LLTexUnit::TFO_POINT);
            target.bindTexture(1, specular_channel, LLTexUnit::TFO_POINT);
            target.bindTexture(2, normal_channel, LLTexUnit::TFO_POINT);
            gGL.getTexUnit(depth_unit)->bindManual(LLTexUnit::TT_TEXTURE, target.getDepth());
            // the depth offsets reach as far as the group's radius (avatars keep impostorF.glsl's 4 m)
            shader.uniform4f(s_imp_depth, entry->mDepthA, entry->mDepthB, entry->mDistance, llmax(entry->mRadius, 1.01f));
            if (normal_rot_loc >= 0)
            {
                // capture eye space to agent space, then into this view's (rotations: the transpose inverts)
                const glm::mat3 rot = view_rot * glm::transpose(entry->mViewRot);
                glUniformMatrix3fv(normal_rot_loc, 1, GL_FALSE, glm::value_ptr(rot));
            }

            gGL.begin(LLRender::TRIANGLES);
            {
                gGL.texCoord2f(0.f, 0.f);
                gGL.vertex3fv((pos + left - up).mV);
                gGL.texCoord2f(1.f, 0.f);
                gGL.vertex3fv((pos - left - up).mV);
                gGL.texCoord2f(1.f, 1.f);
                gGL.vertex3fv((pos - left + up).mV);

                gGL.texCoord2f(0.f, 0.f);
                gGL.vertex3fv((pos + left - up).mV);
                gGL.texCoord2f(1.f, 1.f);
                gGL.vertex3fv((pos - left + up).mV);
                gGL.texCoord2f(0.f, 1.f);
                gGL.vertex3fv((pos + left + up).mV);
            }
            gGL.end();
            gGL.flush();
        }

        shader.uniform1f(s_keep, 0.f);
        shader.uniform4f(s_imp_depth, 0.f, 0.f, 0.f, 0.f);
        gGL.getTexUnit(depth_unit)->unbind(LLTexUnit::TT_TEXTURE);
    }

    shader.disableTexture(LLViewerShaderMgr::NORMAL_MAP);
    shader.disableTexture(LLViewerShaderMgr::SPECULAR_MAP);
    shader.disableTexture(LLViewerShaderMgr::DIFFUSE_MAP);
    shader.unbind();
    LLVertexBuffer::unbind();
}

void FSSceneImpostors::releaseAll()
{
    for (auto& it : sEntries)
    {
        fs_si_release(*it.second);
    }
    sEntries.clear();
    for (std::unique_ptr<Entry>& entry : sRetired)
    {
        fs_si_release(*entry);
    }
    sRetired.clear();
    sDrawList.clear();
    sWanted.clear();
    sWantedSet.clear();
}
