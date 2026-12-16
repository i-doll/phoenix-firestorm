/**
 * @file pipeline_sunshadow.cpp
 * @brief Rendering pipeline: sun shadow cascades. Split from pipeline.cpp (2026-12-03, render-architecture), code moved unchanged.
 *
 * $LicenseInfo:firstyear=2005&license=viewerlgpl$
 * Second Life Viewer Source Code
 * Copyright (C) 2010, Linden Research, Inc.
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
 * Linden Research, Inc., 945 Battery Street, San Francisco, CA  94111  USA
 * $/LicenseInfo$
 */


#include "llviewerprecompiledheaders.h"

#include "fsrender/core/pipeline_internal.h"
#include "fsrender/shadows/pipeline_shadows_internal.h"

// ---- pipeline.cpp lines 21091-23097 (from shadowGroupInCascade) ----
// </FS:Trish>

// <FS:Trish> The union cull also takes the groups of every spatial bridge it reaches (moving linksets,
// vehicles, attachments, animesh): LLSpatialBridge::setVisible marks their whole octree not culled. Those
// groups keep their bounds in the bridge's own space, so testing them against the agent space cascade
// frustum kept or dropped them by chance. Test the bridge's agent space extents for them instead.
static bool shadowGroupInCascade(LLSpatialGroup* group, LLCamera& cam)
{
    LLSpatialPartition* part = group->getSpatialPartition();
    LLSpatialBridge* bridge = part ? part->asBridge() : nullptr;
    if (bridge)
    {
        const LLVector4a* exts = bridge->getSpatialExtents();
        LLVector4a center;
        center.setAdd(exts[0], exts[1]);
        center.mul(0.5f);
        LLVector4a size;
        size.setSub(exts[1], exts[0]);
        size.mul(0.5f);
        return cam.AABBInFrustum(center, size) > 0;
    }
    return cam.AABBInFrustum(group->getObjectBounds()[0], group->getObjectBounds()[1]) > 0;
}

// FSRenderAvatarShadowCascades: the avatar a shadow caster belongs to (an attachment's wearer, an animated
// object's control avatar, or the avatar itself), as LLSpatialBridge::setVisible works it out
static const LLVOAvatar* fs_shadow_caster_avatar(LLDrawable* drawable)
{
    LLViewerObject* vobj = drawable ? drawable->getVObj().get() : nullptr;
    LLViewerObject* root = vobj ? vobj->getRootEdit() : nullptr;
    if (!root)
    {
        return nullptr;
    }
    if (root->isAttachment())
    {
        return root->getAvatar();
    }
    if (root->isAnimatedObject())
    {
        return root->getControlAvatar();
    }
    return root->isAvatar() ? root->asAvatar() : nullptr;
}

// Whether a cascade leaves out this caster: another avatar's drawable, attachment or animesh in a cascade past
// FSRenderAvatarShadowCascades. Dropped here, before the cascade sorts and records them, rather than per draw.
static bool fs_cascade_drops_caster(bool drop_avatars, LLDrawable* drawable)
{
    if (!drop_avatars)
    {
        return false;
    }
    const LLVOAvatar* avatar = fs_shadow_caster_avatar(drawable);
    return avatar && !avatar->isSelf();
}

static bool fs_cascade_drops_group(bool drop_avatars, LLSpatialGroup* group)
{
    if (!drop_avatars)
    {
        return false;
    }
    LLSpatialPartition* part = group->getSpatialPartition();
    LLSpatialBridge* bridge = part ? part->asBridge() : nullptr;
    return bridge && fs_cascade_drops_caster(true, bridge);
}

static bool fs_cascade_drops_avatars(S32 cascade)
{
    static LLCachedControl<U32> cascades(gSavedSettings, "FSRenderAvatarShadowCascades", 4);
    return !gCubeSnapshot && cascade >= (S32)cascades;
}
// </FS:Trish>

// Re-bucket a shared sun-shadow cull (produced by a single union octree walk) down to one
// cascade: copy the union's visible/drawable groups whose object bounds intersect this
// cascade's frustum into `dst` (the same AABBInFrustumObjectBounds test the per-cascade
// cull uses, so the geometry matches mode 0 exactly), then pass the small individual-
// drawable and bridge lists through unfiltered. stateSort then builds the cascade's render
// map from `dst`. Lets RenderShadowCullMode 1 share one octree walk across all cascades.
//static void bucketShadowCull(LLCullResult& src, LLCamera& cam, LLCullResult& dst)
static void bucketShadowCull(LLCullResult& src, LLCamera& cam, LLCullResult& dst, F32 min_caster_size, S32 cascade) // <FS:Trish/>
{
    dst.clear();
    const bool drop_avatars = fs_cascade_drops_avatars(cascade); // <FS:Trish/> FSRenderAvatarShadowCascades

    // <FS:Trish> Every cascade walks all of the union's groups, which are all over the heap: start loading
    // each group's flags and bounds a few groups ahead, so the tests don't wait on memory
    auto prefetch_group = [](LLCullResult::sg_iterator ahead)
    {
        _mm_prefetch((const char*)*ahead, _MM_HINT_T0);
        _mm_prefetch((const char*)(*ahead)->getObjectBounds(), _MM_HINT_T0);
    };
    // </FS:Trish>
    for (LLCullResult::sg_iterator i = src.beginVisibleGroups(), end = src.endVisibleGroups(); i != end; ++i)
    {
        // <FS:Trish>
        if (end - i > 8)
        {
            prefetch_group(i + 8);
        }
        // </FS:Trish>
        LLSpatialGroup* group = *i;
        // <FS:Trish>
        //if (!group->isDead() &&
        //    cam.AABBInFrustum(group->getObjectBounds()[0], group->getObjectBounds()[1]) > 0)
        if (!group->isDead() &&
            !LLPipeline::isShadowCasterTooSmall(group, min_caster_size) &&
            !fs_cascade_drops_group(drop_avatars, group) &&
            shadowGroupInCascade(group, cam) &&
            !FSShadowCasterCulling::culls(cascade, group)) // FSPerfShadowCasterCulling: its shadow reaches nothing in view
        // </FS:Trish>
        {
            dst.pushVisibleGroup(group);
        }
    }

    for (LLCullResult::sg_iterator i = src.beginDrawableGroups(), end = src.endDrawableGroups(); i != end; ++i)
    {
        // <FS:Trish>
        if (end - i > 8)
        {
            prefetch_group(i + 8);
        }
        // </FS:Trish>
        LLSpatialGroup* group = *i;
        // <FS:Trish>
        //if (!group->isDead() &&
        //    cam.AABBInFrustum(group->getObjectBounds()[0], group->getObjectBounds()[1]) > 0)
        if (!group->isDead() &&
            !LLPipeline::isShadowCasterTooSmall(group, min_caster_size) &&
            !fs_cascade_drops_group(drop_avatars, group) &&
            shadowGroupInCascade(group, cam) &&
            !FSShadowCasterCulling::culls(cascade, group)) // FSPerfShadowCasterCulling: its shadow reaches nothing in view
        // </FS:Trish>
        {
            dst.pushDrawableGroup(group);
        }
    }

    // Individual drawables and spatial bridges (attachments/animesh) are few; pass them
    // through unfiltered -- conservative (they render into every cascade) but correct.
    for (LLCullResult::drawable_iterator i = src.beginVisibleList(), end = src.endVisibleList(); i != end; ++i)
    {
        // <FS:Trish>
        //dst.pushDrawable(*i);
        if (!fs_cascade_drops_caster(drop_avatars, *i))
        {
            dst.pushDrawable(*i);
        }
        // </FS:Trish>
    }

    for (LLCullResult::bridge_iterator i = src.beginVisibleBridge(), end = src.endVisibleBridge(); i != end; ++i)
    {
        // <FS:Trish>
        //dst.pushBridge(*i);
        if (!fs_cascade_drops_caster(drop_avatars, *i))
        {
            dst.pushBridge(*i);
        }
        // </FS:Trish>
    }
}

// <FS:Trish> FSPerfShadowSharedStateSort: bucketShadowCull over the shared sort's copy of the union's visible
// groups (the same groups in the same order), which also appends each taken group's draw infos to the
// cascade's render map, as the cascade's postSort would have.
static void fs_bucket_shared_shadow_cull(LLCullResult& src, LLCamera& cam, LLCullResult& dst, F32 min_caster_size, S32 cascade)
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_PIPELINE;
    FS_RECORD_BLOCK_TIME(FTM_FS_SHADOW_CASCADE_FILTER);
    dst.clear();
    const bool drop_avatars = fs_cascade_drops_avatars(cascade); // FSRenderAvatarShadowCascades

    const FSSharedShadowGroup* groups = sFSSharedShadowGroups.data();
    const size_t group_count = sFSSharedShadowGroups.size();
    const std::pair<U32, LLDrawInfo*>* infos = sFSSharedShadowInfos.data();
    U64 pushed = 0;
    for (size_t n = 0; n < group_count; ++n)
    {
        if (n + 8 < group_count)
        {
            _mm_prefetch((const char*)groups[n + 8].mGroup, _MM_HINT_T0);
            _mm_prefetch((const char*)groups[n + 8].mGroup->getObjectBounds(), _MM_HINT_T0);
        }
        const FSSharedShadowGroup& entry = groups[n];
        LLSpatialGroup* group = entry.mGroup;
        if (!group->isDead() &&
            !LLPipeline::isShadowCasterTooSmall(group, min_caster_size) &&
            !fs_cascade_drops_group(drop_avatars, group) &&
            shadowGroupInCascade(group, cam) &&
            !FSShadowCasterCulling::culls(cascade, group)) // FSPerfShadowCasterCulling: its shadow reaches nothing in view
        {
            dst.pushVisibleGroup(group);
            for (U32 k = entry.mBegin; k < entry.mEnd; ++k)
            {
                dst.pushDrawInfo(infos[k].first, infos[k].second);
            }
            pushed += entry.mEnd - entry.mBegin;
        }
    }
    ++sFSSharedShadowStatCascades;
    sFSSharedShadowStatCascadeInfos += pushed;

    // the rest exactly as bucketShadowCull
    for (LLCullResult::sg_iterator i = src.beginDrawableGroups(), end = src.endDrawableGroups(); i != end; ++i)
    {
        LLSpatialGroup* group = *i;
        if (!group->isDead() &&
            !LLPipeline::isShadowCasterTooSmall(group, min_caster_size) &&
            !fs_cascade_drops_group(drop_avatars, group) &&
            shadowGroupInCascade(group, cam) &&
            !FSShadowCasterCulling::culls(cascade, group)) // FSPerfShadowCasterCulling: its shadow reaches nothing in view
        {
            dst.pushDrawableGroup(group);
        }
    }
    for (LLCullResult::drawable_iterator i = src.beginVisibleList(), end = src.endVisibleList(); i != end; ++i)
    {
        if (!fs_cascade_drops_caster(drop_avatars, *i))
        {
            dst.pushDrawable(*i);
        }
    }
    for (LLCullResult::bridge_iterator i = src.beginVisibleBridge(), end = src.endVisibleBridge(); i != end; ++i)
    {
        if (!fs_cascade_drops_caster(drop_avatars, *i))
        {
            dst.pushBridge(*i);
        }
    }
}
// </FS:Trish>

// <FS:Trish> FSRenderShadowReduceWhileMoving: while the camera turns or travels fast, the sun cascades
// past the first leave out more of the small casters, and the far ones the alpha masked casters, whose
// shadows can't be made out in motion. Everything is back a quarter second after the camera settles.
// Skipping cascade updates instead would show the stale map's edge, as cascades are picked by depth only.
// sFSShadowCameraMoving is declared near the top of this file.

static void fs_update_shadow_camera_motion(const LLCamera& camera)
{
    // the motion itself is worked out by fs_update_camera_motion(), once a frame
    static LLCachedControl<bool> reduce_while_moving(gSavedSettings, "FSRenderShadowReduceWhileMoving", false);
    sFSShadowCameraMoving = reduce_while_moving && sFSCameraMovingFast;
    // FSRenderMovingShadowReduce: while walking, running or turning gently (FSRenderLighterWhileMoving), the far
    // cascades leave out casters twice (not four times) as small, and keep their alpha masked casters
    sFSShadowCameraWalking = !sFSShadowCameraMoving && FSMoving::shadowReduce();
}

