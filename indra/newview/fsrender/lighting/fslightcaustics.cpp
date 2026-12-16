/**
 * @file fslightcaustics.cpp
 * @brief FSRenderLightCaustics: sunlight reflected by smooth surfaces onto what is near them.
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

#include "fsrender/lighting/fslightcaustics.h"
#include "fsrender/core/fsgpu.h"

#include "fsrender/core/fsdrawutil.h"
#include "fsrender/core/fsframedata.h"
#include "fsrender/core/fsrenderlifecycle.h"
#include "fsrender/core/fstemporalfilter.h"
#include "fstaajitter.h"

#include "llenvironment.h"
#include "llglslshader.h"
#include "llglstates.h"
#include "llrender.h"
#include "llrendertarget.h"
#include "llviewercontrol.h"
#include "llviewershadermgr.h"
#include "pipeline.h"

#include "glm/gtc/type_ptr.hpp"

extern bool gCubeSnapshot;

namespace
{
    constexpr F32 FIXED_POINT = 1024.f;     // the splat images' units per unit of irradiance

    LLGLSLShader sSplat;
    LLGLSLShader sResolve;
    bool sSplatTried = false;
    bool sResolveTried = false;

    LLRenderTarget sTarget;                 // RGBA16F, half size: the filtered irradiance
    FSGPUTexture sImages[3];                // R32UI, the same size: the splats, one per channel
    U32 sWidth = 0;
    U32 sHeight = 0;

    bool sRendered = false;                 // this frame's caustics are in sTarget
    FSTemporalFilter sTemporal("Light caustics");   // FSRenderTemporalFilter: their history
    bool sFiltered = false;                 // this frame's are in sTemporal
    U32 sRenderedFrame = 0;
    S32 sBoundUnit = -1;

    const LLStaticHashedString sSunDir("fs_lc_sun_dir");
    const LLStaticHashedString sProj("fs_lc_proj");
    const LLStaticHashedString sParams("fs_lc_params");
    const LLStaticHashedString sSize("fs_lc_size");
    const LLStaticHashedString sInvScale("fs_lc_inv_scale");
    const LLStaticHashedString sImageR("fs_lc_r");
    const LLStaticHashedString sImageG("fs_lc_g");
    const LLStaticHashedString sImageB("fs_lc_b");
    const LLStaticHashedString sSoftenMap("fs_light_caustics");
    const LLStaticHashedString sSoftenStrength("fs_lc_strength");

    bool setting()
    {
        static LLCachedControl<bool> on(gSavedSettings, "FSRenderLightCaustics", false);
        return on;
    }

    void release_images()
    {
        for (FSGPUTexture& img : sImages)
        {
            img.release();
        }
        sTarget.release();
        sWidth = sHeight = 0;
    }

    void unload_programs()
    {
        FSTemporalFilter::unloadProgram();
        sSplat.unload();
        sResolve.unload();
        sSplatTried = sResolveTried = false;
    }

    void release_gl()
    {
        unload_programs();
        release_images();
        sTemporal.release();
        sRendered = false;
    }

    bool ensure_program(LLGLSLShader& shader, bool& tried, const char* name, const char* file)
    {
        if (tried)
        {
            return shader.isComplete();
        }
        tried = true;
        shader.mName = name;
        shader.mFeatures.isDeferred = true;
        shader.mFeatures.hasSrgb = true;
        shader.mFeatures.hasFullGBuffer = true;    // getGBuffer (gbufferUtil.glsl)
        shader.mShaderFiles.clear();
        shader.clearPermutations();
        shader.mShaderFiles.push_back(std::make_pair("deferred/postDeferredNoTCV.glsl", GL_VERTEX_SHADER));
        shader.mShaderFiles.push_back(std::make_pair(file, GL_FRAGMENT_SHADER));
        shader.mShaderLevel = LLViewerShaderMgr::instance()->getShaderLevel(LLViewerShaderMgr::SHADER_DEFERRED);
        if (!shader.createShader())
        {
            LL_WARNS("ShaderLoading") << name << " failed to build, light caustics stay off" << LL_ENDL;
            shader.unload();
            return false;
        }
        return true;
    }

    bool ensure_targets(U32 width, U32 height)
    {
        if (sWidth == width && sHeight == height && sImages[0].isAllocated() && sTarget.isComplete())
        {
            return true;
        }
        release_images();
        if (!sTarget.allocate(width, height, GL_RGBA16F, false))
        {
            sTarget.release();
            return false;
        }
        // cleared each frame, added into by the splat's image atomics, sampled by the resolve
        FSGPUTextureDesc desc;
        desc.mWidth = width;
        desc.mHeight = height;
        desc.mFormat = GL_R32UI;
        desc.mUsage = FSGPU::TEXTURE_STORAGE | FSGPU::TEXTURE_SAMPLED | FSGPU::TEXTURE_COPY_DST;
        desc.mMinFilter = desc.mMagFilter = GL_NEAREST;
        desc.mWrap = GL_REPEAT;     // the GL default these had
        for (FSGPUTexture& img : sImages)
        {
            if (!img.allocate(desc))
            {
                release_images();
                return false;
            }
        }
        sWidth = width;
        sHeight = height;
        return true;
    }

    FSRenderLifecycle::Registration sLifecycle("FSLightCaustics", &unload_programs, &release_gl);
}

namespace FSLightCaustics
{
    bool enabled()
    {
        return setting() && gGLManager.mGLVersion >= 4.4f && glClearTexImage && glBindImageTexture;
    }

    void render(LLPipeline& pipe, LLRenderTarget* light_map)
    {
        sRendered = false;
        sFiltered = false;
        if (!setting() && sWidth)
        {
            // turned off: its images and history go (the programs stay, the temporal filter's is shared with SSR)
            release_images();
            sTemporal.release();
        }
        if (!enabled() || gCubeSnapshot || !FSFrameData::isScenePass() || !LLEnvironment::instance().getIsSunUp())
        {
            return;
        }
        if (!ensure_program(sSplat, sSplatTried, "FS Light Caustics Splat", "deferred/fsLightCausticsSplatF.glsl") ||
            !ensure_program(sResolve, sResolveTried, "FS Light Caustics Resolve", "deferred/fsLightCausticsResolveF.glsl"))
        {
            return;
        }
        LLRenderTarget& screen = pipe.mRT->deferredScreen;
        const U32 width = llmax(screen.getWidth() / 2, 1u);
        const U32 height = llmax(screen.getHeight() / 2, 1u);
        if (!ensure_targets(width, height))
        {
            return;
        }
        LL_PROFILE_GPU_ZONE("FS light caustics");

        static LLCachedControl<F32> max_rough(gSavedSettings, "FSRenderLightCausticsRoughness", 0.3f);
        static LLCachedControl<F32> distance(gSavedSettings, "FSRenderLightCausticsDistance", 8.f);
        static LLCachedControl<U32> steps(gSavedSettings, "FSRenderLightCausticsSteps", 24);

        const GLuint zero = 0;
        for (const FSGPUTexture& img : sImages)
        {
            glClearTexImage(img.name(), 0, GL_RED_INTEGER, GL_UNSIGNED_INT, &zero);
        }

        // the sun's direction in eye space, as the sun light pass gets it (set by renderDeferredLighting)
        const glm::vec3 sun_eye = glm::normalize(glm::vec3(pipe.mTransformedSunDir.mV[VX], pipe.mTransformedSunDir.mV[VY],
                                                           pipe.mTransformedSunDir.mV[VZ]));
        // the projection the G-buffer was drawn with, jitter included (TAA, FSR), so the rays land on its pixels
        const FSFrameData& fs_frame = FSFrameData::get();
        const glm::mat4 proj = FSTAAJitter::active()
            ? glm::mat4(FSFrameData::jittered(glm::dmat4(get_current_projection()), fs_frame.mJitterX, fs_frame.mJitterY))
            : get_current_projection();

        LLGLDepthTest depth(GL_FALSE, GL_FALSE);
        LLGLDisable blend(GL_BLEND);
        sTarget.bindTarget();

        // the splat: no colour written
        gGL.setColorMask(false, false);
        pipe.bindDeferredShader(sSplat, light_map);
        sSplat.uniform3fv(sSunDir, 1, glm::value_ptr(sun_eye));
        sSplat.uniformMatrix4fv(sProj, 1, GL_FALSE, glm::value_ptr(proj));
        sSplat.uniform4f(sParams, llclamp((F32)max_rough, 0.01f, 1.f), llclamp((F32)distance, 0.5f, 64.f),
                         (F32)llclamp((U32)steps, 4u, 128u), FIXED_POINT);
        sSplat.uniform2f(sSize, (F32)width, (F32)height);
        sSplat.uniform1i(sImageR, 0);
        sSplat.uniform1i(sImageG, 1);
        sSplat.uniform1i(sImageB, 2);
        for (GLuint i = 0; i < 3; ++i)
        {
            glBindImageTexture(i, sImages[i].name(), 0, GL_FALSE, 0, GL_READ_WRITE, GL_R32UI);
        }
        fsDrawScreenTriangle(pipe.mScreenTriangleVB);
        pipe.unbindDeferredShader(sSplat);
        for (GLuint i = 0; i < 3; ++i)
        {
            glBindImageTexture(i, 0, 0, GL_FALSE, 0, GL_READ_WRITE, GL_R32UI);
        }
        gGL.setColorMask(true, true);
        // the resolve samples the splats; the next frame's splat adds into them again
        FSGPU::barrier(FSGPU::IMAGE_WRITE, FSGPU::SAMPLED_READ | FSGPU::IMAGE_WRITE);

        // the filter into the colour target
        pipe.bindDeferredShader(sResolve);
        const S32 unit = sResolve.mActiveTextureChannels;
        const S32 limit = llmin(gGLManager.mNumTextureImageUnits, (S32)LL_NUM_TEXTURE_LAYERS);
        if (unit + 3 <= limit)
        {
            const LLStaticHashedString* names[3] = { &sImageR, &sImageG, &sImageB };
            for (S32 i = 0; i < 3; ++i)
            {
                gGL.getTexUnit(unit + i)->bindManual(LLTexUnit::TT_TEXTURE, sImages[i].name());
                sResolve.uniform1i(*names[i], unit + i);
            }
            sResolve.uniform2f(sSize, (F32)width, (F32)height);
            sResolve.uniform1f(sInvScale, 1.f / FIXED_POINT);
            fsDrawScreenTriangle(pipe.mScreenTriangleVB);
            for (S32 i = 0; i < 3; ++i)
            {
                gGL.getTexUnit(unit + i)->unbind(LLTexUnit::TT_TEXTURE);
            }
            sRendered = true;
            sRenderedFrame = FSFrameData::get().mFrame;
        }
        pipe.unbindDeferredShader(sResolve);
        sTarget.flush();
        // FSRenderTemporalFilter: the splats change with every frame's step offsets; their history smooths the grain
        static LLCachedControl<F32> weight(gSavedSettings, "FSRenderTemporalFilterCaustics", 0.9f);
        if (sRendered && weight > 0.f)
        {
            // a loose clamp: a focused streak lands a few texels from last frame's (each frame's G-buffer is
            // jittered, and a long reflected ray turns that sub-pixel into texels), so this frame's 3x3 range often
            // doesn't hold it and a tight clamp threw its history away: the streaks jumped. With room to keep it, the
            // landing spots average into a steady streak.
            //sFiltered = sTemporal.apply(pipe, sTarget.getTexture(), width, height, GL_RGBA16F, weight, 0.5f);
            sFiltered = sTemporal.apply(pipe, sTarget.getTexture(), width, height, GL_RGBA16F, weight, 3.f);
        }
        else if (weight <= 0.f)
        {
            sTemporal.release(); // not filtered: its history goes
        }
    }

    void bindSoften(LLGLSLShader& shader)
    {
        sBoundUnit = -1;
        if (shader.getUniformLocation(sSoftenMap) < 0)
        {
            return;
        }
        static LLCachedControl<F32> strength(gSavedSettings, "FSRenderLightCausticsStrength", 1.f);
        // two units past the program's own: the clustered lights may take the first two
        const S32 unit = shader.mActiveTextureChannels + 2;
        const S32 limit = llmin(gGLManager.mNumTextureImageUnits, (S32)LL_NUM_TEXTURE_LAYERS);
        const bool on = sRendered && !gCubeSnapshot && sTarget.isComplete() && unit < limit;
        shader.uniform1f(sSoftenStrength, on ? llclamp((F32)strength, 0.f, 10.f) : 0.f);
        if (unit >= limit)
        {
            return;
        }
        // a texture on the unit either way, so the sampler never reads an unbound one
        if (sTarget.isComplete())
        {
            gGL.getTexUnit(unit)->bindManual(LLTexUnit::TT_TEXTURE, sFiltered ? sTemporal.texture() : sTarget.getTexture());
            gGL.getTexUnit(unit)->setTextureFilteringOption(LLTexUnit::TFO_BILINEAR);
            shader.uniform1i(sSoftenMap, unit);
            sBoundUnit = unit;
        }
    }

    void unbindSoften()
    {
        if (sBoundUnit >= 0)
        {
            gGL.getTexUnit(sBoundUnit)->unbind(LLTexUnit::TT_TEXTURE);
            sBoundUnit = -1;
        }
    }
}
