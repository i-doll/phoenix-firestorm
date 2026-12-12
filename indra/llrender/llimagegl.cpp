/**
 * @file llimagegl.cpp
 * @brief Generic GL image handler
 *
 * $LicenseInfo:firstyear=2001&license=viewerlgpl$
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


// TODO: create 2 classes for images w/ and w/o discard levels?

#include "linden_common.h"

#include "llimagegl.h"

#include "llerror.h"
#include "llfasttimer.h"
#include "llimage.h"

#include "llmath.h"
#include "llgl.h"
#include "llglslshader.h"
#include "llrender.h"
#include "llwindow.h"
#include "llframetimer.h"
#include "fstextureupload.h" // <FS:Trish/> FSPerfTextureUploadPBO
#include "fsglstream.h" // <FS:Trish/> asynchronous readbacks
#include "fsglretire.h" // <FS:Trish/> bindless handles and their textures released behind GPU fences
#include "llthread.h" // <FS:Trish/> on_main_thread
#include <atomic> // <FS:Trish/>
#include <unordered_set>

extern LL_COMMON_API bool on_main_thread();

#if !LL_IMAGEGL_THREAD_CHECK
#define checkActiveThread()
#endif

//----------------------------------------------------------------------------
const F32 MIN_TEXTURE_LIFETIME = 10.f;
const F32 CONVERSION_SCRATCH_BUFFER_GL_VERSION = 3.29f;

//which power of 2 is i?
//assumes i is a power of 2 > 0
U32 wpo2(U32 i);


U32 LLImageGL::sFrameCount = 0;


// texture memory accounting (for macOS)
static LLMutex sTexMemMutex;
static std::unordered_map<U32, U64> sTextureAllocs;
static U64 sTextureBytes = 0;

// track a texture alloc on the currently bound texture.
// asserts that no currently tracked alloc exists
// <FS:Trish>
//void LLImageGLMemory::alloc_tex_image(U32 width, U32 height, U32 intformat, U32 count)
void LLImageGLMemory::alloc_tex_image(U32 width, U32 height, U32 intformat, U32 count, bool add_level)
// </FS:Trish>
{
    U32 texUnit = gGL.getCurrentTexUnitIndex();
    llassert(texUnit == 0); // allocations should always be done on tex unit 0
    U32 texName = gGL.getTexUnit(texUnit)->getCurrTexture();
    // <FS:Trish> Drivers keep 24-bit color with a padding byte, so it takes as much as 32-bit
    switch (intformat)
    {
    case GL_RGB:
    case GL_RGB8:
    case GL_SRGB:
    case GL_SRGB8:
        intformat = GL_RGBA8;
        break;
    default:
        break;
    }
    // </FS:Trish>
    U64 size = LLImageGL::dataFormatBytes(intformat, width, height);
    size *= count;

    llassert(size >= 0);

    sTexMemMutex.lock();

    // <FS:Trish> A further mip level adds to the allocation tracked for its texture
    auto iter = sTextureAllocs.find(texName);
    if (add_level && iter != sTextureAllocs.end())
    {
        iter->second += size;
        sTextureBytes += size;
        sTexMemMutex.unlock();
        return;
    }
    // </FS:Trish>

    // it is a precondition that no existing allocation exists for this texture
    //llassert(sTextureAllocs.find(texName) == sTextureAllocs.end());
    llassert(iter == sTextureAllocs.end()); // <FS:Trish/>

    sTextureAllocs[texName] = size;
    sTextureBytes += size;

    sTexMemMutex.unlock();
}

// <FS:Trish>
void LLImageGLMemory::alloc_tex_mips()
{
    U32 texName = gGL.getTexUnit(gGL.getCurrentTexUnitIndex())->getCurrTexture();

    LLMutexLock lock(&sTexMemMutex);
    auto iter = sTextureAllocs.find(texName);
    if (iter != sTextureAllocs.end())
    {
        // Each level is a quarter of the one above it, so the whole chain below the base adds a third
        U64 mips = iter->second / 3;
        iter->second += mips;
        sTextureBytes += mips;
    }
}
// </FS:Trish>

// track texture free on given texName
void LLImageGLMemory::free_tex_image(U32 texName)
{
    sTexMemMutex.lock();
    auto iter = sTextureAllocs.find(texName);
    if (iter != sTextureAllocs.end()) // sometimes a texName will be "freed" before allocated (e.g. first call to setManualImage for a given texName)
    {
        llassert(iter->second <= sTextureBytes); // sTextureBytes MUST NOT go below zero

        sTextureBytes -= iter->second;

        sTextureAllocs.erase(iter);
    }

    sTexMemMutex.unlock();
}

// track texture free on given texNames
void LLImageGLMemory::free_tex_images(U32 count, const U32* texNames)
{
    for (U32 i = 0; i < count; ++i)
    {
        free_tex_image(texNames[i]);
    }
}

// track texture free on currently bound texture
void LLImageGLMemory::free_cur_tex_image()
{
    U32 texUnit = gGL.getCurrentTexUnitIndex();
    llassert(texUnit == 0); // frees should always be done on tex unit 0
    U32 texName = gGL.getTexUnit(texUnit)->getCurrTexture();
    free_tex_image(texName);
}

using namespace LLImageGLMemory;

// static
U64 LLImageGL::getTextureBytesAllocated()
{
    return sTextureBytes;
}

//statics

U32 LLImageGL::sUniqueCount             = 0;
U32 LLImageGL::sBindCount               = 0;
S32 LLImageGL::sCount                   = 0;

F32 LLImageGL::sLastFrameTime           = 0.f;
LLImageGL* LLImageGL::sDefaultGLTexture = NULL ;
bool LLImageGL::sCompressTextures = false;
LLImageGL::fs_texture_unlock_t LLImageGL::sFSTextureUnlock = nullptr; // <FS:Trish/> FSPerfGPUDrivenPBRBindless
LLImageGL::fs_new_texture_t LLImageGL::sFSNewTexture = nullptr; // <FS:Trish/> FSRenderTextureCompress

// <FS:Trish> FSPerfGPUDrivenPBRBindless: locked (immutable) GL textures, with the image holding each (null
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
    // <FS:Trish> Only moved when its levels can come along (below: GPU-compressed, or an uncompressed 2D texture). Any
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
    // </FS:Trish>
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

    // <FS:Trish> FSRenderTextureCompress: a texture encoded on the GPU moves with its blocks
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
    // </FS:Trish>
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
        mFSCompressedFormat = 0;    // <FS:Trish/> FSRenderTextureCompress: respecified next, uncompressed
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
    // <FS:Trish> The delete queue holds a name for about a frame only; a locked one (it may have bindless
    // handles the GPU still samples) is then retired behind a GPU fence (FSGLRetire, see updateClass)
    //// The old texture is deleted after the usual delay, as anything recorded before now may still use it
    // </FS:Trish>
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

// <FS:Trish> generateTextures() makes its texture with glCreateTextures under DSA, which the stream serves from a
// pool; an empty pool means a synchronous call that waits for the render thread to replay everything queued
bool LLImageGL::fsCanCommitNow() const
{
    if (!gGLManager.mHasDSA || !FSGLStream::isRecording())
    {
        return true;
    }
    return FSGLStream::reserveTextures(mTarget, 1);
}
// </FS:Trish>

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
// </FS:Trish>
std::unordered_set<LLImageGL*> LLImageGL::sImageList;


bool LLImageGLThread::sEnabledTextures = false;
bool LLImageGLThread::sEnabledMedia = false;

//****************************************************************************************************
//The below for texture auditing use only
//****************************************************************************************************
//-----------------------
//debug use
S32 LLImageGL::sCurTexSizeBar = -1 ;
S32 LLImageGL::sCurTexPickSize = -1 ;
S32 LLImageGL::sMaxCategories = 1 ;

//optimization for when we don't need to calculate mIsMask
bool LLImageGL::sSkipAnalyzeAlpha;
U32  LLImageGL::sScratchPBO = 0;
U32  LLImageGL::sScratchPBOSize = 0;
U32* LLImageGL::sManualScratch = nullptr;


//------------------------
//****************************************************************************************************
//End for texture auditing use only
//****************************************************************************************************

//**************************************************************************************
//below are functions for debug use
//do not delete them even though they are not currently being used.

void LLImageGL::checkTexSize(bool forced) const
{
    if ((forced || gDebugGL) && mTarget == GL_TEXTURE_2D)
    {
        {
            //check viewport
            GLint vp[4] ;
            glGetIntegerv(GL_VIEWPORT, vp) ;
            llcallstacks << "viewport: " << vp[0] << " : " << vp[1] << " : " << vp[2] << " : " << vp[3] << llcallstacksendl ;
        }

        GLint texname;
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &texname);
        bool error = false;
        if (texname != mTexName)
        {
            LL_INFOS() << "Bound: " << texname << " Should bind: " << mTexName << " Default: " << LLImageGL::sDefaultGLTexture->getTexName() << LL_ENDL;

            error = true;
            if (gDebugSession)
            {
                gFailLog << "Invalid texture bound!" << std::endl;
            }
            else
            {
                LL_ERRS() << "Invalid texture bound!" << LL_ENDL;
            }
        }
        stop_glerror() ;
        LLGLint x = 0, y = 0 ;
        glGetTexLevelParameteriv(mTarget, 0, GL_TEXTURE_WIDTH, (GLint*)&x);
        glGetTexLevelParameteriv(mTarget, 0, GL_TEXTURE_HEIGHT, (GLint*)&y) ;
        stop_glerror() ;
        llcallstacks << "w: " << x << " h: " << y << llcallstacksendl ;

        if(!x || !y)
        {
            return ;
        }
        if(x != (mWidth >> mCurrentDiscardLevel) || y != (mHeight >> mCurrentDiscardLevel))
        {
            error = true;
            if (gDebugSession)
            {
                gFailLog << "wrong texture size and discard level!" <<
                    mWidth << " Height: " << mHeight << " Current Level: " << (S32)mCurrentDiscardLevel << std::endl;
            }
            else
            {
                LL_ERRS() << "wrong texture size and discard level: width: " <<
                    mWidth << " Height: " << mHeight << " Current Level: " << (S32)mCurrentDiscardLevel << LL_ENDL ;
            }
        }

        if (error)
        {
            ll_fail("LLImageGL::checkTexSize failed.");
        }
    }
}
//end of debug functions
//**************************************************************************************

//----------------------------------------------------------------------------
bool is_little_endian()
{
    S32 a = 0x12345678;
    U8 *c = (U8*)(&a);

    return (*c == 0x78) ;
}

//static
void LLImageGL::initClass(LLWindow* window, S32 num_catagories, bool skip_analyze_alpha /* = false */, bool thread_texture_loads /* = false */, bool thread_media_updates /* = false */)
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;
    sSkipAnalyzeAlpha = skip_analyze_alpha;

    if (sScratchPBO == 0)
    {
        glGenBuffers(1, &sScratchPBO);
    }

    if (thread_texture_loads || thread_media_updates)
    {
        LLImageGLThread::createInstance(window);
        LLImageGLThread::sEnabledTextures = gGLManager.mGLVersion > 3.95f ? thread_texture_loads : false;
        LLImageGLThread::sEnabledMedia = gGLManager.mGLVersion > 3.95f ? thread_media_updates : false;
    }
}

void LLImageGL::allocateConversionBuffer()
{
    if (gGLManager.mGLVersion < CONVERSION_SCRATCH_BUFFER_GL_VERSION)
    {
        try
        {
            sManualScratch = new U32[MAX_IMAGE_AREA];
        }
        catch (std::bad_alloc&)
        {
            LLError::LLUserWarningMsg::showOutOfMemory();
            LL_ERRS() << "Failed to allocate sManualScratch" << LL_ENDL;
        }
    }
}

//static
void LLImageGL::cleanupClass()
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;
    LLImageGLThread::deleteSingleton();
    FSTextureUpload::releaseGL(); // <FS:Trish/> FSPerfTextureUploadPBO
    FSGLRetire::finish(); // <FS:Trish/> retired bindless handles and textures, while the GL is still there
    if (sScratchPBO != 0)
    {
        glDeleteBuffers(1, &sScratchPBO);
        sScratchPBO = 0;
        sScratchPBOSize = 0;
    }

    delete[] sManualScratch;
}


