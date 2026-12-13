/**
 * @file pipeline_bindshaders.cpp
 * @brief Rendering pipeline: deferred shader binding and lighting helpers. Split from pipeline.cpp (2026-12-03, render-architecture).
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
#include "fsrender/core/fstemporalfilter.h" // <FS:Trish/> FSRenderTemporalFilter
#include "fsrender/gbuffer/fsmotionvectors.h"
#include "fstaajitter.h"
#include "fsrender/core/fsframedata.h"
#include "idvolumetricclouds.h" // <ID:VolumetricClouds/>
#include "idweather.h" // <ID:Weather/>
#include "idweatherrender.h" // <ID:Weather/>
#include "fsrender/post/fsfsr.h" // FSRenderGTAOFromSSGI: whether FSR averages the walk's noise

// ---- pipeline.cpp lines 12916-14117 (from LLPipeline::bindBrdfLut) ----

void LLPipeline::bindBrdfLut(LLGLSLShader& shader)
{
    S32 channel = shader.enableTexture(LLShaderMgr::DEFERRED_BRDF_LUT, LLTexUnit::TT_TEXTURE);
    if (channel > -1)
    {
        mPbrBrdfLut.bindTexture(0, channel);
    }
}

void LLPipeline::bindShadowMaps(LLGLSLShader& shader)
{
    for (U32 i = 0; i < 4; i++)
    {
        LLRenderTarget* shadow_target = getSunShadowTarget(i);
        if (shadow_target)
        {
            S32 channel = shader.enableTexture(LLShaderMgr::DEFERRED_SHADOW0 + i, LLTexUnit::TT_TEXTURE);
            if (channel > -1)
            {
                gGL.getTexUnit(channel)->bind(getSunShadowTarget(i), true);
            }
        }
    }

    for (U32 i = 4; i < 6; i++)
    {
        S32 channel = shader.enableTexture(LLShaderMgr::DEFERRED_SHADOW0 + i);
        if (channel > -1)
        {
            LLRenderTarget* shadow_target = getSpotShadowTarget(i - 4);
            if (shadow_target)
            {
                gGL.getTexUnit(channel)->bind(shadow_target, true);
            }
        }
    }

    bindColoredShadowMaps(shader); // <FS:Trish/> coloured shadows, only programs that sample them

    // <ID:VolumetricClouds> Here so the fast bind path rebinds it too
    IDVolumetricClouds::instance().bindForSampling(shader);
    // </ID:VolumetricClouds>

    // <ID:Weather> Lightning on lit surfaces (zero while nothing flashes), kept out of sheltered rooms in the sun light pass
    static LLStaticHashedString s_id_flash("id_flash");
    const LLColor3 flash = sImpostorRender ? LLColor3::black : IDWeather::instance().surfaceFlash();
    shader.uniform3fv(s_id_flash, 1, flash.mV);
    if (flash != LLColor3::black)
    {
        IDWeatherRender::instance().bindFlashShelter(shader);
    }
    // </ID:Weather>
}

// <Vulkanstorm> PCSS: bind (or release) shadowDepth0/1/4/5, the same depth maps as shadowMap0/1/4/5
// on their own units with the depth fetch sampler, so the shader can read raw depth there while
// the compare sampler stays on shadowMapN. Programs without these uniforms are left untouched.
void LLPipeline::bindShadowDepthFetch(LLGLSLShader& shader, bool bind)
{
    static const S32 maps[4] = { 0, 1, 4, 5 };
    const U32 sampler = bind ? gGL.getDepthFetchSampler() : 0;
    for (S32 k = 0; k < 4; ++k)
    {
        const S32 uniform = LLShaderMgr::DEFERRED_SHADOW_DEPTH0 + k;
        if (bind)
        {
            LLRenderTarget* target = maps[k] < 4 ? getSunShadowTarget(maps[k]) : getSpotShadowTarget(maps[k] - 4);
            const S32 channel = target ? shader.enableTexture(uniform) : -1;
            if (channel > -1)
            {
                gGL.getTexUnit(channel)->bind(target, true);
                gGL.getTexUnit(channel)->bindSampler(sampler);
            }
        }
        else
        {
            const S32 channel = shader.disableTexture(uniform);
            if (channel > -1)
            {
                gGL.getTexUnit(channel)->bindSampler(0);
            }
        }
    }
}
// </Vulkanstorm>

//void LLPipeline::bindDeferredShaderFast(LLGLSLShader& shader)
void LLPipeline::bindDeferredShaderFast(LLGLSLShader& shader, bool fs_uniforms_set) // <FS:Trish/>
{
    if (shader.mCanBindFast)
    { // was previously fully bound, use fast path
        shader.bind();
        shader.uniform1i(LLShaderMgr::CUBE_SNAPSHOT, gCubeSnapshot ? 1 : 0);
        // <FS:Trish> Rebinding: the samplers mostly still hold their textures, switch to a unit
        // only to bind something on it (see LLGLSLShader::sFSLazyTextureEnable)
        LLGLSLShader::sFSLazyTextureEnable = true;
        mFSPassUniformsSet = fs_uniforms_set;
        // </FS:Trish>
        bindBrdfLut(shader);
        bindShadowMaps(shader);
        bindReflectionProbes(shader);
        LLGLSLShader::sFSLazyTextureEnable = false; // <FS:Trish/>
        mFSPassUniformsSet = false; // <FS:Trish/>
    }
    else
    { //wasn't previously bound, use slow path
        bindDeferredShader(shader);
        shader.mCanBindFast = true;
    }
}

// <FS:Trish> Avatar skin lighting in the sun and local light passes (fsSkinUtil.glsl): the skin
// weight's and the options' tunables, for the programs built with them (FS_SKIN_LIGHTING, see
// fs_add_skin_lighting in llviewershadermgr.cpp). Values are cached per program, so an unchanged
// one costs a lookup.
static void fs_bind_skin_lighting(LLGLSLShader& shader)
{
    static LLCachedControl<bool> skin_sss(gSavedSettings, "FSRenderSkinSSS", false);
    static LLCachedControl<bool> dual_spec(gSavedSettings, "FSRenderSkinDualSpecular", false);
    static LLCachedControl<bool> warm_shadows(gSavedSettings, "FSRenderSkinWarmShadows", false);
    static LLCachedControl<bool> trans_local(gSavedSettings, "FSRenderSkinTranslucencyLocal", false);
    static LLCachedControl<bool> sheen(gSavedSettings, "FSRenderSkinSheen", false);
    if (!skin_sss || !(dual_spec || warm_shadows || trans_local || sheen) || !shader.mFSSkinLighting) // set from mDefines by createShader
    {
        return;
    }

    static LLCachedControl<F32> tone_match(gSavedSettings, "FSRenderSkinSSSToneMatch", 0.8f);
    static LLCachedControl<F32> tone_range(gSavedSettings, "FSRenderSkinToneRange", 0.5f);
    static LLCachedControl<F32> spec_mix(gSavedSettings, "FSRenderSkinSpecularMix", 0.85f);
    static LLCachedControl<F32> warm(gSavedSettings, "FSRenderSkinWarmShadowStrength", 0.5f);
    static LLCachedControl<F32> radius(gSavedSettings, "FSRenderSkinSSSRadius", 1.5f);
    static LLCachedControl<F32> tint(gSavedSettings, "FSRenderSkinSSSTint", 1.0f);
    static LLCachedControl<F32> translucency(gSavedSettings, "FSRenderSkinSSSTranslucency", 1.0f);
    static LLCachedControl<F32> sheen_strength(gSavedSettings, "FSRenderSkinSheenStrength", 0.2f);
    static LLCachedControl<F32> hair_filter(gSavedSettings, "FSRenderSkinHairFilter", 1.0f);
    static LLStaticHashedString s_tone_match("sss_tone_match");
    static LLStaticHashedString s_tone_range("fs_skin_tone_range");
    static LLStaticHashedString s_spec_mix("fs_skin_spec_mix");
    static LLStaticHashedString s_warm("fs_skin_warm");
    static LLStaticHashedString s_radius("sss_radius");
    static LLStaticHashedString s_tint("sss_tint");
    static LLStaticHashedString s_translucency("sss_translucency");
    static LLStaticHashedString s_sheen("fs_skin_sheen");
    static LLStaticHashedString s_hair_filter("fs_skin_hair_filter");
    static LLCachedControl<bool> bakes_only(gSavedSettings, "FSRenderSkinBakesOnly", true);
    static LLStaticHashedString s_bakes_only("fs_skin_bakes_only");
    const F32 values[10] = {
        llclamp((F32)tone_match, 0.f, 1.f),
        llclamp((F32)tone_range, 0.f, 1.f),
        llclamp((F32)spec_mix, 0.f, 1.f),
        llclamp((F32)warm, 0.f, 1.f),
        // Local light translucency shares the scattering's profile and translucency strength
        llclamp((F32)radius, 0.f, 4.f),
        llclamp((F32)tint, 0.f, 1.f),
        llclamp((F32)translucency, 0.f, 4.f),
        llclamp((F32)sheen_strength, 0.f, 1.f),
        // Painted hair (a Bakes on Mesh hair base, brows) is not lit as skin (fsSkinHair)
        llclamp((F32)hair_filter, 0.f, 1.f),
        // Only bake faces are marked: the material test can't tell skin from clothing baked into the
        // same face, so it is left out (fsSkinWeightParts)
        bakes_only ? 1.f : 0.f };
    // Numbered sets of values: a program that took the current set (mFSSkinSerial) holds them all, and
    // only this function sets them on these programs. A relinked program starts at 0.
    static F32 s_values[10] = {};
    static U32 s_serial = 0;
    if (s_serial == 0 || memcmp(values, s_values, sizeof(values)) != 0)
    {
        memcpy(s_values, values, sizeof(values));
        s_serial = s_serial == U32_MAX ? 1 : s_serial + 1;
    }
    if (shader.mFSSkinSerial == s_serial)
    {
        return;
    }
    shader.mFSSkinSerial = s_serial;
    shader.uniform1f(s_tone_match, values[0]);
    shader.uniform1f(s_tone_range, values[1]);
    shader.uniform1f(s_spec_mix, values[2]);
    shader.uniform1f(s_warm, values[3]);
    shader.uniform1f(s_radius, values[4]);
    shader.uniform1f(s_tint, values[5]);
    shader.uniform1f(s_translucency, values[6]);
    shader.uniform1f(s_sheen, values[7]);
    shader.uniform1f(s_hair_filter, values[8]);
    shader.uniform1f(s_bakes_only, values[9]);
}
// </FS:Trish>

// <FS:Trish> A projective shadow matrix's centre of projection, in the space it maps from (view
// space): the point it sends to x = y = w = 0, inverse(m) * (0, 0, 1, 0) divided by its w. What
// shadowUtil.glsl's pcssProjectorEye computed per pixel.
LLVector3 fs_shadow_matrix_eye(const glm::mat4& m)
{
    const glm::vec4 p = glm::inverse(m) * glm::vec4(0.f, 0.f, 1.f, 0.f);
    if (fabsf(p.w) < 1.e-12f)
    {
        return LLVector3::zero; // not a perspective matrix (an unused slot)
    }
    return LLVector3(p.x / p.w, p.y / p.w, p.z / p.w);
}

// The receiver plane depth gradient of the shadow PCF (shadowUtil.glsl pcfDepthGradient) in closed
// form: a surface's plane (n, -n . p) in view space goes through transpose(inverse(shadow_matrix[i]))
// into the map's texture space, where its depth gradient is read off. The six inverses are taken
// here, once per change of the matrices (bindDeferredShader binds many times a frame), and uploaded
// as fs_shadow_plane_matrix next to shadow_matrix. mat4 only: GLM_FORCE_DEFAULT_ALIGNED_GENTYPES
// pads a vec3 or mat3 to four floats a column, and uploading those packed has gone wrong before.
// An unused slot's matrix may be singular: its plane is uploaded as zeros, which the shader reads
// as edge on (the capped gradient), as the old finite differences gave it.
static void fs_upload_shadow_plane_matrices(LLGLSLShader& shader, const glm::mat4* shadow_matrix)
{
    static LLStaticHashedString s_plane("fs_shadow_plane_matrix");
    static glm::mat4 s_source[6];
    static F32 s_planes[16 * 6];
    static bool s_valid = false;
    if (!s_valid || memcmp(glm::value_ptr(s_source[0]), glm::value_ptr(shadow_matrix[0]), sizeof(glm::mat4) * 6) != 0)
    {
        for (U32 i = 0; i < 6; ++i)
        {
            s_source[i] = shadow_matrix[i];
            const F32 det = glm::determinant(shadow_matrix[i]);
            glm::mat4 plane(0.f);
            if (std::isfinite(det) && fabsf(det) > 1.e-30f)
            {
                plane = glm::transpose(glm::inverse(shadow_matrix[i]));
            }
            memcpy(s_planes + 16 * i, glm::value_ptr(plane), sizeof(F32) * 16);
        }
        s_valid = true;
    }
    shader.uniformMatrix4fv(s_plane, 6, GL_FALSE, s_planes);
}
// </FS:Trish>

void LLPipeline::bindDeferredShader(LLGLSLShader& shader, LLRenderTarget* light_target, LLRenderTarget* depth_target)
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_PIPELINE;
    LLRenderTarget* deferred_target       = &mRT->deferredScreen;
    // <FS:Trish> Light map has its own 8 bit target
    //LLRenderTarget* deferred_light_target = &mRT->deferredLight;
    LLRenderTarget* deferred_light_target = &mRT->lightMap;
    // </FS:Trish>

    shader.bind();
    S32 channel = 0;
    channel = shader.enableTexture(LLShaderMgr::DEFERRED_DIFFUSE, deferred_target->getUsage());
    if (channel > -1)
    {
        deferred_target->bindTexture(0,channel, LLTexUnit::TFO_POINT); // frag_data[0]
        gGL.getTexUnit(channel)->setTextureAddressMode(LLTexUnit::TAM_CLAMP);
    }

    channel = shader.enableTexture(LLShaderMgr::DEFERRED_SPECULAR, deferred_target->getUsage());
    if (channel > -1)
    {
        deferred_target->bindTexture(1, channel, LLTexUnit::TFO_POINT); // frag_data[1]
        gGL.getTexUnit(channel)->setTextureAddressMode(LLTexUnit::TAM_CLAMP);
    }

    channel = shader.enableTexture(LLShaderMgr::NORMAL_MAP, deferred_target->getUsage());
    if (channel > -1)
    {
        deferred_target->bindTexture(2, channel, LLTexUnit::TFO_POINT); // frag_data[2]
        gGL.getTexUnit(channel)->setTextureAddressMode(LLTexUnit::TAM_CLAMP);
    }

    channel = shader.enableTexture(LLShaderMgr::DEFERRED_EMISSIVE, deferred_target->getUsage());
    if (channel > -1)
    {
        deferred_target->bindTexture(3, channel, LLTexUnit::TFO_POINT); // frag_data[3]
        gGL.getTexUnit(channel)->setTextureAddressMode(LLTexUnit::TAM_CLAMP);
    }

    channel = shader.enableTexture(LLShaderMgr::DEFERRED_DEPTH, deferred_target->getUsage());
    if (channel > -1)
    {
        if (depth_target)
        {
            gGL.getTexUnit(channel)->bind(depth_target, true);
        }
        else
        {
            gGL.getTexUnit(channel)->bind(deferred_target, true);
        }
        stop_glerror();
    }

    channel = shader.enableTexture(LLShaderMgr::EXPOSURE_MAP);
    if (channel > -1)
    {
        gGL.getTexUnit(channel)->bind(&mExposureMap);
    }

    if (shader.getUniformLocation(LLShaderMgr::VIEWPORT) != -1)
    {
        shader.uniform4f(LLShaderMgr::VIEWPORT, (F32) gGLViewport[0],
                                    (F32) gGLViewport[1],
                                    (F32) gGLViewport[2],
                                    (F32) gGLViewport[3]);
    }

    if (sReflectionRender && !shader.getUniformLocation(LLShaderMgr::MODELVIEW_MATRIX))
    {
        shader.uniformMatrix4fv(LLShaderMgr::MODELVIEW_MATRIX, 1, false, glm::value_ptr(mReflectionModelView));
    }

    channel = shader.enableTexture(LLShaderMgr::DEFERRED_NOISE);
    if (channel > -1)
    {
        gGL.getTexUnit(channel)->bindManual(LLTexUnit::TT_TEXTURE, mNoiseMap);
        gGL.getTexUnit(channel)->setTextureFilteringOption(LLTexUnit::TFO_POINT);
    }

    bindBrdfLut(shader);

    stop_glerror();

    light_target = light_target ? light_target : deferred_light_target;
    channel = shader.enableTexture(LLShaderMgr::DEFERRED_LIGHT, light_target->getUsage());
    if (channel > -1)
    {
        if (light_target->isComplete())
        {
            light_target->bindTexture(0, channel, LLTexUnit::TFO_POINT);
        }
        else
        {
            gGL.getTexUnit(channel)->bindFast(LLViewerFetchedTexture::sWhiteImagep);
        }
    }

    stop_glerror();

    bindShadowMaps(shader);

    stop_glerror();

    F32 mat[16*6];
    for (U32 i = 0; i < 16; i++)
    {
        mat[i] = glm::value_ptr(mSunShadowMatrix[0])[i];
        mat[i+16] = glm::value_ptr(mSunShadowMatrix[1])[i];
        mat[i+32] = glm::value_ptr(mSunShadowMatrix[2])[i];
        mat[i+48] = glm::value_ptr(mSunShadowMatrix[3])[i];
        mat[i+64] = glm::value_ptr(mSunShadowMatrix[4])[i];
        mat[i+80] = glm::value_ptr(mSunShadowMatrix[5])[i];
    }

    shader.uniformMatrix4fv(LLShaderMgr::DEFERRED_SHADOW_MATRIX, 6, false, mat);
    fs_upload_shadow_plane_matrices(shader, mSunShadowMatrix); // <FS:Trish/> the receiver plane's matrices with them

    // <FS:Trish> The two shadowed projectors' positions in view space, for the PCSS spot filter
    // (shadowUtil.glsl), which used to invert a 3 x 3 matrix per pixel to find them
    {
        static LLStaticHashedString s_spot_eye("fs_spot_shadow_eye");
        // Two inverses per bind otherwise: kept until the matrices change
        static glm::mat4 s_matrices[2];
        static LLVector3 eye[2];
        static bool s_valid = false;
        if (!s_valid || memcmp(glm::value_ptr(s_matrices[0]), glm::value_ptr(mSunShadowMatrix[4]), sizeof(glm::mat4)) != 0 ||
            memcmp(glm::value_ptr(s_matrices[1]), glm::value_ptr(mSunShadowMatrix[5]), sizeof(glm::mat4)) != 0)
        {
            s_matrices[0] = mSunShadowMatrix[4];
            s_matrices[1] = mSunShadowMatrix[5];
            eye[0] = fs_shadow_matrix_eye(mSunShadowMatrix[4]);
            eye[1] = fs_shadow_matrix_eye(mSunShadowMatrix[5]);
            s_valid = true;
        }
        shader.uniform3fv(s_spot_eye, 2, eye[0].mV);
    }
    // </FS:Trish>

    stop_glerror();

    if (!LLPipeline::sReflectionProbesEnabled)
    {
        channel = shader.enableTexture(LLShaderMgr::ENVIRONMENT_MAP, LLTexUnit::TT_CUBE_MAP);
        if (channel > -1)
        {
            LLCubeMap* cube_map = gSky.mVOSkyp ? gSky.mVOSkyp->getCubeMap() : NULL;
            if (cube_map)
            {
                cube_map->enable(channel);
                cube_map->bind();
            }

            F32* m = gGLModelView;

            F32 mat[] = { m[0], m[1], m[2],
                          m[4], m[5], m[6],
                          m[8], m[9], m[10] };

            shader.uniformMatrix3fv(LLShaderMgr::DEFERRED_ENV_MAT, 1, true, mat);
        }
    }

    bindReflectionProbes(shader);

    /*if (gCubeSnapshot)
    { // we only really care about the first two values, but the shader needs increasing separation between clip planes
        shader.uniform4f(LLShaderMgr::DEFERRED_SHADOW_CLIP, 1.f, 64.f, 128.f, 256.f);
    }
    else*/
    {
        shader.uniform4fv(LLShaderMgr::DEFERRED_SHADOW_CLIP, 1, mSunClipPlanes.mV);
    }
    // <FS:Trish> Smooth shadow fade length (fsShadowFadeF.glsl), a uniform so that changing it
    // does not rebuild the shaders. Every program built with the fade gets shadow_clip here, and
    // programs built without it have no such uniform, which makes this a no-op for them.
    {
        static LLCachedControl<F32> fade_length(gSavedSettings, "FSRenderShadowFadeLength", 0.2f);
        static const LLStaticHashedString sShadowFadeLength("fs_shadow_fade_length");
        // FSRenderShadowFitDepth: a shorter fade while the fit cuts the range, starting past what is in view
        F32 length = llclamp((F32)fade_length, 0.02f, 0.5f);
        if (!gCubeSnapshot)
        {
            length = FSShadowDepthFit::fadeLength(length);
        }
        shader.uniform1f(sShadowFadeLength, length);
    }
    // FSRenderShadowFitDepth: without the smooth fade, no fade at the end of a shadow range cut short
    // to what is in view (shadowUtil.glsl). 0 unless the fit cut it, as before. The smooth fade always
    // fades, over the shorter length above.
    {
        static const LLStaticHashedString sShadowNoFade("fs_shadow_no_fade");
        shader.uniform1i(sShadowNoFade, (!gCubeSnapshot && FSShadowDepthFit::rangeCut()) ? 1 : 0);
    }
    // </FS:Trish>
    LLViewerShaderMgr::uploadValueUniforms(shader); // <FS:Trish/> specular exponent for the deferred lights and soften
    shader.uniform1f(LLShaderMgr::DEFERRED_SUN_WASH, RenderDeferredSunWash);
    shader.uniform1f(LLShaderMgr::DEFERRED_SHADOW_NOISE, RenderShadowNoise);
    shader.uniform1f(LLShaderMgr::DEFERRED_BLUR_SIZE, RenderShadowBlurSize);

