/**
 * @file fspostchain.cpp
 * @brief The post processing chain of the main view, stage by stage (see fspostchain.h).
 * The code is LLPipeline::renderFinalize's (Linden Lab, with Firestorm's and Trishstorm's changes), moved
 * into stages unchanged on 2026-12-03 (render-architecture 1c).
 *
 * $LicenseInfo:firstyear=2005&license=viewerlgpl$
 * Second Life Viewer Source Code
 * Copyright (C) 2010, Linden Research, Inc.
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
 * Linden Research, Inc., 945 Battery Street, San Francisco, CA  94111  USA
 * $/LicenseInfo$
 */

#include "llviewerprecompiledheaders.h"

#include "fsrender/core/pipeline_internal.h"
#include "fsrender/gbuffer/fstagdepth.h"
#include "fsrender/post/fspostchain.h"
#include "fsrender/post/fsfsr.h" // render-architecture: FSRenderFSR
#include "fsrender/core/fsframehooks.h"

// static
void FSPostChain::render(LLPipeline& pipe)
{
    llassert(!gCubeSnapshot);
    LLVertexBuffer::unbind();
    LLGLState::checkStates();

    pipe.assertInitialized();

    LL_RECORD_BLOCK_TIME(FTM_RENDER_BLOOM);
    LL_PROFILE_GPU_ZONE("renderFinalize");

    gGL.color4f(1, 1, 1, 1);
    LLGLDepthTest depth(GL_FALSE);
    LLGLDisable blend(GL_BLEND);
    LLGLDisable cull(GL_CULL_FACE);

    pipe.enableLightsFullbright();

    gGL.setColorMask(true, true);
    glClearColor(0, 0, 0, 0);

    FSPostChain chain(pipe);
    chain.run();
}

void FSPostChain::run()
{
    static LLCachedControl<bool> has_hdr(gSavedSettings, "RenderHDREnabled", true);
    mHDR = gGLManager.mGLVersion > 4.05f && has_hdr();

    mPipe.mLensDoF.mActive = false; // renderDoF sets it again when depth of field runs
    mPipe.mFSNoPost = fs_tonemap_no_post(); // bloom is skipped when tonemap won't read it

    // Avatars only snapshot. These passes reuse the exposure and the SSR history of the
    // full scene render taken just before them, so the avatars are exposed and reflect as they do
    // in the world. Effects that spread light across the frame (glow, bloom, sun rays, depth of
    // field, anti-aliasing, lens effects, vignette) are skipped: they would smear the avatars into
    // a background that is about to be removed.
    mAvatarPass = (mHDR && LLPipeline::isAvatarOnlyRender()) ? LLPipeline::sAvatarOnlyPass : (S32)LLPipeline::AVATAR_ONLY_OFF;
    mAvatarsOnly = mAvatarPass != LLPipeline::AVATAR_ONLY_OFF;
    if (mAvatarPass == LLPipeline::AVATAR_ONLY_ALPHA)
    {
        mPipe.presentAvatarOnlyAlpha();
        return;
    }

    mCASLate = false; // FSRenderCASAfterAA, decided with the tone mapping below
    mTAADone = false; // FSRenderTAA: it replaces FXAA and SMAA below
    sFSTonemapVignette = false; // FSRenderVignetteInTonemap, the same
    if (mHDR)
    {
        prepareHDRScene();
        toneMap();
    }
    else
    {
        // Weather: without HDR (and so without TAA), before the gamma correction; never in an avatars only render
        // (mAvatarsOnly needs HDR, so it is asked of the pipeline here)
        if (!LLPipeline::isAvatarOnlyRender())
        {
            FSPrecipitation::render();
        }
        mPipe.gammaCorrect(&mPipe.mRT->screen, &mPipe.mPostPingMap);
    }

    LLVertexBuffer::unbind();

    glowAndDepthOfField();
    antiAlias();
    FSFrameHooks::run(FSFramePoint::PostAfterAntiAlias, mPipe, FSFrameData::get().mActive && !mAvatarsOnly, &mSource, &mTarget);
    // Weather under FSR: the drops, sharp at window size and outside its history (prepareHDRScene drew the rest)
    if (mHDR && !mAvatarsOnly && mSource && FSFSR::frameActive() && gFSPrecipitationDisplayProgram.isComplete())
    {
        FSPrecipitation::render_display(*mSource);
    }
    finishingEffects();
    FSFrameHooks::run(FSFramePoint::PostAfterFinishing, mPipe, FSFrameData::get().mActive && !mAvatarsOnly, &mSource, &mTarget);
    visualize();
    present();
    FSFrameHooks::run(FSFramePoint::AfterPresent, mPipe, FSFrameData::get().mActive && !mAvatarsOnly);
    overlays();

    LLVertexBuffer::unbind();

    LLGLState::checkStates();

    // flush calls made to "addTrianglesDrawn" so far to stats machinery
    mPipe.recordTrianglesDrawn();
}