//static
S32 LLImageGL::dataFormatBits(S32 dataformat)
{
    switch (dataformat)
    {
    case GL_COMPRESSED_RED:                         return 8;
    case GL_COMPRESSED_RG:                          return 16;
    case GL_COMPRESSED_RGB:                         return 24;
    case GL_COMPRESSED_SRGB:                        return 32;
    case GL_COMPRESSED_RGBA:                        return 32;
    case GL_COMPRESSED_SRGB_ALPHA:                  return 32;
    case GL_COMPRESSED_LUMINANCE:                   return 8;
    case GL_COMPRESSED_LUMINANCE_ALPHA:             return 16;
    case GL_COMPRESSED_ALPHA:                       return 8;
    case GL_COMPRESSED_RGBA_S3TC_DXT1_EXT:          return 4;
    case GL_COMPRESSED_SRGB_ALPHA_S3TC_DXT1_EXT:    return 4;
    case GL_COMPRESSED_RGBA_S3TC_DXT3_EXT:          return 8;
    case GL_COMPRESSED_SRGB_ALPHA_S3TC_DXT3_EXT:    return 8;
    case GL_COMPRESSED_RGBA_S3TC_DXT5_EXT:          return 8;
    case GL_COMPRESSED_SRGB_ALPHA_S3TC_DXT5_EXT:    return 8;
    case GL_COMPRESSED_RG_RGTC2:                    return 8; // <FS:Trish/> FSRenderTextureCompress: BC5 normal maps
    case GL_COMPRESSED_RGBA_BPTC_UNORM:             return 8; // <FS:Trish/> FSRenderTextureCompress: BC7 metallic-roughness maps
    case GL_COMPRESSED_SRGB_ALPHA_BPTC_UNORM:       return 8; // <FS:Trish/>
    case GL_LUMINANCE:                            return 8;
    case GL_LUMINANCE8:                             return 8;
    case GL_ALPHA:                                  return 8;
    case GL_ALPHA8:                                 return 8;
    case GL_RED:                                    return 8;
    case GL_R8:                                     return 8;
    case GL_COLOR_INDEX:                            return 8;
    case GL_LUMINANCE_ALPHA:                        return 16;
    case GL_LUMINANCE8_ALPHA8:                      return 16;
    case GL_RG:                                     return 16;
    case GL_RG8:                                    return 16;
    case GL_RGB:                                    return 24;
    case GL_SRGB:                                   return 24;
    case GL_RGB8:                                   return 24;
    case GL_R11F_G11F_B10F:                         return 32;
    case GL_RGBA:                                   return 32;
    case GL_RGBA8:                                  return 32;
    case GL_RGB10_A2:                               return 32;
    case GL_SRGB_ALPHA:                             return 32;
    case GL_BGRA:                                   return 32;      // Used for QuickTime media textures on the Mac
    case GL_DEPTH_COMPONENT:                        return 24;
    case GL_DEPTH_COMPONENT24:                      return 24;
    case GL_DEPTH_COMPONENT32F:                     return 32; // <FS:Trish/> FSRenderReverseZ
    case GL_RGBA16:                                 return 64;
    case GL_R16F:                                   return 16;
    case GL_RG16F:                                  return 32;
    case GL_RGB16F:                                 return 48;
    case GL_RGBA16F:                                return 64;
    case GL_R32F:                                   return 32;
    case GL_RG32F:                                  return 64;
    case GL_RGB32F:                                 return 96;
    case GL_RGBA32F:                                return 128;
    default:
        LL_ERRS() << "LLImageGL::Unknown format: " << std::hex << dataformat << std::dec << LL_ENDL;
        return 0;
    }
}

//static
S64 LLImageGL::dataFormatBytes(S32 dataformat, S32 width, S32 height)
{
    switch (dataformat)
    {
    case GL_COMPRESSED_RGBA_S3TC_DXT1_EXT:
    case GL_COMPRESSED_SRGB_ALPHA_S3TC_DXT1_EXT:
    case GL_COMPRESSED_RGBA_S3TC_DXT3_EXT:
    case GL_COMPRESSED_SRGB_ALPHA_S3TC_DXT3_EXT:
    case GL_COMPRESSED_RGBA_S3TC_DXT5_EXT:
    case GL_COMPRESSED_SRGB_ALPHA_S3TC_DXT5_EXT:
    case GL_COMPRESSED_RG_RGTC2: // <FS:Trish/> FSRenderTextureCompress: BC5 normal maps
    case GL_COMPRESSED_RGBA_BPTC_UNORM: // <FS:Trish/> FSRenderTextureCompress: BC7 metallic-roughness maps
    case GL_COMPRESSED_SRGB_ALPHA_BPTC_UNORM: // <FS:Trish/>
        if (width < 4) width = 4;
        if (height < 4) height = 4;
        break;
    default:
        break;
    }
    S64 bytes (((S64)width * (S64)height * (S64)dataFormatBits(dataformat)+7)>>3);
    S64 aligned = (bytes+3)&~3;
    return aligned;
}

//static
S32 LLImageGL::dataFormatComponents(S32 dataformat)
{
    switch (dataformat)
    {
      case GL_COMPRESSED_RGBA_S3TC_DXT1_EXT:    return 3;
      case GL_COMPRESSED_SRGB_ALPHA_S3TC_DXT1_EXT: return 3;
      case GL_COMPRESSED_RGBA_S3TC_DXT3_EXT:    return 4;
      case GL_COMPRESSED_SRGB_ALPHA_S3TC_DXT3_EXT: return 4;
      case GL_COMPRESSED_RGBA_S3TC_DXT5_EXT:    return 4;
      case GL_COMPRESSED_SRGB_ALPHA_S3TC_DXT5_EXT: return 4;
      case GL_LUMINANCE:                        return 1;
      case GL_ALPHA:                            return 1;
      case GL_RED:                              return 1;
      case GL_COLOR_INDEX:                      return 1;
      case GL_LUMINANCE_ALPHA:                  return 2;
      case GL_RG:                               return 2;
      case GL_RGB:                              return 3;
      case GL_SRGB:                             return 3;
      case GL_RGBA:                             return 4;
      case GL_SRGB_ALPHA:                       return 4;
      case GL_BGRA:                             return 4;       // Used for QuickTime media textures on the Mac
      default:
        LL_ERRS() << "LLImageGL::Unknown format: " << std::hex << dataformat << std::dec << LL_ENDL;
        return 0;
    }
}

//----------------------------------------------------------------------------

// static
void LLImageGL::updateStats(F32 current_time)
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;
    sLastFrameTime = current_time;
}

//----------------------------------------------------------------------------

//static
void LLImageGL::destroyGL()
{
    FSTextureUpload::releaseGL(); // <FS:Trish/> FSPerfTextureUploadPBO: the ring dies with the context
    FSGLRetire::finish(); // <FS:Trish/> retired bindless handles and textures, before the context goes
    for (S32 stage = 0; stage < gGLManager.mNumTextureImageUnits; stage++)
    {
        gGL.getTexUnit(stage)->unbind(LLTexUnit::TT_TEXTURE);
    }
    gGL.invalidateFastBinds(); // <FS:Trish/> GL objects are going away
}

//static
void LLImageGL::dirtyTexOptions()
{
    for (auto& glimage : sImageList)
    {
        glimage->mTexOptionsDirty = true;
        stop_glerror();
    }

}
//----------------------------------------------------------------------------

//for server side use only.
//static
bool LLImageGL::create(LLPointer<LLImageGL>& dest, bool usemipmaps)
{
    dest = new LLImageGL(usemipmaps);
    return true;
}

//for server side use only.
bool LLImageGL::create(LLPointer<LLImageGL>& dest, U32 width, U32 height, U8 components, bool usemipmaps)
{
    dest = new LLImageGL(width, height, components, usemipmaps);
    return true;
}

//for server side use only.
bool LLImageGL::create(LLPointer<LLImageGL>& dest, const LLImageRaw* imageraw, bool usemipmaps)
{
    dest = new LLImageGL(imageraw, usemipmaps);
    return true;
}

//----------------------------------------------------------------------------

LLImageGL::LLImageGL(bool usemipmaps/* = true*/, bool allow_compression/* = true*/)
:   mSaveData(0), mExternalTexture(false)
{
    init(usemipmaps, allow_compression);
    setSize(0, 0, 0);
    sImageList.insert(this);
    sCount++;
}

LLImageGL::LLImageGL(U32 width, U32 height, U8 components, bool usemipmaps/* = true*/, bool allow_compression/* = true*/)
:   mSaveData(0), mExternalTexture(false)
{
    llassert( components <= 4 );
    init(usemipmaps, allow_compression);
    setSize(width, height, components);
    sImageList.insert(this);
    sCount++;
}

LLImageGL::LLImageGL(const LLImageRaw* imageraw, bool usemipmaps/* = true*/, bool allow_compression/* = true*/)
:   mSaveData(0), mExternalTexture(false)
{
    init(usemipmaps, allow_compression);
    setSize(0, 0, 0);
    sImageList.insert(this);
    sCount++;

    createGLTexture(0, imageraw);
}

LLImageGL::LLImageGL(
    LLGLuint texName,
    U32 components,
    LLGLenum target,
    LLGLint  formatInternal,
    LLGLenum formatPrimary,
    LLGLenum formatType,
    LLTexUnit::eTextureAddressMode addressMode)
{
    init(false, true);
    mTexName = texName;
    mTarget = target;
    mComponents = components;
    mAddressMode = addressMode;
    mFormatType = formatType;
    mFormatInternal = formatInternal;
    mFormatPrimary = formatPrimary;
}


LLImageGL::~LLImageGL()
{
    if (!mExternalTexture && gGLManager.mInited)
    {
        LLImageGL::cleanup();
        sImageList.erase(this);
        freePickMask();
        sCount--;
    }
}

void LLImageGL::init(bool usemipmaps, bool allow_compression)
{
#if LL_IMAGEGL_THREAD_CHECK
    mActiveThread = LLThread::currentID();
#endif

    // keep these members in the same order as declared in llimagehl.h
    // so that it is obvious by visual inspection if we forgot to
    // init a field.

    mTextureMemory = S64Bytes(0);
    mLastBindTime = 0.f;

    mPickMask = NULL;
    mPickMaskWidth = 0;
    mPickMaskHeight = 0;
    mUseMipMaps = usemipmaps;
    mHasExplicitFormat = false;

    mIsMask = false;
    mNeedsAlphaAndPickMask = true ;
    mAlphaAnalysisSerial = 0;
    mAlphaStride = 0 ;
    mAlphaOffset = 0 ;

    mGLTextureCreated = false ;
    mTexName = 0;
    mWidth = 0;
    mHeight = 0;
    mCurrentDiscardLevel = -1;

    mAllowCompression = allow_compression;

    mTarget = GL_TEXTURE_2D;
    mBindTarget = LLTexUnit::TT_TEXTURE;
    mHasMipMaps = false;
    mMipLevels = -1;

    mIsResident = 0;

    mComponents = 0;
    mMaxDiscardLevel = MAX_DISCARD_LEVEL;

    mTexOptionsDirty = true;
    mAddressMode = LLTexUnit::TAM_WRAP;
    mFilterOption = LLTexUnit::TFO_ANISOTROPIC;

    mFormatInternal = -1;
    mFormatPrimary = (LLGLenum) 0;
    mFormatType = GL_UNSIGNED_BYTE;
    mFormatSwapBytes = false;

#ifdef DEBUG_MISS
    mMissed = false;
#endif

    mCategory = -1;

    // Sometimes we have to post work for the main thread.
    mMainQueue = LL::WorkQueue::getInstance("mainloop");
}

void LLImageGL::cleanup()
{
    if (!gGLManager.mIsDisabled)
    {
        destroyGLTexture();
    }
    freePickMask();

    mSaveData = NULL; // deletes data
}

//----------------------------------------------------------------------------

//this function is used to check the size of a texture image.
//so dim should be a positive number
static bool check_power_of_two(S32 dim)
{
    if(dim < 0)
    {
        return false ;
    }
    if(!dim)//0 is a power-of-two number
    {
        return true ;
    }
    return !(dim & (dim - 1)) ;
}

//static
bool LLImageGL::checkSize(S32 width, S32 height)
{
    return check_power_of_two(width) && check_power_of_two(height);
}

bool LLImageGL::setSize(S32 width, S32 height, S32 ncomponents, S32 discard_level)
{
    if (width != mWidth || height != mHeight || ncomponents != mComponents)
    {
        // Check if dimensions are a power of two!
        if (!checkSize(width, height))
        {
            LL_WARNS() << llformat("Texture has non power of two dimension: %dx%d",width,height) << LL_ENDL;
            return false;
        }

        mWidth = width;
        mHeight = height;
        mComponents = ncomponents;
        if (ncomponents > 0)
        {
            mMaxDiscardLevel = 0;
            while (width > 1 && height > 1 && mMaxDiscardLevel < MAX_DISCARD_LEVEL)
            {
                mMaxDiscardLevel++;
                width >>= 1;
                height >>= 1;
            }

            if(discard_level > 0)
            {
                mMaxDiscardLevel = llmax(mMaxDiscardLevel, (S8)discard_level);
                // <FS:minerjr> [FIRE-35361] RenderMaxTextureResolution caps texture resolution lower than intended
                // 2K textures could set the mMaxDiscardLevel above MAX_DISCARD_LEVEL, which would
                // cause them to not be down-scaled so they would get stuck at 0 discard all the time.
                mMaxDiscardLevel = llmin(mMaxDiscardLevel, (S8)MAX_DISCARD_LEVEL);
                // </FS:minerjr> [FIRE-35361]
            }
        }
        else
        {
            mMaxDiscardLevel = MAX_DISCARD_LEVEL;
        }
    }

    return true;
}