// <FS:WW> Compute scale factor to match AO appearance between view and snapshot.
    F32 screen_to_target_scale_factor = (F32)gViewerWindow->getWindowHeightRaw() / deferred_target->getHeight();
    //shader.uniform1f(LLShaderMgr::DEFERRED_SSAO_RADIUS, RenderSSAOScale);
    shader.uniform1f(LLShaderMgr::DEFERRED_SSAO_RADIUS, RenderSSAOScale / screen_to_target_scale_factor);
    //shader.uniform1f(LLShaderMgr::DEFERRED_SSAO_MAX_RADIUS, (GLfloat)RenderSSAOMaxScale);
    shader.uniform1f(LLShaderMgr::DEFERRED_SSAO_MAX_RADIUS, RenderSSAOMaxScale / screen_to_target_scale_factor);
    // </FS:WW>

    F32 ssao_factor = RenderSSAOFactor;
    shader.uniform1f(LLShaderMgr::DEFERRED_SSAO_FACTOR, ssao_factor);
    shader.uniform1f(LLShaderMgr::DEFERRED_SSAO_FACTOR_INV, 1.0f/ssao_factor);

    LLVector3 ssao_effect = RenderSSAOEffect;

    F32 matrix_diag = (ssao_effect[0] + 2.0f*ssao_effect[1])/3.0f;
    F32 matrix_nondiag = (ssao_effect[0] - ssao_effect[1])/3.0f;
    // This matrix scales (proj of color onto <1/rt(3),1/rt(3),1/rt(3)>) by
    // value factor, and scales remainder by saturation factor
    F32 ssao_effect_mat[] = {   matrix_diag, matrix_nondiag, matrix_nondiag,
                                matrix_nondiag, matrix_diag, matrix_nondiag,
                                matrix_nondiag, matrix_nondiag, matrix_diag};
    shader.uniformMatrix3fv(LLShaderMgr::DEFERRED_SSAO_EFFECT_MAT, 1, GL_FALSE, ssao_effect_mat);

    //F32 shadow_offset_error = 1.f + RenderShadowOffsetError * fabsf(LLViewerCamera::getInstance()->getOrigin().mV[2]);
    // <FS:Trish> No altitude term (RenderShadowBiasError x |camera z| / 3000, MAINT-653): the sun shadow
    // views are anchored at the camera, so their precision doesn't depend on altitude, while the term
    // widened the bias 4.4x at 3000 m and detached shadows from their casters by up to 21 cm in
    // skyboxes. The acne it masked on slanted surfaces is handled at every altitude by the
    // receiver-plane bias in pcfShadow (shadowUtil.glsl). From Vulkanstorm, by Anne Skydancer.
    //F32 shadow_bias_error = RenderShadowBiasError * fabsf(LLViewerCamera::getInstance()->getOrigin().mV[2])/3000.f;
    //F32 shadow_bias       = RenderShadowBias + shadow_bias_error;
    F32 shadow_bias       = RenderShadowBias;
    // </FS:Trish>

    shader.uniform2f(LLShaderMgr::DEFERRED_SCREEN_RES, (GLfloat)deferred_target->getWidth(), (GLfloat)deferred_target->getHeight());
    shader.uniform1f(LLShaderMgr::DEFERRED_NEAR_CLIP, LLViewerCamera::getInstance()->getNear()*2.f);
    shader.uniform1f (LLShaderMgr::DEFERRED_SHADOW_OFFSET, RenderShadowOffset); //*shadow_offset_error);
    shader.uniform1f(LLShaderMgr::DEFERRED_SHADOW_BIAS, shadow_bias);
    // <FS:Trish> FSRenderShadowBiasMetric, FSRenderShadowCascadeBand (shadowUtil.glsl)
    {
        const U32 fs_w[4] = { mRT->shadow[0].getWidth(), mRT->shadow[1].getWidth(), mRT->shadow[2].getWidth(), mRT->shadow[3].getWidth() };
        const U32 fs_h[4] = { mRT->shadow[0].getHeight(), mRT->shadow[1].getHeight(), mRT->shadow[2].getHeight(), mRT->shadow[3].getHeight() };
        FSShadowBias::bind(shader, mSunShadowMatrix, fs_w, fs_h);
    }
    // </FS:Trish>
    shader.uniform1f(LLShaderMgr::DEFERRED_SPOT_SHADOW_OFFSET, RenderSpotShadowOffset);
    shader.uniform1f(LLShaderMgr::DEFERRED_SPOT_SHADOW_BIAS, RenderSpotShadowBias);
    // <FS:Trish> Projector shadows fade out over the last 20 % of this camera distance (see
    // sampleSpotShadow), the same for every camera orientation; the draw distance caps it.
    // From Vulkanstorm, by Anne Skydancer.
    {
        static const LLStaticHashedString sSpotShadowReach("spot_shadow_reach");
        shader.uniform1f(sSpotShadowReach, llmin((F32)RenderFarClip, 128.f));
    }
    // </FS:Trish>

    shader.uniform3fv(LLShaderMgr::DEFERRED_SUN_DIR, 1, mTransformedSunDir.mV);
    shader.uniform3fv(LLShaderMgr::DEFERRED_MOON_DIR, 1, mTransformedMoonDir.mV);
    shader.uniform2f(LLShaderMgr::DEFERRED_SHADOW_RES, (GLfloat)mRT->shadow[0].getWidth(), (GLfloat)mRT->shadow[0].getHeight());
    shader.uniform2f(LLShaderMgr::DEFERRED_PROJ_SHADOW_RES, (GLfloat)mSpotShadow[0].getWidth(), (GLfloat)mSpotShadow[0].getHeight());
    shader.uniform1f(LLShaderMgr::DEFERRED_DEPTH_CUTOFF, RenderEdgeDepthCutoff);
    shader.uniform1f(LLShaderMgr::DEFERRED_NORM_CUTOFF, RenderEdgeNormCutoff);

    shader.uniformMatrix4fv(LLShaderMgr::MODELVIEW_DELTA_MATRIX, 1, GL_FALSE, glm::value_ptr(gGLDeltaModelView));
    shader.uniformMatrix4fv(LLShaderMgr::INVERSE_MODELVIEW_DELTA_MATRIX, 1, GL_FALSE, glm::value_ptr(gGLInverseDeltaModelView));

    shader.uniform1i(LLShaderMgr::CUBE_SNAPSHOT, gCubeSnapshot ? 1 : 0);

    if (shader.getUniformLocation(LLShaderMgr::DEFERRED_NORM_MATRIX) >= 0)
    {
        glm::mat4 norm_mat = glm::transpose(glm::inverse(get_current_modelview()));
        shader.uniformMatrix4fv(LLShaderMgr::DEFERRED_NORM_MATRIX, 1, false, glm::value_ptr(norm_mat));
    }

    // auto adjust legacy sun color if needed
    static LLCachedControl<bool> should_auto_adjust(gSavedSettings, "RenderSkyAutoAdjustLegacy", false);
    static LLCachedControl<F32> auto_adjust_sun_color_scale(gSavedSettings, "RenderSkyAutoAdjustSunColorScale", 1.f);
    LLSettingsSky::ptr_t psky = LLEnvironment::instance().getCurrentSky();
    LLColor3 sun_diffuse(mSunDiffuse.mV);
    if (should_auto_adjust && psky && psky->canAutoAdjust()) // no sky yet (the login screen, once)
    {
        sun_diffuse *= auto_adjust_sun_color_scale;
    }

    shader.uniform3fv(LLShaderMgr::SUNLIGHT_COLOR, 1, sun_diffuse.mV);
    shader.uniform3fv(LLShaderMgr::MOONLIGHT_COLOR, 1, mMoonDiffuse.mV);

    shader.uniform1f(LLShaderMgr::REFLECTION_PROBE_MAX_LOD, mReflectionMapManager.mMaxProbeLOD);

    fs_bind_skin_lighting(shader); // <FS:Trish/>
}


