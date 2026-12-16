/**
 * @file fsmotionvectors.cpp
 * @brief FSRenderMotionVectors (see fsmotionvectors.h).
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

#include "fsrender/gbuffer/fsmotionvectors.h"

#include "fsrender/core/fsframedata.h"
#include "fsrender/core/fsframehooks.h"
#include "fsrender/core/fsgpu.h"
#include "fsrender/core/fsrenderlifecycle.h"
#include "fsrender/core/fsshaderutil.h"
#include "fsrender/core/fstargetutil.h"
#include "fsrender/post/fsfsr.h"

#include "fsglstream.h"
#include "fsreversez.h"
#include "lldrawpool.h"
#include "llenvironment.h"
#include "llglslshader.h"
#include "llrender.h"
#include "llrendertarget.h"
#include "llviewercontrol.h"
#include "pipeline.h"

#include "glm/gtc/type_ptr.hpp"

namespace
{
    constexpr GLuint UNIT_INPUT = 46;   // the depth (or the motion, for the debug view), during the dispatch only
    constexpr GLuint GROUP = 8;         // local size of both programs

    struct Program
    {
        GLuint mProgram = 0;
        bool mTried = false;
        GLint mLocInput = -1;
        GLint mLocSize = -1;
        GLint mLocInvDepthProj = -1;
        GLint mLocProj = -1;
        GLint mLocEyeToPrevClip = -1;
        GLint mLocValid = -1;
        GLint mLocScale = -1;
        GLint mLocWaterPlane = -1;
    };
    Program sMotion;
    Program sWater;     // the same file with FS_MV_WATER: the water's own motion, after the lighting
    Program sDebug;

    LLRenderTarget* sTarget = nullptr;  // RG16F at the render resolution
    LLRenderTarget* sDebugTarget = nullptr;
    U32 sMadeFrame = 0;                 // FSFrameData::mFrame the vectors in sTarget were made for, 0 none
    FSMotionVectors::Matrices sMatrices;


    bool supported()
    {
        return gGLManager.mGLVersion >= 4.3f && glDispatchCompute && glMemoryBarrier && glBindImageTexture;
    }

    void unload(Program& prog)
    {
        if (prog.mProgram)
        {
            glDeleteProgram(prog.mProgram);
        }
        prog = Program();
    }

    void unload_programs()
    {
        unload(sMotion);
        unload(sWater);
        unload(sDebug);
    }

    void release_gl()
    {
        unload_programs();
        fsDeleteTarget(sTarget);
        fsDeleteTarget(sDebugTarget);
        sMadeFrame = 0;
    }

    // Once per shader load: the global defines (REVERSE_Z) are those the G-buffer was drawn with
    bool ensure(Program& prog, const char* file, const char* what, const char* define = nullptr)
    {
        if (prog.mTried)
        {
            return prog.mProgram != 0;
        }
        prog.mTried = true;
        if (!supported())
        {
            return false;
        }
        const std::string body = FSShaderUtil::readShaderFile("deferred", file, "FSRenderMotionVectors");
        if (body.empty())
        {
            return false;
        }
        FSGLStream::DirectScope direct;
        std::string source = "#version 430 core\n";
        if (LLGLSLShader::sGlobalDefines.count("REVERSE_Z"))
        {
            source += "#define REVERSE_Z 1\n";
        }
        if (define)
        {
            source += std::string("#define ") + define + " 1\n";
        }
        source += body;
        const GLuint program = FSShaderUtil::buildComputeProgram(source, "FSRenderMotionVectors", what);
        if (!program)
        {
            return false;
        }
        prog.mProgram = program;
        prog.mLocInput = glGetUniformLocation(program, &prog != &sDebug ? "depthMap" : "fs_mvd_motion");
        prog.mLocSize = glGetUniformLocation(program, &prog != &sDebug ? "fs_mv_size" : "fs_mvd_size");
        prog.mLocInvDepthProj = glGetUniformLocation(program, "fs_mv_inv_depth_proj");
        prog.mLocProj = glGetUniformLocation(program, "fs_mv_proj");
        prog.mLocEyeToPrevClip = glGetUniformLocation(program, "fs_mv_eye_to_prev_clip");
        prog.mLocValid = glGetUniformLocation(program, "fs_mv_valid");
        prog.mLocScale = glGetUniformLocation(program, "fs_mvd_scale");
        prog.mLocWaterPlane = glGetUniformLocation(program, "fs_mv_water_plane");
        glUseProgram(LLGLSLShader::sCurBoundShader);
        return true;
    }

    // Whether this view draws water, as LLDrawPoolWater decides it (fs_water_will_draw in fsdrawpoolwater.cpp)
    bool water_drawn()
    {
        LLDrawPool* pool = gPipeline.findPool(LLDrawPool::POOL_WATER);
        return pool && gPipeline.hasRenderType(LLPipeline::RENDER_TYPE_WATER) &&
               !static_cast<LLFacePool*>(pool)->mDrawFace.empty() && pool->getNumPostDeferredPasses() > 0;
    }

    // What reads the vectors next: the passes that sample them, the moving objects and blended draws that write their
    // own into the same target (fsmotionobjects.cpp), and the water pass that reads and writes them as an image
    constexpr U32 MOTION_READERS = FSGPU::SAMPLED_READ | FSGPU::IMAGE_READ | FSGPU::ATTACHMENT;

    // AfterGBuffer: the camera's motion for every pixel
    void make(FSFrameHookContext& ctx)
    {
        if (!FSMotionVectors::enabled())
        {
            if (sTarget || sMotion.mProgram)
            {
                release_gl();
            }
            return;
        }
        const FSFrameData& frame = FSFrameData::get();
        LLRenderTarget& gbuffer = ctx.mPipe.mRT->deferredScreen;
        if (!frame.mCameraTaken || !gbuffer.isComplete() || !gbuffer.getDepth() || !ensure(sMotion, "fsMotionVectorsC.glsl", "the motion vectors"))
        {
            return;
        }
        const U32 width = gbuffer.getWidth();
        const U32 height = gbuffer.getHeight();
        if (fsEnsureTarget(sTarget, width, height, GL_RG16F) == FSTargetResult::Failed)
        {
            return;
        }

        // the projection the depth was written with: reverse-Z and this frame's jitter (FSTAAJitter)
        const glm::dmat4 depth_proj = FSFrameData::jittered(glm::dmat4(FSReverseZ::depthProjection(frame.mCamera.mProj)),
                                                            frame.mJitterX, frame.mJitterY);
        const glm::mat4 inv_depth_proj(glm::inverse(depth_proj));
        const bool valid = frame.mHasPrevCamera && !frame.mOriginShifted && !frame.mCameraCut;
        const glm::mat4 eye_to_prev_clip = valid ? glm::mat4(frame.eyeToPrevClip()) : glm::mat4(1.f);
        sMatrices.mDepthProj = glm::mat4(depth_proj);
        sMatrices.mInvDepthProj = inv_depth_proj;
        sMatrices.mProj = frame.mCamera.mProj;
        sMatrices.mView = frame.mCamera.mView;
        sMatrices.mEyeToPrevClip = eye_to_prev_clip;
        sMatrices.mValid = valid;

        FSComputePass pass(sMotion.mProgram);
        pass.texture(UNIT_INPUT, gbuffer.getDepth());
        glUniform1i(sMotion.mLocInput, (GLint)UNIT_INPUT);
        glUniform2i(sMotion.mLocSize, (GLint)width, (GLint)height);
        glUniformMatrix4fv(sMotion.mLocInvDepthProj, 1, GL_FALSE, glm::value_ptr(inv_depth_proj));
        glUniformMatrix4fv(sMotion.mLocProj, 1, GL_FALSE, glm::value_ptr(frame.mCamera.mProj));
        glUniformMatrix4fv(sMotion.mLocEyeToPrevClip, 1, GL_FALSE, glm::value_ptr(eye_to_prev_clip));
        glUniform1i(sMotion.mLocValid, valid ? 1 : 0);
        pass.image(0, sTarget->getTexture(), GL_WRITE_ONLY, GL_RG16F);
        pass.dispatch2D(width, height, GROUP, GROUP);
        pass.end(FSGPU::IMAGE_WRITE, MOTION_READERS);
        sMadeFrame = frame.mFrame;
    }

    // BeforeForward: the water's own motion. The water is drawn after the G-buffer, so the vectors made from its depth
    // give a water pixel the motion of the ground or sky under it, which differs from the surface's whenever the
    // camera moves sideways, and frame generation dragged the water with it (FSR and TAA reproject it the same way).
    // Not at AfterGBuffer: the lighting's history filters (the SSGI walk, SSR, light caustics) reproject the ground,
    // and want its motion. Only pixels still holding the camera motion of the ground are changed: a moving object or
    // blended draw that wrote its own (fsmotionobjects.cpp) keeps it.
    void water(FSFrameHookContext& ctx)
    {
        const FSFrameData& frame = FSFrameData::get();
        if (sMadeFrame != frame.mFrame || !sTarget || !sMatrices.mValid || !water_drawn())
        {
            return;
        }
        LLRenderTarget& gbuffer = ctx.mPipe.mRT->deferredScreen;
        const U32 width = sTarget->getWidth();
        const U32 height = sTarget->getHeight();
        if (!gbuffer.getDepth() || gbuffer.getWidth() != width || gbuffer.getHeight() != height ||
            !ensure(sWater, "fsMotionVectorsC.glsl", "the water's motion vectors", "FS_MV_WATER"))
        {
            return;
        }
        // the water plane in this frame's eye space: dot(xyz, p) + w = 0
        const glm::vec3 normal = glm::normalize(glm::vec3(sMatrices.mView * glm::vec4(0.f, 0.f, 1.f, 0.f)));
        const glm::vec3 point(sMatrices.mView * glm::vec4(0.f, 0.f, LLEnvironment::instance().getWaterHeight(), 1.f));
        const glm::vec4 plane(normal, -glm::dot(normal, point));

        FSComputePass pass(sWater.mProgram);
        pass.texture(UNIT_INPUT, gbuffer.getDepth());
        glUniform1i(sWater.mLocInput, (GLint)UNIT_INPUT);
        glUniform2i(sWater.mLocSize, (GLint)width, (GLint)height);
        glUniformMatrix4fv(sWater.mLocInvDepthProj, 1, GL_FALSE, glm::value_ptr(sMatrices.mInvDepthProj));
        glUniformMatrix4fv(sWater.mLocProj, 1, GL_FALSE, glm::value_ptr(sMatrices.mProj));
        glUniformMatrix4fv(sWater.mLocEyeToPrevClip, 1, GL_FALSE, glm::value_ptr(sMatrices.mEyeToPrevClip));
        glUniform1i(sWater.mLocValid, 1);
        glUniform4fv(sWater.mLocWaterPlane, 1, glm::value_ptr(plane));
        pass.image(0, sTarget->getTexture(), GL_READ_WRITE, GL_RG16F);
        pass.dispatch2D(width, height, GROUP, GROUP);
        pass.end(FSGPU::IMAGE_WRITE, MOTION_READERS);
    }

    // PostAfterFinishing: FSRenderMotionVectorsDebug, the vectors as colours in place of the image
    void debug(FSFrameHookContext& ctx)
    {
        static LLCachedControl<bool> show(gSavedSettings, "FSRenderMotionVectorsDebug", false);
        if (!show)
        {
            fsDeleteTarget(sDebugTarget);
            return;
        }
        LLRenderTarget* motion = FSMotionVectors::current();
        if (!motion || !ctx.mTarget || !*ctx.mTarget || !ensure(sDebug, "fsMotionVectorsDebugC.glsl", "the debug view"))
        {
            return;
        }
        const U32 width = motion->getWidth();
        const U32 height = motion->getHeight();
        if (fsEnsureTarget(sDebugTarget, width, height, GL_RGBA8) == FSTargetResult::Failed)
        {
            return;
        }
        static LLCachedControl<F32> scale(gSavedSettings, "FSRenderMotionVectorsDebugScale", 50.f);

        FSComputePass pass(sDebug.mProgram);
        pass.texture(UNIT_INPUT, motion->getTexture());
        glUniform1i(sDebug.mLocInput, (GLint)UNIT_INPUT);
        glUniform2i(sDebug.mLocSize, (GLint)width, (GLint)height);
        glUniform1f(sDebug.mLocScale, (F32)scale);
        pass.image(0, sDebugTarget->getTexture(), GL_WRITE_ONLY, GL_RGBA8);
        pass.dispatch2D(width, height, GROUP, GROUP);
        pass.end(FSGPU::IMAGE_WRITE, MOTION_READERS); // as before: the copy below reads it as a framebuffer

        LLRenderTarget& dst = **ctx.mTarget;
        dst.copyContents(*sDebugTarget, 0, 0, width, height, 0, 0, dst.getWidth(), dst.getHeight(), GL_COLOR_BUFFER_BIT, GL_NEAREST);
        ctx.swap();
    }

    LLTrace::BlockTimerStatHandle FTM_FS_MOTION_VECTORS("FS Motion Vectors");
    LLTrace::BlockTimerStatHandle FTM_FS_MOTION_VECTORS_DEBUG("FS Motion Vectors Debug");
    LLTrace::BlockTimerStatHandle FTM_FS_MOTION_VECTORS_WATER("FS Motion Vectors Water");
    bool debug_active()
    {
        static LLCachedControl<bool> show(gSavedSettings, "FSRenderMotionVectorsDebug", false);
        return show || sDebugTarget;    // once more after it is turned off, to free its target
    }
    bool make_active()
    {
        return FSMotionVectors::enabled() || sTarget || sMotion.mProgram;  // once more after it is turned off, to free
    }
    FSFrameHooks::Registration sMake(FSFramePoint::AfterGBuffer, 0, "FS Motion Vectors", FTM_FS_MOTION_VECTORS, &make, &make_active,
                                     { FSFrameHooks::reads(FSFrameResource::DEPTH, FSGPU::SAMPLED_READ),
                                       FSFrameHooks::writes(FSFrameResource::MOTION, FSGPU::IMAGE_WRITE) });
    bool water_active()
    {
        return sTarget != nullptr;
    }
    FSFrameHooks::Registration sWaterPass(FSFramePoint::BeforeForward, 0, "FS Motion Vectors Water", FTM_FS_MOTION_VECTORS_WATER,
                                          &water, &water_active,
                                          { FSFrameHooks::reads(FSFrameResource::DEPTH, FSGPU::SAMPLED_READ),
                                            FSFrameHooks::readsWrites(FSFrameResource::MOTION, FSGPU::IMAGE_READ, FSGPU::IMAGE_WRITE) });
    // after FSR's upscale (PostAfterAntiAlias): FSR would accumulate the colours over frames and hide what the view is for
    FSFrameHooks::Registration sDebugView(FSFramePoint::PostAfterFinishing, 3000, "FS Motion Vectors Debug",
                                          FTM_FS_MOTION_VECTORS_DEBUG, &debug, &debug_active,
                                          { FSFrameHooks::reads(FSFrameResource::MOTION, FSGPU::SAMPLED_READ),
                                            FSFrameHooks::readsWrites(FSFrameResource::DEBUG_VIEW, FSGPU::PIXEL_TRANSFER, FSGPU::IMAGE_WRITE),
                                            FSFrameHooks::writes(FSFrameResource::POST_TARGET, FSGPU::PIXEL_TRANSFER) });
    FSRenderLifecycle::Registration sLifecycle("FSMotionVectors", &unload_programs, &release_gl);
}

namespace FSMotionVectors
{
    bool enabled()
    {
        // FSR can't upscale without them, so it always gets them. Otherwise FSRenderMotionVectors only allows them:
        // TAA is the one other pass that needs them (the SSR/caustics temporal filter and the SSGI history fall back
        // to the camera's motion), so without TAA they cost a compute pass and an object pass every frame for
        // nothing. The debug view is the exception, so the vectors can still be looked at.
        // The settings are read rather than FSTAA::frameActive(): that goes false for a snapshot frame, and turning
        // the vectors off for one frame frees their target and programs only to make them again the next.
        static LLCachedControl<bool> on(gSavedSettings, "FSRenderMotionVectors", false);
        static LLCachedControl<bool> taa(gSavedSettings, "FSRenderTAA", false);
        static LLCachedControl<bool> debug(gSavedSettings, "FSRenderMotionVectorsDebug", false);
        static LLCachedControl<bool> has_hdr(gSavedSettings, "RenderHDREnabled", true);
        const bool taa_runs = taa && has_hdr && LLPipeline::sRenderDeferred;  // TAA's own needs (FSTAA::beginFrame)
        return FSFSR::wanted() || (on && (taa_runs || debug));
    }

    LLRenderTarget* current()
    {
        return (sTarget && sMadeFrame != 0 && sMadeFrame == FSFrameData::get().mFrame) ? sTarget : nullptr;
    }

    const Matrices& matrices()
    {
        return sMatrices;
    }
}
