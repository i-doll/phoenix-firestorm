/**
 * @file fsimagegl.cpp
 * @brief Firestorm additions to LLImageGL: locked (bindless) textures and their moves, prepared texture
 * thread uploads, retirement of locked names from the delete queue, the decoder's alpha info, asynchronous
 * readbacks and GPU texture compression. Split from llimagegl.cpp (2026-12-11), code moved unchanged. The
 * members are declared in llimagegl.h.
 *
 * $LicenseInfo:firstyear=2026&license=viewerlgpl$
 * Phoenix Firestorm Viewer Source Code
 * Copyright (C) 2026, The Phoenix Firestorm Project, Inc.
 *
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
 * The Phoenix Firestorm Project, Inc., 1831 Oakwood Drive, Fairmont, Minnesota 56031-3225 USA
 * http://www.firestormviewer.org
 * $/LicenseInfo$
 */

#include "linden_common.h"

#include "fsimagegl.h"

#include "llimagegl.h"
#include "fsglretire.h"
#include "fsglstream.h"
#include "fstextureupload.h"

#include "llerror.h"
#include "llgl.h"
#include "llimage.h"
#include "llmath.h"
#include "llrender.h"
#include "llthread.h"

#include <atomic>
#include <memory>
#include <unordered_map>
#include <vector>

extern LL_COMMON_API bool on_main_thread();

//which power of 2 is i?
//assumes i is a power of 2 > 0
U32 wpo2(U32 i);

using namespace LLImageGLMemory;

LLImageGL::fs_texture_unlock_t LLImageGL::sFSTextureUnlock = nullptr; // FSPerfGPUDrivenPBRBindless
LLImageGL::fs_new_texture_t LLImageGL::sFSNewTexture = nullptr; // FSRenderTextureCompress

// FSPerfGPUDrivenPBRBindless: locked (immutable) GL textures, with the image holding each (null
// once the image let go of it, until the name is actually deleted)
namespace
{
    struct FSLocked
    {
        LLImageGL* mOwner;
        // the parameters the texture had when it was locked (it is locked with its options applied)
        S32 mAddressMode;
        S32 mFilterOption;
        bool mHasMipMaps;
    };
    LLMutex sFSLockedMutex;
    std::unordered_map<U32, FSLocked> sFSLocked;
    std::atomic<bool> sFSAnyLocked{ false };
}

//static
void LLImageGL::fsLockTexture(U32 tex_name, LLImageGL* owner)
{
    if (!tex_name)
    {
        return;
    }
    LLMutexLock lock(&sFSLockedMutex);
    FSLocked& entry = sFSLocked[tex_name];
    entry.mOwner = owner;
    entry.mAddressMode = owner ? (S32)owner->mAddressMode : -1;
    entry.mFilterOption = owner ? (S32)owner->mFilterOption : -1;
    entry.mHasMipMaps = owner && owner->mHasMipMaps;
    sFSAnyLocked.store(true, std::memory_order_relaxed);
}

//static
bool LLImageGL::fsIsTextureLocked(U32 tex_name)
{
    if (!tex_name || !sFSAnyLocked.load(std::memory_order_relaxed))
    {
        return false;
    }
    LLMutexLock lock(&sFSLockedMutex);
    return sFSLocked.count(tex_name) != 0;
}

//static
void LLImageGL::fsReleaseLock(U32 tex_name)
{
    if (!tex_name || !sFSAnyLocked.load(std::memory_order_relaxed))
    {
        return;
    }
    LLMutexLock lock(&sFSLockedMutex);
    sFSLocked.erase(tex_name);
    sFSAnyLocked.store(!sFSLocked.empty(), std::memory_order_relaxed);
}

namespace
{
    // The format setManualImage gives a one or two channel texture in a core profile (red or red/green with a
    // swizzle, or expanded to RGB(A) before GL 3.3), so a texture made outside it matches one made through it:
    // glCopyImageSubData needs the same format, and the swizzle is texture state a fresh texture doesn't have.
    void fs_stored_format(S32& intformat, U32& pixformat, U32 pixtype, const GLint*& swizzle)
    {
        static const GLint alpha_mask[] = { GL_ZERO, GL_ZERO, GL_ZERO, GL_RED };
        static const GLint luminance_mask[] = { GL_RED, GL_RED, GL_RED, GL_ONE };
        static const GLint luminance_alpha_mask[] = { GL_RED, GL_RED, GL_RED, GL_GREEN };
        swizzle = nullptr;
        if (!LLRender::sGLCoreProfile)
        {
            return;
        }
        if (gGLManager.mGLVersion >= CONVERSION_SCRATCH_BUFFER_GL_VERSION)
        {
            if (pixformat == GL_ALPHA)
            {
                swizzle = alpha_mask;
                pixformat = GL_RED;
                intformat = GL_R8;
            }
            else if (pixformat == GL_LUMINANCE)
            {
                swizzle = luminance_mask;
                pixformat = GL_RED;
                intformat = GL_R8;
            }
            else if (pixformat == GL_LUMINANCE_ALPHA)
            {
                swizzle = luminance_alpha_mask;
                pixformat = GL_RG;
                intformat = GL_RG8;
            }
        }
        else if (pixtype == GL_UNSIGNED_BYTE)
        {
            if (pixformat == GL_ALPHA || pixformat == GL_LUMINANCE_ALPHA)
            {
                pixformat = GL_RGBA;
                intformat = GL_RGBA8;
            }
            else if (pixformat == GL_LUMINANCE)
            {
                pixformat = GL_RGBA;
                intformat = GL_RGB8;
            }
        }
    }
}