void FSPostChain::prepareHDRScene()
{
    LLPipeline& pipe = mPipe;
    // Avatars only snapshot
    //copyScreenSpaceReflections(&mRT->screen, &mSceneMap);
    mToneMapSource = &pipe.mRT->screen;
    if (mAvatarsOnly)
    {
        pipe.mBloomLevelCount = 0;
        if (mAvatarPass == LLPipeline::AVATAR_ONLY_BLACK)
        {
            const U32 width = pipe.mRT->screen.getWidth();
            const U32 height = pipe.mRT->screen.getHeight();
            if (!pipe.mAvatarOnlyBlack.isComplete() || pipe.mAvatarOnlyBlack.getWidth() != width || pipe.mAvatarOnlyBlack.getHeight() != height)
            {
                pipe.mAvatarOnlyBlack.release();
                pipe.mAvatarOnlyBlack.allocate(width, height, GL_RGBA16F);
            }
            if (pipe.mAvatarOnlyBlack.isComplete())
            {
                pipe.mAvatarOnlyBlack.copyContents(pipe.mRT->screen, 0, 0, width, height, 0, 0, width, height, GL_COLOR_BUFFER_BIT, GL_NEAREST);
            }
        }
        else if (pipe.renderAvatarOnlyMatte())
        {
            mToneMapSource = &pipe.mAvatarOnlyColor;
        }
        return;
    }

    // FSRenderTAA: on the HDR scene, before anything reads it (the SSR copy, bloom,
    // exposure, tone mapping); the rays and dust motes added below need no anti-aliasing
    mTAADone = FSTAA::resolve(pipe.mRT->screen, pipe.mRT->deferredScreen, &pipe.mFSTagDepth, &pipe.mExposureMap, pipe.mScreenTriangleVB);
    // Weather under FSR: the bolts before the reactive mask, so FSR takes them from this frame instead of blending
    // them into its history, and with the jitter FSR takes back out of every pixel. The drops follow after FSR
    // (run(), below the upscale): thin streaks still faded in its history. Without FSR both stay after the SSR copy,
    // below. The haze is in the scene already, drawn before the alpha (FSPrecipitation::renderHaze).
    const bool fs_weather_before_fsr = FSFSR::frameActive();
    if (fs_weather_before_fsr)
    {
        FSTAA::JitterScope fs_weather_jitter(true);
        if (gFSPrecipitationDisplayProgram.isComplete())
        {
            FSPrecipitation::render_scene();
        }
        else
        {
            FSPrecipitation::render();
        }
    }
    {
        // render-architecture: the HDR scene with its alpha (FSR's reactive mask); the screen target stays the source
        LLRenderTarget* hdr_source = &pipe.mRT->screen;
        LLRenderTarget* hdr_target = nullptr;
        FSFrameHooks::run(FSFramePoint::PostHDRScene, mPipe, FSFrameData::get().mActive, &hdr_source, &hdr_target);
    }
    // The highlights and debug displays the alpha pass held back: into the resolved scene, so they
    // are neither in the history nor counted as reactive, and go through bloom and tone mapping as before
    // The conservative depth they test against is built only when something will use it, here or
    // after the present (FSTAA::PresentedDepthScope)
    bool fs_taa_debug_alpha = false;
    const bool fs_taa_held = FSTAA::takeDeferredOverlays(fs_taa_debug_alpha);
    // FSR: the held overlays are drawn with the jitter and the scene's own depth (below), so no conservative depth
    if (fs_taa_held && !FSFSR::frameActive() && fs_taa_overlays_visible(pipe, fs_taa_debug_alpha))
    {
        FSTAA::prepareOverlayDepth(pipe.mRT->deferredScreen, pipe.mRT->screen.getWidth(), pipe.mRT->screen.getHeight(), pipe.mScreenTriangleVB);
    }
    // every jittered frame, recorded: built by the first overlay pass that draws against it (TAA and FSR alike)
    if (FSTAA::frameActive())
    {
        // from the depth the present will write (the same test as there): the depth before alpha
        // when name tags ignore alpha, what the outlines were tested against before
        // (with the opaque cores of alpha drawn in: fstagdepth.h)
        LLRenderTarget* fs_present_tag_depth = FSTagDepth::forUI(pipe);
        FSTAA::setPresentedDepthSource(fs_present_tag_depth ? *fs_present_tag_depth : pipe.mRT->deferredScreen,
                                       pipe.mRT->screen.getWidth(), pipe.mRT->screen.getHeight(), pipe.mScreenTriangleVB);
    }
    if (fs_taa_held)
    {
        pipe.pushRenderTypeMask();
        memcpy(pipe.mRenderTypeEnabled, sFSTAAOverlayRenderTypes, sizeof(pipe.mRenderTypeEnabled));
        // FSR takes its input as jittered and moves every pixel back by the jitter: drawn unjittered, the overlays
        // danced. With the jitter, after the reactive mask (so FSR accumulates them like the scene).
        FSTAA::JitterScope fs_fsr_overlay_jitter(FSFSR::frameActive());
        fs_render_taa_overlays(pipe, fs_taa_debug_alpha);
        pipe.popRenderTypeMask();
    }
    // GCP: the scene the next frame's screen-space reflections trace, and its Hi-Z
    // pyramid. The scene staged before the post-water alpha, not mRT->screen (see there).
    pipe.copyScreenSpaceReflections(&pipe.mRT->screen, &pipe.mSceneMap);
    pipe.buildHiZBuffer();

    // Added into the HDR scene before exposure is measured, so the exposure accounts
    // for them. After the SSR copy, so reflections don't pick them up a second time.
    pipe.renderSunRays();
    pipe.renderUnderwaterRays(); // Underwater light rays, instead of the sun rays under water
    pipe.renderSpotVolumetrics();
    // FSRenderMergePostPasses: the rays the projector light did not take into its composite
    if (sFSPendingRayMap)
    {
        fs_composite_rays(pipe.mRT->screen, pipe.mRT->deferredScreen, pipe.mScreenTriangleVB, sFSPendingRayMap, sFSPendingRayColor);
        sFSPendingRayMap = nullptr;
    }
    pipe.renderDustMotes(); // Dust motes, lit by the two passes above
    // Weather: rain and snow, after the TAA resolve (thin fast streaks would smear or
    // flicker in its history) and the SSR copy, before bloom, exposure and tone mapping
    if (!fs_weather_before_fsr)
    {
        FSPrecipitation::render();
    }
    pipe.renderBloom();

    // With a fixed exposure range the exposure shader's target doesn't depend on luminance
    //generateLuminance(&mRT->screen, &mLuminanceMap);
    F32 exp_min, exp_max;
    pipe.getExposureRange(exp_min, exp_max);
    if (exp_min != exp_max)
    {
        pipe.generateLuminance(&pipe.mRT->screen, &pipe.mLuminanceMap);
    }

    pipe.generateExposure(&pipe.mLuminanceMap, &pipe.mExposureMap);
    // FSRenderLensFlareHQ: how much of the sun is uncovered and how bright, on the resolved
    // HDR scene with this frame's exposure, for the lens effects pass to draw the flare from
    FSLensFlare::measureSun(pipe.mRT->screen, pipe.mRT->deferredScreen, pipe.mExposureMap, pipe.mScreenTriangleVB);
}

