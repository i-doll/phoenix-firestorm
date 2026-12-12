/**
 * @file pipeline_exposure.cpp
 * @brief Rendering pipeline: luminance, exposure, tonemap and gamma. Split from pipeline.cpp (2026-12-03, render-architecture), code moved unchanged.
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
#include "fsrender/post/fsfsr.h"

// ---- pipeline.cpp lines 10334-10854 (from apply_cube_face_rotation) ----

void apply_cube_face_rotation(U32 face)
{
    switch (face)
    {
        case 0:
            gGL.rotatef(90.f, 0, 1, 0);
            gGL.rotatef(180.f, 1, 0, 0);
        break;
        case 2:
            gGL.rotatef(-90.f, 1, 0, 0);
        break;
        case 4:
            gGL.rotatef(180.f, 0, 1, 0);
            gGL.rotatef(180.f, 0, 0, 1);
        break;
        case 1:
            gGL.rotatef(-90.f, 0, 1, 0);
            gGL.rotatef(180.f, 1, 0, 0);
        break;
        case 3:
            gGL.rotatef(90, 1, 0, 0);
        break;
        case 5:
            gGL.rotatef(180, 0, 0, 1);
        break;
    }
}

void validate_framebuffer_object()
{
    GLenum status;
    status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    switch(status)
    {
        case GL_FRAMEBUFFER_COMPLETE:
            //framebuffer OK, no error.
            break;
        case GL_FRAMEBUFFER_INCOMPLETE_MISSING_ATTACHMENT:
            // frame buffer not OK: probably means unsupported depth buffer format
            LL_ERRS() << "Framebuffer Incomplete Missing Attachment." << LL_ENDL;
            break;
        case GL_FRAMEBUFFER_INCOMPLETE_ATTACHMENT:
            // frame buffer not OK: probably means unsupported depth buffer format
            LL_ERRS() << "Framebuffer Incomplete Attachment." << LL_ENDL;
            break;
        case GL_FRAMEBUFFER_UNSUPPORTED:
            /* choose different formats */
            LL_ERRS() << "Framebuffer unsupported." << LL_ENDL;
            break;
        default:
            LL_ERRS() << "Unknown framebuffer status." << LL_ENDL;
            break;
    }
}

void LLPipeline::bindScreenToTexture()
{

}

LLTrace::BlockTimerStatHandle FTM_RENDER_BLOOM("Bloom");

void LLPipeline::visualizeBuffers(LLRenderTarget* src, LLRenderTarget* dst, U32 bufferIndex)
{
    dst->bindTarget();
    gDeferredBufferVisualProgram.bind();
    gDeferredBufferVisualProgram.bindTexture(LLShaderMgr::DEFERRED_DIFFUSE, src, false, LLTexUnit::TFO_BILINEAR, bufferIndex);

    static LLStaticHashedString mipLevel("mipLevel");
    if (RenderBufferVisualization != 4)
        gDeferredBufferVisualProgram.uniform1f(mipLevel, 0);
    else
        gDeferredBufferVisualProgram.uniform1f(mipLevel, 8);

    mScreenTriangleVB->setBuffer();
    mScreenTriangleVB->drawArrays(LLRender::TRIANGLES, 0, 3);
    gDeferredBufferVisualProgram.unbind();
    dst->flush();
}