//static
bool LLImageGL::fsMakeNameWritable(U32 tex_name, S32 bind_unit, S32 address_mode, S32 filter_option, bool has_mips)
{
    if (!tex_name || !sFSAnyLocked.load(std::memory_order_relaxed))
    {
        return false;
    }
    LLImageGL* owner = nullptr;
    {
        LLMutexLock lock(&sFSLockedMutex);
        auto it = sFSLocked.find(tex_name);
        if (it == sFSLocked.end())
        {
            return false;
        }
        const FSLocked& entry = it->second;
        // The same value again (terrain sets its wrap mode every frame, binds reapply options) changes nothing
        if ((address_mode < 0 || address_mode == entry.mAddressMode) &&
            (filter_option < 0 || (filter_option == entry.mFilterOption && has_mips == entry.mHasMipMaps)))
        {
            return true;
        }
        owner = entry.mOwner;
    }
    if (owner && owner->getTexName() == tex_name && owner->fsMakeWritable(true, bind_unit))
    {
        return false;
    }
    LL_WARNS_ONCE("Rendering") << "FSPerfGPUDrivenPBRBindless: a locked texture without its image is being changed" << LL_ENDL;
    return true; // it can't take the change
}

bool LLImageGL::fsMakeWritable(bool copy_contents, S32 bind_unit)
{
    if (!mTexName || !fsIsTextureLocked(mTexName) || !on_main_thread())
    {
        return false;
    }
    // Only moved when its levels can come along (below: GPU-compressed, or an uncompressed 2D texture). Any
    // other (natively compressed, a cube map) got a fresh name with no storage in its place and drew as incomplete;
    // refused, the change it was moved for doesn't apply but the image stays.
    if (copy_contents)
    {
        const bool copyable = mCurrentDiscardLevel >= 0 && mTarget == GL_TEXTURE_2D &&
            ((mFSCompressedFormat && mFSCompressedLevels > 0) || !isCompressed());
        if (!copyable)
        {
            return false;
        }
    }
    return fsMoveStorage(copy_contents, bind_unit, true);
}

bool LLImageGL::fsRelocate()
{
    // As fsMakeWritable's copy, for any texture with storage it can copy: a GPU-compressed one, or an uncompressed 2D one.
    // Not while the texture thread uploads a new level for it: its size is the new one already, mTexName the old texture.
    if (!mTexName || !on_main_thread() || !mGLTextureCreated || mCurrentDiscardLevel < 0 || mTarget != GL_TEXTURE_2D ||
        mFSThreadUploads.load(std::memory_order_acquire) ||
        !((mFSCompressedFormat && mFSCompressedLevels > 0) || !isCompressed()))
    {
        return false;
    }
    // A texture name without waiting for the render thread (as FSRenderTextureCompress takes its own)
    if (FSGLStream::isRecording() && !FSGLStream::reserveTextures(mTarget, 1))
    {
        return false;
    }
    return fsMoveStorage(true, 0, false);
}