void FSPostChain::toneMap()
{
    LLPipeline& pipe = mPipe;
    // FSRenderTAA: CAS is TAA's sharpening, once, at FSRenderTAASharpness (applyCAS)
    //static LLCachedControl<F32> cas_sharpness(gSavedSettings, "RenderCASSharpness", 0.4f);
    static LLCachedControl<F32> cas_setting(gSavedSettings, "RenderCASSharpness", 0.4f);
    sFSCASSharpness = mTAADone ? FSTAA::casSharpness() : -1.f;
    const F32 cas_sharpness = mTAADone ? sFSCASSharpness : (F32)cas_setting;
    // Avatars only snapshot: sharpening would ring against the black background
    //bool apply_cas = cas_sharpness != 0.0f && gCASProgram.isComplete() && gCASLegacyGammaProgram.isComplete();
    //tonemap(&mRT->screen, apply_cas ? &mRT->deferredLight : &mPostPingMap, !apply_cas);
    bool apply_cas = !mAvatarsOnly && cas_sharpness != 0.0f && gCASProgram.isComplete() && gCASLegacyGammaProgram.isComplete();
    apply_cas = apply_cas && !FSDynamicResolution::upscalerReplacesCAS(&pipe.mRT->screen); // NIS present sharpens instead
    // FSRenderCASAfterAA: sharpen after anti-aliasing (below), so CAS doesn't harden the
    // stair steps the anti-aliasing then has to fight; the tone mapper writes the post buffer itself
    static LLCachedControl<bool> cas_after_aa(gSavedSettings, "FSRenderCASAfterAA", false);
    // FSRenderVignetteInTonemap: only where the tone mapper writes the display encoded image and
    // nothing that should come before the vignette runs between (RLVa's sphere runs after lens effects).
    // CAS sharpening before anti-aliasing would take the tone mapper's output: with the vignette there, it
    // sharpens after anti-aliasing instead (the vignette did nothing with CAS on, its default).
    static LLCachedControl<bool> vignette_in_tonemap(gSavedSettings, "FSRenderVignetteInTonemap", false);
    const bool fs_vignette_wanted = vignette_in_tonemap && !mAvatarsOnly && LLPipeline::RenderVignette.mV[0] > 0.f &&
                                    !RlvActions::hasBehaviour(RLV_BHVR_SETSPHERE);
    mCASLate = apply_cas && (cas_after_aa || fs_vignette_wanted);
    apply_cas = apply_cas && !mCASLate;
    sFSTonemapVignette = fs_vignette_wanted && !apply_cas;
    pipe.tonemap(mToneMapSource, apply_cas ? &pipe.mRT->deferredLight : &pipe.mPostPingMap, !apply_cas);

    if (apply_cas)
    {
        // Gamma Corrects
        pipe.applyCAS(&pipe.mRT->deferredLight, &pipe.mPostPingMap);
    }
}