// How many times RenderShadowMinCasterTexels a caster must span to be drawn into a sun cascade.
// Also used by FSPerfParallelShadowCull (fsparallelcull.cpp).
F32 fs_shadow_cascade_caster_scale(S32 cascade)
{
    static LLCachedControl<F32> far_caster_scale(gSavedSettings, "FSRenderShadowFarCascadeMinCasterScale", 1.f);
    F32 scale = cascade >= 2 ? llclamp((F32)far_caster_scale, 1.f, 16.f) : 1.f;
    if (sFSShadowCameraMoving && cascade >= 1 && !gCubeSnapshot)
    {
        scale *= 4.f;
    }
    else if (sFSShadowCameraWalking && cascade >= 2 && !gCubeSnapshot)
    {
        scale *= 2.f;
    }
    return scale;
}
// </FS:Trish>

// <FS:Trish> FSRenderMovingShadowHold: whether a far cascade's held map (drawn on an earlier frame, with the light
// space projection still in mShadowProjection and mShadowModelview) covers what this frame's view needs from it:
// the visible shadow receivers in its slice of the view, between the split distances it was drawn for, as the
// cascade loop gathers them. They must project inside the map with four texels to spare for the shadow filter,
// and inside its depth range. A sun or moon map is fixed in the world, so whatever falls inside it gets the right
// shadow, from the casters as they were when it was drawn (the interval's lag, as before). When they don't fit,
// why says how, and the caller renders every cascade. Leaves the main view's matrices current.
bool LLPipeline::fsFarCascadeStillFits(S32 cascade, const LLCamera& camera, F32 near_dist, F32 far_dist, const LLVector3& light_dir,
                                       const glm::mat4& main_view, const glm::mat4& main_proj, U32& why)
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_PIPELINE;
    if (cascade < 0 || cascade > 3 || !(near_dist > 0.f) || !(far_dist > near_dist))
    {
        why = FSMoving::FORCE_SLICE;
        return false;
    }

    // the slice's frustum, as the cascade loop builds it
    set_current_modelview(main_view);
    set_current_projection(main_proj);
    LLCamera shadow_cam = camera;
    shadow_cam.setFar(16.f);
    LLViewerCamera::updateFrustumPlanes(shadow_cam, false, false, true);
    LLVector3* frust = shadow_cam.mAgentFrustum;
    const LLVector3 eye = camera.getOrigin();
    const LLVector3 pn = shadow_cam.getAtAxis();
    for (U32 i = 0; i < 4; i++)
    {
        LLVector3 delta = frust[i + 4] - eye;
        delta += (frust[i + 4] - frust[(i + 2) % 4 + 4]) * 0.05f;
        delta.normVec();
        const F32 dp = delta * pn;
        if (!(dp > 1e-4f))
        {
            why = FSMoving::FORCE_SLICE;
            return false;
        }
        // <FS:Trish> FSRenderShadowCascadeBand: as the cascade loop
        frust[i] = eye + (delta * near_dist * (1.f - FSShadowBias::cascadeBand())) / dp;
        frust[i + 4] = eye + (delta * far_dist * (1.f + FSShadowBias::cascadeBand())) / dp;
        // </FS:Trish>
    }
    shadow_cam.calcAgentFrustumPlanes(frust);
    shadow_cam.mFrustumCornerDist = 0.f;

    if (!sFSCascadeHasProj[cascade])
    {
        // checked before the receivers are gathered (the answer is the same whatever they are, unless there are none)
        std::vector<LLVector3> fp;
        LLVector3 min, max;
        if (!getVisiblePointCloud(shadow_cam, min, max, fp, light_dir))
        {
            return true; // nothing in the slice to receive its shadows
        }
        why = FSMoving::FORCE_NO_MAP;
        return false;
    }

    const glm::mat4 clip = mShadowProjection[cascade] * mShadowModelview[cascade];
    const F32 pad_x = 8.f / (F32)llmax(mRT->shadow[cascade].getWidth(), 1U);
    const F32 pad_y = 8.f / (F32)llmax(mRT->shadow[cascade].getHeight(), 1U);
    auto fits = [&](const LLVector3* points, size_t count, U32& reason) -> bool
    {
        for (size_t i = 0; i < count; ++i)
        {
            const LLVector3& p = points[i];
            const glm::vec4 c = clip * glm::vec4(p.mV[VX], p.mV[VY], p.mV[VZ], 1.f);
            if (!(c.w > 1e-6f))
            {
                reason = FSMoving::FORCE_SLICE;
                return false;
            }
            const F32 x = c.x / c.w;
            const F32 y = c.y / c.w;
            const F32 z = c.z / c.w;
            if (!(fabsf(x) <= 1.f - pad_x) || !(fabsf(y) <= 1.f - pad_y))
            {
                reason = FSMoving::FORCE_SLICE;
                return false;
            }
            if (!(z >= -1.f && z <= 1.f))
            {
                reason = FSMoving::FORCE_DEPTH;
                return false;
            }
        }
        return true;
    };

    // The slice's eight corners first: every receiver in it lies inside them, so when they fit, the receivers do,
    // without walking every octree for them (twice a frame with both far cascades held, unless the camera cull
    // gathered the receiver bounds, FSPerfShadowPointCloudFromCull)
    U32 corner_reason = 0;
    if (fits(frust, 8, corner_reason))
    {
        return true;
    }

    // the visible receivers in the slice, as the cascade loop gathers them
    std::vector<LLVector3> fp;
    LLVector3 min, max;
    if (!getVisiblePointCloud(shadow_cam, min, max, fp, light_dir))
    {
        return true; // nothing in the slice to receive its shadows
    }
    return fp.empty() || fits(fp.data(), fp.size(), why);
}
// </FS:Trish>