bool LLImageGL::fsMoveStorage(bool copy_contents, S32 bind_unit, bool for_lock)
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;
    const GLuint old_name = mTexName;
    GLuint fresh = 0;
    generateTextures(1, &fresh, mTarget);
    gGL.getTexUnit(0)->bindManual(mBindTarget, fresh);

    const S32 levels = (mHasMipMaps && mCurrentDiscardLevel >= 0) ? llmax(mMaxDiscardLevel - mCurrentDiscardLevel + 1, 1) : 1;
    glTexParameteri(mTarget, GL_TEXTURE_BASE_LEVEL, 0);
    glTexParameteri(mTarget, GL_TEXTURE_MAX_LEVEL, levels - 1);
    // One and two channel textures: the format and swizzle setManualImage gave the locked one
    S32 format_internal = mFormatInternal;
    U32 format_primary = mFormatPrimary;
    const GLint* swizzle = nullptr;
    fs_stored_format(format_internal, format_primary, mFormatType, swizzle);
    if (swizzle)
    {
        glTexParameteriv(mTarget, GL_TEXTURE_SWIZZLE_RGBA, swizzle);
    }

    // FSRenderTextureCompress: a texture encoded on the GPU moves with its blocks
    if (copy_contents && mCurrentDiscardLevel >= 0 && mTarget == GL_TEXTURE_2D && mFSCompressedFormat && mFSCompressedLevels > 0)
    {
        const S32 width = getWidth(mCurrentDiscardLevel);
        const S32 height = getHeight(mCurrentDiscardLevel);
        glTexParameteri(mTarget, GL_TEXTURE_MAX_LEVEL, mFSCompressedLevels - 1);
        for (S32 level = 0; level < mFSCompressedLevels; ++level)
        {
            const S32 w = llmax(width >> level, 1);
            const S32 h = llmax(height >> level, 1);
            glCompressedTexImage2D(mTarget, level, mFSCompressedFormat, w, h, 0, (GLsizei)dataFormatBytes(mFSCompressedFormat, w, h), nullptr);
        }
        for (S32 level = 0; level < mFSCompressedLevels; ++level)
        {
            const S32 w = llmax(width >> level, 1);
            const S32 h = llmax(height >> level, 1);
            glCopyImageSubData(old_name, mTarget, level, 0, 0, 0, fresh, mTarget, level, 0, 0, 0, w, h, 1);
        }
        alloc_tex_image(width, height, mFSCompressedFormat, 1);
        if (mFSCompressedLevels > 1)
        {
            alloc_tex_mips();
        }
    }
    else
    if (copy_contents && mCurrentDiscardLevel >= 0 && mTarget == GL_TEXTURE_2D && !isCompressed())
    {
        // Same storage, then the levels copied on the GPU (in stream order, so after anything that used the
        // old texture before now)
        const S32 width = getWidth(mCurrentDiscardLevel);
        const S32 height = getHeight(mCurrentDiscardLevel);
        // Every level first: glCopyImageSubData fails (GL_INVALID_OPERATION) while a texture is incomplete, which
        // the fresh one is until its last level exists. Allocating and copying level by level lost every level but
        // the last, and those kept whatever the memory held: pieces of other textures.
        for (S32 level = 0; level < levels; ++level)
        {
            glTexImage2D(mTarget, level, format_internal, llmax(width >> level, 1), llmax(height >> level, 1), 0,
                         format_primary, mFormatType, nullptr);
        }
        for (S32 level = 0; level < levels; ++level)
        {
            const S32 w = llmax(width >> level, 1);
            const S32 h = llmax(height >> level, 1);
            glCopyImageSubData(old_name, mTarget, level, 0, 0, 0, fresh, mTarget, level, 0, 0, 0, w, h, 1);
        }
        alloc_tex_image(width, height, mFormatInternal, 1);
        if (levels > 1)
        {
            alloc_tex_mips();
        }
    }

    mTexName = fresh;
    mTexOptionsDirty = true;    // filtering and wrapping go onto the new texture at its next bind
    // No handle for 5 seconds, doubling each time it moves again up to 5 minutes: a partial update copies the
    // levels at every move, so one that keeps changing is copied rarely. A move without a copy (the texture is
    // respecified whole next: scaleDown, setImage) is only a new name, like a fresh upload, which may have a
    // handle right away; holding it back left textures the texture bias rescales without handles for 5 seconds
    // to 5 minutes.
    // fsRelocate (FSVRAMPagingRecovery, for_lock false) moves a texture once, not one that keeps changing, so its
    // handle isn't held back.
    if (!copy_contents)
    {
        mFSCompressedFormat = 0;    // FSRenderTextureCompress: respecified next, uncompressed
        mFSCompressedLevels = 0;
    }
    if (for_lock && copy_contents)
    {
        constexpr F32 NO_BINDLESS_FIRST = 5.f;
        constexpr F32 NO_BINDLESS_MAX = 300.f;
        mFSNoBindlessUntil = sLastFrameTime + llmin(NO_BINDLESS_FIRST * (F32)(1u << llmin((U32)mFSMoves, 6u)), NO_BINDLESS_MAX);
        mFSMoves = (U8)llmin((U32)mFSMoves + 1, 255u);
    }
    else if (for_lock)
    {
        mFSNoBindlessUntil = 0.f;
    }
    // The delete queue holds a name for about a frame only; a locked one (it may have bindless
    // handles the GPU still samples) is then retired behind a GPU fence (FSGLRetire, see updateClass)
    //// The old texture is deleted after the usual delay, as anything recorded before now may still use it
    deleteTextures(1, &old_name);
    if (bind_unit > 0)
    {
        gGL.getTexUnit(bind_unit)->bindManual(mBindTarget, fresh);
    }
    return true;
}

bool LLImageGL::fsCanMoveNow() const
{
    if (!mTexName || !gGLManager.mHasDSA || !FSGLStream::isRecording() || !fsIsTextureLocked(mTexName))
    {
        return true; // no move, or generateTextures takes a name from a pool that doesn't wait
    }
    return FSGLStream::reserveTextures(mTarget, 1);
}

// generateTextures() makes its texture with glCreateTextures under DSA, which the stream serves from a
// pool; an empty pool means a synchronous call that waits for the render thread to replay everything queued
bool LLImageGL::fsCanCommitNow() const
{
    if (!gGLManager.mHasDSA || !FSGLStream::isRecording())
    {
        return true;
    }
    return FSGLStream::reserveTextures(mTarget, 1);
}

// The CPU side of createGLTexture(raw) -> createGLTexture(data) -> setImage() as the texture thread runs it,
// for the common case: an uncompressed 8-bit RGB(A) 2D texture with generated mips or none
bool LLImageGL::fsPrepareUpload(S32 discard_level, const LLImageRaw* imageraw, S32 category, FSPreparedUpload& out)
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;
    fsDropPreparedUpload(out);
    if (gGLManager.mIsDisabled || !FSTextureUpload::canStage() || !imageraw || imageraw->isBufferInvalid() ||
        mTarget != GL_TEXTURE_2D || (sCompressTextures && mAllowCompression))
    {
        return false;
    }
    const S32 components = imageraw->getComponents();
    if (components != 3 && components != 4)
    {
        return false;
    }
    if (mHasExplicitFormat &&
        (mFormatType != GL_UNSIGNED_BYTE || mFormatSwapBytes ||
         !((mFormatPrimary == GL_RGBA && components == 4) || (mFormatPrimary == GL_RGB && components == 3))))
    {
        return false;
    }

    if (discard_level < 0)
    {
        if (mCurrentDiscardLevel < 0)
        {
            return false;
        }
        discard_level = mCurrentDiscardLevel;
    }
    discard_level = llmin(discard_level, MAX_DISCARD_LEVEL);
    const S32 raw_w = imageraw->getWidth();
    const S32 raw_h = imageraw->getHeight();
    if (!setSize(raw_w << discard_level, raw_h << discard_level, components, discard_level))
    {
        return false;
    }
    if (!mHasExplicitFormat)
    {
        mFormatInternal = components == 4 ? GL_RGBA8 : GL_RGB8;
        mFormatPrimary = components == 4 ? GL_RGBA : GL_RGB;
        mFormatType = GL_UNSIGNED_BYTE;
        calcAlphaChannelOffsetAndStride();
    }
    setCategory(category);

    discard_level = llclamp(discard_level, 0, (S32)mMaxDiscardLevel);
    discard_level = llmin(discard_level, MAX_DISCARD_LEVEL);
    const S32 w = getWidth(discard_level);
    const S32 h = getHeight(discard_level);
    const U8* data = imageraw->getData();
    if (w != raw_w || h != raw_h ||
        !FSTextureUpload::stage(data, w, h, mFormatPrimary, mFormatType, out.mStaged))
    {
        return false;
    }

    // setImage's CPU work, with the decoder's analysis when it matches
    mUploadAlphaInfo = imageraw->getAlphaInfo();
    analyzeAlpha(data, w, h);
    fsBuildPickMask(w, h, data, out); // the main thread may be picking with the current mask: swapped at the commit
    mUploadAlphaInfo = nullptr;

    out.mDiscard = discard_level;
    return true;
}