LLColor3 pow3f(LLColor3 v, F32 f)
{
    v.mV[0] = powf(v.mV[0], f);
    v.mV[1] = powf(v.mV[1], f);
    v.mV[2] = powf(v.mV[2], f);
    return v;
}

LLVector4 pow4fsrgb(LLVector4 v, F32 f)
{
    v.mV[0] = powf(v.mV[0], f);
    v.mV[1] = powf(v.mV[1], f);
    v.mV[2] = powf(v.mV[2], f);
    return v;
}

// <FS:Trish> Water caustics: uniforms for fsCausticsF.glsl in the sun light pass. Left at zero
// strength in reflection probe captures, which would freeze one frame of the animation.
glm::vec2 fs_agent_origin_wrapped()
{
    const LLVector3d origin = gAgent.getPosGlobalFromAgent(LLVector3::zero);
    auto wrap = [](F64 v) { const F64 w = fmod(v, 4096.0); return (F32)(w < 0.0 ? w + 4096.0 : w); };
    return glm::vec2(wrap(origin.mdV[VX]), wrap(origin.mdV[VY]));
}

void fs_bind_water_caustics(LLGLSLShader& shader)
{
    static LLCachedControl<bool> enabled(gSavedSettings, "FSRenderWaterCaustics", false);
    static LLCachedControl<F32> strength(gSavedSettings, "FSRenderWaterCausticsStrength", 1.f);
    static LLCachedControl<F32> scale(gSavedSettings, "FSRenderWaterCausticsScale", 1.5f);
    static LLCachedControl<F32> speed(gSavedSettings, "FSRenderWaterCausticsSpeed", 1.f);
    static LLStaticHashedString s_params("fs_caustic_params");
    static LLStaticHashedString s_inv_view_name("fs_caustic_inv_view");

    if (!enabled || shader.getUniformLocation(s_params) < 0)
    {
        return;
    }

    // The pattern only moves by whole turns of this phase, so wrapping it at a multiple of 2 pi
    // is seamless
    constexpr F64 wrap = 6283.185307179586; // 1000 turns
    const F32 phase = (F32)fmod(LLFrameTimer::getElapsedSeconds() * llclamp((F32)speed, 0.f, 10.f), wrap);
    shader.uniform4f(s_params,
                     gCubeSnapshot ? 0.f : llclamp((F32)strength, 0.f, 10.f),
                     1.f / llclamp((F32)scale, 0.1f, 20.f),
                     phase,
                     0.f);
    // Probe faces: strength 0, and fsWaterCaustics returns before reading anything else, so the inverse view and
    // the region list below (built and sorted on every bind) are not needed
    if (gCubeSnapshot)
    {
        return;
    }

    // The inverse view and the region list are worked out once per frame and view: the soften programs bind this up
    // to 4 times a frame (FSPerfTiledSoftenLight), each time inverting the view and building and sorting the list
    static glm::mat4 s_view(0.f);
    static glm::mat4 s_inv_view(1.f);
    const glm::mat4 view = get_current_modelview();
    if (view != s_view)
    {
        s_view = view;
        s_inv_view = glm::inverse(view);
    }
    // To agent space plus the agent space origin's global position wrapped at 4096 m, so the pattern
    // keeps to the world instead of jumping at every region crossing (agent space is re-based there).
    // The region rectangles below get the same offset; heights are untouched.
    const glm::vec2 world_xy = fs_agent_origin_wrapped();
    glm::mat4 to_world = s_inv_view;
    to_world[3].x += world_xy.x;
    to_world[3].y += world_xy.y;
    shader.uniformMatrix4fv(s_inv_view_name, 1, GL_FALSE, glm::value_ptr(to_world));

    // Each region's own water height, nearest to the camera first (fsCausticsF.glsl)
    static LLStaticHashedString s_region_count("fs_caustic_region_count");
    static LLStaticHashedString s_region_rect("fs_caustic_region_rect");
    static LLStaticHashedString s_region_water("fs_caustic_region_water");
    constexpr S32 MAX_REGIONS = 16;
    struct RegionWater
    {
        F32 mDist;
        LLVector4 mRect;
        F32 mWater;
    };
    static U32 s_regions_frame = U32_MAX;
    static LLVector3 s_regions_camera;
    static S32 count = 0;
    static LLVector4 rects[MAX_REGIONS];
    static F32 water[MAX_REGIONS] = {};
    const LLVector3 camera = LLViewerCamera::getInstance()->getOrigin();
    if (s_regions_frame != gFrameCount || s_regions_camera != camera)
    {
        s_regions_frame = gFrameCount;
        s_regions_camera = camera;
        static std::vector<RegionWater> regions;
        regions.clear();
        for (LLViewerRegion* region : LLWorld::getInstance()->getRegionList())
        {
            if (!region)
            {
                continue;
            }
            const LLVector3 origin = region->getOriginAgent();
            const F32 width = region->getWidth();
            const F32 dx = llmax(llmax(origin.mV[VX] - camera.mV[VX], camera.mV[VX] - (origin.mV[VX] + width)), 0.f);
            const F32 dy = llmax(llmax(origin.mV[VY] - camera.mV[VY], camera.mV[VY] - (origin.mV[VY] + width)), 0.f);
            regions.push_back({ dx * dx + dy * dy,
                                LLVector4(origin.mV[VX], origin.mV[VY], origin.mV[VX] + width, origin.mV[VY] + width),
                                region->getWaterHeight() });
        }
        std::sort(regions.begin(), regions.end(), [](const RegionWater& a, const RegionWater& b) { return a.mDist < b.mDist; });
        count = llmin((S32)regions.size(), MAX_REGIONS);
        for (S32 i = 0; i < count; ++i)
        {
            rects[i] = regions[i].mRect;
            rects[i].mV[VX] += world_xy.x;
            rects[i].mV[VY] += world_xy.y;
            rects[i].mV[VZ] += world_xy.x;
            rects[i].mV[VW] += world_xy.y;
            water[i] = regions[i].mWater;
        }
    }
    shader.uniform1i(s_region_count, count);
    if (count > 0)
    {
        shader.uniform4fv(s_region_rect, count, rects[0].mV);
        shader.uniform1fv(s_region_water, count, water);
    }
}
// </FS:Trish>