void LLPipeline::generateSunShadow(LLCamera& camera)
{
    if (!sRenderDeferred || RenderShadowDetail <= 0)
    {
        return;
    }

    LL_PROFILE_ZONE_SCOPED_CATEGORY_PIPELINE; //LL_RECORD_BLOCK_TIME(FTM_GEN_SUN_SHADOW);
    LL_PROFILE_GPU_ZONE("generateSunShadow");
    // <FS:Trish> FSRenderReverseZ: the shadow maps are drawn, cleared and compared with the standard depth
    // convention (their orthographic depth is linear, a reversed float buffer gains them nothing), so the
    // shadow lookups, biases and polygon offsets stay as they are. The camera's views go back to reverse-Z
    // when this ends.
    FSReverseZ::StandardScope fs_standard_depth;
    // </FS:Trish>

    LLDisableOcclusionCulling no_occlusion;

    // <FS:Trish> Avatar shadow distance is measured from the main camera, also during probe captures
    if (!gCubeSnapshot)
    {
        sShadowDistanceOrigin = camera.getOrigin();
        fs_update_shadow_camera_motion(camera); // FSRenderShadowReduceWhileMoving
    }
    // </FS:Trish>

    bool skip_avatar_update = false;
    if (!isAgentAvatarValid() || gAgentCamera.getCameraAnimating() || gAgentCamera.getCameraMode() != CAMERA_MODE_MOUSELOOK || !LLVOAvatar::sVisibleInFirstPerson)
    {
        skip_avatar_update = true;
    }

    if (!skip_avatar_update)
    {
        gAgentAvatarp->updateAttachmentVisibility(CAMERA_MODE_THIRD_PERSON);
    }

    glm::mat4 last_modelview = get_last_modelview();
    glm::mat4 last_projection = get_last_projection();

    pushRenderTypeMask();
    andRenderTypeMask(LLPipeline::RENDER_TYPE_SIMPLE,
                    LLPipeline::RENDER_TYPE_ALPHA,
                    LLPipeline::RENDER_TYPE_ALPHA_PRE_WATER,
                    LLPipeline::RENDER_TYPE_ALPHA_POST_WATER,
                    LLPipeline::RENDER_TYPE_GRASS,
                    LLPipeline::RENDER_TYPE_GLTF_PBR,
                    LLPipeline::RENDER_TYPE_FULLBRIGHT,
                    LLPipeline::RENDER_TYPE_BUMP,
                    LLPipeline::RENDER_TYPE_VOLUME,
                    LLPipeline::RENDER_TYPE_AVATAR,
                    LLPipeline::RENDER_TYPE_CONTROL_AV,
                    LLPipeline::RENDER_TYPE_TREE,
                    LLPipeline::RENDER_TYPE_TERRAIN,
                    LLPipeline::RENDER_TYPE_WATER,
                    LLPipeline::RENDER_TYPE_VOIDWATER,
                    LLPipeline::RENDER_TYPE_PASS_ALPHA,
                    LLPipeline::RENDER_TYPE_PASS_ALPHA_MASK,
                    LLPipeline::RENDER_TYPE_PASS_FULLBRIGHT_ALPHA_MASK,
                    LLPipeline::RENDER_TYPE_PASS_GRASS,
                    LLPipeline::RENDER_TYPE_PASS_SIMPLE,
                    LLPipeline::RENDER_TYPE_PASS_BUMP,
                    LLPipeline::RENDER_TYPE_PASS_FULLBRIGHT,
                    LLPipeline::RENDER_TYPE_PASS_SHINY,
                    LLPipeline::RENDER_TYPE_PASS_FULLBRIGHT_SHINY,
                    LLPipeline::RENDER_TYPE_PASS_MATERIAL,
                    LLPipeline::RENDER_TYPE_PASS_MATERIAL_ALPHA,
                    LLPipeline::RENDER_TYPE_PASS_MATERIAL_ALPHA_MASK,
                    LLPipeline::RENDER_TYPE_PASS_MATERIAL_ALPHA_EMISSIVE,
                    LLPipeline::RENDER_TYPE_PASS_SPECMAP,
                    LLPipeline::RENDER_TYPE_PASS_SPECMAP_BLEND,
                    LLPipeline::RENDER_TYPE_PASS_SPECMAP_MASK,
                    LLPipeline::RENDER_TYPE_PASS_SPECMAP_EMISSIVE,
                    LLPipeline::RENDER_TYPE_PASS_NORMMAP,
                    LLPipeline::RENDER_TYPE_PASS_NORMMAP_BLEND,
                    LLPipeline::RENDER_TYPE_PASS_NORMMAP_MASK,
                    LLPipeline::RENDER_TYPE_PASS_NORMMAP_EMISSIVE,
                    LLPipeline::RENDER_TYPE_PASS_NORMSPEC,
                    LLPipeline::RENDER_TYPE_PASS_NORMSPEC_BLEND,
                    LLPipeline::RENDER_TYPE_PASS_NORMSPEC_MASK,
                    LLPipeline::RENDER_TYPE_PASS_NORMSPEC_EMISSIVE,
                    LLPipeline::RENDER_TYPE_PASS_ALPHA_MASK_RIGGED,
                    LLPipeline::RENDER_TYPE_PASS_FULLBRIGHT_ALPHA_MASK_RIGGED,
                    LLPipeline::RENDER_TYPE_PASS_SIMPLE_RIGGED,
                    LLPipeline::RENDER_TYPE_PASS_BUMP_RIGGED,
                    LLPipeline::RENDER_TYPE_PASS_FULLBRIGHT_RIGGED,
                    LLPipeline::RENDER_TYPE_PASS_SHINY_RIGGED,
                    LLPipeline::RENDER_TYPE_PASS_FULLBRIGHT_SHINY_RIGGED,
                    LLPipeline::RENDER_TYPE_PASS_MATERIAL_RIGGED,
                    LLPipeline::RENDER_TYPE_PASS_MATERIAL_ALPHA_RIGGED,
                    LLPipeline::RENDER_TYPE_PASS_MATERIAL_ALPHA_MASK_RIGGED,
                    LLPipeline::RENDER_TYPE_PASS_MATERIAL_ALPHA_EMISSIVE_RIGGED,
                    LLPipeline::RENDER_TYPE_PASS_SPECMAP_RIGGED,
                    LLPipeline::RENDER_TYPE_PASS_SPECMAP_BLEND_RIGGED,
                    LLPipeline::RENDER_TYPE_PASS_SPECMAP_MASK_RIGGED,
                    LLPipeline::RENDER_TYPE_PASS_SPECMAP_EMISSIVE_RIGGED,
                    LLPipeline::RENDER_TYPE_PASS_NORMMAP_RIGGED,
                    LLPipeline::RENDER_TYPE_PASS_NORMMAP_BLEND_RIGGED,
                    LLPipeline::RENDER_TYPE_PASS_NORMMAP_MASK_RIGGED,
                    LLPipeline::RENDER_TYPE_PASS_NORMMAP_EMISSIVE_RIGGED,
                    LLPipeline::RENDER_TYPE_PASS_NORMSPEC_RIGGED,
                    LLPipeline::RENDER_TYPE_PASS_NORMSPEC_BLEND_RIGGED,
                    LLPipeline::RENDER_TYPE_PASS_NORMSPEC_MASK_RIGGED,
                    LLPipeline::RENDER_TYPE_PASS_NORMSPEC_EMISSIVE_RIGGED,
                    LLPipeline::RENDER_TYPE_PASS_GLTF_PBR,
                    LLPipeline::RENDER_TYPE_PASS_GLTF_PBR_RIGGED,
                    LLPipeline::RENDER_TYPE_PASS_GLTF_PBR_ALPHA_MASK,
                    LLPipeline::RENDER_TYPE_PASS_GLTF_PBR_ALPHA_MASK_RIGGED,
                    END_RENDER_TYPES);

    // <FS:Trish> Alpha blended casters reach a shadow map only through RenderAlphaBlendShadows and the coloured
    // shadow maps. With all three off, every shadow pass still gathered them into its render map and alpha groups
    // for nothing, and an animated one in a projector's cone kept its static part from ever being kept
    // (fsShadowStateRecord): both projector maps were drawn whole every frame.
    {
        static LLCachedControl<bool> alpha_blend_shadows(gSavedSettings, "RenderAlphaBlendShadows", false);
        static LLCachedControl<bool> colored_shadows(gSavedSettings, "FSRenderColoredShadows", false);
        static LLCachedControl<bool> colored_projectors(gSavedSettings, "FSRenderColoredShadowsProjectors", false);
        if (!alpha_blend_shadows && !colored_shadows && !colored_projectors)
        {
            clearRenderTypeMask(LLPipeline::RENDER_TYPE_PASS_ALPHA, LLPipeline::END_RENDER_TYPES);
        }
    }
    // </FS:Trish>

    gGL.setColorMask(false, false);

    LLEnvironment& environment = LLEnvironment::instance();

    //get sun view matrix

    //store current projection/modelview matrix
    FSSunShadowFrame f; // <FS:Trish/> render-architecture 1c: what the cascade and projector stages share
    f.camera = &camera;
    glm::mat4& saved_proj = f.saved_proj;
    saved_proj = get_current_projection();
    glm::mat4& saved_view = f.saved_view;
    saved_view = get_current_modelview();
    glm::mat4& inv_view = f.inv_view;
    inv_view = glm::inverse(saved_view);

    glm::mat4 (&view)[6] = f.view;
    glm::mat4 (&proj)[6] = f.proj;

    LLVector3 caster_dir(environment.getIsSunUp() ? mSunDir : mMoonDir);

    //put together a universal "near clip" plane for shadow frusta
    LLPlane& shadow_near_clip = f.shadow_near_clip;
    {
        LLVector3 p = camera.getOrigin(); // gAgent.getPositionAgent();
        p += caster_dir * RenderFarClip*2.f;
        shadow_near_clip.setVec(p, caster_dir);
    }

    LLVector3& lightDir = f.lightDir;
    lightDir = -caster_dir;
    lightDir.normVec();

    //create light space camera matrix
    LLVector3& at = f.at;
    at = lightDir;

    LLVector3& up = f.up;
    up = camera.getAtAxis();

    if (fabsf(up*lightDir) > 0.75f)
    {
        up = camera.getUpAxis();
    }

    // <FS:Trish> FSRenderShadowTexelSnap: a light space basis that doesn't turn with the camera, so the
    // shadow map texel grid stays fixed in the world. Reflection probe shadows keep the usual fit.
    static LLCachedControl<bool> shadow_texel_snap(gSavedSettings, "FSRenderShadowTexelSnap", false);
    bool& texel_snap = f.texel_snap;
    texel_snap = shadow_texel_snap && !gCubeSnapshot;
    if (texel_snap)
    {
        up = fabsf(lightDir.mV[VY]) < 0.9f ? LLVector3::y_axis : LLVector3::x_axis;
    }
    // </FS:Trish>

    up.normVec();
    at.normVec();


    // <FS:Trish> Take the shadow receiver bounds from the camera cull once, instead of walking every
    // octree for the main frustum and again for each cascade. sCull still holds the cull of this camera
    // here (both callers run updateCull right before generateSunShadow). The render type mask is already
    // narrowed above, as getVisibleExtents expects.
    static LLCachedControl<bool> point_cloud_from_cull(gSavedSettings, "FSPerfShadowPointCloudFromCull", false);
    struct ReceiverBoundsReset
    {
        LLPipeline* pipeline;
        ~ReceiverBoundsReset() { pipeline->mUseShadowReceiverBounds = false; pipeline->mShadowReceiverBounds.clear(); }
    } receiver_bounds_reset{ this };
    mUseShadowReceiverBounds = point_cloud_from_cull && sCull && !isAvatarOnlyRender();
    if (mUseShadowReceiverBounds)
    {
        gatherShadowReceiverBounds();
    }
    LLCullResult*& fs_main_cull = f.fs_main_cull;
    fs_main_cull = isAvatarOnlyRender() ? nullptr : sCull; // FSPerfShadowCasterCulling: the receivers
    // </FS:Trish>

    LLCamera main_camera = camera;

    F32& near_clip = f.near_clip;
    near_clip = 0.f;
    {
        //get visible point cloud
        std::vector<LLVector3> fp;

        main_camera.calcAgentFrustumPlanes(main_camera.mAgentFrustum);

        LLVector3 min,max;
        getVisiblePointCloud(main_camera,min,max,fp);

        if (fp.empty())
        {
            if (!hasRenderDebugMask(RENDER_DEBUG_SHADOW_FRUSTA) && !gCubeSnapshot)
            {
                mShadowCamera[0] = main_camera;
                mShadowExtents[0][0] = min;
                mShadowExtents[0][1] = max;

                mShadowFrustPoints[0].clear();
                mShadowFrustPoints[1].clear();
                mShadowFrustPoints[2].clear();
                mShadowFrustPoints[3].clear();
            }
            popRenderTypeMask();

            if (!skip_avatar_update)
            {
                gAgentAvatarp->updateAttachmentVisibility(gAgentCamera.getCameraMode());
            }

            return;
        }

        //get good split distances for frustum
        for (U32 i = 0; i < fp.size(); ++i)
        {
            glm::vec3 v(fp[i]);
            v = mul_mat4_vec3(saved_view, v);
            fp[i] = LLVector3(v);
        }

        min = fp[0];
        max = fp[0];

        //get camera space bounding box
        for (U32 i = 1; i < fp.size(); ++i)
        {
            update_min_max(min, max, fp[i]);
        }

        near_clip    = llclamp(-max.mV[2], 0.01f, 4.0f);
        // <FS:Trish> How far sun shadows reach. The four cascades share this range, so a shorter
        // one gives the near cascades many more texels per meter.
        //F32 far_clip = llclamp(-min.mV[2]*2.f, 16.0f, 512.0f);
        static LLCachedControl<F32> shadow_max_distance(gSavedSettings, "FSRenderShadowMaxDistance", 512.f);
        const F32 max_far_clip = gCubeSnapshot ? 512.f : llclamp((F32)shadow_max_distance, 16.f, 512.f); // probes keep the full range
        F32 far_clip = llclamp(-min.mV[2]*2.f, 16.0f, max_far_clip);
        // </FS:Trish>

        //far_clip = llmin(far_clip, 128.f);
        far_clip = llmin(far_clip, camera.getFar());

        // <FS:Trish> FSRenderShadowFitDepth: spread the splits over the depth range actually in view
        // (read back from the depth buffer of the last frames) instead of the range of the visible
        // objects' bounding boxes. Never further than the range above.
        bool fs_depth_fit = false;
        if (!gCubeSnapshot)
        {
            F32 fit_near = near_clip;
            F32 fit_far = far_clip;
            fs_depth_fit = FSShadowDepthFit::getRange(camera, near_clip, far_clip, fit_near, fit_far);
            if (fs_depth_fit)
            {
                near_clip = fit_near;
                far_clip = fit_far;
            }
        }
        // </FS:Trish>

        F32 range = far_clip-near_clip;

        LLVector3 split_exp = RenderShadowSplitExponent;

        F32 da = 1.f-llmax( fabsf(lightDir*up), fabsf(lightDir*camera.getLeftAxis()) );

        da = powf(da, split_exp.mV[2]);

        F32 sxp = split_exp.mV[1] + (split_exp.mV[0]-split_exp.mV[1])*da;
        // <FS:Trish> Snapped cascades are all orthographic: use the ortho exponent, which doesn't depend on camera rotation
        if (texel_snap)
        {
            sxp = split_exp.mV[1];
        }
        // </FS:Trish>

        // <FS:Trish> FSRenderShadowSplitsFullRange: spread the cascades in use (RenderShadowSplits)
        // over the whole range, instead of placing them as for four and leaving the far end unshadowed
        // With the depth fit, too: the range then ends at the farthest thing in view, so leaving its
        // far part to the unused maps would leave the back of a room without shadows
        static LLCachedControl<bool> splits_full_range(gSavedSettings, "FSRenderShadowSplitsFullRange", false);
        const S32 fs_last_split = llclamp(RenderShadowSplits, 0, 3);
        const bool fs_full_range = (splits_full_range || fs_depth_fit) && !gCubeSnapshot && fs_last_split < 3;
        // </FS:Trish>
        for (U32 i = 0; i < 4; ++i)
        {
            // <FS:Trish>
            //F32 x = (F32)(i+1)/4.f;
            F32 x = (F32)(i+1)/(fs_full_range ? (F32)(fs_last_split+1) : 4.f);
            // </FS:Trish>
            x = powf(x, sxp);
            mSunClipPlanes.mV[i] = near_clip+range*x;
        }

        // <FS:Trish> FSRenderShadowSplitsFullRange: with one cascade in use the first split is the last,
        // and the bump would push its far end past the shadow range
        //mSunClipPlanes.mV[0] *= 1.25f; //bump back first split for transition padding
        if (!fs_full_range || fs_last_split > 0)
        {
            mSunClipPlanes.mV[0] *= 1.25f; //bump back first split for transition padding
        }
        // </FS:Trish>

        // <FS:Trish> FSRenderShadowSplitsFullRange: the unused cascades get thin slices just past the
        // last one, so the splits stay in order and the shader's range (shadow_clip.w) ends about where
        // the shadows do
        if (fs_full_range)
        {
            for (S32 i = fs_last_split + 1; i < 4; ++i)
            {
                mSunClipPlanes.mV[i] = mSunClipPlanes.mV[fs_last_split] * (1.f + 0.02f * (F32)(i - fs_last_split));
            }
        }
        // </FS:Trish>
    }

    if (gCubeSnapshot)
    { // stretch clip planes for reflection probe renders to reduce number of shadow passes
        mSunClipPlanes.mV[1] = mSunClipPlanes.mV[2];
        mSunClipPlanes.mV[2] = mSunClipPlanes.mV[3];
        mSunClipPlanes.mV[3] *= 1.5f;
    }

    // <FS:Trish> Far cascade throttle. Cascade 2 renders every N frames and cascade 3 every 2N,
    // on different frames. A skipped cascade keeps its map and the light space projection and
    // split range it was rendered for; only its eye space matrix follows the camera. Moving or
    // turning the camera, or the sun moving, renders them all at once.
    bool (&skip_cascade)[4] = f.skip_cascade; // all false: FSSunShadowFrame
    if (!gCubeSnapshot)
    {
        static LLCachedControl<U32> far_cascade_interval(gSavedSettings, "FSRenderShadowFarCascadeInterval", 1);
        const U32 interval = llclamp((U32)FSFrameBudget::applyInterval(FSBudgetKnob::FarCascadeInterval, (S32)far_cascade_interval, 16), 1U, 16U); // <FS:Trish/> FSRenderFrameBudget
        ++mShadowFrame;

        // a FOV or aspect change moves the splits and frustum, and tiled snapshots render sub-frusta
        // FSRenderMovingShadowHold: moving or turning the camera doesn't render them all any more. A held map is
        // used for as long as the view's slice of it still fits inside it (fsFarCascadeStillFits, below): walking
        // with the follow camera moved 2% of the shadow range or turned 3 degrees within a few frames, so the far
        // cascades rendered every frame while walking.
        const bool fs_fit_test = FSMoving::shadowHoldEnabled();
        const bool fs_view_changed = interval <= 1 || gSnapshot ||
                                     lightDir * mFarCascadeLight < 0.99999f ||          // about a quarter of a degree
                                     fabsf(camera.getView() - mFarCascadeFov) > 1e-4f ||
                                     fabsf(camera.getAspect() - mFarCascadeAspect) > 1e-4f;
        const bool fs_camera_moved = dist_vec(camera.getOrigin(), mFarCascadeEye) > llmax(mSunClipPlanes.mV[3], 1.f) * 0.02f ||
                                     camera.getAtAxis() * mFarCascadeAt < 0.9986f;      // about 3 degrees
        bool force = fs_view_changed || (!fs_fit_test && fs_camera_moved);
        U32 fs_force_reason = fs_view_changed ? FSMoving::FORCE_VIEW : FSMoving::FORCE_MOVED; // FSRenderMotionStats
        if (force)
        {
            mFarCascadeEye = camera.getOrigin();
            mFarCascadeAt = camera.getAtAxis();
            mFarCascadeLight = lightDir;
            mFarCascadeFov = camera.getView();
            mFarCascadeAspect = camera.getAspect();
        }
        else
        {
            for (U32 j = 2; j < 4; ++j)
            {
                const U32 period = j == 2 ? interval : interval * 2;
                const U32 phase = j == 2 ? 0 : 1;
                const bool due = (mShadowFrame % period) == phase;
                skip_cascade[j] = !due && (S32)j <= RenderShadowSplits && mFarCascadeValid[j] &&
                                  mFarCascadeTex[j] == mRT->shadow[j].getDepth();
            }
            // <FS:Trish> FSRenderMovingShadowHold: a held map must still hold this frame's view, or all render now.
            // Cascade j covers the view between the split distances it was rendered for, which are held with it.
            for (U32 j = 2; fs_fit_test && j < 4; ++j)
            {
                if (skip_cascade[j] && !fsFarCascadeStillFits((S32)j, camera, mFarCascadeClip[j - 1], mFarCascadeClip[j], lightDir,
                                                              saved_view, saved_proj, fs_force_reason))
                {
                    force = true;
                    skip_cascade[2] = skip_cascade[3] = false;
                    mFarCascadeEye = camera.getOrigin();
                    mFarCascadeAt = camera.getAtAxis();
                    mFarCascadeLight = lightDir;
                    mFarCascadeFov = camera.getView();
                    mFarCascadeAspect = camera.getAspect();
                    break;
                }
            }
            // </FS:Trish>
        }

        // <FS:Trish> The last held map ends the sun shadows where the range ended when it was drawn (shadow_clip.w is
        // held with it). When the range has since grown (FSRenderShadowFitDepth widening to something farther now in
        // view, or the visible bounds moving out), holding it would end the shadows short of what is in view for up to
        // twice the interval, at a hard line while the fit leaves no fade at the end. Draw it now instead.
        if (skip_cascade[3] && mFarCascadeClip[3] < mSunClipPlanes.mV[3] * 0.99f)
        {
            skip_cascade[3] = false;
        }
        // </FS:Trish>

        LLVector4 clip = mSunClipPlanes;
        if (skip_cascade[2])
        {
            clip.mV[1] = mFarCascadeClip[1];
            clip.mV[2] = mFarCascadeClip[2];
        }
        if (skip_cascade[3])
        {
            clip.mV[2] = mFarCascadeClip[2];
            clip.mV[3] = mFarCascadeClip[3];
        }
        if (clip.mV[0] < clip.mV[1] && clip.mV[1] < clip.mV[2] && clip.mV[2] < clip.mV[3])
        {
            mSunClipPlanes = clip;
        }
        else
        {   // the near splits outgrew the frozen ones, render everything this frame
            skip_cascade[2] = skip_cascade[3] = false;
        }
        for (U32 i = 0; i < 4; ++i)
        {
            mFarCascadeClip[i] = mSunClipPlanes.mV[i];
        }
        // FSRenderMotionStats: what became of the far cascades this frame
        FSMoving::Stats& motion_stats = FSMoving::stats();
        for (S32 j = 2; j <= llmin(RenderShadowSplits, 3); ++j)
        {
            if (skip_cascade[j])
            {
                ++motion_stats.mCascadeHeld;
            }
            else if (force)
            {
                ++motion_stats.mCascadeForced[llmin(fs_force_reason, (U32)FSMoving::FORCE_COUNT - 1)];
            }
            else
            {
                ++motion_stats.mCascadeDue;
            }
        }
    }
    // </FS:Trish>
    fsShadowCacheBeginFrame(texel_snap); // <FS:Trish/> FSPerfShadowStaticCache


    // convenience array of 4 near clip plane distances
    F32 (&dist)[5] = f.dist;
    dist[0] = near_clip;
    dist[1] = mSunClipPlanes.mV[0];
    dist[2] = mSunClipPlanes.mV[1];
    dist[3] = mSunClipPlanes.mV[2];
    dist[4] = mSunClipPlanes.mV[3];

    // <FS:Trish> render-architecture 1c: the stages (the code moved unchanged)
    fsShadowSunCascades(f);
    fsShadowProjectors(f);
    // </FS:Trish>

    gFSPointLightShadows.update(camera); // <FS:Trish/> FSRenderLocalLightShadows: the shadow map faces that changed

    if (!CameraOffset)
    {
        set_current_modelview(saved_view);
        set_current_projection(saved_proj);
    }
    else
    {
        set_current_modelview(view[1]);
        set_current_projection(proj[1]);
        gGL.loadMatrix(glm::value_ptr(view[1]));
        gGL.matrixMode(LLRender::MM_PROJECTION);
        gGL.loadMatrix(glm::value_ptr(proj[1]));
        gGL.matrixMode(LLRender::MM_MODELVIEW);
    }
    gGL.setColorMask(true, true);

    set_last_modelview(last_modelview);
    set_last_projection(last_projection);

    popRenderTypeMask();

    if (!skip_avatar_update)
    {
        gAgentAvatarp->updateAttachmentVisibility(gAgentCamera.getCameraMode());
    }
}

