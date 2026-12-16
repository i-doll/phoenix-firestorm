/**
 * @file pipeline_ssr.cpp
 * @brief Rendering pipeline: screen-space reflections and Hi-Z. Split from pipeline.cpp (2026-12-03, render-architecture), code moved unchanged.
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
#include "fsrender/core/fsrenderlifecycle.h"  // <FS:Trish/> FSRenderTemporalFilter
#include "fsrender/core/fstemporalfilter.h"
#include "fsrender/lighting/fssnowpass.h" // <FS:Trish/> Weather: the puddles' layer before the trace

// <FS:Trish> FSRenderTemporalFilter: the SSR buffer's level 0 history (filterSSRBuffer)
namespace
{
    FSTemporalFilter sFSSSRTemporal("SSR");
    FSRenderLifecycle::Registration sFSSSRTemporalLife("FSTemporalFilterSSR", &FSTemporalFilter::unloadProgram,
                                                       []() { sFSSSRTemporal.release(); });
}
// </FS:Trish>

// ---- pipeline.cpp lines 10855-11530 (from LLPipeline::fsStageScreenSpaceReflections) ----

// <FS:Trish> The colour and depth the next frame's screen-space reflections read, taken before the
// post-water alpha pass. The finished scene copied at the end of the frame had the glass and other
// alpha blended into its colour, but not into its depth, which alpha mostly doesn't write: where
// glass covered a wall, a ray hitting the wall read the glass and the reflection it showed last frame.
// Reflections showed displaced copies of what lies behind glass and of earlier reflections, shifting
// with the camera. Transparent surfaces aren't reflected now, as they weren't correctly before; water
// and everything opaque are. Neither are the sun rays, volumetrics, dust and bloom added later, nor
// the HUD; probe and mirror captures don't stage (renderGeomPostDeferred).
void LLPipeline::fsStageScreenSpaceReflections()
{
    if (!RenderScreenSpaceReflections || !mSceneMap.isComplete())
    {
        return;
    }
    LLRenderTarget& src = mRT->screen;
    const U32 w = src.getWidth();
    const U32 h = src.getHeight();
    // Allocated as the scene map is (its colour format, depth, both mip chains), so that at the end of the frame the
    // two swap instead of this being copied a second time (copyScreenSpaceReflections). The scene map stays the one
    // read meanwhile: the alpha pass after this still reflects last frame's.
    const bool same_as_scene = mSceneMap.getWidth() == w && mSceneMap.getHeight() == h;
    const U32 format = same_as_scene ? mSceneMap.getFSInternalFormat(0) : (U32)GL_RGBA16F;
    if (!mFSSSRStage.isComplete() || mFSSSRStage.getWidth() != w || mFSSSRStage.getHeight() != h ||
        mFSSSRStage.getFSInternalFormat(0) != format ||
        (same_as_scene && (mFSSSRStage.getMipLevels() != mSceneMap.getMipLevels() ||
                           mFSSSRStage.getFSDepthFormat() != mSceneMap.getFSDepthFormat())))
    {
        mFSSSRStage.release();
        if (!mFSSSRStage.allocate(w, h, format, true, LLTexUnit::TT_TEXTURE, LLTexUnit::TMG_AUTO))
        {
            mFSSSRStage.release();
            return;
        }
    }
    LL_PROFILE_GPU_ZONE("ssr stage");
    LLGLDepthTest depth(GL_TRUE, GL_TRUE, GL_ALWAYS);
    mFSSSRStage.copyContents(src, 0, 0, w, h, 0, 0, w, h, GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT, GL_NEAREST);
    mFSSSRStageFrame = LLFrameTimer::getFrameCount();
}
// </FS:Trish>

void LLPipeline::copyScreenSpaceReflections(LLRenderTarget* src, LLRenderTarget* dst)
{
    // <FS:Trish> GCP copies the finished frame here, after the alpha pass. Its colour has the glass
    // and other alpha blended in (and their own screen-space reflections), its depth doesn't: a ray
    // hitting a wall behind glass read the glass and what it showed last frame, and reflections
    // showed displaced copies of what lies behind glass and of earlier reflections. Only the scene
    // staged before the post-water alpha this frame (fsStageScreenSpaceReflections) is copied, colour
    // and depth together; without one this frame the last copy stays. Blitted: this viewer has no
    // copy-depth program (gCopyDepthProgram).
    //if (RenderScreenSpaceReflections && !gCubeSnapshot)
    //{
    //    LL_PROFILE_GPU_ZONE("ssr copy");
    //    LLGLDepthTest depth(GL_TRUE, GL_TRUE, GL_ALWAYS);
    //
    //    LLRenderTarget& depth_src = mRT->deferredScreen;
    //
    //    dst->bindTarget();
    //    dst->clear();
    //    gCopyDepthProgram.bind();
    //
    //    S32 diff_map = gCopyDepthProgram.getTextureChannel(LLShaderMgr::DIFFUSE_MAP);
    //    S32 depth_map = gCopyDepthProgram.getTextureChannel(LLShaderMgr::DEFERRED_DEPTH);
    //
    //    gGL.getTexUnit(diff_map)->bind(src);
    //    gGL.getTexUnit(depth_map)->bind(&depth_src, true);
    //
    //    mScreenTriangleVB->setBuffer();
    //    mScreenTriangleVB->drawArrays(LLRender::TRIANGLES, 0, 3);
    //
    //    dst->flush();
    //}
    if (!RenderScreenSpaceReflections || gCubeSnapshot || !dst || !dst->isComplete())
    {
        return;
    }
    if (mFSSSRStageFrame != LLFrameTimer::getFrameCount() || !mFSSSRStage.isComplete() ||
        mFSSSRStage.getWidth() != dst->getWidth() || mFSSSRStage.getHeight() != dst->getHeight())
    {
        return;
    }
    src = &mFSSSRStage;

    LL_PROFILE_GPU_ZONE("ssr copy");
    // The stage is allocated as the scene map is, so the two swap: what was staged becomes the scene map and the old
    // scene map is the next frame's stage, which that frame's staging overwrites whole before anything reads it.
    // That saves a full screen colour and depth copy. Copied as before when they don't match (a resize or a format
    // change between the staging and now).
    if (dst->fsSwapWithDepth(*src))
    {
        mFSSSRStageFrame = 0;   // the stage now holds the old scene map: a second call this frame mustn't swap it back
    }
    else
    {
        LLGLDepthTest depth(GL_TRUE, GL_TRUE, GL_ALWAYS);
        dst->copyContents(*src, 0, 0, src->getWidth(), src->getHeight(), 0, 0, dst->getWidth(), dst->getHeight(),
                          GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT, GL_NEAREST);
    }
    if (dst == &mSceneMap)
    {
        mFSSceneMapFrame = LLFrameTimer::getFrameCount();
    }
    // The colour mips, as the care package's flush of the scene map makes them (TMG_AUTO)
    dst->bindTexture(0, 0, LLTexUnit::TFO_TRILINEAR);
    glGenerateMipmap(GL_TEXTURE_2D);
    gGL.getTexUnit(0)->unbind(LLTexUnit::TT_TEXTURE);
    // </FS:Trish>
}

// <FS:Trish> GCP: screen-space reflections, from the graphics care package
// (geenz/26.3-gcp, pipeline.cpp). Run before renderDeferredLighting (llviewerdisplay.cpp).

// The passes below that draw into single mip levels bind framebuffers directly, outside the
// render target stack: the framebuffer and viewport of the target bound before them, none or one
// <FS:Trish> The hand-made SSR mip chain can be used: a target for every level, each still complete. A target the
// render thread found failed after its allocation reports itself incomplete (LLRenderTarget::isComplete), so a
// chain with one is left alone and the buffer's flush makes the mips instead.
static bool fs_ssr_mip_chain_ready(const LLRenderTarget& buffer, const std::vector<LLRenderTarget>& temps)
{
    if (buffer.getMipLevels() <= 1 || temps.size() + 1 < buffer.getMipLevels())
    {
        return false;
    }
    for (const LLRenderTarget& temp : temps)
    {
        if (!temp.isComplete())
        {
            return false;
        }
    }
    return true;
}
// </FS:Trish>

static void fsRestoreBoundTarget()
{
    glBindFramebuffer(GL_FRAMEBUFFER, LLRenderTarget::sCurFBO);
    if (LLRenderTarget::sCurFBO)
    {
        glViewport(0, 0, LLRenderTarget::sCurResX, LLRenderTarget::sCurResY);
    }
    else
    {
        glViewport(gGLViewport[0], gGLViewport[1], gGLViewport[2], gGLViewport[3]);
    }
}

// <FS:Trish> SSR buffer mips. The buffer generated its whole mip chain on every flush (the trace and the water
// pass), and filterSSRBuffer then wrote over every level it reads with the Gaussian blur: two full chains a
// frame thrown away. A flush now skips the generation when the blur will run this frame, once the chain exists
// for this allocation (the mip storage is only made by a generation). Otherwise it generates as before.
namespace
{
    U32 sFSSSRMipTex = 0;   // the texture and size the chain was last generated for
    U32 sFSSSRMipW = 0;
    U32 sFSSSRMipH = 0;

    void fs_flush_ssr_buffer(LLRenderTarget& rt, bool blur_will_run)
    {
        const U32 tex = rt.getTexture();
        const bool have_chain = tex && tex == sFSSSRMipTex && rt.getWidth() == sFSSSRMipW && rt.getHeight() == sFSSSRMipH;
        const bool skip = blur_will_run && have_chain;
        if (skip)
        {
            rt.setGenerateMipMaps(LLTexUnit::TMG_MANUAL);
        }
        rt.flush();
        if (skip)
        {
            rt.setGenerateMipMaps(LLTexUnit::TMG_AUTO);
        }
        sFSSSRMipTex = tex;
        sFSSSRMipW = rt.getWidth();
        sFSSSRMipH = rt.getHeight();
    }
}
// </FS:Trish>

void LLPipeline::renderSSRTrace()
{
    if (!RenderScreenSpaceReflections || gCubeSnapshot) return;
    if (!sReflectionProbesEnabled) return; // nothing reads it without the probes (bindReflectionProbes)
    if (!gScreenSpaceReflTraceProgram.isComplete()) return;
    if (!mSSRBuffer.isComplete()) return;

    FSSnowPass::instance().renderBeforeSSR(mScreenTriangleVB); // <FS:Trish/> Weather: the puddles' layer, for the trace to read

    LL_PROFILE_GPU_ZONE("SSR trace");

    gGL.setColorMask(true, true);
    mSSRBuffer.bindTarget();
    // <FS:Trish> The full screen trace below writes every pixel (screenSpaceReflTraceF: no discard, a colour on
    // every path, blending off), so clearing the colour first was a full buffer write for nothing
    //mSSRBuffer.clear(GL_COLOR_BUFFER_BIT);
    // </FS:Trish>

    LLGLDepthTest depth(GL_FALSE, GL_FALSE);
    LLGLDisable blend(GL_BLEND);

    bindDeferredShader(gScreenSpaceReflTraceProgram);
    fs_bind_light_snow(gScreenSpaceReflTraceProgram); // <FS:Trish/> Weather: puddles trace along the layer's normal and roughness

    mScreenTriangleVB->setBuffer();
    mScreenTriangleVB->drawArrays(LLRender::TRIANGLES, 0, 3);

    unbindDeferredShader(gScreenSpaceReflTraceProgram);
    // <FS:Trish> no mip chain when filterSSRBuffer will write it (see fs_flush_ssr_buffer)
    //mSSRBuffer.flush();
    fs_flush_ssr_buffer(mSSRBuffer, gGaussianProgram.isComplete() && fs_ssr_mip_chain_ready(mSSRBuffer, mSSRMipTemp));
    // </FS:Trish>
}

void LLPipeline::renderSSRAlpha()
{
    if (!RenderScreenSpaceReflections || gCubeSnapshot) return;
    if (!sReflectionProbesEnabled) return;
    if (!gSSRAlphaProgram.isComplete()) return;
    if (!mSSRBuffer.isComplete()) return;

    // If the SSR buffer owns its own depth (reduced resolution), blit the
    // deferred depth down so alpha/water passes can depth-test correctly.
    if (mSSRBuffer.getDepth() != 0
        && mSSRBuffer.getDepth() != mRT->deferredScreen.getDepth())
    {
        mSSRBuffer.blitDepthFrom(mRT->deferredScreen);
    }

    LL_PROFILE_GPU_ZONE("SSR alpha");

    gGL.setColorMask(true, true);
    mSSRBuffer.bindTarget();

    // Read-only depth test: discard alpha fragments behind opaque geometry
    LLGLDepthTest depth(GL_TRUE, GL_FALSE, GL_LEQUAL);
    LLGLDisable blend(GL_BLEND);

    // Identity texture transform for legacy materials
    static const F32 sIdentityTransform[8] = { 1.f, 1.f, 0.f, 0.f, 0.f, 0.f, 0.f, 0.f };

    const LLVOAvatar* lastAvatar = nullptr;
    U64 lastMeshId = 0;
    bool skipLastSkin = false;

    for (int pass = 0; pass < 2; ++pass)
    {
        bool rigged = (pass == 1);

        LLGLSLShader* shader = &gSSRAlphaProgram;
        if (rigged && shader->mRiggedVariant)
        {
            shader = shader->mRiggedVariant;
        }

        // Bind shader once per pass, then use fast path for re-syncing
        bindDeferredShader(*shader);
        shader->mCanBindFast = true;

        LLCullResult::sg_iterator begin;
        LLCullResult::sg_iterator end;

        if (rigged)
        {
            begin = beginRiggedAlphaGroups();
            end = endRiggedAlphaGroups();
        }
        else
        {
            begin = beginAlphaGroups();
            end = endAlphaGroups();
        }

        for (LLCullResult::sg_iterator i = begin; i != end; ++i)
        {
            LLSpatialGroup* group = *i;
            if (!group || group->isDead()) continue;
            if (!group->getSpatialPartition()->mRenderByGroup) continue;

            U32 passType = rigged ? LLRenderPass::PASS_ALPHA_RIGGED : LLRenderPass::PASS_ALPHA;
            LLSpatialGroup::drawmap_elem_t& draw_info = group->mDrawMap[passType];

            for (auto k = draw_info.begin(); k != draw_info.end(); ++k)
            {
                LLDrawInfo& params = **k;
                if (params.mAvatar.notNull() != rigged)
                {
                    continue;
                }

                LLRenderPass::applyModelMatrix(params);
                bindDeferredShaderFast(*shader);

                bool tex_setup = false;

                if (params.mGLTFMaterial)
                {
                    // PBR: bind all material textures and uniforms
                    // (diffuseMap, specularMap/ORM, bumpMap, emissiveMap,
                    //  roughnessFactor, texture transforms, etc.)
                    LLGLDisable cull_face(params.mGLTFMaterial->mDoubleSided ? GL_CULL_FACE : 0);
                    params.mGLTFMaterial->bind(params.mTexture);

                    // Handle texture animation (LSL texture anim on PBR objects)
                    if (params.mTextureMatrix)
                    {
                        tex_setup = true;
                        gGL.getTexUnit(0)->activate();
                        gGL.matrixMode(LLRender::MM_TEXTURE);
                        gGL.loadMatrix((GLfloat*)params.mTextureMatrix->mMatrix);
                    }
                }
                else
                {
                    // Legacy: bind diffuse texture for alpha sampling
                    if (params.mTexture.notNull())
                    {
                        shader->bindTexture(LLShaderMgr::DIFFUSE_MAP, params.mTexture);
                    }
                    else
                    {
                        shader->bindTexture(LLShaderMgr::DIFFUSE_MAP, LLViewerFetchedTexture::sWhiteImagep);
                    }

                    // Legacy: bind white for ORM so shader reads roughness=1.0 from green channel,
                    // making final roughness = roughness_factor directly
                    shader->bindTexture(LLShaderMgr::SPECULAR_MAP, LLViewerFetchedTexture::sWhiteImagep);

                    // Legacy glossiness from specular color alpha
                    F32 roughness = 1.0f - params.mSpecColor.mV[3];
                    shader->uniform1f(LLShaderMgr::ROUGHNESS_FACTOR, roughness);

                    // Identity PBR texture transforms for legacy materials
                    shader->uniform4fv(LLShaderMgr::TEXTURE_BASE_COLOR_TRANSFORM, 2, sIdentityTransform);
                    shader->uniform4fv(LLShaderMgr::TEXTURE_METALLIC_ROUGHNESS_TRANSFORM, 2, sIdentityTransform);
                    shader->uniform1f(LLShaderMgr::MINIMUM_ALPHA, -1.0f);

                    // Handle legacy texture matrix (texture animation)
                    if (params.mTextureMatrix)
                    {
                        tex_setup = true;
                        gGL.getTexUnit(0)->activate();
                        gGL.matrixMode(LLRender::MM_TEXTURE);
                        gGL.loadMatrix((GLfloat*)params.mTextureMatrix->mMatrix);
                    }
                }

                if (rigged)
                {
                    LLRenderPass::uploadMatrixPalette(params.mAvatar, params.mSkinInfo,
                        lastAvatar, lastMeshId, skipLastSkin);
                }

                params.mVertexBuffer->setBuffer();
                params.mVertexBuffer->drawRange(LLRender::TRIANGLES,
                    params.mStart, params.mEnd, params.mCount, params.mOffset);

                if (tex_setup)
                {
                    gGL.getTexUnit(0)->activate();
                    gGL.matrixMode(LLRender::MM_TEXTURE);
                    gGL.loadIdentity();
                    gGL.matrixMode(LLRender::MM_MODELVIEW);
                }
            }
        }

        unbindDeferredShader(*shader);
    }

    mSSRBuffer.flush();

    // Reset modelview to camera-only: applyModelMatrix leaves a stale
    // object transform that would corrupt light volume positions in
    // renderDeferredLighting (the point light vertex shader multiplies by
    // modelview_projection_matrix via syncMatrices).
    gGLLastMatrix = NULL;
    gGL.matrixMode(LLRender::MM_MODELVIEW);
    gGL.loadMatrix(gGLModelView);
}

void LLPipeline::renderSSRWater()
{
    FSWaterPPR::releaseIfOff(); // <FS:Trish/> FSRenderWaterPPR: before the early returns, which would keep its images
    if (!RenderScreenSpaceReflections || gCubeSnapshot) return;
    if (!sReflectionProbesEnabled) return;
    if (!gSSRWaterProgram.isComplete()) return;
    if (!mSSRBuffer.isComplete()) return;

    LLDrawPool* pool = findPool(LLDrawPool::POOL_WATER);
    if (!pool) return;
    // <FS:Trish> No water in view: the bind and flush (with a whole mip chain) drew nothing
    if (static_cast<LLFacePool*>(pool)->mDrawFace.empty()) return;
    // </FS:Trish>

    // <FS:Trish> At reduced resolution (RenderScreenSpaceReflectionsResolutionMultiplier < 1) the SSR buffer has
    // a depth buffer of its own. Only renderSSRAlpha copied the scene's depth into it, and that pass isn't run any
    // more, so the water below tested against a depth buffer nothing ever wrote: water behind opaque geometry was
    // written into the SSR buffer (or none at all, depending on what the buffer held). At full resolution the
    // buffer shares the scene's depth and nothing is copied.
    if (mSSRBuffer.getDepth() != 0 && mSSRBuffer.getDepth() != mRT->deferredScreen.getDepth())
    {
        mSSRBuffer.blitDepthFrom(mRT->deferredScreen);
    }
    // </FS:Trish>

    LL_PROFILE_GPU_ZONE("SSR water");

    // <FS:Trish> FSRenderWaterPPR: the projected reflection table from the staged scene (last frame's depth, in
    // last frame's view, where the water's SSR shader works), before the SSR buffer is bound
    {
        const glm::mat4 last_view = get_last_modelview();
        const F32 water_height = LLEnvironment::instance().getWaterHeight();
        const glm::vec3 normal = glm::normalize(glm::vec3(last_view * glm::vec4(0.f, 0.f, 1.f, 0.f)));
        const glm::vec3 point = glm::vec3(last_view * glm::vec4(0.f, 0.f, water_height, 1.f));
        const F32 plane[4] = { normal.x, normal.y, normal.z, -glm::dot(normal, point) };
        // the projection the staged depth was written with: its depth row reversed under FSRenderReverseZ, as the
        // shader reads that depth (REVERSE_Z). The standard matrix put every point within a few centimetres of the
        // camera, and the table found almost no reflections.
        // Last frame's projection, which drew it: this frame's put a zoom's reflections far off (the shader's
        // lookups take last frame's too, screenSpaceReflUtil.glsl's fsSSRProject).
        //const glm::mat4 proj = glm::make_mat4(gGLProjection);
        const FSFrameData& fs_fd = FSFrameData::get();
        // with the jitter it was drawn with (0 when last frame had none), as the shader's lookups place the points
        const glm::mat4 fs_staged_plain = fs_fd.mActive && fs_fd.mHasPrevCamera ? fs_fd.mPrevCamera.mProj : glm::make_mat4(gGLProjection);
        const glm::mat4 fs_staged_proj = glm::translate(glm::mat4(1.f), glm::vec3(fs_fd.mPrevJitterX, fs_fd.mPrevJitterY, 0.f)) * fs_staged_plain;
        const glm::mat4 proj = FSReverseZ::depthProjection(fs_staged_proj);
        const glm::mat4 inv_proj = glm::inverse(proj);
        FSWaterPPR::build(mSceneMap.isComplete() ? mSceneMap.getDepth() : 0, mSceneMap.getWidth(), mSceneMap.getHeight(), plane,
                          glm::value_ptr(proj), glm::value_ptr(inv_proj));
    }
    // </FS:Trish>

    gGL.setColorMask(true, true);
    mSSRBuffer.bindTarget();

    // Read-only depth test: discard water fragments behind opaque geometry.
    // Treat water as opaque in the SSR buffer.
    LLGLDepthTest depth(GL_TRUE, GL_FALSE, GL_LEQUAL);
    LLGLDisable blend(GL_BLEND);

    static_cast<LLDrawPoolWater*>(pool)->renderSSR();
    FSWaterPPR::unbind(); // <FS:Trish/> FSRenderWaterPPR

    // <FS:Trish> no mip chain when filterSSRBuffer will write it (see fs_flush_ssr_buffer)
    //mSSRBuffer.flush();
    fs_flush_ssr_buffer(mSSRBuffer, gGaussianProgram.isComplete() && fs_ssr_mip_chain_ready(mSSRBuffer, mSSRMipTemp));
    // </FS:Trish>

    // Same matrix reset as renderSSRAlpha: water geometry may leave a stale
    // modelview that would corrupt light volume positions in deferred lighting.
    gGLLastMatrix = NULL;
    gGL.matrixMode(LLRender::MM_MODELVIEW);
    gGL.loadMatrix(gGLModelView);
}

// <FS:Trish> FSRenderDualFilterBlur: the SSR mip chain from the dual filter (Bjorge, "Bandwidth-Efficient
// Rendering", SIGGRAPH 2015) instead of the separable Gaussian. The levels the lighting reads, 1 to last_mip,
// keep their sizes; only how they are blurred changes.
//
// The Gaussian builds each mip from the blurred one before it with two passes, 9 taps each (18 reads per
// texel of the mip). Here a sharp chain P is first built down the temps with the 5 tap downsample (P[k] in
// temps[k - 1], at mip k's size), then each mip m is the 8 tap upsample of P[m + 1]: 5 + 8 = 13 reads per
// texel of mip m, plus one more down pass at a quarter of the last level's size. The upsample from half
// resolution is what blurs: at the default filter scale of 2 its offset is 0.52 texels of P[m + 1] (about the
// paper's half texel), which gives a variance of about 2.8 texels of mip m squared per axis. The Gaussian's is
// about 1.4 across and 5.4 down (its vertical pass steps twice as far, in the smaller target's texels), so this
// matches their geometric mean: a round blur of about the same overall size. The filter scale scales both
// offsets, and 0 leaves each mip a plain 2x2 box downsample, as the Gaussian's 0 does. A level with no
// smaller P after it (only on a tiny buffer) is blurred from P[m] at its own size with twice the offset.
//
// Leaves the SSR buffer's texture with all its levels readable and its level 0 attached; the caller puts the
// framebuffer that was bound back.
static void fs_filter_ssr_dual(LLRenderTarget& ssr, std::vector<LLRenderTarget>& temps, U32 last_mip, F32 filter_scale,
                               LLVertexBuffer* vb)
{
    static LLStaticHashedString s_src_texel("src_texel");
    static LLStaticHashedString s_dual_offset("dual_offset");

    const U32 mip_levels = ssr.getMipLevels();
    last_mip = llmin(last_mip, (U32)temps.size());
    const U32 chain = llmin(last_mip + 1, (U32)temps.size()); // P[1] to P[chain]
    const F32 scale = llclamp(filter_scale, 0.f, 8.f);
    const F32 down_offset = llmin(0.5f * scale, 1.f);   // 1 (the paper's) at the default scale of 2
    const F32 up_offset = llmin(0.26f * scale, 1.5f);
    const bool blur = up_offset > 0.f;

    {
        LL_PROFILE_GPU_ZONE("SSR dual down");
        LLGLSLShader& down = gFSDualFilterDownProgram;
        down.bind();
        down.uniform1f(s_dual_offset, down_offset);
        for (U32 k = 1; k <= chain; ++k)
        {
            if (k == 1)
            {
                // Level 0 of the SSR buffer alone, bilinear (the minification filter with every level but 0 cut off)
                const S32 channel = down.enableTexture(LLShaderMgr::DEFERRED_DIFFUSE, LLTexUnit::TT_TEXTURE);
                gGL.getTexUnit(channel)->bind(&ssr); // activates the unit for the parameters
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL, 0);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
                down.uniform2f(s_src_texel, 1.f / (F32)ssr.getWidth(), 1.f / (F32)ssr.getHeight());
            }
            else
            {
                LLRenderTarget& src = temps[k - 2];
                down.bindTexture(LLShaderMgr::DEFERRED_DIFFUSE, &src, false, LLTexUnit::TFO_BILINEAR);
                down.uniform2f(s_src_texel, 1.f / (F32)src.getWidth(), 1.f / (F32)src.getHeight());
            }
            LLRenderTarget& dst = temps[k - 1];
            dst.bindTarget();
            vb->setBuffer();
            vb->drawArrays(LLRender::TRIANGLES, 0, 3);
            dst.flush();
        }
        down.unbind();

        // All the SSR buffer's levels readable again before the up passes write them (the Gaussian below writes
        // a level outside the range it reads, which works but is not needed here)
        gGL.getTexUnit(0)->bind(&ssr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL, 0);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, mip_levels - 1);
        gGL.getTexUnit(0)->unbind(LLTexUnit::TT_TEXTURE);
    }

    {
        LL_PROFILE_GPU_ZONE("SSR dual up");
        LLGLSLShader& up = gFSDualFilterUpProgram;
        up.bind();
        for (U32 m = 1; m <= last_mip; ++m)
        {
            // P[m + 1] from half resolution; P[m] at the same size when there is none, or with no blur at all
            const bool from_half = blur && m + 1 <= chain;
            LLRenderTarget& src = from_half ? temps[m] : temps[m - 1];
            up.bindTexture(LLShaderMgr::DEFERRED_DIFFUSE, &src, false, LLTexUnit::TFO_BILINEAR);
            up.uniform2f(s_src_texel, 1.f / (F32)src.getWidth(), 1.f / (F32)src.getHeight());
            up.uniform1f(s_dual_offset, from_half ? up_offset : 2.f * up_offset);
            ssr.bindColorMipLevel(m);
            vb->setBuffer();
            vb->drawArrays(LLRender::TRIANGLES, 0, 3);
        }
        up.unbind();
    }

    ssr.resetColorMipLevel(); // its level 0 attached again
}
// </FS:Trish>

void LLPipeline::filterSSRBuffer()
{
    // <FS:Trish> Turned off: its temporal history goes too (two RGBA16F + R32F targets at the SSR size)
    //if (!RenderScreenSpaceReflections || gCubeSnapshot) return;
    //if (!sReflectionProbesEnabled) return;
    if (!RenderScreenSpaceReflections || !sReflectionProbesEnabled)
    {
        sFSSSRTemporal.release();
        return;
    }
    if (gCubeSnapshot) return;
    // </FS:Trish>
    if (!mSSRBuffer.isComplete()) return;
    if (!gGaussianProgram.isComplete()) return;

    LL_PROFILE_GPU_ZONE("SSR mip chain");

    // <FS:Trish> FSRenderTemporalFilter: level 0 blended with its reprojected history before the blurred levels are
    // made from it. A reflection is traced fresh every frame, so small or grazing ones flickered as the rays found
    // a slightly different hit each frame; the blurred levels inherit the stability.
    bool fs_copied = false;
    {
        static LLCachedControl<F32> s_ssr_weight(gSavedSettings, "FSRenderTemporalFilterSSR", 0.85f);
        const U32 w = mSSRBuffer.getWidth();
        const U32 h = mSSRBuffer.getHeight();
        // the copy back is OpenGL 4.3's glCopyImageSubData: without it the reflections stay unfiltered
        const bool fs_can_copy = glCopyImageSubData != nullptr;
        if (s_ssr_weight > 0.f && fs_can_copy &&
            sFSSSRTemporal.apply(*this, mSSRBuffer.getTexture(), w, h, GL_RGBA16F, s_ssr_weight, 0.25f,
                                  FSTemporalFilter::MODE_PREMULTIPLIED))
        {
            glCopyImageSubData(sFSSSRTemporal.texture(), GL_TEXTURE_2D, 0, 0, 0, 0,
                               mSSRBuffer.getTexture(), GL_TEXTURE_2D, 0, 0, 0, 0, (GLsizei)w, (GLsizei)h, 1);
            fs_copied = true;
        }
        else if (s_ssr_weight <= 0.f || !fs_can_copy)
        {
            sFSSSRTemporal.release();
        }
    }
    // </FS:Trish>

    U32 mipLevels = mSSRBuffer.getMipLevels();
    if (mipLevels <= 1) return;
    //if (mSSRMipTemp.empty()) return;
    // <FS:Trish> Every level's target, each complete. Without them the flush made the levels automatically from the
    // unfiltered level 0, which the copy above has since replaced: made again from it, or the rough reflections
    // showed the unfiltered picture and the sharp ones the filtered one
    if (!fs_ssr_mip_chain_ready(mSSRBuffer, mSSRMipTemp))
    {
        if (fs_copied)
        {
            mSSRBuffer.bindTexture(0, 0, LLTexUnit::TFO_TRILINEAR);
            glGenerateMipmap(GL_TEXTURE_2D);
            gGL.getTexUnit(0)->unbind(LLTexUnit::TT_TEXTURE);
        }
        return;
    }
    // </FS:Trish>

    LLGLDisable blend(GL_BLEND);
    LLGLDepthTest depth(GL_FALSE, GL_FALSE);

    // Identity matrices for screen-space rendering (same as probe manager)
    gGL.matrixMode(gGL.MM_MODELVIEW);
    gGL.pushMatrix();
    gGL.loadIdentity();

    gGL.matrixMode(gGL.MM_PROJECTION);
    gGL.pushMatrix();
    gGL.loadIdentity();

    gGL.flush();

    static LLStaticHashedString resScale("resScale");
    static LLStaticHashedString direction("direction");

    static LLCachedControl<F32> ssrFilterScale(gSavedSettings, "RenderScreenSpaceReflectionsFilterScale", 2.0f);

    const U32 fs_prev_fbo = LLRenderTarget::sCurFBO; // <FS:Trish/> bindColorMipLevel sets it

    // <FS:Trish> FSRenderDualFilterBlur: the dual filter chain instead of the Gaussian below, for the same levels
    static LLCachedControl<bool> fs_dual_filter(gSavedSettings, "FSRenderDualFilterBlur", false);
    if (fs_dual_filter && gFSDualFilterDownProgram.isComplete() && gFSDualFilterUpProgram.isComplete())
    {
        const U32 fs_last_mip = llmin(mipLevels - 1, (U32)ceilf(0.7f * (F32)(mipLevels - 1)) + 1);
        fs_filter_ssr_dual(mSSRBuffer, mSSRMipTemp, fs_last_mip, (F32)ssrFilterScale, mScreenTriangleVB);

        LLRenderTarget::sCurFBO = fs_prev_fbo;
        fsRestoreBoundTarget();

        gGL.matrixMode(gGL.MM_PROJECTION);
        gGL.popMatrix();

        gGL.matrixMode(gGL.MM_MODELVIEW);
        gGL.popMatrix();
        return;
    }
    // </FS:Trish>

    gGaussianProgram.bind();
    S32 diffuseChannel = gGaussianProgram.enableTexture(LLShaderMgr::DEFERRED_DIFFUSE, LLTexUnit::TT_TEXTURE);

    // <FS:Trish> The lighting reads the SSR buffer only below roughness 0.7 (reflectionProbeF.glsl), at mip
    // roughness * (mipLevels - 1) at most, so the levels above that (and one more for trilinear) were blurred
    // for nothing. They keep whatever they held; nothing samples them.
    const U32 fs_last_read_mip = llmin(mipLevels - 1, (U32)ceilf(0.7f * (F32)(mipLevels - 1)) + 1);
    //for (U32 m = 1; m < mipLevels && (m - 1) < mSSRMipTemp.size(); m++)
    for (U32 m = 1; m <= fs_last_read_mip && (m - 1) < mSSRMipTemp.size(); m++)
    // </FS:Trish>
    {
        LL_PROFILE_GPU_ZONE("SSR mip blur");

        LLRenderTarget& temp = mSSRMipTemp[m - 1];
        S32 srcW = llmax(1, (S32)(mSSRBuffer.getWidth() >> (m - 1)));

        // Horizontal pass: read SSR mip m-1, write to temp (at mip m resolution)
        gGaussianProgram.uniform1f(resScale, (F32)ssrFilterScale / (F32)srcW);
        gGaussianProgram.uniform2f(direction, 1.f, 0.f);

        gGL.getTexUnit(diffuseChannel)->bind(&mSSRBuffer); // activates the unit for the parameters
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL, m - 1);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, m - 1);

        temp.bindTarget();
        mScreenTriangleVB->setBuffer();
        mScreenTriangleVB->drawArrays(LLRender::TRIANGLES, 0, 3);
        temp.flush();

        // Vertical pass: read temp, write to SSR mip m (same resolution as temp)
        gGaussianProgram.uniform1f(resScale, (F32)ssrFilterScale / (F32)temp.getHeight());
        gGaussianProgram.uniform2f(direction, 0.f, 1.f);

        gGL.getTexUnit(diffuseChannel)->bind(&temp);

        mSSRBuffer.bindColorMipLevel(m);
        mScreenTriangleVB->setBuffer();
        mScreenTriangleVB->drawArrays(LLRender::TRIANGLES, 0, 3);
    }

    // Restore SSR buffer state
    gGL.getTexUnit(diffuseChannel)->bind(&mSSRBuffer);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL, 0);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, mipLevels - 1);
    mSSRBuffer.resetColorMipLevel();

    // bindColorMipLevel bypasses the RT stack (direct glBindFramebuffer),
    // so we must manually unbind the FBO here to avoid corrupting GL state
    // for renderDeferredLighting.
    // (The target bound before, if any, and its viewport)
    //glBindFramebuffer(GL_FRAMEBUFFER, 0);
    //LLRenderTarget::sCurFBO = 0;
    LLRenderTarget::sCurFBO = fs_prev_fbo;
    fsRestoreBoundTarget();

    gGaussianProgram.unbind();

    gGL.matrixMode(gGL.MM_PROJECTION);
    gGL.popMatrix();

    gGL.matrixMode(gGL.MM_MODELVIEW);
    gGL.popMatrix();
}

void LLPipeline::buildHiZBuffer()
{
    if (!RenderScreenSpaceReflections || gCubeSnapshot) return;
    if (!gHiZReduceProgram.isComplete() || !mSceneMap.isComplete()) return;

    LL_PROFILE_GPU_ZONE("build Hi-Z");

    S32 mipLevels = mSceneMap.getMipLevels();
    if (mipLevels <= 1) return;

    // FSPerfSinglePassDownsample: all the levels in one compute dispatch, into a texture of their own (fsspd.h);
    // the levels of the depth below otherwise
    if (FSSPD::buildSSRHiZ(mSceneMap.getDepth(), mSceneMap.getWidth(), mSceneMap.getHeight(), (U32)mipLevels))
    {
        return;
    }
    FSSPD::invalidateSSRHiZ();

    LLGLDepthTest depth(GL_TRUE, GL_TRUE, GL_ALWAYS);

    const U32 fs_prev_fbo = LLRenderTarget::sCurFBO; // <FS:Trish/> bindDepthMipLevel sets it

    gHiZReduceProgram.bind();

    static LLStaticHashedString sHiZSrcLevel("srcLevel");

    // Bind mSceneMap's own depth as the read source
    S32 channel = gHiZReduceProgram.bindTexture(LLShaderMgr::DEFERRED_DEPTH, &mSceneMap, true, LLTexUnit::TFO_POINT);
    if (channel < 0)
    {
        gHiZReduceProgram.unbind();
        return;
    }

    for (S32 level = 1; level < mipLevels; level++)
    {
        // Restrict readable mip range to [0, level-1] to avoid feedback
        gGL.getTexUnit(channel)->activate();
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL, 0);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, level - 1);

        gHiZReduceProgram.uniform1i(sHiZSrcLevel, level - 1);

        mSceneMap.bindDepthMipLevel(level);

        mScreenTriangleVB->setBuffer();
        mScreenTriangleVB->drawArrays(LLRender::TRIANGLES, 0, 3);
    }

    // Restore full mip range and mip 0 binding
    gGL.getTexUnit(channel)->activate();
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL, 0);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, mipLevels - 1);
    mSceneMap.resetDepthMipLevel();

    // bindDepthMipLevel bypasses the RT stack (direct glBindFramebuffer),
    // so we must manually unbind the FBO here.
    // (The target bound before, if any, and its viewport: this runs from renderFinalize)
    //glBindFramebuffer(GL_FRAMEBUFFER, 0);
    //LLRenderTarget::sCurFBO = 0;
    LLRenderTarget::sCurFBO = fs_prev_fbo;
    fsRestoreBoundTarget();

    gHiZReduceProgram.unbind();
}