// The GL side of the same, recorded on the main thread into a new texture name
bool LLImageGL::fsCommitPreparedUpload(FSPreparedUpload& prepared)
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;
    if (!prepared.mStaged.mSeq)
    {
        return false;
    }
    if (gGLManager.mIsDisabled || prepared.mDiscard < 0 || !FSTextureUpload::isStaged(prepared.mStaged))
    {
        fsDropPreparedUpload(prepared);
        return false;
    }
    const S32 discard_level = prepared.mDiscard;
    const S32 w = prepared.mStaged.mWidth;
    const S32 h = prepared.mStaged.mHeight;

    // createGLTexture(data), off the main thread case: a new name
    const GLuint old_texname = mTexName;
    GLuint new_texname = 0;
    LLImageGL::generateTextures(1, &new_texname, mTarget);
    if (!new_texname)
    {
        fsDropPreparedUpload(prepared);
        return false;
    }
    gGL.getTexUnit(0)->bind(this, false, false, new_texname);
    glTexParameteri(LLTexUnit::getInternalType(mBindTarget), GL_TEXTURE_BASE_LEVEL, 0);
    glTexParameteri(LLTexUnit::getInternalType(mBindTarget), GL_TEXTURE_MAX_LEVEL, mMaxDiscardLevel - discard_level);
    if (mUseMipMaps)
    {
        mAutoGenMips = true;
    }
    mCurrentDiscardLevel = discard_level;

    // setImage(data, false, new_texname)
    if (mUseMipMaps)
    {
        gGL.getTexUnit(0)->unbind(mBindTarget);
        mHasMipMaps = true;
        mTexOptionsDirty = true;
        setFilteringOption(LLTexUnit::TFO_ANISOTROPIC);
    }
    else
    {
        mHasMipMaps = false;
    }
    gGL.getTexUnit(0)->bind(this, false, false, new_texname);
    if (!FSTextureUpload::texImage2DStaged(prepared.mStaged, mTarget, 0, mFormatInternal))
    {
        // The new texture has no pixels: drop it and keep the current one. The caller then
        // creates the texture the usual way.
        gGL.getTexUnit(0)->unbind(mBindTarget);
        LLImageGL::deleteTextures(1, &new_texname);
        return false;
    }
    alloc_tex_image(w, h, mFormatInternal, 1);
    if (mUseMipMaps)
    {
        mMipLevels = wpo2(llmax(w, h));
        glGenerateMipmap(mTarget);
        alloc_tex_mips();
    }
    else
    {
        mMipLevels = 0;
    }
    mGLTextureCreated = true;

    // the rest of createGLTexture(data)
    gGL.getTexUnit(0)->setHasMipMaps(mHasMipMaps);
    gGL.getTexUnit(0)->setTextureAddressMode(mAddressMode);
    gGL.getTexUnit(0)->setTextureFilteringOption(mFilterOption);
    gGL.getTexUnit(0)->unbind(mBindTarget);

    if (old_texname != 0 && old_texname != new_texname)
    {
        LLImageGL::deleteTextures(1, &old_texname);
    }
    mTexName = new_texname;
    mFSNoBindlessUntil = 0.f; // a fresh texture can have a handle again
    fsNoteNewTexture();       // FSRenderTextureCompress

    // the pick mask that goes with the new pixels
    if (prepared.mPick == FSPreparedUpload::PICK_FREE)
    {
        freePickMask();
    }
    else if (prepared.mPick == FSPreparedUpload::PICK_SET)
    {
        freePickMask();
        mPickMask = new U8[prepared.mPickMask.size()];
        memcpy(mPickMask, prepared.mPickMask.data(), prepared.mPickMask.size());
        mPickMaskWidth = prepared.mPickMaskWidth;
        mPickMaskHeight = prepared.mPickMaskHeight;
    }
    prepared.mPick = FSPreparedUpload::PICK_KEEP;
    prepared.mPickMask.clear();

    mTextureMemory = (S64Bytes)getMipBytes(mCurrentDiscardLevel);
    mLastBindTime = sLastFrameTime;
    prepared.mDiscard = -1;
    return true;
}