// The sun's (or moon's) shadow cascades: per cascade, the fit, the cull and the render
void LLPipeline::fsShadowSunCascades(FSSunShadowFrame& f)
{
    LLCamera& camera = *f.camera;
    glm::mat4& saved_proj = f.saved_proj;
    glm::mat4& saved_view = f.saved_view;
    glm::mat4& inv_view = f.inv_view;
    glm::mat4 (&view)[6] = f.view;
    glm::mat4 (&proj)[6] = f.proj;
    LLPlane& shadow_near_clip = f.shadow_near_clip;
    LLVector3& lightDir = f.lightDir;
    LLVector3& up = f.up;
    bool& texel_snap = f.texel_snap;
    LLCullResult*& fs_main_cull = f.fs_main_cull;
    bool (&skip_cascade)[4] = f.skip_cascade;
    F32 (&dist)[5] = f.dist;
    if (mSunDiffuse == LLColor4::black)
    { //sun diffuse is totally black shadows don't matter
        skipRenderingShadows();
    }
    else
    {
        // RenderShadowCullMode 1: do the expensive octree cull ONCE against a frustum
        // spanning every sun cascade, then have each cascade cheaply re-bucket the union's
        // visible groups by its own frustum (bucketShadowCull) and build its own render
        // map. Saves 3 of 4 octree walks per frame while each cascade still renders only
        // its own slice -- GPU-neutral vs. per-cascade culling, so it helps CPU-bound
        // targets without regressing GPU-bound ones. Disabled in cube snapshots. Default 0.
        // <FS:Trish> Probe faces share cascades rendered once per probe update
        const bool probe_shadow_done = gCubeSnapshot && generateProbeSunShadow(camera, lightDir, shadow_near_clip, inv_view, view, proj);
        // </FS:Trish>
        static LLCachedControl<S32> sShadowCullMode(gSavedSettings, "RenderShadowCullMode", 0);
        bool have_union_cull = false;
        static LLCullResult sUnionShadowResult;
        if (sShadowCullMode() == 1 && !gCubeSnapshot)
        {
            // updateFrustumPlanes below seeds the frustum corners from the *current* GL
            // matrices, and earlier setup in this function leaves them in a non-main-view
            // state. Restore the saved (main-view) matrices first, as the cascade loop
            // does each iteration, so the corner directions used below are correct.
            set_current_modelview(saved_view);
            set_current_projection(saved_proj);

            LLCamera ucam = camera;
            ucam.setFar(16.f);
            LLViewerCamera::updateFrustumPlanes(ucam, false, false, true);

            LLVector3 ueye = camera.getOrigin();
            LLVector3* ufrust = ucam.mAgentFrustum;
            LLVector3 upn = ucam.getAtAxis();
            // <FS:Trish> Only as far as the last cascade drawn this frame: the ones past
            // RenderShadowSplits are cleared, and the far cascade throttle skips others
            S32 fs_last_cascade = llclamp(RenderShadowSplits, 0, 3);
            while (fs_last_cascade > 0 && skip_cascade[fs_last_cascade])
            {
                --fs_last_cascade;
            }
            // </FS:Trish>
            for (U32 i = 0; i < 4; i++)
            {
                LLVector3 delta = ufrust[i+4]-ueye;
                delta += (ufrust[i+4]-ufrust[(i+2)%4+4])*0.05f;
                delta.normVec();
                F32 dp = delta*upn;
                ufrust[i]   = ueye + (delta*dist[0]*0.75f)/dp;
                // <FS:Trish>
                //ufrust[i+4] = ueye + (delta*dist[4]*1.25f)/dp;
                ufrust[i+4] = ueye + (delta*dist[fs_last_cascade+1]*1.25f)/dp;
                // </FS:Trish>
            }

            {
                glm::mat4 uview = look(camera.getOrigin(), lightDir, -up);

                // AABB the 8 full-range frustum corners directly in light space. ufrust
                // spans [dist[0], dist[4]] (built above), so this box is a guaranteed
                // superset of every cascade. getVisiblePointCloud is NOT usable here: the
                // far corners sit past the view far plane, so it clips the cloud down to
                // the 4 near corners and the union collapses to a dot at the camera.
                LLVector3 mn(mul_mat4_vec3(uview, glm::vec3(ufrust[0])));
                LLVector3 mx = mn;
                for (U32 i = 1; i < 8; i++)
                {
                    LLVector3 p(mul_mat4_vec3(uview, glm::vec3(ufrust[i])));
                    update_min_max(mn, mx, p);
                }

                LLVector3 ucenter = (mn+mx)*0.5f;

                // Conservative ortho light-space projection bounding the whole point
                // cloud. updateFrustumPlanes derives the cull frustum from the *current*
                // GL modelview/projection, so set them here. Ortho is looser than the
                // per-cascade perspective fit, so the result is a superset of every
                // cascade frustum -- no dropped casters.
                //
                // Pad the depth range: with the sun near-overhead the light-space
                // footprint is nearly planar (znear ~= zfar), which makes glm::ortho
                // singular and updateFrustumPlanes unproject to NaN frustum corners --
                // shadows then drop and flip with camera angle. The near plane is
                // replaced by shadow_near_clip below and the far only needs to clear the
                // receivers, so widening the depth range is always safe.
                F32 zpad = llmax(mx.mV[0] - mn.mV[0], mx.mV[1] - mn.mV[1]) * 0.5f + 1.f;
                glm::mat4 uproj = glm::ortho(mn.mV[0], mx.mV[0], mn.mV[1], mx.mV[1], -mx.mV[2] - zpad, -mn.mV[2] + zpad);

                ucam.setOriginAndLookAt(ueye, up, ucenter);
                ucam.setOrigin(0, 0, 0);

                LLViewerCamera::sCurCameraID = LLViewerCamera::CAMERA_SUN_SHADOW0;
                set_current_modelview(uview);
                set_current_projection(uproj);
                LLViewerCamera::updateFrustumPlanes(ucam, false, false, true);
                ucam.getAgentPlane(LLCamera::AGENT_PLANE_NEAR).set(shadow_near_clip);

                bool saved_shadow_render = LLPipeline::sShadowRender;
                U32 saved_occlusion = sUseOcclusion;
                LLPipeline::sShadowRender = true;
                // Disable occlusion culling for the shadow cull exactly as renderShadow
                // does: occlusion queries are main-camera and previous-frame based, so
                // leaving them on wrongly culls casters hidden from the main view (their
                // shadows still show) and flickers as the queries resolve frame to frame.
                sUseOcclusion = 0;
                // One octree walk for the whole sun shadow. No stateSort here -- each
                // cascade re-buckets these visible groups and sorts its own render map.
                // <FS:Trish> FSPerfProfileLogInterval
                //updateCull(ucam, sUnionShadowResult);
                {
                    FS_RECORD_BLOCK_TIME(FTM_FS_SHADOW_UNION_CULL);
                    // Groups smaller than any cascade can show were still culled, and with the shared sort then
                    // state sorted and rebuilt for nothing. Cascade 0 has the finest texels and its caster scale
                    // is always 1, so half of its last minimum is below every cascade's this frame too.
                    sShadowMinCasterSize = llmax(sFSCascadeMinCaster[0], 0.f) * 0.5f;
                    updateCull(ucam, sUnionShadowResult);
                    sShadowMinCasterSize = 0.f;
                }
                // </FS:Trish>
                sUseOcclusion = saved_occlusion;
                LLPipeline::sShadowRender = saved_shadow_render;

                // restore main matrices (the cascade loop sets its own each iteration)
                set_current_modelview(saved_view);
                set_current_projection(saved_proj);

                have_union_cull = true;

                // <FS:Trish> FSPerfShadowSharedStateSort: the cascades' rebuild and draw map work, once
                static LLCachedControl<bool> shared_state_sort(gSavedSettings, "FSPerfShadowSharedStateSort", false);
                if (shared_state_sort)
                {
                    fsShadowSharedSortBegin(ucam, sUnionShadowResult);
                }
                // </FS:Trish>
            }
        }

        f.have_union_cull = have_union_cull;    // render-architecture 1c: for fsShadowCascade
        f.union_result = &sUnionShadowResult;
        fsShadowSinglePassBegin(); // <FS:Trish/> FSPerfShadowSinglePass
        fsParallelShadowCullBegin(have_union_cull); // <FS:Trish/> FSPerfParallelShadowCull
        // <FS:Trish> FSPerfShadowCasterCulling: receiver masks for the main view's cascades. With the union cull
        // (one walk for all cascades) each cascade's bucketing tests them instead of the walk. Not for the far
        // cascades while the static cache or the far cascade throttle can keep their maps for views the masks
        // weren't built for.
        {
            static LLCachedControl<U32> fs_far_interval(gSavedSettings, "FSRenderShadowFarCascadeInterval", 1);
            const bool fs_far_masks = !mFSShadowCacheInUse &&
                                      FSFrameBudget::applyInterval(FSBudgetKnob::FarCascadeInterval, (S32)fs_far_interval, 16) <= 1; // FSRenderFrameBudget
            //FSShadowCasterCulling::beginUpdate((have_union_cull || probe_shadow_done) ? nullptr : fs_main_cull, fs_far_masks);
            FSShadowCasterCulling::beginUpdate(probe_shadow_done ? nullptr : fs_main_cull, fs_far_masks);
        }
        // </FS:Trish>
        //for (S32 j = 0; j < (gCubeSnapshot ? 2 : 4); j++)
        for (S32 j = 0; !probe_shadow_done && j < (gCubeSnapshot ? 2 : 4); j++) // <FS:Trish/>
        {
            fsShadowCascade(f, j);  // render-architecture 1c: the loop body, one cascade
        }
        // <FS:Trish> FSPerfProfileLogInterval
        {
        FS_RECORD_BLOCK_TIME(FTM_FS_SHADOW_FLUSH);
        // </FS:Trish>
        fsParallelShadowCullFlush(); // <FS:Trish/> FSPerfParallelShadowCull: cull and draw the deferred cascades
        fsShadowSinglePassFinish(); // <FS:Trish/> FSPerfShadowSinglePass: the recorded casters, once for all cascades
        } // <FS:Trish/> FSPerfProfileLogInterval
        fsShadowSharedSortEnd(); // <FS:Trish/> FSPerfShadowSharedStateSort: its draw info list is for this loop only
        FSShadowCasterCulling::endUpdate(); // <FS:Trish/> FSPerfShadowCasterCulling: the masks are for this loop only
        mColoredShadowCascade = -1; // <FS:Trish/> not for the projector shadows below
    }

}