void LLPipeline::generateLuminance(LLRenderTarget* src, LLRenderTarget* dst)
{
    // luminance sample and mipmap generation
    {
        LL_PROFILE_GPU_ZONE("luminance sample");

        dst->bindTarget();

        LLGLDepthTest depth(GL_FALSE, GL_FALSE);

        gLuminanceProgram.bind();

        static LLCachedControl<F32> diffuse_luminance_scale(gSavedSettings, "RenderDiffuseLuminanceScale", 1.0f);

        S32 channel = 0;
        channel = gLuminanceProgram.enableTexture(LLShaderMgr::DEFERRED_DIFFUSE);
        if (channel > -1)
        {
            // <FS:Trish> Bilinear: the 256 square map takes one texel per 4 to 8 screen pixels, and
            // point sampling let a small bright highlight make the exposure flicker as it moved
            //src->bindTexture(0, channel, LLTexUnit::TFO_POINT);
            src->bindTexture(0, channel, LLTexUnit::TFO_BILINEAR);
            // </FS:Trish>
        }

        channel = gLuminanceProgram.enableTexture(LLShaderMgr::DEFERRED_EMISSIVE);
        if (channel > -1)
        {
            mGlow[1].bindTexture(0, channel);
        }

        channel = gLuminanceProgram.enableTexture(LLShaderMgr::NORMAL_MAP);
        if (channel > -1)
        {
            // bind the normal map to get the environment mask
            mRT->deferredScreen.bindTexture(2, channel, LLTexUnit::TFO_POINT);
        }

        static LLStaticHashedString diffuse_luminance_scale_s("diffuse_luminance_scale");
        gLuminanceProgram.uniform1f(diffuse_luminance_scale_s, diffuse_luminance_scale);
        // <FS:Trish> FSRenderExposureLogMetering: the map holds log2 luminance (see setExposureAdaptation)
        static LLCachedControl<bool> log_metering(gSavedSettings, "FSRenderExposureLogMetering", false);
        // The value is the floor log2 is taken of (0 is off): a sixteenth of the exposure key. Below
        // that the response ((L / key)^2) is flat, and a fixed 1e-4 let a few black pixels drag the
        // geometric mean down by stops and brighten the image.
        static LLCachedControl<F32> fs_key(gSavedSettings, "RenderDynamicExposureCoefficient", 0.175f);
        static LLStaticHashedString s_log_luminance("fs_log_luminance");
        gLuminanceProgram.uniform1f(s_log_luminance, log_metering ? llmax((F32)fs_key, 1e-3f) / 16.f : 0.f);
        // </FS:Trish>

        mScreenTriangleVB->setBuffer();
        mScreenTriangleVB->drawArrays(LLRender::TRIANGLES, 0, 3);
        // <FS:Trish> FSPerfSinglePassDownsample: the mips in one compute dispatch instead of glGenerateMipmap
        //dst->flush();
        const bool fs_spd_mips = dst == &mLuminanceMap && FSSPD::enabled(); // R16F, power of two, made with TMG_AUTO
        if (fs_spd_mips)
        {
            dst->setGenerateMipMaps(LLTexUnit::TMG_NONE);
        }
        dst->flush();
        if (fs_spd_mips)
        {
            dst->setGenerateMipMaps(LLTexUnit::TMG_AUTO);
            if (!FSSPD::generateMeanMips(*dst))
            {
                LL_PROFILE_GPU_ZONE("rt generate mipmaps");
                dst->bindTexture(0, 0, LLTexUnit::TFO_TRILINEAR);
                glGenerateMipmap(GL_TEXTURE_2D);
            }
        }
        // </FS:Trish>

        // note -- unbind AFTER the glGenerateMipMap so time in generatemipmap can be profiled under "Luminance"
        // also note -- keep an eye on the performance of glGenerateMipmap, might need to replace it with a mip generation shader
        gLuminanceProgram.unbind();
    }
}