// <FS:Trish> Backlit foliage: strength of the sunlight seen through alpha masked leaves, for
// softenLightF.glsl. Programs built without FS_FOLIAGE have no such uniform.
void fs_bind_foliage(LLGLSLShader& shader)
{
    static LLCachedControl<F32> strength(gSavedSettings, "FSRenderFoliageStrength", 1.f);
    static LLStaticHashedString s_foliage("fs_foliage");
    shader.uniform1f(s_foliage, llclamp((F32)strength, 0.f, 4.f));
}
// </FS:Trish>

// <FS:Trish> Wet shoreline band: uniforms for fsWetShoreF.glsl in the sun light pass. The swells
// stand still in reflection probe captures, which keep one frame of them.
void fs_bind_wet_shore(LLGLSLShader& shader)
{
    static LLCachedControl<bool> enabled(gSavedSettings, "FSRenderWetShore", false);
    static LLCachedControl<F32> strength(gSavedSettings, "FSRenderWetShoreStrength", 1.f);
    static LLCachedControl<F32> height(gSavedSettings, "FSRenderWetShoreHeight", 0.35f);
    static LLCachedControl<F32> swell(gSavedSettings, "FSRenderWetShoreSwell", 0.15f);
    static LLStaticHashedString s_params("fs_wet_shore_params");
    static LLStaticHashedString s_inv_view("fs_wet_shore_inv_view");
    static LLStaticHashedString s_offset("fs_wet_shore_offset");

    if (!enabled || shader.getUniformLocation(s_params) < 0)
    {
        return;
    }

    // The swells' phases and the noise offset are worked out in F64 and wrapped where the
    // pattern repeats (a whole turn; a period of whole noise cells), so nothing pops when time
    // grows or when the agent's region, which agent space is relative to, changes
    constexpr F64 NOISE_PERIOD_M = 1000.0; // metres (FS_WET_SHORE_PERIOD); fsWetShoreF.glsl's noise repeats there
    constexpr F64 TWO_PI = 6.283185307179586;
    const F64 t = gCubeSnapshot ? 0.0 : LLFrameTimer::getElapsedSeconds().value();
    LLVector3d origin;
    if (LLViewerRegion* region = gAgent.getRegion())
    {
        origin = region->getOriginGlobal();
    }
    const F64 phase1 = fmod(t * 0.45 + origin.mdV[VX] * 0.11 + origin.mdV[VY] * 0.07, TWO_PI);
    const F64 phase2 = fmod(t * 0.31 - origin.mdV[VX] * 0.05 - origin.mdV[VY] * 0.13, TWO_PI);
    shader.uniform4f(s_params,
                     llclamp((F32)strength, 0.f, 1.f),
                     llclamp((F32)height, 0.f, 5.f),
                     0.f,
                     llclamp((F32)swell, 0.f, 2.f));
    shader.uniform4f(s_offset,
                     (F32)fmod(origin.mdV[VX], NOISE_PERIOD_M),
                     (F32)fmod(origin.mdV[VY], NOISE_PERIOD_M),
                     (F32)phase1,
                     (F32)phase2);

    const glm::mat4 inv_view = glm::inverse(get_current_modelview());
    shader.uniformMatrix4fv(s_inv_view, 1, GL_FALSE, glm::value_ptr(inv_view));
}
// </FS:Trish>

// <FS:Trish> Whether renderDeferredLighting blurs the light map after the sun pass (the same test)
bool fs_light_map_blurred()
{
    const bool pcss_shadows = LLPipeline::RenderShadowPCSS && LLPipeline::RenderShadowDetail > 0;
    return (pcss_shadows || LLPipeline::RenderDeferredSSAO) && LLPipeline::RenderShadowBlurSize != 0.f && !gCubeSnapshot;
}

// </FS:Trish>