// static
void LLImageGL::fsDropPreparedUpload(FSPreparedUpload& prepared)
{
    FSTextureUpload::release(prepared.mStaged);
    prepared.mDiscard = -1;
    prepared.mPick = FSPreparedUpload::PICK_KEEP;
    prepared.mPickMask.clear();
}

// What updatePickMask would make, without touching this image's mask (createPickMask's size and layout)
void LLImageGL::fsBuildPickMask(S32 width, S32 height, const U8* data_in, FSPreparedUpload& out) const
{
    out.mPick = FSPreparedUpload::PICK_KEEP;
    out.mPickMask.clear();
    if (!mNeedsAlphaAndPickMask)
    {
        return;
    }
    if (mFormatType != GL_UNSIGNED_BYTE || (mFormatPrimary != GL_RGBA && mFormatPrimary != GL_SRGB_ALPHA))
    {
        out.mPick = FSPreparedUpload::PICK_FREE;
        return;
    }
    const U32 pick_width = width / 2 + 1;
    const U32 pick_height = height / 2 + 1;
    const U32 size = (pick_width * pick_height + 7) / 8;
    out.mPick = FSPreparedUpload::PICK_SET;
    out.mPickMaskWidth = (U16)(pick_width - 1);
    out.mPickMaskHeight = (U16)(pick_height - 1);

    // built by the decoder with the same layout
    if (const LLImageBase::AlphaInfo* info = getUploadAlphaInfo(data_in, width, height))
    {
        if (info->mComponents == 4 && info->mPickMask.size() == LLImageBase::pickMaskBytes(width, height))
        {
            out.mPickMask.assign(info->mPickMask.data(), info->mPickMask.data() + size);
            return;
        }
    }

    out.mPickMask.assign(size, 0);
    U32 pick_bit = 0;
    for (S32 y = 0; y < height; y += 2)
    {
        for (S32 x = 0; x < width; x += 2)
        {
            if (data_in[(y * width + x) * 4 + 3] > 32)
            {
                out.mPickMask[pick_bit / 8] |= 1 << (pick_bit % 8);
            }
            ++pick_bit;
        }
    }
}

const LLImageBase::AlphaInfo* LLImageGL::getUploadAlphaInfo(const void* data_in, S32 w, S32 h) const
{
    const LLImageBase::AlphaInfo* info = mUploadAlphaInfo;
    if (info && info->mData == data_in && info->mWidth == w && info->mHeight == h &&
        mFormatType == GL_UNSIGNED_BYTE &&
        mAlphaStride == info->mComponents && mAlphaOffset == info->mComponents - 1)
    {
        return info;
    }
    return nullptr;
}

// llimagegl.cpp, LLImageGL::updateClass(): the names leaving the delete queue this frame
void fsRetireFreedTextures(std::vector<U32>& free_list)
{
    // FSPerfGPUDrivenPBRBindless: forget the handles of textures going away, their names get reused.
    // Their handles are retired (FSGLRetire: released once the GPU has finished the frames that may sample
    // them), and so are the locked textures themselves, after their handles: deleting one now freed memory
    // frames still in flight read through a handle (a GPU page fault).
    if (LLImageGL::sFSTextureUnlock)
    {
        for (U32 name : free_list)
        {
            LLImageGL::fsUnlockTexture(name);
        }
    }
    if (sFSAnyLocked.load(std::memory_order_relaxed))
    {
        std::vector<U32>& names = free_list;
        size_t kept = 0;
        {
            LLMutexLock lock(&sFSLockedMutex);
            for (size_t i = 0; i < names.size(); ++i)
            {
                if (sFSLocked.erase(names[i]))
                {
                    FSGLRetire::retireTexture(names[i]);
                }
                else
                {
                    names[kept++] = names[i];
                }
            }
            sFSAnyLocked.store(!sFSLocked.empty(), std::memory_order_relaxed);
        }
        names.resize(kept); // may be none now: deleting none below does nothing
    }
}

// llimagegl.cpp, LLImageGL::deleteTextures(): names just queued for deletion
void fsForgetTextureOwners(S32 numTextures, const U32* textures)
{
    // FSPerfGPUDrivenPBRBindless: no image holds these any more (still locked until deleted)
    if (sFSAnyLocked.load(std::memory_order_relaxed))
    {
        LLMutexLock lock(&sFSLockedMutex);
        for (S32 i = 0; i < numTextures; ++i)
        {
            auto it = sFSLocked.find(textures[i]);
            if (it != sFSLocked.end())
            {
                it->second.mOwner = nullptr;
            }
        }
    }
}

// Asynchronous readbacks, see fsReadBackRawAsync(). The render thread is Windows only.
#if LL_WINDOWS
struct FSImageReadback
{
    enum { PENDING = 0, DONE = 1, FAILED = -1 };

    // the request: set on the main thread before it is recorded, read only afterwards
    GLuint mTexName = 0;
    S32 mDiscard = 0;           // the LLImageGL discard level asked for
    S32 mLevel = 0;             // its GL level
    S32 mWidth = 0;
    S32 mHeight = 0;
    S32 mComponents = 0;
    GLenum mFormat = 0;
    GLenum mType = 0;
    size_t mBytes = 0;          // what readBackRaw would read: width * height * components
    size_t mBufBytes = 0;       // the pack buffer: rows padded to 8 bytes, whatever GL_PACK_ALIGNMENT is
    U32 mFrame = 0;             // LLImageGL::sFrameCount when asked

    // render thread
    GLuint mPBO = 0;
    GLsync mFence = 0;
    bool mFlushed = false;

    // written by the render thread before mState leaves PENDING (release), read by the main thread after
    std::vector<U8> mData;
    std::atomic<S32> mState{ PENDING };
};