void LLPipeline::generateExposure(LLRenderTarget* src, LLRenderTarget* dst, bool use_history) {
    // exposure sample
    {
        LL_PROFILE_GPU_ZONE("exposure sample");

        if (use_history)
        {
            // copy last frame's exposure into mLastExposure
            mLastExposure.copyContents(*dst, 0, 0, dst->getWidth(), dst->getHeight(), 0, 0, mLastExposure.getWidth(), mLastExposure.getHeight(),
                             GL_COLOR_BUFFER_BIT, GL_NEAREST);
        }

        dst->bindTarget();

        LLGLDepthTest depth(GL_FALSE, GL_FALSE);

        LLGLSLShader* shader;
        if (use_history)
        {
            shader = &gExposureProgram;
        }
        else
        {
            shader = &gExposureProgramNoFade;
        }

        shader->bind();

        S32 channel = shader->enableTexture(LLShaderMgr::DEFERRED_EMISSIVE);
        if (channel > -1)
        {
            src->bindTexture(0, channel, LLTexUnit::TFO_TRILINEAR);
        }

        if (use_history)
        {
            channel = shader->enableTexture(LLShaderMgr::EXPOSURE_MAP);
            if (channel > -1)
            {
                mLastExposure.bindTexture(0, channel);
            }
        }

        static LLStaticHashedString dt("dt");
        static LLStaticHashedString noiseVec("noiseVec");
        static LLStaticHashedString dynamic_exposure_params("dynamic_exposure_params");
        static LLStaticHashedString dynamic_exposure_params2("dynamic_exposure_params2");
        static LLStaticHashedString dynamic_exposure_e("dynamic_exposure_enabled");
        static LLCachedControl<bool> should_auto_adjust(gSavedSettings, "RenderSkyAutoAdjustLegacy", false);
        // <FS:Trish> Range moved to getExposureRange(), renderFinalize needs it to skip the luminance pass
        //static LLCachedControl<bool> dynamic_exposure_enabled(gSavedSettings, "RenderDynamicExposureEnabled", true);
        // </FS:Trish>
        static LLCachedControl<F32> dynamic_exposure_coefficient(gSavedSettings, "RenderDynamicExposureCoefficient", 0.175f);
        static LLCachedControl<F32> dynamic_exposure_speed_error(gSavedSettings, "RenderDynamicExposureSpeedError", 0.1f);
        static LLCachedControl<F32> dynamic_exposure_speed_target(gSavedSettings, "RenderDynamicExposureSpeedTarget", 2.f);

        LLSettingsSky::ptr_t sky = LLEnvironment::instance().getCurrentSky();

        // <FS:Trish>
        F32 exp_min = 1.f;
        F32 exp_max = 1.f;
        getExposureRange(exp_min, exp_max);
        setExposureAdaptation(shader, exp_min, exp_max);
        // </FS:Trish>

        shader->uniform1f(dt, gFrameIntervalSeconds);
        shader->uniform2f(noiseVec, ll_frand() * 2.0f - 1.0f, ll_frand() * 2.0f - 1.0f);
        // <FS:Trish> The shader's speed is -log(error) / target: an error of 0 or 1, or a target of 0,
        // gave an infinite speed, a speed of zero (never adapts) or a division by zero
        //shader->uniform4f(dynamic_exposure_params, dynamic_exposure_coefficient, exp_min, exp_max, dynamic_exposure_speed_error);
        //shader->uniform4f(dynamic_exposure_params2, sky->getHDROffset(should_auto_adjust()), exp_min, exp_max, dynamic_exposure_speed_target);
        shader->uniform4f(dynamic_exposure_params, llmax((F32)dynamic_exposure_coefficient, 1.e-4f), exp_min, exp_max,
                          llclamp((F32)dynamic_exposure_speed_error, 0.001f, 0.999f));
        // no sky yet (the login screen, once): no HDR offset, as getExposureRange gives a fixed exposure then
        shader->uniform4f(dynamic_exposure_params2, sky ? sky->getHDROffset(should_auto_adjust()) : 0.f, exp_min, exp_max,
                          llmax((F32)dynamic_exposure_speed_target, 0.01f));
        // </FS:Trish>

        mScreenTriangleVB->setBuffer();
        mScreenTriangleVB->drawArrays(LLRender::TRIANGLES, 0, 3);

        if (use_history)
        {
            gGL.getTexUnit(channel)->unbind(mLastExposure.getUsage());
        }
        shader->unbind();
        dst->flush();
    }
}