void FSPostChain::glowAndDepthOfField()
{
    LLPipeline& pipe = mPipe;
    // Avatars only snapshot: no glow
    //generateGlow(&mPostPingMap);
    if (!mAvatarsOnly)
    {
        pipe.generateGlow(&pipe.mPostPingMap);
    }

    mSource = &pipe.mPostPingMap;
    mTarget = &pipe.mPostPongMap;

    // With glow off this was a full screen copy adding a cleared buffer
    //combineGlow(sourceBuffer, targetBuffer);
    //std::swap(sourceBuffer, targetBuffer);
    if (LLPipeline::sRenderGlow && !mAvatarsOnly) // Avatars only snapshot: no glow
    {
        pipe.combineGlow(mSource, mTarget);
        std::swap(mSource, mTarget);
    }

    gGLViewport[0] = gViewerWindow->getWorldViewRectRaw().mLeft;
    gGLViewport[1] = gViewerWindow->getWorldViewRectRaw().mBottom;
    gGLViewport[2] = gViewerWindow->getWorldViewRectRaw().getWidth();
    gGLViewport[3] = gViewerWindow->getWorldViewRectRaw().getHeight();
    glViewport(gGLViewport[0], gGLViewport[1], gGLViewport[2], gGLViewport[3]);

    if((LLPipeline::RenderDepthOfFieldInEditMode || !LLToolMgr::getInstance()->inBuildMode()) &&
        LLPipeline::RenderDepthOfField &&
        !gCubeSnapshot &&
        !mAvatarsOnly) // Avatars only snapshot
    {
        pipe.renderDoF(mSource, mTarget);
        std::swap(mSource, mTarget);
    }
}