namespace
{
    // a result not taken within this many frames may no longer match the texture: it is asked for again
    constexpr U32 FS_READBACK_MAX_AGE = 30;

    std::vector<std::shared_ptr<FSImageReadback>> sFSReadbacksInFlight;   // render thread (main after stop)

    // bytes per pixel glGetTexImage writes, 0 for anything the asynchronous path doesn't handle
    S32 fs_readback_pixel_bytes(GLenum format, GLenum type)
    {
        S32 comps = 0;
        switch (format)
        {
        case GL_RED: case GL_ALPHA: case GL_LUMINANCE: comps = 1; break;
        case GL_RG: case GL_LUMINANCE_ALPHA: comps = 2; break;
        case GL_RGB: case GL_BGR: comps = 3; break;
        case GL_RGBA: case GL_BGRA: comps = 4; break;
        default: return 0;
        }
        switch (type)
        {
        case GL_UNSIGNED_BYTE: return comps;
        case GL_UNSIGNED_INT_8_8_8_8: case GL_UNSIGNED_INT_8_8_8_8_REV: return comps == 4 ? 4 : 0;
        default: return 0;
        }
    }

    void fs_readback_release(FSImageReadback& rb)
    {
        if (rb.mFence)
        {
            glDeleteSync(rb.mFence);
            rb.mFence = 0;
        }
        if (rb.mPBO)
        {
            glDeleteBuffers(1, &rb.mPBO);
            rb.mPBO = 0;
        }
    }

    // Render thread, in stream order: copy the level into a new pack buffer and fence it. Only GL state
    // this changes is put back, so the main thread's trackers stay right.
    void fs_readback_start(U64 value)
    {
        std::unique_ptr<std::shared_ptr<FSImageReadback>> holder(reinterpret_cast<std::shared_ptr<FSImageReadback>*>(value));
        std::shared_ptr<FSImageReadback> rb = std::move(*holder);

        GLint prev_texture = 0;
        GLint prev_pack = 0;
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &prev_texture);
        glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &prev_pack);
        glBindTexture(GL_TEXTURE_2D, rb->mTexName);

        // as readBackRaw: no such level, or smaller than the texture says
        GLint glwidth = 0;
        GLint glheight = 0;
        glGetTexLevelParameteriv(GL_TEXTURE_2D, rb->mLevel, GL_TEXTURE_WIDTH, &glwidth);
        glGetTexLevelParameteriv(GL_TEXTURE_2D, rb->mLevel, GL_TEXTURE_HEIGHT, &glheight);
        bool ok = glwidth != 0;
        // the level must fit the buffer: a larger one makes GL fail the copy, which would otherwise be
        // handed over as finished with whatever the new buffer held
        if (ok && (rb->mWidth < glwidth || rb->mHeight < glheight))
        {
            LL_WARNS() << "texture size is smaller than it should be." << LL_ENDL;
            LL_WARNS() << "width: " << rb->mWidth << " glwidth: " << glwidth << " height: " << rb->mHeight
                       << " glheight: " << glheight << " discard_level: " << rb->mDiscard << LL_ENDL;
            ok = false;
        }
        if (ok)
        {
            for (U32 i = 0; i < 8 && glGetError() != GL_NO_ERROR; ++i)
            {   // errors of earlier calls aren't the copy's
            }
            glGenBuffers(1, &rb->mPBO);
            glBindBuffer(GL_PIXEL_PACK_BUFFER, rb->mPBO);
            glBufferData(GL_PIXEL_PACK_BUFFER, (GLsizeiptr)rb->mBufBytes, nullptr, GL_STREAM_READ);
            glGetTexImage(GL_TEXTURE_2D, rb->mLevel, rb->mFormat, rb->mType, nullptr);
            const bool copied = glGetError() == GL_NO_ERROR;
            glBindBuffer(GL_PIXEL_PACK_BUFFER, (GLuint)prev_pack);
            rb->mFence = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
            ok = copied && rb->mPBO != 0 && rb->mFence != 0;
        }
        glBindTexture(GL_TEXTURE_2D, (GLuint)prev_texture);

        if (!ok)
        {
            fs_readback_release(*rb);
            rb->mState.store(FSImageReadback::FAILED, std::memory_order_release);
            return;
        }
        sFSReadbacksInFlight.push_back(std::move(rb));
    }

    // Render thread (FSGLStream's poll hook): take the copies the GPU has finished. True while some aren't.
    bool fs_readback_poll(bool finish)
    {
        for (size_t i = 0; i < sFSReadbacksInFlight.size();)
        {
            FSImageReadback& rb = *sFSReadbacksInFlight[i];
            const GLenum wait = glClientWaitSync(rb.mFence, rb.mFlushed ? 0 : GL_SYNC_FLUSH_COMMANDS_BIT,
                                                 finish ? 1000000000ull : 0);
            rb.mFlushed = true;
            if (wait == GL_TIMEOUT_EXPIRED && !finish)
            {
                ++i;
                continue;
            }
            const bool ok = wait == GL_ALREADY_SIGNALED || wait == GL_CONDITION_SATISFIED;
            if (ok)
            {
                GLint prev_pack = 0;
                glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &prev_pack);
                glBindBuffer(GL_PIXEL_PACK_BUFFER, rb.mPBO);
                rb.mData.resize(rb.mBytes);
                glGetBufferSubData(GL_PIXEL_PACK_BUFFER, 0, (GLsizeiptr)rb.mBytes, rb.mData.data());
                glBindBuffer(GL_PIXEL_PACK_BUFFER, (GLuint)prev_pack);
            }
            fs_readback_release(rb);
            rb.mState.store(ok ? FSImageReadback::DONE : FSImageReadback::FAILED, std::memory_order_release);
            sFSReadbacksInFlight.erase(sFSReadbacksInFlight.begin() + i);
        }
        return !sFSReadbacksInFlight.empty();
    }
}
#endif // LL_WINDOWS

