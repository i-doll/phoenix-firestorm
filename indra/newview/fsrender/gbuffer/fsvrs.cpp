/**
 * @file fsvrs.cpp
 * @brief Variable rate shading of the main view's G-buffer pass (FSRenderVRS)
 *
 * $LicenseInfo:firstyear=2026&license=fsviewerlgpl$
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

// Design notes
//
// Why the G-buffer pass only. Coarse shading runs one fragment shader invocation for a 2x1,
// 1x2, 2x2 ... block and writes its outputs to every covered pixel; coverage and depth stay per
// pixel. In the opaque G-buffer pass that only flattens texture and normal detail inside the
// block, and the content-adaptive selection keeps it to tiles where that detail was too weak
// to see. Lighting, SSAO / GTAO, SSR and the rest read the G-buffer at full resolution
// afterwards and are not affected. The alpha pass, water, the post passes, shadows, probes and
// mirrors are never shaded coarsely: their targets differ in size, or their output is the
// final colour where block artefacts would show directly.
//
// The lighting passes (FSRenderVRSLighting). The sun shadow / AO, sun and sky, haze and batched
// spotlight passes may use the same rates: where the G-buffer pass was coarse, a block of one
// surface holds one albedo and normal, so lighting it once loses only the per pixel position.
// What it must not do is span two surfaces: coverage stays per pixel, so a block on a
// silhouette or crease holds both, and the colour classifier misses that when they are of a
// similar colour. prepareLighting() therefore runs fsVRSLightF.glsl over this frame's depth and
// normals and lowers every such block's axis to full rate, into a second R8UI image the
// lighting passes bind. Lighting detail the G-buffer doesn't hold (a moving shadow edge, a
// projector's cookie) still relies on last frame's colour, as the G-buffer's texture detail does.
//
// Where the rates come from. The previous frame: its post-processed colour (after tone mapping,
// glow and depth of field, before anti-aliasing) and its depth. That is one frame of latency, so
// fsVRSRateF.glsl only lets a tile be one level coarser than any neighbour, and the classifier
// measures pixel differences 2 (and 4) apart, which come out the same whether the tile was
// itself shaded coarsely or not, so tiles don't flicker between rates. See the shaders.
//
// Dynamic resolution and window resizes. The image is tied to the size it was built for; a
// G-buffer of any other size renders at full rate until the next image is built at the new
// size (one frame).
//
// Measuring. With the setting on, GL_TIMESTAMP pairs (glQueryCounter, so they don't collide
// with the GL_TIME_ELAPSED queries of the profilers) time the G-buffer pass and the image
// build, read back a few frames later without stalling. Every FSRenderVRSLogInterval seconds
// the image is read back through a PBO and fence, also without stalling, and one line gives the
// share of tiles at each rate and the average G-buffer time of frames with and without VRS.

#include "llviewerprecompiledheaders.h"

#include "fsrender/gbuffer/fsvrs.h"
#include "fsrender/budget/fsframebudget.h"
#include "fsrender/core/fsdrawutil.h" // render-architecture: fsDrawScreenTriangle
#include "fsrender/core/fsgpu.h"
#include "fsrender/lighting/fssnowpass.h" // Weather: the ground layer, for the lighting rates' check
#include "fsreversez.h"

#include "fsglstream.h"

#include "llgl.h"
#include "llglslshader.h"
#include "llrender.h"
#include "llrendertarget.h"
#include "llshadermgr.h"
#include "lltimer.h"
#include "llvertexbuffer.h"
#include "llviewercontrol.h"
#include "llviewershadermgr.h"
#include "pipeline.h"

#include <atomic>
#include <iomanip>
#include <sstream>
#include <vector>

extern bool gCubeSnapshot;
extern bool gSnapshot;

#if LL_GL_FUNC_POINTER

namespace
{
    // Palette indices written by fsVRSRateF.glsl
    constexpr S32 PALETTE_SIZE = 7;
    const GLenum PALETTE[PALETTE_SIZE] = {
        GL_SHADING_RATE_1_INVOCATION_PER_PIXEL_NV,
        GL_SHADING_RATE_1_INVOCATION_PER_1X2_PIXELS_NV,
        GL_SHADING_RATE_1_INVOCATION_PER_2X1_PIXELS_NV,
        GL_SHADING_RATE_1_INVOCATION_PER_2X2_PIXELS_NV,
        GL_SHADING_RATE_1_INVOCATION_PER_2X4_PIXELS_NV,
        GL_SHADING_RATE_1_INVOCATION_PER_4X2_PIXELS_NV,
        GL_SHADING_RATE_1_INVOCATION_PER_4X4_PIXELS_NV,
    };
    const char* const RATE_NAMES[PALETTE_SIZE] = { "1x1", "1x2", "2x1", "2x2", "2x4", "4x2", "4x4" };

    constexpr S32 QUERY_SLOTS = 4;      // frames a timing may be in flight
    constexpr S32 MAX_TILE = 64;        // sanity bound on the reported texel size

    // GL_TIMESTAMP pairs read back a few frames later
    class TimerRing
    {
    public:
        void begin()
        {
            mOpen = -1;
            if (!mCreated)
            {
                for (Slot& slot : mSlots)
                {
                    glGenQueries(2, slot.mQuery);
                }
                mCreated = true;
            }
            Slot& slot = mSlots[mNext];
            if (!slot.mPending)
            {
                glQueryCounter(slot.mQuery[0], GL_TIMESTAMP);
                mOpen = mNext;
            }
        }

        void end(S32 tag)
        {
            if (mOpen < 0)
            {
                return;
            }
            Slot& slot = mSlots[mOpen];
            glQueryCounter(slot.mQuery[1], GL_TIMESTAMP);
            slot.mTag = tag;
            slot.mIssuedPoll = mPolls;
            slot.mPending = true;
            mNext = (mOpen + 1) % QUERY_SLOTS;
            mOpen = -1;
        }

        // Adds finished timings to sum[tag] / count[tag], without waiting
        void poll(F64* sum, U32* count)
        {
            ++mPolls;
            for (Slot& slot : mSlots)
            {
                if (!slot.mPending)
                {
                    continue;
                }
                GLuint available = GL_FALSE;
                glGetQueryObjectuiv(slot.mQuery[1], GL_QUERY_RESULT_AVAILABLE, &available);
                if (!available)
                {
                    // given up after STUCK_POLLS and made again: the slots are taken in order, so one query that
                    // never returns would otherwise stop every timing after it
                    if (mPolls - slot.mIssuedPoll > STUCK_POLLS)
                    {
                        glDeleteQueries(2, slot.mQuery);
                        glGenQueries(2, slot.mQuery);
                        slot.mPending = false;
                    }
                    continue;
                }
                GLuint64 t0 = 0;
                GLuint64 t1 = 0;
                glGetQueryObjectui64v(slot.mQuery[0], GL_QUERY_RESULT, &t0);
                glGetQueryObjectui64v(slot.mQuery[1], GL_QUERY_RESULT, &t1);
                slot.mPending = false;
                if (t1 > t0)
                {
                    sum[slot.mTag] += (F64)(t1 - t0) / 1000000.0;
                    ++count[slot.mTag];
                }
            }
        }

        void release()
        {
            if (mCreated)
            {
                for (Slot& slot : mSlots)
                {
                    glDeleteQueries(2, slot.mQuery);
                    slot = Slot();
                }
            }
            mCreated = false;
            mOpen = -1;
            mNext = 0;
        }

    private:
        struct Slot
        {
            GLuint mQuery[2] = { 0, 0 };
            S32 mTag = 0;
            U32 mIssuedPoll = 0;    // mPolls when its end timestamp went in
            bool mPending = false;
        };
        static constexpr U32 STUCK_POLLS = 120;
        Slot mSlots[QUERY_SLOTS];
        S32 mOpen = -1;
        S32 mNext = 0;
        U32 mPolls = 0;
        bool mCreated = false;
    };

    LLGLSLShader sClassifyProgram;
    LLGLSLShader sRateProgram;
    bool sShadersTried = false;
    bool sShadersOK = false;

    // Hardware limits, queried once per GL context
    bool sCapsQueried = false;
    bool sCapsOK = false;
    S32 sTexelW = 16;
    S32 sTexelH = 16;
    S32 sMaxLevel = 1;              // 2 when 4 pixel wide rates are allowed

    LLRenderTarget sLevels;         // pass 1 output, RGBA8, one texel per tile
    FSGPUTexture sRateTex;          // the shading rate image, R8UI, immutable
    GLuint sRateFBO = 0;
    U32 sTilesX = 0;
    U32 sTilesY = 0;

    bool sHaveImage = false;
    U32 sBuiltWidth = 0;            // G-buffer size the image is for
    U32 sBuiltHeight = 0;
    U32 sBuiltFrame = 0;
    bool sActive = false;           // the G-buffer pass is being shaded with the image
    bool sInGBuffer = false;

    TimerRing sGBufferTimer;        // tag 1 = with VRS, 0 = full rate
    TimerRing sBuildTimer;
    F64 sGBufferMs[2] = { 0.0, 0.0 };
    U32 sGBufferFrames[2] = { 0, 0 };
    F64 sBuildMs[1] = { 0.0 };
    U32 sBuildFrames[1] = { 0 };

    FSGPUBuffer sStatsPBO;
    U32 sStatsTilesX = 0;
    U32 sStatsTilesY = 0;
    F64 sLastStats = 0.0;

    // The fence, its test and the map of a stats read back run through FSGLStream::recordCall:
    // on the render thread when it runs (where they don't make the main thread wait for it to
    // drain its queue), directly otherwise.
    enum { STATS_IDLE = 0, STATS_PENDING, STATS_READY };
    std::atomic<int> sStatsState{ STATS_IDLE };
    FSGPUFence sStatsFence;         // GL thread
    std::vector<U8> sStatsRates;    // written by the GL thread before STATS_READY

    bool sAllocated = false;        // anything above needs releasing

    // FSRenderVRSRiggedAlpha: a second rate image, every texel 0, bound with a palette whose every entry is
    // 2x2, so the rigged alpha pass is shaded at 2x2 everywhere
    FSGPUTexture sRiggedTex;
    U32 sRiggedTilesX = 0;
    U32 sRiggedTilesY = 0;
    bool sRiggedActive = false;
    const GLenum RIGGED_PALETTE[PALETTE_SIZE] = {
        GL_SHADING_RATE_1_INVOCATION_PER_2X2_PIXELS_NV, GL_SHADING_RATE_1_INVOCATION_PER_2X2_PIXELS_NV,
        GL_SHADING_RATE_1_INVOCATION_PER_2X2_PIXELS_NV, GL_SHADING_RATE_1_INVOCATION_PER_2X2_PIXELS_NV,
        GL_SHADING_RATE_1_INVOCATION_PER_2X2_PIXELS_NV, GL_SHADING_RATE_1_INVOCATION_PER_2X2_PIXELS_NV,
        GL_SHADING_RATE_1_INVOCATION_PER_2X2_PIXELS_NV,
    };

    // FSRenderVRSLighting: this frame's rates lowered at depth and normal edges (fsVRSLightF.glsl), same
    // tiles and palette as sRateTex
    LLGLSLShader sLightProgram;
    bool sLightShaderTried = false;
    bool sLightShaderOK = false;
    FSGPUTexture sLightTex;
    GLuint sLightFBO = 0;
    U32 sLightTilesX = 0;
    U32 sLightTilesY = 0;
    bool sLightReady = false;       // sLightTex holds this frame's lighting rates (sLightFrame)
    U32 sLightFrame = 0;
    bool sLightActive = false;      // a lighting pass is being shaded with it

    // A pair of pixels sharing a coarse block is split when 1/z steps by more than this share of its
    // value against the slope on both sides (a 1 m gap 100 m away), or when their normals are more than
    // about 25 degrees apart. Lighting depends on the position slowly and on the normal strongly.
    constexpr F32 LIGHT_DEPTH_TOL = 0.01f;
    constexpr F32 LIGHT_NORMAL_COS = 0.9f;

    // An immutable R8UI shading rate image of tiles_x by tiles_y, read with texelFetch or as the shading rate image
    // only, so its filtering and wrap don't matter. usage: its other uses (the shading rate image itself has no flag yet).
    FSGPUTextureDesc rate_image_desc(U32 tiles_x, U32 tiles_y, U32 usage)
    {
        FSGPUTextureDesc desc;
        desc.mWidth = tiles_x;
        desc.mHeight = tiles_y;
        desc.mFormat = GL_R8UI;
        desc.mUsage = usage;
        desc.mMinFilter = GL_NEAREST;
        desc.mMagFilter = GL_NEAREST;
        return desc;
    }

    bool rigged_enabled()
    {
        static LLCachedControl<bool> vrs_rigged(gSavedSettings, "FSRenderVRSRiggedAlpha", false);
        return vrs_rigged && gGLManager.mHasNVShadingRateImage && gGLManager.mHasDSA;
    }

    void release_rigged_image()
    {
        sRiggedTex.release();
        sRiggedTilesX = sRiggedTilesY = 0;
    }

    bool ensure_rigged_image(U32 tiles_x, U32 tiles_y)
    {
        if (sRiggedTex.isAllocated() && sRiggedTilesX == tiles_x && sRiggedTilesY == tiles_y)
        {
            return true;
        }
        release_rigged_image();
        sAllocated = true;
        if (!tiles_x || !tiles_y)
        {
            return false;
        }
        // an immutable R8UI texture, as the adaptive image; all zeros, which the palette maps to 2x2
        if (!sRiggedTex.allocate(rate_image_desc(tiles_x, tiles_y, FSGPU::TEXTURE_COPY_DST)))
        {
            return false;
        }
        std::vector<U8> zeros((size_t)tiles_x * tiles_y, 0);
        sRiggedTex.upload(0, 0, 0, 0, tiles_x, tiles_y, GL_RED_INTEGER, GL_UNSIGNED_BYTE, zeros.data());
        sRiggedTilesX = tiles_x;
        sRiggedTilesY = tiles_y;
        return true;
    }

    F64 now_seconds()
    {
        return LLTimer::getTotalSeconds().value();
    }

    bool enabled()
    {
        static LLCachedControl<bool> vrs(gSavedSettings, "FSRenderVRS", false);
        return vrs && gGLManager.mHasNVShadingRateImage && gGLManager.mHasDSA;
    }

    // Main view frames only
    bool main_view(bool for_snapshot)
    {
        return !for_snapshot && !gSnapshot && !gCubeSnapshot && gPipeline.mRT == &gPipeline.mMainRT;
    }

    bool lighting_enabled()
    {
        static LLCachedControl<bool> vrs_lighting(gSavedSettings, "FSRenderVRSLighting", true);
        return vrs_lighting && enabled();
    }

    // The main camera's own scene: not a mirror, impostor, shadow or HUD pass that happens to draw while
    // mRT is the main target
    bool main_scene()
    {
        return main_view(false) && !LLPipeline::sReflectionRender && !LLPipeline::sImpostorRender &&
               !LLPipeline::sShadowRender && !LLPipeline::sRenderingHUDs;
    }

    bool query_caps()
    {
        if (sCapsQueried)
        {
            return sCapsOK;
        }
        sCapsQueried = true;
        sAllocated = true;

        GLint texel_w = 0;
        GLint texel_h = 0;
        GLint palette = 0;
        GLint coarse_samples = 0;
        glGetIntegerv(GL_SHADING_RATE_IMAGE_TEXEL_WIDTH_NV, &texel_w);
        glGetIntegerv(GL_SHADING_RATE_IMAGE_TEXEL_HEIGHT_NV, &texel_h);
        glGetIntegerv(GL_SHADING_RATE_IMAGE_PALETTE_SIZE_NV, &palette);
        glGetIntegerv(GL_MAX_COARSE_FRAGMENT_SAMPLES_NV, &coarse_samples);

        sTexelW = texel_w;
        sTexelH = texel_h;
        // 4x4 covers 16 samples of a single sampled target, 4x2 and 2x4 cover 8
        sMaxLevel = coarse_samples >= 16 ? 2 : 1;
        sCapsOK = texel_w > 0 && texel_h > 0 && texel_w <= MAX_TILE && texel_h <= MAX_TILE && palette >= PALETTE_SIZE && coarse_samples >= 4;

        LL_INFOS("VRS") << "Shading rate image: texel " << texel_w << "x" << texel_h << ", palette " << palette
                        << ", max coarse samples " << coarse_samples << (sCapsOK ? "" : ", not usable") << LL_ENDL;
        return sCapsOK;
    }

    bool load_shaders()
    {
        // LLViewerShaderMgr::unloadShaders() unloads every LLGLSLShader, these included: a
        // shader reload shows as built programs that are no longer complete.
        if (sShadersTried && (!sShadersOK || (sClassifyProgram.isComplete() && sRateProgram.isComplete())))
        {
            return sShadersOK;
        }
        if (LLViewerShaderMgr::instance()->mShaderLevel[LLViewerShaderMgr::SHADER_DEFERRED] <= 0)
        {
            return false; // shaders are being reloaded
        }
        sShadersTried = true;

        struct Program
        {
            LLGLSLShader* mShader;
            const char* mName;
            const char* mFile;
        };
        const Program programs[] = {
            { &sClassifyProgram, "FS VRS Classify", "deferred/fsVRSClassifyF.glsl" },
            { &sRateProgram,     "FS VRS Rate",     "deferred/fsVRSRateF.glsl" },
        };

        sShadersOK = true;
        for (const Program& program : programs)
        {
            program.mShader->mName = program.mName;
            program.mShader->mShaderFiles.clear();
            program.mShader->clearPermutations();
            program.mShader->mShaderFiles.push_back(std::make_pair("deferred/postDeferredNoTCV.glsl", GL_VERTEX_SHADER));
            program.mShader->mShaderFiles.push_back(std::make_pair(program.mFile, GL_FRAGMENT_SHADER));
            program.mShader->mShaderLevel = LLViewerShaderMgr::instance()->mShaderLevel[LLViewerShaderMgr::SHADER_DEFERRED];
            if (!program.mShader->createShader())
            {
                LL_WARNS("VRS") << program.mName << " failed to build, variable rate shading stays off" << LL_ENDL;
                sShadersOK = false;
            }
        }
        if (!sShadersOK)
        {
            sClassifyProgram.unload();
            sRateProgram.unload();
        }
        return sShadersOK;
    }

    // Its own flags: a lighting program that fails to build turns off FSRenderVRSLighting only
    bool load_light_shader()
    {
        if (sLightShaderTried && (!sLightShaderOK || sLightProgram.isComplete()))
        {
            return sLightShaderOK;
        }
        if (LLViewerShaderMgr::instance()->mShaderLevel[LLViewerShaderMgr::SHADER_DEFERRED] <= 0)
        {
            return false; // shaders are being reloaded
        }
        sLightShaderTried = true;

        sLightProgram.mName = "FS VRS Lighting";
        sLightProgram.mShaderFiles.clear();
        sLightProgram.clearPermutations();
        sLightProgram.mShaderFiles.push_back(std::make_pair("deferred/postDeferredNoTCV.glsl", GL_VERTEX_SHADER));
        sLightProgram.mShaderFiles.push_back(std::make_pair("deferred/fsVRSLightF.glsl", GL_FRAGMENT_SHADER));
        sLightProgram.mShaderLevel = LLViewerShaderMgr::instance()->mShaderLevel[LLViewerShaderMgr::SHADER_DEFERRED];
        sLightShaderOK = sLightProgram.createShader();
        if (!sLightShaderOK)
        {
            LL_WARNS("VRS") << "FS VRS Lighting failed to build, the lighting passes stay at full rate" << LL_ENDL;
            sLightProgram.unload();
        }
        return sLightShaderOK;
    }

    void release_light_image()
    {
        if (sLightFBO)
        {
            glDeleteFramebuffers(1, &sLightFBO);
            sLightFBO = 0;
        }
        sLightTex.release();
        sLightTilesX = sLightTilesY = 0;
        sLightReady = false;
    }

    bool ensure_light_image(U32 tiles_x, U32 tiles_y)
    {
        if (sLightTex.isAllocated() && sLightTilesX == tiles_x && sLightTilesY == tiles_y)
        {
            return true;
        }
        release_light_image();
        sAllocated = true;
        if (!tiles_x || !tiles_y)
        {
            return false;
        }

        // immutable R8UI, as the image it is made from
        if (!sLightTex.allocate(rate_image_desc(tiles_x, tiles_y, FSGPU::TEXTURE_ATTACHMENT)))
        {
            return false;
        }
        glCreateFramebuffers(1, &sLightFBO);
        glNamedFramebufferTexture(sLightFBO, GL_COLOR_ATTACHMENT0, sLightTex.name(), 0);
        if (glCheckNamedFramebufferStatus(sLightFBO, GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
        {
            LL_WARNS_ONCE("VRS") << "Lighting shading rate image framebuffer incomplete, the lighting passes stay at full rate" << LL_ENDL;
            release_light_image();
            return false;
        }
        sLightTilesX = tiles_x;
        sLightTilesY = tiles_y;
        return true;
    }

    void release_image()
    {
        release_light_image(); // made from this one, at its size
        sLevels.release();
        if (sRateFBO)
        {
            glDeleteFramebuffers(1, &sRateFBO);
            sRateFBO = 0;
        }
        sRateTex.release();
        sTilesX = sTilesY = 0;
        sHaveImage = false;
    }

    bool ensure_image(U32 tiles_x, U32 tiles_y)
    {
        if (sRateTex.isAllocated() && sTilesX == tiles_x && sTilesY == tiles_y)
        {
            return true;
        }
        release_image();
        sAllocated = true;

        if (!sLevels.allocate(tiles_x, tiles_y, GL_RGBA8))
        {
            release_image();
            return false;
        }

        // The shading rate image must be an immutable R8UI texture
        // rendered to by fsVRSRateF.glsl, read by fsVRSLightF.glsl and read back for the stats
        if (!sRateTex.allocate(rate_image_desc(tiles_x, tiles_y, FSGPU::TEXTURE_ATTACHMENT | FSGPU::TEXTURE_SAMPLED | FSGPU::TEXTURE_COPY_SRC)))
        {
            release_image();
            return false;
        }
        glCreateFramebuffers(1, &sRateFBO);
        glNamedFramebufferTexture(sRateFBO, GL_COLOR_ATTACHMENT0, sRateTex.name(), 0);
        if (glCheckNamedFramebufferStatus(sRateFBO, GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
        {
            LL_WARNS_ONCE("VRS") << "Shading rate image framebuffer incomplete, variable rate shading stays off" << LL_ENDL;
            release_image();
            return false;
        }

        sTilesX = tiles_x;
        sTilesY = tiles_y;
        return true;
    }

    // One line with the share of tiles at each rate and the timings since the last line
    void log_stats(const U8* rates, U32 count)
    {
        U32 histogram[PALETTE_SIZE] = { 0 };
        for (U32 i = 0; i < count; ++i)
        {
            if (rates[i] < PALETTE_SIZE)
            {
                ++histogram[rates[i]];
            }
        }

        std::ostringstream line;
        line << std::fixed << std::setprecision(1) << "VRS " << sStatsTilesX << "x" << sStatsTilesY << " tiles of "
             << sTexelW << "x" << sTexelH << ":";
        for (S32 i = 0; i < PALETTE_SIZE; ++i)
        {
            line << " " << RATE_NAMES[i] << " " << (count ? 100.0 * histogram[i] / count : 0.0) << "%";
        }
        line << std::setprecision(3) << " | G-buffer ";
        if (sGBufferFrames[1])
        {
            line << sGBufferMs[1] / sGBufferFrames[1] << " ms (" << sGBufferFrames[1] << " VRS frames)";
        }
        else
        {
            line << "- (no VRS frames)";
        }
        if (sGBufferFrames[0])
        {
            line << ", " << sGBufferMs[0] / sGBufferFrames[0] << " ms (" << sGBufferFrames[0] << " full rate frames)";
        }
        if (sBuildFrames[0])
        {
            line << " | rate image " << sBuildMs[0] / sBuildFrames[0] << " ms";
        }
        LL_INFOS("VRS") << line.str() << LL_ENDL;

        sGBufferMs[0] = sGBufferMs[1] = 0.0;
        sGBufferFrames[0] = sGBufferFrames[1] = 0;
        sBuildMs[0] = 0.0;
        sBuildFrames[0] = 0;
    }

    // GL thread, in stream order after the read back
    void gl_stats_fence(U64)
    {
        sStatsFence.signal();
    }

    // GL thread: copies the read back out once its fence has passed. The pack buffer binding is
    // put back as found, the main thread's stream tracks it.
    void gl_stats_poll(U64 packed)
    {
        if (!sStatsFence.pending() || sStatsState.load(std::memory_order_relaxed) != STATS_PENDING)
        {
            return;
        }
        if (!sStatsFence.done())
        {
            return;
        }

        const GLuint pbo = (GLuint)(packed >> 32);
        const U32 count = (U32)(packed & 0xffffffffu);
        GLint prev = 0;
        glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &prev);
        glBindBuffer(GL_PIXEL_PACK_BUFFER, pbo);
        const U8* rates = (const U8*)glMapBufferRange(GL_PIXEL_PACK_BUFFER, 0, count, GL_MAP_READ_BIT);
        if (rates)
        {
            sStatsRates.assign(rates, rates + count);
            glUnmapBuffer(GL_PIXEL_PACK_BUFFER);
        }
        else
        {
            sStatsRates.clear();
        }
        glBindBuffer(GL_PIXEL_PACK_BUFFER, (GLuint)prev);
        sStatsState.store(STATS_READY, std::memory_order_release);
    }

    // GL thread
    void gl_stats_release(U64)
    {
        sStatsFence.reset();
        sStatsState.store(STATS_IDLE, std::memory_order_release);
    }

    // Logs a read back started by request_stats() once the GL thread has copied it out
    void poll_stats()
    {
        const int state = sStatsState.load(std::memory_order_acquire);
        if (state == STATS_READY)
        {
            if (!sStatsRates.empty())
            {
                log_stats(sStatsRates.data(), (U32)sStatsRates.size());
            }
            sStatsState.store(STATS_IDLE, std::memory_order_relaxed);
        }
        else if (state == STATS_PENDING)
        {
            FSGLStream::recordCall(&gl_stats_poll, ((U64)sStatsPBO.name() << 32) | (U64)(sStatsTilesX * sStatsTilesY));
        }
    }

    // Copies the freshly built image into the PBO. sRateFBO must be bound.
    void request_stats()
    {
        static LLCachedControl<F32> interval(gSavedSettings, "FSRenderVRSLogInterval", 60.f); // was 5: most of the log
        const F64 now = now_seconds();
        if (interval <= 0.f || sStatsState.load(std::memory_order_acquire) != STATS_IDLE || now - sLastStats < (F64)interval)
        {
            return;
        }
        sLastStats = now;

        const U32 bytes = sTilesX * sTilesY;
        if (!sStatsPBO.isAllocated() || sStatsPBO.size() != bytes)
        {
            sStatsPBO.allocate(bytes, FSGPU::BUFFER_READBACK, nullptr, GL_STREAM_READ);
        }
        glBindBuffer(GL_PIXEL_PACK_BUFFER, sStatsPBO.name());
        GLint pack_alignment = 4;
        glGetIntegerv(GL_PACK_ALIGNMENT, &pack_alignment);
        glPixelStorei(GL_PACK_ALIGNMENT, 1);
        glReadPixels(0, 0, sTilesX, sTilesY, GL_RED_INTEGER, GL_UNSIGNED_BYTE, nullptr);
        glPixelStorei(GL_PACK_ALIGNMENT, pack_alignment);
        glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
        sStatsState.store(STATS_PENDING, std::memory_order_relaxed);
        FSGLStream::recordCall(&gl_stats_fence, 0);
        sStatsTilesX = sTilesX;
        sStatsTilesY = sTilesY;
    }

    void release_all()
    {
        if (sActive || sRiggedActive || sLightActive)
        {
            glDisable(GL_SHADING_RATE_IMAGE_NV);
            fs_glBindShadingRateImageNV(0);
            sActive = false;
            sRiggedActive = false;
            sLightActive = false;
        }
        release_image();
        release_rigged_image();
        sGBufferTimer.release();
        sBuildTimer.release();
        FSGLStream::recordCall(&gl_stats_release, 0);
        sStatsPBO.release();
        sGBufferMs[0] = sGBufferMs[1] = 0.0;
        sGBufferFrames[0] = sGBufferFrames[1] = 0;
        sBuildMs[0] = 0.0;
        sBuildFrames[0] = 0;
        sCapsQueried = false;
        sInGBuffer = false;
        sAllocated = false;
    }
}

// static
void FSVRS::beginGBuffer(bool for_snapshot)
{
    if (!enabled())
    {
        if (sAllocated && !rigged_enabled()) // the rigged alpha image stays while that is on
        {
            release_all();
        }
        // ...but the G-buffer's own rate image and its levels need not: they stayed allocated as long as the rigged
        // alpha option was on
        else if (sRateTex.isAllocated())
        {
            release_image();
        }
        return;
    }
    if (!main_view(for_snapshot) || !query_caps())
    {
        return;
    }

    sGBufferTimer.poll(sGBufferMs, sGBufferFrames);
    sBuildTimer.poll(sBuildMs, sBuildFrames);
    poll_stats();

    // The image must be fresh and built for this G-buffer's size
    const LLRenderTarget& gbuffer = gPipeline.mRT->deferredScreen;
    sActive = sHaveImage && sRateTex.isAllocated() &&
              sBuiltWidth == gbuffer.getWidth() && sBuiltHeight == gbuffer.getHeight() &&
              LLFrameTimer::getFrameCount() - sBuiltFrame <= 2;

    sInGBuffer = true;
    sGBufferTimer.begin();

    if (sActive)
    {
        fs_glBindShadingRateImageNV(sRateTex.name());
        fs_glShadingRateImagePaletteNV(0, 0, PALETTE_SIZE, PALETTE);
        glEnable(GL_SHADING_RATE_IMAGE_NV);
    }
}

// static
void FSVRS::endGBuffer()
{
    if (!sInGBuffer)
    {
        return;
    }
    sInGBuffer = false;

    const bool active = sActive;
    if (sActive)
    {
        glDisable(GL_SHADING_RATE_IMAGE_NV);
        fs_glBindShadingRateImageNV(0);
        sActive = false;
    }
    sGBufferTimer.end(active ? 1 : 0);
}

// <FS:Trish> Weather
// static
bool FSVRS::pauseGBuffer()
{
    if (!sInGBuffer || !sActive)
    {
        return false;
    }
    glDisable(GL_SHADING_RATE_IMAGE_NV);
    return true;
}

// static
void FSVRS::resumeGBuffer()
{
    glEnable(GL_SHADING_RATE_IMAGE_NV);
}
// </FS:Trish>

// static
void FSVRS::buildRateImage(LLRenderTarget* color, LLRenderTarget* depth)
{
    if (!enabled() || !main_view(false) || !color || !depth)
    {
        return;
    }
    if (!query_caps() || !load_shaders())
    {
        return;
    }

    const U32 width = color->getWidth();
    const U32 height = color->getHeight();
    if (width == 0 || height == 0 || depth->getWidth() != width || depth->getHeight() != height)
    {
        return;
    }
    const U32 tiles_x = (width + sTexelW - 1) / sTexelW;
    const U32 tiles_y = (height + sTexelH - 1) / sTexelH;
    if (!ensure_image(tiles_x, tiles_y))
    {
        return;
    }

    LL_PROFILE_GPU_ZONE("vrs rate image");
    sBuildTimer.begin();

    LLGLDisable blend(GL_BLEND);
    LLGLDisable cull(GL_CULL_FACE);
    LLGLDepthTest depth_test(GL_FALSE, GL_FALSE);
    gGL.setColorMask(true, true);

    // Quality 1 keeps nearly everything at full rate, 0 is the most aggressive
    static LLCachedControl<F32> quality(gSavedSettings, "FSRenderVRSQuality", 0.5f);
    static LLCachedControl<F32> periphery(gSavedSettings, "FSRenderVRSPeriphery", 0.f);
    const F32 threshold = lerp(0.05f, 0.005f, llclamp(FSFrameBudget::applyQuality(FSBudgetKnob::VRSQuality, (F32)quality, 0.f), 0.f, 1.f));

    const LLPipeline::LensDoF& dof = gPipeline.mLensDoF;
    const bool use_dof = dof.mActive && dof.mMaxCoF > 0.f && dof.mMagnification != 0.f &&
                         dof.mTanPixelAngle * -dof.mFocalDistance != 0.f;
    const glm::mat4 proj = FSReverseZ::depthProjection(get_current_projection()); // FSRenderReverseZ: as the depth was written

    static LLStaticHashedString s_src_size("fs_vrs_src_size");
    static LLStaticHashedString s_tile("fs_vrs_tile");
    static LLStaticHashedString s_threshold("fs_vrs_threshold");
    static LLStaticHashedString s_periphery("fs_vrs_periphery");
    static LLStaticHashedString s_max_level("fs_vrs_max_level");
    static LLStaticHashedString s_proj("fs_vrs_proj");
    static LLStaticHashedString s_dof("fs_vrs_dof");
    static LLStaticHashedString s_dof_params("fs_vrs_dof_params");
    static LLStaticHashedString s_dof_max("fs_vrs_dof_max");
    static LLStaticHashedString s_tiles("fs_vrs_tiles");

    { // pass 1: levels per tile
        sLevels.bindTarget();
        sClassifyProgram.bind();
        sClassifyProgram.bindTexture(LLShaderMgr::DEFERRED_DIFFUSE, color, false, LLTexUnit::TFO_POINT);
        sClassifyProgram.bindTexture(LLShaderMgr::DEFERRED_DEPTH, depth, true, LLTexUnit::TFO_POINT);
        sClassifyProgram.uniform2i(s_src_size, (GLint)width, (GLint)height);
        sClassifyProgram.uniform2i(s_tile, sTexelW, sTexelH);
        sClassifyProgram.uniform1f(s_threshold, threshold);
        sClassifyProgram.uniform1f(s_periphery, llclamp((F32)periphery, 0.f, 1.f));
        sClassifyProgram.uniform1i(s_max_level, sMaxLevel);
        sClassifyProgram.uniform2f(s_proj, proj[2][2], proj[3][2]);
        sClassifyProgram.uniform1i(s_dof, use_dof ? 1 : 0);
        sClassifyProgram.uniform4f(s_dof_params, dof.mFocalDistance, dof.mBlurConstant, dof.mMagnification,
                                   dof.mTanPixelAngle * -dof.mFocalDistance);
        sClassifyProgram.uniform1f(s_dof_max, dof.mMaxCoF);

        fsDrawScreenTriangle(gPipeline.mScreenTriangleVB);

        sClassifyProgram.unbind();
        sLevels.flush();
    }

    { // pass 2: neighbour limit and palette index, into the R8UI image
        GLint viewport[4];
        glGetIntegerv(GL_VIEWPORT, viewport);
        glBindFramebuffer(GL_FRAMEBUFFER, sRateFBO);
        glViewport(0, 0, sTilesX, sTilesY);

        sRateProgram.bind();
        sRateProgram.bindTexture(LLShaderMgr::DEFERRED_DIFFUSE, &sLevels, false, LLTexUnit::TFO_POINT);
        sRateProgram.uniform2i(s_tiles, (GLint)sTilesX, (GLint)sTilesY);

        fsDrawScreenTriangle(gPipeline.mScreenTriangleVB);

        sRateProgram.unbind();

        request_stats();

        glBindFramebuffer(GL_FRAMEBUFFER, LLRenderTarget::sCurFBO);
        glViewport(viewport[0], viewport[1], viewport[2], viewport[3]);
    }

    // Make the writes visible to the next shading rate image lookups
    fs_glShadingRateImageBarrierNV(GL_TRUE);

    sBuildTimer.end(0);

    sHaveImage = true;
    sBuiltWidth = width;
    sBuiltHeight = height;
    sBuiltFrame = LLFrameTimer::getFrameCount();
}

// static
void FSVRS::releaseGL()
{
    if (sAllocated)
    {
        release_all();
    }
}

// static
bool FSVRS::beginRiggedAlpha()
{
    if (!rigged_enabled())
    {
        if (sRiggedTex.isAllocated())
        {
            release_rigged_image();
        }
        return false;
    }
    if (sActive || sRiggedActive || sLightActive || sInGBuffer || !main_view(false) || LLPipeline::sRenderingHUDs || LLPipeline::sImpostorRender ||
        LLPipeline::sReflectionRender || LLPipeline::sShadowRender || !gPipeline.mRT || !query_caps())
    {
        return false;
    }
    // the alpha passes draw into the screen target: tiles enough to cover it
    const LLRenderTarget& screen = gPipeline.mRT->screen;
    const U32 tiles_x = (screen.getWidth() + sTexelW - 1) / sTexelW;
    const U32 tiles_y = (screen.getHeight() + sTexelH - 1) / sTexelH;
    if (!ensure_rigged_image(tiles_x, tiles_y))
    {
        return false;
    }
    fs_glBindShadingRateImageNV(sRiggedTex.name());
    fs_glShadingRateImagePaletteNV(0, 0, PALETTE_SIZE, RIGGED_PALETTE);
    glEnable(GL_SHADING_RATE_IMAGE_NV);
    sRiggedActive = true;
    return true;
}

// static
void FSVRS::endRiggedAlpha()
{
    if (!sRiggedActive)
    {
        return;
    }
    glDisable(GL_SHADING_RATE_IMAGE_NV);
    fs_glBindShadingRateImageNV(0);
    sRiggedActive = false;
}

// static
void FSVRS::prepareLighting()
{
    sLightReady = false;
    if (!lighting_enabled())
    {
        if (sLightTex.isAllocated())
        {
            release_light_image();
        }
        return;
    }
    if (!main_scene() || !gPipeline.mRT || sActive || sRiggedActive || sLightActive || sInGBuffer)
    {
        return;
    }

    // The image the G-buffer pass used this frame, under the same conditions (beginGBuffer)
    LLRenderTarget& gbuffer = gPipeline.mRT->deferredScreen;
    const U32 width = gbuffer.getWidth();
    const U32 height = gbuffer.getHeight();
    if (!sHaveImage || !sRateTex.isAllocated() || sBuiltWidth != width || sBuiltHeight != height ||
        LLFrameTimer::getFrameCount() - sBuiltFrame > 2)
    {
        return;
    }
    if (!query_caps() || !load_light_shader() || !ensure_light_image(sTilesX, sTilesY))
    {
        return;
    }

    // The rate image goes on the first unit past the program's own samplers (a usampler is not
    // given a unit at link time); the weather's layer, when there is one, on the two after it. Only the rate image's
    // unit is required: without room for the layer the check goes on without it, as with the weather off.
    const S32 unit = sLightProgram.mActiveTextureChannels;
    const S32 unit_limit = llmin(gGLManager.mNumTextureImageUnits, (S32)LL_NUM_TEXTURE_LAYERS);
    if (unit >= unit_limit)
    {
        return;
    }

    LL_PROFILE_GPU_ZONE("vrs lighting image");

    LLGLDisable blend(GL_BLEND);
    LLGLDisable cull(GL_CULL_FACE);
    LLGLDepthTest depth_test(GL_FALSE, GL_FALSE);
    gGL.setColorMask(true, true);

    GLint viewport[4];
    glGetIntegerv(GL_VIEWPORT, viewport);
    glBindFramebuffer(GL_FRAMEBUFFER, sLightFBO);
    glViewport(0, 0, sLightTilesX, sLightTilesY);

    const glm::mat4 proj = FSReverseZ::depthProjection(get_current_projection()); // FSRenderReverseZ: as the depth was written

    static LLStaticHashedString s_rate("fs_vrs_rate");
    static LLStaticHashedString s_src_size("fs_vrs_src_size");
    static LLStaticHashedString s_tile("fs_vrs_tile");
    static LLStaticHashedString s_proj("fs_vrs_proj");
    static LLStaticHashedString s_depth_tol("fs_vrs_depth_tol");
    static LLStaticHashedString s_normal_cos("fs_vrs_normal_cos");

    sLightProgram.bind();
    sLightProgram.bindTexture(LLShaderMgr::DEFERRED_DEPTH, &gbuffer, true, LLTexUnit::TFO_POINT);
    sLightProgram.bindTexture(LLShaderMgr::NORMAL_MAP, &gbuffer, false, LLTexUnit::TFO_POINT, 2);
    // Weather and avatars: the albedo, and the weather pass's layer where it was drawn (FSSnowPass::renderEarly)
    sLightProgram.bindTexture(LLShaderMgr::DEFERRED_DIFFUSE, &gbuffer, false, LLTexUnit::TFO_POINT, 0);
    const bool fs_wx_layer = unit + 2 < unit_limit && FSSnowPass::instanceExists() && FSSnowPass::instance().bindLayer(sLightProgram, unit + 1);
    if (!fs_wx_layer)
    {
        // no layer: its samplers on the albedo's unit, a 2D sampler of the program (never the rate image's usampler)
        const S32 albedo_unit = sLightProgram.getTextureChannel(LLShaderMgr::DEFERRED_DIFFUSE);
        FSSnowPass::unbindLayer(sLightProgram, albedo_unit >= 0 ? albedo_unit : 0);
    }
    gGL.getTexUnit(unit)->bindManual(LLTexUnit::TT_TEXTURE, sRateTex.name());
    sLightProgram.uniform1i(s_rate, unit);
    sLightProgram.uniform2i(s_src_size, (GLint)width, (GLint)height);
    sLightProgram.uniform2i(s_tile, sTexelW, sTexelH);
    sLightProgram.uniform2f(s_proj, proj[2][2], proj[3][2]);
    sLightProgram.uniform1f(s_depth_tol, LIGHT_DEPTH_TOL);
    sLightProgram.uniform1f(s_normal_cos, LIGHT_NORMAL_COS);

    fsDrawScreenTriangle(gPipeline.mScreenTriangleVB);

    gGL.getTexUnit(unit)->unbind(LLTexUnit::TT_TEXTURE);
    if (fs_wx_layer)
    {
        gGL.getTexUnit(unit + 1)->unbind(LLTexUnit::TT_TEXTURE);
        gGL.getTexUnit(unit + 2)->unbind(LLTexUnit::TT_TEXTURE);
    }
    sLightProgram.unbind();

    glBindFramebuffer(GL_FRAMEBUFFER, LLRenderTarget::sCurFBO);
    glViewport(viewport[0], viewport[1], viewport[2], viewport[3]);

    // Make the writes visible to the shading rate image lookups of the lighting passes
    fs_glShadingRateImageBarrierNV(GL_TRUE);

    sLightReady = true;
    sLightFrame = LLFrameTimer::getFrameCount();
}

// static
bool FSVRS::beginLighting(const LLRenderTarget& target)
{
    if (!sLightReady || !sLightTex.isAllocated() || sLightActive || sActive || sRiggedActive || sInGBuffer)
    {
        return false;
    }
    // Rechecked per pass: probe faces, mirrors and snapshots render in between the main view's passes
    // with other targets bound, and a setting change takes effect at once
    if (sLightFrame != LLFrameTimer::getFrameCount() || !lighting_enabled() || !main_scene())
    {
        return false;
    }
    // The image maps tiles to window coordinates of a target this size, from the origin: the target, and
    // whatever framebuffer is actually bound (a pass may bind its own pair), must be that size
    if (target.getWidth() != sBuiltWidth || target.getHeight() != sBuiltHeight ||
        LLRenderTarget::sCurResX != sBuiltWidth || LLRenderTarget::sCurResY != sBuiltHeight)
    {
        return false;
    }

    fs_glBindShadingRateImageNV(sLightTex.name());
    fs_glShadingRateImagePaletteNV(0, 0, PALETTE_SIZE, PALETTE);
    glEnable(GL_SHADING_RATE_IMAGE_NV);
    sLightActive = true;
    return true;
}

// static
void FSVRS::endLighting()
{
    if (!sLightActive)
    {
        return;
    }
    glDisable(GL_SHADING_RATE_IMAGE_NV);
    fs_glBindShadingRateImageNV(0);
    sLightActive = false;
}

#else // !LL_GL_FUNC_POINTER: the extension is never available

// static
void FSVRS::beginGBuffer(bool for_snapshot)
{
}

// static
void FSVRS::endGBuffer()
{
}

// <FS:Trish> Weather
// static
bool FSVRS::pauseGBuffer()
{
    return false;
}

// static
void FSVRS::resumeGBuffer()
{
}
// </FS:Trish>

// static
void FSVRS::buildRateImage(LLRenderTarget* color, LLRenderTarget* depth)
{
}

// static
void FSVRS::releaseGL()
{
}

// static
bool FSVRS::beginRiggedAlpha()
{
    return false;
}

// static
void FSVRS::endRiggedAlpha()
{
}

// static
void FSVRS::prepareLighting()
{
}

// static
bool FSVRS::beginLighting(const LLRenderTarget& target)
{
    return false;
}

// static
void FSVRS::endLighting()
{
}

#endif // LL_GL_FUNC_POINTER