//----------------------------------------------------------------------------

// virtual
void LLImageGL::dump()
{
    LL_INFOS() << "mMaxDiscardLevel " << S32(mMaxDiscardLevel)
            << " mLastBindTime " << mLastBindTime
            << " mTarget " << S32(mTarget)
            << " mBindTarget " << S32(mBindTarget)
            << " mUseMipMaps " << S32(mUseMipMaps)
            << " mHasMipMaps " << S32(mHasMipMaps)
            << " mCurrentDiscardLevel " << S32(mCurrentDiscardLevel)
            << " mFormatInternal " << S32(mFormatInternal)
            << " mFormatPrimary " << S32(mFormatPrimary)
            << " mFormatType " << S32(mFormatType)
            << " mFormatSwapBytes " << S32(mFormatSwapBytes)
            << " mHasExplicitFormat " << S32(mHasExplicitFormat)
#if DEBUG_MISS
            << " mMissed " << mMissed
#endif
            << LL_ENDL;

    LL_INFOS() << " mTextureMemory " << mTextureMemory
            << " mTexNames " << mTexName
            << " mIsResident " << S32(mIsResident)
            << LL_ENDL;
}

//----------------------------------------------------------------------------
void LLImageGL::forceUpdateBindStats(void) const
{
    mLastBindTime = sLastFrameTime;
}

bool LLImageGL::updateBindStats() const
{
    if (mTexName != 0)
    {
#ifdef DEBUG_MISS
        mMissed = ! getIsResident(true);
#endif
        sBindCount++;
        if (mLastBindTime != sLastFrameTime)
        {
            // we haven't accounted for this texture yet this frame
            sUniqueCount++;
            mLastBindTime = sLastFrameTime;

            return true ;
        }
    }
    return false ;
}

F32 LLImageGL::getTimePassedSinceLastBound()
{
    return sLastFrameTime - mLastBindTime ;
}

void LLImageGL::setExplicitFormat( LLGLint internal_format, LLGLenum primary_format, LLGLenum type_format, bool swap_bytes )
{
    // Note: must be called before createTexture()
    // Note: it's up to the caller to ensure that the format matches the number of components.
    mHasExplicitFormat = true;
    mFormatInternal = internal_format;
    mFormatPrimary = primary_format;
    if(type_format == 0)
        mFormatType = GL_UNSIGNED_BYTE;
    else
        mFormatType = type_format;
    mFormatSwapBytes = swap_bytes;

    calcAlphaChannelOffsetAndStride() ;
}

//----------------------------------------------------------------------------

void LLImageGL::setImage(const LLImageRaw* imageraw)
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;
    llassert((imageraw->getWidth() == getWidth(mCurrentDiscardLevel)) &&
             (imageraw->getHeight() == getHeight(mCurrentDiscardLevel)) &&
             (imageraw->getComponents() == getComponents()));
    const U8* rawdata = imageraw->getData();
    setImage(rawdata, false);
}

bool LLImageGL::setImage(const U8* data_in, bool data_hasmips /* = false */, S32 usename /* = 0 */)
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;
    // <FS:Trish> FSPerfGPUDrivenPBRBindless: respecified below, so a locked texture moves to a fresh one
    if (!usename)
    {
        fsMakeWritable(false);
        mFSCompressedFormat = 0;    // FSRenderTextureCompress: respecified below, uncompressed
        mFSCompressedLevels = 0;
    }
    // </FS:Trish>
    FSTextureUpload::UploadScope pbo_upload_scope; // <FS:Trish/> FSPerfTextureUploadPBO: levels below may stream through the upload ring

    const bool is_compressed = isCompressed();

    if (mUseMipMaps)
    {
        //set has mip maps to true before binding image so tex parameters get set properly
        gGL.getTexUnit(0)->unbind(mBindTarget);

        mHasMipMaps = true;
        mTexOptionsDirty = true;
        setFilteringOption(LLTexUnit::TFO_ANISOTROPIC);
    }
    else
    {
        mHasMipMaps = false;
    }

    gGL.getTexUnit(0)->bind(this, false, false, usename);

    if (data_in == nullptr)
    {
        S32 w = getWidth();
        S32 h = getHeight();
        LLImageGL::setManualImage(mTarget, 0, mFormatInternal, w, h,
            mFormatPrimary, mFormatType, (GLvoid*)data_in, mAllowCompression);
    }
    else if (mUseMipMaps)
    {
        if (data_hasmips)
        {
            // NOTE: data_in points to largest image; smaller images
            // are stored BEFORE the largest image
            for (S32 d=mCurrentDiscardLevel; d<=mMaxDiscardLevel; d++)
            {

                S32 w = getWidth(d);
                S32 h = getHeight(d);
                S32 gl_level = d-mCurrentDiscardLevel;

                mMipLevels = llmax(mMipLevels, gl_level);

                if (d > mCurrentDiscardLevel)
                {
                    data_in -= dataFormatBytes(mFormatPrimary, w, h); // see above comment
                }
                if (is_compressed)
                {
                    GLsizei tex_size = (GLsizei)dataFormatBytes(mFormatPrimary, w, h);
                    glCompressedTexImage2D(mTarget, gl_level, mFormatPrimary, w, h, 0, tex_size, (GLvoid *)data_in);
                    stop_glerror();
                }
                else
                {
                    if(mFormatSwapBytes)
                    {
                        glPixelStorei(GL_UNPACK_SWAP_BYTES, 1);
                        stop_glerror();
                    }

                    LLImageGL::setManualImage(mTarget, gl_level, mFormatInternal, w, h, mFormatPrimary, GL_UNSIGNED_BYTE, (GLvoid*)data_in, mAllowCompression);
                    if (gl_level == 0)
                    {
                        analyzeAlpha(data_in, w, h);
                    }
                    updatePickMask(w, h, data_in);

                    if(mFormatSwapBytes)
                    {
                        glPixelStorei(GL_UNPACK_SWAP_BYTES, 0);
                        stop_glerror();
                    }

                    stop_glerror();
                }
                stop_glerror();
            }
        }
        else if (!is_compressed)
        {
            if (mAutoGenMips)
            {
                stop_glerror();
                {
                    if(mFormatSwapBytes)
                    {
                        glPixelStorei(GL_UNPACK_SWAP_BYTES, 1);
                        stop_glerror();
                    }

                    S32 w = getWidth(mCurrentDiscardLevel);
                    S32 h = getHeight(mCurrentDiscardLevel);

                    mMipLevels = wpo2(llmax(w, h));

                    LLImageGL::setManualImage(mTarget, 0, mFormatInternal,
                                 w, h,
                                 mFormatPrimary, mFormatType,
                                 data_in, mAllowCompression);
                    analyzeAlpha(data_in, w, h);
                    stop_glerror();

                    updatePickMask(w, h, data_in);

                    if(mFormatSwapBytes)
                    {
                        glPixelStorei(GL_UNPACK_SWAP_BYTES, 0);
                        stop_glerror();
                    }

                    {
                        LL_PROFILE_GPU_ZONE("generate mip map");
                        glGenerateMipmap(mTarget);
                        alloc_tex_mips(); // <FS:Trish/>
                    }
                    stop_glerror();
                }
            }
            else
            {
                // Create mips by hand
                // ~4x faster than gluBuild2DMipmaps
                S32 width = getWidth(mCurrentDiscardLevel);
                S32 height = getHeight(mCurrentDiscardLevel);
                S32 nummips = mMaxDiscardLevel - mCurrentDiscardLevel + 1;
                S32 w = width, h = height;


                const U8* new_data = 0;
                (void)new_data;

                const U8* prev_mip_data = 0;
                const U8* cur_mip_data = 0;
#ifdef SHOW_ASSERT
                S32 cur_mip_size = 0;
#endif
                mMipLevels = nummips;

                for (int m=0; m<nummips; m++)
                {
                    if (m==0)
                    {
                        cur_mip_data = data_in;
#ifdef SHOW_ASSERT
                        cur_mip_size = width * height * mComponents;
#endif
                    }
                    else
                    {
                        S32 bytes = w * h * mComponents;
#ifdef SHOW_ASSERT
                        llassert(prev_mip_data);
                        llassert(cur_mip_size == bytes*4);
#endif
                        U8* new_data = new(std::nothrow) U8[bytes];
                        if (!new_data)
                        {
                            stop_glerror();

                            if (prev_mip_data)
                            {
                                if (prev_mip_data != cur_mip_data)
                                    delete[] prev_mip_data;
                                prev_mip_data = nullptr;
                            }
                            if (cur_mip_data)
                            {
                                delete[] cur_mip_data;
                                cur_mip_data = nullptr;
                            }

                            mGLTextureCreated = false;
                            return false;
                        }
                        else
                        {

#ifdef SHOW_ASSERT
                            llassert(prev_mip_data);
                            llassert(cur_mip_size == bytes * 4);
#endif

                            LLImageBase::generateMip(prev_mip_data, new_data, w, h, mComponents);
                            cur_mip_data = new_data;
#ifdef SHOW_ASSERT
                            cur_mip_size = bytes;
#endif
                        }

                    }
                    llassert(w > 0 && h > 0 && cur_mip_data);
                    (void)cur_mip_data;
                    {
                        if(mFormatSwapBytes)
                        {
                            glPixelStorei(GL_UNPACK_SWAP_BYTES, 1);
                            stop_glerror();
                        }

                        LLImageGL::setManualImage(mTarget, m, mFormatInternal, w, h, mFormatPrimary, mFormatType, cur_mip_data, mAllowCompression);
                        if (m == 0)
                        {
                            analyzeAlpha(data_in, w, h);
                        }
                        stop_glerror();
                        if (m == 0)
                        {
                            updatePickMask(w, h, cur_mip_data);
                        }

                        if(mFormatSwapBytes)
                        {
                            glPixelStorei(GL_UNPACK_SWAP_BYTES, 0);
                            stop_glerror();
                        }
                    }
                    if (prev_mip_data && prev_mip_data != data_in)
                    {
                        delete[] prev_mip_data;
                    }
                    prev_mip_data = cur_mip_data;
                    w >>= 1;
                    h >>= 1;
                }
                if (prev_mip_data && prev_mip_data != data_in)
                {
                    delete[] prev_mip_data;
                    prev_mip_data = NULL;
                }
            }
        }
        else
        {
            LL_ERRS() << "Compressed Image has mipmaps but data does not (can not auto generate compressed mips)" << LL_ENDL;
        }
    }
    else
    {
        mMipLevels = 0;
        S32 w = getWidth();
        S32 h = getHeight();
        if (is_compressed)
        {
            GLsizei tex_size = (GLsizei)dataFormatBytes(mFormatPrimary, w, h);
            glCompressedTexImage2D(mTarget, 0, mFormatPrimary, w, h, 0, tex_size, (GLvoid *)data_in);
            stop_glerror();
        }
        else
        {
            if(mFormatSwapBytes)
            {
                glPixelStorei(GL_UNPACK_SWAP_BYTES, 1);
                stop_glerror();
            }

            LLImageGL::setManualImage(mTarget, 0, mFormatInternal, w, h,
                         mFormatPrimary, mFormatType, (GLvoid *)data_in, mAllowCompression);
            analyzeAlpha(data_in, w, h);

            updatePickMask(w, h, data_in);

            stop_glerror();

            if(mFormatSwapBytes)
            {
                glPixelStorei(GL_UNPACK_SWAP_BYTES, 0);
                stop_glerror();
            }

        }
    }
    stop_glerror();
    mGLTextureCreated = true;
    return true;
}

U32 type_width_from_pixtype(U32 pixtype)
{
    U32 type_width = 0;
    switch (pixtype)
    {
    case GL_UNSIGNED_BYTE:
    case GL_BYTE:
    case GL_UNSIGNED_INT_8_8_8_8_REV:
        type_width = 1;
        break;
    case GL_UNSIGNED_SHORT:
    case GL_SHORT:
        type_width = 2;
        break;
    case GL_UNSIGNED_INT:
    case GL_INT:
    case GL_FLOAT:
        type_width = 4;
        break;
    default:
        LL_ERRS() << "Unknown type: " << pixtype << LL_ENDL;
    }
    return type_width;
}

