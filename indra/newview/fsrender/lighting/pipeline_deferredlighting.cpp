/**
 * @file pipeline_deferredlighting.cpp
 * @brief Rendering pipeline: the deferred lighting pass. Split from pipeline.cpp (2026-12-03, render-architecture), code moved unchanged.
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
#include "fsrender/lighting/fslightcaustics.h" // <FS:Trish/> FSRenderLightCaustics
#include "fsrender/gbuffer/fsvrs.h" // <FS:Trish/> FSRenderVRSLighting
#include "idvolumetricclouds.h" // <ID:VolumetricClouds/>
#include "fsrender/lighting/fssnowpass.h" // <FS:Trish/> Weather: lying snow

// ---- pipeline.cpp lines 14118-15201 (from LLPipeline::renderDeferredLighting) ----
// </FS:Trish>

// <FS:Trish> FSRenderGPUTimings: how the main view's local lights were drawn, per frame, logged every
// 10 s with the GPU timings. A light whose box the camera is outside draws that box and shades only the
// pixels it covers; one the camera is inside (avatar facelights in a crowd, mostly) costs a full screen
// pass: 16 point lights share one, every spotlight gets its own.
namespace
{
    struct FSLightStats
    {
        U64 mFrames = 0;
        U64 mBoxPoint = 0;      // camera outside the box: box volume (batched or one by one)
        U64 mBoxSpot = 0;
        U64 mInsidePoint = 0;   // camera inside the box: full screen
        U64 mInsidePasses = 0;  // full screen passes for those point lights
        U64 mInsideSpot = 0;    // one full screen pass each
        // FSPerfBatchedSpotLights: of the box and inside spotlights above, those drawn batched
        U64 mBatchedSpot = 0;
        U64 mBatchedSpotGroups = 0; // texture and inside/outside groups
        U64 mBatchedSpotDraws = 0;  // instanced draws
        F64 mLast = 0.0;
    };
    FSLightStats sFSLightStats;

    void fs_log_light_stats()
    {
        FSLightStats& st = sFSLightStats;
        ++st.mFrames;
        const F64 now = LLFrameTimer::getElapsedSeconds();
        if (st.mLast == 0.0)
        {
            st.mLast = now;
        }
        if (now - st.mLast < 10.0)
        {
            return;
        }
        const F64 f = (F64)llmax(st.mFrames, (U64)1);
        LL_INFOS("FSLights") << llformat("Local lights per frame over %llu frames: box point %.1f, box spot %.1f; "
                                         "camera inside: point %.1f in %.1f full screen passes, spot %.1f (with FSPerfBatchedSpotLights batched with the others and only shadowed ones a full screen pass each, "
                                         "else a full screen pass each); "
                                         "of the spots, batched %.1f in %.1f groups, %.1f instanced draws",
                                         (unsigned long long)st.mFrames, st.mBoxPoint / f, st.mBoxSpot / f,
                                         st.mInsidePoint / f, st.mInsidePasses / f, st.mInsideSpot / f,
                                         st.mBatchedSpot / f, st.mBatchedSpotGroups / f, st.mBatchedSpotDraws / f)
                             << LL_ENDL;
        st = FSLightStats();
        st.mLast = now;
    }
}
// </FS:Trish>

void LLPipeline::renderDeferredLighting()
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_PIPELINE;
    LL_PROFILE_GPU_ZONE("renderDeferredLighting");

    IDVolumetricClouds::instance().update(); // <ID:VolumetricClouds/>

    if (!sCull)
    {
        return;
    }

    llassert(!sRenderingHUDs);

    // <FS:Trish> FSRenderShadowFitDepth: the nearest and farthest depth in view, for the next frames' sun shadow splits
    if (mRT == &mMainRT && !gCubeSnapshot)
    {
        FSShadowDepthFit::reduce(mRT->deferredScreen, mScreenTriangleVB);
    }
    // </FS:Trish>

    // <FS:Trish> FSRenderVRSLighting: this frame's lighting rates from the finished G-buffer, before any
    // lighting pass binds its program (main view only; does nothing otherwise). The weather's ground layer is drawn
    // first, so the rates' check sees where it changes the surface (it needs no lighting; the call below keeps it).
    FSSnowPass::instance().renderEarly(mScreenTriangleVB);
    FSVRS::prepareLighting();
    // </FS:Trish>

    FSLightingFrame f; // <FS:Trish/> render-architecture 1c: what the stages below share
    F32& light_scale = f.light_scale;
    light_scale = 1.f;

    if (gCubeSnapshot)
    { //darken local lights when probe ambiance is above 1
        light_scale = mReflectionMapManager.mLightScale;
    }

    LLRenderTarget*& screen_target = f.screen_target;
    screen_target = &mRT->screen;
    // <FS:Trish> Light map has its own 8 bit target
    //LLRenderTarget* deferred_light_target = &mRT->deferredLight;
    LLRenderTarget*& deferred_light_target = f.deferred_light_target;
    deferred_light_target = &mRT->lightMap;
    // </FS:Trish>
    // <FS:Trish> FSPerfTiledSoftenLight: this light pass classified the screen's tiles (the skin scattering
    // below then draws over the avatar tiles only)
    bool& fs_tiles_classified = f.fs_tiles_classified;
    fs_tiles_classified = false;
    // </FS:Trish>

    {
        LL_PROFILE_ZONE_NAMED_CATEGORY_PIPELINE("deferred");
        LLViewerCamera*& camera = f.camera;
        camera = LLViewerCamera::getInstance();

        if (gPipeline.hasRenderType(LLPipeline::RENDER_TYPE_HUD))
        {
            gPipeline.toggleRenderType(LLPipeline::RENDER_TYPE_HUD);
        }

        gGL.setColorMask(true, true);

        // draw a cube around every light
        LLVertexBuffer::unbind();

        LLGLEnable cull(GL_CULL_FACE);
        LLGLEnable blend(GL_BLEND);

        glm::mat4& mat = f.mat;
        mat = get_current_modelview();

        setupHWLights();  // to set mSun/MoonDir;

        glm::vec4 tc(mSunDir);
        tc = mat * tc;
        mTransformedSunDir.set(tc);

        glm::vec4 tc_moon(mMoonDir);
        tc_moon = mat * tc_moon;
        mTransformedMoonDir.set(tc_moon);

        // <FS:Trish> render-architecture 1c: the stages, in order (the code moved unchanged)
        fsLightSunShadowAndAO(f);
        fsLightBlurLightMap(f);
        fsLightPhotoShadows(f);
        FSSnowPass::instance().render(mScreenTriangleVB); // Weather: the rain and the lying cover on the ground, for the two below
        fsLightSoften(f);
        fsLightLocalLights(f);
        FSSnowPass::instance().endLighting(); // Weather: this lighting pass's ground layer done
        // </FS:Trish>

        gGL.setColorMask(true, true);
    }

    fs_render_skin_sss(screen_target, fs_tiles_classified); // <FS:Trish/>

    // <ID:VolumetricClouds>
    if (IDVolumetricClouds::instance().isActive())
    {
        LL_PROFILE_GPU_ZONE("volumetric clouds");
        IDVolumetricClouds::instance().render(screen_target, &mRT->deferredScreen);
    }
    // </ID:VolumetricClouds>

    // <FS:Trish> FSNameTagIgnoreAlpha: the depth snapshot is taken in renderGeomPostDeferred now, after the
    // fullbright pools (fs_take_tag_depth)
    // </FS:Trish>

    FSFrameHooks::run(FSFramePoint::BeforeForward, *this, FSFrameData::get().mActive && FSFrameData::isMainView(*this, *LLViewerCamera::getInstance())); // <FS:Trish/> render-architecture

    fsLightRlvSphereDepth(f); // <FS:Trish/> render-architecture 1c

    fsLightForwardPass(f); // <FS:Trish/> render-architecture 1c

    screen_target->flush();

    if (!gCubeSnapshot)
    {
        // this is the end of the 3D scene render, grab a copy of the modelview and projection
        // matrix for use in off-by-one-frame effects in the next frame
        for (U32 i = 0; i < 16; i++)
        {
            gGLLastModelView[i] = gGLModelView[i];
            gGLLastProjection[i] = gGLProjection[i];
        }
    }
    gGL.setColorMask(true, true);
}

// The sun's shadow and SSAO into the light map, screen-space shadows
void LLPipeline::fsLightSunShadowAndAO(FSLightingFrame& f)
{
    LLRenderTarget*& deferred_light_target = f.deferred_light_target;
    glm::mat4& mat = f.mat;
    if ((RenderDeferredSSAO && !gCubeSnapshot) || RenderShadowDetail > 0)
    {
        LL_PROFILE_GPU_ZONE("sun program");
        deferred_light_target->bindTarget();
        {  // paint shadow/SSAO light map (direct lighting lightmap)
            LL_PROFILE_ZONE_NAMED_CATEGORY_PIPELINE("renderDeferredLighting - sun shadow");
            FS_RECORD_BLOCK_TIME(FTM_FS_LIGHT_SUN); // <FS:Trish/>

            // The existing shadow-only variant also covers zero-strength SSAO, without
            // adding a per-fragment branch to the normal SSAO shader.
            // <FS:Trish> PCSS soft shadows are built into gDeferredSunProgram alone, so with them on
            // zero-strength SSAO keeps that program (its SSAO term is then a no-op)
            const bool skip_ssao = gCubeSnapshot || (RenderDeferredSSAO && RenderSSAOFactor == 0.f && !(RenderShadowPCSS && RenderShadowDetail > 0));
            // </FS:Trish>
            LLGLSLShader& sun_shader = skip_ssao ? gDeferredSunProbeProgram : gDeferredSunProgram;
            // <FS:Trish> Half-resolution GTAO; zero-strength SSAO skips it as it skips stock SSAO
            // (PCSS keeps the SSAO program then, its AO term unused)
            //LLRenderTarget* fs_gtao_half = (skip_ssao || RenderSSAOFactor == 0.f) ? nullptr : fs_render_gtao_half(deferred_light_target);
            // FSRenderGTAOFromSSGI: from the bent normal and indirect light walk when it carries GTAO (attachment 2 of its
            // target), run here early for the soften pass to take; only with the soften pass's atmospherics on, which
            // is where that walk's result is read
            LLRenderTarget* fs_gtao_half = nullptr;
            U32 fs_gtao_index = 0;
            if (!(skip_ssao || RenderSSAOFactor == 0.f))
            {
                if (RenderDeferredAtmospheric)
                {
                    fs_gtao_half = fs_render_gtao_from_indirect(deferred_light_target, f.screen_target, f.fs_indirect);
                    f.fs_indirect_done = f.fs_indirect != nullptr;
                    fs_gtao_index = fs_gtao_half ? 2 : 0;
                }
                if (!fs_gtao_half)
                {
                    fs_gtao_half = fs_render_gtao_half(deferred_light_target);
                }
            }
            // </FS:Trish>
            // <FS:Trish> FSRenderShadowScreenFilter: the light map plus penumbra target pair, made
            // before the program binds its textures
            FSShadowScreenFilter::beginSunPass(sun_shader, *deferred_light_target, fs_light_map_blurred());
            // </FS:Trish>
            bindDeferredShader(sun_shader, deferred_light_target);
            FSShadowScreenFilter::bindSun(sun_shader); // <FS:Trish/>

            // A projector slot with no shadow-casting light is never read back (see
            // PROJECTOR_SHADOW_INDEX in setupSpotLight), so let the shader skip its PCF taps.
            static LLStaticHashedString sSpotShadowInactive("spot_shadow_inactive");
            sun_shader.uniform2i(sSpotShadowInactive,
                                 mShadowSpotLight[0].isNull() ? 1 : 0,
                                 mShadowSpotLight[1].isNull() ? 1 : 0);

            fs_bind_sun_shadow_extras(sun_shader, mat); // <FS:Trish/> cloud shadows, smooth fade
            fs_bind_shadow_slope_bias(sun_shader); // <FS:Trish/> FSRenderShadowSlopeBias
            // <FS:Trish> FSPerfSunShadowSkipBackFaces: no shadow lookup on plain surfaces facing well away from the sun
            static LLCachedControl<bool> fs_sun_back_skip(gSavedSettings, "FSPerfSunShadowSkipBackFaces", true);
            static LLStaticHashedString sSunBackSkip("fs_sun_back_skip");
            sun_shader.uniform1i(sSunBackSkip, fs_sun_back_skip ? 1 : 0);
            // </FS:Trish>
            // <FS:Trish> GTAO search radius (metres) and visibility exponent; only a sun
            // program built with FS_GTAO has these uniforms
            static LLCachedControl<bool> fs_gtao(gSavedSettings, "FSRenderGTAO", false);
            if (fs_gtao)
            {
                static LLCachedControl<F32> fs_gtao_radius(gSavedSettings, "FSRenderGTAORadius", 1.f);
                static LLCachedControl<F32> fs_gtao_intensity(gSavedSettings, "FSRenderGTAOIntensity", 1.5f);
                static LLStaticHashedString sGTAORadius("fs_gtao_radius");
                static LLStaticHashedString sGTAOIntensity("fs_gtao_intensity");
                sun_shader.uniform1f(sGTAORadius, llclamp((F32)fs_gtao_radius, 0.05f, 10.f));
                sun_shader.uniform1f(sGTAOIntensity, llclamp((F32)fs_gtao_intensity, 0.1f, 8.f));
                fs_bind_gtao_half(sun_shader, fs_gtao_half, fs_gtao_index);
            }
            // </FS:Trish>

            mScreenTriangleVB->setBuffer();
            // <FS:Trish> The sun shaders write every pixel of the full screen triangle (blend off, depth always)
            //glClearColor(1, 1, 1, 1);
            //deferred_light_target->clear(GL_COLOR_BUFFER_BIT);
            //glClearColor(0, 0, 0, 0);
            // </FS:Trish>

            sun_shader.uniform2f(LLShaderMgr::DEFERRED_SCREEN_RES,
                                          (GLfloat)deferred_light_target->getWidth(),
                                          (GLfloat)deferred_light_target->getHeight());

            // <Vulkanstorm> PCSS: the shadowing light's angular size, L = 2 tan(half angle):
            // the physical sun (0.53 degrees) times the sky's sun scale times
            // RenderShadowPCSSLightSize; the moon uses the same size
            if (RenderShadowPCSS && !gCubeSnapshot)
            {
                static const F32 sun_angular_size = 2.f * tanf(0.5f * 0.53f * DEG_TO_RAD);
                LLSettingsSky::ptr_t sky = LLEnvironment::instance().getCurrentSky();
                const F32 sun_scale = sky ? sky->getSunScale() : 1.f;
                sun_shader.uniform1f(LLShaderMgr::DEFERRED_SHADOW_LIGHT_SIZE, sun_angular_size * sun_scale * RenderShadowPCSSLightSize);
            }
            // the blocker search reads cascades 0-1 and both spot maps a second time as
            // plain depth, through a sampler object (only the PCSS sun program has these units)
            const bool pcss_depth_fetch = RenderShadowPCSS && !gCubeSnapshot && gGLManager.mGLVersion >= 3.29f;
            if (pcss_depth_fetch)
            {
                bindShadowDepthFetch(sun_shader, true);
            }
            // </Vulkanstorm>

            {
                LLGLDisable   blend(GL_BLEND);
                LLGLDepthTest depth(GL_TRUE, GL_FALSE, GL_ALWAYS);
                FSVRSLightingScope fs_vrs(*deferred_light_target); // <FS:Trish/> FSRenderVRSLighting: this draw only
                mScreenTriangleVB->drawArrays(LLRender::TRIANGLES, 0, 3);
            }

            if (pcss_depth_fetch)
            {
                bindShadowDepthFetch(sun_shader, false); // <Vulkanstorm/> PCSS: release the units and the sampler
            }
            // <FS:Trish> Unbind what unbindDeferredShader doesn't know about: the GTAO occlusion
            // map and the cloud shadow noise
            sun_shader.disableTexture(LLShaderMgr::OCCLUSION_MAP);
            fs_unbind_sun_shadow_extras(sun_shader);
            // </FS:Trish>
            unbindDeferredShader(sun_shader);
            FSShadowScreenFilter::endSunPass(); // <FS:Trish/>
            // <FS:Trish> FSRenderScreenSpaceShadows: short contact shadows from the depth buffer, multiplied
            // into the light map's sun channel before its blur. The main view only.
            if (mRT == &mMainRT && !gCubeSnapshot)
            {
                const LLEnvironment& fs_environment = LLEnvironment::instance();
                if (fs_environment.getIsSunUp() || fs_environment.getIsMoonUp())
                {
                    const LLVector4& fs_dir = fs_environment.getIsSunUp() ? mTransformedSunDir : mTransformedMoonDir;
                    FSScreenSpaceShadows::render(*deferred_light_target, mRT->deferredScreen, mScreenTriangleVB,
                                                 LLVector3(fs_dir.mV[VX], fs_dir.mV[VY], fs_dir.mV[VZ]));
                }
            }
            // </FS:Trish>
        }
        deferred_light_target->flush();
    }
}

// The light map's blur (SSAO and PCSS denoise)
void LLPipeline::fsLightBlurLightMap(FSLightingFrame& f)
{
    LLRenderTarget*& screen_target = f.screen_target;
    LLRenderTarget*& deferred_light_target = f.deferred_light_target;
    // <Vulkanstorm> PCSS: the blur is the denoiser of the rotated shadow kernel, so it runs
    // without SSAO too, and a blur size of 0 skips both passes. Unchanged with PCSS off.
    const bool pcss_shadows = RenderShadowPCSS && RenderShadowDetail > 0;
    // <FS:Trish> Keep the existing blur size 0 skip with PCSS off as well
    //const bool blur_light_map = pcss_shadows ? RenderShadowBlurSize > 0.f : RenderDeferredSSAO;
    //if (RenderDeferredSSAO && !gCubeSnapshot && RenderShadowBlurSize != 0.f)
    const bool blur_light_map = (pcss_shadows || RenderDeferredSSAO) && RenderShadowBlurSize != 0.f;
    // </FS:Trish>
    if (blur_light_map && !gCubeSnapshot)
    // </Vulkanstorm>
    {
        // soften direct lighting lightmap
        LL_PROFILE_ZONE_NAMED_CATEGORY_PIPELINE("renderDeferredLighting - soften shadow");
        FS_RECORD_BLOCK_TIME(FTM_FS_LIGHT_SOFTEN); // <FS:Trish/>
        LL_PROFILE_GPU_ZONE("soften shadow");
        // blur lightmap
        screen_target->bindTarget();
        // <FS:Trish> The blur writes every pixel of the full screen triangle
        //glClearColor(1, 1, 1, 1);
        //screen_target->clear(GL_COLOR_BUFFER_BIT);
        //glClearColor(0, 0, 0, 0);
        // </FS:Trish>

        bindDeferredShader(gDeferredBlurLightProgram);

        LLVector3 go = RenderShadowGaussian;
        const U32 kern_length = 4;
        F32       blur_size = RenderShadowBlurSize;
        F32       dist_factor = RenderShadowBlurDistFactor;

        // sample symmetrically with the middle sample falling exactly on 0.0
        F32 x = 0.f;

        LLVector3 gauss[32];  // xweight, yweight, offset

        for (U32 i = 0; i < kern_length; i++)
        {
            gauss[i].mV[0] = llgaussian(x, go.mV[0]);
            gauss[i].mV[1] = llgaussian(x, go.mV[1]);
            gauss[i].mV[2] = x;
            x += 1.f;
        }

        gDeferredBlurLightProgram.uniform2f(sDelta, 1.f, 0.f);
        gDeferredBlurLightProgram.uniform1f(sDistFactor, dist_factor);
        gDeferredBlurLightProgram.uniform3fv(sKern, kern_length, gauss[0].mV);
        gDeferredBlurLightProgram.uniform1f(sKernScale, blur_size * (kern_length / 2.f - 0.5f));
        FSShadowScreenFilter::bindBlur(gDeferredBlurLightProgram, false); // <FS:Trish/> sun shadow over its penumbra

        {
            LLGLDisable   blend(GL_BLEND);
            LLGLDepthTest depth(GL_TRUE, GL_FALSE, GL_ALWAYS);
            mScreenTriangleVB->setBuffer();
            mScreenTriangleVB->drawArrays(LLRender::TRIANGLES, 0, 3);
        }

        screen_target->flush();
        FSShadowScreenFilter::unbindBlur(); // <FS:Trish/>
        unbindDeferredShader(gDeferredBlurLightProgram);

        bindDeferredShader(gDeferredBlurLightProgram, screen_target);

        deferred_light_target->bindTarget();

        gDeferredBlurLightProgram.uniform2f(sDelta, 0.f, 1.f);
        // <FS:Trish> FSRenderShadowScreenFilter: the second pass, and with the temporal option the
        // light map plus history target pair
        FSShadowScreenFilter::beginBlurSecond(*deferred_light_target);
        FSShadowScreenFilter::bindBlur(gDeferredBlurLightProgram, true);
        // </FS:Trish>

        {
            LLGLDisable   blend(GL_BLEND);
            LLGLDepthTest depth(GL_TRUE, GL_FALSE, GL_ALWAYS);
            mScreenTriangleVB->setBuffer();
            mScreenTriangleVB->drawArrays(LLRender::TRIANGLES, 0, 3);
        }
        // <FS:Trish> FSRenderShadowScreenFilter
        FSShadowScreenFilter::unbindBlur();
        FSShadowScreenFilter::endBlurSecond();
        // </FS:Trish>
        deferred_light_target->flush();
        unbindDeferredShader(gDeferredBlurLightProgram);
    }
}

// FSRenderPhotoShadows: this frame's sun shadow blended with the frames before it
void LLPipeline::fsLightPhotoShadows(FSLightingFrame& f)
{
    LLRenderTarget*& deferred_light_target = f.deferred_light_target;
    // <FS:Trish> FSRenderPhotoShadows: this frame's sun shadow blended with the frames before it
    if (mRT == &mMainRT && !gCubeSnapshot && !isAvatarOnlyRender() && FSPhotoShadows::frameActive() &&
        ((RenderDeferredSSAO && !gCubeSnapshot) || RenderShadowDetail > 0))
    {
        FSPhotoShadows::accumulate(*deferred_light_target, mRT->deferredScreen, mScreenTriangleVB);
    }
    // </FS:Trish>
}

// Sun, sky and probes: the soften pass (tiled or full screen), its clustered lights
void LLPipeline::fsLightSoften(FSLightingFrame& f)
{
    F32& light_scale = f.light_scale;
    LLRenderTarget*& screen_target = f.screen_target;
    bool& fs_tiles_classified = f.fs_tiles_classified;
    LLViewerCamera*& camera = f.camera;
    glm::mat4& mat = f.mat;
    bool& fs_cl_collected = f.fs_cl_collected;
    screen_target->bindTarget();
    // clear color buffer here - zeroing alpha (glow) is important or it will accumulate against sky
    glClearColor(0, 0, 0, 0);
    // <FS:Trish> softenLight writes every pixel including alpha = 0, only clear when it doesn't run
    //screen_target->clear(GL_COLOR_BUFFER_BIT);
    if (!RenderDeferredAtmospheric)
    {
        screen_target->clear(GL_COLOR_BUFFER_BIT);
    }
    // </FS:Trish>

    // <FS:Trish> FSPerfTiledClusteredLights: the main view's clustered point lights were collected before the
    // tiled sun pass (and lit by it when there were any); the local light loop below then leaves them alone
    fs_cl_collected = false;
    // </FS:Trish>

    if (RenderDeferredAtmospheric)
    {  // apply sunlight contribution
        FS_RECORD_BLOCK_TIME(FTM_FS_LIGHT_ATMOS); // <FS:Trish/>
        // <FS:Trish> FSPerfTiledSoftenLight: the program is chosen per tile class below
        //LLGLSLShader &soften_shader = gDeferredSoftenProgram;
        // </FS:Trish>

        // <FS:Trish> Bent normals and indirect light, before the soften program; the passes nest
        // their own targets and return to the screen
        // (already run in the AO stage when GTAO came from it, FSRenderGTAOFromSSGI)
        LLRenderTarget* fs_indirect = f.fs_indirect_done ? f.fs_indirect : fs_render_indirect(screen_target);
        // </FS:Trish>
        FSLightCaustics::render(*this, nullptr); // <FS:Trish/> FSRenderLightCaustics: its own target, back to the screen

        LL_PROFILE_ZONE_NAMED_CATEGORY_PIPELINE("renderDeferredLighting - atmospherics");
        // <FS:Trish> FSPerfTiledSoftenLight: the main view's screen tiles sorted by what their pixels need (GPU
        // zone "tile classify"), and the pass drawn once per class of tile, each with the build of the program
        // that leaves out what none of its pixels takes (fstiledsoften.h). Otherwise the full-screen pass once.
        const bool fs_tiled = mRT == &mMainRT && !gCubeSnapshot && FSTiledSoften::classify(mRT->deferredScreen, *screen_target);
        const U32 fs_soften_passes = fs_tiled ? (U32)FSTiledSoften::CLASS_COUNT : 1;
        fs_tiles_classified = fs_tiled;
        // </FS:Trish>
        // <FS:Trish> FSPerfTiledClusteredLights: the tile class programs light the clustered point lights too, in
        // place of their separate full screen pass (fsclusteredlights.h). The lights are collected here with the
        // local light loop's own tests, in its order, so the same lights land in the same lists; projectors and
        // spotlights stay with that loop. Should any light not be taken, nothing is merged and the loop collects
        // them again as before.
        bool fs_cl_lit = false;
        if (fs_tiled && FSClusteredLights::mergeWanted(gDeferredSoftenProgram) && FSTiledSoften::clusteredReady())
        {
            static LLCachedControl<S32> fs_cl_light_count(gSavedSettings, "RenderLocalLightCount", 256);
            if (fs_cl_light_count > 0 &&
                gFSClusteredLights.begin(mat, get_current_projection(), screen_target->getWidth(), screen_target->getHeight()) &&
                gFSClusteredLights.shading())
            {
                LL_PROFILE_ZONE_NAMED_CATEGORY_PIPELINE("renderDeferredLighting - clustered lights collect");
                bool fs_cl_all = true;
                S32 fs_cl_count = 0;
                for (light_set_t::iterator iter = mNearbyLights.begin(); iter != mNearbyLights.end(); ++iter)
                {
                    if (++fs_cl_count > fs_cl_light_count)
                    {
                        break; // the loop stops collecting lights here too
                    }
                    LLDrawable* drawablep = iter->drawable;
                    LLVOVolume* volume = drawablep->getVOVolume();
                    if (!volume || volume->isLightSpotlight())
                    {
                        continue; // spotlights take the projector paths
                    }
                    if (volume->isAttachment() && !sRenderAttachedLights)
                    {
                        continue;
                    }
                    LLVector4a center;
                    center.load3(drawablep->getPositionAgent().mV);
                    const F32* c = center.getF32ptr();
                    const F32 s = volume->getLightRadius() * 1.5f;
                    if (s <= 0.001f)
                    {
                        continue;
                    }
                    const LLColor3 col = volume->getLightLinearColor() * light_scale;
                    if (col.magVecSquared() < 0.001f)
                    {
                        continue;
                    }
                    LLVector4a sa;
                    sa.splat(s);
                    if (camera->AABBInFrustumNoFarClip(center, sa) == 0)
                    {
                        continue;
                    }
                    // No shadow map slot: merging is off while the clustered program samples them (mergeWanted)
                    if (!gFSClusteredLights.add(c, s, col, volume->getLightFalloff(DEFERRED_LIGHT_FALLOFF)))
                    {
                        fs_cl_all = false;
                        break;
                    }
                }
                fs_cl_collected = fs_cl_all;
                if (fs_cl_collected)
                {
                    // binned and uploaded as the separate pass would; false with no point light to light
                    fs_cl_lit = gFSClusteredLights.prepare();
                }
            }
        }
        // </FS:Trish>
        LL_PROFILE_GPU_ZONE("atmospherics");
        // <FS:Trish> Weather: lying snow, on for every tile or none: each program drawn below has the units.
        // The clustered variants count whether or not lights merge this frame, so lights coming into view
        // never switch the snow on and off.
        bool fs_snow_units = true;
        bool fs_trail_units = true; // the trail map's fourth unit: without it only the footprints are off
        for (U32 fs_pass = 0; fs_pass < fs_soften_passes; ++fs_pass)
        {
            LLGLSLShader* fs_tile_shader = fs_tiled ? FSTiledSoften::program(fs_pass) : nullptr;
            LLGLSLShader& fs_plain = fs_tile_shader ? *fs_tile_shader : gDeferredSoftenProgram;
            const S32 fs_plain_unit = fs_weather_first_unit(fs_plain, false);
            fs_snow_units = fs_snow_units && fs_snow_has_units(fs_plain, fs_plain_unit, fs_snow_units_needed(fs_plain));
            fs_trail_units = fs_trail_units && fs_snow_has_units(fs_plain, fs_plain_unit, 4);
            LLGLSLShader* fs_cl_shader = fs_tiled ? FSTiledSoften::program(fs_pass, true) : nullptr;
            const S32 fs_cl_unit = fs_cl_shader ? fs_weather_first_unit(*fs_cl_shader, true) : 0;
            fs_snow_units = fs_snow_units && (!fs_cl_shader || fs_snow_has_units(*fs_cl_shader, fs_cl_unit, fs_snow_units_needed(*fs_cl_shader)));
            fs_trail_units = fs_trail_units && (!fs_cl_shader || fs_snow_has_units(*fs_cl_shader, fs_cl_unit, 4));
            // Once: why the footprints are off with the snow on (the trail map takes the unit after the snow's three)
            static bool s_trail_units_logged = false;
            if (!fs_trail_units && fs_snow_units && !s_trail_units_logged && FSWeather::instance().snowTrails())
            {
                s_trail_units_logged = true;
                LL_INFOS("Weather") << "No texture unit for the trail map in " << fs_plain.mName << ": own samplers "
                                    << fs_plain.mActiveTextureChannels << ", clustered variant "
                                    << (fs_cl_shader ? fs_cl_shader->mActiveTextureChannels : -1)
                                    << ", the roof map on unit " << fs_plain_unit << " (clustered " << fs_cl_unit
                                    << "), the trail map needs that + 4 below "
                                    << llmin(gGLManager.mNumTextureImageUnits, (S32)LL_NUM_TEXTURE_LAYERS) << LL_ENDL;
            }
        }
        // </FS:Trish>
        // <FS:Trish> FSPerfTiledSoftenLight
        for (U32 fs_pass = 0; fs_pass < fs_soften_passes; ++fs_pass)
        {
        //LLGLSLShader* fs_tile_shader = fs_tiled ? FSTiledSoften::program(fs_pass) : nullptr;
        // FSPerfTiledClusteredLights: not in the sky tiles, which hold only sky pixels, far past any light's reach. The
        // merged program kept every G-buffer read there for the lights' code; the plain sky program drops them.
        const bool fs_cl_merge = fs_cl_lit && fs_pass != FSTiledSoften::CLASS_SKY;
        LLGLSLShader* fs_tile_shader = fs_tiled ? FSTiledSoften::program(fs_pass, fs_cl_merge) : nullptr;
        LLGLSLShader &soften_shader = fs_tile_shader ? *fs_tile_shader : gDeferredSoftenProgram;
        // </FS:Trish>
        bindDeferredShader(soften_shader);
        fs_bind_indirect(soften_shader, fs_indirect); // <FS:Trish/>

        static LLCachedControl<F32> ssao_scale(gSavedSettings, "RenderSSAOIrradianceScale", 0.5f);
        static LLCachedControl<F32> ssao_max(gSavedSettings, "RenderSSAOIrradianceMax", 0.25f);
        static LLStaticHashedString ssao_scale_str("ssao_irradiance_scale");
        static LLStaticHashedString ssao_max_str("ssao_irradiance_max");

        soften_shader.uniform1f(ssao_scale_str, ssao_scale);
        soften_shader.uniform1f(ssao_max_str, ssao_max);

        LLEnvironment &environment = LLEnvironment::instance();

        soften_shader.uniform1i(LLShaderMgr::SUN_UP_FACTOR, environment.getIsSunUp() ? 1 : 0);
        soften_shader.uniform3fv(LLShaderMgr::LIGHTNORM, 1, environment.getClampedLightNorm().mV);

        soften_shader.uniform4fv(LLShaderMgr::WATER_WATERPLANE, 1, LLDrawPoolAlpha::sWaterPlane.mV);
        fs_bind_water_caustics(soften_shader); // <FS:Trish/>
        fs_bind_wet_shore(soften_shader); // <FS:Trish/>
        // <FS:Trish> Weather: the roof map past the clustered light buffers' two units when they are merged, and past
        // FSRenderLightCaustics' unit when the program has it
        fs_bind_rain_ground(soften_shader, fs_weather_first_unit(soften_shader, fs_cl_merge && fs_tile_shader), fs_snow_units, fs_trail_units);
        // </FS:Trish>
        fs_bind_flash(soften_shader, true); // <FS:Trish/> Weather: thunder
        fs_bind_foliage(soften_shader); // <FS:Trish/>
        FSAvatarOcclusion::bind(soften_shader); // <FS:Trish/> capsules of the nearby avatars
        FSLightCaustics::bindSoften(soften_shader); // <FS:Trish/> FSRenderLightCaustics
        // <FS:Trish> FSPerfTiledClusteredLights: the point lights' data and cluster lists, on the two units past the
        // program's own samplers (the build checked they are free)
        if (fs_cl_merge && fs_tile_shader)
        {
            gFSClusteredLights.bindMerged(soften_shader);
        }
        // </FS:Trish>

        {
            LLGLDepthTest depth(GL_FALSE);
            LLGLDisable   blend(GL_BLEND);
            FSVRSLightingScope fs_vrs(*screen_target); // <FS:Trish/> FSRenderVRSLighting: this class's draw, or the full screen one

            // <FS:Trish> FSPerfTiledSoftenLight: this class's tiles, one indirect draw
            if (fs_tile_shader)
            {
                FSTiledSoften::draw(fs_pass);
            }
            else
            {
            // </FS:Trish>
            // full screen blit
            mScreenTriangleVB->setBuffer();
            mScreenTriangleVB->drawArrays(LLRender::TRIANGLES, 0, 3);
            } // <FS:Trish/>
        }

        // <FS:Trish> FSPerfTiledSoftenLight
        //unbindDeferredShader(gDeferredSoftenProgram);
        if (fs_cl_merge && fs_tile_shader)
        {
            gFSClusteredLights.unbindMerged(); // FSPerfTiledClusteredLights
        }
        FSLightCaustics::unbindSoften(); // FSRenderLightCaustics
        unbindDeferredShader(soften_shader);
        }
        // </FS:Trish>
    }
}

// Local lights: point, spot, projector, full screen and multi light passes
void LLPipeline::fsLightLocalLights(FSLightingFrame& f)
{
    static LLCachedControl<S32> local_light_count(gSavedSettings, "RenderLocalLightCount", 256);
    static LLCachedControl<S32> probe_level(gSavedSettings, "RenderReflectionProbeLevel", 0);

    if (local_light_count > 0 && (!gCubeSnapshot || probe_level > 0))
    {
        // render-architecture: the lists and flags its parts share (FSLocalLightsFrame), then one part per kind of
        // light, in the order they always ran
        FSLocalLightsFrame l;
        l.local_light_count = local_light_count;
        gGL.setSceneBlendType(LLRender::BT_ADD);
        l.psky = LLEnvironment::instance().getCurrentSky();

        if (!gCubeSnapshot)
        {
            //for (U32 i = 0; i < 2; i++)
            for (U32 i = 0; i < FS_MAX_SPOT_SHADOWS; i++) // <FS:Trish/>
            {
                mTargetShadowSpotLight[i] = NULL;
            }
        }

        // <FS:Trish> FSRenderGPUTimings: count the main view's lights only, not probe captures'
        static LLCachedControl<bool> fs_gpu_timings(gSavedSettings, "FSRenderGPUTimings", false);
        l.fs_count = (fs_gpu_timings && !gCubeSnapshot) ? 1 : 0;
        // FSPerfProbeFastLights: reflection probe faces use the clustered point lights and batched
        // spotlights too, where those are on for the main view (each face otherwise drew one light
        // volume per light). Both work from the current camera, projection and target.
        static LLCachedControl<bool> fs_probe_fast_lights(gSavedSettings, "FSPerfProbeFastLights", false);
        l.fs_fast_lights = !gCubeSnapshot || fs_probe_fast_lights;
        // </FS:Trish>

        LLVertexBuffer::unbind();

        fsLocalLightVolumes(f, l);          // point lights (volumes, batched, clustered); sorts the spotlights
        fsLocalQueueBatchedSpots(f, l);     // FSPerfBatchedSpotLights: shadow slot ranking, the unshadowed queued
        fsLocalSpotVolumes(f, l);           // projectors and spotlights the camera is outside
        fsLocalFullscreenLights(f, l);      // lights the camera is inside
        fsLocalFlushBatchedSpots(f, l);     // FSPerfBatchedSpotLights: the queued ones, instanced

        // <FS:Trish> FSRenderGPUTimings: one main view frame counted
        if (l.fs_count)
        {
            fs_log_light_stats();
        }
        // </FS:Trish>
    }
}

// render-architecture 1c: local lights, point lights: light volumes, batched or clustered; spotlights sorted into spot_lights and fullscreen_spot_lights
void LLPipeline::fsLocalLightVolumes(FSLightingFrame& f, FSLocalLightsFrame& l)
{
    F32& light_scale = f.light_scale;
    LLRenderTarget*& screen_target = f.screen_target;
    LLViewerCamera*& camera = f.camera;
    glm::mat4& mat = f.mat;
    bool& fs_cl_collected = f.fs_cl_collected;
    std::list<LLVector4>& fullscreen_lights = l.fullscreen_lights;
    LLDrawable::drawable_list_t& spot_lights = l.spot_lights;
    LLDrawable::drawable_list_t& fullscreen_spot_lights = l.fullscreen_spot_lights;
    std::shared_ptr<LLSettingsSky>& psky = l.psky;
    std::list<LLVector4>& light_colors = l.light_colors;
    std::list<S32>& fs_light_slots = l.fs_light_slots;
    const U64 fs_count = l.fs_count;
    const bool fs_fast_lights = l.fs_fast_lights;
    const S32 local_light_count = l.local_light_count;
    {
        LL_PROFILE_ZONE_NAMED_CATEGORY_PIPELINE("renderDeferredLighting - local lights");
        FS_RECORD_BLOCK_TIME(FTM_FS_LIGHT_LOCAL); // <FS:Trish/>
        LL_PROFILE_GPU_ZONE("local lights");
        // <FS:Trish> Bound at the first light that takes this path (fs_bind_light_program): with the
        // clustered or batched lights on, often none does
        //bindDeferredShader(gDeferredLightProgram);
        //gDeferredLightProgram.uniform1i(LLShaderMgr::CLASSIC_MODE, (psky->canAutoAdjust()) ? 1 : 0); // <FS:Trish/> once, not per light
        bool fs_light_program_bound = false;
        bool fs_lls_bound = false; // FSRenderLocalLightShadows: the program samples the shadow maps
        static LLStaticHashedString s_fs_lls_slot("fs_lls_slot");
        auto fs_bind_light_program = [&]()
        {
            if (!fs_light_program_bound)
            {
                fs_light_program_bound = true;
                bindDeferredShader(gDeferredLightProgram);
                gDeferredLightProgram.uniform1i(LLShaderMgr::CLASSIC_MODE, (psky->canAutoAdjust()) ? 1 : 0); // once, not per light
                fs_lls_bound = gFSPointLightShadows.bind(gDeferredLightProgram, gDeferredLightProgram.mActiveTextureChannels);
                fs_bind_light_snow(gDeferredLightProgram); // <FS:Trish/> Weather: the weather pass's ground layer
                mCubeVB->setBuffer();
            }
        };
        // FSRenderLocalLightShadows: what the light programs sample in this pass, and the main
        // view's point lights ranked for next frame's shadow maps
        gFSPointLightShadows.beginLightPass(camera->getOrigin());
        // </FS:Trish>
        const bool fs_batch_lights = gFSPointLightBatch.begin(); // <FS:Trish/> FSPerfBatchedLocalLights
        // <FS:Trish> FSRenderClusteredLights: the main view's point lights are handed over and
        // shaded together after the loop; probe captures keep the stock passes. The point
        // light glow (FSRenderPointLightScatter) takes the same lights, drawn or not.
        // FSPerfTiledClusteredLights: not when the tiled sun pass collected them already (fs_cl_collected)
        const bool fs_clustered = !fs_cl_collected && fs_fast_lights &&
            gFSClusteredLights.begin(mat, get_current_projection(), screen_target->getWidth(), screen_target->getHeight(), gCubeSnapshot);
        // </FS:Trish>

        if (mCubeVB.isNull())
        {
            mCubeVB = ll_create_cube_vb(LLVertexBuffer::MAP_VERTEX);
        }

        //mCubeVB->setBuffer(); // <FS:Trish/> with the program (fs_bind_light_program)

        LLGLDepthTest depth(GL_TRUE, GL_FALSE);
        // mNearbyLights already includes distance calculation and excludes muted avatars.
        // It is calculated from mLights
        // mNearbyLights also provides fade value to gracefully fade-out out of range lights
        S32 count = 0;
        { // <FS:Trish> The loop's own time: the clustered binning and upload after it are timed apart
        FS_RECORD_BLOCK_TIME(FTM_FS_LIGHT_LOCAL_LOOP);
        // </FS:Trish>
        for (light_set_t::iterator iter = mNearbyLights.begin(); iter != mNearbyLights.end(); ++iter)
        {
            count++;
            if (count > local_light_count)
            { //stop collecting lights once we hit the limit
                break;
            }

            LLDrawable * drawablep = iter->drawable;
            LLVOVolume * volume = drawablep->getVOVolume();
            if (!volume)
            {
                continue;
            }

            if (volume->isAttachment())
            {
                if (!sRenderAttachedLights)
                {
                    continue;
                }
            }

            LLVector4a center;
            center.load3(drawablep->getPositionAgent().mV);
            const F32 *c = center.getF32ptr();
            F32        s = volume->getLightRadius() * 1.5f;

            // <FS:Beq> relocated above colour calc for early exit on small lights
            if (s <= 0.001f)
            {
                continue;
            }
            // </FS:Beq>
            // send light color to shader in linear space
            LLColor3 col = volume->getLightLinearColor() * light_scale;

            if (col.magVecSquared() < 0.001f)
            {
                continue;
            }
            // <FS:Beq> relocated above colour calc for early exit on small lights
            // if (s <= 0.001f)
            // {
            //     continue;
            // }
            // </FS:Beq>
            // <FS:Trish> FSRenderLocalLightShadows: ranked for the shadow maps in view or not, so that
            // turning the camera doesn't hand the maps from one light to another
            if (!volume->isLightSpotlight())
            {
                //gFSPointLightShadows.rank(drawablep, drawablep->getPositionAgent(), s, col);
                gFSPointLightShadows.rank(drawablep, LLVector3(c), s, col); // the position just taken above
            }
            // </FS:Trish>
            LLVector4a sa;
            sa.splat(s);
            if (camera->AABBInFrustumNoFarClip(center, sa) == 0)
            {
                continue;
            }
            // <FS:Trish> A reflection probe or mirror face draws nothing past its far plane
            // (RenderReflectionProbeDrawDistance, 64 m), so a light that can't reach that far lights nothing
            // in it; the test above ignores the far plane, and every face still set up projector matrices and
            // binned point lights from across the region
            if (gCubeSnapshot)
            {
                const F32 reach = camera->getFar() + s;
                if (dist_vec_squared(LLVector3(c), camera->getOrigin()) > reach * reach)
                {
                    continue;
                }
            }
            // </FS:Trish>

            sVisibleLightCount++;

            // <FS:Trish> FSRenderLocalLightShadows: its shadow map slot if it has one
            const S32 fs_lls_slot = volume->isLightSpotlight() ? -1 : gFSPointLightShadows.slotOf(drawablep);
            // </FS:Trish>

            if (camera->getOrigin().mV[0] > c[0] + s + 0.2f || camera->getOrigin().mV[0] < c[0] - s - 0.2f ||
                camera->getOrigin().mV[1] > c[1] + s + 0.2f || camera->getOrigin().mV[1] < c[1] - s - 0.2f ||
                camera->getOrigin().mV[2] > c[2] + s + 0.2f || camera->getOrigin().mV[2] < c[2] - s - 0.2f)
            {  // draw box if camera is outside box
                if (volume->isLightSpotlight())
                {
                    drawablep->getVOVolume()->updateSpotLightPriority();
                    spot_lights.push_back(drawablep);
                    sFSLightStats.mBoxSpot += fs_count; // <FS:Trish/>
                    continue;
                }
                sFSLightStats.mBoxPoint += fs_count; // <FS:Trish/>

                // <FS:Trish> Clustered: shaded with the others after the loop (kept for the glow either way)
                if (fs_cl_collected)
                {
                    continue; // FSPerfTiledClusteredLights: collected and lit with the tiled sun pass
                }
                if (fs_clustered && gFSClusteredLights.add(c, s, col, volume->getLightFalloff(DEFERRED_LIGHT_FALLOFF), fs_lls_slot))
                {
                    continue;
                }
                // </FS:Trish>

                // <FS:Trish> Batched: queue the light, drawn instanced after the loop. A light with a shadow
                // map takes the stock light volume below, which samples it.
                if (fs_batch_lights && fs_lls_slot < 0)
                {
                    gFSPointLightBatch.add(c, s, col, volume->getLightFalloff(DEFERRED_LIGHT_FALLOFF));
                    continue;
                }
                // </FS:Trish>

                fs_bind_light_program(); // <FS:Trish/>
                // <FS:Trish> FSRenderLocalLightShadows
                if (fs_lls_bound)
                {
                    gDeferredLightProgram.uniform1i(s_fs_lls_slot, fs_lls_slot);
                }
                // </FS:Trish>
                gDeferredLightProgram.uniform3fv(LLShaderMgr::LIGHT_CENTER, 1, c);
                gDeferredLightProgram.uniform1f(LLShaderMgr::LIGHT_SIZE, s);
                gDeferredLightProgram.uniform3fv(LLShaderMgr::DIFFUSE_COLOR, 1, col.mV);
                gDeferredLightProgram.uniform1f(LLShaderMgr::LIGHT_FALLOFF, volume->getLightFalloff(DEFERRED_LIGHT_FALLOFF));
                //gDeferredLightProgram.uniform1i(LLShaderMgr::CLASSIC_MODE, (psky->canAutoAdjust()) ? 1 : 0); // <FS:Trish/> set once after the bind

                gGL.syncMatrices();

                mCubeVB->drawRange(LLRender::TRIANGLE_FAN, 0, 7, 8, get_box_fan_indices(camera, center));
            }
            else
            {
                if (volume->isLightSpotlight())
                {
                    drawablep->getVOVolume()->updateSpotLightPriority();
                    fullscreen_spot_lights.push_back(drawablep);
                    sFSLightStats.mInsideSpot += fs_count; // <FS:Trish/>
                    continue;
                }
                sFSLightStats.mInsidePoint += fs_count; // <FS:Trish/>

                // <FS:Trish> Clustered: shaded with the others after the loop (kept for the glow either way)
                if (fs_cl_collected)
                {
                    continue; // FSPerfTiledClusteredLights: collected and lit with the tiled sun pass
                }
                if (fs_clustered && gFSClusteredLights.add(c, s, col, volume->getLightFalloff(DEFERRED_LIGHT_FALLOFF), fs_lls_slot))
                {
                    continue;
                }
                // </FS:Trish>

                glm::vec3 tc(center);
                tc = mul_mat4_vec3(mat, tc);

                fullscreen_lights.push_back(LLVector4(tc.x, tc.y, tc.z, s));
                light_colors.push_back(LLVector4(col.mV[0], col.mV[1], col.mV[2], volume->getLightFalloff(DEFERRED_LIGHT_FALLOFF)));
                fs_light_slots.push_back(fs_lls_slot); // <FS:Trish/>
            }
        }
        } // <FS:Trish/> the loop's time

        // Bookmark comment to allow searching for mSpecialRenderMode == 3 (avatar edit mode),
        // prev site of appended deferred character light, removed by SL-13522 09/20

        // <FS:Trish> Only if a light bound it
        //unbindDeferredShader(gDeferredLightProgram);
        if (fs_light_program_bound)
        {
            if (fs_lls_bound)
            {
                gFSPointLightShadows.unbind();
            }
            unbindDeferredShader(gDeferredLightProgram);
        }
        gFSPointLightShadows.endLightPass(); // FSRenderLocalLightShadows: the lights for next frame's maps
        // </FS:Trish>

        // <FS:Trish> Draw the queued point lights: one upload, one instanced draw per 512
        if (fs_batch_lights)
        {
            gFSPointLightBatch.flush(camera);
        }
        // </FS:Trish>

        // <FS:Trish> FSRenderClusteredLights: every handed over point light in one full screen pass
        if (fs_clustered)
        {
            gFSClusteredLights.flush(mScreenTriangleVB);
        }
        // </FS:Trish>
    }
}

// render-architecture 1c: local lights, FSPerfBatchedSpotLights: ranking for next frame's shadow slots, unshadowed spotlights queued
void LLPipeline::fsLocalQueueBatchedSpots(FSLightingFrame& f, FSLocalLightsFrame& l)
{
    F32& light_scale = f.light_scale;
    LLRenderTarget*& screen_target = f.screen_target;
    LLViewerCamera*& camera = f.camera;
    glm::mat4& mat = f.mat;
    bool& fs_cl_collected = f.fs_cl_collected;
    std::list<LLVector4>& fullscreen_lights = l.fullscreen_lights;
    LLDrawable::drawable_list_t& spot_lights = l.spot_lights;
    LLDrawable::drawable_list_t& fullscreen_spot_lights = l.fullscreen_spot_lights;
    std::shared_ptr<LLSettingsSky>& psky = l.psky;
    std::list<LLVector4>& light_colors = l.light_colors;
    std::list<S32>& fs_light_slots = l.fs_light_slots;
    const U64 fs_count = l.fs_count;
    const bool fs_fast_lights = l.fs_fast_lights;
    const S32 local_light_count = l.local_light_count;
    // <FS:Trish> FSPerfBatchedSpotLights: the spotlights without a shadow slot are queued here and
    // drawn instanced after the stock loops, which keep the shadowed ones. Every light is first
    // ranked for next frame's shadow slots in the stock order (box lights, then the camera-inside
    // ones), exactly as setupSpotLight would have ranked it, and the stock loops skip that step.
    // Reflection probe captures keep the stock path throughout.
    // (and the probe faces with FSPerfProbeFastLights: ranking does nothing in them, as in setupSpotLight)
    l.fs_batch_spots = fs_fast_lights && gFSSpotLightBatch.begin();
        const bool fs_batch_spots = l.fs_batch_spots;
    if (fs_batch_spots)
    {
        for (const LLPointer<LLDrawable>& drawablep : spot_lights)
        {
            fsRankSpotShadowCandidate(drawablep.get());
        }
        for (const LLPointer<LLDrawable>& drawablep : fullscreen_spot_lights)
        {
            fsRankSpotShadowCandidate(drawablep.get());
        }

        auto fs_queue_spots = [&](LLDrawable::drawable_list_t& lights, bool inside)
        {
            for (LLDrawable::drawable_list_t::iterator iter = lights.begin(); iter != lights.end();)
            {
                if (fsHasSpotShadowSlot(iter->get()))
                {
                    ++iter;
                    continue;
                }
                sVisibleLightCount++;
                LLVOVolume* volume = (*iter)->getVOVolume();
                // send light color to shader in linear space, as the stock loops do
                gFSSpotLightBatch.add(iter->get(), inside, volume->getLightLinearColor() * light_scale,
                                      volume->getLightFalloff(DEFERRED_LIGHT_FALLOFF));
                iter = lights.erase(iter);
            }
        };
        fs_queue_spots(spot_lights, false);
        fs_queue_spots(fullscreen_spot_lights, true);
    }
    // </FS:Trish>
}

// render-architecture 1c: local lights, projectors and spotlights the camera is outside
void LLPipeline::fsLocalSpotVolumes(FSLightingFrame& f, FSLocalLightsFrame& l)
{
    F32& light_scale = f.light_scale;
    LLRenderTarget*& screen_target = f.screen_target;
    LLViewerCamera*& camera = f.camera;
    glm::mat4& mat = f.mat;
    bool& fs_cl_collected = f.fs_cl_collected;
    std::list<LLVector4>& fullscreen_lights = l.fullscreen_lights;
    LLDrawable::drawable_list_t& spot_lights = l.spot_lights;
    LLDrawable::drawable_list_t& fullscreen_spot_lights = l.fullscreen_spot_lights;
    std::shared_ptr<LLSettingsSky>& psky = l.psky;
    std::list<LLVector4>& light_colors = l.light_colors;
    std::list<S32>& fs_light_slots = l.fs_light_slots;
    const U64 fs_count = l.fs_count;
    const bool fs_fast_lights = l.fs_fast_lights;
    const S32 local_light_count = l.local_light_count;
    const bool fs_batch_spots = l.fs_batch_spots;
    if (!spot_lights.empty())
    {
        LL_PROFILE_ZONE_NAMED_CATEGORY_PIPELINE("renderDeferredLighting - projectors");
        FS_RECORD_BLOCK_TIME(FTM_FS_LIGHT_PROJECTORS); // <FS:Trish/>
        LL_PROFILE_GPU_ZONE("projectors");
        LLGLDepthTest depth(GL_TRUE, GL_FALSE);
        bindDeferredShader(gDeferredSpotLightProgram);
        fsBeginExtraSpotShadows(gDeferredSpotLightProgram); // <FS:Trish/>
        fs_bind_light_snow(gDeferredSpotLightProgram); // <FS:Trish/> Weather: the weather pass's ground layer

        mCubeVB->setBuffer();

        gDeferredSpotLightProgram.enableTexture(LLShaderMgr::DEFERRED_PROJECTION);

        for (LLDrawable::drawable_list_t::iterator iter = spot_lights.begin(); iter != spot_lights.end(); ++iter)
        {
            LLDrawable *drawablep = *iter;

            LLVOVolume *volume = drawablep->getVOVolume();

            LLVector4a center;
            center.load3(drawablep->getPositionAgent().mV);
            const F32* c = center.getF32ptr();
            F32        s = volume->getLightRadius() * 1.5f;

            sVisibleLightCount++;

            //setupSpotLight(gDeferredSpotLightProgram, drawablep);
            setupSpotLight(gDeferredSpotLightProgram, drawablep, !fs_batch_spots); // <FS:Trish/> ranked above when batching

            // send light color to shader in linear space
            LLColor3 col = volume->getLightLinearColor() * light_scale;

            gDeferredSpotLightProgram.uniform3fv(LLShaderMgr::LIGHT_CENTER, 1, c);
            gDeferredSpotLightProgram.uniform1f(LLShaderMgr::LIGHT_SIZE, s);
            gDeferredSpotLightProgram.uniform3fv(LLShaderMgr::DIFFUSE_COLOR, 1, col.mV);
            gDeferredSpotLightProgram.uniform1f(LLShaderMgr::LIGHT_FALLOFF, volume->getLightFalloff(DEFERRED_LIGHT_FALLOFF));
            gDeferredSpotLightProgram.uniform1i(LLShaderMgr::CLASSIC_MODE, (psky->canAutoAdjust()) ? 1 : 0);

            gGL.syncMatrices();

            mCubeVB->drawRange(LLRender::TRIANGLE_FAN, 0, 7, 8, get_box_fan_indices(camera, center));
        }
        gDeferredSpotLightProgram.disableTexture(LLShaderMgr::DEFERRED_PROJECTION);
        fsEndExtraSpotShadows(); // <FS:Trish/>
        unbindDeferredShader(gDeferredSpotLightProgram);
    }
}

// render-architecture 1c: local lights, the lights the camera is inside (full screen)
void LLPipeline::fsLocalFullscreenLights(FSLightingFrame& f, FSLocalLightsFrame& l)
{
    F32& light_scale = f.light_scale;
    LLRenderTarget*& screen_target = f.screen_target;
    LLViewerCamera*& camera = f.camera;
    glm::mat4& mat = f.mat;
    bool& fs_cl_collected = f.fs_cl_collected;
    std::list<LLVector4>& fullscreen_lights = l.fullscreen_lights;
    LLDrawable::drawable_list_t& spot_lights = l.spot_lights;
    LLDrawable::drawable_list_t& fullscreen_spot_lights = l.fullscreen_spot_lights;
    std::shared_ptr<LLSettingsSky>& psky = l.psky;
    std::list<LLVector4>& light_colors = l.light_colors;
    std::list<S32>& fs_light_slots = l.fs_light_slots;
    const U64 fs_count = l.fs_count;
    const bool fs_fast_lights = l.fs_fast_lights;
    const S32 local_light_count = l.local_light_count;
    const bool fs_batch_spots = l.fs_batch_spots;
    {
        LL_PROFILE_ZONE_NAMED_CATEGORY_PIPELINE("renderDeferredLighting - fullscreen lights");
        FS_RECORD_BLOCK_TIME(FTM_FS_LIGHT_FULLSCREEN); // <FS:Trish/>
        LLGLDepthTest depth(GL_FALSE);
        LL_PROFILE_GPU_ZONE("fullscreen lights");

        U32 count = 0;

        const U32 max_count = LL_DEFERRED_MULTI_LIGHT_COUNT;
        LLVector4 light[max_count];
        LLVector4 col[max_count];
        GLint fs_slots[max_count]; // <FS:Trish/> FSRenderLocalLightShadows: each one's shadow map slot
        static LLStaticHashedString s_fs_lls_slots("fs_lls_slots"); // <FS:Trish/>

        F32 far_z = 0.f;

        while (!fullscreen_lights.empty())
        {
            light[count] = fullscreen_lights.front();
            fullscreen_lights.pop_front();
            col[count] = light_colors.front();
            light_colors.pop_front();
            // <FS:Trish>
            fs_slots[count] = fs_light_slots.empty() ? -1 : fs_light_slots.front();
            if (!fs_light_slots.empty())
            {
                fs_light_slots.pop_front();
            }
            // </FS:Trish>

            far_z = llmin(light[count].mV[2] - light[count].mV[3], far_z);
            count++;
            if (count == max_count || fullscreen_lights.empty())
            {
                U32 idx = count - 1;
                sFSLightStats.mInsidePasses += fs_count; // <FS:Trish/>
                bindDeferredShader(gDeferredMultiLightProgram[idx]);
                gDeferredMultiLightProgram[idx].uniform1i(LLShaderMgr::MULTI_LIGHT_COUNT, count);
                gDeferredMultiLightProgram[idx].uniform4fv(LLShaderMgr::MULTI_LIGHT, count, (GLfloat*)light);
                gDeferredMultiLightProgram[idx].uniform4fv(LLShaderMgr::MULTI_LIGHT_COL, count, (GLfloat*)col);
                gDeferredMultiLightProgram[idx].uniform1f(LLShaderMgr::MULTI_LIGHT_FAR_Z, far_z);
                gDeferredMultiLightProgram[idx].uniform1i(LLShaderMgr::CLASSIC_MODE, (psky->canAutoAdjust()) ? 1 : 0);
                // <FS:Trish> FSRenderLocalLightShadows
                const bool fs_lls_multi = gFSPointLightShadows.bind(gDeferredMultiLightProgram[idx],
                                                                    gDeferredMultiLightProgram[idx].mActiveTextureChannels);
                fs_bind_light_snow(gDeferredMultiLightProgram[idx]); // Weather: the weather pass's ground layer
                if (fs_lls_multi)
                {
                    gDeferredMultiLightProgram[idx].uniform1iv(s_fs_lls_slots, count, fs_slots);
                }
                // </FS:Trish>
                far_z = 0.f;
                count = 0;
                mScreenTriangleVB->setBuffer();
                mScreenTriangleVB->drawArrays(LLRender::TRIANGLES, 0, 3);
                // <FS:Trish>
                if (fs_lls_multi)
                {
                    gFSPointLightShadows.unbind();
                }
                // </FS:Trish>
                unbindDeferredShader(gDeferredMultiLightProgram[idx]);
            }
        }

        if (!fullscreen_spot_lights.empty()) // <FS:Trish/> nothing to set up for no light
        {
        bindDeferredShader(gDeferredMultiSpotLightProgram);
        fsBeginExtraSpotShadows(gDeferredMultiSpotLightProgram); // <FS:Trish/>
        fs_bind_light_snow(gDeferredMultiSpotLightProgram); // <FS:Trish/> Weather: the weather pass's ground layer

        gDeferredMultiSpotLightProgram.enableTexture(LLShaderMgr::DEFERRED_PROJECTION);

        mScreenTriangleVB->setBuffer();

        for (LLDrawable::drawable_list_t::iterator iter = fullscreen_spot_lights.begin(); iter != fullscreen_spot_lights.end(); ++iter)
        {
            LLDrawable* drawablep = *iter;
            LLVOVolume* volume = drawablep->getVOVolume();
            LLVector3   center = drawablep->getPositionAgent();
            F32         light_size_final = volume->getLightRadius() * 1.5f;
            F32         light_falloff_final = volume->getLightFalloff(DEFERRED_LIGHT_FALLOFF);

            sVisibleLightCount++;

            glm::vec3 tc(center);
            tc = mul_mat4_vec3(mat, tc);

            //setupSpotLight(gDeferredMultiSpotLightProgram, drawablep);
            setupSpotLight(gDeferredMultiSpotLightProgram, drawablep, !fs_batch_spots); // <FS:Trish/> ranked above when batching

            // send light color to shader in linear space
            LLColor3 col = volume->getLightLinearColor() * light_scale;

            gDeferredMultiSpotLightProgram.uniform3fv(LLShaderMgr::LIGHT_CENTER, 1, glm::value_ptr(tc));
            gDeferredMultiSpotLightProgram.uniform1f(LLShaderMgr::LIGHT_SIZE, light_size_final);
            gDeferredMultiSpotLightProgram.uniform3fv(LLShaderMgr::DIFFUSE_COLOR, 1, col.mV);
            gDeferredMultiSpotLightProgram.uniform1f(LLShaderMgr::LIGHT_FALLOFF, light_falloff_final);
            gDeferredMultiSpotLightProgram.uniform1i(LLShaderMgr::CLASSIC_MODE, (psky->canAutoAdjust()) ? 1 : 0);

            mScreenTriangleVB->drawArrays(LLRender::TRIANGLES, 0, 3);
        }

        gDeferredMultiSpotLightProgram.disableTexture(LLShaderMgr::DEFERRED_PROJECTION);
        fsEndExtraSpotShadows(); // <FS:Trish/>
        unbindDeferredShader(gDeferredMultiSpotLightProgram);
        } // <FS:Trish/>
    }
}

// render-architecture 1c: local lights, FSPerfBatchedSpotLights: the queued spotlights drawn instanced
void LLPipeline::fsLocalFlushBatchedSpots(FSLightingFrame& f, FSLocalLightsFrame& l)
{
    F32& light_scale = f.light_scale;
    LLRenderTarget*& screen_target = f.screen_target;
    LLViewerCamera*& camera = f.camera;
    glm::mat4& mat = f.mat;
    bool& fs_cl_collected = f.fs_cl_collected;
    std::list<LLVector4>& fullscreen_lights = l.fullscreen_lights;
    LLDrawable::drawable_list_t& spot_lights = l.spot_lights;
    LLDrawable::drawable_list_t& fullscreen_spot_lights = l.fullscreen_spot_lights;
    std::shared_ptr<LLSettingsSky>& psky = l.psky;
    std::list<LLVector4>& light_colors = l.light_colors;
    std::list<S32>& fs_light_slots = l.fs_light_slots;
    const U64 fs_count = l.fs_count;
    const bool fs_fast_lights = l.fs_fast_lights;
    const S32 local_light_count = l.local_light_count;
    const bool fs_batch_spots = l.fs_batch_spots;
    // <FS:Trish> Draw the queued unshadowed spotlights: one upload, a few instanced draws per texture
    if (fs_batch_spots)
    {
        gFSSpotLightBatch.flush(camera);
        sFSLightStats.mBatchedSpot += fs_count * gFSSpotLightBatch.frameLights();
        sFSLightStats.mBatchedSpotGroups += fs_count * gFSSpotLightBatch.frameGroups();
        sFSLightStats.mBatchedSpotDraws += fs_count * gFSSpotLightBatch.frameDraws();
    }
    // </FS:Trish>
}

// RLVa @setsphere: the opaque depth it may use
void LLPipeline::fsLightRlvSphereDepth(FSLightingFrame& f)
{
    static LLCachedControl<bool> rlv_sphere_opaque_depth(gSavedSettings, "RLVaDebugSphereUseOpaqueDepth", false);
    // <FS:Trish> Main view only: the sphere effect is applied to the final image. A probe face or mirror render
    // reallocated the snapshot at its own size and the main view reallocated it back, every time
    //if (rlv_sphere_opaque_depth() && RlvActions::hasBehaviour(RLV_BHVR_SETSPHERE))
    if (rlv_sphere_opaque_depth() && !gCubeSnapshot && !sReflectionRender && RlvActions::hasBehaviour(RLV_BHVR_SETSPHERE))
    // </FS:Trish>
    {
        const U32 depth_w = mRT->deferredScreen.getWidth();
        const U32 depth_h = mRT->deferredScreen.getHeight();
        if (!mRlvSphereDepth.isComplete() || mRlvSphereDepth.getWidth() != depth_w || mRlvSphereDepth.getHeight() != depth_h)
        {
            if (!mRlvSphereDepth.allocate(depth_w, depth_h, 0, true))
            {
                mRlvSphereDepth.release();
            }
        }

        if (mRlvSphereDepth.isComplete())
        {
            LL_PROFILE_GPU_ZONE("rlv sphere depth snapshot");
            LLGLDepthTest depth(GL_TRUE, GL_TRUE, GL_ALWAYS);
            mRlvSphereDepth.copyContents(mRT->deferredScreen,
                0, 0, depth_w, depth_h, 0, 0, depth_w, depth_h,
                GL_DEPTH_BUFFER_BIT, GL_NEAREST);
        }
    }
    else if (mRlvSphereDepth.isComplete() && !rlv_sphere_opaque_depth())
    {
        mRlvSphereDepth.release();
    }
}

// Non-deferred geometry (alpha, fullbright, glow): renderGeomPostDeferred
void LLPipeline::fsLightForwardPass(FSLightingFrame& f)
{
    {  // render non-deferred geometry (alpha, fullbright, glow)
        FS_RECORD_BLOCK_TIME(FTM_FS_POST_DEFERRED); // <FS:Trish/>
        LLGLDisable blend(GL_BLEND);

        pushRenderTypeMask();
        andRenderTypeMask(LLPipeline::RENDER_TYPE_ALPHA,
                          LLPipeline::RENDER_TYPE_ALPHA_PRE_WATER,
                          LLPipeline::RENDER_TYPE_ALPHA_POST_WATER,
                          LLPipeline::RENDER_TYPE_FULLBRIGHT,
                          LLPipeline::RENDER_TYPE_VOLUME,
                          LLPipeline::RENDER_TYPE_GLOW,
                          LLPipeline::RENDER_TYPE_BUMP,
                          LLPipeline::RENDER_TYPE_GLTF_PBR,
                          LLPipeline::RENDER_TYPE_PASS_SIMPLE,
                          LLPipeline::RENDER_TYPE_PASS_ALPHA,
                          LLPipeline::RENDER_TYPE_PASS_ALPHA_MASK,
                          LLPipeline::RENDER_TYPE_PASS_BUMP,
                          LLPipeline::RENDER_TYPE_PASS_POST_BUMP,
                          LLPipeline::RENDER_TYPE_PASS_FULLBRIGHT,
                          LLPipeline::RENDER_TYPE_PASS_FULLBRIGHT_ALPHA_MASK,
                          LLPipeline::RENDER_TYPE_PASS_FULLBRIGHT_SHINY,
                          LLPipeline::RENDER_TYPE_PASS_GLOW,
                          LLPipeline::RENDER_TYPE_PASS_GLTF_GLOW,
                          LLPipeline::RENDER_TYPE_PASS_GRASS,
                          LLPipeline::RENDER_TYPE_PASS_SHINY,
                          LLPipeline::RENDER_TYPE_PASS_INVISIBLE,
                          LLPipeline::RENDER_TYPE_PASS_INVISI_SHINY,
                          LLPipeline::RENDER_TYPE_AVATAR,
                          LLPipeline::RENDER_TYPE_CONTROL_AV,
                          LLPipeline::RENDER_TYPE_ALPHA_MASK,
                          LLPipeline::RENDER_TYPE_FULLBRIGHT_ALPHA_MASK,
                          LLPipeline::RENDER_TYPE_TERRAIN,
                          LLPipeline::RENDER_TYPE_WATER,
                          LLPipeline::RENDER_TYPE_WATEREXCLUSION,
                          END_RENDER_TYPES);

        // <FS:Trish> FSRenderTAA: alpha and water with the G-buffer's jitter, or their depth tests would not line up
        //renderGeomPostDeferred(*LLViewerCamera::getInstance());
        {
            FSTAA::JitterScope fs_taa_jitter(fs_taa_main_view(*this, *LLViewerCamera::getInstance()));
            mInForwardAlphaPass = true; // <FS:Trish/> GCP: alpha traces its own screen-space reflections
            renderGeomPostDeferred(*LLViewerCamera::getInstance());
            mInForwardAlphaPass = false; // <FS:Trish/> GCP
        }
        // </FS:Trish>
        popRenderTypeMask();
    }
}