// <FS:Trish> Moved out of generateExposure() unchanged
void LLPipeline::getExposureRange(F32& exp_min, F32& exp_max)
{
    static LLCachedControl<bool> should_auto_adjust(gSavedSettings, "RenderSkyAutoAdjustLegacy", false);
    static LLCachedControl<bool> dynamic_exposure_enabled(gSavedSettings, "RenderDynamicExposureEnabled", true);
    static LLCachedControl<bool> use_exposure_sky_settings(gSavedSettings, "RenderUseExposureSkySettings", false);

    LLSettingsSky::ptr_t sky = LLEnvironment::instance().getCurrentSky();

    exp_min = 1.f;
    exp_max = 1.f;
    if (!sky)
    {   // no sky yet (as at the login screen once): a fixed exposure
        return;
    }

    F32 probe_ambiance = sky->getReflectionProbeAmbiance(should_auto_adjust());

    if (use_exposure_sky_settings)
    {
        if (dynamic_exposure_enabled)
        {
            exp_min = sky->getHDROffset(should_auto_adjust()) - sky->getHDRMin(should_auto_adjust());
            exp_max = sky->getHDROffset(should_auto_adjust()) + sky->getHDRMax(should_auto_adjust());
        }
        else
        {
            exp_min = sky->getHDROffset(should_auto_adjust());
            exp_max = sky->getHDROffset(should_auto_adjust());
        }
    }
    else if (dynamic_exposure_enabled)
    {
        if (probe_ambiance > 0.f)
        {
            F32 hdr_scale = sqrtf(sky->getGamma()) * 2.f;

            if (hdr_scale > 1.f)
            {
                exp_min = 1.f / hdr_scale;
                exp_max = hdr_scale;
            }
        }
    }
}
// </FS:Trish>

// <FS:Trish> Eye adaptation controls. Narrows the exposure range to a limit in stops around its
// middle, and passes the adaptation speeds and centre weighting to the exposure shader. At the
// defaults (no limit, both speeds 1, no centre weight) the result is the stock one.
void LLPipeline::setExposureAdaptation(LLGLSLShader* shader, F32& exp_min, F32& exp_max)
{
    static LLCachedControl<F32> speed_to_bright(gSavedSettings, "FSRenderExposureSpeedToBright", 1.f);
    static LLCachedControl<F32> speed_to_dark(gSavedSettings, "FSRenderExposureSpeedToDark", 1.f);
    static LLCachedControl<F32> centre_weight(gSavedSettings, "FSRenderExposureCenterWeight", 0.f);
    static LLCachedControl<F32> range_limit(gSavedSettings, "FSRenderExposureRangeLimit", 0.f);
    static LLStaticHashedString s_fs_exposure_params("fs_exposure_params");

    if (range_limit > 0.f && exp_min > 0.f && exp_max > exp_min)
    {
        const F32 middle = sqrtf(exp_min * exp_max);
        const F32 span = powf(2.f, llmin((F32)range_limit, 10.f));
        exp_min = llmax(exp_min, middle / span);
        exp_max = llmin(exp_max, middle * span);
    }

    static LLCachedControl<bool> log_metering(gSavedSettings, "FSRenderExposureLogMetering", false);
    shader->uniform4f(s_fs_exposure_params,
                      llclamp((F32)speed_to_bright, 0.01f, 100.f),
                      llclamp((F32)speed_to_dark, 0.01f, 100.f),
                      llclamp((F32)centre_weight, 0.f, 1.f),
                      log_metering ? 1.f : 0.f); // the luminance map holds log2 luminance (generateLuminance)
}
// </FS:Trish>

extern LLPointer<LLImageGL> gEXRImage;

// <FS:Trish> FSRenderCASAfterAA: renderFinalize sharpens the anti-aliased, display encoded image
// (applyCAS decodes it to linear and encodes it again), so the tone mapper writes the 8 bit post
// buffer itself and dithers. FSRenderVignetteInTonemap: the tone mapper applies the vignette.
bool sFSCASLate = false;
bool sFSTonemapVignette = false;
// FSRenderTAA: the CAS sharpness of this frame when TAA set it (FSRenderTAASharpness), below 0 for
// RenderCASSharpness
F32 sFSCASSharpness = -1.f;
// </FS:Trish>

// <FS:Trish> Debanding dither (fsDebandF.glsl). Only a pass that writes display encoded colour
// to an 8 bit target dithers: by default the post chain is 8 bit and that is the tone map (or
// CAS, or the non HDR gamma correction), with RenderHighPrecisionPostProcess it is 16 bit float
// and only the present writes 8 bit. Either way the image is dithered once.
bool fs_post_chain_8bit()
{
    static LLCachedControl<bool> high_precision(gSavedSettings, "RenderHighPrecisionPostProcess", false);
    return !high_precision;
}