void FSPostChain::antiAlias()
{
    LLPipeline& pipe = mPipe;
    FSVRS::buildRateImage(mSource, &pipe.mRT->deferredScreen); // Variable rate shading: next frame's rates

    // Avatars only snapshot: anti-aliasing would blend the edges with the black background
    // if (RenderFSAAType == 1)
    if (mAvatarsOnly || mTAADone || FSFSR::frameActive()) // FSRenderTAA: anti-aliased already; FSRenderFSR: anti-aliases itself
    {
    }
    else if (LLPipeline::RenderFSAAType == 1)
    {
        pipe.applyFXAA(mSource, mTarget);
        std::swap(mSource, mTarget);
    }
    else if (LLPipeline::RenderFSAAType == 2)
    {
        pipe.generateSMAABuffers(mSource);
        pipe.applySMAA(mSource, mTarget);
        std::swap(mSource, mTarget);
    }

    // FSRenderCASAfterAA: sharpen the anti-aliased image
    if (mCASLate)
    {
        sFSCASLate = true;
        pipe.applyCAS(mSource, mTarget);
        sFSCASLate = false;
        std::swap(mSource, mTarget);
    }
}

void FSPostChain::finishingEffects()
{
    LLPipeline& pipe = mPipe;
    // <FS:Beq> Restore shader post proc for Vignette
    LLRenderTarget* auxActiveBuffer = mSource;
    // Use whichever ping/pong buffer isn't the source, it depends on glow and DoF
    //LLRenderTarget* auxTargetBuffer = RenderFSAAType ? &mRT->screen : &mPostPingMap;
    LLRenderTarget* auxTargetBuffer = LLPipeline::RenderFSAAType ? &pipe.mRT->screen : (mSource == &pipe.mPostPingMap ? &pipe.mPostPongMap : &pipe.mPostPingMap);
    // render-architecture: a frame point replaced the chain's image with one of its own (FSR's window sized upscale):
    // the finishing effects go on in the pair it gave, at its size
    if (mTarget && mSource != &pipe.mRT->screen && mSource != &pipe.mPostPingMap && mSource != &pipe.mPostPongMap)
    {
        auxTargetBuffer = mTarget;
    }
    // FSRenderMergePostPasses: the vignette in the lens effects pass, when nothing runs between them
    sFSFoldVignette = !mAvatarsOnly && fs_merge_post_passes() && LLPipeline::RenderVignette.mV[0] > 0.f &&
                      !RlvActions::hasBehaviour(RLV_BHVR_SETSPHERE) &&
                      !sFSTonemapVignette; // FSRenderVignetteInTonemap: done already
    if (sFSFoldVignette)
    {
        // The lens effects pass stores its image in its target, the vignette pass reads it back and stores its own
        // in the lens effects' source: the merged pass rounds as those 8 bit targets would. A 16 bit float one in
        // between rounds less than the 8 bit output does.
        auto levels = [&pipe](LLRenderTarget* target)
        {
            return ((target == &pipe.mPostPingMap || target == &pipe.mPostPongMap) && fs_post_chain_8bit()) ? 255.f : 0.f;
        };
        sFSVignetteQuantize[0] = levels(auxTargetBuffer);
        sFSVignetteQuantize[1] = sFSVignetteQuantize[0] > 0.f ? 0.f : levels(auxActiveBuffer); // it writes to the target itself
    }
    bool fs_vignette_done = sFSTonemapVignette; // FSRenderVignetteInTonemap
    // Lens effects, on the anti-aliased image so the aberration and grain stay crisp
    if (!mAvatarsOnly && pipe.renderLensEffects(auxActiveBuffer, auxTargetBuffer))
    {
        std::swap(auxActiveBuffer, auxTargetBuffer);
        fs_vignette_done = fs_vignette_done || sFSFoldVignette; // FSRenderMergePostPasses (or FSRenderVignetteInTonemap)
    }
    sFSFoldVignette = false; // FSRenderMergePostPasses
// [RLVa:KB] - @setsphere
    if (RlvActions::hasBehaviour(RLV_BHVR_SETSPHERE))
    {
        LLShaderEffectParams params(auxActiveBuffer, auxTargetBuffer, false);
        LLVfxManager::instance().runEffect(EVisualEffect::RlvSphere, &params);
        // flip the buffers round
        auxActiveBuffer = params.m_pDstBuffer;
        auxTargetBuffer = params.m_pSrcBuffer;
    }
// [/RLVa:KB]

    // Avatars only snapshot: a vignette would darken the avatars toward the corners
    //if (renderVignette(auxActiveBuffer, auxTargetBuffer))
    if (!mAvatarsOnly && !fs_vignette_done && pipe.renderVignette(auxActiveBuffer, auxTargetBuffer)) // FSRenderMergePostPasses: unless the lens effects did it
    {
        std::swap(auxActiveBuffer, auxTargetBuffer);
    };
    // </FS:Beq>
    // <FS:Beq> new shader for snapshot frame helper
    // Avatars only snapshot
    //if (renderSnapshotFrame(auxActiveBuffer, auxTargetBuffer))
    if (!mAvatarsOnly && pipe.renderSnapshotFrame(auxActiveBuffer, auxTargetBuffer))
    {
        std::swap(auxActiveBuffer, auxTargetBuffer);
    };

    mSource = auxActiveBuffer;
    mTarget = auxTargetBuffer; // render-architecture: the free one, for the passes at PostAfterFinishing
    // </FS:Beq>
}