bool should_stagger_image_set(bool compressed)
{
#if LL_MESA_HEADLESS
    return false;
#elif LL_LINUX
    return !compressed && on_main_thread() && gGLManager.mIsNVIDIA;
#elif LL_DARWIN
    return !compressed && on_main_thread() && gGLManager.mIsAMD;
#else
    // glTexSubImage2D doesn't work with compressed textures on select tested Nvidia GPUs on Windows 10 -Cosmic,2023-03-08
    // Setting media textures off-thread seems faster when not using sub_image_lines (Nvidia/Windows 10) -Cosmic,2023-03-31
    // <FS:Trish> OpenGL DSA (fe85b9f7a70): AMD uploads whole images
    //return !compressed && on_main_thread() && !gGLManager.mIsIntel;
    return !compressed && on_main_thread() && !gGLManager.mIsIntel && !gGLManager.mIsAMD;
    // </FS:Trish>
#endif
}

// Equivalent to calling glSetSubImage2D(target, miplevel, x_offset, y_offset, width, height, pixformat, pixtype, src), assuming the total width of the image is data_width
// However, instead there are multiple calls to glSetSubImage2D on smaller slices of the image
// <FS:Trish> OpenGL DSA (fe85b9f7a70): the texture name for glTextureSubImage2D
//void sub_image_lines(U32 target, S32 miplevel, S32 x_offset, S32 y_offset, S32 width, S32 height, U32 pixformat, U32 pixtype, const U8* src, S32 data_width)
void sub_image_lines(U32 target, LLGLuint texname, S32 miplevel, S32 x_offset, S32 y_offset, S32 width, S32 height, U32 pixformat, U32 pixtype, const U8* src, S32 data_width)
// </FS:Trish>
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;

    LL_PROFILE_ZONE_NUM(width);
    LL_PROFILE_ZONE_NUM(height);

    U32 components = LLImageGL::dataFormatComponents(pixformat);
    U32 type_width = type_width_from_pixtype(pixtype);

    const U32 line_width = data_width * components * type_width;
    const U32 y_offset_end = y_offset + height;

    if (width == data_width && height % 32 == 0)
    {
        LL_PROFILE_ZONE_NAMED_CATEGORY_TEXTURE("subimage - batched lines");

        // full width, batch multiple lines at a time
        // set batch size based on width
        U32 batch_size = 32;

        if (width > 1024)
        {
            batch_size = 8;
        }
        else if (width > 512)
        {
            batch_size = 16;
        }

        // full width texture, do 32 lines at a time
        for (U32 y_pos = y_offset; y_pos < y_offset_end; y_pos += batch_size)
        {
            // If this keeps crashing, pass down data_size, looks like it is using
            // imageraw->getData(); for data, but goes way over allocated size limit
            // <FS:Trish> OpenGL DSA (fe85b9f7a70)
            //glTexSubImage2D(target, miplevel, x_offset, y_pos, width, batch_size, pixformat, pixtype, src);
            if (gGLManager.mHasDSA && texname != 0)
            {
                glTextureSubImage2D(texname, miplevel, x_offset, y_pos, width, batch_size, pixformat, pixtype, src);
            }
            else
            {
                glTexSubImage2D(target, miplevel, x_offset, y_pos, width, batch_size, pixformat, pixtype, src);
            }
            // </FS:Trish>
            src += line_width * batch_size;
        }
    }
    else
    {
        // partial width or strange height
        for (U32 y_pos = y_offset; y_pos < y_offset_end; y_pos += 1)
        {
            // If this keeps crashing, pass down data_size, looks like it is using
            // imageraw->getData(); for data, but goes way over allocated size limit
            // <FS:Trish> OpenGL DSA (fe85b9f7a70)
            //glTexSubImage2D(target, miplevel, x_offset, y_pos, width, 1, pixformat, pixtype, src);
            if (gGLManager.mHasDSA && texname != 0)
            {
                glTextureSubImage2D(texname, miplevel, x_offset, y_pos, width, 1, pixformat, pixtype, src);
            }
            else
            {
                glTexSubImage2D(target, miplevel, x_offset, y_pos, width, 1, pixformat, pixtype, src);
            }
            // </FS:Trish>
            src += line_width;
        }
    }
}

bool LLImageGL::setSubImage(const U8* datap, S32 data_width, S32 data_height, S32 x_pos, S32 y_pos, S32 width, S32 height, bool force_fast_update /* = false */, LLGLuint use_name)
{
    // <FS:Trish> FSPerfGPUDrivenPBRBindless: changes part of it and may rebuild mipmaps, so a locked texture
    // moves to a copy first
    if (!use_name)
    {
        fsMakeWritable(true);
    }
    // </FS:Trish>
    LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;
    if (!width || !height)
    {
        return true;
    }
    LLGLuint tex_name = use_name != 0 ? use_name : mTexName;
    if (0 == tex_name)
    {
        // *TODO: Re-enable warning?  Ran into thread locking issues? DK 2011-02-18
        //LL_WARNS() << "Setting subimage on image without GL texture" << LL_ENDL;
        return false;
    }
    if (datap == NULL)
    {
        // *TODO: Re-enable warning?  Ran into thread locking issues? DK 2011-02-18
        //LL_WARNS() << "Setting subimage on image with NULL datap" << LL_ENDL;
        return false;
    }

    // HACK: allow the caller to explicitly force the fast path (i.e. using glTexSubImage2D here instead of calling setImage) even when updating the full texture.
    if (!force_fast_update && x_pos == 0 && y_pos == 0 && width == getWidth() && height == getHeight() && data_width == width && data_height == height)
    {
        setImage(datap, false, tex_name);
    }
    else
    {
        if (mUseMipMaps)
        {
            dump();
            LL_ERRS() << "setSubImage called with mipmapped image (not supported)" << LL_ENDL;
        }
        llassert_always(mCurrentDiscardLevel == 0);
        llassert_always(x_pos >= 0 && y_pos >= 0);

        if (((x_pos + width) > getWidth()) ||
            (y_pos + height) > getHeight())
        {
            dump();
            LL_ERRS() << "Subimage not wholly in target image!"
                   << " x_pos " << x_pos
                   << " y_pos " << y_pos
                   << " width " << width
                   << " height " << height
                   << " getWidth() " << getWidth()
                   << " getHeight() " << getHeight()
                   << LL_ENDL;
        }

        if ((x_pos + width) > data_width ||
            (y_pos + height) > data_height)
        {
            dump();
            LL_ERRS() << "Subimage not wholly in source image!"
                   << " x_pos " << x_pos
                   << " y_pos " << y_pos
                   << " width " << width
                   << " height " << height
                   << " source_width " << data_width
                   << " source_height " << data_height
                   << LL_ENDL;
        }


        glPixelStorei(GL_UNPACK_ROW_LENGTH, data_width);
        stop_glerror();

        if(mFormatSwapBytes)
        {
            glPixelStorei(GL_UNPACK_SWAP_BYTES, 1);
            stop_glerror();
        }

        const U8* sub_datap = datap + (y_pos * data_width + x_pos) * getComponents();
        // Update the GL texture
        bool res = gGL.getTexUnit(0)->bindManual(mBindTarget, tex_name);
        if (!res) LL_ERRS() << "LLImageGL::setSubImage(): bindTexture failed" << LL_ENDL;
        stop_glerror();

        const bool use_sub_image = should_stagger_image_set(isCompressed());
        if (!use_sub_image)
        {
            // <FS:Trish> OpenGL DSA (fe85b9f7a70)
            //// *TODO: Why does this work here, in setSubImage, but not in
            //// setManualImage? Maybe because it only gets called with the
            //// dimensions of the full image?  Or because the image is never
            //// compressed?
            //glTexSubImage2D(mTarget, 0, x_pos, y_pos, width, height, mFormatPrimary, mFormatType, sub_datap);
            if (gGLManager.mHasDSA)
            {
                glTextureSubImage2D(tex_name, 0, x_pos, y_pos, width, height, mFormatPrimary, mFormatType, sub_datap);
            }
            else
            {
                glTexSubImage2D(mTarget, 0, x_pos, y_pos, width, height, mFormatPrimary, mFormatType, sub_datap);
            }
            // </FS:Trish>
        }
        else
        {
            // <FS:Trish> OpenGL DSA (fe85b9f7a70)
            //sub_image_lines(mTarget, 0, x_pos, y_pos, width, height, mFormatPrimary, mFormatType, sub_datap, data_width);
            sub_image_lines(mTarget, tex_name, 0, x_pos, y_pos, width, height, mFormatPrimary, mFormatType, sub_datap, data_width);
            // </FS:Trish>
        }
        gGL.getTexUnit(0)->disable();
        stop_glerror();

        if(mFormatSwapBytes)
        {
            glPixelStorei(GL_UNPACK_SWAP_BYTES, 0);
            stop_glerror();
        }

        glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
        stop_glerror();
        mGLTextureCreated = true;
    }
    return true;
}

bool LLImageGL::setSubImage(const LLImageRaw* imageraw, S32 x_pos, S32 y_pos, S32 width, S32 height, bool force_fast_update /* = false */, LLGLuint use_name)
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;
    return setSubImage(imageraw->getData(), imageraw->getWidth(), imageraw->getHeight(), x_pos, y_pos, width, height, force_fast_update, use_name);
}

// Copy sub image from frame buffer
bool LLImageGL::setSubImageFromFrameBuffer(S32 fb_x, S32 fb_y, S32 x_pos, S32 y_pos, S32 width, S32 height)
{
    if (gGL.getTexUnit(0)->bind(this, false, true))
    {
        glCopyTexSubImage2D(GL_TEXTURE_2D, 0, fb_x, fb_y, x_pos, y_pos, width, height);
        mGLTextureCreated = true;
        stop_glerror();
        return true;
    }
    else
    {
        return false;
    }
}

// static
// <FS:Trish> OpenGL DSA (fe85b9f7a70): glCreateTextures needs the target
//void LLImageGL::generateTextures(S32 numTextures, U32 *textures)
void LLImageGL::generateTextures(S32 numTextures, U32 *textures, LLGLenum target)
// </FS:Trish>
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;

    // <FS:Trish> OpenGL DSA (fe85b9f7a70)
    // Do not pool glCreateTextures. Unlike glGenTextures which just reserves names,
    // glCreateTextures fully instantiates the texture objects in the driver. Creating
    // 1024 objects at once can cause severe driver instability and heap corruption.
    if (gGLManager.mHasDSA)
    {
        glCreateTextures(target, numTextures, textures);
        return;
    }
    // </FS:Trish>

    static constexpr U32 pool_size = 1024;
    static thread_local U32 name_pool[pool_size]; // pool of texture names
    static thread_local U32 name_count = 0; // number of available names in the pool

    if (name_count == 0)
    {
        LL_PROFILE_ZONE_NAMED_CATEGORY_TEXTURE("iglgt - reup pool");
        // pool is emtpy, refill it
        glGenTextures(pool_size, name_pool);
        name_count = pool_size;
    }

    if ((U32)numTextures <= name_count)
    {
        //copy teture names off the end of the pool
        memcpy(textures, name_pool + name_count - numTextures, sizeof(U32) * numTextures);
        name_count -= numTextures;
    }
    else
    {
        LL_PROFILE_ZONE_NAMED_CATEGORY_TEXTURE("iglgt - pool miss");
        glGenTextures(numTextures, textures);
    }
}

constexpr int DELETE_DELAY = 3; // number of frames to wait before deleting textures
static std::vector<U32> sFreeList[DELETE_DELAY+1];