bool fs_deband_enabled()
{
    static LLCachedControl<bool> deband(gSavedSettings, "FSRenderDeband", false);
    return deband;
}

void fs_set_deband(LLGLSLShader& shader, bool writes_8bit)
{
    static LLCachedControl<F32> strength(gSavedSettings, "FSRenderDebandStrength", 1.f);
    static LLStaticHashedString s_deband("fs_deband");
    // One step of the 8 bit output per unit of strength
    const F32 amplitude = (fs_deband_enabled() && writes_8bit) ? llclamp((F32)strength, 0.f, 2.f) / 255.f : 0.f;
    shader.uniform1f(s_deband, amplitude);
}

// Whether the tonemap pass runs the no-post programs, which don't read the bloom
bool fs_tonemap_no_post()
{
    static LLCachedControl<bool> buildNoPost(gSavedSettings, "RenderDisablePostProcessing", false);
    static LLCachedControl<bool> should_auto_adjust(gSavedSettings, "RenderSkyAutoAdjustLegacy", false);
    LLSettingsSky::ptr_t psky = LLEnvironment::instance().getCurrentSky();
    // no sky yet (as at the login screen once): not the legacy no-post case
    return gSnapshotNoPost || (psky && psky->getReflectionProbeAmbiance(should_auto_adjust) == 0.f) ||
           (buildNoPost && gFloaterTools && gFloaterTools->isAvailable());
}
// </FS:Trish>

// <ID> Tony McMapface tone mapper
// RenderTonemapType value for Tony McMapface; must match the case label in
// tonemapUtilF.glsl and the combo entries in the graphics panels.
static constexpr U32 TONEMAP_TYPE_TONY_MC_MAPFACE = 12;

// Tony McMapface ships only as a baked 48^3 LUT; there is no closed form.
// The file is the upstream artifact unmodified: a DDS with a DX10 header
// describing a DXGI_FORMAT_R9G9B9E5_SHAREDEXP volume, which maps directly onto
// GL_RGB9_E5 / GL_UNSIGNED_INT_5_9_9_9_REV, so the payload uploads verbatim.
void LLPipeline::createTonyMcMapfaceLut()
{
    if (mTonyLutTexName != 0 || mTonyLutFailed)
    {
        return;
    }

    // Only retry on an explicit shader reload.
    mTonyLutFailed = true;

    constexpr U32 dim = 48;
    constexpr size_t header_size = 148; // 4 magic + 124 DDS_HEADER + 20 DDS_HEADER_DXT10
    constexpr size_t payload_size = (size_t)dim * dim * dim * 4; // 4 bytes/texel

    const std::string path =
        gDirUtilp->getExpandedFilename(LL_PATH_APP_SETTINGS, "tony_mc_mapface.dds");

    LLFILE* fp = LLFile::fopen(path, LLFILE_MODE("rb"));
    if (!fp)
    {
        LL_WARNS("Pipeline") << "Could not open " << path
                             << "; Tony McMapface tone mapping unavailable." << LL_ENDL;
        return;
    }

    std::vector<U8> header(header_size);
    std::vector<U8> payload(payload_size);

    const bool read_ok = fread(header.data(), 1, header_size, fp) == header_size
                      && fread(payload.data(), 1, payload_size, fp) == payload_size;
    fclose(fp);

    if (!read_ok)
    {
        LL_WARNS("Pipeline") << path << " is truncated; expected " << (header_size + payload_size)
                             << " bytes. Tony McMapface tone mapping unavailable." << LL_ENDL;
        return;
    }

    auto read_u32 = [&header](size_t offset)
    {
        return (U32)header[offset]
             | ((U32)header[offset + 1] << 8)
             | ((U32)header[offset + 2] << 16)
             | ((U32)header[offset + 3] << 24);
    };

    // Validate rather than trusting the offsets blind: magic, dimensions,
    // the DX10 fourCC, and the pixel format must all be what we expect.
    constexpr U32 DXGI_FORMAT_R9G9B9E5_SHAREDEXP = 67;
    const bool header_ok = header[0] == 'D' && header[1] == 'D' && header[2] == 'S'
                        && header[3] == ' '
                        && read_u32(12) == dim   // height
                        && read_u32(16) == dim   // width
                        && read_u32(24) == dim   // depth
                        && header[84] == 'D' && header[85] == 'X'
                        && header[86] == '1' && header[87] == '0'
                        && read_u32(128) == DXGI_FORMAT_R9G9B9E5_SHAREDEXP;

    if (!header_ok)
    {
        LL_WARNS("Pipeline") << path << " is not a 48^3 R9G9B9E5 volume; "
                             << "Tony McMapface tone mapping unavailable." << LL_ENDL;
        return;
    }

    U32 tex_name = 0;
    glGenTextures(1, &tex_name);
    if (tex_name == 0)
    {
        LL_WARNS("Pipeline") << "glGenTextures failed for Tony McMapface LUT." << LL_ENDL;
        return;
    }

    gGL.getTexUnit(0)->bindManual(LLTexUnit::TT_TEXTURE_3D, tex_name);

    glTexImage3D(GL_TEXTURE_3D, 0, GL_RGB9_E5, dim, dim, dim, 0,
                 GL_RGB, GL_UNSIGNED_INT_5_9_9_9_REV, payload.data());

    // Trilinear between texels, clamped at the edges, no mips.
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_R, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_BASE_LEVEL, 0);
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MAX_LEVEL, 0);

    gGL.getTexUnit(0)->unbind(LLTexUnit::TT_TEXTURE_3D);

    mTonyLutTexName = tex_name;
    mTonyLutFailed = false;

    LL_INFOS("Pipeline") << "Loaded Tony McMapface tone mapping LUT from " << path << LL_ENDL;
}

