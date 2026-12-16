/**
 * @file pipeline_gbuffer.cpp
 * @brief Rendering pipeline: HUD elements, highlights and the deferred geometry pass. Split from pipeline.cpp (2026-12-03, render-architecture), code moved unchanged.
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
#include "fsrender/gbuffer/fstagdepth.h"
#include "fsrender/geometry/fssceneimpostors.h" // FSRenderSceneImpostors

// ---- pipeline.cpp lines 5695-6131 (from render_hud_elements) ----
// </FS:Trish>


void render_hud_elements()
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_UI; //LL_RECORD_BLOCK_TIME(FTM_RENDER_UI);
    gPipeline.disableLights();

    LLGLSUIDefault gls_ui;

    //LLGLEnable stencil(GL_STENCIL_TEST);
    //glStencilFunc(GL_ALWAYS, 255, 0xFFFFFFFF);
    //glStencilMask(0xFFFFFFFF);
    //glStencilOp(GL_KEEP, GL_KEEP, GL_REPLACE);

    gUIProgram.bind();
    gGL.color4f(1, 1, 1, 1);
    LLGLDepthTest depth(GL_TRUE, GL_FALSE);

    if (!LLPipeline::sReflectionRender && gPipeline.hasRenderDebugFeatureMask(LLPipeline::RENDER_DEBUG_FEATURE_UI))
    {
        // <FS:Trish> FSRenderTAA, FSRenderFSR: the outlines, beacons, the measured path and the parcel lines all
        // tested against the conservative depth, not the jittered one (only the outlines were, so under FSR the
        // parcel lines flickered through the ground with the jitter)
        //gViewerWindow->renderSelections(false, false, false); // For HUD version in render_ui_3d()
        // Only when something below draws: selections and hover outlines, the tracker's beacon, the measured path,
        // property lines, a parcel selection, ban lines. Replacing the depth everywhere is right unless the physics
        // shapes, drawn after the present, wrote theirs.
        LLSelectMgr* fs_select = LLSelectMgr::getInstance();
        static LLCachedControl<bool> fs_property_lines(gSavedSettings, "ShowPropertyLines", false);
        LLViewerParcelMgr* fs_parcels = LLViewerParcelMgr::getInstance();
        const bool fs_world_overlays = fs_select->getSelection()->getObjectCount() > 0 || fs_select->getHighlightedObjects()->getObjectCount() > 0 ||
                                       fs_select->getHoverObjects()->getObjectCount() > 0 || LLTracker::isTracking(nullptr) ||
                                       FSToolMeasure::sRenderInWorld || fs_property_lines || !fs_parcels->selectionEmpty() ||
                                       fs_parcels->fsRenderingCollision();
        FSTAA::PresentedDepthScope fs_taa_depth(!gPipeline.hasRenderDebugMask(LLPipeline::RENDER_DEBUG_PHYSICS_SHAPES), fs_world_overlays);
        gViewerWindow->renderSelections(false, false, false); // For HUD version in render_ui_3d()
        // </FS:Trish>

        // Draw the tracking overlays
        LLTracker::render3D();

        // <FS:Trish> Measuring tool: the measured path, only while the Measure window is open with a point
        if (FSToolMeasure::sRenderInWorld)
        {
            FSToolMeasure::renderInWorld();
        }
        // </FS:Trish>

        if (LLWorld::instanceExists())
        {
            // Show the property lines
            LLWorld::getInstance()->renderPropertyLines();
        }
        LLViewerParcelMgr::getInstance()->render();
        LLViewerParcelMgr::getInstance()->renderParcelCollision();
    }
    else if (gForceRenderLandFence)
    {
        // This is only set when not rendering the UI, for parcel snapshots
        LLViewerParcelMgr::getInstance()->render();
    }
    else if (gPipeline.hasRenderType(LLPipeline::RENDER_TYPE_HUD))
    {
        LLHUDText::renderAllHUD();
    }

    gUIProgram.unbind();
}

static inline void bindHighlightProgram(LLGLSLShader& program)
{
    if ((LLViewerShaderMgr::instance()->getShaderLevel(LLViewerShaderMgr::SHADER_INTERFACE) > 0))
    {
        program.bind();
        gGL.diffuseColor4f(1, 1, 1, 0.5f);
    }
}

static inline void unbindHighlightProgram(LLGLSLShader& program)
{
    if (LLViewerShaderMgr::instance()->getShaderLevel(LLViewerShaderMgr::SHADER_INTERFACE) > 0)
    {
        program.unbind();
    }
}

void LLPipeline::renderSelectedFaces(const LLColor4& color)
{
    if (!mFaceSelectImagep)
    {
        mFaceSelectImagep = LLViewerTextureManager::getFetchedTexture(IMG_FACE_SELECT);
    }

    if (mFaceSelectImagep)
    {
        // Make sure the selection image gets downloaded and decoded
        mFaceSelectImagep->addTextureStats((F32)MAX_IMAGE_AREA);

        for (auto facep : mSelectedFaces)
        {
            if (!facep || !facep->getViewerObject())
            {
                LLSelectMgr::getInstance()->clearSelections();
                return;
            }
            if (!facep->getDrawable() || facep->getDrawable()->isDead())
            {
                LL_ERRS() << "Bad face on selection" << LL_ENDL;
                return;
            }

            facep->renderSelected(mFaceSelectImagep, color);
        }
    }
}

void LLPipeline::renderHighlights()
{
    assertInitialized();

    if (gCubeSnapshot || sReflectionRender)
    {
        return;
    }

    // Draw 3D UI elements here (before we clear the Z buffer in POOL_HUD)
    // Render highlighted faces.
    LLGLSPipelineAlpha gls_pipeline_alpha;
    disableLights();

    if (hasRenderDebugFeatureMask(RENDER_DEBUG_FEATURE_SELECTED))
    {
        bindHighlightProgram(gHighlightProgram);

        if (sRenderHighlightTextureChannel == LLRender::DIFFUSE_MAP ||
            sRenderHighlightTextureChannel == LLRender::BASECOLOR_MAP ||
            sRenderHighlightTextureChannel == LLRender::METALLIC_ROUGHNESS_MAP ||
            sRenderHighlightTextureChannel == LLRender::GLTF_NORMAL_MAP ||
            sRenderHighlightTextureChannel == LLRender::EMISSIVE_MAP ||
            sRenderHighlightTextureChannel == LLRender::NUM_TEXTURE_CHANNELS)
        {
            static const LLColor4 highlight_selected_color(1.f, 1.f, 1.f, 0.5f);
            renderSelectedFaces(highlight_selected_color);
        }

        // Paint 'em red!
        static const LLColor4 highlight_face_color(1.f, 0.f, 0.f, 0.5f);
        std::set<LLFace*> rendered_faces;
        for (auto facep : mHighlightFaces)
        {
            if (!facep || !rendered_faces.insert(facep).second)
            {
                continue;
            }
            facep->renderSelected(LLViewerTexture::sNullImagep, highlight_face_color);
        }

        unbindHighlightProgram(gHighlightProgram);
    }

    // Contains a list of the faces of objects that are physical or
    // have touch-handlers.
    mHighlightFaces.clear();

    if (hasRenderDebugFeatureMask(RENDER_DEBUG_FEATURE_SELECTED))
    {
        if (sRenderHighlightTextureChannel == LLRender::NORMAL_MAP)
        {
            static const LLColor4 highlight_normal_color(1.0f, 0.5f, 0.5f, 0.5f);
            bindHighlightProgram(gHighlightNormalProgram);
            renderSelectedFaces(highlight_normal_color);
            unbindHighlightProgram(gHighlightNormalProgram);
        }
        else if (sRenderHighlightTextureChannel == LLRender::SPECULAR_MAP)
        {
            static const LLColor4 highlight_specular_color(0.0f, 0.3f, 1.0f, 0.8f);
            bindHighlightProgram(gHighlightSpecularProgram);
            renderSelectedFaces(highlight_specular_color);
            unbindHighlightProgram(gHighlightSpecularProgram);
        }
    }
}

//debug use
U32 LLPipeline::sCurRenderPoolType = 0 ;

// <FS:Trish> FSRenderTAA: the main camera's own passes, the only ones drawn with the sub-pixel
// jitter. Never reflection probes, mirrors, impostors, HUDs, shadow maps or avatars only passes.
bool fs_taa_main_view(const LLPipeline& pipe, const LLCamera& camera)
{
    return FSTAA::frameActive() && FSFrameData::isMainView(pipe, camera);
}

// FSRenderTAA: the render type mask of the alpha pass that held the overlays back (fs_render_taa_overlays)
bool sFSTAAOverlayRenderTypes[LLPipeline::NUM_RENDER_TYPES] = {};
// </FS:Trish>

void LLPipeline::renderGeomDeferred(LLCamera& camera, bool do_occlusion)
{
    LLAppViewer::instance()->pingMainloopTimeout("Pipeline:RenderGeomDeferred");
    LL_PROFILE_ZONE_SCOPED_CATEGORY_DRAWPOOL; //LL_RECORD_BLOCK_TIME(FTM_RENDER_GEOMETRY);
    LL_PROFILE_GPU_ZONE("renderGeomDeferred");

    llassert(!sRenderingHUDs);

    if (gUseWireframe)
    {
        glPolygonMode(GL_FRONT_AND_BACK, GL_LINE);
    }

    if (&camera == LLViewerCamera::getInstance())
    {   // a bit hacky, this is the start of the main render frame, figure out delta between last modelview matrix and
        // current modelview matrix
        glm::mat4 last_modelview = get_last_modelview();
        glm::mat4 cur_modelview = get_current_modelview();

        // goal is to have a matrix here that goes from the last frame's camera space to the current frame's camera space
        glm::mat4 m = glm::inverse(last_modelview);  // last camera space to world space
        m = cur_modelview * m; // world space to camera space

        glm::mat4 n = glm::inverse(m);

        gGLDeltaModelView = m;
        gGLInverseDeltaModelView = n;
    }

    // <FS:Trish> FSRenderTAA: the G-buffer with this frame's sub-pixel jitter (GPU projection only)
    // <FS:Trish> render-architecture: the main view's camera as culling saw it (FSFrameData)
    if (FSFrameData::isMainView(*this, camera))
    {
        FSFrameData::captureCamera();
    }
    // </FS:Trish>
    FSTAA::JitterScope fs_taa_jitter(fs_taa_main_view(*this, camera));
    // </FS:Trish>

    bool occlude = LLPipeline::sUseOcclusion > 1 && do_occlusion && !LLGLSLShader::sProfileEnabled;

    setupHWLights();

    {
        LL_PROFILE_ZONE_NAMED_CATEGORY_DRAWPOOL("deferred pools");

        LLGLEnable cull(GL_CULL_FACE);

        // <FS:Trish> FSPerfProfileLogInterval
        {
        FS_RECORD_BLOCK_TIME(FTM_FS_GBUFFER_SETUP);
        // </FS:Trish>
        for (pool_set_t::iterator iter = mPools.begin(); iter != mPools.end(); ++iter)
        {
            LLDrawPool *poolp = *iter;
            if (hasRenderType(poolp->getType()))
            {
                poolp->prerender();
            }
        }

        LLVertexBuffer::unbind();

        LLGLState::checkStates();

        if (LLViewerShaderMgr::instance()->mShaderLevel[LLViewerShaderMgr::SHADER_DEFERRED] > 1)
        {
            //update reflection probe uniform
            mReflectionMapManager.updateUniforms();
            // <FS:Trish> LLReflectionMapManager::updateUniforms already ran the hero update and packed its
            // result into the UBO; with probes disabled there is no mirror to update
            //mHeroProbeManager.updateUniforms();
            static LLCachedControl<bool> probe_uniform_cache(gSavedSettings, "FSPerfProbeUniformCache", false);
            if (!probe_uniform_cache)
            {
                mHeroProbeManager.updateUniforms();
            }
            // </FS:Trish>
        }
        } // <FS:Trish/> FSPerfProfileLogInterval

        U32 cur_type = 0;

        gGL.setColorMask(true, true);

        pool_set_t::iterator iter1 = mPools.begin();

        // <FS:Trish> FSRenderOcclusionAfterOpaque: the group occlusion queries go out after every opaque pool
        // (below the loop), so the boxes also test against the depth of alpha masked surfaces (foliage, fences),
        // grass, trees, avatars and animesh, not just the solid pools before them
        static LLCachedControl<bool> occlusion_after_opaque(gSavedSettings, "FSRenderOcclusionAfterOpaque", false);
        const bool late_occlusion = occlusion_after_opaque;
        const U32 occlusion_pool = late_occlusion ? (U32)LLDrawPool::NUM_POOL_TYPES : (U32)LLDrawPool::POOL_GRASS;
        // </FS:Trish>

        while ( iter1 != mPools.end() )
        {
            LLDrawPool *poolp = *iter1;

            cur_type = poolp->getType();

            // <FS:Trish> FSRenderOcclusionAfterOpaque
            //if (occlude && cur_type >= LLDrawPool::POOL_GRASS)
            if (occlude && cur_type >= occlusion_pool)
            // </FS:Trish>
            {
                llassert(!gCubeSnapshot); // never do occlusion culling on cube snapshots
                occlude = false;
                gGLLastMatrix = NULL;
                gGL.loadMatrix(gGLModelView);
                FS_RECORD_BLOCK_TIME(FTM_FS_GBUFFER_OCCLUSION); // <FS:Trish/>
                doOcclusion(camera);
            }

            pool_set_t::iterator iter2 = iter1;
            if (hasRenderType(poolp->getType()) && poolp->getNumDeferredPasses() > 0)
            {
                LL_PROFILE_ZONE_NAMED_CATEGORY_DRAWPOOL("deferred pool render");
                FS_RECORD_BLOCK_TIME(fs_pool_timer(FTM_FS_GBUFFER_POOL, cur_type)); // <FS:Trish/>

                gGLLastMatrix = NULL;
                gGL.loadMatrix(gGLModelView);

                for( S32 i = 0; i < poolp->getNumDeferredPasses(); i++ )
                {
                    LLVertexBuffer::unbind();
                    poolp->beginDeferredPass(i);
                    for (iter2 = iter1; iter2 != mPools.end(); iter2++)
                    {
                        LLDrawPool *p = *iter2;
                        if (p->getType() != cur_type)
                        {
                            break;
                        }

                        if ( !p->getSkipRenderFlag() ) { p->renderDeferred(i); }
                    }
                    poolp->endDeferredPass(i);
                    LLVertexBuffer::unbind();

                    LLGLState::checkStates();
                }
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

        // <FS:Trish> FSRenderGPUOcclusionCulling: every opaque pool has drawn; the batches the GPU-driven passes
        // left out in phase 1 are tested against this depth and the visible ones drawn
        FSGPUOcclusion::flushPhaseTwo();
        // </FS:Trish>

        // <FS:Trish> Weather: deep snow, after every opaque pool so its depth hides the feet below the snow's top, and
        // before the late occlusion so the queries see it. Leaves the GL state as the pool loop had it.
        FSDeepSnow::instance().render(camera);
        // </FS:Trish>

        // <FS:Trish> FSRenderSceneImpostors: the far groups' cards, in place of the geometry postSort left out. Before
        // the late occlusion queries, so the boxes behind a card test against its depth.
        FSSceneImpostors::render(camera);
        // </FS:Trish>

        // <FS:Trish> FSRenderOcclusionAfterOpaque: every pool that writes the G-buffer is drawn (those after
        // them, glow, water and alpha, have no deferred passes), so the depth is complete here. The results are
        // read back in later frames without waiting, as before.
        if (occlude && late_occlusion)
        {
            llassert(!gCubeSnapshot); // never do occlusion culling on cube snapshots
            occlude = false;
            gGLLastMatrix = NULL;
            gGL.matrixMode(LLRender::MM_MODELVIEW);
            gGL.loadMatrix(gGLModelView);
            FS_RECORD_BLOCK_TIME(FTM_FS_GBUFFER_OCCLUSION);
            doOcclusion(camera);
        }
        // </FS:Trish>

        FSGPUWorkDiag::afterGBuffer(camera, sCull); // <FS:Trish/> FSDiagnosticsGPUWork: box queries against the finished depth

        gGLLastMatrix = NULL;
        gGL.matrixMode(LLRender::MM_MODELVIEW);
        gGL.loadMatrix(gGLModelView);

        gGL.setColorMask(true, false);

    } // Tracy ZoneScoped

    if (gUseWireframe)
    {
        glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
    }
}

// Render all of our geometry that's required after our deferred pass.
// This is gonna be stuff like alpha, water, etc.
// <FS:Trish> FSNameTagIgnoreAlpha: the window's depth, which the UI drawn over the world tests against,
// was the scene's after alpha. Rigged alpha writes depth for every fragment it blends (hair, layered
// clothing, even nearly invisible parts), as does alpha below the water and the depth of field pass,
// so name tags and floating text behind them were cut away. The depth before alpha is kept here and
// presented instead (renderFinalize). Main view only. Taken just before the first alpha pool, after the
// fullbright ones (fullbright prims hide tags behind them, as everything opaque does), which is also
// where the water haze needs the depth: it reads this copy instead of making its own (doWaterHaze).
U32 sFSTagDepthHazeFrame = U32_MAX;  // frame whose snapshot the water haze may read

// Soft particles (FSRenderSoftParticles, fssoftparticles.cpp) fade against the same copy, so it is also
// taken for them; the tags and the water haze only use it when FSNameTagIgnoreAlpha is on.
void fs_take_tag_depth(LLPipeline& pipe)
{
    static LLCachedControl<bool> tag_ignore_alpha(gSavedSettings, "FSNameTagIgnoreAlpha", true);
    const bool soft_particles = FSSoftParticles::enabled();
    const bool taa = FSTAA::wantsPreAlphaDepth(); // FSRenderTAA: the reactive mask finds what was drawn over it
    if ((tag_ignore_alpha || soft_particles || taa) && pipe.mRT == &pipe.mMainRT && !gCubeSnapshot && !LLPipeline::sReflectionRender &&
        !LLPipeline::sRenderingHUDs && !LLPipeline::sImpostorRender && !pipe.isAvatarOnlyRender())
    {
        LLRenderTarget& src = pipe.mRT->deferredScreen;     // shares its depth with mRT->screen
        const U32 depth_w = src.getWidth();
        const U32 depth_h = src.getHeight();
        if (!pipe.mFSTagDepth.isComplete() || pipe.mFSTagDepth.getWidth() != depth_w || pipe.mFSTagDepth.getHeight() != depth_h)
        {
            if (!pipe.mFSTagDepth.allocate(depth_w, depth_h, 0, true))
            {
                pipe.mFSTagDepth.release();
            }
        }
        if (pipe.mFSTagDepth.isComplete())
        {
            LL_PROFILE_GPU_ZONE("tag depth snapshot");
            LLGLDepthTest depth(GL_TRUE, GL_TRUE, GL_ALWAYS);
            pipe.mRT->screen.flush();
            pipe.mFSTagDepth.copyContents(src, 0, 0, depth_w, depth_h, 0, 0, depth_w, depth_h, GL_DEPTH_BUFFER_BIT, GL_NEAREST);
            pipe.mRT->screen.bindTarget();
            // the water haze and the shoreline foam read this copy instead of taking their own of the same depth
            // a moment later, whichever of the reasons above took it (they took two more copies unless the tags did)
            sFSTagDepthHazeFrame = LLFrameTimer::getFrameCount();
            if (tag_ignore_alpha)
            {
                pipe.mFSTagDepthFrame = LLFrameTimer::getFrameCount();
            }
            if (soft_particles)
            {
                FSSoftParticles::noteDepthTaken();
            }
            if (taa)
            {
                FSTAA::notePreAlphaDepth();
            }
        }
    }
    else if (!tag_ignore_alpha && !soft_particles && !taa && pipe.mFSTagDepth.isComplete())
    {
        pipe.mFSTagDepth.release();
    }
    if (!tag_ignore_alpha)
    {
        FSTagDepth::release();
    }
}

// FSNameTagIgnoreAlpha (fstagdepth.h): the alpha pools' core prepass (LLDrawPoolAlpha::renderCorePrepass) draws its
// rigged cores once more into a copy of the tag depth. The snapshot kept every alpha out, so a name tag showed through
// an avatar's head worn with a BOM alpha layer (its skin is then blended alpha), and through solid hair.
namespace
{
    LLRenderTarget sTagCoreDepth;
    U32 sTagCoreFrame = 0;
}

namespace FSTagDepth
{
    bool beginCores(LLPipeline& pipe)
    {
        static LLCachedControl<bool> tag_ignore_alpha(gSavedSettings, "FSNameTagIgnoreAlpha", true);
        static LLCachedControl<S32> name_tag_mode(gSavedSettings, "AvatarNameTagMode", 1);
        const U32 frame = LLFrameTimer::getFrameCount();
        // with name tags off, floating text keeps the snapshot (the pass isn't worth it for that alone)
        if (!tag_ignore_alpha || name_tag_mode == 0 || pipe.mFSTagDepthFrame != frame || !pipe.mFSTagDepth.isComplete() ||
            pipe.mRT != &pipe.mMainRT || gCubeSnapshot || LLPipeline::sReflectionRender || LLPipeline::sRenderingHUDs ||
            LLPipeline::sImpostorRender || LLPipeline::sShadowRender || pipe.isAvatarOnlyRender())
        {
            return false;
        }
        LLRenderTarget& tag = pipe.mFSTagDepth;
        const U32 w = tag.getWidth();
        const U32 h = tag.getHeight();
        if (!sTagCoreDepth.isComplete() || sTagCoreDepth.getWidth() != w || sTagCoreDepth.getHeight() != h)
        {
            if (!sTagCoreDepth.allocate(w, h, 0, true))
            {
                sTagCoreDepth.release();
                return false;
            }
            sTagCoreFrame = 0;
        }
        if (sTagCoreFrame != frame)
        {
            LL_PROFILE_GPU_ZONE("tag depth cores copy");
            sTagCoreDepth.copyContents(tag, 0, 0, w, h, 0, 0, w, h, GL_DEPTH_BUFFER_BIT, GL_NEAREST);
            sTagCoreFrame = frame;
        }
        sTagCoreDepth.bindTarget();
        return true;
    }

    void endCores()
    {
        sTagCoreDepth.flush();
    }

    LLRenderTarget* forUI(LLPipeline& pipe)
    {
        const U32 frame = LLFrameTimer::getFrameCount();
        LLRenderTarget& tag = pipe.mFSTagDepth;
        if (pipe.mFSTagDepthFrame != frame || !tag.isComplete() || tag.getWidth() != pipe.mRT->deferredScreen.getWidth() ||
            tag.getHeight() != pipe.mRT->deferredScreen.getHeight())
        {
            return nullptr;
        }
        if (sTagCoreFrame == frame && sTagCoreDepth.isComplete() && sTagCoreDepth.getWidth() == tag.getWidth() &&
            sTagCoreDepth.getHeight() == tag.getHeight())
        {
            return &sTagCoreDepth;
        }
        return &tag;
    }

    void release()
    {
        if (sTagCoreDepth.isComplete())
        {
            sTagCoreDepth.release();
        }
        sTagCoreFrame = 0;
    }
}