// static
void LLImageGL::updateClass()
{
    sFrameCount++;

    // wait a few frames before actually deleting the textures to avoid
    // synchronization issues with the GPU
    // <FS:Trish> In fact (sFrameCount+3) % 4 is (sFrameCount-1) % 4, the list deleteTextures filled during
    // the frame that just ended: a name is deleted at the start of the next frame, about one frame later.
    // GL keeps a deleted texture alive for the draws that bound it, so that is enough for them; a texture
    // with bindless handles is retired behind a GPU fence instead (below).
    // </FS:Trish>
    U32 idx = (sFrameCount+DELETE_DELAY) % (DELETE_DELAY+1);

    if (!sFreeList[idx].empty())
    {
        // <FS:Trish> FSPerfGPUDrivenPBRBindless: forget the handles of textures going away, their names get reused.
        // Their handles are retired (FSGLRetire: released once the GPU has finished the frames that may sample
        // them), and so are the locked textures themselves, after their handles: deleting one now freed memory
        // frames still in flight read through a handle (a GPU page fault).
        if (sFSTextureUnlock)
        {
            for (U32 name : sFreeList[idx])
            {
                fsUnlockTexture(name);
            }
        }
        if (sFSAnyLocked.load(std::memory_order_relaxed))
        {
            std::vector<U32>& names = sFreeList[idx];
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
        // </FS:Trish>
        free_tex_images((GLsizei) sFreeList[idx].size(), sFreeList[idx].data());
        glDeleteTextures((GLsizei)sFreeList[idx].size(), sFreeList[idx].data());
        // <FS:Trish> Deleting a bound texture silently unbinds it and its name can be reused,
        // so bindFast must not trust what it bound before
        gGL.invalidateFastBinds();
        // </FS:Trish>
        sFreeList[idx].resize(0);
    }
    FSGLRetire::frame(); // <FS:Trish/> a fence after what was retired, and the release of what earlier fences cleared
}

// static
void LLImageGL::deleteTextures(S32 numTextures, const U32 *textures)
{
    if (gGLManager.mInited)
    {
        LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;
        U32 idx = sFrameCount % (DELETE_DELAY+1);
        for (S32 i = 0; i < numTextures; ++i)
        {
            sFreeList[idx].push_back(textures[i]);
        }
        // <FS:Trish> FSPerfGPUDrivenPBRBindless: no image holds these any more (still locked until deleted)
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
        // </FS:Trish>
    }
}

// static
void LLImageGL::setManualImage(U32 target, S32 miplevel, S32 intformat, S32 width, S32 height, U32 pixformat, U32 pixtype, const void* pixels, bool allow_compression)
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;
    if (LLRender::sGLCoreProfile)
    {
        LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;
        if (gGLManager.mGLVersion >= CONVERSION_SCRATCH_BUFFER_GL_VERSION)
        {
            if (pixformat == GL_ALPHA)
            { //GL_ALPHA is deprecated, convert to RGBA
                const GLint mask[] = { GL_ZERO, GL_ZERO, GL_ZERO, GL_RED };
                glTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_RGBA, mask);
                pixformat = GL_RED;
                intformat = GL_R8;
            }

            if (pixformat == GL_LUMINANCE)
            { //GL_LUMINANCE is deprecated, convert to GL_RGBA
                const GLint mask[] = { GL_RED, GL_RED, GL_RED, GL_ONE };
                glTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_RGBA, mask);
                pixformat = GL_RED;
                intformat = GL_R8;
            }

            if (pixformat == GL_LUMINANCE_ALPHA)
            { //GL_LUMINANCE_ALPHA is deprecated, convert to RGBA
                const GLint mask[] = { GL_RED, GL_RED, GL_RED, GL_GREEN };
                glTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_RGBA, mask);
                pixformat = GL_RG;
                intformat = GL_RG8;
            }
        }
        else
        {
            if (pixformat == GL_ALPHA && pixtype == GL_UNSIGNED_BYTE)
            { //GL_ALPHA is deprecated, convert to RGBA
                if (pixels != nullptr)
                {
                    U32 pixel_count = (U32)(width * height);
                    for (U32 i = 0; i < pixel_count; i++)
                    {
                        U8* pix = (U8*)&sManualScratch[i];
                        pix[0] = pix[1] = pix[2] = 0;
                        pix[3] = ((U8*)pixels)[i];
                    }

                    pixels = sManualScratch;
                }

                pixformat = GL_RGBA;
                intformat = GL_RGBA8;
            }

            if (pixformat == GL_LUMINANCE_ALPHA && pixtype == GL_UNSIGNED_BYTE)
            { //GL_LUMINANCE_ALPHA is deprecated, convert to RGBA
                if (pixels != nullptr)
                {
                    U32 pixel_count = (U32)(width * height);
                    for (U32 i = 0; i < pixel_count; i++)
                    {
                        U8 lum = ((U8*)pixels)[i * 2 + 0];
                        U8 alpha = ((U8*)pixels)[i * 2 + 1];

                        U8* pix = (U8*)&sManualScratch[i];
                        pix[0] = pix[1] = pix[2] = lum;
                        pix[3] = alpha;
                    }

                    pixels = sManualScratch;
                }

                pixformat = GL_RGBA;
                intformat = GL_RGBA8;
            }

            if (pixformat == GL_LUMINANCE && pixtype == GL_UNSIGNED_BYTE)
            { //GL_LUMINANCE_ALPHA is deprecated, convert to RGB
                if (pixels != nullptr)
                {
                    U32 pixel_count = (U32)(width * height);
                    for (U32 i = 0; i < pixel_count; i++)
                    {
                        U8 lum = ((U8*)pixels)[i];

                        U8* pix = (U8*)&sManualScratch[i];
                        pix[0] = pix[1] = pix[2] = lum;
                        pix[3] = 255;
                    }

                    pixels = sManualScratch;
                }
                pixformat = GL_RGBA;
                intformat = GL_RGB8;
            }
        }
    }

    const bool compress = LLImageGL::sCompressTextures && allow_compression;
    if (compress)
    {
        switch (intformat)
        {
        case GL_RED:
        case GL_R8:
            intformat = GL_COMPRESSED_RED;
            break;
        case GL_RG:
        case GL_RG8:
            intformat = GL_COMPRESSED_RG;
            break;
        case GL_RGB:
        case GL_RGB8:
            intformat = GL_COMPRESSED_RGB;
            break;
        case GL_SRGB:
        case GL_SRGB8:
            intformat = GL_COMPRESSED_SRGB;
            break;
        case GL_RGBA:
        case GL_RGBA8:
            intformat = GL_COMPRESSED_RGBA;
            break;
        case GL_SRGB_ALPHA:
        case GL_SRGB8_ALPHA8:
            intformat = GL_COMPRESSED_SRGB_ALPHA;
            break;
        case GL_LUMINANCE:
        case GL_LUMINANCE8:
            intformat = GL_COMPRESSED_LUMINANCE;
            break;
        case GL_LUMINANCE_ALPHA:
        case GL_LUMINANCE8_ALPHA8:
            intformat = GL_COMPRESSED_LUMINANCE_ALPHA;
            break;
        case GL_ALPHA:
        case GL_ALPHA8:
            intformat = GL_COMPRESSED_ALPHA;
            break;
        default:
            LL_WARNS() << "Could not compress format: " << std::hex << intformat << std::dec << LL_ENDL;
            break;
        }
    }

    stop_glerror();
    {
        LL_PROFILE_ZONE_NAMED_CATEGORY_TEXTURE("glTexImage2D");
        LL_PROFILE_ZONE_NUM(width);
        LL_PROFILE_ZONE_NUM(height);

        // <FS:Trish> Only a new base level replaces the texture; further levels add to it
        //free_cur_tex_image();
        if (miplevel == 0)
        {
            free_cur_tex_image();
        }
        // </FS:Trish>
        const bool use_sub_image = should_stagger_image_set(compress);
        // <FS:Trish> FSPerfTextureUploadPBO: copy into the upload ring and let the driver DMA it
        //if (!use_sub_image)
        if (!compress && FSTextureUpload::texImage2D(target, miplevel, intformat, width, height, pixformat, pixtype, pixels))
        {
        }
        else if (!use_sub_image)
        // </FS:Trish>
        {
            LL_PROFILE_ZONE_NAMED("glTexImage2D alloc + copy");
            glTexImage2D(target, miplevel, intformat, width, height, 0, pixformat, pixtype, pixels);
        }
        else
        {
            // break up calls to a manageable size for the GL command buffer
            {
                LL_PROFILE_ZONE_NAMED("glTexImage2D alloc");
                glTexImage2D(target, miplevel, intformat, width, height, 0, pixformat, pixtype, nullptr);
            }

            U8* src = (U8*)(pixels);
            if (src)
            {
                LL_PROFILE_ZONE_NAMED("glTexImage2D copy");
                // <FS:Trish> OpenGL DSA (fe85b9f7a70)
                //sub_image_lines(target, miplevel, 0, 0, width, height, pixformat, pixtype, src, width);
                sub_image_lines(target, 0, miplevel, 0, 0, width, height, pixformat, pixtype, src, width);
                // </FS:Trish>
            }
        }
        //alloc_tex_image(width, height, intformat, 1);
        alloc_tex_image(width, height, intformat, 1, miplevel > 0); // <FS:Trish/>
    }
    stop_glerror();
}

//create an empty GL texture: just create a texture name
//the texture is assiciate with some image by calling glTexImage outside LLImageGL
bool LLImageGL::createGLTexture()
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;
    checkActiveThread();

    if (gGLManager.mIsDisabled)
    {
        LL_WARNS() << "Trying to create a texture while GL is disabled!" << LL_ENDL;
        return false;
    }

    mGLTextureCreated = false ; //do not save this texture when gl is destroyed.

    llassert(gGLManager.mInited);
    stop_glerror();

    if(mTexName)
    {
        LLImageGL::deleteTextures(1, (reinterpret_cast<GLuint*>(&mTexName))) ;
        mTexName = 0;
    }


    // <FS:Trish> OpenGL DSA (fe85b9f7a70): glCreateTextures needs the target
    //LLImageGL::generateTextures(1, &mTexName);
    LLImageGL::generateTextures(1, &mTexName, mTarget);
    // </FS:Trish>
    stop_glerror();
    if (!mTexName)
    {
        LL_WARNS() << "LLImageGL::createGLTexture failed to make an empty texture" << LL_ENDL;
        return false;
    }

    return true ;
}

bool LLImageGL::createGLTexture(S32 discard_level, const LLImageRaw* imageraw, S32 usename/*=0*/, bool to_create, S32 category, bool defer_copy, LLGLuint* tex_name)
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;
    checkActiveThread();

    if (gGLManager.mIsDisabled)
    {
        LL_WARNS() << "Trying to create a texture while GL is disabled!" << LL_ENDL;
        return false;
    }

    llassert(gGLManager.mInited);
    stop_glerror();

    if (!imageraw || imageraw->isBufferInvalid())
    {
        LL_WARNS() << "Trying to create a texture from invalid image data" << LL_ENDL;
        mGLTextureCreated = false;
        return false;
    }

    if (discard_level < 0)
    {
        llassert(mCurrentDiscardLevel >= 0);
        discard_level = mCurrentDiscardLevel;
    }
    discard_level = llmin(discard_level, MAX_DISCARD_LEVEL);

    // Actual image width/height = raw image width/height * 2^discard_level
    S32 raw_w = imageraw->getWidth() ;
    S32 raw_h = imageraw->getHeight() ;

    S32 w = raw_w << discard_level;
    S32 h = raw_h << discard_level;

    // setSize may call destroyGLTexture if the size does not match
    if (!setSize(w, h, imageraw->getComponents(), discard_level))
    {
        LL_WARNS() << "Trying to create a texture with incorrect dimensions!" << LL_ENDL;
        mGLTextureCreated = false;
        return false;
    }

    if (mHasExplicitFormat &&
        ((mFormatPrimary == GL_RGBA && mComponents < 4) ||
         (mFormatPrimary == GL_RGB  && mComponents < 3)))

    {
        LL_WARNS()  << "Incorrect format: " << std::hex << mFormatPrimary << " components: " << (U32)mComponents <<  LL_ENDL;
        mHasExplicitFormat = false;
    }

    if( !mHasExplicitFormat )
    {
        switch (mComponents)
        {
        case 1:
            // Use luminance alpha (for fonts)
            mFormatInternal = GL_LUMINANCE8;
            mFormatPrimary = GL_LUMINANCE;
            mFormatType = GL_UNSIGNED_BYTE;
            break;
        case 2:
            // Use luminance alpha (for fonts)
            mFormatInternal = GL_LUMINANCE8_ALPHA8;
            mFormatPrimary = GL_LUMINANCE_ALPHA;
            mFormatType = GL_UNSIGNED_BYTE;
            break;
        case 3:
            mFormatInternal = GL_RGB8;
            mFormatPrimary = GL_RGB;
            mFormatType = GL_UNSIGNED_BYTE;
            break;
        case 4:
            mFormatInternal = GL_RGBA8;
            mFormatPrimary = GL_RGBA;
            mFormatType = GL_UNSIGNED_BYTE;
            break;
        default:
            LL_ERRS() << "Bad number of components for texture: " << (U32)getComponents() << LL_ENDL;
        }

        calcAlphaChannelOffsetAndStride() ;
    }

    if(!to_create) //not create a gl texture
    {
        destroyGLTexture();
        mCurrentDiscardLevel = discard_level;
        mLastBindTime = sLastFrameTime;
        mGLTextureCreated = false;
        return true ;
    }

    setCategory(category);
    const U8* rawdata = imageraw->getData();
    // <FS:Trish> Let setImage() use the decoder's alpha analysis and pick mask if they match this data
    //return createGLTexture(discard_level, rawdata, false, usename, defer_copy, tex_name);
    mUploadAlphaInfo = imageraw->getAlphaInfo();
    bool res = createGLTexture(discard_level, rawdata, false, usename, defer_copy, tex_name);
    mUploadAlphaInfo = nullptr;
    return res;
    // </FS:Trish>
}

// <FS:Trish>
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
// </FS:Trish>

