/**
 * @file fsrendertarget.cpp
 * @brief Firestorm additions to LLRenderTarget, see fsrendertarget.h.
 *
 * $LicenseInfo:firstyear=2026&license=fsviewerlgpl$
 * Phoenix Firestorm Viewer Source Code
 * Copyright (C) 2010, Linden Research, Inc.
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

#include "linden_common.h"

#include "fsrendertarget.h"

#include "llrendertarget.h"
#include "llrender.h"
#include "llgl.h"
#include "llimagegl.h" // LLImageGL::setManualImage (depth storage)
#include "fsglstream.h"

#include <atomic>
#include <chrono>

void check_framebuffer_status(); // llrendertarget.cpp

// FSRenderThread: glGetError makes the main thread wait for the render thread to work
// through everything queued, once per attachment (impostors as avatars switch, resizes, dynamic
// resolution). While it records, the check runs on the render thread in stream order and only logs.
// Once one such check has found a failure, video memory is short and more are likely: for the next 30 s
// the check waits for its answer, so the callers see the failure and take their fallbacks. Each failure
// found starts the 30 s again; after that the checks go back to the render thread (they stayed synchronous
// for the rest of the session, a wait for every impostor and resolution change).
// A failure found after the fact marks its target (LLRenderTarget::mFSAllocFailed): isComplete()
// is false from then on and allocate() makes it again, instead of the owner drawing into and
// sampling a texture without storage.
static std::atomic<S64> sFSAllocFailedAtMs{ 0 }; // steady clock, 0 for never
static constexpr S64 FS_ALLOC_FAILED_SYNC_MS = 30000;

static S64 fs_alloc_now_ms()
{
    return (S64)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count() + 1;
}

static bool fs_alloc_failed_recently()
{
    const S64 at = sFSAllocFailedAtMs.load(std::memory_order_relaxed);
    return at != 0 && fs_alloc_now_ms() - at < FS_ALLOC_FAILED_SYNC_MS;
}

// What the render thread checks: the target's flag (shared, so it outlives the target) and which buffer
struct FSAllocCheck
{
    std::shared_ptr<std::atomic<bool>> mFailed;
    bool mDepth;
};

// Render thread, in stream order. Owns and frees the check.
static void fs_check_alloc_error(U64 value)
{
    FSAllocCheck* check = reinterpret_cast<FSAllocCheck*>(value);
    if (glGetError() != GL_NO_ERROR)
    {
        LL_WARNS() << (check->mDepth ? "Unable to allocate depth buffer for render target."
                                     : "Could not allocate color buffer for render target.")
                   << " Found after the fact (render thread): that target is incomplete until it is allocated again;"
                   << " later allocations are checked at once." << LL_ENDL;
        if (check->mFailed)
        {
            check->mFailed->store(true, std::memory_order_release);
        }
        sFSAllocFailedAtMs.store(fs_alloc_now_ms(), std::memory_order_relaxed);
    }
    delete check;
}

// True when the allocation just made failed (while recording, false until a failure has been seen
// once; a failure found later sets flag)
bool fs_alloc_failed(bool depth, const std::shared_ptr<std::atomic<bool>>& flag)
{
    if (FSGLStream::isRecording() && !fs_alloc_failed_recently())
    {
        FSGLStream::recordCall(&fs_check_alloc_error, reinterpret_cast<U64>(new FSAllocCheck{ flag, depth }));
        return false;
    }
    const bool failed = glGetError() != GL_NO_ERROR;
    if (failed)
    {
        sFSAllocFailedAtMs.store(fs_alloc_now_ms(), std::memory_order_relaxed);
    }
    return failed;
}

// This allocation's flag, made with its first buffer
const std::shared_ptr<std::atomic<bool>>& LLRenderTarget::fsAllocFlag()
{
    if (!mFSAllocFailed)
    {
        mFSAllocFailed = std::make_shared<std::atomic<bool>>(false);
    }
    return mFSAllocFailed;
}

// GCP: screen-space reflections
void LLRenderTarget::bindDepthMipLevel(S32 level)
{
    llassert(mFBO);
    llassert(mDepth);
    llassert(level < (S32)mMipLevels);

    glBindFramebuffer(GL_FRAMEBUFFER, mFBO);
    sCurFBO = mFBO;
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT,
        LLTexUnit::getInternalType(mUsage), mDepth, level);
    glDrawBuffer(GL_NONE);

    S32 w = llmax(1, (S32)(mResX >> level));
    S32 h = llmax(1, (S32)(mResY >> level));
    glViewport(0, 0, w, h);
}

void LLRenderTarget::resetDepthMipLevel()
{
    llassert(mFBO);
    llassert(mDepth);

    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT,
        LLTexUnit::getInternalType(mUsage), mDepth, 0);
    glViewport(0, 0, mResX, mResY);

    GLenum drawbuffers[] = {GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1,
                            GL_COLOR_ATTACHMENT2, GL_COLOR_ATTACHMENT3};
    glDrawBuffers((GLsizei)mTex.size(), drawbuffers);
}

void LLRenderTarget::bindColorMipLevel(S32 level, U32 attachment)
{
    llassert(mFBO);
    llassert(attachment < mTex.size());
    llassert(level < (S32)mMipLevels);

    glBindFramebuffer(GL_FRAMEBUFFER, mFBO);
    sCurFBO = mFBO;
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0 + attachment,
        LLTexUnit::getInternalType(mUsage), mTex[attachment], level);

    S32 w = llmax(1, (S32)(mResX >> level));
    S32 h = llmax(1, (S32)(mResY >> level));
    glViewport(0, 0, w, h);
}

void LLRenderTarget::resetColorMipLevel(U32 attachment)
{
    llassert(mFBO);
    llassert(attachment < mTex.size());

    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0 + attachment,
        LLTexUnit::getInternalType(mUsage), mTex[attachment], 0);
    glViewport(0, 0, mResX, mResY);
}

// GCP: screen-space reflections
void LLRenderTarget::blitDepthFrom(LLRenderTarget& source)
{
    llassert(mFBO);
    llassert(source.mFBO);
    llassert(mDepth);       // this target must own its depth buffer
    llassert(source.mDepth); // source must have depth

    glBindFramebuffer(GL_READ_FRAMEBUFFER, source.mFBO);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, mFBO);
    glBlitFramebuffer(0, 0, source.mResX, source.mResY,
                      0, 0, mResX, mResY,
                      GL_DEPTH_BUFFER_BIT, GL_NEAREST);
    glBindFramebuffer(GL_FRAMEBUFFER, sCurFBO);
}

// copyContents and copyContentsToFramebuffer (fe85b9f7a70)
void LLRenderTarget::copyContents(LLRenderTarget& source, S32 srcX0, S32 srcY0, S32 srcX1, S32 srcY1, S32 dstX0, S32 dstY0, S32 dstX1,
                                  S32 dstY1, U32 mask, U32 filter)
{
    // Tracy only, too frequent for FSRenderGPUTimings
    //LL_PROFILE_GPU_ZONE("LLRenderTarget::copyContents");
    LL_PROFILE_GPU_ZONE_FINE("LLRenderTarget::copyContents");

    GLboolean write_depth = mask & GL_DEPTH_BUFFER_BIT ? GL_TRUE : GL_FALSE;

    LLGLDepthTest depth(write_depth, write_depth);

    gGL.flush();
    if (!source.mFBO || !mFBO)
    {
        LL_WARNS() << "Cannot copy framebuffer contents for non FBO render targets." << LL_ENDL;
        return;
    }

    // Firestorm's render targets all allocate depth as
    // GL_DEPTH_COMPONENT24, so the newer Alchemy depth/stencil mismatch
    // fallback is unnecessary here.
    // FSRenderReverseZ: or all as GL_DEPTH_COMPONENT32F, but the shadow maps and their
    // caches, which only copy among themselves. A depth blit needs both formats alike.
    glBindFramebuffer(GL_READ_FRAMEBUFFER, source.mFBO);
    stop_glerror();
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, mFBO);
    stop_glerror();
    check_framebuffer_status();
    stop_glerror();
    glBlitFramebuffer(srcX0, srcY0, srcX1, srcY1,
        dstX0, dstY0, dstX1, dstY1, mask, filter);
    stop_glerror();
    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    stop_glerror();
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
    stop_glerror();
    glBindFramebuffer(GL_FRAMEBUFFER, sCurFBO);
    stop_glerror();
}

// static
void LLRenderTarget::copyContentsToFramebuffer(LLRenderTarget& source, S32 srcX0, S32 srcY0, S32 srcX1, S32 srcY1, S32 dstX0, S32 dstY0,
                                               S32 dstX1, S32 dstY1, U32 mask, U32 filter)
{
    if (!source.mFBO)
    {
        LL_WARNS() << "Cannot copy framebuffer contents for non FBO render targets." << LL_ENDL;
        return;
    }

    {
        // Tracy only, too frequent for FSRenderGPUTimings
        //LL_PROFILE_GPU_ZONE("copyContentsToFramebuffer");
        LL_PROFILE_GPU_ZONE_FINE("copyContentsToFramebuffer");
        GLboolean write_depth = mask & GL_DEPTH_BUFFER_BIT ? GL_TRUE : GL_FALSE;

        LLGLDepthTest depth(write_depth, write_depth);

        glBindFramebuffer(GL_READ_FRAMEBUFFER, source.mFBO);
        stop_glerror();
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
        stop_glerror();
        check_framebuffer_status();
        stop_glerror();
        glBlitFramebuffer(srcX0, srcY0, srcX1, srcY1, dstX0, dstY0, dstX1, dstY1, mask, filter);
        stop_glerror();
        glBindFramebuffer(GL_FRAMEBUFFER, sCurFBO);
        stop_glerror();
    }
}

// swapFBORefs for targets with a depth texture: the depth is attached to the framebuffer, so it moves
// with it. Checked rather than asserted, so a caller can fall back to copying when the two don't match.
bool LLRenderTarget::fsSwapWithDepth(LLRenderTarget& other)
{
    if (!mFBO || !other.mFBO || !mDepth || !other.mDepth ||
        sCurFBO == mFBO || sCurFBO == other.mFBO || isBoundInStack() || other.isBoundInStack() ||
        mResX != other.mResX || mResY != other.mResY || mInternalFormat != other.mInternalFormat ||
        mTex.size() != other.mTex.size() || mUseDepth != other.mUseDepth || mFSDepthFormat != other.mFSDepthFormat ||
        mGenerateMipMaps != other.mGenerateMipMaps || mMipLevels != other.mMipLevels || mUsage != other.mUsage)
    {
        return false;
    }
    std::swap(mFBO, other.mFBO);
    std::swap(mTex, other.mTex);
    std::swap(mDepth, other.mDepth);
    std::swap(mFSAllocFailed, other.mFSAllocFailed);
    return true;
}

// LLRenderTarget::resize(): the depth texture again at the new size
void LLRenderTarget::fsResizeDepth(U32 internal_type, S32 pix_diff)
{
    // FSRenderReverseZ: the format it was made with
    const U32 depth_format = mFSDepthFormat ? mFSDepthFormat : (U32)GL_DEPTH_COMPONENT24;
    const U32 depth_type = depth_format == GL_DEPTH_COMPONENT32F ? GL_FLOAT : GL_UNSIGNED_INT;

    // GCP: a depth mip chain for the screen-space reflections' Hi-Z pyramid
    //LLImageGL::setManualImage(internal_type, 0, depth_format, mResX, mResY, GL_DEPTH_COMPONENT, depth_type, NULL, false);
    if (mGenerateMipMaps != LLTexUnit::TMG_NONE && mMipLevels > 1)
    {
        // Recalculate mip levels for new resolution
        mMipLevels = 1 + (U32)floor(log10((float)llmax(mResX, mResY)) / log10(2.0));

        for (U32 level = 0; level < mMipLevels; level++)
        {
            U32 w = llmax(1U, mResX >> level);
            U32 h = llmax(1U, mResY >> level);
            glTexImage2D(internal_type, level, depth_format, w, h, 0,
                         GL_DEPTH_COMPONENT, depth_type, NULL);
        }
        glTexParameteri(internal_type, GL_TEXTURE_MAX_LEVEL, mMipLevels - 1);

        sBytesAllocated += (S32)(pix_diff * 4 * 1.33f);
    }
    else
    {
        LLImageGL::setManualImage(internal_type, 0, depth_format, mResX, mResY, GL_DEPTH_COMPONENT, depth_type, NULL, false);
        sBytesAllocated += pix_diff * 4;
    }
}

// LLRenderTarget::allocateDepth(): the depth texture's storage, after the name is made and bound
void LLRenderTarget::fsAllocateDepthStorage(U32 internal_type)
{
    // FSRenderReverseZ: float depth under reverse-Z (where its precision is spread evenly
    // in distance), 24 bit fixed point otherwise and for the shadow maps
    mFSDepthFormat = (U32)FSReverseZ::depthFormat();
    const U32 depth_type = mFSDepthFormat == GL_DEPTH_COMPONENT32F ? GL_FLOAT : GL_UNSIGNED_INT;
    //LLImageGL::setManualImage(internal_type, 0, mFSDepthFormat, mResX, mResY, GL_DEPTH_COMPONENT, depth_type, NULL, false);
    // GCP: a depth mip chain for the screen-space reflections' Hi-Z pyramid
    if (mGenerateMipMaps != LLTexUnit::TMG_NONE && mMipLevels > 1)
    {
        // Allocate depth mip chain for Hi-Z pyramid generation.
        for (U32 level = 0; level < mMipLevels; level++)
        {
            U32 w = llmax(1U, mResX >> level);
            U32 h = llmax(1U, mResY >> level);
            glTexImage2D(internal_type, level, mFSDepthFormat, w, h, 0,
                         GL_DEPTH_COMPONENT, depth_type, NULL);
        }
        glTexParameteri(internal_type, GL_TEXTURE_MAX_LEVEL, mMipLevels - 1);

        // ~33% extra for mip chain
        sBytesAllocated += (U32)(mResX * mResY * 4 * 1.33f);
    }
    else
    {
        LLImageGL::setManualImage(internal_type, 0, mFSDepthFormat, mResX, mResY, GL_DEPTH_COMPONENT, depth_type, NULL, false);
        sBytesAllocated += mResX * mResY * 4;
    }

    gGL.getTexUnit(0)->setTextureFilteringOption(LLTexUnit::TFO_POINT);
}

// LLRenderTarget::release(): the depth texture's bytes, as allocateDepth() and resize() counted them
void LLRenderTarget::fsReleaseDepthBytes()
{
    // GCP: a depth mip chain was counted at 1.33x (allocateDepth, resize)
    if (mGenerateMipMaps != LLTexUnit::TMG_NONE && mMipLevels > 1)
    {
        sBytesAllocated -= (U32)(mResX * mResY * 4 * 1.33f);
    }
    else
    {
        sBytesAllocated -= mResX * mResY * 4;
    }
}