void FSPostChain::visualize()
{
    LLPipeline& pipe = mPipe;
    if (LLPipeline::RenderBufferVisualization > -1)
    {
        switch (LLPipeline::RenderBufferVisualization)
        {
        case 0:
        case 1:
        case 2:
        case 3:
            pipe.visualizeBuffers(&pipe.mRT->deferredScreen, mSource, LLPipeline::RenderBufferVisualization);
            break;
        case 4:
            pipe.visualizeBuffers(&pipe.mLuminanceMap, mSource, 0);
            break;
        case 5:
        {
            if (LLPipeline::RenderFSAAType > 0)
            {
                pipe.visualizeBuffers(&pipe.mFXAAMap, mSource, 0);
            }
            break;
        }
        case 6:
        {
            if (LLPipeline::RenderFSAAType == 2)
            {
                pipe.visualizeBuffers(&pipe.mSMAABlendBuffer, mSource, 0);
            }
            break;
        }
        default:
            break;
        }
    }

    gFSPointLightShadows.drawDebugAtlas(mSource, pipe.mScreenTriangleVB); // FSRenderLocalLightShadowDebug 2 and up
    FSShelterMap::instance().drawDebug(mSource, pipe.mScreenTriangleVB); // Weather: FSWeatherShelterDebug
}

