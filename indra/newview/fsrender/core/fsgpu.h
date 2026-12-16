/**
 * @file fsgpu.h
 * @brief GPU synchronisation and compute dispatch for the fork's render passes, in the terms an explicit API (Vulkan)
 * needs: what a pass wrote, how the next one reads it, and what a dispatch binds. On OpenGL they become the same calls the
 * passes made by hand.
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

#ifndef FS_GPU_H
#define FS_GPU_H

#include "llgl.h"

#include <vector>

namespace FSGPU
{
    // How a resource is written or read, for barrier(). Combine with |.
    enum Access : U32
    {
        NONE            = 0,
        SAMPLED_READ    = 1 << 0,   // a sampler in any shader (GL_TEXTURE_FETCH_BARRIER_BIT)
        IMAGE_READ      = 1 << 1,   // imageLoad (GL_SHADER_IMAGE_ACCESS_BARRIER_BIT)
        IMAGE_WRITE     = 1 << 2,   // imageStore, image atomics (GL_SHADER_IMAGE_ACCESS_BARRIER_BIT)
        STORAGE_READ    = 1 << 3,   // a shader storage block (GL_SHADER_STORAGE_BARRIER_BIT)
        STORAGE_WRITE   = 1 << 4,   // likewise, written or atomics
        ATTACHMENT      = 1 << 5,   // a colour or depth attachment (GL_FRAMEBUFFER_BARRIER_BIT)
        INDIRECT_READ   = 1 << 6,   // indirect draw or dispatch arguments (GL_COMMAND_BARRIER_BIT)
        VERTEX_READ     = 1 << 7,   // vertex attributes (GL_VERTEX_ATTRIB_ARRAY_BARRIER_BIT)
        INDEX_READ      = 1 << 8,   // indices (GL_ELEMENT_ARRAY_BARRIER_BIT)
        UNIFORM_READ    = 1 << 9,   // a uniform block (GL_UNIFORM_BARRIER_BIT)
        BUFFER_TRANSFER = 1 << 10,  // buffer copies, reads back and updates (GL_BUFFER_UPDATE_BARRIER_BIT)
        TEXTURE_TRANSFER= 1 << 11,  // texture copies, reads back and updates (GL_TEXTURE_UPDATE_BARRIER_BIT)
        PIXEL_TRANSFER  = 1 << 12,  // pixel buffer packs and unpacks (GL_PIXEL_BUFFER_BARRIER_BIT)
    };

    // A pass wrote resources as written_as, and the next reads them as read_as. Call it between the two.
    // OpenGL: glMemoryBarrier with the bits read_as needs (written_as only documents the producer: OpenGL orders
    // attachment and transfer writes by itself). Vulkan: a pipeline barrier from written_as to read_as.
    void barrier(U32 written_as, U32 read_as);

    // The glMemoryBarrier bits for read_as
    GLbitfield glBarrierBits(U32 read_as);

    // What a buffer is for, given when it is allocated: Vulkan fixes a buffer's uses and memory type at creation.
    // Combine with |.
    enum BufferUsage : U32
    {
        BUFFER_STORAGE  = 1 << 0,   // a shader storage block
        BUFFER_INDIRECT = 1 << 1,   // indirect draw or dispatch arguments
        BUFFER_VERTEX   = 1 << 2,   // vertex attributes
        BUFFER_INDEX    = 1 << 3,   // indices
        BUFFER_UNIFORM  = 1 << 4,   // a uniform block
        BUFFER_COPY_SRC = 1 << 5,   // the source of a buffer copy
        BUFFER_COPY_DST = 1 << 6,   // the destination of a buffer copy, a clear or an upload
        BUFFER_UPLOAD   = 1 << 7,   // the CPU writes it often (host visible memory)
        BUFFER_READBACK = 1 << 8,   // the CPU reads it back (host cached memory)
    };

    // What a texture is for, given when it is allocated. Combine with |.
    enum TextureUsage : U32
    {
        TEXTURE_SAMPLED    = 1 << 0,    // read through a sampler
        TEXTURE_STORAGE    = 1 << 1,    // imageLoad, imageStore
        TEXTURE_ATTACHMENT = 1 << 2,    // a colour or depth attachment
        TEXTURE_COPY_SRC   = 1 << 3,    // copied or read back from
        TEXTURE_COPY_DST   = 1 << 4,    // copied or uploaded to
    };

    // The glBufferData hint OpenGL gets for usage, when the caller doesn't give one
    GLenum glBufferHint(U32 usage);
}

// A GPU buffer and what it is used for. On OpenGL each call is the glGenBuffers / glBufferData / glBufferSubData /
// glCopyBufferSubData / glClearBufferData / glDeleteBuffers it replaces, on the GL_COPY_WRITE_BUFFER and
// GL_COPY_READ_BUFFER targets (left unbound after), so no other binding is disturbed.
// The destructor doesn't free it (statics outlive the GL context): release() it where the pass releases its GL objects.
class FSGPUBuffer
{
public:
    FSGPUBuffer() = default;
    FSGPUBuffer(const FSGPUBuffer&) = delete;
    FSGPUBuffer& operator=(const FSGPUBuffer&) = delete;

    // New storage of bytes, filled from data if given (bytes of it), else undefined. Anything already queued on the GPU
    // keeps reading the old storage. gl_hint 0: FSGPU::glBufferHint(usage).
    bool allocate(size_t bytes, U32 usage, const void* data = nullptr, GLenum gl_hint = 0);
    // bytes of data at offset
    void upload(size_t offset, size_t bytes, const void* data);
    // bytes of src from src_offset, to dst_offset
    void copyFrom(GLuint src, size_t src_offset, size_t dst_offset, size_t bytes);
    void copyFrom(const FSGPUBuffer& src, size_t src_offset, size_t dst_offset, size_t bytes) { copyFrom(src.mName, src_offset, dst_offset, bytes); }
    // Every 32 bit word set to value
    void clear(U32 value = 0);
    // bytes from offset, read into out (waits for the GPU to finish writing it)
    void read(size_t offset, size_t bytes, void* out) const;
    // For the CPU to read (BUFFER_READBACK), until unmap(). nullptr when it can't be mapped.
    const void* mapRead(size_t offset, size_t bytes);
    void unmap();
    void release();

    GLuint name() const { return mName; }
    size_t size() const { return mSize; }
    U32 usage() const { return mUsage; }
    bool isAllocated() const { return mName != 0; }

private:
    GLuint mName = 0;
    size_t mSize = 0;
    U32 mUsage = 0;
};

// A texture's shape, format, sampling and uses, for FSGPUTexture::allocate
struct FSGPUTextureDesc
{
    GLenum mTarget = GL_TEXTURE_2D;     // GL_TEXTURE_2D, GL_TEXTURE_2D_ARRAY or GL_TEXTURE_3D
    U32 mWidth = 1;
    U32 mHeight = 1;
    U32 mDepth = 1;                     // layers of an array, slices of a 3D texture
    U32 mLevels = 1;
    GLenum mFormat = GL_RGBA8;          // the sized internal format
    U32 mUsage = FSGPU::TEXTURE_SAMPLED;
    GLenum mMinFilter = GL_LINEAR;
    GLenum mMagFilter = GL_LINEAR;
    GLenum mWrap = GL_CLAMP_TO_EDGE;    // S, T and R
};

// A texture with immutable storage (glTexStorage*), made on a texture unit above LLRender's so its bindings are left
// as they were. release() unbinds it from LLRender's units first. As with FSGPUBuffer, the destructor doesn't free it.
class FSGPUTexture
{
public:
    FSGPUTexture() = default;
    FSGPUTexture(const FSGPUTexture&) = delete;
    FSGPUTexture& operator=(const FSGPUTexture&) = delete;

    // Releases any earlier storage first
    bool allocate(const FSGPUTextureDesc& desc);
    // A rectangle of one level (one layer or slice at z), from data in format and type
    void upload(U32 level, U32 x, U32 y, U32 z, U32 width, U32 height, GLenum format, GLenum type, const void* data);
    void release();

    GLuint name() const { return mName; }
    const FSGPUTextureDesc& desc() const { return mDesc; }
    U32 width() const { return mDesc.mWidth; }
    U32 height() const { return mDesc.mHeight; }
    U32 depth() const { return mDesc.mDepth; }
    U32 levels() const { return mDesc.mLevels; }
    GLenum format() const { return mDesc.mFormat; }
    bool isAllocated() const { return mName != 0; }

private:
    GLuint mName = 0;
    FSGPUTextureDesc mDesc;
};

// The point the GPU has reached in the commands sent so far: a GL sync object, a Vulkan fence or timeline value.
// The destructor doesn't free it: reset() it where the pass releases its GL objects.
class FSGPUFence
{
public:
    FSGPUFence() = default;
    FSGPUFence(const FSGPUFence&) = delete;
    FSGPUFence& operator=(const FSGPUFence&) = delete;

    // After the commands it marks (replaces an earlier fence still pending)
    void signal();
    // Whether the GPU has finished them, without waiting. flush: also send the commands queued so far, so a later
    // poll can see it done. Once it reports done the fence is reset.
    bool done(bool flush = false);
    // Waits up to timeout_ns for the GPU (flushing first). Reset once done.
    bool wait(U64 timeout_ns);
    void reset();
    bool pending() const { return mSync != nullptr; }

private:
    GLsync mSync = nullptr;
};

// One compute dispatch, or several of the same program: its program, sampled textures, images and storage
// buffers, the dispatch, and the barrier for what reads the result. end() (or the destructor) unbinds everything
// it bound and puts back the program LLGLSLShader has bound, so the state around the pass is as it was.
// Uniforms are still set by the caller with glUniform*, between the constructor and dispatch().
class FSComputePass
{
public:
    explicit FSComputePass(GLuint program);
    ~FSComputePass();

    FSComputePass(const FSComputePass&) = delete;
    FSComputePass& operator=(const FSComputePass&) = delete;

    // A sampled 2D or 3D texture on a texture unit. Units below LL_NUM_TEXTURE_LAYERS go through LLTexUnit so its
    // cache stays right; units above (kept clear of LLRender's) are bound directly.
    void texture(U32 unit, GLuint texture, GLenum target = GL_TEXTURE_2D);
    // An image for imageLoad and imageStore. layered: every layer of an array or 3D texture, else layer alone.
    void image(U32 binding, GLuint texture, GLenum access, GLenum format, S32 level = 0, bool layered = false, S32 layer = 0);
    // A shader storage block
    void storage(U32 binding, GLuint buffer);

    // Groups of group_x by group_y invocations covering width by height
    void dispatch2D(U32 width, U32 height, U32 group_x, U32 group_y);
    void dispatch(U32 groups_x, U32 groups_y, U32 groups_z);

    // After the last dispatch: barrier(written_as, read_as), then unbind and restore
    void end(U32 written_as, U32 read_as);

private:
    struct Image
    {
        U32 mBinding;
        GLenum mAccess;
        GLenum mFormat;
    };
    struct Texture
    {
        U32 mUnit;
        GLenum mTarget;
    };
    std::vector<Image> mImages;
    std::vector<Texture> mTextures;
    std::vector<U32> mStorage;
    U32 mPrevUnit = 0;
    bool mEnded = false;

    void restore();
};

#endif // FS_GPU_H