LLImageGL::EFSReadback LLImageGL::fsReadBackRawAsync(S32 discard_level, LLImageRaw* imageraw)
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;
#if LL_WINDOWS
    if (!FSGLStream::isRecording())
    {   // without the render thread there is no queue to wait for
        mFSReadback.reset();
        return readBackRaw(discard_level, imageraw, false) ? FS_READBACK_DONE : FS_READBACK_FAILED;
    }

    if (discard_level < 0)
    {
        discard_level = mCurrentDiscardLevel;
    }
    if (mTexName == 0 || discard_level < mCurrentDiscardLevel || discard_level > mMaxDiscardLevel)
    {
        mFSReadback.reset();
        return FS_READBACK_FAILED;
    }
    const S32 width = getWidth(discard_level);
    const S32 height = getHeight(discard_level);
    const S32 ncomponents = getComponents();
    if (ncomponents == 0)
    {
        mFSReadback.reset();
        return FS_READBACK_FAILED;
    }
    if (mTarget != GL_TEXTURE_2D || mBindTarget != LLTexUnit::TT_TEXTURE ||
        width <= 0 || width > 2048 || height <= 0 || height > 2048 || ncomponents > 4 ||
        fs_readback_pixel_bytes(mFormatPrimary, mFormatType) != ncomponents)
    {   // anything unusual keeps the synchronous path, with its checks and messages
        mFSReadback.reset();
        return readBackRaw(discard_level, imageraw, false) ? FS_READBACK_DONE : FS_READBACK_FAILED;
    }

    if (mFSReadback)
    {
        std::shared_ptr<FSImageReadback> rb = mFSReadback;
        const bool same = rb->mTexName == mTexName && rb->mDiscard == discard_level && rb->mWidth == width &&
                          rb->mHeight == height && rb->mComponents == ncomponents && rb->mFormat == mFormatPrimary &&
                          rb->mType == mFormatType;
        const S32 state = rb->mState.load(std::memory_order_acquire);
        if (same && state == FSImageReadback::PENDING)
        {
            return FS_READBACK_PENDING;
        }
        mFSReadback.reset();    // the render thread lets go of it once it is no longer pending
        if (same && sFrameCount - rb->mFrame <= FS_READBACK_MAX_AGE)
        {
            if (state != FSImageReadback::DONE || rb->mData.size() != rb->mBytes)
            {
                // the same request would fail again: don't keep asking while the texture stays as it is
                mFSReadbackFailedName = mTexName;
                mFSReadbackFailedDiscard = discard_level;
                return FS_READBACK_FAILED;
            }
            LLImageDataLock lock(imageraw);
            if (!imageraw->allocateDataSize(width, height, ncomponents))
            {   // as readBackRaw
                constexpr F32 MAX_IMAGE_SIZE = 2048 * 2048;
                F32 size = (F32)width * (F32)height * (F32)ncomponents;
                if (size > 0 && size <= MAX_IMAGE_SIZE)
                {
                    LLError::LLUserWarningMsg::showOutOfMemory();
                    LL_ERRS() << "Memory allocation failed for reading back texture. Data size: " << size << LL_ENDL;
                }
                else
                {
                    LL_WARNS() << "Memory allocation failed for reading back texture." << LL_ENDL;
                    LL_WARNS() << "width: " << width << "height: " << height << "components: " << ncomponents << LL_ENDL;
                }
                return FS_READBACK_FAILED;
            }
            memcpy(imageraw->getData(), rb->mData.data(), rb->mBytes);
            fsRestoreNormalZ(imageraw);
            return FS_READBACK_DONE;
        }
        // for another level or too old: ask again
    }

    if (mFSReadbackFailedName == mTexName && mFSReadbackFailedDiscard == discard_level)
    {
        return FS_READBACK_FAILED;
    }

    std::shared_ptr<FSImageReadback> rb = std::make_shared<FSImageReadback>();
    rb->mTexName = mTexName;
    rb->mDiscard = discard_level;
    rb->mLevel = discard_level - mCurrentDiscardLevel;
    rb->mWidth = width;
    rb->mHeight = height;
    rb->mComponents = ncomponents;
    rb->mFormat = mFormatPrimary;
    rb->mType = mFormatType;
    rb->mBytes = (size_t)width * (size_t)height * (size_t)ncomponents;
    rb->mBufBytes = (((size_t)width * (size_t)ncomponents + 7) & ~(size_t)7) * (size_t)height;
    rb->mFrame = sFrameCount;
    FSGLStream::setRenderPoll(&fs_readback_poll);
    FSGLStream::recordCall(&fs_readback_start, (U64)(uintptr_t)new std::shared_ptr<FSImageReadback>(rb));
    mFSReadback = std::move(rb);
    return FS_READBACK_PENDING;
#else
    return readBackRaw(discard_level, imageraw, false) ? FS_READBACK_DONE : FS_READBACK_FAILED;
#endif
}

