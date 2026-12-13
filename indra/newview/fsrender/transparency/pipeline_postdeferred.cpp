/**
 * @file pipeline_postdeferred.cpp
 * @brief Rendering pipeline: passes after lighting: fog, alpha, WBOIT, overlays. Split from pipeline.cpp (2026-12-03, render-architecture), code moved unchanged.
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

// ---- pipeline.cpp lines 6132-6784 (from LLPipeline::renderGeomPostDeferred) ----
// </FS:Trish>

void LLPipeline::renderGeomPostDeferred(LLCamera& camera)
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_DRAWPOOL;
    LL_PROFILE_GPU_ZONE("renderGeomPostDeferred");

    // <FS:Trish> GCP: mInForwardAlphaPass (set by the caller around this whole pass) makes bindDeferredShader treat
    // a shader as tracing its own screen-space reflections: last frame's scene bound as sceneMap, no SSR mip scale.
    // Only the transparent shaders trace. Set around the whole pass it also caught the other post-deferred shaders
    // (fullbright shiny, glow, the haze passes), which then got the trace bindings and uniforms set up for nothing:
    // none of them traces (fullbright shiny passes glossiness 0, below the SSR roughness cut, and isn't transparent).
    // Here it holds only while the alpha pools draw.
    struct FSForwardAlphaScope
    {
        bool& mFlag;
        const bool mOuter;
        explicit FSForwardAlphaScope(bool& flag) : mFlag(flag), mOuter(flag) { mFlag = false; }
        ~FSForwardAlphaScope() { mFlag = mOuter; }
    } fs_forward_alpha(mInForwardAlphaPass);
    // </FS:Trish>

    if (gUseWireframe)
    {
        glPolygonMode(GL_FRONT_AND_BACK, GL_LINE);
    }

    U32 cur_type = 0;

    LLGLEnable cull(GL_CULL_FACE);

    bool done_atmospherics = LLPipeline::sRenderingHUDs; //skip atmospherics on huds
    bool done_water_haze = done_atmospherics;
    // <FS:Trish> Nor the water exclusion mask: the HUD pass cleared the full screen mask and drew the main view's
    // water faces (its state sort doesn't reset them) into it with HUD matrices, for nothing to read
    //bool done_water_exclusion = false;
    bool done_water_exclusion = LLPipeline::sRenderingHUDs;
    // </FS:Trish>
    bool fs_foam_depth_done = false; // <FS:Trish/> shoreline foam depth
    bool fs_tag_depth_done = false; // <FS:Trish/> FSNameTagIgnoreAlpha
    bool fs_ssr_staged = false; // <FS:Trish/> fsStageScreenSpaceReflections
    bool id_after_water_done = false; // <ID:Weather/> FSFramePoint::AfterWater
    sFSTagDepthHazeFrame = U32_MAX; // <FS:Trish/> only a snapshot of this pass is shared with its water haze

    // do water exclusion just before water pass.
    U32 water_exclusion_pass = LLDrawPool::POOL_WATEREXCLUSION;

    // do atmospheric haze just before post water alpha
    U32 atmospherics_pass = LLDrawPool::POOL_ALPHA_POST_WATER;

    if (LLPipeline::sUnderWaterRender)
    { // if under water, do atmospherics just before the water pass
        atmospherics_pass = LLDrawPool::POOL_WATER;
    }

    // do water haze just before pre water alpha
    U32 water_haze_pass = LLDrawPool::POOL_ALPHA_PRE_WATER;

    calcNearbyLights(camera);
    setupHWLights();

    // <FS:Trish> FSRenderVolumetricFog: the main view's froxel grid, from this frame's shadow maps and nearby
    // lights, before the haze pass and the alpha that read it
    FSVolumetricFog::render();
    // </FS:Trish>
    // <FS:Trish> FSRenderAerialPerspectiveLUT: the main view's haze table, before the haze pass and the alpha that
    // read it
    FSAerialPerspective::render();
    // </FS:Trish>

    gGL.setSceneBlendType(LLRender::BT_ALPHA);
    gGL.setColorMask(true, false);

    // <FS:Trish> FSRenderTAA: the highlights and debug displays wait for the resolve (fs_render_taa_overlays)
    bool fs_taa_dropped_overlays = false;
    const bool fs_taa_overlays = FSTAA::beginDeferOverlays(fs_taa_main_view(*this, camera), fs_taa_dropped_overlays);
    if (fs_taa_dropped_overlays)
    {
        mHighlightFaces.clear(); // an earlier frame's may be among them, and their faces gone
    }
    if (fs_taa_overlays)
    {
        // the render types of this pass, which renderDebug picks the partitions it draws by
        static_assert(sizeof(sFSTAAOverlayRenderTypes) == sizeof(mRenderTypeEnabled), "render type mask size");
        memcpy(sFSTAAOverlayRenderTypes, mRenderTypeEnabled, sizeof(mRenderTypeEnabled));
    }
    // </FS:Trish>

    // <FS:Trish> Avatars only snapshot: the flat background goes in before any alpha is blended
    // over it. No haze either: it would fog the background differently over black and over white,
    // which the matte reads as coverage, and that is what left the old matte opaque.
    if (isAvatarOnlyRender())
    {
        renderAvatarOnlyBackground();
        done_atmospherics = true;
        done_water_haze = true;
    }
    // </FS:Trish>

    pool_set_t::iterator iter1 = mPools.begin();

    if (gDebugGL || gDebugPipeline)
    {
        LLGLState::checkStates(GL_FALSE);
    }

    // turn off atmospherics and water haze for low detail reflection probe
    static LLCachedControl<S32> probe_level(gSavedSettings, "RenderReflectionProbeLevel", 0);
    bool low_detail_probe = probe_level == 0 && gCubeSnapshot;
    done_atmospherics = done_atmospherics || low_detail_probe;
    done_water_haze   = done_water_haze || low_detail_probe;



    while ( iter1 != mPools.end() )
    {
        LLDrawPool *poolp = *iter1;

        cur_type = poolp->getType();

        if (cur_type >= water_exclusion_pass && !done_water_exclusion)
        { // do water exclusion against depth buffer before rendering alpha
            FS_RECORD_BLOCK_TIME(FTM_FS_POST_HAZE); // <FS:Trish/>
            doWaterExclusionMask();
            done_water_exclusion = true;
        }

        if (cur_type >= atmospherics_pass && !done_atmospherics)
        { // do atmospherics against depth buffer before rendering alpha
            FS_RECORD_BLOCK_TIME(FTM_FS_POST_HAZE); // <FS:Trish/>
            doAtmospherics();
            done_atmospherics = true;
            // <FS:Trish> FSRenderTAA: the hazed scene before the blended alpha, for the reactive mask
            FSTAA::capturePreAlpha(mRT->screen, fs_taa_main_view(*this, camera));
            // </FS:Trish>
        }

        // <FS:Trish> Screen-space reflections: the scene for next frame's reflections is taken here,
        // before the alpha blended over it, so its colour and depth describe the same surfaces
        if (cur_type >= LLDrawPool::POOL_ALPHA_POST_WATER && !fs_ssr_staged)
        {
            fs_ssr_staged = true;
            // the main camera's scene only: not a probe or mirror capture, the HUD, an impostor or
            // an avatars only snapshot pass
            if (&camera == LLViewerCamera::getInstance() && !gCubeSnapshot && !sRenderingHUDs && !sImpostorRender &&
                mRT == &mMainRT && !isAvatarOnlyRender())
            {
                fsStageScreenSpaceReflections();
            }
        }
        // </FS:Trish>

        // <FS:Trish> FSNameTagIgnoreAlpha: the depth before any alpha, after the fullbright pools
        if (cur_type >= LLDrawPool::POOL_ALPHA_PRE_WATER && !fs_tag_depth_done)
        {
            fs_take_tag_depth(*this);
            fs_tag_depth_done = true;
        }
        // </FS:Trish>

        if (cur_type >= water_haze_pass && !done_water_haze)
        { // do water haze against depth buffer before rendering alpha
            FS_RECORD_BLOCK_TIME(FTM_FS_POST_HAZE); // <FS:Trish/>
            // <FS:Trish> Above water the haze only draws over the water faces: with none in this view it bound the
            // full deferred shader (and in probe faces copied depth first) to draw nothing
            //doWaterHaze();
            LLDrawPool* fs_water_pool = findPool(LLDrawPool::POOL_WATER);
            if (LLPipeline::sUnderWaterRender ||
                (fs_water_pool && !static_cast<LLFacePool*>(fs_water_pool)->mDrawFace.empty()))
            {
                doWaterHaze();
            }
            // </FS:Trish>
            done_water_haze = true;
        }

        // <FS:Trish> Shoreline foam: the opaque scene's depth, before the alpha below the water line
        if (cur_type >= LLDrawPool::POOL_ALPHA_PRE_WATER && !fs_foam_depth_done)
        {
            LLDrawPoolWater::fsCaptureFoamDepth(mRT->screen);
            fs_foam_depth_done = true;
        }
        // </FS:Trish>

        // <ID:Weather> After the water and the haze, before the alpha over the water
        if (cur_type >= LLDrawPool::POOL_ALPHA_POST_WATER && !id_after_water_done)
        {
            id_after_water_done = true;
            FSFrameHooks::run(FSFramePoint::AfterWater, *this, FSFrameData::get().mActive && FSFrameData::isMainView(*this, camera));
        }
        // </ID:Weather>

        pool_set_t::iterator iter2 = iter1;
        if (hasRenderType(poolp->getType()) && poolp->getNumPostDeferredPasses() > 0)
        {
            LL_PROFILE_ZONE_NAMED_CATEGORY_DRAWPOOL("deferred poolrender");
            FS_RECORD_BLOCK_TIME(fs_pool_timer(FTM_FS_POST_POOL, cur_type)); // <FS:Trish/>

            gGLLastMatrix = NULL;
            gGL.loadMatrix(gGLModelView);

            // <FS:Trish> GCP: transparent surfaces trace their own reflections (see FSForwardAlphaScope above)
            mInForwardAlphaPass = fs_forward_alpha.mOuter &&
                (cur_type == LLDrawPool::POOL_ALPHA_PRE_WATER || cur_type == LLDrawPool::POOL_ALPHA_POST_WATER);
            // </FS:Trish>

            for( S32 i = 0; i < poolp->getNumPostDeferredPasses(); i++ )
            {
                LLVertexBuffer::unbind();
                // <FS:Trish> Second Life viewer PR #6868 (secondlife/viewer#5237, legacy hair black on impostors): the forward shaders write colour only, so an impostor's
                // passes draw to its colour buffer only; otherwise its normal and specular buffers got garbage. Set
                // per pass, since binding other targets resets it.
                if (sImpostorRender)
                {
                    LLRenderTarget* target = LLRenderTarget::getCurrentBoundTarget();
                    if (target && target->getNumTextures() > 1)
                    {
                        GLenum buff = GL_COLOR_ATTACHMENT0;
                        glDrawBuffers(1, &buff);
                    }
                }
                // </FS:Trish>
                poolp->beginPostDeferredPass(i);
                for (iter2 = iter1; iter2 != mPools.end(); iter2++)
                {
                    LLDrawPool *p = *iter2;
                    if (p->getType() != cur_type)
                    {
                        break;
                    }

                    p->renderPostDeferred(i);
                }
                poolp->endPostDeferredPass(i);
                LLVertexBuffer::unbind();

                if (gDebugGL || gDebugPipeline)
                {
                    LLGLState::checkStates(GL_FALSE);
                }
            }
            mInForwardAlphaPass = false; // <FS:Trish/> GCP: only while the alpha pools draw
        }
        else
        {
            // Skip all pools of this type
            for (iter2 = iter1; iter2 != mPools.end(); iter2++)
            {
                LLDrawPool *p = *iter2;
                if (p->getType() != cur_type)
                {
                    break;
                }
            }
        }
        iter1 = iter2;
        stop_glerror();
    }

    gGLLastMatrix = NULL;
    gGL.matrixMode(LLRender::MM_MODELVIEW);
    gGL.loadMatrix(gGLModelView);

    // <ID:Weather> No pool at or after the post-water alpha
    if (!id_after_water_done)
    {
        FSFrameHooks::run(FSFramePoint::AfterWater, *this, FSFrameData::get().mActive && FSFrameData::isMainView(*this, camera));
    }
    // </ID:Weather>

    // <FS:Trish> No pool at or after the post-water alpha: the scene is complete without it, take it now
    if (!fs_ssr_staged && &camera == LLViewerCamera::getInstance() && !gCubeSnapshot && !sRenderingHUDs && !sImpostorRender &&
        mRT == &mMainRT && !isAvatarOnlyRender())
    {
        fsStageScreenSpaceReflections();
    }
    // </FS:Trish>

    // <FS:Trish> FSRenderTAA: drawn after the resolve instead, unjittered
    //if (!gCubeSnapshot)
    FSTAA::endDeferOverlays();
    if (!gCubeSnapshot && !fs_taa_overlays)
    // </FS:Trish>
    {
        // debug displays
        renderHighlights();
        mHighlightFaces.clear();

        renderDebug();
    }

    if (gUseWireframe)
    {
        glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
    }
}

// FSRenderTAA: whether the held back overlays will draw anything that needs a depth test
// (renderFinalize builds the conservative depth only then). renderDebug's list, roughly; what
// it misses is still drawn, tested against the scene's own depth.
bool fs_taa_overlays_visible(LLPipeline& pipe, bool debug_alpha)
{
    if (debug_alpha)
    {
        return true;
    }
    if (pipe.hasRenderDebugFeatureMask(LLPipeline::RENDER_DEBUG_FEATURE_SELECTED) &&
        (!pipe.mHighlightFaces.empty() ||
         (LLSelectMgr::getInstance()->getTEMode() && !LLSelectMgr::getInstance()->getSelection()->isEmpty())))
    {
        return true;
    }
    if (pipe.hasRenderDebugMask(LLPipeline::RENDER_DEBUG_OCTREE | LLPipeline::RENDER_DEBUG_OCCLUSION | LLPipeline::RENDER_DEBUG_LIGHTS |
                                LLPipeline::RENDER_DEBUG_BATCH_SIZE | LLPipeline::RENDER_DEBUG_UPDATE_TYPE | LLPipeline::RENDER_DEBUG_BBOXES |
                                LLPipeline::RENDER_DEBUG_NORMALS | LLPipeline::RENDER_DEBUG_POINTS | LLPipeline::RENDER_DEBUG_TEXTURE_AREA |
                                LLPipeline::RENDER_DEBUG_TEXTURE_ANIM | LLPipeline::RENDER_DEBUG_RAYCAST | LLPipeline::RENDER_DEBUG_AVATAR_VOLUME |
                                LLPipeline::RENDER_DEBUG_AVATAR_JOINTS | LLPipeline::RENDER_DEBUG_AGENT_TARGET | LLPipeline::RENDER_DEBUG_SHADOW_FRUSTA |
                                LLPipeline::RENDER_DEBUG_TEXEL_DENSITY | LLPipeline::RENDER_DEBUG_NODES | LLPipeline::RENDER_DEBUG_REFLECTION_PROBES |
                                LLPipeline::RENDER_DEBUG_WIND_VECTORS | LLPipeline::RENDER_DEBUG_COMPOSITION))
    {
        return true;
    }
    if (LLPathingLib::getInstance())
    {
        LLHandle<LLFloaterPathfindingCharacters> characters = LLFloaterPathfindingCharacters::getInstanceHandle();
        if (!characters.isDead() &&
            (characters.get()->getVisible() || (gAgentCamera.cameraMouselook() && characters.get()->getLastVisible())))
        {
            return true;
        }
        LLHandle<LLFloaterPathfindingConsole> console = LLFloaterPathfindingConsole::getInstanceHandle();
        if (!console.isDead() &&
            (console.get()->getVisible() || (gAgentCamera.cameraMouselook() && console.get()->getLastVisible())))
        {
            return true;
        }
    }
    return false;
}

// FSRenderTAA: the selection highlights (renderHighlights), "Highlight Transparent" and the debug displays
// (renderDebug) of a frame TAA ran in. renderGeomPostDeferred held them back from the jittered alpha pass,
// where they moved by up to a pixel every frame; renderFinalize calls this right after the resolve, so
// they go into the resolved HDR scene with the plain projection, the matrices and the GL state they were
// drawn with before. Selection silhouettes, hover outlines, beacons and the physics shapes are drawn after
// the present, as before, never jittered.
void fs_render_taa_overlays(LLPipeline& pipe, bool debug_alpha)
{
    LL_PROFILE_GPU_ZONE("taa overlays");

    LLVertexBuffer::unbind();
    FSTAA::beginOverlays(pipe.mRT->screen);

    gGL.matrixMode(LLRender::MM_PROJECTION);
    gGL.pushMatrix();
    gGL.loadMatrix(gGLProjection);
    gGL.matrixMode(LLRender::MM_MODELVIEW);
    gGL.pushMatrix();
    gGLLastMatrix = NULL;
    gGL.loadMatrix(gGLModelView);
    {
        // display()'s depth test, renderGeomPostDeferred's culling, blending and colour mask (no alpha:
        // that is the glow source)
        LLGLDepthTest depth(GL_TRUE, GL_TRUE, GL_LEQUAL);
        LLGLEnable cull(GL_CULL_FACE);
        gGL.setSceneBlendType(LLRender::BT_ALPHA);
        gGL.setColorMask(true, false);
        if (gUseWireframe)
        {
            glPolygonMode(GL_FRONT_AND_BACK, GL_LINE);
        }

        {
            // These are faces drawn over their own surface. The conservative depth there can be nearer
            // than the face by its slope over up to a pixel each way: moved toward the camera by that.
            LLGLEnable offset(GL_POLYGON_OFFSET_FILL);
            FSReverseZ::polygonOffset(-3.f, -4.f);

            LLDrawPoolAlpha* alpha_pool = debug_alpha ? (LLDrawPoolAlpha*)pipe.getPool(LLDrawPool::POOL_ALPHA_POST_WATER) : nullptr;
            if (alpha_pool)
            {
                // the alpha pool's state at its call (forwardRender): blended, the alpha kept, no depth written
                LLGLSPipelineAlpha gls_pipeline_alpha;
                LLGLDepthTest alpha_depth(GL_TRUE, GL_FALSE);
                gGL.blendFunc(LLRender::BF_SOURCE_ALPHA, LLRender::BF_ONE_MINUS_SOURCE_ALPHA,
                              LLRender::BF_ZERO, LLRender::BF_ONE_MINUS_SOURCE_ALPHA);
                alpha_pool->renderDebugAlpha();
                gGL.setSceneBlendType(LLRender::BT_ALPHA);
            }

            pipe.renderHighlights();
            pipe.mHighlightFaces.clear();

            FSReverseZ::polygonOffset(0.f, 0.f);
        }

        gGLLastMatrix = NULL;
        gGL.loadMatrix(gGLModelView);
        pipe.renderDebug();
        glClearColor(0.f, 0.f, 0.f, 0.f); // renderFinalize's, the pathfinding display may have changed it

        if (gUseWireframe)
        {
            glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
        }
    }
    gGL.matrixMode(LLRender::MM_PROJECTION);
    gGL.popMatrix();
    gGL.matrixMode(LLRender::MM_MODELVIEW);
    gGL.popMatrix();
    gGLLastMatrix = NULL;
    gGL.setSceneBlendType(LLRender::BT_ALPHA);
    gGL.setColorMask(true, true);
    pipe.enableLightsFullbright(); // as renderFinalize left them
    LLVertexBuffer::unbind();

    FSTAA::endOverlays(pipe.mRT->screen, pipe.mRT->deferredScreen);
}
// </FS:Trish>

// <FS:Trish> Weighted blended order-independent transparency (McGuire and Bavoil 2013), behind
// FSRenderAlphaWBOIT. The alpha pools accumulate their source-over draws into mWBOITTarget and
// composite the weighted average over the scene once per pool, so the water surface still goes
// between the under and above water alpha.
bool LLPipeline::canUseWBOIT()
{
    static LLCachedControl<bool> wboit(gSavedSettings, "FSRenderAlphaWBOIT", false);
    static LLCachedControl<bool> hybrid(gSavedSettings, "FSRenderAlphaHybridOIT", false); // its fringes accumulate here
    if (!(wboit || hybrid || FSVBOIT::standalone()) || !gFSAlphaWBOITShaders || !gFSWBOITCompositeProgram.isComplete())
    {
        if (mWBOITTarget.isComplete() && !mWBOITTarget.isBoundInStack())
        {
            releaseWBOITTarget();
            FSVBOIT::releaseTargets(); // <FS:Trish/> FSRenderAlphaVBOIT goes with WBOIT
        }
        return false;
    }

    // Main camera only. Reflection probes, mirrors, impostors and avatars only snapshots keep
    // sorted alpha, and HUDs never get it. Not in wireframe either: the composite would be drawn
    // as lines.
    return mRT == &mMainRT
        && !gUseWireframe
        && !gCubeSnapshot
        && !sRenderingHUDs
        && !sImpostorRender
        && !sImpostorRenderAlphaDepthPass
        && !sReflectionRender
        && !sShadowRender
        && !isAvatarOnlyRender()
        && LLRenderTarget::getCurrentBoundTarget() == &mRT->screen;
}

bool LLPipeline::beginWBOIT(bool glass_draws)
{
    LL_PROFILE_GPU_ZONE("wboit begin");

    const U32 width = mRT->screen.getWidth();
    const U32 height = mRT->screen.getHeight();
    if (!mRT->deferredScreen.getDepth())
    {
        return false;
    }

    // FSRenderAlphaGlassScattering: the glass layout (second attachment RGBA16F, a third RGBA16F) while it is wanted,
    // the plain one otherwise. A size the glass layout failed at keeps the plain one rather than retrying every frame.
    static U32 s_glass_failed_w = 0;
    static U32 s_glass_failed_h = 0;
    mFSGlassActive = false;
    bool glass = fsGlassScatterWanted() && !(s_glass_failed_w == width && s_glass_failed_h == height);
    if (!glass && mFSGlassScene.isComplete())
    {
        mFSGlassScene.release();
    }

    //if (!mWBOITTarget.isComplete() || mWBOITTarget.getWidth() != width || mWBOITTarget.getHeight() != height)
    if (!mWBOITTarget.isComplete() || mWBOITTarget.getWidth() != width || mWBOITTarget.getHeight() != height ||
        mFSGlassLayout != glass)
    {
        mWBOITTarget.release();
        mFSGlassLayout = false;
        //if (!mWBOITTarget.allocate(width, height, GL_RGBA16F) || !mWBOITTarget.addColorAttachment(GL_R16F))
        if (glass && (!mWBOITTarget.allocate(width, height, GL_RGBA16F) || !mWBOITTarget.addColorAttachment(GL_RGBA16F) ||
                      !mWBOITTarget.addColorAttachment(GL_RGBA16F)))
        {
            LL_WARNS_ONCE("Rendering") << "Could not allocate the glass scattering targets, glass stays plain WBOIT" << LL_ENDL;
            mWBOITTarget.release();
            s_glass_failed_w = width;
            s_glass_failed_h = height;
            glass = false;
        }
        if (glass)
        {
            mFSGlassLayout = true;
        }
        else if (!mWBOITTarget.allocate(width, height, GL_RGBA16F) || !mWBOITTarget.addColorAttachment(GL_R16F))
        {
            LL_WARNS_ONCE("Rendering") << "Could not allocate the WBOIT targets, transparency stays sorted" << LL_ENDL;
            mWBOITTarget.release();
            return false;
        }
        // depth tested against the opaque scene and the rigged alpha, never written
        mRT->deferredScreen.shareDepthBuffer(mWBOITTarget);
    }

    // FSRenderAlphaGlassScattering: the scene behind the glass, as it is now: nothing reaches mRT->screen between
    // here and the composite, so the copy is the background the composite would blend over. A pool without glass-like
    // draws takes none of it: the layout stays (no reallocation between pools), the plain composite reads its weight.
    if (glass && mFSGlassLayout && glass_draws)
    {
        mFSGlassActive = fsCopyGlassScene();
    }

    mWBOITTarget.bindTarget();
    gGL.setColorMask(true, true);
    static const GLfloat accum_clear[] = { 0.f, 0.f, 0.f, 1.f };   // nothing added, fully revealed
    static const GLfloat weight_clear[] = { 0.f, 0.f, 0.f, 0.f };
    glClearBufferfv(GL_COLOR, 0, accum_clear);
    glClearBufferfv(GL_COLOR, 1, weight_clear);
    if (mFSGlassActive)
    {   // FSRenderAlphaGlassScattering: no transmission taken (log 0), nothing blurred (product 1)
        static const GLfloat glass_clear[] = { 0.f, 0.f, 0.f, 1.f };
        glClearBufferfv(GL_COLOR, 2, glass_clear);
    }
    else if (mFSGlassLayout)
    {   // the glass attachment unread this time: the shaders' zeros for it go nowhere (a target bound and flushed
        // inside the accumulation puts all three back, harmless: the plain composite never reads the third)
        static const GLenum two_buffers[] = { GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1 };
        glDrawBuffers(2, two_buffers);
    }
    return true;
}

// FSRenderAlphaGlassScattering: the setting on and its composite built
bool LLPipeline::fsGlassScatterWanted()
{
    static LLCachedControl<bool> glass(gSavedSettings, "FSRenderAlphaGlassScattering", false);
    return glass && gFSWBOITGlassCompositeProgram.isComplete();
}

// Copies mRT->screen's colour (with mips for the blur) and depth into mFSGlassScene, binds that depth on texture
// unit 49 for the alpha shaders and works out their uniforms. False when the copy can't be had.
bool LLPipeline::fsCopyGlassScene()
{
    LL_PROFILE_GPU_ZONE("glass scene copy");

    const U32 width = mRT->screen.getWidth();
    const U32 height = mRT->screen.getHeight();
    if (!mFSGlassScene.isComplete() || mFSGlassScene.getWidth() != width || mFSGlassScene.getHeight() != height)
    {
        mFSGlassScene.release();
        if (!mFSGlassScene.allocate(width, height, GL_RGBA16F, true, LLTexUnit::TT_TEXTURE, LLTexUnit::TMG_AUTO))
        {
            LL_WARNS_ONCE("Rendering") << "Could not allocate the glass scattering scene copy, glass stays plain WBOIT" << LL_ENDL;
            mFSGlassScene.release();
            return false;
        }
        // the mips the blur can read and no smaller: fsWBOITCompositeF's widest blur (an eighth of the height) reads
        // lod log2(height / 8) - 1, trilinear, so up to its ceiling; glGenerateMipmap stops there
        const S32 max_level = llmax(1, (S32)ceilf(log2f(0.125f * (F32)height) - 1.f));
        mFSGlassScene.bindTexture(0, 0, LLTexUnit::TFO_TRILINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, max_level);
        gGL.getTexUnit(0)->unbind(LLTexUnit::TT_TEXTURE);
    }

    {
        LLGLDepthTest depth(GL_TRUE, GL_TRUE, GL_ALWAYS);
        mFSGlassScene.copyContents(mRT->screen, 0, 0, width, height, 0, 0, width, height,
                                   GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT, GL_NEAREST);
    }
    // the colour mips the blur reads, as copyScreenSpaceReflections makes mSceneMap's
    mFSGlassScene.bindTexture(0, 0, LLTexUnit::TFO_TRILINEAR);
    glGenerateMipmap(GL_TEXTURE_2D);
    gGL.getTexUnit(0)->unbind(LLTexUnit::TT_TEXTURE);

    // the depth on a unit LLRender doesn't track (the shaders' layout binding), its own active unit put back
    glActiveTexture(GL_TEXTURE0 + FS_GLASS_DEPTH_UNIT);
    glBindTexture(GL_TEXTURE_2D, mFSGlassScene.getDepth());
    glActiveTexture(GL_TEXTURE0 + gGL.getCurrentTexUnitIndex());

    // x: refraction, y: diffusion strength; z, w: projection [0][0] and [1][1] halved (eye x/z to uv). The
    // depth row turns a window depth into a distance (FSRenderReverseZ: the reversed one, as REVERSE_Z reads it).
    static LLCachedControl<F32> refraction(gSavedSettings, "FSRenderAlphaGlassRefraction", 0.5f);
    static LLCachedControl<F32> diffusion(gSavedSettings, "FSRenderAlphaGlassDiffusion", 0.5f);
    const glm::mat4 proj = FSReverseZ::depthProjection(get_current_projection());
    mFSGlassParams[0] = llclamp((F32)refraction, 0.f, 2.f);
    mFSGlassParams[1] = llclamp((F32)diffusion, 0.f, 2.f);
    mFSGlassParams[2] = proj[0][0] * 0.5f;
    mFSGlassParams[3] = proj[1][1] * 0.5f;
    mFSGlassZProj[0] = proj[2][2];
    mFSGlassZProj[1] = proj[3][2];
    return true;
}

void LLPipeline::endWBOIT()
{
    LL_PROFILE_GPU_ZONE("wboit composite");

    mWBOITTarget.flush(); // back to mRT->screen

    // FSRenderAlphaGlassScattering: the composite writes the whole result, the scene behind the glass read from the
    // copy (refracted, blurred and tinted) and its glow dimmed by the revealage as below; pixels with nothing
    // transparent are discarded, as below
    if (mFSGlassActive)
    {
        mFSGlassActive = false;
        glActiveTexture(GL_TEXTURE0 + FS_GLASS_DEPTH_UNIT);
        glBindTexture(GL_TEXTURE_2D, 0);
        glActiveTexture(GL_TEXTURE0 + gGL.getCurrentTexUnitIndex());

        if (gFSWBOITGlassCompositeProgram.isComplete())
        {
            static LLStaticHashedString fs_glass_zproj("fs_glass_zproj");
            LLGLDepthTest depth(GL_FALSE, GL_FALSE);
            LLGLDisable cull(GL_CULL_FACE);
            LLGLDisable blend(GL_BLEND);
            gGL.setColorMask(true, true);

            LLGLSLShader& shader = gFSWBOITGlassCompositeProgram;
            shader.bind();
            shader.bindTexture(LLShaderMgr::DEFERRED_DIFFUSE, &mWBOITTarget, false, LLTexUnit::TFO_POINT, 0);
            shader.bindTexture(LLShaderMgr::DEFERRED_SPECULAR, &mWBOITTarget, false, LLTexUnit::TFO_POINT, 1);
            shader.bindTexture(LLShaderMgr::DEFERRED_EMISSIVE, &mWBOITTarget, false, LLTexUnit::TFO_POINT, 2);
            shader.bindTexture(LLShaderMgr::SCENE_MAP, &mFSGlassScene, false, LLTexUnit::TFO_TRILINEAR, 0);
            shader.bindTexture(LLShaderMgr::SCENE_DEPTH, &mFSGlassScene, true, LLTexUnit::TFO_POINT);
            shader.uniform2f(fs_glass_zproj, mFSGlassZProj[0], mFSGlassZProj[1]);
            mScreenTriangleVB->setBuffer();
            mScreenTriangleVB->drawArrays(LLRender::TRIANGLES, 0, 3);
            shader.unbind();

            gGL.setSceneBlendType(LLRender::BT_ALPHA);
            gGL.setColorMask(true, false);
            return;
        }
    }

    // colour = average * (1 - revealage) + scene * revealage; the screen's alpha is glow, which
    // the transparent layers dim by their revealage just as the sorted blend does
    LLGLDepthTest depth(GL_FALSE, GL_FALSE);
    LLGLDisable cull(GL_CULL_FACE);
    LLGLEnable blend(GL_BLEND);
    gGL.setColorMask(true, true);
    gGL.blendFunc(LLRender::BF_SOURCE_ALPHA, LLRender::BF_ONE_MINUS_SOURCE_ALPHA, LLRender::BF_ZERO, LLRender::BF_ONE_MINUS_SOURCE_ALPHA);

    gFSWBOITCompositeProgram.bind();
    gFSWBOITCompositeProgram.bindTexture(LLShaderMgr::DEFERRED_DIFFUSE, &mWBOITTarget, false, LLTexUnit::TFO_POINT, 0);
    gFSWBOITCompositeProgram.bindTexture(LLShaderMgr::DEFERRED_SPECULAR, &mWBOITTarget, false, LLTexUnit::TFO_POINT, 1);
    mScreenTriangleVB->setBuffer();
    mScreenTriangleVB->drawArrays(LLRender::TRIANGLES, 0, 3);
    gFSWBOITCompositeProgram.unbind();

    gGL.setSceneBlendType(LLRender::BT_ALPHA);
    gGL.setColorMask(true, false);
}

void LLPipeline::releaseWBOITTarget()
{
    mWBOITTarget.release();
    // FSRenderAlphaGlassScattering: its copy follows the screen too
    mFSGlassScene.release();
    mFSGlassLayout = false;
    mFSGlassActive = false;
    // FSRenderAlphaVBOIT's grid and FSRenderWaterPPR's table no longer follow the screen: kept here, released when
    // off (canUseWBOIT, FSVBOIT::beginSplat, FSWaterPPR::build) and in releaseGL
}