void LLPipeline::releaseTonyMcMapfaceLut()
{
    if (mTonyLutTexName != 0)
    {
        LLImageGL::deleteTextures(1, &mTonyLutTexName);
        mTonyLutTexName = 0;
    }
    mTonyLutFailed = false;
}

// </ID>

void LLPipeline::tonemap(LLRenderTarget* src, LLRenderTarget* dst, bool gamma_correct)
{
    LL_PROFILE_GPU_ZONE("tonemap");
    // <ID> Tony McMapface
    {
        // Load the Tony McMapface LUT before anything binds a render target or
        // texture unit: uploading it needs unit 0, which the tone mapping
        // shader binds the diffuse buffer to below. No-op after the first call.
        static LLCachedControl<U32> tonemap_type_preload(gSavedSettings, "RenderTonemapType", 0U);
        if (tonemap_type_preload == TONEMAP_TYPE_TONY_MC_MAPFACE)
        {
            createTonyMcMapfaceLut();
        }
    }
    // </ID>

    dst->bindTarget();
    // gamma correct lighting
    {
        static LLCachedControl<bool> buildNoPost(gSavedSettings, "RenderDisablePostProcessing", false);

        LLGLDepthTest depth(GL_FALSE, GL_FALSE);

        // Apply gamma correction to the frame here.

        static LLCachedControl<bool> should_auto_adjust(gSavedSettings, "RenderSkyAutoAdjustLegacy", false);

        LLSettingsSky::ptr_t psky = LLEnvironment::instance().getCurrentSky();

        // <FS:Trish> The same test renderFinalize made for mFSNoPost
        //bool no_post = gSnapshotNoPost || psky->getReflectionProbeAmbiance(should_auto_adjust) == 0.f || (buildNoPost && gFloaterTools && gFloaterTools->isAvailable());
        bool no_post = fs_tonemap_no_post();
        // </FS:Trish>
        LLGLSLShader* shader = nullptr;
        if(gamma_correct)
        {
            //bool legacy_gamma = psky->getReflectionProbeAmbiance(should_auto_adjust) == 0.f;
            bool legacy_gamma = psky && psky->getReflectionProbeAmbiance(should_auto_adjust) == 0.f; // <FS:Trish/> no sky yet
            if(legacy_gamma)
            {
                shader = no_post ? &gNoPostTonemapLegacyGammaCorrectProgram : &gDeferredPostTonemapLegacyGammaCorrectProgram;
            }
            else
            {
                shader = no_post ? &gNoPostTonemapGammaCorrectProgram : &gDeferredPostTonemapGammaCorrectProgram;
            }
        }
        else
        {
            shader = no_post ? &gNoPostTonemapProgram : &gDeferredPostTonemapProgram;
        }

        shader->bind();

        S32 channel = 0;

        shader->bindTexture(LLShaderMgr::DEFERRED_DIFFUSE, src, false, LLTexUnit::TFO_POINT);

        shader->bindTexture(LLShaderMgr::EXPOSURE_MAP, &mExposureMap);

        shader->uniform2f(LLShaderMgr::DEFERRED_SCREEN_RES, (GLfloat)src->getWidth(), (GLfloat)src->getHeight());

        static LLCachedControl<F32> exposure(gSavedSettings, "RenderExposure", 1.f);

        F32 e = llclamp(exposure(), 0.5f, 4.f);

        static LLStaticHashedString s_exposure("exposure");
        static LLStaticHashedString tonemap_mix("tonemap_mix");
        static LLStaticHashedString tonemap_type("tonemap_type");

        shader->uniform1f(s_exposure, e);

        static LLCachedControl<U32> tonemap_type_setting(gSavedSettings, "RenderTonemapType", 0U);
        // <ID> Tony McMapface
        U32 tonemap_type_value = tonemap_type_setting;

        // Tony McMapface is LUT-driven; bind the volume, or fall back rather
        // than sampling an unbound texture if the LUT is unavailable. The LUT
        // itself is loaded before this shader binds any textures - creating it
        // here would clobber the diffuse binding on unit 0.
        S32 tony_channel = -1;
        if (tonemap_type_value == TONEMAP_TYPE_TONY_MC_MAPFACE)
        {
            if (mTonyLutTexName != 0)
            {
                tony_channel = shader->enableTexture(LLShaderMgr::TONY_MC_MAPFACE_LUT,
                                                     LLTexUnit::TT_TEXTURE_3D);
                if (tony_channel > -1)
                {
                    gGL.getTexUnit(tony_channel)->bindManual(LLTexUnit::TT_TEXTURE_3D,
                                                             mTonyLutTexName);
                }
            }

            if (tony_channel < 0)
            {
                tonemap_type_value = 0; // Khronos Neutral
            }
        }

        shader->uniform1i(tonemap_type, tonemap_type_value);
        // </ID>
        shader->uniform1f(tonemap_mix, psky ? psky->getTonemapMix(should_auto_adjust()) : 1.f); // <FS:Trish/> no sky yet

        // <FS:Trish> Bloom and colour grading, both part of this pass
        if (!no_post)
        {
            static LLStaticHashedString s_bloom_strength("bloom_strength");
            static LLStaticHashedString s_bloom_levels("bloom_levels");
            static LLCachedControl<F32> bloom_strength(gSavedSettings, "FSRenderBloomStrength", 0.15f);
            if (mBloomLevelCount > 0)
            {
                shader->bindTexture(LLShaderMgr::DEFERRED_BLOOM, &mBloomLevels[0], false, LLTexUnit::TFO_BILINEAR);
                shader->uniform1f(s_bloom_strength, llmax((F32)bloom_strength, 0.f));
                shader->uniform1f(s_bloom_levels, (F32)mBloomLevelCount);
                static LLCachedControl<F32> halation(gSavedSettings, "FSRenderHalation", 0.5f);
                static LLStaticHashedString s_halation("fs_halation");
                shader->uniform1f(s_halation, llclamp((F32)halation, 0.f, 2.f));
            }
            else
            {
                shader->uniform1f(s_bloom_strength, 0.f);
            }

            bindColorGrading(shader);

            // Night vision: fades in through twilight, from the sun a little above the horizon
            // to about six degrees below it, or wherever the sky gives little light (night
            // presets that keep the sun up, with dark sunlight and ambient colours)
            static LLCachedControl<F32> night_vision(gSavedSettings, "FSRenderNightVision", 0.f);
            static LLStaticHashedString s_night_vision("fs_night_vision");
            F32 night = 0.f;
            if (night_vision > 0.f)
            {
                const F32 t = llclamp((0.05f - LLEnvironment::instance().getSunDirection().mV[VZ]) / 0.15f, 0.f, 1.f);
                F32 sky_light = psky->getAmbientColorClamped().brightness();
                if (LLEnvironment::instance().getIsSunUp())
                {
                    sky_light += psky->getSunlightColorClamped().brightness();
                }
                const F32 d = 1.f - llclamp((sky_light - 0.12f) / 0.33f, 0.f, 1.f);
                const F32 gate = llmax(t * t * (3.f - 2.f * t), d * d * (3.f - 2.f * d));
                night = llmin((F32)night_vision, 1.f) * gate;
            }
            shader->uniform1f(s_night_vision, night);
        }
        // </FS:Trish>
        fs_set_deband(*shader, gamma_correct && dst == &mPostPingMap && fs_post_chain_8bit() && !isAvatarOnlyRender() && !FSFSR::frameActive()); // <FS:Trish/> Debanding dither, not under the avatars only matte, nor ahead of FSR (the present dithers its output)
        // <FS:Trish> FSRenderVignetteInTonemap: the vignette before the dither, so the darkened corners
        // are dithered too instead of quantised again by every 8 bit pass after this one
        {
            static LLStaticHashedString s_fs_vignette("fs_vignette");
            const LLVector3 vignette = (gamma_correct && sFSTonemapVignette) ? RenderVignette : LLVector3::zero;
            shader->uniform3fv(s_fs_vignette, 1, vignette.mV);
        }
        // </FS:Trish>

        mScreenTriangleVB->setBuffer();
        mScreenTriangleVB->drawArrays(LLRender::TRIANGLES, 0, 3);

        // <ID> Tony McMapface
        if (tony_channel > -1)
        {
            gGL.getTexUnit(tony_channel)->unbind(LLTexUnit::TT_TEXTURE_3D);
            shader->disableTexture(LLShaderMgr::TONY_MC_MAPFACE_LUT, LLTexUnit::TT_TEXTURE_3D);
        }
        // </ID>

        gGL.getTexUnit(channel)->unbind(src->getUsage());
        shader->unbind();
    }
    dst->flush();
}