// <ID> FSRenderShadowTexelSnap: the near cascades hold the sun direction until it has turned by
// FSPerfShadowStaticCacheSunAngle, as the cached far ones do (fsShadowCacheLightDir). Following it every
// frame turned their texel grid a fraction of a texel each frame, and every shadow edge in them shimmered.
static LLVector3 id_near_cascade_light_dir(S32 cascade, const LLVector3& light_dir, bool texel_snap)
{
    if (!texel_snap || gCubeSnapshot || cascade < 0 || cascade > 1)
    {
        return light_dir;
    }
    static LLCachedControl<F32> sun_angle(gSavedSettings, "FSPerfShadowStaticCacheSunAngle", 0.05f);
    static LLVector3 held;
    static bool held_set = false;
    if (!held_set || held * light_dir < cosf(llclamp((F32)sun_angle, 0.f, 2.f) * DEG_TO_RAD))
    {
        held = light_dir;
        held_set = true;
    }
    return held;
}
// </ID>

// render-architecture 1c: one sun cascade: the far cascade throttle, its frustum and projection (fitted, texel
// snapped), the static cache, the caster cull and its render. From the loop of fsShadowSunCascades; returns where
// that loop went on to the next cascade.
void LLPipeline::fsShadowCascade(FSSunShadowFrame& f, S32 j)
{
    LLCamera& camera = *f.camera;
    glm::mat4& saved_proj = f.saved_proj;
    glm::mat4& saved_view = f.saved_view;
    glm::mat4& inv_view = f.inv_view;
    glm::mat4 (&view)[6] = f.view;
    glm::mat4 (&proj)[6] = f.proj;
    LLPlane& shadow_near_clip = f.shadow_near_clip;
    LLVector3& lightDir = f.lightDir;
    LLVector3& up = f.up;
    bool& texel_snap = f.texel_snap;
    LLCullResult*& fs_main_cull = f.fs_main_cull;
    bool (&skip_cascade)[4] = f.skip_cascade;
    F32 (&dist)[5] = f.dist;
    const bool have_union_cull = f.have_union_cull;
    LLCullResult& sUnionShadowResult = *f.union_result;
    FS_RECORD_BLOCK_TIME(FTM_FS_SHADOW_CASCADE); // <FS:Trish/>
    // <FS:Trish> Far cascade throttle: keep the map, re-base its matrix on this frame's camera
    if (skip_cascade[j])
    {
        static const glm::mat4 to_texture(0.5f, 0.0f, 0.0f, 0.0f,
                                          0.0f, 0.5f, 0.0f, 0.0f,
                                          0.0f, 0.0f, 0.5f, 0.0f,
                                          0.5f, 0.5f, 0.5f, 1.0f);
        mSunShadowMatrix[j] = to_texture * mShadowProjection[j] * mShadowModelview[j] * inv_view;
        return;
    }
    if (!gCubeSnapshot)
    {
        mFarCascadeValid[j] = true;
        mFarCascadeTex[j] = mRT->shadow[j].getDepth();
    }
    // </FS:Trish>
    mColoredShadowCascade = prepareColoredShadowCascade((U32)j) ? j : -1; // <FS:Trish/> coloured shadows for this cascade
    if (!hasRenderDebugMask(RENDER_DEBUG_SHADOW_FRUSTA) && !gCubeSnapshot)
    {
        mShadowFrustPoints[j].clear();
    }

    LLViewerCamera::sCurCameraID = (LLViewerCamera::eCameraID)(LLViewerCamera::CAMERA_SUN_SHADOW0+j);

    //restore render matrices
    set_current_modelview(saved_view);
    set_current_projection(saved_proj);

    LLVector3 eye = camera.getOrigin();
    llassert(eye.isFinite());

    //camera used for shadow cull/render
    LLCamera shadow_cam;

    //create world space camera frustum for this split
    shadow_cam = camera;
    shadow_cam.setFar(16.f);

    LLViewerCamera::updateFrustumPlanes(shadow_cam, false, false, true);

    LLVector3* frust = shadow_cam.mAgentFrustum;

    LLVector3 pn = shadow_cam.getAtAxis();

    LLVector3 min, max;

    //construct 8 corners of split frustum section
    for (U32 i = 0; i < 4; i++)
    {
        LLVector3 delta = frust[i+4]-eye;
        delta += (frust[i+4]-frust[(i+2)%4+4])*0.05f;
        delta.normVec();
        F32 dp = delta*pn;
        // <FS:Trish> FSRenderShadowCascadeBand: the slice reaches as far past its splits as
        // the shaders blend (0.25 stock)
        //frust[i] = eye + (delta*dist[j]*0.75f)/dp;
        //frust[i+4] = eye + (delta*dist[j+1]*1.25f)/dp;
        frust[i] = eye + (delta*dist[j]*(1.f - FSShadowBias::cascadeBand()))/dp;
        frust[i+4] = eye + (delta*dist[j+1]*(1.f + FSShadowBias::cascadeBand()))/dp;
        // </FS:Trish>
    }

    shadow_cam.calcAgentFrustumPlanes(frust);
    shadow_cam.mFrustumCornerDist = 0.f;
    // <FS:Trish> FSPerfShadowCasterCulling: the slice's corners, before updateFrustumPlanes replaces them
    LLVector3 fs_slice[8];
    for (U32 i = 0; i < 8; ++i)
    {
        fs_slice[i] = frust[i];
    }
    // </FS:Trish>

    if (!gPipeline.hasRenderDebugMask(LLPipeline::RENDER_DEBUG_SHADOW_FRUSTA) && !gCubeSnapshot)
    {
        mShadowCamera[j] = shadow_cam;
    }

    // <FS:Trish> reused every cascade and frame
    //std::vector<LLVector3> fp;
    static std::vector<LLVector3> fp;
    fp.clear();
    // </FS:Trish>

    if (!gPipeline.getVisiblePointCloud(shadow_cam, min, max, fp, lightDir)
        || j > RenderShadowSplits)
    {
        //no possible shadow receivers
        if (!gPipeline.hasRenderDebugMask(LLPipeline::RENDER_DEBUG_SHADOW_FRUSTA) && !gCubeSnapshot)
        {
            mShadowExtents[j][0] = LLVector3();
            mShadowExtents[j][1] = LLVector3();
            mShadowCamera[j+4] = shadow_cam;
        }

        mRT->shadow[j].bindTarget();
        {
            LLGLDepthTest depth(GL_TRUE);
            mRT->shadow[j].clear();
        }
        mRT->shadow[j].flush();

        mShadowError.mV[j] = 0.f;
        mShadowFOV.mV[j] = 0.f;

        // <FS:Trish> FSRenderMovingShadowHold: a cleared map, its projection is an older one
        if (!gCubeSnapshot)
        {
            sFSCascadeHasProj[j] = false;
        }
        // </FS:Trish>

        return;
    }

    if (!gPipeline.hasRenderDebugMask(LLPipeline::RENDER_DEBUG_SHADOW_FRUSTA) && !gCubeSnapshot)
    {
        mShadowExtents[j][0] = min;
        mShadowExtents[j][1] = max;
        mShadowFrustPoints[j] = fp;
    }


    //find a good origin for shadow projection
    LLVector3 origin;

    // <FS:Trish> World size of the smallest texel in this cascade, set with the projection below
    F32 min_texel_size = 0.f;
    // FSRenderShadowTexelSnap: the near cascades cull with this tighter projection when set
    bool fs_has_cull_proj = false;
    glm::mat4 fs_cull_proj;
    const F32 shadow_map_width = (F32)llmax(mRT->shadow[j].getWidth(), 1U);
    const F32 shadow_map_height = (F32)llmax(mRT->shadow[j].getHeight(), 1U);
    // </FS:Trish>

    //get a temporary view projection
    // <FS:Trish> FSPerfShadowStaticCache: cached far cascades follow the sun in small steps
    //view[j] = look(camera.getOrigin(), lightDir, -up);
    // and FSRenderPhotoShadows: the near cascades take this frame's point of the sun's disc
    //view[j] = look(camera.getOrigin(), FSPhotoShadows::jitterLightDir(gCubeSnapshot ? 4U : (U32)j, fsShadowCacheLightDir(j, lightDir)), -up);
    view[j] = look(camera.getOrigin(), FSPhotoShadows::jitterLightDir(gCubeSnapshot ? 4U : (U32)j,
                                                                      id_near_cascade_light_dir(j, fsShadowCacheLightDir(j, lightDir), f.texel_snap)), -up); // <ID/>
    // </FS:Trish>

    // <FS:Trish> reused every cascade and frame
    //std::vector<LLVector3> wpf;
    static std::vector<LLVector3> wpf;
    wpf.clear();
    // </FS:Trish>

    for (U32 i = 0; i < fp.size(); i++)
    {
        glm::vec3 p(fp[i]);
        p = mul_mat4_vec3(view[j], p);
        wpf.push_back(LLVector3(p));
    }

    min = wpf[0];
    max = wpf[0];

    for (U32 i = 0; i < fp.size(); ++i)
    { //get AABB in camera space
        update_min_max(min, max, wpf[i]);
    }

    // Construct a perspective transform with perspective along y-axis that contains
    // points in wpf
    //Known:
    // - far clip plane
    // - near clip plane
    // - points in frustum
    //Find:
    // - origin

    //get some "interesting" points of reference
    LLVector3 center = (min+max)*0.5f;
    LLVector3 size = (max-min)*0.5f;
    LLVector3 near_center = center;
    near_center.mV[1] += size.mV[1]*2.f;


    //put all points in wpf in quadrant 0, reletive to center of min/max
    //get the best fit line using least squares
    F32 bfm = 0.f;
    F32 bfb = 0.f;

    for (U32 i = 0; i < wpf.size(); ++i)
    {
        wpf[i] -= center;
        wpf[i].mV[0] = fabsf(wpf[i].mV[0]);
        wpf[i].mV[2] = fabsf(wpf[i].mV[2]);
    }

    if (!wpf.empty())
    {
        F32 sx = 0.f;
        F32 sx2 = 0.f;
        F32 sy = 0.f;
        F32 sxy = 0.f;

        for (U32 i = 0; i < wpf.size(); ++i)
        {
            sx += wpf[i].mV[0];
            sx2 += wpf[i].mV[0]*wpf[i].mV[0];
            sy += wpf[i].mV[1];
            sxy += wpf[i].mV[0]*wpf[i].mV[1];
        }

        bfm = (sy*sx-wpf.size()*sxy)/(sx*sx-wpf.size()*sx2);
        bfb = (sx*sxy-sy*sx2)/(sx*sx-bfm*sx2);
    }

    // <FS:Trish> FSRenderShadowTexelSnap: an orthographic cascade around the bounding sphere of this
    // split's frustum slice, whose size doesn't change as the camera turns, placed on whole shadow map
    // texels of a grid fixed in the world, so texels don't move as the camera moves. The perspective
    // warp isn't used here: its texels change size across the map, so it can't be snapped.
    if (texel_snap)
    {
        // smallest sphere around the slice: its centre is on the view axis between the near and far rectangles
        LLVector3 snap_near = (frust[0] + frust[1] + frust[2] + frust[3]) * 0.25f;
        LLVector3 snap_far = (frust[4] + frust[5] + frust[6] + frust[7]) * 0.25f;
        LLVector3 snap_axis = snap_far - snap_near;
        const F32 snap_len = snap_axis.normVec();
        F32 near_r2 = 0.f;
        F32 far_r2 = 0.f;
        for (U32 i = 0; i < 4; ++i)
        {
            near_r2 = llmax(near_r2, (frust[i] - snap_near).magVecSquared());
            far_r2 = llmax(far_r2, (frust[i+4] - snap_far).magVecSquared());
        }
        const F32 t = snap_len > 0.f ? llclamp((snap_len * snap_len + far_r2 - near_r2) / (2.f * snap_len), 0.f, snap_len) : 0.f;
        const LLVector3 sphere_center = snap_near + snap_axis * t;
        F32 radius = 0.01f;
        for (U32 i = 0; i < 8; ++i)
        {
            radius = llmax(radius, dist_vec(frust[i], sphere_center));
        }

        // The split distances still follow the visible receivers. Keep each cascade's size while
        // they drift, and only step it when the slice outgrows it or shrinks well inside it.
        static F32 snap_radius[4] = { 0.f, 0.f, 0.f, 0.f };
        const F32 slice_radius = radius; // FSPerfShadowStaticCacheStable
        // FSRenderMovingShadowCache: a cached far cascade doesn't shrink while moving, so its map (and the
        // cache's projection) stays put; it does once the camera is still
        const bool fs_keep_size = j >= 2 && FSMoving::shadowCacheEnabled() && FSMoving::moving();
        // ...and once still it takes the size the slice wants now: kept from the walk, it only ever grew
        // there, and could stay a step or two coarser than the view needs for good
        static bool fs_size_kept[4] = { false, false, false, false };
        const bool fs_settle_size = fs_size_kept[j] && !fs_keep_size;
        fs_size_kept[j] = fs_keep_size;
        if (radius > snap_radius[j] || (radius < snap_radius[j] * 0.7f && !fs_keep_size) || fs_settle_size)
        {
            const F32 step = powf(2.f, floorf(log2f(radius)) - 4.f);
            snap_radius[j] = ceilf(radius * 1.15f / step) * step;
        }
        radius = snap_radius[j];

        // One texel more than the diameter, so flooring the corner onto the grid never uncovers the far edge
        const F32 texel_x = 2.f * radius / llmax(shadow_map_width - 1.f, 1.f);
        const F32 texel_y = 2.f * radius / llmax(shadow_map_height - 1.f, 1.f);

        // light space position of the agent frame origin, the fixed point of the texel grid
        const glm::vec3 grid_origin = mul_mat4_vec3(view[j], glm::vec3(0.f, 0.f, 0.f));
        const glm::vec3 snap_center = mul_mat4_vec3(view[j], glm::vec3(sphere_center));
        F32 left = floorf((snap_center.x - radius - grid_origin.x) / texel_x) * texel_x + grid_origin.x;
        F32 bottom = floorf((snap_center.y - radius - grid_origin.y) / texel_y) * texel_y + grid_origin.y;
        // FSPerfShadowStaticCacheStable: a cached far cascade keeps its window while the slice fits in it
        fsShadowCacheSnapWindow(j, snap_center, slice_radius, texel_x, texel_y, grid_origin, left, bottom);

        // depth range from the receivers as before, so the shadow bias means the same; casters
        // outside it are depth clamped
        F32 znear = -max.mV[2];
        F32 zfar = -min.mV[2];
        if (zfar - znear < 1.f)
        {
            const F32 zmid = (znear + zfar) * 0.5f;
            znear = zmid - 0.5f;
            zfar = zmid + 0.5f;
        }
        fsShadowCacheSnapDepth(j, grid_origin.z, znear, zfar); // <FS:Trish/> FSPerfShadowStaticCache

        proj[j] = glm::ortho(left, left + texel_x * shadow_map_width,
                             bottom, bottom + texel_y * shadow_map_height,
                             znear, zfar);
        min_texel_size = llmin(texel_x, texel_y);

        // The snapped window is a square around the whole slice, much wider than the light space footprint
        // of the receivers in it, most of all in cascade 0's thin wedge. Casters outside that footprint
        // (padded for the shadow filters, the PCSS blocker search and the photo jitter) can't shadow anything in view, so the near
        // cascades cull to it. The far ones keep the whole window: the static cache and the hold test
        // count on the map being complete.
        if (j < 2)
        {
            const F32 pad_x = llmax(texel_x * 32.f, (max.mV[0] - min.mV[0]) * 0.02f);
            const F32 pad_y = llmax(texel_y * 32.f, (max.mV[1] - min.mV[1]) * 0.02f);
            const F32 right = left + texel_x * shadow_map_width;
            const F32 top = bottom + texel_y * shadow_map_height;
            const F32 cull_left = llclamp(min.mV[0] - pad_x, left, right);
            const F32 cull_right = llclamp(max.mV[0] + pad_x, left, right);
            const F32 cull_bottom = llclamp(min.mV[1] - pad_y, bottom, top);
            const F32 cull_top = llclamp(max.mV[1] + pad_y, bottom, top);
            if (cull_right - cull_left > texel_x && cull_top - cull_bottom > texel_y)
            {
                fs_cull_proj = glm::ortho(cull_left, cull_right, cull_bottom, cull_top, znear, zfar);
                fs_has_cull_proj = true;
            }
        }
        mShadowError.mV[j] = 0.f;
        mShadowFOV.mV[j] = -1.f;
    }
    else
    // </FS:Trish>
    {
        // best fit line is y=bfm*x+bfb

        //find point that is furthest to the right of line
        F32 off_x = -1.f;
        LLVector3 lp;

        for (U32 i = 0; i < wpf.size(); ++i)
        {
            //y = bfm*x+bfb
            //x = (y-bfb)/bfm
            F32 lx = (wpf[i].mV[1]-bfb)/bfm;

            lx = wpf[i].mV[0]-lx;

            if (off_x < lx)
            {
                off_x = lx;
                lp = wpf[i];
            }
        }

        //get line with slope bfm through lp
        // bfb = y-bfm*x
        bfb = lp.mV[1]-bfm*lp.mV[0];

        //calculate error
        mShadowError.mV[j] = 0.f;

        for (U32 i = 0; i < wpf.size(); ++i)
        {
            F32 lx = (wpf[i].mV[1]-bfb)/bfm;
            mShadowError.mV[j] += fabsf(wpf[i].mV[0]-lx);
        }

        mShadowError.mV[j] /= wpf.size();
        mShadowError.mV[j] /= size.mV[0];

        if (mShadowError.mV[j] > RenderShadowErrorCutoff)
        { //just use ortho projection
            mShadowFOV.mV[j] = -1.f;
            origin.clearVec();
            proj[j] = glm::ortho(min.mV[0], max.mV[0],
                                min.mV[1], max.mV[1],
                                -max.mV[2], -min.mV[2]);
            // <FS:Trish/> Ortho texels are the same size everywhere
            min_texel_size = llmin((max.mV[0] - min.mV[0]) / shadow_map_width, (max.mV[1] - min.mV[1]) / shadow_map_height);
        }
        else
        {
            //origin is where line x = 0;
            origin.setVec(0,bfb,0);

            F32 fovz = 1.f;
            F32 fovx = 1.f;

            LLVector3 zp;
            LLVector3 xp;

            for (U32 i = 0; i < wpf.size(); ++i)
            {
                LLVector3 atz = wpf[i]-origin;
                atz.mV[0] = 0.f;
                atz.normVec();
                if (fovz > -atz.mV[1])
                {
                    zp = wpf[i];
                    fovz = -atz.mV[1];
                }

                LLVector3 atx = wpf[i]-origin;
                atx.mV[2] = 0.f;
                atx.normVec();
                if (fovx > -atx.mV[1])
                {
                    fovx = -atx.mV[1];
                    xp = wpf[i];
                }
            }

            fovx = acos(fovx);
            fovz = acos(fovz);

            F32 cutoff = llmin((F32) RenderShadowFOVCutoff, 1.4f);

            mShadowFOV.mV[j] = fovx;

            if (fovx < cutoff && fovz > cutoff)
            {
                //x is a good fit, but z is too big, move away from zp enough so that fovz matches cutoff
                F32 d = zp.mV[2]/tan(cutoff);
                F32 ny = zp.mV[1] + fabsf(d);

                origin.mV[1] = ny;

                fovz = 1.f;
                fovx = 1.f;

                for (U32 i = 0; i < wpf.size(); ++i)
                {
                    LLVector3 atz = wpf[i]-origin;
                    atz.mV[0] = 0.f;
                    atz.normVec();
                    fovz = llmin(fovz, -atz.mV[1]);

                    LLVector3 atx = wpf[i]-origin;
                    atx.mV[2] = 0.f;
                    atx.normVec();
                    fovx = llmin(fovx, -atx.mV[1]);
                }

                fovx = acos(fovx);
                fovz = acos(fovz);

                mShadowFOV.mV[j] = cutoff;
            }


            origin += center;

            F32 ynear = -(max.mV[1]-origin.mV[1]);
            F32 yfar = -(min.mV[1]-origin.mV[1]);

            if (ynear < 0.1f) //keep a sensible near clip plane
            {
                F32 diff = 0.1f-ynear;
                origin.mV[1] += diff;
                ynear += diff;
                yfar += diff;
            }

            if (fovx > cutoff)
            { //just use ortho projection
                origin.clearVec();
                mShadowError.mV[j] = -1.f;
                proj[j] = glm::ortho(min.mV[0], max.mV[0],
                        min.mV[1], max.mV[1],
                        -max.mV[2], -min.mV[2]);
                // <FS:Trish/> Ortho texels are the same size everywhere
                min_texel_size = llmin((max.mV[0] - min.mV[0]) / shadow_map_width, (max.mV[1] - min.mV[1]) / shadow_map_height);
            }
            else
            {
                //get perspective projection
                view[j] = glm::inverse(view[j]);
                //llassert(origin.isFinite());

                glm::vec3 origin_agent(origin);

                //translate view to origin
                origin_agent = mul_mat4_vec3(view[j], origin_agent);

                eye = LLVector3(origin_agent);
                //llassert(eye.isFinite());
                if (!hasRenderDebugMask(LLPipeline::RENDER_DEBUG_SHADOW_FRUSTA) && !gCubeSnapshot)
                {
                    mShadowFrustOrigin[j] = eye;
                }

                view[j] = look(LLVector3(origin_agent), lightDir, -up);

                F32 fx = 1.f/tanf(fovx);
                F32 fz = 1.f/tanf(fovz);

                proj[j] = glm::mat4(-fx, 0, 0, 0,
                    0, (yfar + ynear) / (ynear - yfar), 0, -1.0f,
                    0, 0, -fz, 0,
                    0, (2.f * yfar * ynear) / (ynear - yfar), 0, 0);

                // <FS:Trish> Perspective texels grow with distance from the origin, so
                // the smallest ones are at the near plane: 2 * ynear * tan(fov) / resolution
                min_texel_size = 2.f * ynear * llmin(tanf(fovx) / shadow_map_width, tanf(fovz) / shadow_map_height);
                // </FS:Trish>
            }
        }
    }

    // <FS:Trish> FSRenderPhotoShadows: the near cascades' maps shifted by this frame's fraction of a texel
    if (!gCubeSnapshot)
    {
        FSPhotoShadows::jitterProjection((U32)j, proj[j], shadow_map_width, shadow_map_height);
    }
    // </FS:Trish>

    //shadow_cam.setFar(128.f);
    shadow_cam.setOriginAndLookAt(eye, up, center);

    shadow_cam.setOrigin(0,0,0);

    set_current_modelview(view[j]);
    // <FS:Trish> FSRenderShadowTexelSnap: the near cascades cull to the receivers' footprint, and draw with proj
    //set_current_projection(proj[j]);
    set_current_projection(fs_has_cull_proj ? fs_cull_proj : proj[j]);
    // </FS:Trish>

    LLViewerCamera::updateFrustumPlanes(shadow_cam, false, false, true);

    //shadow_cam.ignoreAgentFrustumPlane(LLCamera::AGENT_PLANE_NEAR);
    shadow_cam.getAgentPlane(LLCamera::AGENT_PLANE_NEAR).set(shadow_near_clip);

    //translate and scale to from [-1, 1] to [0, 1]
    glm::mat4 trans(0.5f, 0.0f, 0.0f, 0.0f,
                    0.0f, 0.5f, 0.0f, 0.0f,
                    0.0f, 0.0f, 0.5f, 0.0f,
                    0.5f, 0.5f, 0.5f, 1.0f);

    set_current_modelview(view[j]);
    set_current_projection(proj[j]);

    set_last_modelview(mShadowModelview[j]);
    set_last_projection(mShadowProjection[j]);

    mShadowModelview[j] = view[j];
    mShadowProjection[j] = proj[j];
    mSunShadowMatrix[j] = trans*proj[j]*view[j]*inv_view;

    // <FS:Trish> FSRenderMovingShadowHold, FSRenderMovingShadowCache: what this map is drawn with, worked out
    // as below and in fsParallelShadowCullDefer
    if (!gCubeSnapshot)
    {
        static LLCachedControl<F32> fs_min_caster_texels(gSavedSettings, "RenderShadowMinCasterTexels", 1.f);
        sFSCascadeHasProj[j] = true;
        sFSCascadeMinCaster[j] = (fs_min_caster_texels > 0.f && llfinite(min_texel_size))
            ? llmax(min_texel_size, 0.f) * fs_min_caster_texels * fs_shadow_cascade_caster_scale(j) : 0.f;
    }
    // </FS:Trish>

    stop_glerror();

    // <FS:Trish> FSPerfShadowCasterCulling: this cascade's receiver mask, before it is culled
    FSShadowCasterCulling::buildCascade(j, view[j], fs_slice, camera.getOrigin(), min_texel_size,
                                        (U32)llmax(shadow_map_width, shadow_map_height), texel_snap);
    // </FS:Trish>

    // <FS:Trish> FSPerfParallelShadowCull: culled with the other cascades after this loop, and drawn then
    if (fsParallelShadowCullDefer(j, shadow_cam, min_texel_size))
    {
        return;
    }
    // </FS:Trish>

    mRT->shadow[j].bindTarget();
    mRT->shadow[j].getViewport(gGLViewport);
    mRT->shadow[j].clear();

    {
        // <FS:Trish> Casters smaller than this many of the cascade's smallest texels can't
        // show up in it. Not applied to probe shadows, which use their own path.
        static LLCachedControl<F32> min_caster_texels(gSavedSettings, "RenderShadowMinCasterTexels", 1.f);
        // ...and more of them in the far cascades, where small objects barely show
        const F32 cascade_caster_scale = fs_shadow_cascade_caster_scale(j); // and in motion
        const F32 min_caster_size = (!gCubeSnapshot && min_caster_texels > 0.f && llfinite(min_texel_size))
            ? llmax(min_texel_size, 0.f) * min_caster_texels * cascade_caster_scale : 0.f;
        // </FS:Trish>
        static LLCullResult result[4];
        if (have_union_cull)
        {   // re-bucket the shared union cull down to this cascade's frustum
            // <FS:Trish>
            //bucketShadowCull(sUnionShadowResult, shadow_cam, result[j]);
            if (mFSShadowSharedSort) // FSPerfShadowSharedStateSort: with the cascade's render map
            {
                fs_bucket_shared_shadow_cull(sUnionShadowResult, shadow_cam, result[j], min_caster_size, j);
            }
            else
            {
                bucketShadowCull(sUnionShadowResult, shadow_cam, result[j], min_caster_size, j);
            }
            // </FS:Trish>
        }
        sShadowMinCasterSize = have_union_cull ? 0.f : min_caster_size; // <FS:Trish/> used by LLOctreeCullShadow
        fsShadowCacheBeginCascade(j, proj[j], view[j]); // <FS:Trish/> FSPerfShadowStaticCache
        fsShadowSinglePassBeginCascade(j, proj[j], view[j], result[j]); // <FS:Trish/> FSPerfShadowSinglePass
        FSShadowCasterCulling::setSerialCascade(have_union_cull ? -1 : j); // <FS:Trish/> FSPerfShadowCasterCulling
        renderShadow(view[j], proj[j], shadow_cam, result[j], true, !have_union_cull);
        FSShadowCasterCulling::setSerialCascade(-1); // <FS:Trish/>
        fsShadowSinglePassEndCascade(); // <FS:Trish/>
        fsShadowCacheEndCascade(); // <FS:Trish/>
        sShadowMinCasterSize = 0.f; // <FS:Trish/>
    }

    mRT->shadow[j].flush();

    if (!gPipeline.hasRenderDebugMask(LLPipeline::RENDER_DEBUG_SHADOW_FRUSTA) && !gCubeSnapshot)
    {
        mShadowCamera[j+4] = shadow_cam;
    }
}

