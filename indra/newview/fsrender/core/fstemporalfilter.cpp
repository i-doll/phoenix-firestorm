/**
 * @file fstemporalfilter.cpp
 * @brief FSTemporalFilter: a screen-space effect blended with its own reprojected history.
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

#include "fsrender/core/fstemporalfilter.h"

#include "fsrender/core/fsdrawutil.h"
#include "fsrender/core/fsframedata.h"
#include "fsrender/gbuffer/fsmotionvectors.h"
#include "fstaajitter.h"

#include "llglslshader.h"
#include "llglstates.h"
#include "llrender.h"
#include "llviewercontrol.h"
#include "llviewershadermgr.h"
#include "pipeline.h"

#include "glm/gtc/type_ptr.hpp"

extern bool gCubeSnapshot;

namespace
{
    LLGLSLShader sProgram;
    bool sTried = false;

    const LLStaticHashedString sCurrent("fs_tf_current");
    const LLStaticHashedString sHistory("fs_tf_history");
    const LLStaticHashedString sHistoryZ("fs_tf_history_z");
    const LLStaticHashedString sMotion("fs_tf_motion");
    const LLStaticHashedString sUseMotion("fs_tf_use_motion");
    const LLStaticHashedString sEyeToPrevClip("fs_tf_eye_to_prev_clip");
    const LLStaticHashedString sWeight("fs_tf_weight");
    const LLStaticHashedString sClamp("fs_tf_clamp");

    bool ensure_program()
    {
        if (sTried)
        {
            return sProgram.isComplete();
        }
        sTried = true;
        sProgram.mName = "FS Temporal Filter";
        sProgram.mFeatures.isDeferred = true;
        sProgram.mFeatures.hasSrgb = true;
        sProgram.mShaderFiles.clear();
        sProgram.clearPermutations();
        sProgram.mShaderFiles.push_back(std::make_pair("deferred/postDeferredNoTCV.glsl", GL_VERTEX_SHADER));
        sProgram.mShaderFiles.push_back(std::make_pair("deferred/fsTemporalFilterF.glsl", GL_FRAGMENT_SHADER));
        sProgram.mShaderLevel = LLViewerShaderMgr::instance()->getShaderLevel(LLViewerShaderMgr::SHADER_DEFERRED);
        if (!sProgram.createShader())
        {
            LL_WARNS("ShaderLoading") << "FS Temporal Filter failed to build: the effects stay unfiltered" << LL_ENDL;
            sProgram.unload();
            return false;
        }
        return true;
    }
}

bool FSTemporalFilter::enabled()
{
    static LLCachedControl<bool> on(gSavedSettings, "FSRenderTemporalFilter", true);
    return on;
}

void FSTemporalFilter::unloadProgram()
{
    sProgram.unload();
    sTried = false;
}

void FSTemporalFilter::release()
{
    mHistory[0].release();
    mHistory[1].release();
    mWidth = mHeight = mFormat = 0;
    mFrame = 0;
}

U32 FSTemporalFilter::texture() const
{
    return mHistory[mIndex].isComplete() ? mHistory[mIndex].getTexture() : 0;
}

bool FSTemporalFilter::apply(LLPipeline& pipe, U32 current, U32 width, U32 height, U32 format, F32 weight, F32 clamp,
                             U32 flags)
{
    // FSRenderTemporalFilter off: the history targets go (they stayed allocated until the next buffer release)
    if (!enabled())
    {
        release();
        return false;
    }
    if (!current || !width || !height || !enabled() || gCubeSnapshot || !FSFrameData::isScenePass() || !ensure_program())
    {
        return false;
    }
    const FSFrameData& frame = FSFrameData::get();
    if (!frame.mActive)
    {
        return false;
    }
    // (re)allocate at the effect's size and format: the history starts over
    bool fresh = false;
    if (width != mWidth || height != mHeight || format != mFormat || !mHistory[0].isComplete() || !mHistory[1].isComplete())
    {
        release();
        for (LLRenderTarget& t : mHistory)
        {
            if (!t.allocate(width, height, format, false) || !t.addColorAttachment(GL_R32F))
            {
                release();
                return false;
            }
        }
        mWidth = width;
        mHeight = height;
        mFormat = format;
        fresh = true;
    }
    // history from the frame just before, of the same place
    const bool have_history = !fresh && mFrame != 0 && mFrame + 1 == frame.mFrame && frame.mHistoryValid && frame.mHasPrevCamera;
    const U32 read = mIndex;
    const U32 write = 1 - mIndex;

    LL_PROFILE_GPU_ZONE("fs temporal filter");
    LLGLDepthTest depth(GL_FALSE, GL_FALSE);
    LLGLDisable blend(GL_BLEND);
    // The scene's matrices stay loaded: inv_proj (set at the draw's matrix sync) must be the projection the depth was
    // drawn with, jittered when the caller runs inside a jitter scope. The screen triangle itself uses no matrices.

    mHistory[write].bindTarget();
    pipe.bindDeferredShader(sProgram);  // the depth and inv_proj for the positions
    const S32 limit = llmin(gGLManager.mNumTextureImageUnits, (S32)LL_NUM_TEXTURE_LAYERS);
    const S32 unit = sProgram.mActiveTextureChannels;
    bool ok = unit + 4 <= limit;
    LLRenderTarget* motion = FSMotionVectors::current();
    if (ok)
    {
        gGL.getTexUnit(unit)->bindManual(LLTexUnit::TT_TEXTURE, current);
        gGL.getTexUnit(unit + 1)->bindManual(LLTexUnit::TT_TEXTURE, mHistory[read].getTexture(0));
        gGL.getTexUnit(unit + 1)->setTextureFilteringOption(LLTexUnit::TFO_BILINEAR);
        gGL.getTexUnit(unit + 2)->bindManual(LLTexUnit::TT_TEXTURE, mHistory[read].getTexture(1));
        gGL.getTexUnit(unit + 2)->setTextureFilteringOption(LLTexUnit::TFO_POINT);
        gGL.getTexUnit(unit + 3)->bindManual(LLTexUnit::TT_TEXTURE, motion ? motion->getTexture() : mHistory[read].getTexture(1));
        sProgram.uniform1i(sCurrent, unit);
        sProgram.uniform1i(sHistory, unit + 1);
        sProgram.uniform1i(sHistoryZ, unit + 2);
        sProgram.uniform1i(sMotion, unit + 3);
        sProgram.uniform1i(sUseMotion, motion ? 1 : 0);
        const glm::mat4 to_prev = glm::mat4(frame.eyeToPrevClip());
        sProgram.uniformMatrix4fv(sEyeToPrevClip, 1, GL_FALSE, glm::value_ptr(to_prev));
        sProgram.uniform1f(sWeight, have_history ? llclamp(weight, 0.f, 0.98f) : 0.f);
        sProgram.uniform1f(sClamp, llclamp(clamp, 0.f, 4.f));
        // the history was written in last frame's jittered pixel grid: a point the plain projection puts at uv sits there
        // at uv plus half last frame's jitter (NDC); 0 without one
        static const LLStaticHashedString s_prev_jitter("fs_tf_prev_jitter");
        sProgram.uniform2f(s_prev_jitter, frame.mPrevJitterX * 0.5f, frame.mPrevJitterY * 0.5f);
        // this frame's, for the motion vectors' path (the depth here is jittered, the motion vectors are not)
        static const LLStaticHashedString s_cur_jitter("fs_tf_cur_jitter");
        const bool jittered = FSTAAJitter::active();
        sProgram.uniform2f(s_cur_jitter, jittered ? frame.mJitterX * 0.5f : 0.f, jittered ? frame.mJitterY * 0.5f : 0.f);
        static const LLStaticHashedString s_mode("fs_tf_mode");
        sProgram.uniform1i(s_mode, (S32)flags);
        fsDrawScreenTriangle(pipe.mScreenTriangleVB);
        for (S32 i = 0; i < 4; ++i)
        {
            gGL.getTexUnit(unit + i)->unbind(LLTexUnit::TT_TEXTURE);
        }
    }
    pipe.unbindDeferredShader(sProgram);
    mHistory[write].flush();

    if (!ok)
    {
        return false;
    }
    mIndex = write;
    mFrame = frame.mFrame;
    return true;
}