void LLPipeline::gammaCorrect(LLRenderTarget* src, LLRenderTarget* dst)
{
    LL_PROFILE_GPU_ZONE("gamma correct");

    dst->bindTarget();
    // gamma correct lighting
    {
        LLGLDepthTest depth(GL_FALSE, GL_FALSE);

        static LLCachedControl<bool> buildNoPost(gSavedSettings, "RenderDisablePostProcessing", false);
        static LLCachedControl<bool> should_auto_adjust(gSavedSettings, "RenderSkyAutoAdjustLegacy", false);

        LLSettingsSky::ptr_t psky = LLEnvironment::instance().getCurrentSky();
        // <FS:Trish> no sky yet (the login screen, once)
        //LLGLSLShader& shader = psky->getReflectionProbeAmbiance(should_auto_adjust) == 0.f ? gLegacyPostGammaCorrectProgram :
        LLGLSLShader& shader = (psky && psky->getReflectionProbeAmbiance(should_auto_adjust) == 0.f) ? gLegacyPostGammaCorrectProgram :
        // </FS:Trish>
            gDeferredPostGammaCorrectProgram;

        shader.bind();
        shader.bindTexture(LLShaderMgr::DEFERRED_DIFFUSE, src, false, LLTexUnit::TFO_POINT);
        shader.uniform2f(LLShaderMgr::DEFERRED_SCREEN_RES, (GLfloat)src->getWidth(), (GLfloat)src->getHeight());
        fs_set_deband(shader, dst == &mPostPingMap && fs_post_chain_8bit() && !FSFSR::frameActive()); // <FS:Trish/> Debanding dither, not ahead of FSR (the present dithers its output)

        mScreenTriangleVB->setBuffer();
        mScreenTriangleVB->drawArrays(LLRender::TRIANGLES, 0, 3);

        shader.unbind();
    }
    dst->flush();
}