bool LLImageGL::createGLTexture(S32 discard_level, const U8* data_in, bool data_hasmips, S32 usename, bool defer_copy, LLGLuint* tex_name)
// Call with void data, vmem is allocated but unitialized
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;
    LL_PROFILE_GPU_ZONE("createGLTexture");
    checkActiveThread();

    bool main_thread = on_main_thread();

    if (defer_copy)
    {
        data_in = nullptr;
    }
    else
    {
        llassert(data_in);
    }

    stop_glerror();

    if (discard_level < 0)
    {
        llassert(mCurrentDiscardLevel >= 0);
        discard_level = mCurrentDiscardLevel;
    }
    discard_level = llclamp(discard_level, 0, (S32)mMaxDiscardLevel);
    discard_level = llmin(discard_level, MAX_DISCARD_LEVEL);

    if (main_thread // <--- always force creation of new_texname when not on main thread ...
        && !defer_copy // <--- ... or defer copy is set
        && mTexName != 0 && discard_level == mCurrentDiscardLevel)
    {
        LL_PROFILE_ZONE_NAMED_CATEGORY_TEXTURE("cglt - early setImage");
        // This will only be true if the size has not changed
        if (tex_name != nullptr)
        {
            *tex_name = mTexName;
        }
        // <FS:Trish> FSRenderTextureCompress: new pixels
        //return setImage(data_in, data_hasmips);
        const bool set = setImage(data_in, data_hasmips);
        if (set)
        {
            fsNoteNewTexture();
        }
        return set;
        // </FS:Trish>
    }

    GLuint old_texname = mTexName;
    GLuint new_texname = 0;
    if (usename != 0)
    {
        llassert(main_thread);
        new_texname = usename;
    }
    else
    {
        // <FS:Trish> OpenGL DSA (fe85b9f7a70): glCreateTextures needs the target
        //LLImageGL::generateTextures(1, &new_texname);
        LLImageGL::generateTextures(1, &new_texname, mTarget);
        // </FS:Trish>
        {
            gGL.getTexUnit(0)->bind(this, false, false, new_texname);
            glTexParameteri(LLTexUnit::getInternalType(mBindTarget), GL_TEXTURE_BASE_LEVEL, 0);
            glTexParameteri(LLTexUnit::getInternalType(mBindTarget), GL_TEXTURE_MAX_LEVEL, mMaxDiscardLevel - discard_level);
        }
    }

    if (tex_name != nullptr)
    {
        *tex_name = new_texname;
    }

    if (mUseMipMaps)
    {
        mAutoGenMips = true;
    }

    // <FS:Trish> FSVRAMPagingRecovery: fsRelocate waits for syncTexName (syncToMainThread)
    const bool fs_thread_upload = !main_thread && !defer_copy;
    if (fs_thread_upload)
    {
        mFSThreadUploads.fetch_add(1, std::memory_order_acq_rel);
    }
    // </FS:Trish>
    mCurrentDiscardLevel = discard_level;

    {
        LL_PROFILE_ZONE_NAMED_CATEGORY_TEXTURE("cglt - late setImage");
        if (!setImage(data_in, data_hasmips, new_texname))
        {
            // <FS:Trish> FSVRAMPagingRecovery: no syncTexName follows
            if (fs_thread_upload)
            {
                mFSThreadUploads.fetch_sub(1, std::memory_order_acq_rel);
            }
            // </FS:Trish>
            return false;
        }
    }

    // Set texture options to our defaults.
    gGL.getTexUnit(0)->setHasMipMaps(mHasMipMaps);
    gGL.getTexUnit(0)->setTextureAddressMode(mAddressMode);
    gGL.getTexUnit(0)->setTextureFilteringOption(mFilterOption);

    // things will break if we don't unbind after creation
    gGL.getTexUnit(0)->unbind(mBindTarget);

    //if we're on the image loading thread, be sure to delete old_texname and update mTexName on the main thread
    if (!defer_copy)
    {
        if (!main_thread)
        {
            syncToMainThread(new_texname, true); // <FS:Trish/> FSVRAMPagingRecovery: counted in mFSThreadUploads
        }
        else
        {
            //not on background thread, immediately set mTexName
            if (old_texname != 0 && old_texname != new_texname)
            {
                LLImageGL::deleteTextures(1, &old_texname);
            }
            mTexName = new_texname;
            // <FS:Trish> FSPerfGPUDrivenPBRBindless: a fresh texture made the usual way can have a handle again
            if (new_texname != old_texname)
            {
                mFSNoBindlessUntil = 0.f;
            }
            fsNoteNewTexture();     // FSRenderTextureCompress
            // </FS:Trish>
        }
    }


    mTextureMemory = (S64Bytes)getMipBytes(mCurrentDiscardLevel);

    // mark this as bound at this point, so we don't throw it out immediately
    mLastBindTime = sLastFrameTime;

    checkActiveThread();
    return true;
}

// <FS:Trish> fs_counted
//void LLImageGL::syncToMainThread(LLGLuint new_tex_name)
void LLImageGL::syncToMainThread(LLGLuint new_tex_name, bool fs_counted)
// </FS:Trish>
{
    LL_PROFILE_ZONE_SCOPED;
    llassert(!on_main_thread());

    {
        LL_PROFILE_ZONE_NAMED_CATEGORY_TEXTURE("cglt - sync");
        if (gGLManager.mIsNVIDIA)
        {
            // wait for texture upload to finish before notifying main thread
            // upload is complete
            auto sync = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
            glFlush();
            glClientWaitSync(sync, 0, GL_TIMEOUT_IGNORED);
            glDeleteSync(sync);
        }
        else
        {
            // post a sync to the main thread (will execute before tex name swap lambda below)
            // glFlush calls here are partly superstitious and partly backed by observation
            // on AMD hardware
            glFlush();
            auto sync = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
            glFlush();
            LL::WorkQueue::postMaybe(
                mMainQueue,
                [=]()
                {
                    LL_PROFILE_ZONE_NAMED_CATEGORY_TEXTURE("cglt - wait sync");
                    {
                        LL_PROFILE_ZONE_NAMED_CATEGORY_TEXTURE("glWaitSync");
                        glWaitSync(sync, 0, GL_TIMEOUT_IGNORED);
                    }
                    {
                        LL_PROFILE_ZONE_NAMED_CATEGORY_TEXTURE("glDeleteSync");
                        glDeleteSync(sync);
                    }
                });
        }
    }

    ref();
    LL::WorkQueue::postMaybe(
        mMainQueue,
        [=, this]()
        {
            LL_PROFILE_ZONE_NAMED_CATEGORY_TEXTURE("cglt - delete callback");
            syncTexName(new_tex_name);
            if (fs_counted) // <FS:Trish/> FSVRAMPagingRecovery
            {
                mFSThreadUploads.fetch_sub(1, std::memory_order_acq_rel);
            }
            unref();
        });

    LL_PROFILER_GPU_COLLECT;
}


void LLImageGL::syncTexName(LLGLuint texname)
{
    if (texname != 0)
    {
        if (mTexName != 0 && mTexName != texname)
        {
            LLImageGL::deleteTextures(1, &mTexName);
            mFSNoBindlessUntil = 0.f; // <FS:Trish/> FSPerfGPUDrivenPBRBindless: a fresh texture can have a handle again
        }
        mTexName = texname;
        fsNoteNewTexture(); // <FS:Trish/> FSRenderTextureCompress
    }
}

bool LLImageGL::readBackRaw(S32 discard_level, LLImageRaw* imageraw, bool compressed_ok) const
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;

    if (discard_level < 0)
    {
        discard_level = mCurrentDiscardLevel;
    }

    if (mTexName == 0 || discard_level < mCurrentDiscardLevel || discard_level > mMaxDiscardLevel )
    {
        return false;
    }

    S32 gl_discard = discard_level - mCurrentDiscardLevel;

    //explicitly unbind texture
    gGL.getTexUnit(0)->unbind(mBindTarget);
    llverify(gGL.getTexUnit(0)->bindManual(mBindTarget, mTexName));

    //debug code, leave it there commented.
    //checkTexSize() ;

    LLGLint glwidth = 0;
    glGetTexLevelParameteriv(mTarget, gl_discard, GL_TEXTURE_WIDTH, (GLint*)&glwidth);
    if (glwidth == 0)
    {
        // No mip data smaller than current discard level
        return false;
    }

    S32 width = getWidth(discard_level);
    S32 height = getHeight(discard_level);
    S32 ncomponents = getComponents();
    if (ncomponents == 0)
    {
        return false;
    }
    if(width < glwidth)
    {
        LL_WARNS() << "texture size is smaller than it should be." << LL_ENDL ;
        LL_WARNS() << "width: " << width << " glwidth: " << glwidth << " mWidth: " << mWidth <<
            " mCurrentDiscardLevel: " << (S32)mCurrentDiscardLevel << " discard_level: " << (S32)discard_level << LL_ENDL ;
        return false ;
    }

    if (width <= 0 || width > 2048 || height <= 0 || height > 2048 || ncomponents < 1 || ncomponents > 4)
    {
        LL_ERRS() << llformat("LLImageGL::readBackRaw: bogus params: %d x %d x %d",width,height,ncomponents) << LL_ENDL;
    }

    LLGLint is_compressed = 0;
    if (compressed_ok)
    {
        glGetTexLevelParameteriv(mTarget, gl_discard, GL_TEXTURE_COMPRESSED, (GLint*)&is_compressed);
    }

    //-----------------------------------------------------------------------------------------------
    GLenum error ;
    while((error = glGetError()) != GL_NO_ERROR)
    {
        LL_WARNS() << "GL Error happens before reading back texture. Error code: " << error << LL_ENDL ;
    }
    //-----------------------------------------------------------------------------------------------

    LLImageDataLock lock(imageraw);

    if (is_compressed)
    {
        LLGLint glbytes;
        glGetTexLevelParameteriv(mTarget, gl_discard, GL_TEXTURE_COMPRESSED_IMAGE_SIZE, (GLint*)&glbytes);
        if(!imageraw->allocateDataSize(width, height, ncomponents, glbytes))
        {
            constexpr S64 MAX_GL_BYTES = 2048 * 2048;
            if (glbytes > 0 && glbytes <= MAX_GL_BYTES)
            {
                LLError::LLUserWarningMsg::showOutOfMemory();
                LL_ERRS() << "Memory allocation failed for reading back texture. Data size: " << glbytes << LL_ENDL;
            }
            else
            {
                LL_WARNS() << "Memory allocation failed for reading back texture. Data size is: " << glbytes << LL_ENDL;
                LL_WARNS() << "width: " << width << "height: " << height << "components: " << ncomponents << LL_ENDL;
            }
            return false ;
        }

        glGetCompressedTexImage(mTarget, gl_discard, (GLvoid*)(imageraw->getData()));
        //stop_glerror();
    }
    else
    {
        if(!imageraw->allocateDataSize(width, height, ncomponents))
        {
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
            return false ;
        }

        glGetTexImage(GL_TEXTURE_2D, gl_discard, mFormatPrimary, mFormatType, (GLvoid*)(imageraw->getData()));
        //stop_glerror();
        fsRestoreNormalZ(imageraw); // <FS:Trish/> FSRenderTextureCompress
    }

    //-----------------------------------------------------------------------------------------------
    if((error = glGetError()) != GL_NO_ERROR)
    {
        LL_WARNS() << "GL Error happens after reading back texture. Error code: " << error << LL_ENDL ;
        imageraw->deleteData() ;

        while((error = glGetError()) != GL_NO_ERROR)
        {
            LL_WARNS() << "GL Error happens after reading back texture. Error code: " << error << LL_ENDL ;
        }

        return false ;
    }
    //-----------------------------------------------------------------------------------------------

    return true ;
}

// <FS:Trish> Asynchronous readbacks, see fsReadBackRawAsync(). The render thread is Windows only.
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
// </FS:Trish>

void LLImageGL::destroyGLTexture()
{
    checkActiveThread();

    // <FS:Trish> a readback of the old texture must not be taken for one of a new texture with the same name
    // (main thread only: that is where fsReadBackRawAsync reads them)
    if (on_main_thread())
    {
        mFSReadback.reset();
        mFSReadbackFailedName = 0;
    }
    // </FS:Trish>

    if (mTexName != 0)
    {
        if(mTextureMemory != S64Bytes(0))
        {
            mTextureMemory = (S64Bytes)0;
        }

        LLImageGL::deleteTextures(1, &mTexName);
        mCurrentDiscardLevel = -1 ; //invalidate mCurrentDiscardLevel.
        mTexName = 0;
        mGLTextureCreated = false ;
    }

    // Invalidate pending jobs
    ++mAlphaAnalysisSerial;
}

//force to invalidate the gl texture, most likely a sculpty texture
void LLImageGL::forceToInvalidateGLTexture()
{
    checkActiveThread();
    if (mTexName != 0)
    {
        destroyGLTexture();
    }
    else
    {
        mCurrentDiscardLevel = -1 ; //invalidate mCurrentDiscardLevel.
    }
}