// FSRenderTextureCompress
void LLImageGL::fsRestoreNormalZ(LLImageRaw* imageraw) const
{
    if (mFSCompressedFormat != GL_COMPRESSED_RG_RGTC2 || !imageraw || !imageraw->getData() || imageraw->getComponents() < 3 ||
        mFormatType != GL_UNSIGNED_BYTE)
    {
        return;
    }
    const S32 nc = imageraw->getComponents();
    const S32 count = imageraw->getWidth() * imageraw->getHeight();
    U8* px = imageraw->getData();
    for (S32 i = 0; i < count; ++i, px += nc)
    {
        if (px[2] == 0)
        {
            const F32 x = px[0] / 127.5f - 1.f;
            const F32 y = px[1] / 127.5f - 1.f;
            const F32 z = sqrtf(llmax(1.f - x * x - y * y, 0.f));
            px[2] = (U8)llclamp(ll_round((z * 0.5f + 0.5f) * 255.f), 0, 255);
        }
    }
}

void LLImageGL::fsDecompress()
{
    if (!mFSCompressedFormat || !mTexName || !on_main_thread() || mCurrentDiscardLevel < 0)
    {
        return;
    }
    const S32 levels = llmax(mFSCompressedLevels, 1);
    const S32 width = getWidth(mCurrentDiscardLevel);
    const S32 height = getHeight(mCurrentDiscardLevel);
    const U64 bytes = (U64)width * height * 4;  // level 0 as RGBA8, the largest
    const GLuint old_name = mTexName;
    GLuint fresh = 0;
    generateTextures(1, &fresh, mTarget);
    if (!fresh)
    {
        return;
    }
    gGL.flush();
    if (sScratchPBO == 0)
    {
        glGenBuffers(1, &sScratchPBO);
        sScratchPBOSize = 0;
    }
    glBindBuffer(GL_PIXEL_PACK_BUFFER, sScratchPBO);
    if (bytes > sScratchPBOSize)
    {
        glBufferData(GL_PIXEL_PACK_BUFFER, bytes, nullptr, GL_STREAM_COPY);
        sScratchPBOSize = (U32)bytes;
    }
    glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
    LLTexUnit* unit0 = gGL.getTexUnit(0);
    for (S32 level = 0; level < levels; ++level)
    {
        const S32 w = llmax(width >> level, 1);
        const S32 h = llmax(height >> level, 1);
        // decoded by the driver into the buffer, then uploaded from it: nothing comes back to the CPU
        unit0->bindManual(mBindTarget, old_name);
        glBindBuffer(GL_PIXEL_PACK_BUFFER, sScratchPBO);
        glGetTexImage(mTarget, level, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        if (mFSCompressedFormat == GL_COMPRESSED_RG_RGTC2)
        {
            // BC5 held x and y only and decodes blue as 0: z rebuilt here, as the source normal map had it (rare:
            // a PBR normal map also taken as colour, so one wait for the read is fine)
            U8* px = (U8*)glMapBufferRange(GL_PIXEL_PACK_BUFFER, 0, (GLsizeiptr)w * h * 4, GL_MAP_READ_BIT | GL_MAP_WRITE_BIT);
            if (px)
            {
                for (S32 i = 0; i < w * h; ++i)
                {
                    const F32 x = px[i * 4] / 127.5f - 1.f;
                    const F32 y = px[i * 4 + 1] / 127.5f - 1.f;
                    const F32 z = sqrtf(llmax(1.f - x * x - y * y, 0.f));
                    px[i * 4 + 2] = (U8)llclamp(ll_round((z * 0.5f + 0.5f) * 255.f), 0, 255);
                }
                glUnmapBuffer(GL_PIXEL_PACK_BUFFER);
            }
        }
        glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
        unit0->bindManual(mBindTarget, fresh);
        if (level == 0)
        {
            glTexParameteri(mTarget, GL_TEXTURE_BASE_LEVEL, 0);
            glTexParameteri(mTarget, GL_TEXTURE_MAX_LEVEL, levels - 1);
        }
        glBindBuffer(GL_PIXEL_UNPACK_BUFFER, sScratchPBO);
        glTexImage2D(mTarget, level, mFormatInternal, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
    }
    alloc_tex_image(width, height, mFormatInternal, 1);
    if (levels > 1)
    {
        alloc_tex_mips();
    }
    unit0->unbind(mBindTarget);
    mTexName = fresh;
    mTexOptionsDirty = true;
    mFSCompressedFormat = 0;
    mFSCompressedLevels = 0;
    mFSNoBindlessUntil = 0.f;
    deleteTextures(1, &old_name);
}

void LLImageGL::fsAdoptCompressed(U32 fresh, U32 bc_format, S32 levels)
{
    if (!fresh || !on_main_thread())
    {
        return;
    }
    const GLuint old_name = mTexName;
    gGL.getTexUnit(0)->bindManual(mBindTarget, fresh);
    alloc_tex_image(getWidth(mCurrentDiscardLevel), getHeight(mCurrentDiscardLevel), bc_format, 1);
    if (levels > 1)
    {
        alloc_tex_mips();
    }
    gGL.getTexUnit(0)->unbind(mBindTarget);
    mTexName = fresh;
    mTexOptionsDirty = true;    // filtering and wrapping go onto it at its next bind
    mFSCompressedFormat = bc_format;
    mFSCompressedLevels = levels;
    mFSCompressedRole = mFSRoles;   // FSTextureCompress encodes only a texture of one role
    mFSNoBindlessUntil = 0.f;   // complete and respecified whole: it may have a handle
    if (old_name)
    {
        deleteTextures(1, &old_name);
    }
}