void FSPostChain::present()
{
    LLPipeline& pipe = mPipe;
    // Present the screen target.
    LL_PROFILE_GPU_ZONE("present"); // FSRenderGPUTimings: the last full screen pass, timed on its own

    // Avatars only snapshot: no dither noise, the colour has to line up with the matte
    //gDeferredPostNoDoFNoiseProgram.bind(); // Add noise as part of final render to screen pass to avoid damaging other post effects
    //LLGLSLShader& present_shader = avatars_only ? gDeferredPostNoDoFProgram : gDeferredPostNoDoFNoiseProgram; // Dynamic resolution
    //LLGLSLShader& present_shader = avatars_only ? gDeferredPostNoDoFProgram : FSDynamicResolution::presentShader(gDeferredPostNoDoFNoiseProgram, sourceBuffer); // Dynamic resolution: sharpened upscale
    // Debanding dither: an 8 bit post chain was dithered when it was written, so the present
    // copies it unchanged; a 16 bit float one is dithered here, in place of the stock noise.
    // The dynamic resolution upscale resamples, so it always dithers.
    // FSR upscales after the tone mapper, which then leaves the dither out (a screen-locked pattern at the
    // render resolution fed FSR's history): the present dithers the upscaled frame instead.
    LLGLSLShader& present_noise = (fs_deband_enabled() && fs_post_chain_8bit() && !FSFSR::frameActive()) ? gDeferredPostNoDoFProgram : gDeferredPostNoDoFNoiseProgram;
    LLGLSLShader& present_shader = mAvatarsOnly ? gDeferredPostNoDoFProgram : FSDynamicResolution::presentShader(present_noise, mSource);
    present_shader.bind(); // Add noise as part of final render to screen pass to avoid damaging other post effects
    FSDynamicResolution::setupPresent(present_shader); // Dynamic resolution
    fs_set_deband(present_shader, true);

    // Whatever is last in the above post processing chain should _always_ be rendered directly here.  If not, expect problems.
    present_shader.bindTexture(LLShaderMgr::DEFERRED_DIFFUSE, mSource);
    // FSNameTagIgnoreAlpha: the depth before alpha, taken this frame, for the UI over the world
    // (with the opaque cores of alpha drawn in: fstagdepth.h)
    LLRenderTarget* fs_tag_depth = mAvatarsOnly ? nullptr : FSTagDepth::forUI(pipe);
    present_shader.bindTexture(LLShaderMgr::DEFERRED_DEPTH, fs_tag_depth ? fs_tag_depth : &pipe.mRT->deferredScreen, true);

    present_shader.uniform2f(LLShaderMgr::DEFERRED_SCREEN_RES, (GLfloat)mSource->getWidth(), (GLfloat)mSource->getHeight());

    {
        LLGLDepthTest depth_test(GL_TRUE, GL_TRUE, GL_ALWAYS);
        pipe.mScreenTriangleVB->setBuffer();
        pipe.mScreenTriangleVB->drawArrays(LLRender::TRIANGLES, 0, 3);
    }

    present_shader.unbind();
}

void FSPostChain::overlays()
{
    LLPipeline& pipe = mPipe;
    gGL.setSceneBlendType(LLRender::BT_ALPHA);

    pipe.renderSnapshotGuidesOverlay(); // <FS:Beq/> Render snapshot guides as part of UI
    pipe.renderFocusPoint(); // <FS:Beq/> FIRE-32023 render focus point

    if (pipe.hasRenderDebugMask(LLPipeline::RENDER_DEBUG_PHYSICS_SHAPES))
    {
        FSTAA::PresentedDepthScope fs_taa_depth; // FSRenderTAA: tested against the conservative depth
        pipe.renderPhysicsDisplay();
    }

    /*if (LLRenderTarget::sUseFBO && !gCubeSnapshot)
    { // copy depth buffer from mRT->screen to framebuffer
        LLRenderTarget::copyContentsToFramebuffer(mRT->screen, 0, 0, mRT->screen.getWidth(), mRT->screen.getHeight(), 0, 0,
                                                  mRT->screen.getWidth(), mRT->screen.getHeight(),
                                                  GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT, GL_NEAREST);
    }*/
}