// <FS:Trish> Per frame uniforms of the extra sun shadow terms (fsShadowExtrasF.glsl, fsShadowFadeF.glsl).
// Programs built without a feature have no such uniforms, and setting them is then a no-op.
void fs_bind_sun_shadow_extras(LLGLSLShader& shader, const glm::mat4& modelview)
{
    static LLCachedControl<bool> cloud_shadows(gSavedSettings, "FSRenderCloudShadows", false);
    static LLCachedControl<F32> cloud_strength(gSavedSettings, "FSRenderCloudShadowStrength", 0.6f);
    static LLCachedControl<F32> cloud_softness(gSavedSettings, "FSRenderCloudShadowSoftness", 0.3f);
    static LLCachedControl<bool> smooth_fade(gSavedSettings, "FSRenderShadowSmoothFade", false);

    // Smooth fade: dither the cascade transitions only where the shadow blur runs after this pass
    // (the same test as renderDeferredLighting's) to turn the dither into a smooth change; set on
    // every bind, as the probe program also draws probe captures
    {
        static const LLStaticHashedString sCascadeDither("fs_shadow_cascade_dither");
        const bool blur = ((LLPipeline::RenderShadowPCSS && LLPipeline::RenderShadowDetail > 0) || LLPipeline::RenderDeferredSSAO) &&
                          LLPipeline::RenderShadowBlurSize != 0.f;
        shader.uniform1i(sCascadeDither, (smooth_fade && blur && !gCubeSnapshot) ? 1 : 0);
    }

    if (gCubeSnapshot)
    {
        return; // the shaders leave probe captures alone
    }

    if (cloud_shadows)
    {
        // The sky's cloud layer (cloudsV/cloudsF.glsl and LLDrawPoolWLSky::renderSkyCloudsDeferred),
        // anchored to the world at the sky's max_y above the camera
        static const LLStaticHashedString sCloudShadow("fs_cloud_shadow");
        static const LLStaticHashedString sCloudMap("fs_cloud_map");
        static const LLStaticHashedString sCloudPosDensity1("fs_cloud_pos_density1");
        static const LLStaticHashedString sCloudPosDensity2("fs_cloud_pos_density2");
        static const LLStaticHashedString sCloudParams("fs_cloud_params");
        static const LLStaticHashedString sCloudLightOffset("fs_cloud_light_offset");
        static const LLStaticHashedString sCloudViewToWorld("fs_cloud_view_to_world");

        LLSettingsSky::ptr_t psky = LLEnvironment::instance().getCurrentSky();
        LLViewerTexture* noise = gSky.mVOSkyp ? gSky.mVOSkyp->getCloudNoiseTex() : nullptr;
        LLViewerTexture* noise_next = gSky.mVOSkyp ? gSky.mVOSkyp->getCloudNoiseTexNext() : nullptr;
        F32 strength = llclamp((F32)cloud_strength, 0.f, 1.f);
        if (!psky || (!noise && !noise_next) || !gPipeline.canUseWindLightShaders() ||
            !gPipeline.hasRenderType(LLPipeline::RENDER_TYPE_CLOUDS))
        {
            strength = 0.f; // no clouds in the sky, none on the ground
        }
        shader.uniform2f(sCloudShadow, strength, llclamp((F32)cloud_softness, 0.f, 1.f));

        if (strength > 0.f)
        {
            F32 blend_factor = (F32)psky->getBlendFactor();
            if (psky->getCloudScrollRate().isExactlyZero())
            {
                blend_factor = 0.f;
            }
            if (noise && (!noise_next || noise == noise_next))
            {
                shader.bindTexture(LLShaderMgr::CLOUD_NOISE_MAP, noise, LLTexUnit::TT_TEXTURE);
                blend_factor = 0.f;
            }
            else if (!noise)
            {
                shader.bindTexture(LLShaderMgr::CLOUD_NOISE_MAP, noise_next, LLTexUnit::TT_TEXTURE);
                blend_factor = 0.f;
            }
            else
            {
                shader.bindTexture(LLShaderMgr::CLOUD_NOISE_MAP, noise, LLTexUnit::TT_TEXTURE);
                shader.bindTexture(LLShaderMgr::CLOUD_NOISE_MAP_NEXT, noise_next, LLTexUnit::TT_TEXTURE);
            }

            const F32 cloud_scale = llmax(psky->getCloudScale(), 0.001f);
            const F32 height = llclamp(psky->getMaxY(), 500.f, 10000.f);
            // the sky dome's planar uv: a direction d maps to (d.east / 2 - 1, -d.north / 2) / cloud_scale + 0.5,
            // so a layer at height H takes 1 / (2 H cloud_scale) uv per metre. The noise repeats every 16
            // units of this uv, so the camera's global position is wrapped by that in double precision.
            const F64 uv_per_m = 1.0 / (2.0 * (F64)height * (F64)cloud_scale);
            const LLVector3d cam = gAgent.getPosGlobalFromAgent(LLViewerCamera::getInstance()->getOrigin());
            const F64 u = fmod(cam.mdV[VX] * uv_per_m + 0.5 - 1.0 / (F64)cloud_scale, 16.0);
            const F64 v = fmod(-cam.mdV[VY] * uv_per_m + 0.5, 16.0);
            shader.uniform4f(sCloudMap, (F32)u, (F32)v, (F32)uv_per_m, height);

            // the scroll as LLSettingsVOSky::applySpecial adds it (x flipped)
            const LLColor3 d1 = psky->getCloudPosDensity1();
            const LLVector2 scroll = LLEnvironment::instance().getCloudScrollDelta();
            shader.uniform3f(sCloudPosDensity1, d1.mV[0] - scroll.mV[0], d1.mV[1] + scroll.mV[1], d1.mV[2]);
            const LLColor3 d2 = psky->getCloudPosDensity2();
            shader.uniform3f(sCloudPosDensity2, d2.mV[0], d2.mV[1], d2.mV[2]);
            shader.uniform4f(sCloudParams, cloud_scale, psky->getCloudVariance(), psky->getCloudShadow(), blend_factor);
            const LLVector4 light_norm = LLEnvironment::instance().getClampedLightNorm();
            shader.uniform2f(sCloudLightOffset, light_norm.mV[0] * 0.0125f, light_norm.mV[2] * 0.0125f);
            const glm::mat4 view_to_world = glm::inverse(modelview);
            shader.uniformMatrix4fv(sCloudViewToWorld, 1, GL_FALSE, glm::value_ptr(view_to_world));
        }
    }
}

// <FS:Trish> FSRenderShadowSlopeBias: a sun program that takes the surface's slope from the depth
// buffer (fsShadowSlopeF.glsl) keeps only part of the fixed sun shadow bias and offset that
// bindDeferredShader gave it. Probe captures keep them whole: they use the shading normal.
void fs_bind_shadow_slope_bias(LLGLSLShader& shader)
{
    if (gCubeSnapshot || !shader.mDefines.count("FS_SHADOW_DEPTH_SLOPE"))
    {
        return;
    }
    static LLCachedControl<F32> keep_setting(gSavedSettings, "FSRenderShadowSlopeBiasConstant", 0.5f);
    const F32 keep = llclamp((F32)keep_setting, 0.f, 1.f);
    shader.uniform1f(LLShaderMgr::DEFERRED_SHADOW_BIAS, LLPipeline::RenderShadowBias * keep);
    shader.uniform1f(LLShaderMgr::DEFERRED_SHADOW_OFFSET, LLPipeline::RenderShadowOffset * keep);
}
// </FS:Trish>

// Takes the cloud noise textures fs_bind_sun_shadow_extras bound off their units again
void fs_unbind_sun_shadow_extras(LLGLSLShader& shader)
{
    shader.disableTexture(LLShaderMgr::CLOUD_NOISE_MAP);
    shader.disableTexture(LLShaderMgr::CLOUD_NOISE_MAP_NEXT);
}
// </FS:Trish>