//----------------------------------------------------------------------------

void LLImageGL::setAddressMode(LLTexUnit::eTextureAddressMode mode)
{
    if (mAddressMode != mode)
    {
        mTexOptionsDirty = true;
        mAddressMode = mode;
    }

    if (gGL.getTexUnit(gGL.getCurrentTexUnitIndex())->getCurrTexture() == mTexName)
    {
        gGL.getTexUnit(gGL.getCurrentTexUnitIndex())->setTextureAddressMode(mode);
        mTexOptionsDirty = false;
    }
}

void LLImageGL::setFilteringOption(LLTexUnit::eTextureFilterOptions option)
{
    if (mFilterOption != option)
    {
        mTexOptionsDirty = true;
        mFilterOption = option;
    }

    if (mTexName != 0 && gGL.getTexUnit(gGL.getCurrentTexUnitIndex())->getCurrTexture() == mTexName)
    {
        gGL.getTexUnit(gGL.getCurrentTexUnitIndex())->setTextureFilteringOption(option);
        mTexOptionsDirty = false;
        stop_glerror();
    }
}

bool LLImageGL::getIsResident(bool test_now)
{
    if (test_now)
    {
        if (mTexName != 0)
        {
            mIsResident = true;
        }
        else
        {
            mIsResident = false;
        }
    }

    return mIsResident;
}

S32 LLImageGL::getHeight(S32 discard_level) const
{
    if (discard_level < 0)
    {
        discard_level = llmax(mCurrentDiscardLevel, 0);
    }
    S32 height = mHeight >> discard_level;
    if (height < 1) height = 1;
    return height;
}

S32 LLImageGL::getWidth(S32 discard_level) const
{
    if (discard_level < 0)
    {
        discard_level = llmax(mCurrentDiscardLevel, 0);
    }
    S32 width = mWidth >> discard_level;
    if (width < 1) width = 1;
    return width;
}

S64 LLImageGL::getBytes(S32 discard_level) const
{
    if (discard_level < 0)
    {
        discard_level = llmax(mCurrentDiscardLevel, 0);
    }
    S32 w = mWidth>>discard_level;
    S32 h = mHeight>>discard_level;
    if (w == 0) w = 1;
    if (h == 0) h = 1;
    return dataFormatBytes(mFormatPrimary, w, h);
}

S64 LLImageGL::getMipBytes(S32 discard_level) const
{
    if (discard_level < 0)
    {
        discard_level = llmax(mCurrentDiscardLevel, 0);
    }
    S32 w = mWidth>>discard_level;
    S32 h = mHeight>>discard_level;
    S64 res = dataFormatBytes(mFormatPrimary, w, h);
    if (mUseMipMaps)
    {
        while (w > 1 && h > 1)
        {
            w >>= 1; if (w == 0) w = 1;
            h >>= 1; if (h == 0) h = 1;
            res += dataFormatBytes(mFormatPrimary, w, h);
        }
    }
    return res;
}

bool LLImageGL::isJustBound() const
{
    return sLastFrameTime - mLastBindTime < 0.5f;
}

bool LLImageGL::getBoundRecently() const
{
    return (bool)(sLastFrameTime - mLastBindTime < MIN_TEXTURE_LIFETIME);
}

bool LLImageGL::getIsAlphaMask() const
{
    llassert_always(!sSkipAnalyzeAlpha);
    return mIsMask;
}

void LLImageGL::setTarget(const LLGLenum target, const LLTexUnit::eTextureType bind_target)
{
    mTarget = target;
    mBindTarget = bind_target;
}

const S8 INVALID_OFFSET = -99 ;
void LLImageGL::setNeedsAlphaAndPickMask(bool need_mask)
{
    if(mNeedsAlphaAndPickMask != need_mask)
    {
        mNeedsAlphaAndPickMask = need_mask;

        if(mNeedsAlphaAndPickMask)
        {
            mAlphaOffset = 0 ;
        }
        else //do not need alpha mask
        {
            mAlphaOffset = INVALID_OFFSET ;
            mIsMask = false;

            // Invalidate pending jobs
            ++mAlphaAnalysisSerial;
        }
    }
}

void LLImageGL::calcAlphaChannelOffsetAndStride()
{
    if(mAlphaOffset == INVALID_OFFSET)//do not need alpha mask
    {
        return ;
    }

    mAlphaStride = -1 ;
    switch (mFormatPrimary)
    {
    case GL_LUMINANCE:
    case GL_ALPHA:
        mAlphaStride = 1;
        break;
    case GL_LUMINANCE_ALPHA:
        mAlphaStride = 2;
        break;
    case GL_RED:
    case GL_RGB:
    case GL_SRGB:
        mNeedsAlphaAndPickMask = false;
        mIsMask = false;
        return; //no alpha channel.
    case GL_RGBA:
    case GL_SRGB_ALPHA:
        mAlphaStride = 4;
        break;
    case GL_BGRA:
        mAlphaStride = 4;
        break;
    default:
        break;
    }

    mAlphaOffset = -1 ;
    if (mFormatType == GL_UNSIGNED_BYTE)
    {
        mAlphaOffset = mAlphaStride - 1 ;
    }
    else if(is_little_endian())
    {
        if (mFormatType == GL_UNSIGNED_INT_8_8_8_8)
        {
            mAlphaOffset = 0 ;
        }
        else if (mFormatType == GL_UNSIGNED_INT_8_8_8_8_REV)
        {
            mAlphaOffset = 3 ;
        }
    }
    else //big endian
    {
        if (mFormatType == GL_UNSIGNED_INT_8_8_8_8)
        {
            mAlphaOffset = 3 ;
        }
        else if (mFormatType == GL_UNSIGNED_INT_8_8_8_8_REV)
        {
            mAlphaOffset = 0 ;
        }
    }

    if( mAlphaStride < 1 || //unsupported format
        mAlphaOffset < 0 || //unsupported type
        (mFormatPrimary == GL_BGRA && mFormatType != GL_UNSIGNED_BYTE)) //unknown situation
    {
        LL_WARNS() << "Cannot analyze alpha for image with format type " << std::hex << mFormatType << std::dec << LL_ENDL;

        mNeedsAlphaAndPickMask = false ;
        mIsMask = false;
    }
}

// <FS:Trish> Moved to LLImageBase::analyzeAlphaMask so decode threads can run it
bool LLImageGL::analyzeAlphaData(
    const void* data_in,
    U32 w,
    U32 h,
    S8 alpha_offset,
    S8 alpha_stride)
{
    //if (!data_in)
    //{
        //return false;
    //}
//
    //LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;
//
    //U32 length = w * h;
    //U32 alphatotal = 0;
//
    //U32 sample[16];
    //memset(sample, 0, sizeof(U32) * 16);
//
    //// generate histogram of quantized alpha.
    //// also add-in the histogram of a 2x2 box-sampled version.  The idea is
    //// this will mid-skew the data (and thus increase the chances of not
    //// being used as a mask) from high-frequency alpha maps which
    //// suffer the worst from aliasing when used as alpha masks.
    //if (w >= 2 && h >= 2)
    //{
        //llassert(w % 2 == 0);
        //llassert(h % 2 == 0);
        //const GLubyte* rowstart = ((const GLubyte*)data_in) + alpha_offset;
        //for (U32 y = 0; y < h; y += 2)
        //{
            //const unsigned char* current = rowstart;
            //for (U32 x = 0; x < w; x += 2)
            //{
                //const U32 s1 = current[0];
                //alphatotal += s1;
                //const U32 s2 = current[w * alpha_stride];
                //alphatotal += s2;
                //current += alpha_stride;
                //const U32 s3 = current[0];
                //alphatotal += s3;
                //const U32 s4 = current[w * alpha_stride];
                //alphatotal += s4;
                //current += alpha_stride;
//
                //++sample[s1 / 16];
                //++sample[s2 / 16];
                //++sample[s3 / 16];
                //++sample[s4 / 16];
//
                //const U32 asum = (s1 + s2 + s3 + s4);
                //alphatotal += asum;
                //sample[asum / (16 * 4)] += 4;
            //}
//
            //rowstart += 2 * w * alpha_stride;
        //}
        //length *= 2; // we sampled everything twice, essentially
    //}
    //else
    //{
        //const unsigned char* current = ((const unsigned char*)data_in) + alpha_offset;
        //for (U32 i = 0; i < length; i++)
        //{
            //const U32 s1 = *current;
            //alphatotal += s1;
            //++sample[s1 / 16];
            //current += alpha_stride;
        //}
    //}
//
    //// if more than 1/16th of alpha samples are mid-range, this
    //// shouldn't be treated as a 1-bit mask
//
    //// also, if all of the alpha samples are clumped on one half
    //// of the range (but not at an absolute extreme), then consider
    //// this to be an intentional effect and don't treat as a mask.
//
    //U32 midrangetotal = 0;
    //for (U32 i = 2; i < 13; i++)
    //{
        //midrangetotal += sample[i];
    //}
    //U32 lowerhalftotal = 0;
    //for (U32 i = 0; i < 8; i++)
    //{
        //lowerhalftotal += sample[i];
    //}
    //U32 upperhalftotal = 0;
    //for (U32 i = 8; i < 16; i++)
    //{
        //upperhalftotal += sample[i];
    //}
//
    //if (midrangetotal > length / 48 ||
        //(lowerhalftotal == length && alphatotal != 0) ||
        //(upperhalftotal == length && alphatotal != 255 * length))
    //{
        //return false; // not suitable for masking
    //}
    //else
    //{
        //return true; // is a mask
    //}
    return LLImageBase::analyzeAlphaMask(static_cast<const U8*>(data_in), w, h, alpha_offset, alpha_stride);
}
// </FS:Trish>

void LLImageGL::analyzeAlpha(const void* data_in, U32 w, U32 h)
{
    // if mNeedsAlphaAndPickMask is true, then offset and stride are supposed to be valid.
    if (!data_in || sSkipAnalyzeAlpha || !mNeedsAlphaAndPickMask)
        return;

    // <FS:Trish> Already analyzed by the decoder, no copy or worker job needed
    if (const LLImageBase::AlphaInfo* info = getUploadAlphaInfo(data_in, w, h))
    {
        ++mAlphaAnalysisSerial; // drop any pending analysis of older data
        mIsMask = info->mIsMask;
        return;
    }
    // </FS:Trish>

    // Already on a worker thread or a small image - analyze immediately
    if (!on_main_thread() || (w < 64 && h < 64))
    {
        LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;
        // Should have been incremented by destroyGLTexture,
        // but increment either way, for extra safety.
        ++mAlphaAnalysisSerial;

        mIsMask = analyzeAlphaData(data_in, w, h, mAlphaOffset, mAlphaStride);
        return;
    }

    // On main thread - defer to worker thread

    // Capture context
    const S8 alpha_offset = mAlphaOffset;
    const S8 alpha_stride = mAlphaStride;
    const U32 request_serial = ++mAlphaAnalysisSerial;

    // Copy data for worker thread
    const size_t data_size = size_t(w) * size_t(h) * size_t(alpha_stride);
    U8* data_copy = new (std::nothrow) U8[data_size];

    if (!data_copy)
    {
        LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;
        mIsMask = analyzeAlphaData(data_in, w, h, alpha_offset, alpha_stride);
        return;
    }
    memcpy(data_copy, static_cast<const U8*>(data_in), data_size);

    // Viewer can rapidly switch between lods, which would invalidate
    // previous analysis results.
    // Use a serial number to filter out obsolete analysis results.

    ref(); // Keep texture alive

    auto mainq = mMainQueue.lock();

    // Get the GL thread queue
    auto workerq = LLImageGLThread::sEnabledTextures ?
        LL::WorkQueue::getInstance("LLImageGL") : // Use the image processing queue if available
        LL::WorkQueue::getInstance("General"); // Fallback to general

    bool posted_job = false;
    if (mainq && workerq)
    {
        posted_job = mainq->postTo(
            workerq,
            // Worker thread: analyze alpha
            [data_copy, w, h, alpha_offset, alpha_stride]() -> bool
        {
            LL_PROFILE_ZONE_NAMED("Deffered alpha mask analysis");
            bool is_mask = LLImageGL::analyzeAlphaData(data_copy, w, h, alpha_offset, alpha_stride);
            delete[] data_copy;
            return is_mask;
        },
            // Main thread: apply result
            [this, request_serial](bool is_mask)
        {
            // Only apply if no newer analysis has been requested
            if (mAlphaAnalysisSerial == request_serial)
            {
                mIsMask = is_mask;
            }
            unref();
        }
        );

        // Conservative default until analysis completes
        mIsMask = false;
    }
    if (!posted_job)
    {
        LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;
        // Queues not available - fall back to synchronous analysis
        delete[] data_copy;
        mIsMask = analyzeAlphaData(data_in, w, h, mAlphaOffset, mAlphaStride);
        unref();
    }
}