// Projector shadows: the two stock slots, then FSRenderExtraSpotShadows' slots
void LLPipeline::fsShadowProjectors(FSSunShadowFrame& f)
{
    LLCamera& camera = *f.camera;
    glm::mat4& saved_proj = f.saved_proj;
    glm::mat4& saved_view = f.saved_view;
    glm::mat4& inv_view = f.inv_view;
    glm::mat4 (&view)[6] = f.view;
    glm::mat4 (&proj)[6] = f.proj;
    F32& near_clip = f.near_clip;
    F32 (&dist)[5] = f.dist;
    //hack to disable projector shadows
    bool gen_shadow = RenderShadowDetail > 1;

    if (gen_shadow)
    {
        if (!gCubeSnapshot) //skip updating spot shadow maps during cubemap updates
        {
            LLTrace::CountStatHandle<>* velocity_stat = LLViewerCamera::getVelocityStat();
            F32 fade_amt = gFrameIntervalSeconds.value()
                * (F32)llmax(LLTrace::get_frame_recording().getLastRecording().getSum(*velocity_stat) / LLTrace::get_frame_recording().getLastRecording().getDuration().value(), 1.0);

            // should never happen
            llassert(mTargetShadowSpotLight[0] != mTargetShadowSpotLight[1] || mTargetShadowSpotLight[0].isNull());

            // <FS:Trish> More than two projector shadows take a slot assignment that handles any
            // count; the stock two keep the loop below
            const U32 fs_spot_count = fsSpotShadowCount();
            if (fs_spot_count > 2)
            {
                fsUpdateSpotShadowSlots(fade_amt, fs_spot_count);
            }
            else
            // </FS:Trish>
            //update shadow targets
            for (U32 i = 0; i < 2; i++)
            { //for each current shadow
                LLViewerCamera::sCurCameraID = (LLViewerCamera::eCameraID)(LLViewerCamera::CAMERA_SPOT_SHADOW0 + i);

                if (mShadowSpotLight[i].notNull() &&
                    (mShadowSpotLight[i] == mTargetShadowSpotLight[0] ||
                        mShadowSpotLight[i] == mTargetShadowSpotLight[1]))
                { //keep this spotlight
                    mSpotLightFade[i] = llmin(mSpotLightFade[i] + fade_amt, 1.f);
                }
                else
                { //fade out this light
                    mSpotLightFade[i] = llmax(mSpotLightFade[i] - fade_amt, 0.f);

                    if (mSpotLightFade[i] == 0.f || mShadowSpotLight[i].isNull())
                    { //faded out, grab one of the pending spots (whichever one isn't already taken)
                        if (mTargetShadowSpotLight[0] != mShadowSpotLight[(i + 1) % 2])
                        {
                            mShadowSpotLight[i] = mTargetShadowSpotLight[0];
                        }
                        else
                        {
                            mShadowSpotLight[i] = mTargetShadowSpotLight[1];
                        }
                    }
                }
            }
        }

        // this should never happen
        llassert(mShadowSpotLight[0] != mShadowSpotLight[1] || mShadowSpotLight[0].isNull());

        for (S32 i = 0; i < 2; i++)
        {
            FS_RECORD_BLOCK_TIME(FTM_FS_SHADOW_PROJECTOR); // <FS:Trish/>
            set_current_modelview(saved_view);
            set_current_projection(saved_proj);

            if (mShadowSpotLight[i].isNull())
            {
                fsSpotCacheForget(i); // <FS:Trish/>
                continue;
            }

            LLVOVolume* volume = mShadowSpotLight[i]->getVOVolume();

            if (!volume)
            {
                mShadowSpotLight[i] = NULL;
                fsSpotCacheForget(i); // <FS:Trish/>
                continue;
            }

            LLDrawable* drawable = mShadowSpotLight[i];

            LLVector3 params = volume->getSpotLightParams();
            F32 fov = params.mV[0];

            //get agent->light space matrix (modelview)
            LLVector3 center = drawable->getPositionAgent();
            LLQuaternion quat = volume->getRenderRotation();

            //get near clip plane
            LLVector3 scale = volume->getScale();
            LLVector3 at_axis(0, 0, -scale.mV[2] * 0.5f);
            at_axis *= quat;

            LLVector3 np = center + at_axis;
            at_axis.normVec();

            //get origin that has given fov for plane np, at_axis, and given scale
            F32 dist = (scale.mV[1] * 0.5f) / tanf(fov * 0.5f);

            LLVector3 origin = np - at_axis * dist;

            LLMatrix4 mat(quat, LLVector4(origin, 1.f));

            view[i + 4] = glm::make_mat4((F32*)mat.mMatrix);

            view[i + 4] = glm::inverse(view[i + 4]);

            //get perspective matrix
            F32 near_clip = dist + 0.01f;
            F32 width = scale.mV[VX];
            F32 height = scale.mV[VY];
            F32 far_clip = dist + volume->getLightRadius() * 1.5f;

            F32 fovy = fov; // radians
            F32 aspect = width / height;

            proj[i + 4] = glm::perspective(fovy, aspect, near_clip, far_clip);

            //translate and scale to from [-1, 1] to [0, 1]
            glm::mat4 trans(0.5f, 0.0f, 0.0f, 0.0f,
                            0.0f, 0.5f, 0.0f, 0.0f,
                            0.0f, 0.0f, 0.5f, 0.0f,
                            0.5f, 0.5f, 0.5f, 1.0f);

            set_current_modelview(view[i + 4]);
            set_current_projection(proj[i + 4]);

            mSunShadowMatrix[i + 4] = trans * proj[i + 4] * view[i + 4] * inv_view;

            set_last_modelview(mShadowModelview[i + 4]);
            set_last_projection(mShadowProjection[i + 4]);

            mShadowModelview[i + 4] = view[i + 4];
            mShadowProjection[i + 4] = proj[i + 4];

            // <FS:Trish> While the light and its settings are unchanged, re-render its shadow only every N frames
            static LLCachedControl<U32> spot_update_interval(gSavedSettings, "FSRenderSpotShadowUpdateInterval", 1);
            SpotShadowState& spot_state = mSpotShadowState[i];
            const U32 spot_interval = llclamp((U32)FSFrameBudget::applyInterval(FSBudgetKnob::ProjectorShadowInterval, (S32)spot_update_interval, 16), 1U, 16U); // <FS:Trish/> FSRenderFrameBudget
            const FSSpotShadowKey spot_key = { drawable, mSpotShadow[i].getDepth(), center, quat, scale, params,
                                               volume->getLightRadius() };
            const bool spot_unchanged = fs_spot_unchanged(spot_state, spot_key);
            const bool spot_skip = spot_interval > 1 && spot_unchanged && (mShadowFrame - spot_state.mFrame) < spot_interval;
            // FSPerfSpotShadowCache: also kept while nothing it shows can have changed. The frustum
            // built for the test is the one the render below uses.
            LLCamera shadow_cam = camera;
            bool shadow_cam_set = false;
            bool spot_still = false;
            if (!gCubeSnapshot && !spot_skip && spot_unchanged && mFSSpotCacheInUse)
            {
                shadow_cam.setFar(far_clip);
                shadow_cam.setOrigin(origin);
                LLViewerCamera::updateFrustumPlanes(shadow_cam, false, false, true);
                shadow_cam_set = true;
                spot_still = fsSpotShadowStill(i, shadow_cam);
            }
            // fs_log_spot_shadow_stats
            if (!gCubeSnapshot)
            {
                sFSSpotStats.mSkipped += spot_skip ? 1 : 0;
                sFSSpotStats.mStill += (!spot_skip && spot_still) ? 1 : 0;
            }
            //if (!gCubeSnapshot) //skip updating spot shadow maps during cubemap updates
            if (!gCubeSnapshot && !spot_skip && !spot_still) //skip updating spot shadow maps during cubemap updates
            // </FS:Trish>
            {
                fs_spot_record(spot_state, spot_key, mShadowFrame); // <FS:Trish/>
                // <FS:Trish> already built for the cache test
                //LLCamera shadow_cam = camera;
                //shadow_cam.setFar(far_clip);
                //shadow_cam.setOrigin(origin);
                //
                //LLViewerCamera::updateFrustumPlanes(shadow_cam, false, false, true);
                if (!shadow_cam_set)
                {
                    shadow_cam.setFar(far_clip);
                    shadow_cam.setOrigin(origin);

                    LLViewerCamera::updateFrustumPlanes(shadow_cam, false, false, true);
                }
                // </FS:Trish>

                //

                // <FS:Trish> FSPerfSpotShadowSplit: static casters kept, only the dynamic ones drawn
                static LLCullResult result[2];
                LLViewerCamera::sCurCameraID = (LLViewerCamera::eCameraID)(LLViewerCamera::CAMERA_SPOT_SHADOW0 + i);
                if (!fsRenderSpotShadowSplit(i, drawable, view[i + 4], proj[i + 4], shadow_cam, result[i], spot_unchanged))
                {
                // </FS:Trish>
                LLTimer fs_stat_timer; // <FS:Trish/> fs_log_spot_shadow_stats
                fsBeginSpotColoredShadow(i, drawable); // <FS:Trish/> coloured projector shadows, before the target is bound
                mSpotShadow[i].bindTarget();
                mSpotShadow[i].getViewport(gGLViewport);
                mSpotShadow[i].clear();

                //static LLCullResult result[2]; // <FS:Trish/> above

                LLViewerCamera::sCurCameraID = (LLViewerCamera::eCameraID)(LLViewerCamera::CAMERA_SPOT_SHADOW0 + i);

                RenderSpotLight = drawable;

                fsBeginSpotAvatarPass(drawable, shadow_cam, proj[i + 4], mSpotShadow[i].getHeight()); // <FS:Trish/> FSPerfProjectorShadowAvatarCull
                renderShadow(view[i + 4], proj[i + 4], shadow_cam, result[i], false);
                fsEndSpotAvatarPass(); // <FS:Trish/>
                fsEndSpotColoredShadow(); // <FS:Trish/>
                fsSpotShadowRecord(i, result[i], proj[i + 4] * view[i + 4]); // <FS:Trish/> FSPerfSpotShadowCache

                RenderSpotLight = nullptr;

                mSpotShadow[i].flush();
                // <FS:Trish> fs_log_spot_shadow_stats
                ++sFSSpotStats.mWhole;
                sFSSpotStats.mColored += mFSSpotColoredDrawn[i] ? 1 : 0;
                sFSSpotStats.mStaticMs += fs_stat_timer.getElapsedTimeF64() * 1000.0;
                // </FS:Trish>
                } // <FS:Trish/>
            }
        }

        fsRenderExtraSpotShadows(camera, saved_view, saved_proj, inv_view); // <FS:Trish/> slots 2+
        fs_log_spot_shadow_stats(); // <FS:Trish/>
    }
    else
    { //no spotlight shadows
        mShadowSpotLight[0] = mShadowSpotLight[1] = NULL;
        // <FS:Trish>
        for (U32 i = 2; i < FS_MAX_SPOT_SHADOWS; i++)
        {
            mShadowSpotLight[i] = NULL;
        }
        if (mFSSpotCacheInUse)
        {
            fsSpotCacheForgetAll();
        }
        // </FS:Trish>
    }
}