// <FS:Trish> Skin subsurface scattering (FSRenderSkinSSS). A separable, depth-aware blur of the
// light falling on avatar skin, with the d'Eon/Jimenez skin profile (red widest), so light bleeds
// softly past shadow edges and around ears and fingers. The shader divides the lit colour by the
// g-buffer albedo, blurs that irradiance and multiplies the albedo back, so skin texture stays
// sharp; irradiance above what diffuse light can reach is held out of the blur, so highlights
// stay crisp (see fsSkinSSSF.glsl). Avatar pixels carry a biased g-buffer flag while the setting
// is on (see LLShaderMgr::loadShaderFile); a skin-tone weight on the albedo keeps it off most
// clothing. Horizontal pass into the scratch mRT->deferredLight (free between the light passes
// and renderFinalize), vertical pass blended back over the screen. Runs after the local lights
// and before alpha, with the screen target bound, and leaves it bound.
// FSRenderSkinSSSTranslucency adds sunlight transmitted through thin backlit skin in the
// vertical pass, measuring thickness in sun cascades 0 and 1 read as raw depth through the PCSS
// depth-fetch sampler (GL 3.3), so it needs sun shadows.
// FSRenderSkinDetectMaterial adds a material test to the skin weight (fsSkinUtil.glsl), which
// reads the g-buffer's specular attachment; FSRenderSkinDebug replaces both passes with a tint
// of the avatar pixels by that weight.
// tiled: the sun light pass of this light pass classified the screen's tiles (FSPerfTiledSoftenLight),
// so both passes are drawn over the tiles with an avatar surface only (FSTiledSoften::skinProgram):
// the shader writes nothing that is read elsewhere and reads the scratch at skin pixels only.
void fs_render_skin_sss(LLRenderTarget* screen, bool tiled)
{
    static LLCachedControl<bool> enabled(gSavedSettings, "FSRenderSkinSSS", false);
    static LLCachedControl<F32> strength(gSavedSettings, "FSRenderSkinSSSStrength", 1.0f);
    static LLCachedControl<F32> radius(gSavedSettings, "FSRenderSkinSSSRadius", 1.5f);
    static LLCachedControl<F32> tint(gSavedSettings, "FSRenderSkinSSSTint", 1.0f);
    static LLCachedControl<F32> tone_match(gSavedSettings, "FSRenderSkinSSSToneMatch", 0.8f);
    static LLCachedControl<F32> translucency(gSavedSettings, "FSRenderSkinSSSTranslucency", 1.0f);
    static LLCachedControl<F32> exposure(gSavedSettings, "RenderExposure", 1.f);
    static LLCachedControl<F32> tone_range(gSavedSettings, "FSRenderSkinToneRange", 0.5f);
    static LLCachedControl<bool> debug_view(gSavedSettings, "FSRenderSkinDebug", false);

    // The flag needs the 16 bit normal attachment; the 2 bit alpha of the non-HDR one drops it
    if (!enabled || gCubeSnapshot || !gFSSkinSSSProgram.isComplete() || !LLRender::sGBufferNormHDR || radius <= 0.f)
    {
        return;
    }

    // The debug view replaces the effect: only its vertical pass runs, tinting avatar pixels
    const bool debug = debug_view;
    const bool scatter = strength > 0.f && !debug;
    const bool translucent = translucency > 0.f && !debug && LLPipeline::RenderShadowDetail > 0 &&
                             gGLManager.mGLVersion >= 3.29f && gPipeline.getSunShadowTarget(0)->isComplete() &&
                             gPipeline.getSunShadowTarget(1)->isComplete();
    if (!scatter && !translucent && !debug)
    {
        return;
    }

    LLRenderTarget* gbuffer = &gPipeline.mRT->deferredScreen;
    LLRenderTarget* scratch = &gPipeline.mRT->deferredLight;
    if (!scratch->isComplete() || scratch->getWidth() != screen->getWidth() || scratch->getHeight() != screen->getHeight())
    {
        return;
    }

    LL_PROFILE_ZONE_NAMED_CATEGORY_PIPELINE("renderDeferredLighting - skin sss");
    LL_PROFILE_GPU_ZONE("skin sss");

    static LLStaticHashedString s_pass("sss_pass");
    static LLStaticHashedString s_strength("sss_strength");
    static LLStaticHashedString s_radius("sss_radius");
    static LLStaticHashedString s_tint("sss_tint");
    static LLStaticHashedString s_tone_match("sss_tone_match");
    static LLStaticHashedString s_max_px("sss_max_px");
    static LLStaticHashedString s_exposure("exposure");
    static LLStaticHashedString s_translucency("sss_translucency");
    static LLStaticHashedString s_debug("sss_debug");
    static LLStaticHashedString s_tone_range("fs_skin_tone_range");

    // Cap on the kernel reach, so a face right against the camera costs no more than a close-up
    const F32 max_px = llclamp(screen->getHeight() * 0.1f, 16.f, 256.f);

    LLGLDepthTest depth(GL_FALSE, GL_FALSE);
    LLGLDisable cull(GL_CULL_FACE);

    // FSPerfTiledSoftenLight: the build over the avatar tiles when the screen was classified
    LLGLSLShader* fs_tile_shader = tiled ? FSTiledSoften::skinProgram(*screen) : nullptr;
    LLGLSLShader& shader = fs_tile_shader ? *fs_tile_shader : gFSSkinSSSProgram;
    shader.bind(); // also uploads the sky uniforms the diffuse ceiling reads (it is in mShaderList; the tiled build
                   // takes them on its next bind after FSTiledSoften::markUniformsDirty)
    shader.bindTexture(LLShaderMgr::DEFERRED_DIFFUSE, gbuffer, false, LLTexUnit::TFO_POINT, 0);
    shader.bindTexture(LLShaderMgr::NORMAL_MAP, gbuffer, false, LLTexUnit::TFO_POINT, 2);
    shader.bindTexture(LLShaderMgr::DEFERRED_SPECULAR, gbuffer, false, LLTexUnit::TFO_POINT, 1); // material score only (-1 without it)
    shader.bindTexture(LLShaderMgr::DEFERRED_DEPTH, gbuffer, true, LLTexUnit::TFO_POINT);
    shader.bindTexture(LLShaderMgr::EXPOSURE_MAP, &gPipeline.mExposureMap);
    shader.uniform2f(LLShaderMgr::DEFERRED_SCREEN_RES, (GLfloat)screen->getWidth(), (GLfloat)screen->getHeight());
    shader.uniform1f(s_strength, llclamp((F32)strength, 0.f, 1.f));
    shader.uniform1f(s_radius, llclamp((F32)radius, 0.f, 4.f));
    shader.uniform1f(s_tint, llclamp((F32)tint, 0.f, 1.f));
    shader.uniform1f(s_tone_match, llclamp((F32)tone_match, 0.f, 1.f));
    shader.uniform1f(s_max_px, max_px);
    shader.uniform1f(s_exposure, llclamp((F32)exposure, 0.5f, 4.f)); // as the tone mapper clamps it
    shader.uniform1f(s_translucency, translucent ? llclamp((F32)translucency, 0.f, 4.f) : 0.f);
    shader.uniform1i(s_debug, debug ? 1 : 0);
    shader.uniform1f(s_tone_range, llclamp((F32)tone_range, 0.f, 1.f));
    // Skin polish: how much of the albedo goes in before the blur (FS_SKIN_ALBEDO_SPLIT)
    {
        static LLCachedControl<F32> albedo_split(gSavedSettings, "FSRenderSkinAlbedoSplitAmount", 1.f);
        static LLStaticHashedString s_albedo_split("fs_skin_albedo_split");
        shader.uniform1f(s_albedo_split, llclamp((F32)albedo_split, 0.f, 1.f));
    }
    // Painted hair (a Bakes on Mesh hair base, brows) neither scatters nor glows (fsSkinHair)
    {
        static LLCachedControl<F32> hair_filter(gSavedSettings, "FSRenderSkinHairFilter", 1.0f);
        static LLStaticHashedString s_hair_filter("fs_skin_hair_filter");
        shader.uniform1f(s_hair_filter, llclamp((F32)hair_filter, 0.f, 1.f));
        static LLCachedControl<bool> bakes_only(gSavedSettings, "FSRenderSkinBakesOnly", true);
        static LLStaticHashedString s_bakes_only("fs_skin_bakes_only");
        shader.uniform1f(s_bakes_only, bakes_only ? 1.f : 0.f); // fsSkinWeightParts: no material test on bakes
    }
    if (translucent)
    {
        // As bindDeferredShader sets them for the sun pass
        F32 mat[16 * 6];
        for (U32 i = 0; i < 6; i++)
        {
            memcpy(mat + 16 * i, glm::value_ptr(gPipeline.mSunShadowMatrix[i]), sizeof(F32) * 16);
        }
        shader.uniformMatrix4fv(LLShaderMgr::DEFERRED_SHADOW_MATRIX, 6, false, mat);
        fs_upload_shadow_plane_matrices(shader, gPipeline.mSunShadowMatrix); // the receiver plane's matrices with them
        shader.uniform4fv(LLShaderMgr::DEFERRED_SHADOW_CLIP, 1, gPipeline.mSunClipPlanes.mV);
        shader.uniform3fv(LLShaderMgr::DEFERRED_SUN_DIR, 1, gPipeline.mTransformedSunDir.mV);
        shader.uniform3fv(LLShaderMgr::DEFERRED_MOON_DIR, 1, gPipeline.mTransformedMoonDir.mV);
    }

    // Horizontal: screen -> scratch, every pixel written (not needed for translucency alone)
    if (scatter)
    {
        LLGLDisable blend(GL_BLEND);
        scratch->bindTarget();
        shader.bindTexture(LLShaderMgr::ALTERNATE_DIFFUSE_MAP, screen, false, LLTexUnit::TFO_POINT);
        shader.uniform1i(s_pass, 0);
        if (fs_tile_shader)
        {
            FSTiledSoften::drawSkin(); // the avatar tiles: every skin pixel the vertical pass reads is in them
        }
        else
        {
            gPipeline.mScreenTriangleVB->setBuffer();
            gPipeline.mScreenTriangleVB->drawArrays(LLRender::TRIANGLES, 0, 3);
        }
        scratch->flush();
    }

    // Vertical: scratch -> screen, premultiplied (the shader's alpha already holds the weight
    // and the highlight share it leaves alone); the screen's alpha is glow and stays
    {
        gGL.setColorMask(true, false);
        LLGLEnable blend(GL_BLEND);
        gGL.blendFunc(LLRender::BF_ONE, LLRender::BF_ONE_MINUS_SOURCE_ALPHA);
        shader.bindTexture(LLShaderMgr::ALTERNATE_DIFFUSE_MAP, scratch, false, LLTexUnit::TFO_POINT);
        shader.uniform1i(s_pass, 1);
        if (translucent)
        {
            gPipeline.bindShadowDepthFetch(shader, true);
        }
        if (fs_tile_shader)
        {
            FSTiledSoften::drawSkin(); // the avatar tiles: every pixel this pass writes is in them
        }
        else
        {
            gPipeline.mScreenTriangleVB->setBuffer();
            gPipeline.mScreenTriangleVB->drawArrays(LLRender::TRIANGLES, 0, 3);
        }
        if (translucent)
        {
            gPipeline.bindShadowDepthFetch(shader, false); // release the units and the sampler
        }
        gGL.setSceneBlendType(LLRender::BT_ALPHA);
        gGL.setColorMask(true, true);
    }

    shader.unbind();
}
// </FS:Trish>

// <FS:Trish> Half-resolution GTAO (FSRenderGTAOHalfRes). Evaluates GTAO once per 2x2 pixels of
// the light map into mMainRT.fsGTAOHalf (fsGTAOHalfF.glsl: visibility, view depth, geometric
// normal), for the sun program's joint bilateral upsample (fsGTAOUpsampleF.glsl) to read. Call
// with the light map bound, right before the sun program is bound: the pass nests its own target
// and returns to the light map. Returns the target to read, or null when the sun program has the
// full-resolution GTAO linked (setting off, or the half pass did not build).
LLRenderTarget* fs_render_gtao_half(LLRenderTarget* light_map)
{
    LLRenderTarget& target = gPipeline.mMainRT.fsGTAOHalf;
    if (!gFSGTAOHalfProgram.isComplete())
    {
        if (target.isComplete())
        {
            target.release();
        }
        return nullptr;
    }

    // Rounded up, so an odd last row or column still has a texel; fsGTAOHalfF.glsl clamps the
    // block to the full size
    const U32 res_x = (light_map->getWidth() + 1) / 2;
    const U32 res_y = (light_map->getHeight() + 1) / 2;
    if (!target.isComplete() || target.getWidth() != res_x || target.getHeight() != res_y)
    {
        if (!target.allocate(res_x, res_y, GL_RGBA16F))
        {
            target.release();
            return nullptr;
        }
    }

    LL_PROFILE_ZONE_NAMED_CATEGORY_PIPELINE("renderDeferredLighting - gtao half");
    LL_PROFILE_GPU_ZONE("gtao half");

    static LLCachedControl<F32> radius(gSavedSettings, "FSRenderGTAORadius", 1.f);
    static LLCachedControl<F32> intensity(gSavedSettings, "FSRenderGTAOIntensity", 1.5f);
    static LLStaticHashedString s_radius("fs_gtao_radius");
    static LLStaticHashedString s_intensity("fs_gtao_intensity");

    LLGLSLShader& shader = gFSGTAOHalfProgram;
    target.bindTarget();
    gPipeline.bindDeferredShader(shader);
    // GTAO's radius and pixel ceiling stay in full-resolution terms; bindDeferredShader set
    // screen_res to the g-buffer size, which the light map shares
    shader.uniform2f(LLShaderMgr::DEFERRED_SCREEN_RES, (GLfloat)light_map->getWidth(), (GLfloat)light_map->getHeight());
    shader.uniform1f(s_radius, llclamp((F32)radius, 0.05f, 10.f));
    shader.uniform1f(s_intensity, llclamp((F32)intensity, 0.1f, 8.f));
    {
        LLGLDisable blend(GL_BLEND);
        LLGLDepthTest depth(GL_FALSE, GL_FALSE);
        gPipeline.mScreenTriangleVB->setBuffer();
        gPipeline.mScreenTriangleVB->drawArrays(LLRender::TRIANGLES, 0, 3);
    }
    gPipeline.unbindDeferredShader(shader);
    target.flush();
    return &target;
}

