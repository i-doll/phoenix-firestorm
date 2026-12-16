/**
 * @file fsrendertargetmembers.h
 * @brief The fork's LLRenderTarget members, kept out of llrendertarget.h. That header includes this file once, as the last
 * thing in the LLRenderTarget class body, just before its closing brace. No include guard: it is only ever
 * included there, inside the class, so it must not be included anywhere else.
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

// Included inside class LLRenderTarget (llrendertarget.h), once, at the end of the class body: no include guard.

public:
    // GCP: screen-space reflections
    //blit depth from source render target into this target's depth buffer
    //supports different resolutions (nearest-filter downsample/upsample)
    //this target must have its own depth buffer allocated
    void blitDepthFrom(LLRenderTarget& source);

    U32 getFSDepthFormat() const { return mFSDepthFormat; } // mDepth's internal format, 0 without one
    // Colour attachment index's internal format as allocated (unsized GL_RGBA as given), 0 without one
    U32 getFSInternalFormat(U32 index) const { return index < mInternalFormat.size() ? mInternalFormat[index] : 0; }
    // GCP: screen-space reflections
    U32 getMipLevels() const { return mMipLevels; }
    // Whether flush() regenerates the colour mips (TMG_AUTO), for a target whose mips are filled another way
    // on some frames. The mip storage is only made by a generation, so it must have run once for this allocation.
    void setGenerateMipMaps(LLTexUnit::eTextureMipGeneration mode) { mGenerateMipMaps = mode; }

    // Rebind FBO depth attachment at a specific mip level and set viewport.
    // Used for Hi-Z pyramid generation. Caller must call resetDepthMipLevel() when done.
    void bindDepthMipLevel(S32 level);

    // Restore FBO depth attachment to mip level 0 and full viewport.
    void resetDepthMipLevel();

    // Rebind FBO color attachment at a specific mip level and set viewport.
    // Used for per-mip SSR filter. Caller must call resetColorMipLevel() when done.
    void bindColorMipLevel(S32 level, U32 attachment = 0);

    // Restore FBO color attachment to mip level 0 and full viewport.
    void resetColorMipLevel(U32 attachment = 0);

    // copyContents and copyContentsToFramebuffer (fe85b9f7a70)
    void copyContents(LLRenderTarget& source, S32 srcX0, S32 srcY0, S32 srcX1, S32 srcY1, S32 dstX0, S32 dstY0, S32 dstX1, S32 dstY1,
                      U32 mask, U32 filter);

    static void copyContentsToFramebuffer(LLRenderTarget& source, S32 srcX0, S32 srcY0, S32 srcX1, S32 srcY1, S32 dstX0, S32 dstY0,
                                          S32 dstX1, S32 dstY1, U32 mask, U32 filter);

    // The same with the depth texture too, for two unbound targets allocated alike (size, formats, mip
    // levels). False, and nothing swapped, when they differ or either is bound.
    bool fsSwapWithDepth(LLRenderTarget& other);

protected:
    U32 mFSDepthFormat = 0; // FSRenderReverseZ: mDepth's internal format (float or 24 bit)
    // FSRenderThread: set on the render thread when the check of this allocation, made
    // there after the fact, finds it failed; isComplete() is then false and allocate() makes it
    // again. Shared with the queued check, so the check may run after the target is gone. Replaced
    // with each allocation (release() drops it), so a late check can't mark a newer one.
    std::shared_ptr<std::atomic<bool>> mFSAllocFailed;
    const std::shared_ptr<std::atomic<bool>>& fsAllocFlag();
    bool fsAllocFailed() const { return mFSAllocFailed && mFSAllocFailed->load(std::memory_order_acquire); }
    // FSRenderReverseZ, GCP (fsrendertarget.cpp): the depth texture's format and Hi-Z mip chain, for resize(),
    // allocateDepth() and release()
    void fsResizeDepth(U32 internal_type, S32 pix_diff);
    void fsAllocateDepthStorage(U32 internal_type);
    void fsReleaseDepthBytes();