//----------------------------------------------------------------------------
U32 LLImageGL::createPickMask(S32 pWidth, S32 pHeight)
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;
    freePickMask();
    U32 pick_width = pWidth/2 + 1;
    U32 pick_height = pHeight/2 + 1;

    U32 size = pick_width * pick_height;
    size = (size + 7) / 8; // pixelcount-to-bits
    mPickMask = new U8[size];
    mPickMaskWidth = pick_width - 1;
    mPickMaskHeight = pick_height - 1;

    memset(mPickMask, 0, sizeof(U8) * size);

    return size;
}

//----------------------------------------------------------------------------
void LLImageGL::freePickMask()
{
    if (mPickMask != NULL)
    {
        delete [] mPickMask;
    }
    mPickMask = NULL;
    mPickMaskWidth = mPickMaskHeight = 0;
}

bool LLImageGL::isCompressed()
{
    llassert(mFormatPrimary != 0);
    // *NOTE: Not all compressed formats are included here.
    bool is_compressed = false;
    switch (mFormatPrimary)
    {
    case GL_COMPRESSED_RGBA_S3TC_DXT1_EXT:
    case GL_COMPRESSED_SRGB_ALPHA_S3TC_DXT1_EXT:
    case GL_COMPRESSED_RGBA_S3TC_DXT3_EXT:
    case GL_COMPRESSED_SRGB_ALPHA_S3TC_DXT3_EXT:
    case GL_COMPRESSED_RGBA_S3TC_DXT5_EXT:
    case GL_COMPRESSED_SRGB_ALPHA_S3TC_DXT5_EXT:
        is_compressed = true;
        break;
    default:
        break;
    }
    return is_compressed;
}

//----------------------------------------------------------------------------
void LLImageGL::updatePickMask(S32 width, S32 height, const U8* data_in)
{
    if(!mNeedsAlphaAndPickMask)
    {
        return ;
    }

    if (mFormatType != GL_UNSIGNED_BYTE ||
        ((mFormatPrimary != GL_RGBA)
      && (mFormatPrimary != GL_SRGB_ALPHA)))
    {
        //cannot generate a pick mask for this texture
        freePickMask();
        return;
    }

    // <FS:Trish> Built by the decoder with the same layout
    if (const LLImageBase::AlphaInfo* info = getUploadAlphaInfo(data_in, width, height))
    {
        if (info->mComponents == 4 && info->mPickMask.size() == LLImageBase::pickMaskBytes(width, height))
        {
            const U32 size = createPickMask(width, height);
            memcpy(mPickMask, info->mPickMask.data(), size);
            return;
        }
    }
    // </FS:Trish>


#ifdef SHOW_ASSERT
    const U32 pickSize = createPickMask(width, height);
#else // SHOW_ASSERT
    createPickMask(width, height);
#endif // SHOW_ASSERT

    U32 pick_bit = 0;

    for (S32 y = 0; y < height; y += 2)
    {
        for (S32 x = 0; x < width; x += 2)
        {
            U8 alpha = data_in[(y*width+x)*4+3];

            if (alpha > 32)
            {
                U32 pick_idx = pick_bit/8;
                U32 pick_offset = pick_bit%8;
                llassert(pick_idx < pickSize);

                mPickMask[pick_idx] |= 1 << pick_offset;
            }

            ++pick_bit;
        }
    }
}

//bool LLImageGL::getMask(const LLVector2 &tc)
// [RLVa:KB] - Checked: RLVa-2.2 (@setoverlay)
bool LLImageGL::getMask(const LLVector2 &tc) const
// [/RLVa:KB]
{
    bool res = true;

    if (mPickMask)
    {
        F32 u,v;
        if (LL_LIKELY(tc.isFinite()))
        {
            u = tc.mV[0] - floorf(tc.mV[0]);
            v = tc.mV[1] - floorf(tc.mV[1]);
        }
        else
        {
            LL_WARNS_ONCE("render") << "Ugh, non-finite u/v in mask pick" << LL_ENDL;
            u = v = 0.f;
            // removing assert per EXT-4388
            // llassert(false);
        }

        if (LL_UNLIKELY(u < 0.f || u > 1.f ||
                v < 0.f || v > 1.f))
        {
            LL_WARNS_ONCE("render") << "Ugh, u/v out of range in image mask pick" << LL_ENDL;
            u = v = 0.f;
            // removing assert per EXT-4388
            // llassert(false);
        }

        S32 x = llfloor(u * mPickMaskWidth);
        S32 y = llfloor(v * mPickMaskHeight);

        if (LL_UNLIKELY(x > mPickMaskWidth))
        {
            LL_WARNS_ONCE("render") << "Ooh, width overrun on pick mask read, that coulda been bad." << LL_ENDL;
            x = llmax((U16)0, mPickMaskWidth);
        }
        if (LL_UNLIKELY(y > mPickMaskHeight))
        {
            LL_WARNS_ONCE("render") << "Ooh, height overrun on pick mask read, that woulda been bad." << LL_ENDL;
            y = llmax((U16)0, mPickMaskHeight);
        }

        S32 idx = y*mPickMaskWidth+x;
        S32 offset = idx%8;

        res = (mPickMask[idx/8] & (1 << offset)) != 0;
    }

    return res;
}

void LLImageGL::setCurTexSizebar(S32 index, bool set_pick_size)
{
    sCurTexSizeBar = index ;

    if(set_pick_size)
    {
        sCurTexPickSize = (1 << index) ;
    }
    else
    {
        sCurTexPickSize = -1 ;
    }
}
void LLImageGL::resetCurTexSizebar()
{
    sCurTexSizeBar = -1 ;
    sCurTexPickSize = -1 ;
}

bool LLImageGL::scaleDown(S32 desired_discard)
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;

    if (mTarget != GL_TEXTURE_2D
        || mFormatInternal == -1 // not initialized
        )
    {
        return false;
    }

    desired_discard = llmin(desired_discard, mMaxDiscardLevel);

    if (desired_discard <= mCurrentDiscardLevel)
    {
        return false;
    }

    S32 mip = desired_discard - mCurrentDiscardLevel;

    // <FS:Trish> FSPerfGPUDrivenPBRBindless: a locked texture moves to a fresh one below, once it was read
    // </FS:Trish>

    S32 desired_width = getWidth(desired_discard);
    S32 desired_height = getHeight(desired_discard);

    if (gGLManager.mDownScaleMethod == 0)
    { // use an FBO to downscale the texture
        glViewport(0, 0, desired_width, desired_height);

        // draw a full screen triangle
        if (gGL.getTexUnit(0)->bind(this, true, true))
        {
            glDrawArrays(GL_TRIANGLES, 0, 3);

#if LL_DARWIN
            // On mac OS, flush before freeing, otherwise the texture may be
            // freed before Metal's 'lazy' evaluation/restoration behavior triggers.
            glFlush();
#endif

            fsMakeWritable(false); // <FS:Trish/> drawn into the target above; the copy below goes to a fresh texture if locked
            free_tex_image(mTexName);
            glTexImage2D(mTarget, 0, mFormatInternal, desired_width, desired_height, 0, mFormatPrimary, mFormatType, nullptr);
            glCopyTexSubImage2D(mTarget, 0, 0, 0, 0, 0, desired_width, desired_height);
            alloc_tex_image(desired_width, desired_height, mFormatInternal, 1);

            mTexOptionsDirty = true;

            if (mHasMipMaps)
            { // generate mipmaps if needed
                LL_PROFILE_ZONE_NAMED_CATEGORY_TEXTURE("scaleDown - glGenerateMipmap");
                gGL.getTexUnit(0)->bind(this);
                glGenerateMipmap(mTarget);
                alloc_tex_mips(); // <FS:Trish/>
                gGL.getTexUnit(0)->unbind(LLTexUnit::TT_TEXTURE);
            }
        }
        else
        {
            LL_WARNS_ONCE("LLImageGL") << "Failed to bind texture for downscaling." << LL_ENDL;
            return false;
        }
    }
    else
    { // use a PBO to downscale the texture
        U64 size = getBytes(desired_discard);
        llassert(size <= 2048 * 2048 * 4); // we shouldn't be using this method to downscale huge textures, but it'll work
        gGL.getTexUnit(0)->bind(this, false, true);

        if (sScratchPBO == 0)
        {
            glGenBuffers(1, &sScratchPBO);
            sScratchPBOSize = 0;
        }

        glBindBuffer(GL_PIXEL_PACK_BUFFER, sScratchPBO);

        if (size > sScratchPBOSize)
        {
            glBufferData(GL_PIXEL_PACK_BUFFER, size, NULL, GL_STREAM_COPY);
            sScratchPBOSize = (U32)size;
        }

        glGetTexImage(mTarget, mip, mFormatPrimary, mFormatType, nullptr);

        fsMakeWritable(false); // <FS:Trish/> read into the buffer above; respecified below on a fresh texture if locked
        free_tex_image(mTexName);

        glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);

        glBindBuffer(GL_PIXEL_UNPACK_BUFFER, sScratchPBO);
        glTexImage2D(mTarget, 0, mFormatInternal, desired_width, desired_height, 0, mFormatPrimary, mFormatType, nullptr);
        glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);

        alloc_tex_image(desired_width, desired_height, mFormatInternal, 1);

        if (mHasMipMaps)
        {
            LL_PROFILE_ZONE_NAMED_CATEGORY_TEXTURE("scaleDown - glGenerateMipmap");
            glGenerateMipmap(mTarget);
            alloc_tex_mips(); // <FS:Trish/>
        }

        gGL.getTexUnit(0)->unbind(LLTexUnit::TT_TEXTURE);
    }

    mCurrentDiscardLevel = desired_discard;
    // <FS:Trish> Its size in memory follows, as after a load: otherwise a shrunk texture is still counted
    // at its old size by everything that reports texture memory per texture
    mTextureMemory = (S64Bytes)getMipBytes(mCurrentDiscardLevel);
    // </FS:Trish>
    fsNoteNewTexture(); // <FS:Trish/> FSRenderTextureCompress: respecified uncompressed above

    return true;
}

// <FS:Trish> FSRenderTextureCompress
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
// </FS:Trish>


//----------------------------------------------------------------------------
#if LL_IMAGEGL_THREAD_CHECK
void LLImageGL::checkActiveThread()
{
    llassert(mActiveThread == LLThread::currentID());
}
#endif

//----------------------------------------------------------------------------


// Manual Mip Generation
/*
        S32 width = getWidth(discard_level);
        S32 height = getHeight(discard_level);
        S32 w = width, h = height;
        S32 nummips = 1;
        while (w > 4 && h > 4)
        {
            w >>= 1; h >>= 1;
            nummips++;
        }
        stop_glerror();
        w = width, h = height;
        const U8* prev_mip_data = 0;
        const U8* cur_mip_data = 0;
        for (int m=0; m<nummips; m++)
        {
            if (m==0)
            {
                cur_mip_data = rawdata;
            }
            else
            {
                S32 bytes = w * h * mComponents;
                U8* new_data = new U8[bytes];
                LLImageBase::generateMip(prev_mip_data, new_data, w, h, mComponents);
                cur_mip_data = new_data;
            }
            llassert(w > 0 && h > 0 && cur_mip_data);
            U8 test = cur_mip_data[w*h*mComponents-1];
            {
                LLImageGL::setManualImage(mTarget, m, mFormatInternal, w, h, mFormatPrimary, mFormatType, cur_mip_data);
                stop_glerror();
            }
            if (prev_mip_data && prev_mip_data != rawdata)
            {
                delete prev_mip_data;
            }
            prev_mip_data = cur_mip_data;
            w >>= 1;
            h >>= 1;
        }
        if (prev_mip_data && prev_mip_data != rawdata)
        {
            delete prev_mip_data;
        }
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL, 0);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL,  nummips);
*/

LLImageGLThread::LLImageGLThread(LLWindow* window)
    // We want exactly one thread.
    : LL::ThreadPool("LLImageGL", 1)
    , mWindow(window)
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;
    mFinished = false;

    mContext = mWindow->createSharedContext();

    // <FS:ND> If context creating is not supported (SDL1), mark texture thread disabled and exit
    if( !mContext )
    {
        sEnabledTextures = false;
        mFinished = true;
        return;
    }
    // </FS:ND>

    LL::ThreadPool::start();
}

void LLImageGLThread::run()
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;
    // We must perform setup on this thread before actually servicing our
    // WorkQueue, likewise cleanup afterwards.
    mWindow->makeContextCurrent(mContext);
    gGL.init(false);
    LL_PROFILER_GPU_CONTEXT_NS("LLImageGL Context", 17);
    LL::ThreadPool::run();
    gGL.shutdown();
    mWindow->destroySharedContext(mContext);
}