// The sun program's upsample reads the half-resolution GTAO as occlusionMap: attachment index of
// gtao_half (2 when it is the indirect walk's target, fs_render_gtao_from_indirect)
void fs_bind_gtao_half(LLGLSLShader& sun_shader, LLRenderTarget* gtao_half, U32 index)
{
    if (gtao_half)
    {
        sun_shader.bindTexture(LLShaderMgr::OCCLUSION_MAP, gtao_half, false, LLTexUnit::TFO_POINT, index);
    }
    else if (sun_shader.getTextureChannel(LLShaderMgr::OCCLUSION_MAP) > -1)
    {
        // Built with the upsample but the pass could not run: read as unoccluded
        gGL.getTexUnit(sun_shader.getTextureChannel(LLShaderMgr::OCCLUSION_MAP))->bindFast(LLViewerFetchedTexture::sWhiteImagep);
    }
}
// </FS:Trish>

// <FS:Trish> Bent normals and screen-space indirect light (FSRenderBentNormals, FSRenderSSGI).
// Two RGBA16F attachments: indirect light and view depth, bent normal offset and view depth. The
// walk's own target takes a third with GTAO from the walk (FS_IND_AO): visibility, view depth and
// geometric normal, fsGTAOHalfF.glsl's layout.
static bool fs_ensure_indirect_target(LLRenderTarget& target, U32 width, U32 height, U32 attachments = 2)
{
    if (target.isComplete() && target.getWidth() == width && target.getHeight() == height &&
        target.getNumTextures() == attachments)
    {
        return true;
    }
    target.release();
    bool ok = target.allocate(width, height, GL_RGBA16F);
    for (U32 i = 1; ok && i < attachments; ++i)
    {
        ok = target.addColorAttachment(GL_RGBA16F);
    }
    if (ok)
    {
        return true;
    }
    target.release();
    return false;
}

// FSRenderGTAOFromSSGI: whether the walk program was built with the GTAO output and the setting
// still asks for it (a change reloads the shaders, but not before this frame)
static bool fs_indirect_has_ao()
{
    static LLCachedControl<bool> gtao_from_ssgi(gSavedSettings, "FSRenderGTAOFromSSGI", true);
    return gtao_from_ssgi && gFSIndirectHalfProgram.isComplete() && gFSIndirectHalfProgram.mDefines.count("FS_IND_AO");
}

static void fs_release_indirect()
{
    gPipeline.mMainRT.fsIndirectHalf.release();
    gPipeline.mFSIndirectHistory[0].release();
    gPipeline.mFSIndirectHistory[1].release();
    gPipeline.mFSIndirectHistoryFrame = 0;
}

