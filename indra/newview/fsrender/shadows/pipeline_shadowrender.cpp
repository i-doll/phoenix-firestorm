/**
 * @file pipeline_shadowrender.cpp
 * @brief Rendering pipeline: shadow map rendering and the static shadow cache. Split from pipeline.cpp (2026-12-03, render-architecture), code moved unchanged.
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

// ---- pipeline.cpp lines 15898-17501 (from LLPipeline::renderShadow) ----

static LLTrace::BlockTimerStatHandle FTM_SHADOW_RENDER("Render Shadows");
static LLTrace::BlockTimerStatHandle FTM_SHADOW_ALPHA("Alpha Shadow");
static LLTrace::BlockTimerStatHandle FTM_SHADOW_SIMPLE("Simple Shadow");
static LLTrace::BlockTimerStatHandle FTM_SHADOW_GEOM("Shadow Geom");

static LLTrace::BlockTimerStatHandle FTM_SHADOW_ALPHA_MASKED("Alpha Masked");
static LLTrace::BlockTimerStatHandle FTM_SHADOW_ALPHA_BLEND("Alpha Blend");
static LLTrace::BlockTimerStatHandle FTM_SHADOW_ALPHA_TREE("Alpha Tree");
static LLTrace::BlockTimerStatHandle FTM_SHADOW_ALPHA_GRASS("Alpha Grass");
static LLTrace::BlockTimerStatHandle FTM_SHADOW_FULLBRIGHT_ALPHA_MASKED("Fullbright Alpha Masked");

void LLPipeline::renderShadow(const glm::mat4& view, const glm::mat4& proj, LLCamera& shadow_cam, LLCullResult& result, bool depth_clamp, bool do_cull)
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_PIPELINE; //LL_RECORD_BLOCK_TIME(FTM_SHADOW_RENDER);
    LL_PROFILE_GPU_ZONE("renderShadow");

    // Alpha-blended surfaces are rendered once for every shadow map, despite
    // their cutout shadows rarely being useful for effects such as rain,
    // smoke, mist, and waterfalls. Keep the old behavior available for
    // content that needs it, but avoid that repeated work by default.
    static LLCachedControl<bool> render_alpha_blend_shadows(
        gSavedSettings, "RenderAlphaBlendShadows", false);

    LLPipeline::sShadowRender = true;

    // disable occlusion culling during shadow render
    U32 saved_occlusion = sUseOcclusion;
    sUseOcclusion = 0;

    // List of render pass types that use the prim volume as the shadow,
    // ignoring textures.
    static const U32 types[] = {
        LLRenderPass::PASS_SIMPLE,
        LLRenderPass::PASS_FULLBRIGHT,
        LLRenderPass::PASS_SHINY,
        LLRenderPass::PASS_BUMP,
        LLRenderPass::PASS_FULLBRIGHT_SHINY,
        LLRenderPass::PASS_MATERIAL,
        LLRenderPass::PASS_MATERIAL_ALPHA_EMISSIVE,
        LLRenderPass::PASS_SPECMAP,
        LLRenderPass::PASS_SPECMAP_EMISSIVE,
        LLRenderPass::PASS_NORMMAP,
        LLRenderPass::PASS_NORMMAP_EMISSIVE,
        LLRenderPass::PASS_NORMSPEC,
        LLRenderPass::PASS_NORMSPEC_EMISSIVE
    };

    // <FS:Trish> Weather: the shelter map sees the underside of nothing, a roof is a roof from either side
    //LLGLEnable cull(GL_CULL_FACE);
    LLGLEnable cull(sShelterRender ? 0 : GL_CULL_FACE);
    // </FS:Trish>

    //enable depth clamping if available
    LLGLEnable clamp_depth(depth_clamp ? GL_DEPTH_CLAMP : 0);

    LLGLDepthTest depth_test(GL_TRUE, GL_TRUE, GL_LESS);

    // In RenderShadowCullMode 1, do_cull is false: generateSunShadow did the single union
    // octree cull and pre-filtered `result` to this cascade's frustum (bucketShadowCull),
    // so skip the per-cascade octree walk and only sort/build this cascade's render map.
    // <FS:Trish> FSPerfProfileLogInterval
    {
    FS_RECORD_BLOCK_TIME(FTM_FS_SHADOW_CULL_SORT);
    // </FS:Trish>
    if (do_cull)
    {
        updateCull(shadow_cam, result);
    }

    // <FS:Trish> FSPerfShadowSharedStateSort: the rebuilds and the render map are done, see fsShadowSharedSortBegin
    //stateSort(shadow_cam, result);
    if (mFSShadowSharedSort && !do_cull)
    {
        fsShadowSharedSortCascade(shadow_cam, result);
    }
    else
    {
        stateSort(shadow_cam, result);
    }
    // </FS:Trish>
    } // <FS:Trish/> FSPerfProfileLogInterval

    //generate shadow map
    gGL.matrixMode(LLRender::MM_PROJECTION);
    gGL.pushMatrix();
    gGL.loadMatrix(glm::value_ptr(proj));
    gGL.matrixMode(LLRender::MM_MODELVIEW);
    gGL.pushMatrix();
    gGL.loadMatrix(glm::value_ptr(view));

    stop_glerror();
    gGLLastMatrix = NULL;

    gGL.getTexUnit(0)->unbind(LLTexUnit::TT_TEXTURE);

    stop_glerror();

    fsShadowCacheRenderStatic(shadow_cam, types, LL_ARRAY_SIZE(types)); // <FS:Trish/> FSPerfShadowStaticCache, far sun cascades only

    struct CompareVertexBuffer
    {
        bool operator()(const LLDrawInfo* const& lhs, const LLDrawInfo* const& rhs)
        {
            return lhs->mVertexBuffer > rhs->mVertexBuffer;
        }
    };


    LLVertexBuffer::unbind();
    for (int j = 0; j < 2; ++j) // 0 -- static, 1 -- rigged
    {
        bool rigged = j == 1;
        // <FS:Trish> Weather: the shelter map culls everything rigged (LLSpatialBridge::setVisible)
        if (rigged && sShelterRender)
        {
            continue;
        }
        // </FS:Trish>
        gDeferredShadowProgram.bind(rigged);

        gGL.diffuseColor4f(1, 1, 1, 1);

        S32 shadow_detail = RenderShadowDetail;

        // if not using VSM, disable color writes
        if (shadow_detail <= 2)
        {
            gGL.setColorMask(false, false);
        }

        LL_PROFILE_ZONE_NAMED_CATEGORY_PIPELINE("shadow simple"); //LL_RECORD_BLOCK_TIME(FTM_SHADOW_SIMPLE);
        FS_RECORD_BLOCK_TIME(FTM_FS_SHADOW_OPAQUE); // <FS:Trish/>
        LL_PROFILE_GPU_ZONE("shadow simple");
        // <FS:Trish> the rigged casters apart: zone "shadow rigged" of the FSGPUTimings log, inside "shadow simple"
        std::optional<LLFSGPUZone::Scope> fs_rigged_zone;
        if (rigged)
        {
            fs_rigged_zone.emplace("shadow rigged");
        }
        // </FS:Trish>
        gGL.getTexUnit(0)->disable();

        // <FS:Trish> FSPerfShadowMergedBatches: all static opaque pass types in one merged list
        //for (U32 type : types)
        //{
        //    renderObjects(type, false, false, rigged);
        //}
        if (fsShadowSinglePassRecord(FS_SHADOW_SP_OPAQUE, rigged, types, LL_ARRAY_SIZE(types)))
        {
            // FSPerfShadowSinglePass: recorded, drawn once for all cascades by fsShadowSinglePassFinish
        }
        else if (rigged || !fsRenderShadowOpaqueBatches(types, LL_ARRAY_SIZE(types)))
        {
            for (U32 type : types)
            {
                renderObjects(type, false, false, rigged);
            }
        }
        // </FS:Trish>

        // <FS:Trish> FSPerfShadowSinglePass: the opaque GLTF batches are recorded too, only the
        // GLTF scene manager's objects are drawn per cascade. Where they aren't recorded (projectors),
        // the non-rigged ones go through the merged and GPU-driven opaque path.
        //renderGLTFObjects(LLRenderPass::PASS_GLTF_PBR, false, rigged);
        if (fsShadowSinglePassRecord(FS_SHADOW_SP_GLTF, rigged) || (!rigged && fsRenderShadowGLTFOpaque()))
        {
            gGL.loadMatrix(gGLModelView);
            gGLLastMatrix = NULL;
            if (!rigged)
            {
                LL::GLTFSceneManager::instance().renderOpaque();
            }
            else
            {
                LL::GLTFSceneManager::instance().render(true, true);
            }
        }
        else
        {
            renderGLTFObjects(LLRenderPass::PASS_GLTF_PBR, false, rigged);
        }
        // </FS:Trish>

        gGL.getTexUnit(0)->enable(LLTexUnit::TT_TEXTURE);
    }

    if (LLPipeline::sUseOcclusion > 1)
    { // do occlusion culling against non-masked only to take advantage of hierarchical Z
        FS_RECORD_BLOCK_TIME(FTM_FS_SHADOW_OCCLUSION); // <FS:Trish/>
        doOcclusion(shadow_cam);
    }


    {
        LL_PROFILE_ZONE_NAMED_CATEGORY_PIPELINE("shadow geom");
        FS_RECORD_BLOCK_TIME(FTM_FS_SHADOW_GEOM); // <FS:Trish/>
        renderGeomShadow(shadow_cam);
    }

    // <FS:Trish> FSRenderShadowAlphaCascades: alpha tested casters (leaves, grass, fences, alpha
    // masked materials) only in the nearer sun cascades. In the far ones their shadows are a few
    // texels of a large map, and they are a large share of the shadow pass.
    static LLCachedControl<U32> alpha_cascades(gSavedSettings, "FSRenderShadowAlphaCascades", 4);
    // FSRenderShadowReduceWhileMoving: none in the far cascades while the camera moves fast
    const S32 fs_alpha_limit = sFSShadowCameraMoving ? llmin((S32)alpha_cascades, 2) : (S32)alpha_cascades;
    const bool fs_alpha_casters = gCubeSnapshot || mFSSunShadowCascade < 0 ||
                                  mFSSunShadowCascade < fs_alpha_limit || mFSSunShadowCascade == mColoredShadowCascade;
    //if (fs_alpha_casters)
    // </FS:Trish>
    {   // <ID/> rigged casters are drawn in every cascade: a masked mesh body is most of an avatar's shadow
        LL_PROFILE_ZONE_NAMED_CATEGORY_PIPELINE("shadow alpha");
        LL_PROFILE_GPU_ZONE("shadow alpha");
        FS_RECORD_BLOCK_TIME(FTM_FS_SHADOW_ALPHA); // <FS:Trish/>
        const S32 sun_up = LLEnvironment::instance().getIsSunUp() ? 1 : 0;
        U32 target_width = LLRenderTarget::sCurResX;
        // <FS:Trish> FSPerfGPUDrivenShadowAlpha: the non-rigged alpha tested casters below that can come out of
        // a vertex arena with bindless textures are collected, and drawn as multi-draws after the GLTF ones
        // Weather: not in the shelter map, its programs don't have the shelter's alpha rule
        //const bool gdd_alpha = fsGDDShadowAlphaBegin(false);
        const bool gdd_alpha = fs_alpha_casters && !sShelterRender && fsGDDShadowAlphaBegin(false); // <ID/> only the cascades with unrigged ones
        // </FS:Trish>
        // <FS:Trish> Weather: in the shelter map these alpha tested casters are porous, their top in its colour and no
        // depth (FSShelterMap::porous); the blended ones below stay solid
        FSShelterMap::instance().porous(sShelterRender);
        // </FS:Trish>

        for (int i = 0; i < 2; ++i)
        {
            bool rigged = i == 1;
            if (!rigged && !fs_alpha_casters) // <ID/>
            {
                continue;
            }
            // <FS:Trish> Weather: nothing rigged in the shelter map
            if (rigged && sShelterRender)
            {
                continue;
            }
            // </FS:Trish>

            if (!fsShadowSinglePassRecord(FS_SHADOW_SP_ALPHA_MASK, rigged)) // <FS:Trish/> FSPerfShadowSinglePass
            {
                LL_PROFILE_ZONE_NAMED_CATEGORY_PIPELINE("shadow alpha masked");
                LL_PROFILE_GPU_ZONE("shadow alpha masked");
                gDeferredShadowAlphaMaskProgram.bind(rigged);
                LLGLSLShader::sCurBoundShaderPtr->uniform1i(LLShaderMgr::SUN_UP_FACTOR, sun_up);
                LLGLSLShader::sCurBoundShaderPtr->uniform1f(LLShaderMgr::DEFERRED_SHADOW_TARGET_WIDTH, (float)target_width);
                // <FS:Trish> FSPerfGPUDrivenShadowAlpha
                //renderMaskedObjects(LLRenderPass::PASS_ALPHA_MASK, true, true, rigged);
                if (gdd_alpha && !rigged)
                {
                    fsRenderShadowAlphaBatches(FS_GDD_SA_ALPHA_MASK, LLRenderPass::PASS_ALPHA_MASK, -1.f);
                }
                else
                {
                    renderMaskedObjects(LLRenderPass::PASS_ALPHA_MASK, true, true, rigged);
                }
                // </FS:Trish>
            }

            // <FS:Trish> With coloured shadows they tint this cascade instead of blocking light
            //if (render_alpha_blend_shadows && mColoredShadowCascade < 0 && mFSSpotColoredSlot < 0)
            // Weather: the shelter map takes them whatever the setting (filtered in renderAlphaObjects)
            if (sShelterRender || (render_alpha_blend_shadows && mColoredShadowCascade < 0 && mFSSpotColoredSlot < 0))
            // </FS:Trish>
            {
                LL_PROFILE_ZONE_NAMED_CATEGORY_PIPELINE("shadow alpha blend");
                LL_PROFILE_GPU_ZONE("shadow alpha blend");
                FSShelterMap::instance().porous(false); // <FS:Trish/> Weather: solid in the shelter map
                renderAlphaObjects(rigged);
                FSShelterMap::instance().porous(sShelterRender); // <FS:Trish/>
            }

            if (!fsShadowSinglePassRecord(FS_SHADOW_SP_FULLBRIGHT_MASK, rigged)) // <FS:Trish/> FSPerfShadowSinglePass
            {
                LL_PROFILE_ZONE_NAMED_CATEGORY_PIPELINE("shadow fullbright alpha masked");
                LL_PROFILE_GPU_ZONE("shadow alpha masked");
                gDeferredShadowFullbrightAlphaMaskProgram.bind(rigged);
                LLGLSLShader::sCurBoundShaderPtr->uniform1i(LLShaderMgr::SUN_UP_FACTOR, sun_up);
                LLGLSLShader::sCurBoundShaderPtr->uniform1f(LLShaderMgr::DEFERRED_SHADOW_TARGET_WIDTH, (float)target_width);
                // <FS:Trish> FSPerfGPUDrivenShadowAlpha
                //renderFullbrightMaskedObjects(LLRenderPass::PASS_FULLBRIGHT_ALPHA_MASK, true, true, rigged);
                if (gdd_alpha && !rigged)
                {
                    fsRenderShadowAlphaBatches(FS_GDD_SA_FULLBRIGHT_MASK, LLRenderPass::PASS_FULLBRIGHT_ALPHA_MASK, -1.f);
                }
                else
                {
                    renderFullbrightMaskedObjects(LLRenderPass::PASS_FULLBRIGHT_ALPHA_MASK, true, true, rigged);
                }
                // </FS:Trish>
            }

            {
                LL_PROFILE_ZONE_NAMED_CATEGORY_PIPELINE("shadow alpha grass");
                LL_PROFILE_GPU_ZONE("shadow alpha grass");
                gDeferredTreeShadowProgram.bind(rigged);
                LLGLSLShader::sCurBoundShaderPtr->setMinimumAlpha(ALPHA_BLEND_CUTOFF);

                if (i == 0)
                {
                    // <FS:Trish> FSPerfGPUDrivenShadowAlpha: the program's minimum alpha for every batch
                    //renderObjects(LLRenderPass::PASS_GRASS, true);
                    if (fsShadowSinglePassRecord(FS_SHADOW_SP_GRASS, false))
                    {
                        // FSPerfShadowSinglePassAlpha: recorded, drawn once for all cascades by fsShadowSinglePassFinish
                    }
                    else if (gdd_alpha)
                    {
                        fsRenderShadowAlphaBatches(FS_GDD_SA_TREE, LLRenderPass::PASS_GRASS, ALPHA_BLEND_CUTOFF);
                    }
                    else
                    {
                        renderObjects(LLRenderPass::PASS_GRASS, true);
                    }
                    // </FS:Trish>
                }

                if (!fsShadowSinglePassRecord(FS_SHADOW_SP_MATERIAL_MASK, rigged)) // <FS:Trish/> FSPerfShadowSinglePass
                {
                    LL_PROFILE_ZONE_NAMED_CATEGORY_PIPELINE("shadow alpha material");
                    LL_PROFILE_GPU_ZONE("shadow alpha material");
                    // <FS:Trish> FSPerfGPUDrivenShadowAlpha
                    //renderMaskedObjects(LLRenderPass::PASS_NORMSPEC_MASK, true, false, rigged);
                    //renderMaskedObjects(LLRenderPass::PASS_MATERIAL_ALPHA_MASK, true, false, rigged);
                    //renderMaskedObjects(LLRenderPass::PASS_SPECMAP_MASK, true, false, rigged);
                    //renderMaskedObjects(LLRenderPass::PASS_NORMMAP_MASK, true, false, rigged);
                    static const U32 material_masks[] = { LLRenderPass::PASS_NORMSPEC_MASK, LLRenderPass::PASS_MATERIAL_ALPHA_MASK,
                                                          LLRenderPass::PASS_SPECMAP_MASK, LLRenderPass::PASS_NORMMAP_MASK };
                    for (U32 type : material_masks)
                    {
                        if (gdd_alpha && !rigged)
                        {
                            fsRenderShadowAlphaBatches(FS_GDD_SA_TREE, type, -1.f);
                        }
                        else
                        {
                            renderMaskedObjects(type, true, false, rigged);
                        }
                    }
                    // </FS:Trish>
                }
            }
        }

        for (int i = 0; i < 2; ++i)
        {
            bool rigged = i == 1;
            if (!rigged && !fs_alpha_casters) // <ID/>
            {
                continue;
            }
            // <FS:Trish> FSPerfShadowSinglePassAlpha: recorded, drawn once for all cascades by fsShadowSinglePassFinish
            if (fsShadowSinglePassRecord(FS_SHADOW_SP_GLTF_MASK, rigged))
            {
                continue;
            }
            // </FS:Trish>
            // <FS:Trish> Weather: nothing rigged in the shelter map
            if (rigged && sShelterRender)
            {
                continue;
            }
            // </FS:Trish>
            gDeferredShadowGLTFAlphaMaskProgram.bind(rigged);
            LLGLSLShader::sCurBoundShaderPtr->uniform1i(LLShaderMgr::SUN_UP_FACTOR, sun_up);
            LLGLSLShader::sCurBoundShaderPtr->uniform1f(LLShaderMgr::DEFERRED_SHADOW_TARGET_WIDTH, (float)target_width);

            gGL.loadMatrix(gGLModelView);
            gGLLastMatrix = NULL;

            U32 type = LLRenderPass::PASS_GLTF_PBR_ALPHA_MASK;

            if (rigged)
            {
                mAlphaMaskPool->pushRiggedGLTFBatches(type + 1);
            }
            // <FS:Trish> FSPerfGPUDrivenShadowAlpha
            else if (gdd_alpha)
            {
                fsRenderShadowGLTFAlphaMask();
            }
            // </FS:Trish>
            else
            {
                mAlphaMaskPool->pushGLTFBatches(type);
            }

            gGL.loadMatrix(gGLModelView);
            gGLLastMatrix = NULL;
        }

        // <FS:Trish> FSPerfGPUDrivenShadowAlpha: the collected casters, before the coloured ones test against the depth
        if (gdd_alpha)
        {
            fsGDDShadowAlphaFlush(target_width);
        }
        // </FS:Trish>
        FSShelterMap::instance().porous(false); // <FS:Trish/> Weather
    }

    // <FS:Trish> coloured shadows: translucent casters of this sun cascade
    if (!fsShadowSinglePassDeferColored()) // FSPerfShadowSinglePass: after the merge, see fsShadowSinglePassFinish
    {
        renderColoredShadowCasters();
    }
    // </FS:Trish>

    gDeferredShadowCubeProgram.bind();
    gGLLastMatrix = NULL;
    gGL.loadMatrix(gGLModelView);

    gGL.setColorMask(true, true);

    gGL.matrixMode(LLRender::MM_PROJECTION);
    gGL.popMatrix();
    gGL.matrixMode(LLRender::MM_MODELVIEW);
    gGL.popMatrix();
    gGLLastMatrix = NULL;

    // reset occlusion culling flag
    sUseOcclusion = saved_occlusion;
    LLPipeline::sShadowRender = false;
}

// <FS:Trish> FSPerfShadowStaticCacheGLTF: the static opaque GLTF casters are part of the far cascades' static cache
namespace
{
    bool fs_shadow_cache_gltf()
    {
        static LLCachedControl<bool> gltf(gSavedSettings, "FSPerfShadowStaticCacheGLTF", true);
        return gltf;
    }
}
// </FS:Trish>

// <FS:Trish> FSPerfShadowMergedBatches
// The untextured opaque shadow batches are drawn by the depth only gDeferredShadowProgram, which takes
// nothing per batch but the model matrix. A spatial group puts the faces of all its pass types in one
// vertex buffer, with index ranges laid out one after another, so once the pass types are pooled and
// sorted by model matrix, vertex buffer and index offset, neighbouring batches usually continue each
// other's index range and can go out as one glDrawRangeElements. The draw order changes, which a depth
// only pass (GL_LESS, colour writes off) doesn't see: the map ends up with the nearest depth either way.
// A batch that lies entirely inside the range just drawn (the same LLDrawInfo in two pass maps) is
// dropped, as drawing it again can't change the depth.
// Returns false when the per pass type path should run instead (option off).
// FSPerfShadowStaticCache filters this list down to the static or the dynamic batches (mFSShadowCasterFilter),
// merged or not depending on FSPerfShadowMergedBatches.
bool LLPipeline::fsRenderShadowOpaqueBatches(const U32* types, U32 type_count)
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_PIPELINE;
    static LLCachedControl<bool> merged_batches(gSavedSettings, "FSPerfShadowMergedBatches", false);
    static LLCachedControl<bool> batch_stats(gSavedSettings, "FSPerfShadowBatchStats", false);

    const U32 filter = mFSShadowCasterFilter;
    // <FS:Trish> FSPerfGPUDrivenDraws: collect the list for the multi-draw too
    const bool gpu_driven = fsGDDShadowEnabled(false);
    if (!merged_batches && filter == FS_SHADOW_ALL && !gpu_driven)
    // </FS:Trish>
    {
        if (batch_stats)
        {   // count what the per pass type path is about to draw: one call per non-empty batch
            U32 batches = 0;
            for (U32 t = 0; t < type_count; ++t)
            {
                for (LLCullResult::drawinfo_iterator i = beginRenderMap(types[t]), end = endRenderMap(types[t]); i != end; ++i)
                {
                    batches += (*i && (*i)->mCount) ? 1 : 0;
                }
            }
            fsCountShadowDraws(batches, batches);
        }
        return false;
    }

    static std::vector<LLDrawInfo*> batches;
    batches.clear();
    for (U32 t = 0; t < type_count; ++t)
    {
        LLCullResult::drawinfo_iterator end = endRenderMap(types[t]);
        for (LLCullResult::drawinfo_iterator i = beginRenderMap(types[t]); i != end; )
        {
            LLDrawInfo* params = *i;
            LLCullResult::increment_iterator(i, end);
            if (params && params->mCount && params->mVertexBuffer.notNull() &&
                (filter == FS_SHADOW_ALL || fsIsStaticShadowBatch(params) == (filter == FS_SHADOW_STATIC)) &&
                (filter != FS_SHADOW_STATIC || fsShadowBatchInStrip(params))) // <FS:Trish/> FSPerfShadowCacheScroll
            {
                batches.push_back(params);
            }
        }
    }

    const size_t collected = batches.size();
    const U32 draws = fsDrawShadowOpaqueList(batches, merged_batches, gpu_driven);

    if (batch_stats)
    {
        fsCountShadowDraws((U32)collected, draws);
    }
    return true;
}

// The opaque GLTF casters of a shadow pass that doesn't record them (projectors, or the sun without
// FSPerfShadowSinglePass), through the same merged and GPU-driven path as the legacy opaque casters:
// they take the same depth only program. Double sided materials go in a second list drawn without
// face culling. FSPerfShadowStaticCacheGLTF: in a cached far cascade the static ones are drawn with the
// cache's static casters (mFSShadowCasterFilter FS_SHADOW_STATIC) and left out of the dynamic draw.
bool LLPipeline::fsRenderShadowGLTFOpaque()
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_PIPELINE;
    static LLCachedControl<bool> merged_batches(gSavedSettings, "FSPerfShadowMergedBatches", false);
    const bool gpu_driven = fsGDDShadowEnabled(false);
    const U32 filter = fs_shadow_cache_gltf() ? mFSShadowCasterFilter : (U32)FS_SHADOW_ALL;
    if (!merged_batches && !gpu_driven && filter == FS_SHADOW_ALL)
    {
        return false;
    }

    static std::vector<LLDrawInfo*> single_sided;
    static std::vector<LLDrawInfo*> double_sided;
    single_sided.clear();
    double_sided.clear();
    const U32 type = LLRenderPass::PASS_GLTF_PBR;
    LLCullResult::drawinfo_iterator end = endRenderMap(type);
    for (LLCullResult::drawinfo_iterator i = beginRenderMap(type); i != end; )
    {
        LLDrawInfo* params = *i;
        LLCullResult::increment_iterator(i, end);
        if (params && params->mCount && params->mVertexBuffer.notNull() &&
            (filter == FS_SHADOW_ALL || fsIsStaticShadowBatch(params) == (filter == FS_SHADOW_STATIC)) &&
            (filter != FS_SHADOW_STATIC || fsShadowBatchInStrip(params)))
        {
            const bool two_sided = params->mGLTFMaterial.notNull() && params->mGLTFMaterial->mDoubleSided;
            (two_sided ? double_sided : single_sided).push_back(params);
        }
    }
    fsDrawShadowOpaqueList(single_sided, merged_batches, gpu_driven);
    if (!double_sided.empty())
    {
        LLGLDisable no_cull(GL_CULL_FACE);
        fsDrawShadowOpaqueList(double_sided, merged_batches, gpu_driven);
    }
    return true;
}

// Draws a list of depth only opaque casters: those in the position arena as one multi-draw
// (FSPerfGPUDrivenDraws), the rest sorted and, when merged, with contiguous index ranges joined.
// Returns the draw calls made.
U32 LLPipeline::fsDrawShadowOpaqueList(std::vector<LLDrawInfo*>& batches, bool merged_batches, bool gpu_driven)
{
    U32 draws = gpu_driven ? fsGDDDrawShadowOpaque(batches) : 0;

    std::sort(batches.begin(), batches.end(), [](const LLDrawInfo* lhs, const LLDrawInfo* rhs)
    {
        if (lhs->mModelMatrix != rhs->mModelMatrix)
        {
            return lhs->mModelMatrix < rhs->mModelMatrix;
        }
        if (lhs->mVertexBuffer.get() != rhs->mVertexBuffer.get())
        {
            return lhs->mVertexBuffer.get() < rhs->mVertexBuffer.get();
        }
        if (lhs->mOffset != rhs->mOffset)
        {
            return lhs->mOffset < rhs->mOffset;
        }
        return lhs->mCount > rhs->mCount; // the longer of two ranges at one offset first
    });

    gGL.loadMatrix(gGLModelView);
    gGLLastMatrix = NULL;

    const size_t count = batches.size();
    size_t i = 0;
    while (i < count)
    {
        const LLDrawInfo* first = batches[i];
        LLVertexBuffer* buffer = first->mVertexBuffer.get();
        U32 start = first->mStart;
        U32 end = first->mEnd;
        const U32 offset = first->mOffset;
        U32 index_end = offset + first->mCount;

        size_t next = i + 1;
        for (; merged_batches && next < count; ++next)
        {
            const LLDrawInfo* params = batches[next];
            if (params->mModelMatrix != first->mModelMatrix || params->mVertexBuffer.get() != buffer)
            {
                break;
            }
            if (params->mOffset + params->mCount <= index_end)
            {   // already drawn in this range
                continue;
            }
            if (params->mOffset != index_end)
            {   // gap or partial overlap
                break;
            }
            index_end += params->mCount;
            start = llmin(start, (U32)params->mStart);
            end = llmax(end, (U32)params->mEnd);
        }

        LLRenderPass::applyModelMatrix(first->mModelMatrix);
        buffer->setBuffer();
        buffer->drawRange(LLRender::TRIANGLES, start, end, index_end - offset, offset);
        ++draws;
        i = next;
    }

    gGL.loadMatrix(gGLModelView);
    gGLLastMatrix = NULL;
    return draws;
}

// FSPerfGPUDrivenShadowAlpha: the non-rigged batches of one alpha tested pass type of a shadow pass, with the
// stock program for it bound. Those the multi-draw path can take wait in its list (fsGDDShadowAlphaFlush), the
// rest are drawn as renderMaskedObjects (fixed_cutoff < 0: each batch's cutoff) or renderObjects (the minimum
// alpha the caller set) would draw them. A depth only pass doesn't depend on the order.
void LLPipeline::fsRenderShadowAlphaBatches(U32 kind, U32 type, F32 fixed_cutoff)
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_PIPELINE;
    static std::vector<LLDrawInfo*> batches;
    batches.clear();
    LLCullResult::drawinfo_iterator end = endRenderMap(type);
    for (LLCullResult::drawinfo_iterator i = beginRenderMap(type); i != end; )
    {
        LLDrawInfo* params = *i;
        LLCullResult::increment_iterator(i, end);
        if (params)
        {
            batches.push_back(params);
        }
    }
    fsGDDShadowAlphaCollect(kind, batches, fixed_cutoff);

    // the alpha masked pools bind their texture batches, the tree program samples one texture
    const bool batch_textures = kind == FS_GDD_SA_ALPHA_MASK || kind == FS_GDD_SA_FULLBRIGHT_MASK;
    gGL.loadMatrix(gGLModelView);
    gGLLastMatrix = NULL;
    for (LLDrawInfo* params : batches)
    {
        if (fixed_cutoff < 0.f)
        {
            LLGLSLShader::sCurBoundShaderPtr->setMinimumAlpha(params->mAlphaMaskCutoff);
        }
        mSimplePool->pushBatch(*params, true, batch_textures);
    }
    gGL.loadMatrix(gGLModelView);
    gGLLastMatrix = NULL;
}

// The same for the non-rigged GLTF alpha masked casters, with gDeferredShadowGLTFAlphaMaskProgram bound: the rest
// as pushGLTFBatches draws them.
void LLPipeline::fsRenderShadowGLTFAlphaMask()
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_PIPELINE;
    static std::vector<LLDrawInfo*> batches;
    batches.clear();
    const U32 type = LLRenderPass::PASS_GLTF_PBR_ALPHA_MASK;
    LLCullResult::drawinfo_iterator end = endRenderMap(type);
    for (LLCullResult::drawinfo_iterator i = beginRenderMap(type); i != end; )
    {
        LLDrawInfo* params = *i;
        LLCullResult::increment_iterator(i, end);
        if (params)
        {
            batches.push_back(params);
        }
    }
    fsGDDShadowAlphaCollect(FS_GDD_SA_GLTF_MASK, batches, -1.f);

    LLFetchedGLTFMaterial* last_mat = nullptr;
    LLViewerTexture* last_tex = nullptr;
    for (LLDrawInfo* params : batches)
    {
        LLRenderPass::pushGLTFBatch(*params, last_mat, last_tex);
    }
}

// Debug log of the shadow opaque batches and the draw calls they took, every 10 seconds (FSPerfShadowBatchStats)
void LLPipeline::fsCountShadowDraws(U32 batches, U32 draws)
{
    static U64 total_batches = 0;
    static U64 total_draws = 0;
    static U32 passes = 0;
    static LLFrameTimer timer;

    total_batches += batches;
    total_draws += draws;
    ++passes;

    if (timer.getElapsedTimeF32() >= 10.f)
    {
        LL_INFOS("FSShadowBatches") << "Shadow opaque batches: " << total_batches << " batches in " << total_draws
                                    << " draw calls over " << passes << " shadow passes ("
                                    << (passes ? total_draws / passes : 0) << " draws per pass)" << LL_ENDL;
        total_batches = 0;
        total_draws = 0;
        passes = 0;
        timer.reset();
    }
}
// </FS:Trish>

// <FS:Trish> FSPerfShadowStaticCache
// The far sun cascades (2 and 3) keep the depth of their static casters in a target of their own. Static
// means an opaque, non-rigged volume batch drawn with its region's render matrix (a drawable that isn't
// active, so it sits in the region octree in agent space) and terrain. Everything else, avatars, rigged
// and animesh, active (moving or recently moved) objects, alpha masked and alpha blended surfaces, the GLTF
// scene manager's objects, trees and grass, is dynamic and drawn every update as before. Opaque GLTF material
// batches count as static by the same test (FSPerfShadowStaticCacheGLTF; with it off, they are dynamic).
// The cached depth is reused while all of these hold:
//  - FSRenderShadowTexelSnap is on: without it the cascade projection follows every camera move and turn,
//    so it never matches and the cache is not used at all,
//  - the cascade's projection * view matches the one the cache was rendered with (same texel cell, same
//    size, same depth range, same sun direction),
//  - the cascade depth texture is the same one and has the same size,
//  - the static draw list of this update hashes the same (groups culled in or out, rebuilt batches,
//    region matrices),
//  - no static geometry inside the cascade's bounds was added, removed or rebuilt since (LLSpatialGroup
//    hooks report the extents to fsNoteShadowStaticChange).
// To make the match likely, the cached cascades build their light space from a sun direction that only
// follows the real one once it moved more than FSPerfShadowStaticCacheSunAngle degrees, and their depth
// range is widened onto a world anchored grid with some hysteresis.
//
// FSPerfShadowStaticCacheStable: even with all that, a busy view re-rendered the cache on every update:
//  - the split distances follow what is in view (the visible receivers, FSRenderShadowFitDepth's depth
//    read back), so with avatars moving in front of the camera the far slice slides a little along the
//    view axis every update, and the snapped map window moved with it by a texel or more;
//  - every rebuild of a static group was reported as a change, and changed the hash (new draw infos and
//    vertex buffers), though a colour, texture or material change (light shows, texture changing
//    signs, textures loading) moves no vertex and leaves the depth as it was.
// With it on, a far cascade's map window stays where it is on the world anchored texel grid while the
// slice still fits inside it with its own radius; it is placed again, centred, only when the slice leaves
// it or the texel size steps (fsShadowCacheSnapWindow). The texel grid, texel size and depth range are the
// same either way, and the whole slice is inside the map either way, so the shadows are the same. Rebuilds
// that moved no vertex (no drawable of the group had a volume or position change, and the group's bounds
// didn't change) don't invalidate the sun cache (the projector cache still sees them), and the static
// draw list is hashed by its index count per region matrix instead of by draw info and buffer pointers:
// that doesn't change when a rebuild only re-batches the same triangles, and does when faces leave the
// opaque passes (turning alpha) or the culled set changes. Added, removed and moved static objects
// (moving objects turn active, which removes them from the static octree), shape and detail changes all
// still invalidate the cache through fsNoteShadowStaticChange.
// FSPerfShadowBatchStats logs why each re-render happened.
//
// FSPerfShadowCacheScroll (after Acton, "CSM Scrolling", Insomniac, SIGGRAPH 2012 Advances): when only the map
// window moved since the target was stored (same sun direction, depth range and texel size, so the new
// projection is the stored one shifted by whole texels), the cached depth is copied in shifted by those texels
// and the static casters are drawn only into the strips the shift uncovered, each with a scissor and with only
// the batches whose box reaches it; then the target is stored again. The depth in the strips is what a full
// render would give (the same projection), so there is no seam. With FSPerfShadowStaticCacheStable a window
// that no longer fits moves just far enough, plus a sixteenth of the map, instead of being centred again, so
// the strips stay thin while walking or flying. A shift of half the map or more is drawn in full.
//
// FSPerfShadowCachePartial: a static change inside a cached far cascade (an object added, removed or rebuilt,
// a detail level switch) no longer throws the whole map away. Its extents (before and after, as noted) go into
// a dirty rectangle in the stored map's texels; at the next update that rectangle alone is cleared and its
// static casters drawn again with the same scissor and batch test as the strips, and the target is stored
// again. Several changes merge into one rectangle; one covering more than a quarter of the map, or a change of
// everything, still re-renders the map in full.

namespace
{
    // FSPerfShadowCachePartial: per far cascade cache, the stored map's texels to draw again (x0, y0, x1, y1)
    S32 sFSDirtyRect[2][4] = {};
    bool sFSDirtySet[2] = { false, false };
    U32 sFSPartialNoted = 0;    // changes taken as a rectangle instead of a full re-render, for the stats line

    bool fs_shadow_cache_partial()
    {
        static LLCachedControl<bool> partial(gSavedSettings, "FSPerfShadowCachePartial", true);
        return partial;
    }

    // Adds a change's agent space extents to cache idx's dirty rectangle (clip: the stored map's projection *
    // view, the map width x height texels). False: too large or unusable, re-render the map in full.
    bool fs_dirty_add(U32 idx, const glm::mat4& clip, const LLVector4a& lo, const LLVector4a& hi, S32 width, S32 height)
    {
        if (!fs_shadow_cache_partial() || idx > 1 || width <= 0 || height <= 0)
        {
            return false;
        }
        glm::vec2 mn(FLT_MAX, FLT_MAX);
        glm::vec2 mx(-FLT_MAX, -FLT_MAX);
        for (U32 c = 0; c < 8; ++c)
        {
            const glm::vec4 p = clip * glm::vec4((c & 1) ? hi[0] : lo[0], (c & 2) ? hi[1] : lo[1], (c & 4) ? hi[2] : lo[2], 1.f);
            mn = glm::min(mn, glm::vec2(p.x, p.y));     // orthographic: w is 1
            mx = glm::max(mx, glm::vec2(p.x, p.y));
        }
        if (!llfinite(mn.x) || !llfinite(mn.y) || !llfinite(mx.x) || !llfinite(mx.y))
        {
            return false;
        }
        // to texels, a texel of slack each side for rasterization at the edge, clamped to the map
        S32 r[4] = { (S32)floorf((mn.x * 0.5f + 0.5f) * width) - 1, (S32)floorf((mn.y * 0.5f + 0.5f) * height) - 1,
                     (S32)ceilf((mx.x * 0.5f + 0.5f) * width) + 1, (S32)ceilf((mx.y * 0.5f + 0.5f) * height) + 1 };
        r[0] = llclamp(r[0], 0, width);
        r[1] = llclamp(r[1], 0, height);
        r[2] = llclamp(r[2], 0, width);
        r[3] = llclamp(r[3], 0, height);
        if (r[2] <= r[0] || r[3] <= r[1])
        {
            return true;    // outside the map after all: nothing to draw again
        }
        S32* d = sFSDirtyRect[idx];
        if (sFSDirtySet[idx])
        {
            r[0] = llmin(r[0], d[0]);
            r[1] = llmin(r[1], d[1]);
            r[2] = llmax(r[2], d[2]);
            r[3] = llmax(r[3], d[3]);
        }
        if ((S64)(r[2] - r[0]) * (S64)(r[3] - r[1]) * 4 > (S64)width * (S64)height)
        {
            return false;
        }
        d[0] = r[0];
        d[1] = r[1];
        d[2] = r[2];
        d[3] = r[3];
        sFSDirtySet[idx] = true;
        ++sFSPartialNoted;
        return true;
    }

    bool fs_shadow_cache_scroll()
    {
        static LLCachedControl<bool> scroll(gSavedSettings, "FSPerfShadowCacheScroll", true);
        return scroll;
    }

    // FSShadowCache::mChanges: what stepped since the target was stored
    enum : U32 { FS_SC_SUN = 1, FS_SC_DEPTH = 2, FS_SC_WINDOW = 4 };
    // FSShadowCache::mInvalidReason, and the miss reasons logged
    enum : U32 { FS_SC_MISS_NEW = 0, FS_SC_MISS_DIRTY, FS_SC_MISS_TEXTURE, FS_SC_MISS_SUN, FS_SC_MISS_DEPTH,
                 FS_SC_MISS_WINDOW, FS_SC_MISS_VIEW, FS_SC_MISS_LIST_SIZE, FS_SC_MISS_LIST_SAME_SIZE, FS_SC_MISS_COUNT };
    const char* const FS_SC_MISS_NAMES[FS_SC_MISS_COUNT] = { "new or reallocated", "static geometry changed in it",
        "map texture changed", "sun stepped", "depth range stepped", "map window moved or resized",
        "projection changed otherwise", "static casters changed (count)", "static casters changed (same count)" };

    bool fs_shadow_cache_stable()
    {
        static LLCachedControl<bool> stable(gSavedSettings, "FSPerfShadowStaticCacheStable", false);
        return stable;
    }

    // FSRenderMovingShadowCache: detail changes inside a cached far cascade, deferred while the camera moves. They
    // invalidate the cache once the camera is still, after FS_SC_DEFER_SECONDS at most, or not at all when the
    // cache is stored again before (it then holds them). While one waits, the cache is reused even though its
    // static draw list differs (the detail change is what changed it).
    struct FSDeferredShadowDirty
    {
        LLVector4a  mExtents[2];
        F32         mTime;
        U32         mCache;     // index into mFSShadowCache
    };
    std::vector<FSDeferredShadowDirty> sFSDeferredShadowDirty;
    constexpr F32 FS_SC_DEFER_SECONDS = 2.f;
    constexpr size_t FS_SC_DEFER_MAX = 4096;

    // Whether static geometry changed within extents (agent space min, max) can change the cache's map. Depth
    // isn't tested: casters toward the sun past the near plane are depth clamped into the map.
    bool fs_extents_in_cache(const glm::mat4& clip, const LLVector4a& lo, const LLVector4a& hi)
    {
        glm::vec2 mn(FLT_MAX, FLT_MAX);
        glm::vec2 mx(-FLT_MAX, -FLT_MAX);
        for (U32 c = 0; c < 8; ++c)
        {
            const glm::vec4 p = clip * glm::vec4((c & 1) ? hi[0] : lo[0],
                                                 (c & 2) ? hi[1] : lo[1],
                                                 (c & 4) ? hi[2] : lo[2], 1.f);
            const F32 w = fabsf(p.w) > 1e-6f ? p.w : 1e-6f;
            mn = glm::min(mn, glm::vec2(p.x / w, p.y / w));
            mx = glm::max(mx, glm::vec2(p.x / w, p.y / w));
        }
        return mx.x >= -1.f && mn.x <= 1.f && mx.y >= -1.f && mn.y <= 1.f;
    }
}

void LLPipeline::fsReleaseShadowCache()
{
    for (FSShadowCache& cache : mFSShadowCache)
    {
        cache.mTarget.release();
        cache.mValid = false;
        cache.mMatch = false;
        cache.mLightSet = false;
        cache.mDepthSet = false;
        cache.mWindowSet = false;
        cache.mStoredWindowSet = false;
        cache.mScroll = false;
        cache.mChanges = 0;
        cache.mInvalidReason = FS_SC_MISS_NEW;
    }
    mFSShadowStripActive = false;
    sFSDirtySet[0] = sFSDirtySet[1] = false;    // FSPerfShadowCachePartial
    mFSShadowDirty.clear();
    mFSShadowDirtyChurn.clear();
    mFSShadowDirtySize.clear();
    mFSShadowDirtyLOD.clear();
    FSShadowCacheOffenders::clearEntries();
    sFSDeferredShadowDirty.clear();
    mFSShadowDirtyAll = false;
    mFSShadowCacheInUse = false;
}

void LLPipeline::fsShadowCacheBeginFrame(bool texel_snap)
{
    if (gCubeSnapshot)
    {
        return;
    }

    fsSpotCacheBeginFrame(); // FSPerfSpotShadowCache reads the same change notes first

    static LLCachedControl<bool> static_cache(gSavedSettings, "FSPerfShadowStaticCache", false);
    const bool enable = static_cache && texel_snap && RenderShadowDetail > 0 && RenderShadowDetail <= 2 &&
                        RenderShadowSplits >= 2;
    if (!enable)
    {
        if (mFSShadowCacheInUse)
        {
            fsReleaseShadowCache();
        }
        mFSShadowDirty.clear();
        mFSShadowDirtyChurn.clear();
        mFSShadowDirtySize.clear();
        mFSShadowDirtyLOD.clear();
        mFSShadowDirtyAll = false;
        FSShadowCacheOffenders::reset();
        return;
    }
    mFSShadowCacheInUse = true;
    const bool stable = fs_shadow_cache_stable(); // FSPerfShadowStaticCacheStable: rebuilds that moved no vertex don't count

    // FSRenderMovingShadowCache: changes of casters too small for the cascade the cache was drawn for are ignored,
    // detail changes wait while the camera moves (see FSDeferredShadowDirty)
    const bool fs_filter = FSMoving::shadowCacheEnabled();
    const bool fs_defer = fs_filter && FSMoving::moving() && !mFSShadowDirtyAll;
    // FSPerfShadowStaticCacheFilter: the size filter whether moving or not; FSPerfShadowBatchStats and
    // FSPerfShadowStaticCacheDemote: which object dropped the cache (fsshadowcacheoffenders.cpp)
    const bool fs_small_filter = fs_filter || FSShadowCacheOffenders::filterEnabled();
    const bool fs_track = FSShadowCacheOffenders::tracking();
    FSMoving::Stats& motion_stats = FSMoving::stats();
    if (!sFSDeferredShadowDirty.empty())
    {
        const bool all_due = !fs_defer || sFSDeferredShadowDirty.size() >= FS_SC_DEFER_MAX;
        size_t keep = 0;
        for (const FSDeferredShadowDirty& dirty : sFSDeferredShadowDirty)
        {
            if (all_due || gFrameTimeSeconds - dirty.mTime > FS_SC_DEFER_SECONDS || gFrameTimeSeconds < dirty.mTime)
            {
                FSShadowCache& cache = mFSShadowCache[llmin(dirty.mCache, 1U)];
                if (cache.mValid &&
                    !fs_dirty_add(llmin(dirty.mCache, 1U), cache.mClip, dirty.mExtents[0], dirty.mExtents[1],
                                  (S32)cache.mTarget.getWidth(), (S32)cache.mTarget.getHeight())) // FSPerfShadowCachePartial
                {
                    cache.mValid = false;
                    cache.mInvalidReason = FS_SC_MISS_DIRTY;
                }
                cache.mLODDeferred = false;
                ++motion_stats.mCacheLODApplied;
            }
            else
            {
                sFSDeferredShadowDirty[keep++] = dirty;
            }
        }
        sFSDeferredShadowDirty.resize(keep);
    }

    // drop the caches whose cascade bounds saw static geometry change since the last update
    for (FSShadowCache& cache : mFSShadowCache)
    {
        if (!cache.mValid)
        {
            continue;
        }
        if (mFSShadowDirtyAll)
        {
            cache.mValid = false;
            cache.mInvalidReason = FS_SC_MISS_DIRTY;
            continue;
        }
        bool fs_dropped = false;    // FSPerfShadowBatchStats: the rest are only attributed
        // The smaller of the size the map was drawn with and the cascade's size now: a map stored while walking
        // (twice the size) must still see the changes of casters the still camera's cull draws
        const F32 fs_min_caster = llmin(cache.mMinCasterSize, sFSCascadeMinCaster[(&cache - mFSShadowCache) + 2]);
        for (size_t i = 0; i + 1 < mFSShadowDirty.size(); i += 2)
        {
            if (stable && i / 2 < mFSShadowDirtyChurn.size() && mFSShadowDirtyChurn[i / 2])
            {
                continue;
            }
            // FSRenderMovingShadowCache: a group too small to cast into the map, before and after the change,
            // can't change it (the cascade cull leaves out whole groups by this size, isShadowCasterTooSmall)
            if (fs_small_filter && i / 2 < mFSShadowDirtySize.size() && mFSShadowDirtySize[i / 2] < fs_min_caster)
            {
                ++motion_stats.mCacheSmallIgnored;
                if (!fs_dropped)
                {
                    FSShadowCacheOffenders::noteSmallIgnored();
                }
                continue;
            }
            const LLVector4a& lo = mFSShadowDirty[i];
            const LLVector4a& hi = mFSShadowDirty[i + 1];
            if (fs_dropped)
            {
                if (fs_extents_in_cache(cache.mClip, lo, hi))
                {
                    FSShadowCacheOffenders::noteInvalidation(i / 2, lo, hi, i / 2 < mFSShadowDirtySize.size() ? mFSShadowDirtySize[i / 2] : FLT_MAX);
                }
                continue;
            }
            if (fs_extents_in_cache(cache.mClip, lo, hi))
            {
                // FSRenderMovingShadowCache: a detail change waits while the camera moves
                if (fs_defer && i / 2 < mFSShadowDirtyLOD.size() && mFSShadowDirtyLOD[i / 2])
                {
                    FSDeferredShadowDirty dirty;
                    dirty.mExtents[0] = lo;
                    dirty.mExtents[1] = hi;
                    dirty.mTime = gFrameTimeSeconds;
                    dirty.mCache = (U32)(&cache - mFSShadowCache);
                    sFSDeferredShadowDirty.push_back(dirty);
                    cache.mLODDeferred = true;
                    ++motion_stats.mCacheLODDeferred;
                    continue;
                }
                // FSPerfShadowCachePartial: drawn again as a rectangle at the next update if it is small enough
                if (fs_dirty_add((U32)(&cache - mFSShadowCache), cache.mClip, lo, hi, (S32)cache.mTarget.getWidth(),
                                 (S32)cache.mTarget.getHeight()))
                {
                    continue;
                }
                cache.mValid = false;
                cache.mInvalidReason = FS_SC_MISS_DIRTY;
                //break;
                if (!fs_track)
                {
                    break;
                }
                FSShadowCacheOffenders::noteInvalidation(i / 2, lo, hi, i / 2 < mFSShadowDirtySize.size() ? mFSShadowDirtySize[i / 2] : FLT_MAX);
                fs_dropped = true;
            }
        }
    }
    for (U32 c = 0; c < 2; ++c)
    {
        sFSDirtySet[c] = sFSDirtySet[c] && mFSShadowCache[c].mValid; // FSPerfShadowCachePartial
    }
    mFSShadowDirty.clear();
    mFSShadowDirtyChurn.clear();
    mFSShadowDirtySize.clear();
    mFSShadowDirtyLOD.clear();
    FSShadowCacheOffenders::clearEntries();
    mFSShadowDirtyAll = false;
    FSShadowCacheOffenders::update();
}

LLVector3 LLPipeline::fsShadowCacheLightDir(S32 cascade, const LLVector3& light_dir)
{
    if (!mFSShadowCacheInUse || gCubeSnapshot || cascade < 2 || cascade > 3)
    {
        return light_dir;
    }
    static LLCachedControl<F32> sun_angle(gSavedSettings, "FSPerfShadowStaticCacheSunAngle", 0.05f);
    const F32 cos_angle = cosf(llclamp((F32)sun_angle, 0.f, 2.f) * DEG_TO_RAD);
    FSShadowCache& cache = mFSShadowCache[cascade - 2];
    if (!cache.mLightSet || cache.mLight * light_dir < cos_angle)
    {
        cache.mChanges |= cache.mLightSet ? FS_SC_SUN : 0U;
        cache.mLight = light_dir;
        cache.mLightSet = true;
    }
    return cache.mLight;
}

void LLPipeline::fsShadowCacheSnapDepth(S32 cascade, F32 grid_z, F32& znear, F32& zfar)
{
    if (!mFSShadowCacheInUse || gCubeSnapshot || cascade < 2 || cascade > 3)
    {
        return;
    }
    // light space depth plus the grid origin's depth doesn't depend on where the camera is
    FSShadowCache& cache = mFSShadowCache[cascade - 2];
    const F32 world_near = znear + grid_z;
    const F32 world_far = zfar + grid_z;
    const F32 range = world_far - world_near;
    // FSRenderMovingShadowCache: the range doesn't shrink while moving, only once the camera is still
    const bool keep_range = FSMoving::shadowCacheEnabled() && FSMoving::moving();
    if (!cache.mDepthSet || world_near < cache.mDepthNear || world_far > cache.mDepthFar ||
        (range < (cache.mDepthFar - cache.mDepthNear) * 0.8f && !keep_range))
    {
        const F32 step = powf(2.f, ceilf(log2f(llmax(range / 32.f, 0.001f))));
        cache.mChanges |= cache.mDepthSet ? FS_SC_DEPTH : 0U;
        cache.mDepthNear = floorf(world_near / step) * step - step;
        cache.mDepthFar = ceilf(world_far / step) * step + step;
        cache.mDepthSet = true;
    }
    znear = cache.mDepthNear - grid_z;
    zfar = cache.mDepthFar - grid_z;
}

// generateSunShadow, FSRenderShadowTexelSnap: left and bottom come in placed around the slice's bounding
// sphere (center, with the cascade's snapped radius) on whole texels of the world anchored grid. For a
// cached cascade with FSPerfShadowStaticCacheStable, the last window is kept instead while the sphere
// with the slice's own radius (slice_radius) still fits inside it and the texel size is the same. Without
// the option, only notes whether the window moved (the miss reasons of FSPerfShadowBatchStats).
void LLPipeline::fsShadowCacheSnapWindow(S32 cascade, const glm::vec3& center, F32 slice_radius, F32 texel_x, F32 texel_y,
                                         const glm::vec3& grid_origin, F32& left, F32& bottom)
{
    if (!mFSShadowCacheInUse || gCubeSnapshot || cascade < 2 || cascade > 3 || !(texel_x > 0.f) || !(texel_y > 0.f))
    {
        return;
    }
    FSShadowCache& cache = mFSShadowCache[cascade - 2];
    const LLRenderTarget& shadow = mRT->shadow[cascade];
    const F64 width = (F64)llmax(shadow.getWidth(), 1U);
    const F64 height = (F64)llmax(shadow.getHeight(), 1U);

    // in texels of the grid, which is fixed in the world (its origin is the agent frame origin)
    const F64 tx = (F64)texel_x;
    const F64 ty = (F64)texel_y;
    const F64 placed_x = floor(((F64)left - (F64)grid_origin.x) / tx + 0.5);   // already whole texels
    const F64 placed_y = floor(((F64)bottom - (F64)grid_origin.y) / ty + 0.5);
    const bool same_texel = cache.mWindowSet && cache.mWindowTexelX == texel_x && cache.mWindowTexelY == texel_y;

    if (fs_shadow_cache_stable())
    {
        const F64 cx = ((F64)center.x - (F64)grid_origin.x) / tx;
        const F64 cy = ((F64)center.y - (F64)grid_origin.y) / ty;
        const F64 rx = (F64)slice_radius / tx;
        const F64 ry = (F64)slice_radius / ty;
        // the map spans width texels from the window's corner; one texel of margin on the far side as
        // the placement below leaves at least
        const bool fits = same_texel &&
                          cx - rx >= cache.mWindowX && cx + rx <= cache.mWindowX + width - 1.0 &&
                          cy - ry >= cache.mWindowY && cy + ry <= cache.mWindowY + height - 1.0;
        if (!fits)
        {   // placed again as without the option: around the slice, with the margin of the snapped radius
            cache.mChanges |= cache.mWindowSet ? FS_SC_WINDOW : 0U;
            F64 new_x = placed_x;
            F64 new_y = placed_y;
            // FSPerfShadowCacheScroll: moved just far enough for the slice to fit again, plus a sixteenth of the
            // map toward where it went, so the scrolled cache draws a thin strip instead of half the map
            if (same_texel && fs_shadow_cache_scroll())
            {
                auto shift = [](F64 pos, F64 c, F64 r, F64 size, F64 margin) -> F64
                {
                    if (c - r < pos)
                    {
                        return floor(c - r - margin);
                    }
                    if (c + r > pos + size - 1.0)
                    {
                        return ceil(c + r - (size - 1.0) + margin);
                    }
                    return pos;
                };
                const F64 sx = shift(cache.mWindowX, cx, rx, width, floor(width / 16.0));
                const F64 sy = shift(cache.mWindowY, cy, ry, height, floor(height / 16.0));
                if (cx - rx >= sx && cx + rx <= sx + width - 1.0 && cy - ry >= sy && cy + ry <= sy + height - 1.0)
                {
                    new_x = sx;
                    new_y = sy;
                }
            }
            cache.mWindowX = new_x;
            cache.mWindowY = new_y;
            cache.mWindowTexelX = texel_x;
            cache.mWindowTexelY = texel_y;
            cache.mWindowSet = true;
        }
        left = (F32)(cache.mWindowX * tx + (F64)grid_origin.x);
        bottom = (F32)(cache.mWindowY * ty + (F64)grid_origin.y);
        return;
    }

    if (!same_texel || placed_x != cache.mWindowX || placed_y != cache.mWindowY)
    {
        cache.mChanges |= cache.mWindowSet ? FS_SC_WINDOW : 0U;
    }
    cache.mWindowX = placed_x;
    cache.mWindowY = placed_y;
    cache.mWindowTexelX = texel_x;
    cache.mWindowTexelY = texel_y;
    cache.mWindowSet = true;
}

void LLPipeline::fsShadowCacheBeginCascade(S32 cascade, const glm::mat4& proj, const glm::mat4& view)
{
    mFSSunShadowCascade = cascade; // FSRenderShadowAlphaCascades, see renderShadow
    mFSShadowCacheCascade = -1;
    if (!mFSShadowCacheInUse || gCubeSnapshot || cascade < 2 || cascade > 3 || cascade > RenderShadowSplits)
    {
        return;
    }

    FSShadowCache& cache = mFSShadowCache[cascade - 2];
    LLRenderTarget& shadow = mRT->shadow[cascade];
    const U32 width = shadow.getWidth();
    const U32 height = shadow.getHeight();
    if (!shadow.getDepth() || !width || !height)
    {
        return;
    }
    if (cache.mTarget.getWidth() != width || cache.mTarget.getHeight() != height || !cache.mTarget.getDepth())
    {
        cache.mValid = false;
        cache.mInvalidReason = FS_SC_MISS_NEW; // FSPerfShadowBatchStats
        if (!cache.mTarget.allocate(width, height, 0, true))
        {
            cache.mTarget.release();
            return;
        }
    }

    cache.mPrevPendingClip = cache.mPendingClip;
    cache.mPendingClip = proj * view;
    auto same_clip = [](const glm::mat4& x, const glm::mat4& y)
    {
        for (S32 c = 0; c < 4; ++c)
        {
            for (S32 r = 0; r < 4; ++r)
            {
                const F32 a = x[c][r];
                const F32 b = y[c][r];
                if (fabsf(a - b) > llmax(fabsf(a), fabsf(b)) * 1e-5f + 1e-6f)
                {
                    return false;
                }
            }
        }
        return true;
    };
    cache.mMatch = cache.mValid && cache.mTex == shadow.getDepth() && same_clip(cache.mClip, cache.mPendingClip);
    cache.mStill = cache.mMatch || same_clip(cache.mPrevPendingClip, cache.mPendingClip);

    // FSPerfShadowCacheScroll: the stored projection shifted by whole texels of the window, and nothing else
    cache.mScroll = false;
    if (!cache.mMatch && cache.mValid && cache.mTex == shadow.getDepth() && cache.mWindowSet && cache.mStoredWindowSet &&
        fs_shadow_cache_scroll())
    {
        const F64 dx = cache.mWindowX - cache.mStoredWindowX;
        const F64 dy = cache.mWindowY - cache.mStoredWindowY;
        if ((dx != 0.0 || dy != 0.0) && fabs(dx) < (F64)width * 0.5 && fabs(dy) < (F64)height * 0.5)
        {
            // a world point the stored map put at NDC x now lies at x - 2 dx / width
            const glm::mat4 back = glm::translate(glm::mat4(1.f), glm::vec3((F32)(2.0 * dx / width), (F32)(2.0 * dy / height), 0.f));
            if (same_clip(back * cache.mPendingClip, cache.mClip))
            {
                cache.mScroll = true;
                cache.mScrollX = (S32)dx;
                cache.mScrollY = (S32)dy;
            }
        }
    }

    fsUpdateShadowStaticMatrices();

    mFSShadowCacheCascade = cascade;
}

// The region render matrices static batches are drawn with
void LLPipeline::fsUpdateShadowStaticMatrices()
{
    mFSShadowStaticMatrices.clear();
    for (LLViewerRegion* region : LLWorld::getInstance()->getRegionList())
    {
        if (region)
        {
            mFSShadowStaticMatrices.push_back(&region->mRenderMatrix);
        }
    }
}

void LLPipeline::fsShadowCacheEndCascade()
{
    mFSSunShadowCascade = -1;
    mFSShadowCacheCascade = -1;
    mFSShadowCasterFilter = FS_SHADOW_ALL;
}

bool LLPipeline::fsIsStaticShadowBatch(const LLDrawInfo* params) const
{
    if (!params->mModelMatrix || params->mAvatar.notNull() || params->mSkinInfo.notNull())
    {
        return false;
    }
    for (const LLMatrix4* mat : mFSShadowStaticMatrices)
    {
        if (mat == params->mModelMatrix)
        {
            return true;
        }
    }
    return false;
}

// FSPerfShadowCacheScroll: whether a static batch's box reaches the strip being drawn. A batch without a box
// (GPU occlusion culling off, or not measured yet) is drawn; the scissor keeps it to the strip either way.
bool LLPipeline::fsShadowBatchInStrip(const LLDrawInfo* params) const
{
    if (!mFSShadowStripActive || !params->mFSHasBounds || !params->mModelMatrix)
    {
        return true;
    }
    const glm::mat4 clip = mFSShadowStripClip * glm::make_mat4((const F32*)params->mModelMatrix->mMatrix);
    const LLVector4a& lo = params->mFSBounds[0];
    const LLVector4a& hi = params->mFSBounds[1];
    glm::vec2 mn(FLT_MAX, FLT_MAX);
    glm::vec2 mx(-FLT_MAX, -FLT_MAX);
    for (U32 c = 0; c < 8; ++c)
    {
        const glm::vec4 p = clip * glm::vec4((c & 1) ? hi[0] : lo[0], (c & 2) ? hi[1] : lo[1], (c & 4) ? hi[2] : lo[2], 1.f);
        mn = glm::min(mn, glm::vec2(p.x, p.y));     // orthographic: w is 1
        mx = glm::max(mx, glm::vec2(p.x, p.y));
    }
    return mx.x >= mFSShadowStripNDC.x && mn.x <= mFSShadowStripNDC.z && mx.y >= mFSShadowStripNDC.y && mn.y <= mFSShadowStripNDC.w;
}

bool LLPipeline::fsShadowPoolAllowed(U32 pool_type) const
{
    switch (mFSShadowCasterFilter)
    {
        case FS_SHADOW_STATIC:  return pool_type == LLDrawPool::POOL_TERRAIN;
        case FS_SHADOW_DYNAMIC: return pool_type != LLDrawPool::POOL_TERRAIN;
        default:                return true;
    }
}

// no_depth_change: a group rebuild that moved no vertex (FSPerfShadowStaticCacheStable), see llspatialpartition.cpp
void LLPipeline::fsNoteShadowStaticChange(const LLVector4a* extents, bool no_depth_change, F32 caster_size, bool lod_only)
{
    if ((!mFSShadowCacheInUse && !mFSSpotCacheInUse && !mFSPointShadowCacheInUse) || !extents)
    {
        return;
    }
    if (mFSShadowDirty.size() >= 8192)
    {
        mFSShadowDirtyAll = true;
        return;
    }
    mFSShadowDirty.push_back(extents[0]);
    mFSShadowDirty.push_back(extents[1]);
    mFSShadowDirtyChurn.resize(mFSShadowDirty.size() / 2 - 1, 0); // one per pair
    mFSShadowDirtyChurn.push_back(no_depth_change ? 1 : 0);
    // FSRenderMovingShadowCache, one per pair as well
    mFSShadowDirtySize.resize(mFSShadowDirty.size() / 2 - 1, FLT_MAX);
    mFSShadowDirtySize.push_back(caster_size);
    mFSShadowDirtyLOD.resize(mFSShadowDirty.size() / 2 - 1, 0);
    mFSShadowDirtyLOD.push_back(lod_only ? 1 : 0);
    FSShadowCacheOffenders::pushEntry(mFSShadowDirty.size() / 2 - 1); // who it was about, one per pair as well
}

// Called from renderShadow once the cascade's render map is sorted and its matrices are loaded, with the
// cascade target bound and cleared. Either copies the cached static depth in, or draws the static casters
// and keeps a copy of them; then leaves only the dynamic casters for the rest of renderShadow.
void LLPipeline::fsShadowCacheRenderStatic(LLCamera& shadow_cam, const U32* types, U32 type_count)
{
    if (mFSShadowCacheCascade < 0)
    {
        return;
    }
    LL_PROFILE_ZONE_SCOPED_CATEGORY_PIPELINE;
    LL_PROFILE_GPU_ZONE("shadow static cache");

    const S32 cascade = mFSShadowCacheCascade;
    FSShadowCache& cache = mFSShadowCache[cascade - 2];
    LLRenderTarget& shadow = mRT->shadow[cascade];

    // hash of the static casters of this update, order independent
    auto mix = [](U64 x) -> U64
    {
        x += 0x9e3779b97f4a7c15ULL;
        x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
        x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
        return x ^ (x >> 31);
    };
    // While the cascade moves (camera moving), the cached depth can't match and storing it is wasted:
    // no hash and no copy into the cache until the projection holds still for an update.
    // FSRenderMovingShadowCache: stored while moving too. The far cascades are held between updates and their
    // windows and depth ranges stay put while moving, so the next update mostly matches. Only with
    // FSPerfShadowStaticCacheStable: without it the window is placed again whenever the slice's centre crosses
    // a texel, so a map stored while moving never matched and its depth copy was wasted.
    const bool fs_moving_cache = FSMoving::shadowCacheEnabled() && FSMoving::moving() && fs_shadow_cache_stable();
    const bool keep = cache.mMatch || cache.mStill || fs_moving_cache || cache.mScroll; // FSPerfShadowCacheScroll: stored again
    // FSPerfShadowStaticCacheStable: by the index count per region matrix, which a rebuild that only
    // re-batches the same triangles (new draw infos and buffers) leaves as it was
    const bool stable = fs_shadow_cache_stable();
    U64 hash = 0;
    U64 items = 0;
    U64 indices = 0; // FSPerfShadowBatchStats
    for (U32 t = 0; keep && t < type_count; ++t)
    {
        for (LLCullResult::drawinfo_iterator i = beginRenderMap(types[t]), end = endRenderMap(types[t]); i != end; ++i)
        {
            const LLDrawInfo* params = *i;
            if (params && params->mCount && params->mVertexBuffer.notNull() && fsIsStaticShadowBatch(params))
            {
                if (stable)
                {
                    hash += mix((U64)(uintptr_t)params->mModelMatrix) * (U64)params->mCount;
                }
                else
                {
                    hash += mix((U64)(uintptr_t)params ^ mix((U64)(uintptr_t)params->mVertexBuffer.get()) ^
                                mix(((U64)params->mOffset << 32) | params->mCount) ^
                                mix(((U64)params->mStart << 16) | params->mEnd) ^ mix((U64)(uintptr_t)params->mModelMatrix));
                    ++items;
                }
                indices += params->mCount;
            }
        }
    }
    // FSPerfShadowStaticCacheGLTF: the static opaque GLTF casters too; a double sided one hashes apart, since a
    // material switching it changes the depth without moving a vertex
    const bool gltf_static = fs_shadow_cache_gltf();
    for (LLCullResult::drawinfo_iterator i = beginRenderMap(LLRenderPass::PASS_GLTF_PBR), end = endRenderMap(LLRenderPass::PASS_GLTF_PBR);
         keep && gltf_static && i != end; ++i)
    {
        const LLDrawInfo* params = *i;
        if (params && params->mCount && params->mVertexBuffer.notNull() && fsIsStaticShadowBatch(params))
        {
            const U64 two_sided = (params->mGLTFMaterial.notNull() && params->mGLTFMaterial->mDoubleSided) ? 0x5bd1e995ULL : 0ULL;
            if (stable)
            {
                hash += mix((U64)(uintptr_t)params->mModelMatrix ^ two_sided ^ 0x2545f4914f6cdd1dULL) * (U64)params->mCount;
            }
            else
            {
                hash += mix((U64)(uintptr_t)params ^ mix((U64)(uintptr_t)params->mVertexBuffer.get()) ^
                            mix(((U64)params->mOffset << 32) | params->mCount) ^ mix(two_sided) ^
                            mix(((U64)params->mStart << 16) | params->mEnd) ^ mix((U64)(uintptr_t)params->mModelMatrix));
                ++items;
            }
            indices += params->mCount;
        }
    }
    if (keep && hasRenderType(LLDrawPool::POOL_TERRAIN))
    {
        for (LLDrawPool* poolp : mPools)
        {
            if (poolp->getType() != LLDrawPool::POOL_TERRAIN || !poolp->isFacePool())
            {
                continue;
            }
            for (LLFace* face : ((LLFacePool*)poolp)->mDrawFace)
            {
                if (face)
                {
                    hash += mix((U64)(uintptr_t)face ^ mix((U64)(uintptr_t)face->getVertexBuffer()) ^
                                mix(((U64)(U32)face->getIndicesStart() << 32) | face->getIndicesCount()));
                    ++items;
                    indices += face->getIndicesCount();
                }
            }
        }
    }
    for (const LLMatrix4* mat : mFSShadowStaticMatrices)
    {
        if (!keep)
        {
            break;
        }
        U32 tx = 0;
        U32 ty = 0;
        memcpy(&tx, &mat->mMatrix[3][0], sizeof(tx));
        memcpy(&ty, &mat->mMatrix[3][1], sizeof(ty));
        hash += mix((U64)(uintptr_t)mat ^ mix(((U64)tx << 32) | ty));
    }
    hash = mix(hash ^ mix(items));

    static LLCachedControl<bool> batch_stats(gSavedSettings, "FSPerfShadowBatchStats", false);
    static U32 hits = 0;
    static U32 misses = 0;
    static LLFrameTimer stats_timer;
    static U32 miss_reasons[FS_SC_MISS_COUNT] = {}; // why it was re-rendered
    static U32 not_kept = 0;                        // and how often it then couldn't be stored
    static U32 scrolls = 0;                         // FSPerfShadowCacheScroll: shifted, with only the strips drawn
    static U64 scroll_texels = 0;                   // and the strips' area

    const S32 width = (S32)shadow.getWidth();
    const S32 height = (S32)shadow.getHeight();
    static U32 partials = 0;                        // FSPerfShadowCachePartial: reused with a rectangle drawn again
    static U64 partial_texels = 0;
    const U32 cache_idx = (U32)(cascade - 2);
    const bool dirty_set = sFSDirtySet[cache_idx];

    // FSPerfShadowCacheScroll / FSPerfShadowCachePartial: the static casters drawn into one rectangle of the cascade
    // (texels x0, y0, x1, y1), with a scissor and only the batches whose box reaches it; clear: its depth cleared first
    // (where the copied cache had something)
    auto draw_static_rect = [&](const S32* r, bool clear) -> U64
    {
        if (r[2] <= r[0] || r[3] <= r[1])
        {
            return 0;
        }
        // a texel of slack around the rectangle for the batch test; the scissor is exact
        mFSShadowStripNDC = glm::vec4((F32)(r[0] - 1) * 2.f / width - 1.f, (F32)(r[1] - 1) * 2.f / height - 1.f,
                                      (F32)(r[2] + 1) * 2.f / width - 1.f, (F32)(r[3] + 1) * 2.f / height - 1.f);
        mFSShadowStripActive = true;
        gGL.flush();
        LLGLEnable scissor(GL_SCISSOR_TEST);
        glScissor(r[0], r[1], r[2] - r[0], r[3] - r[1]);
        if (clear)
        {
            glDepthMask(GL_TRUE);
            glClear(GL_DEPTH_BUFFER_BIT);
        }
        gDeferredShadowProgram.bind(false);
        gGL.getTexUnit(0)->disable();
        if (!fsRenderShadowOpaqueBatches(types, type_count))
        {
            cache.mValid = false;
        }
        if (gltf_static)
        {
            fsRenderShadowGLTFOpaque(); // FSPerfShadowStaticCacheGLTF: the static ones, in the rectangle
        }
        gGL.getTexUnit(0)->enable(LLTexUnit::TT_TEXTURE);
        renderGeomShadow(shadow_cam); // terrain only under FS_SHADOW_STATIC
        gGL.flush();
        mFSShadowStripActive = false;
        return (U64)(r[2] - r[0]) * (U64)(r[3] - r[1]);
    };
    auto begin_static_rects = [&]()
    {
        mFSShadowCasterFilter = FS_SHADOW_STATIC;
        mFSShadowStripClip = cache.mPendingClip;
        gDeferredShadowProgram.bind(false);
        gGL.diffuseColor4f(1, 1, 1, 1);
        gGL.setColorMask(false, false);
    };

    // FSRenderMovingShadowCache: the draw list differs, but by detail changes that wait while moving
    const bool fs_deferred_reuse = cache.mMatch && cache.mHash != hash && cache.mLODDeferred && fs_moving_cache;
    // FSPerfShadowCachePartial: the draw list differs by the changes the dirty rectangle holds
    if ((cache.mMatch && (cache.mHash == hash || dirty_set)) || fs_deferred_reuse)
    {
        shadow.copyContents(cache.mTarget, 0, 0, width, height, 0, 0, width, height, GL_DEPTH_BUFFER_BIT, GL_NEAREST);
        if (dirty_set)
        {
            const S32* r = sFSDirtyRect[cache_idx];
            begin_static_rects();
            partial_texels += draw_static_rect(r, true);
            if (cache.mValid)
            {
                cache.mTarget.copyContents(shadow, r[0], r[1], r[2], r[3], r[0], r[1], r[2], r[3], GL_DEPTH_BUFFER_BIT, GL_NEAREST);
                cache.mHash = hash;
                cache.mItems = indices;
            }
            sFSDirtySet[cache_idx] = false;
            ++partials;
        }
        else
        {
            ++hits;
        }
        FSMoving::stats().mCacheDeferredReuse += fs_deferred_reuse ? 1 : 0;
    }
    else if (cache.mScroll)
    {
        // FSPerfShadowCacheScroll: the overlap from the cache, shifted (new texel x holds stored texel x + dx);
        // the cascade target was cleared, so the uncovered strips are empty until drawn below
        const S32 dx = cache.mScrollX;
        const S32 dy = cache.mScrollY;
        const S32 src_x0 = llmax(dx, 0), src_x1 = width + llmin(dx, 0);
        const S32 src_y0 = llmax(dy, 0), src_y1 = height + llmin(dy, 0);
        shadow.copyContents(cache.mTarget, src_x0, src_y0, src_x1, src_y1, src_x0 - dx, src_y0 - dy, src_x1 - dx, src_y1 - dy,
                            GL_DEPTH_BUFFER_BIT, GL_NEAREST);

        // the strips: a full height column where x was uncovered, then the rest of the rows where y was
        S32 strips[3][4];
        U32 strip_count = 0;
        if (dx != 0)
        {
            const S32 x0 = dx > 0 ? width - dx : 0;
            strips[strip_count][0] = x0;
            strips[strip_count][1] = 0;
            strips[strip_count][2] = x0 + abs(dx);
            strips[strip_count][3] = height;
            ++strip_count;
        }
        if (dy != 0)
        {
            const S32 y0 = dy > 0 ? height - dy : 0;
            strips[strip_count][0] = dx > 0 ? 0 : -dx;
            strips[strip_count][1] = y0;
            strips[strip_count][2] = dx > 0 ? width - dx : width;
            strips[strip_count][3] = y0 + abs(dy);
            ++strip_count;
        }

        begin_static_rects();
        for (U32 s = 0; s < strip_count; ++s)
        {
            scroll_texels += draw_static_rect(strips[s], false);
        }
        // FSPerfShadowCachePartial: a dirty rectangle of the stored map, moved by the shift, cleared and drawn again
        if (dirty_set)
        {
            const S32* d = sFSDirtyRect[cache_idx];
            S32 r[4] = { llclamp(d[0] - dx, 0, width), llclamp(d[1] - dy, 0, height),
                         llclamp(d[2] - dx, 0, width), llclamp(d[3] - dy, 0, height) };
            partial_texels += draw_static_rect(r, true);
            sFSDirtySet[cache_idx] = false;
            ++partials;
        }
        mFSShadowStripActive = false;

        cache.mTarget.copyContents(shadow, 0, 0, width, height, 0, 0, width, height, GL_DEPTH_BUFFER_BIT, GL_NEAREST);
        cache.mClip = cache.mPendingClip;
        cache.mHash = hash;
        cache.mItems = indices;
        cache.mChanges = 0;
        cache.mStoredWindowX = cache.mWindowX;
        cache.mStoredWindowY = cache.mWindowY;
        cache.mStoredWindowSet = cache.mValid;
        ++scrolls;
    }
    else
    {
        // FSPerfShadowBatchStats: the first of these that applies
        U32 reason = FS_SC_MISS_VIEW;
        if (!cache.mValid)
        {
            reason = cache.mInvalidReason;
        }
        else if (cache.mTex != shadow.getDepth())
        {
            reason = FS_SC_MISS_TEXTURE;
        }
        else if (!cache.mMatch)
        {
            reason = (cache.mChanges & FS_SC_SUN) ? FS_SC_MISS_SUN :
                     (cache.mChanges & FS_SC_DEPTH) ? FS_SC_MISS_DEPTH :
                     (cache.mChanges & FS_SC_WINDOW) ? FS_SC_MISS_WINDOW : FS_SC_MISS_VIEW;
        }
        else
        {
            reason = cache.mItems != indices ? FS_SC_MISS_LIST_SIZE : FS_SC_MISS_LIST_SAME_SIZE;
        }
        ++miss_reasons[llmin(reason, (U32)FS_SC_MISS_COUNT - 1)];
        not_kept += keep ? 0 : 1;
        sFSDirtySet[cache_idx] = false; // FSPerfShadowCachePartial: drawn whole

        mFSShadowCasterFilter = FS_SHADOW_STATIC;

        gDeferredShadowProgram.bind(false);
        gGL.diffuseColor4f(1, 1, 1, 1);
        gGL.setColorMask(false, false);
        gGL.getTexUnit(0)->disable();
        if (!fsRenderShadowOpaqueBatches(types, type_count))
        {   // can't happen with the filter set, but keep the cache honest if it does
            cache.mValid = false;
        }
        if (gltf_static)
        {
            fsRenderShadowGLTFOpaque(); // FSPerfShadowStaticCacheGLTF: the static ones
        }
        gGL.getTexUnit(0)->enable(LLTexUnit::TT_TEXTURE);

        renderGeomShadow(shadow_cam); // terrain only under FS_SHADOW_STATIC

        if (keep)
        {
            cache.mTarget.copyContents(shadow, 0, 0, width, height, 0, 0, width, height, GL_DEPTH_BUFFER_BIT, GL_NEAREST);
            cache.mClip = cache.mPendingClip;
            cache.mHash = hash;
            cache.mTex = shadow.getDepth();
            cache.mValid = true;
            cache.mItems = indices;                 // FSPerfShadowBatchStats
            cache.mStoredWindowX = cache.mWindowX;  // FSPerfShadowCacheScroll
            cache.mStoredWindowY = cache.mWindowY;
            cache.mStoredWindowSet = cache.mWindowSet;
            cache.mChanges = 0;
            cache.mInvalidReason = FS_SC_MISS_NEW;
            // FSRenderMovingShadowCache: what it was drawn with; it now holds the deferred changes
            cache.mMinCasterSize = sFSCascadeMinCaster[cascade];
            cache.mLODDeferred = false;
            const U32 cache_index = (U32)(cascade - 2);
            sFSDeferredShadowDirty.erase(std::remove_if(sFSDeferredShadowDirty.begin(), sFSDeferredShadowDirty.end(),
                                                        [cache_index](const FSDeferredShadowDirty& dirty) { return dirty.mCache == cache_index; }),
                                         sFSDeferredShadowDirty.end());
            FSMoving::stats().mCacheStoredMoving += (cache.mMatch || cache.mStill) ? 0 : 1;
        }
        ++misses;
    }

    gGL.loadMatrix(gGLModelView);
    gGLLastMatrix = NULL;
    mFSShadowCasterFilter = FS_SHADOW_DYNAMIC;

    if (batch_stats && stats_timer.getElapsedTimeF32() >= 10.f)
    {
        std::string why;
        for (U32 r = 0; r < FS_SC_MISS_COUNT; ++r)
        {
            if (miss_reasons[r])
            {
                why += llformat("%s%s %u", why.empty() ? "" : ", ", FS_SC_MISS_NAMES[r], miss_reasons[r]);
            }
            miss_reasons[r] = 0;
        }
        if (misses)
        {
            why = llformat("; re-rendered because: %s; %u of them not stored, the projection moved since the last update", why.c_str(), not_kept);
        }
        LL_INFOS("FSShadowBatches") << "Static shadow cache: " << hits << " reused, " << partials << " reused with a changed area drawn again ("
                                    << (partial_texels >> 10) << "K texels, " << sFSPartialNoted << " changes), " << scrolls << " scrolled (strips "
                                    << (scroll_texels >> 10) << "K texels), " << misses << " re-rendered far cascade updates"
                                    << why << " (stable windows " << (stable ? "on" : "off") << ")" << LL_ENDL;
        scrolls = 0;
        scroll_texels = 0;
        partials = 0;
        partial_texels = 0;
        sFSPartialNoted = 0;
        not_kept = 0;
        hits = 0;
        misses = 0;
        stats_timer.reset();
    }
}
// </FS:Trish>

// <FS:Trish> FSPerfShadowPointCloudFromCull
// The camera cull that runs just before generateSunShadow already holds every non-empty group in view.
// getVisibleExtents only wants the visible receivers (casters out of view are handled by the shadow
// near plane, not by the point cloud), so keep the agent space object bounds of those groups once and
// test them against each cascade frustum the same way LLOctreeCullVisExtents does.
// Bridge-internal groups are skipped: their bounds are bridge local, and the bridge drawable itself is
// in the region's bridge partition with agent space bounds.
void LLPipeline::gatherShadowReceiverBounds()
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_PIPELINE;
    mShadowReceiverBounds.clear();

    auto add_groups = [this](LLCullResult::sg_iterator begin, LLCullResult::sg_iterator end)
    {
        for (LLCullResult::sg_iterator i = begin; i != end; ++i)
        {
            LLSpatialGroup* group = *i;
            if (!group || group->isDead() || group->isEmpty())
            {
                continue;
            }
            LLSpatialPartition* part = group->getSpatialPartition();
            if (!part || part->isBridge() || !hasRenderType(part->mDrawableType))
            {
                continue;
            }
            const LLVector4a* bounds = group->getObjectBounds();
            const LLVector4a* exts = group->getObjectExtents();
            mShadowReceiverBounds.push_back(bounds[0]);
            mShadowReceiverBounds.push_back(bounds[1]);
            mShadowReceiverBounds.push_back(exts[0]);
            mShadowReceiverBounds.push_back(exts[1]);
        }
    };

    add_groups(sCull->beginVisibleGroups(), sCull->endVisibleGroups());
    add_groups(sCull->beginDrawableGroups(), sCull->endDrawableGroups());
}

// Same contract as getVisibleExtents: returns true when nothing is in the frustum
bool LLPipeline::getCulledVisibleExtents(LLCamera& camera, LLVector3& min, LLVector3& max)
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_PIPELINE;
    const F32 X = 65536.f;
    LLVector4a mina;
    LLVector4a maxa;
    mina.splat(X);
    maxa.splat(-X);

    bool empty = true;
    for (size_t i = 0; i + 3 < mShadowReceiverBounds.size(); i += 4)
    {
        if (camera.AABBInFrustum(mShadowReceiverBounds[i], mShadowReceiverBounds[i + 1]) > 0)
        {
            empty = false;
            update_min_max(mina, maxa, mShadowReceiverBounds[i + 2]);
            update_min_max(mina, maxa, mShadowReceiverBounds[i + 3]);
        }
    }

    min.set(mina.getF32ptr());
    max.set(maxa.getF32ptr());
    return empty;
}
// </FS:Trish>

bool LLPipeline::getVisiblePointCloud(LLCamera& camera, LLVector3& min, LLVector3& max, std::vector<LLVector3>& fp, LLVector3 light_dir)
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_PIPELINE;
    //get point cloud of intersection of frust and min, max

    // <FS:Trish> Use the receiver bounds gathered from the camera cull instead of walking every octree again
    //if (getVisibleExtents(camera, min, max))
    if (mUseShadowReceiverBounds ? getCulledVisibleExtents(camera, min, max) : getVisibleExtents(camera, min, max))
    // </FS:Trish>
    {
        return false;
    }

    //get set of planes on bounding box
    LLPlane bp[] = {
        LLPlane(min, LLVector3(-1,0,0)),
        LLPlane(min, LLVector3(0,-1,0)),
        LLPlane(min, LLVector3(0,0,-1)),
        LLPlane(max, LLVector3(1,0,0)),
        LLPlane(max, LLVector3(0,1,0)),
        LLPlane(max, LLVector3(0,0,1))};

    //potential points
    // <FS:Trish> reused, this runs for every cascade every frame
    //std::vector<LLVector3> pp;
    static thread_local std::vector<LLVector3> pp;
    pp.clear();
    // </FS:Trish>

    //add corners of AABB
    pp.push_back(LLVector3(min.mV[0], min.mV[1], min.mV[2]));
    pp.push_back(LLVector3(max.mV[0], min.mV[1], min.mV[2]));
    pp.push_back(LLVector3(min.mV[0], max.mV[1], min.mV[2]));
    pp.push_back(LLVector3(max.mV[0], max.mV[1], min.mV[2]));
    pp.push_back(LLVector3(min.mV[0], min.mV[1], max.mV[2]));
    pp.push_back(LLVector3(max.mV[0], min.mV[1], max.mV[2]));
    pp.push_back(LLVector3(min.mV[0], max.mV[1], max.mV[2]));
    pp.push_back(LLVector3(max.mV[0], max.mV[1], max.mV[2]));

    //add corners of camera frustum
    for (U32 i = 0; i < LLCamera::AGENT_FRUSTRUM_NUM; i++)
    {
        pp.push_back(camera.mAgentFrustum[i]);
    }


    //bounding box line segments
    U32 bs[] =
            {
        0,1,
        1,3,
        3,2,
        2,0,

        4,5,
        5,7,
        7,6,
        6,4,

        0,4,
        1,5,
        3,7,
        2,6
    };

    for (U32 i = 0; i < 12; i++)
    { //for each line segment in bounding box
        for (U32 j = 0; j < LLCamera::AGENT_PLANE_NO_USER_CLIP_NUM; j++)
        { //for each plane in camera frustum
            const LLPlane& cp = camera.getAgentPlane(j);
            const LLVector3& v1 = pp[bs[i*2+0]];
            const LLVector3& v2 = pp[bs[i*2+1]];
            LLVector3 n;
            cp.getVector3(n);

            LLVector3 line = v1-v2;

            F32 d1 = line*n;
            F32 d2 = -cp.dist(v2);

            F32 t = d2/d1;

            if (t > 0.f && t < 1.f)
            {
                LLVector3 intersect = v2+line*t;
                pp.push_back(intersect);
            }
        }
    }

    //camera frustum line segments
    const U32 fs[] =
    {
        0,1,
        1,2,
        2,3,
        3,0,

        4,5,
        5,6,
        6,7,
        7,4,

        0,4,
        1,5,
        2,6,
        3,7
    };

    for (U32 i = 0; i < 12; i++)
    {
        for (U32 j = 0; j < 6; ++j)
        {
            const LLVector3& v1 = pp[fs[i*2+0]+8];
            const LLVector3& v2 = pp[fs[i*2+1]+8];
            const LLPlane& cp = bp[j];
            LLVector3 n;
            cp.getVector3(n);

            LLVector3 line = v1-v2;

            F32 d1 = line*n;
            F32 d2 = -cp.dist(v2);

            F32 t = d2/d1;

            if (t > 0.f && t < 1.f)
            {
                LLVector3 intersect = v2+line*t;
                pp.push_back(intersect);
            }
        }
    }

    LLVector3 ext[] = { min-LLVector3(0.05f,0.05f,0.05f),
        max+LLVector3(0.05f,0.05f,0.05f) };

    for (U32 i = 0; i < pp.size(); ++i)
    {
        bool found = true;

        const F32* p = pp[i].mV;

        for (U32 j = 0; j < 3; ++j)
        {
            if (p[j] < ext[0].mV[j] ||
                p[j] > ext[1].mV[j])
            {
                found = false;
                break;
            }
        }

        for (U32 j = 0; j < LLCamera::AGENT_PLANE_NO_USER_CLIP_NUM; ++j)
        {
            const LLPlane& cp = camera.getAgentPlane(j);
            F32 dist = cp.dist(pp[i]);
            if (dist > 0.05f) //point is above some plane, not contained
            {
                found = false;
                break;
            }
        }

        if (found)
        {
            fp.push_back(pp[i]);
        }
    }

    if (fp.empty())
    {
        return false;
    }

    return true;
}

void LLPipeline::renderHighlight(const LLViewerObject* obj, F32 fade)
{
    if (obj && obj->getVolume())
    {
        for (LLViewerObject::child_list_t::const_iterator iter = obj->getChildren().begin(); iter != obj->getChildren().end(); ++iter)
        {
            renderHighlight(*iter, fade);
        }

        LLDrawable* drawable = obj->mDrawable;
        if (drawable)
        {
            for (S32 i = 0; i < drawable->getNumFaces(); ++i)
            {
                LLFace* face = drawable->getFace(i);
                if (face)
                {
                    face->renderSelected(LLViewerTexture::sNullImagep, LLColor4(1,1,1,fade));
                }
            }
        }
    }
}