// <FS:Trish>
// A cube face camera has a 90 degree FOV, so anything a face sees closer than view depth d lies in the
// axis aligned cube of half size d around the probe. Fitting each cascade to that cube instead of one
// face's frustum makes the shadow maps valid for every face of the probe; each face only needs its own
// shadow matrix (it includes the face's inverse view). The split distances are made face independent
// for the same reason. Probe shadows are low resolution and blurred, so the looser ortho fit doesn't show.
bool LLPipeline::generateProbeSunShadow(LLCamera& camera, const LLVector3& light_dir, const LLPlane& shadow_near_clip,
                                        const glm::mat4& inv_view, glm::mat4* view, glm::mat4* proj)
{
    static LLCachedControl<bool> shared_probe_shadows(gSavedSettings, "RenderReflectionProbeSharedShadows", false);
    if (!shared_probe_shadows || mRT != &mAuxillaryRT || !mRT->shadow[0].isComplete() || !mRT->shadow[1].isComplete())
    {
        mProbeShadowCache.mValid = false; // the per-face path draws into these maps with its own matrices
        return false;
    }

    LL_PROFILE_ZONE_SCOPED_CATEGORY_PIPELINE;

    // Moving casters can lag by up to this much in a probe, about one probe update
    constexpr F32 MAX_SHARED_SHADOW_AGE = 2.f;

    const LLVector3 eye = camera.getOrigin();
    U32 caster_types = 0;
    {
        static const U32 types[] = { RENDER_TYPE_AVATAR, RENDER_TYPE_CONTROL_AV, RENDER_TYPE_VOLUME, RENDER_TYPE_TREE,
                                     RENDER_TYPE_GRASS, RENDER_TYPE_TERRAIN, RENDER_TYPE_SIMPLE, RENDER_TYPE_GLTF_PBR };
        for (U32 i = 0; i < LL_ARRAY_SIZE(types); ++i)
        {
            if (hasRenderType(types[i]))
            {
                caster_types |= 1 << i;
            }
        }
    }
    ProbeShadowCache& cache = mProbeShadowCache;

    const bool reuse = cache.mValid &&
        cache.mEye == eye &&
        cache.mCasterTypes == caster_types &&
        cache.mLightDir * light_dir > 0.9999f &&
        cache.mShadowWidth == mRT->shadow[0].getWidth() &&
        cache.mShadowTex[0] == mRT->shadow[0].getDepth() &&
        cache.mShadowTex[1] == mRT->shadow[1].getDepth() &&
        gFrameTimeSeconds - cache.mTime < MAX_SHARED_SHADOW_AGE &&
        gFrameTimeSeconds >= cache.mTime;

    if (!reuse)
    {
        cache.mValid = false;

        // Same split distribution as generateSunShadow over the probe's whole range, without the
        // face dependent terms, then the same stretch it applies to cube snapshots
        const F32 near_clip = 0.1f;
        const F32 far_clip = llclamp(camera.getFar(), 16.f, 512.f);
        const F32 range = far_clip - near_clip;
        const F32 sxp = RenderShadowSplitExponent.mV[1];

        LLVector4 clip;
        for (U32 i = 0; i < 4; ++i)
        {
            clip.mV[i] = near_clip + range * powf((F32)(i + 1) / 4.f, sxp);
        }
        clip.mV[0] *= 1.25f;
        clip.mV[1] = clip.mV[2];
        clip.mV[2] = clip.mV[3];
        clip.mV[3] *= 1.5f;

        LLVector3 up = fabsf(light_dir.mV[VZ]) > 0.75f ? LLVector3::x_axis : LLVector3::z_axis;

        for (U32 j = 0; j < 2; ++j)
        {
            LLViewerCamera::sCurCameraID = (LLViewerCamera::eCameraID)(LLViewerCamera::CAMERA_SUN_SHADOW0 + j);

            // cube covering every face out to this cascade's far split, with the usual 1.25 padding
            const F32 h = clip.mV[j] * 1.25f;

            glm::mat4 cview = look(eye, light_dir, -up);

            LLVector3 mn, mx;
            for (U32 c = 0; c < 8; ++c)
            {
                LLVector3 corner(eye.mV[VX] + ((c & 1) ? h : -h),
                                 eye.mV[VY] + ((c & 2) ? h : -h),
                                 eye.mV[VZ] + ((c & 4) ? h : -h));
                LLVector3 p(mul_mat4_vec3(cview, glm::vec3(corner)));
                if (c == 0)
                {
                    mn = mx = p;
                }
                else
                {
                    update_min_max(mn, mx, p);
                }
            }

            // see the union cull in generateSunShadow for why the depth range is padded
            const F32 zpad = llmax(mx.mV[0] - mn.mV[0], mx.mV[1] - mn.mV[1]) * 0.5f + 1.f;
            glm::mat4 cproj = glm::ortho(mn.mV[0], mx.mV[0], mn.mV[1], mx.mV[1], -mx.mV[2] - zpad, -mn.mV[2] + zpad);

            LLCamera shadow_cam = camera;
            shadow_cam.setOriginAndLookAt(eye, up, (mn + mx) * 0.5f);
            shadow_cam.setOrigin(0, 0, 0);

            set_current_modelview(cview);
            set_current_projection(cproj);
            LLViewerCamera::updateFrustumPlanes(shadow_cam, false, false, true);
            shadow_cam.getAgentPlane(LLCamera::AGENT_PLANE_NEAR).set(shadow_near_clip);

            set_last_modelview(mShadowModelview[j]);
            set_last_projection(mShadowProjection[j]);
            mShadowModelview[j] = cview;
            mShadowProjection[j] = cproj;
            mShadowError.mV[j] = -1.f;
            mShadowFOV.mV[j] = -1.f;

            mRT->shadow[j].bindTarget();
            mRT->shadow[j].getViewport(gGLViewport);
            mRT->shadow[j].clear();
            {
                static LLCullResult result[2];
                renderShadow(cview, cproj, shadow_cam, result[j], true, true);
            }
            mRT->shadow[j].flush();

            cache.mView[j] = cview;
            cache.mProj[j] = cproj;
        }

        cache.mEye = eye;
        cache.mCasterTypes = caster_types;
        cache.mLightDir = light_dir;
        cache.mShadowTex[0] = mRT->shadow[0].getDepth();
        cache.mShadowTex[1] = mRT->shadow[1].getDepth();
        cache.mShadowWidth = mRT->shadow[0].getWidth();
        cache.mClipPlanes = clip;
        cache.mTime = gFrameTimeSeconds;
        cache.mValid = true;
    }

    //translate and scale to from [-1, 1] to [0, 1]
    const glm::mat4 trans(0.5f, 0.0f, 0.0f, 0.0f,
                          0.0f, 0.5f, 0.0f, 0.0f,
                          0.0f, 0.0f, 0.5f, 0.0f,
                          0.5f, 0.5f, 0.5f, 1.0f);

    mSunClipPlanes = cache.mClipPlanes;
    for (U32 j = 0; j < 2; ++j)
    {
        view[j] = cache.mView[j];
        proj[j] = cache.mProj[j];
        mSunShadowMatrix[j] = trans * proj[j] * view[j] * inv_view;
    }

    return true;
}