// Finds the bent normals and the bounced light once per 2x2 pixels (fsIndirectHalfF.glsl), then
// blends them with the last frame's (fsIndirectTemporalF.glsl). Call before the soften program is
// bound: either from the AO stage (fs_render_gtao_from_indirect, when the walk also writes the AO) or
// with the screen bound just before soften. The passes nest their own targets and return to whatever
// was bound. Returns the blended target for the soften pass's upsample, or null when it is off, did
// not build, or for a probe capture.
LLRenderTarget* fs_render_indirect(LLRenderTarget* screen)
{
    if (!gFSIndirectHalfProgram.isComplete() || !gFSIndirectTemporalProgram.isComplete() ||
        !gDeferredSoftenProgram.mDefines.count("FS_INDIRECT"))
    {
        if (gPipeline.mFSIndirectHistoryFrame != 0 || gPipeline.mMainRT.fsIndirectHalf.isComplete())
        {
            fs_release_indirect();
        }
        return nullptr;
    }
    if (gCubeSnapshot)
    {
        return nullptr;
    }

    const U32 full_x = screen->getWidth();
    const U32 full_y = screen->getHeight();
    const U32 res_x = (full_x + 1) / 2;
    const U32 res_y = (full_y + 1) / 2;

    LLRenderTarget& raw = gPipeline.mMainRT.fsIndirectHalf;
    bool history = true;
    for (LLRenderTarget& target : gPipeline.mFSIndirectHistory)
    {
        if (!target.isComplete() || target.getWidth() != res_x || target.getHeight() != res_y)
        {
            history = false;
        }
    }
    // the GTAO output goes with the program build, whatever the setting says until it reloads
    const bool ao_built = gFSIndirectHalfProgram.mDefines.count("FS_IND_AO") > 0;
    if (!fs_ensure_indirect_target(raw, res_x, res_y, ao_built ? 3 : 2) ||
        !fs_ensure_indirect_target(gPipeline.mFSIndirectHistory[0], res_x, res_y) ||
        !fs_ensure_indirect_target(gPipeline.mFSIndirectHistory[1], res_x, res_y))
    {
        fs_release_indirect();
        return nullptr;
    }

    LL_PROFILE_ZONE_NAMED_CATEGORY_PIPELINE("renderDeferredLighting - indirect half");
    LL_PROFILE_GPU_ZONE("indirect half");

    static LLCachedControl<F32> radius(gSavedSettings, "FSRenderSSGIRadius", 2.f);
    const U32 frame = LLFrameTimer::getFrameCount();
    history = history && gPipeline.mFSIndirectHistoryFrame != 0 && gPipeline.mFSIndirectHistoryFrame + 1 == frame;

    LLGLDisable blend(GL_BLEND);
    LLGLDepthTest depth(GL_FALSE, GL_FALSE);

    // this frame, noisy
    {
        static LLStaticHashedString s_full_res("fs_ind_full_res");
        static LLStaticHashedString s_params("fs_ind_params");
        LLGLSLShader& shader = gFSIndirectHalfProgram;
        raw.bindTarget();
        gPipeline.bindDeferredShader(shader); // the g-buffer, the scene map, inv_proj
        shader.uniform2f(s_full_res, (GLfloat)full_x, (GLfloat)full_y);
        shader.uniform2f(LLShaderMgr::DEFERRED_SCREEN_RES, (GLfloat)full_x, (GLfloat)full_y);
        // Without TAA or FSR to average a moving pattern the walk keeps a fixed one (frame offset 0): a pattern that
        // rotated each frame left the indirect light and bent normals shimmering, and raw 2-slice noise on
        // disocclusions while the history caught up. The AO it can also make (FSRenderGTAOFromSSGI) is read without
        // any temporal blend, as the separate GTAO pass's fixed pattern was.
        const bool fixed_noise = !FSTAA::frameActive() && !FSFSR::frameActive();
        shader.uniform4f(s_params, llclamp((F32)radius, 0.25f, 8.f), llmin((F32)full_y * 0.2f, 256.f),
                         fixed_noise ? 0.f : fmodf((F32)(frame % 4096) * 0.618034f, 1.f), fixed_noise ? 1.f : 0.f);
        if (ao_built)
        {
            // GTAO's own radius and exponent, as fs_render_gtao_half gives them (ssao_factor and ssao_max_radius came
            // with bindDeferredShader)
            static LLCachedControl<F32> gtao_radius(gSavedSettings, "FSRenderGTAORadius", 1.f);
            static LLCachedControl<F32> gtao_intensity(gSavedSettings, "FSRenderGTAOIntensity", 1.5f);
            static LLStaticHashedString s_gtao_radius("fs_gtao_radius");
            static LLStaticHashedString s_gtao_intensity("fs_gtao_intensity");
            shader.uniform1f(s_gtao_radius, llclamp((F32)gtao_radius, 0.05f, 10.f));
            shader.uniform1f(s_gtao_intensity, llclamp((F32)gtao_intensity, 0.1f, 8.f));
        }
        // FSRenderVisibilityBitmask: each sample's depth, with the program built for it
        if (shader.mDefines.count("FS_IND_VISBITS"))
        {
            static LLCachedControl<F32> vb_thickness(gSavedSettings, "FSRenderVisibilityBitmaskThickness", 0.3f);
            static LLStaticHashedString s_vb_thickness("fs_ind_vb_thickness");
            shader.uniform1f(s_vb_thickness, llclamp((F32)vb_thickness, 0.05f, 2.f));
        }
        // <FS:Trish> The scene map is last frame's: the bounce samples are looked up where they were then,
        // through the projection times inv_modelview_delta (gGLInverseDeltaModelView), taken once here.
        // mat4 only (GLM_FORCE_DEFAULT_ALIGNED_GENTYPES).
        static LLStaticHashedString s_ind_prev_clip("fs_ind_prev_clip");
        const glm::mat4 prev_clip = get_current_projection() * gGLInverseDeltaModelView;
        shader.uniformMatrix4fv(s_ind_prev_clip, 1, GL_FALSE, glm::value_ptr(prev_clip));
        // </FS:Trish>
        // <FS:Trish> FSRenderSSGIDisocclusionSlices: last frame's blended result, on the unit past the program's own, so
        // pixels without a history take more slices
        static LLCachedControl<S32> boost_slices(gSavedSettings, "FSRenderSSGIDisocclusionSlices", 6);
        static LLStaticHashedString s_hist("fs_ind_hist");
        static LLStaticHashedString s_hist_valid("fs_ind_hist_valid");
        static LLStaticHashedString s_boost("fs_ind_boost_slices");
        const S32 fs_hist_unit = shader.mActiveTextureChannels;
        const bool fs_hist_bound = history && fs_hist_unit < llmin(gGLManager.mNumTextureImageUnits, (S32)LL_NUM_TEXTURE_LAYERS);
        if (fs_hist_bound)
        {
            gGL.getTexUnit(fs_hist_unit)->bindManual(LLTexUnit::TT_TEXTURE,
                                                     gPipeline.mFSIndirectHistory[gPipeline.mFSIndirectHistoryIndex].getTexture(0));
            shader.uniform1i(s_hist, fs_hist_unit);
        }
        shader.uniform1i(s_hist_valid, fs_hist_bound ? 1 : 0);
        // a history there is but no unit to read it from is not a disocclusion: no boost, rather than every pixel's
        const bool fs_hist_unbindable = history && !fs_hist_bound;
        shader.uniform1i(s_boost, fs_hist_unbindable ? 2 : llclamp((S32)boost_slices, 2, 8));
        // </FS:Trish>
        gPipeline.mScreenTriangleVB->setBuffer();
        gPipeline.mScreenTriangleVB->drawArrays(LLRender::TRIANGLES, 0, 3);
        if (fs_hist_bound)
        {
            gGL.getTexUnit(fs_hist_unit)->unbind(LLTexUnit::TT_TEXTURE); // <FS:Trish/>
        }
        gPipeline.unbindDeferredShader(shader);
        raw.flush();
    }

    // blended with the last frames
    LLRenderTarget& prev = gPipeline.mFSIndirectHistory[gPipeline.mFSIndirectHistoryIndex];
    LLRenderTarget& next = gPipeline.mFSIndirectHistory[1 - gPipeline.mFSIndirectHistoryIndex];
    {
        static LLStaticHashedString s_inv_proj("fs_ind_inv_proj");
        static LLStaticHashedString s_to_prev("fs_ind_to_prev_view");
        static LLStaticHashedString s_proj("fs_ind_proj");
        static LLStaticHashedString s_history("fs_ind_history");
        const glm::mat4 proj = get_current_projection();
        LLGLSLShader& shader = gFSIndirectTemporalProgram;
        next.bindTarget();
        shader.bind();
        shader.bindTexture(LLShaderMgr::FS_INDIRECT_GI_MAP, &raw, false, LLTexUnit::TFO_POINT, 0);
        shader.bindTexture(LLShaderMgr::FS_INDIRECT_BENT_MAP, &raw, false, LLTexUnit::TFO_POINT, 1);
        // <FS:Trish> read texel by texel (the shader's own depth-aware 2x2)
        //shader.bindTexture(LLShaderMgr::FS_INDIRECT_GI_HISTORY, &prev, false, LLTexUnit::TFO_BILINEAR, 0);
        //shader.bindTexture(LLShaderMgr::FS_INDIRECT_BENT_HISTORY, &prev, false, LLTexUnit::TFO_BILINEAR, 1);
        shader.bindTexture(LLShaderMgr::FS_INDIRECT_GI_HISTORY, &prev, false, LLTexUnit::TFO_POINT, 0);
        shader.bindTexture(LLShaderMgr::FS_INDIRECT_BENT_HISTORY, &prev, false, LLTexUnit::TFO_POINT, 1);
        // </FS:Trish>
        shader.uniformMatrix4fv(s_inv_proj, 1, GL_FALSE, glm::value_ptr(glm::inverse(proj)));
        shader.uniformMatrix4fv(s_to_prev, 1, GL_FALSE, glm::value_ptr(gGLInverseDeltaModelView));
        shader.uniformMatrix4fv(s_proj, 1, GL_FALSE, glm::value_ptr(proj));
        // <FS:Trish> the cap of the history's weight; each texel's own comes from how long it held still (up to 16 frames)
        //shader.uniform1f(s_history, history ? 0.9f : 0.f);
        shader.uniform1f(s_history, history ? 0.94f : 0.f);
        // </FS:Trish>
        // <FS:Trish> The walk's fixed 4x4 pattern (no TAA or FSR, see fs_ind_params.w above): a 5x5 spatial filter, which
        // takes in all 16 of its offsets wherever the surface allows
        static LLStaticHashedString s_fixed("fs_ind_fixed");
        shader.uniform1i(s_fixed, (!FSTAA::frameActive() && !FSFSR::frameActive()) ? 1 : 0);
        // </FS:Trish>
        // <FS:Trish> FSRenderTemporalFilter: the motion vectors, on the unit past the program's own
        static LLStaticHashedString s_motion("fs_ind_motion");
        static LLStaticHashedString s_use_motion("fs_ind_use_motion");
        LLRenderTarget* fs_motion = FSTemporalFilter::enabled() ? FSMotionVectors::current() : nullptr;
        const S32 fs_motion_unit = shader.mActiveTextureChannels;
        const bool fs_motion_bound = fs_motion && fs_motion_unit < llmin(gGLManager.mNumTextureImageUnits, (S32)LL_NUM_TEXTURE_LAYERS);
        if (fs_motion_bound)
        {
            gGL.getTexUnit(fs_motion_unit)->bindManual(LLTexUnit::TT_TEXTURE, fs_motion->getTexture());
            shader.uniform1i(s_motion, fs_motion_unit);
        }
        shader.uniform1i(s_use_motion, fs_motion_bound ? 1 : 0);
        static LLStaticHashedString s_prev_jitter("fs_ind_prev_jitter");
        // the point at tc was put there by this frame's jittered projection, the unjittered one here puts it half this
        // frame's jitter (NDC) further: both paths take that back off, and add last frame's (its grid)
        {
            const FSFrameData& fs_frame = FSFrameData::get();
            const bool fs_jittered = FSTAAJitter::active();
            shader.uniform2f(s_prev_jitter, (fs_frame.mPrevJitterX - (fs_jittered ? fs_frame.mJitterX : 0.f)) * 0.5f,
                             (fs_frame.mPrevJitterY - (fs_jittered ? fs_frame.mJitterY : 0.f)) * 0.5f);
        }
        // </FS:Trish>
        gPipeline.mScreenTriangleVB->setBuffer();
        gPipeline.mScreenTriangleVB->drawArrays(LLRender::TRIANGLES, 0, 3);
        if (fs_motion_bound)
        {
            gGL.getTexUnit(fs_motion_unit)->unbind(LLTexUnit::TT_TEXTURE); // <FS:Trish/>
        }
        shader.unbind();
        next.flush();
    }

    gPipeline.mFSIndirectHistoryIndex = 1 - gPipeline.mFSIndirectHistoryIndex;
    gPipeline.mFSIndirectHistoryFrame = frame;
    return &next;
}

// FSRenderGTAOFromSSGI: in place of fs_render_gtao_half, runs the indirect walk early (it needs only the g-buffer
// and last frame's scene map) and returns its own target, whose attachment 2 holds the half-resolution GTAO in
// fsGTAOHalfF.glsl's layout, for fs_bind_gtao_half. Call where fs_render_gtao_half would be called. indirect
// receives the blended result for the soften pass: when it is set, the walk ran, and the soften pass must take
// it rather than run fs_render_indirect a second time this frame (that would also restart the history).
// Returns null when the walk has no GTAO output or the light map is not the screen's size (the upsample places
// its pixels by gl_FragCoord); the caller then draws the separate pass.
LLRenderTarget* fs_render_gtao_from_indirect(LLRenderTarget* light_map, LLRenderTarget* screen, LLRenderTarget*& indirect)
{
    if (!fs_indirect_has_ao() || !light_map || !screen || gCubeSnapshot ||
        light_map->getWidth() != screen->getWidth() || light_map->getHeight() != screen->getHeight())
    {
        return nullptr;
    }

    indirect = fs_render_indirect(screen);
    LLRenderTarget& raw = gPipeline.mMainRT.fsIndirectHalf;
    if (!indirect || !raw.isComplete() || raw.getNumTextures() < 3)
    {
        return nullptr;
    }

    // the separate pass's target is not drawn while this one serves
    if (gPipeline.mMainRT.fsGTAOHalf.isComplete())
    {
        gPipeline.mMainRT.fsGTAOHalf.release();
    }
    return &raw;
}

// The soften program's upsample reads the blended result as fs_indirect_gi and fs_indirect_bent
void fs_bind_indirect(LLGLSLShader& soften, LLRenderTarget* indirect)
{
    const S32 gi_channel = soften.getTextureChannel(LLShaderMgr::FS_INDIRECT_GI_MAP);
    const S32 bent_channel = soften.getTextureChannel(LLShaderMgr::FS_INDIRECT_BENT_MAP);
    if (gi_channel < 0 && bent_channel < 0)
    {
        return;
    }
    static LLCachedControl<bool> ssgi(gSavedSettings, "FSRenderSSGI", false);
    static LLCachedControl<bool> bent_normals(gSavedSettings, "FSRenderBentNormals", false);
    static LLCachedControl<F32> ssgi_strength(gSavedSettings, "FSRenderSSGIStrength", 1.f);
    static LLCachedControl<F32> bent_strength(gSavedSettings, "FSRenderBentNormalStrength", 1.f);
    static LLStaticHashedString s_params("fs_indirect_params");
    soften.uniform4f(s_params, ssgi ? llclamp((F32)ssgi_strength, 0.f, 4.f) : 0.f,
                     bent_normals ? llclamp((F32)bent_strength, 0.f, 2.f) : 0.f, 0.f, 0.f);
    if (indirect)
    {
        soften.bindTexture(LLShaderMgr::FS_INDIRECT_GI_MAP, indirect, false, LLTexUnit::TFO_POINT, 0);
        soften.bindTexture(LLShaderMgr::FS_INDIRECT_BENT_MAP, indirect, false, LLTexUnit::TFO_POINT, 1);
    }
    else
    {
        // probe captures: the upsample returns early there, but the samplers still need a 2D texture
        if (gi_channel >= 0)
        {
            gGL.getTexUnit(gi_channel)->bindFast(LLViewerFetchedTexture::sBlackImagep);
        }
        if (bent_channel >= 0)
        {
            gGL.getTexUnit(bent_channel)->bindFast(LLViewerFetchedTexture::sBlackImagep);
        }
    }
}
