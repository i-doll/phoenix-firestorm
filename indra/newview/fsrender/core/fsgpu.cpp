/**
 * @file fsgpu.cpp
 * @brief GPU synchronisation and compute dispatch for the fork's render passes (see fsgpu.h).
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

#include "fsrender/core/fsgpu.h"

#include <algorithm>

#include "llglslshader.h"
#include "llrender.h"

GLbitfield FSGPU::glBarrierBits(U32 read_as)
{
    GLbitfield bits = 0;
    if (read_as & SAMPLED_READ)
    {
        bits |= GL_TEXTURE_FETCH_BARRIER_BIT;
    }
    if (read_as & (IMAGE_READ | IMAGE_WRITE))
    {
        bits |= GL_SHADER_IMAGE_ACCESS_BARRIER_BIT;
    }
    if (read_as & (STORAGE_READ | STORAGE_WRITE))
    {
        bits |= GL_SHADER_STORAGE_BARRIER_BIT;
    }
    if (read_as & ATTACHMENT)
    {
        bits |= GL_FRAMEBUFFER_BARRIER_BIT;
    }
    if (read_as & INDIRECT_READ)
    {
        bits |= GL_COMMAND_BARRIER_BIT;
    }
    if (read_as & VERTEX_READ)
    {
        bits |= GL_VERTEX_ATTRIB_ARRAY_BARRIER_BIT;
    }
    if (read_as & INDEX_READ)
    {
        bits |= GL_ELEMENT_ARRAY_BARRIER_BIT;
    }
    if (read_as & UNIFORM_READ)
    {
        bits |= GL_UNIFORM_BARRIER_BIT;
    }
    if (read_as & BUFFER_TRANSFER)
    {
        bits |= GL_BUFFER_UPDATE_BARRIER_BIT;
    }
    if (read_as & TEXTURE_TRANSFER)
    {
        bits |= GL_TEXTURE_UPDATE_BARRIER_BIT;
    }
    if (read_as & PIXEL_TRANSFER)
    {
        bits |= GL_PIXEL_BUFFER_BARRIER_BIT;
    }
    return bits;
}

void FSGPU::barrier(U32 written_as, U32 read_as)
{
    llassert(written_as != NONE);
    const GLbitfield bits = glBarrierBits(read_as);
    if (bits)
    {
        glMemoryBarrier(bits);
    }
}

FSComputePass::FSComputePass(GLuint program)
    : mPrevUnit(gGL.getCurrentTexUnitIndex())
{
    glUseProgram(program);
}

FSComputePass::~FSComputePass()
{
    if (!mEnded)
    {
        restore();
    }
}

void FSComputePass::texture(U32 unit, GLuint texture, GLenum target)
{
    if (unit < LL_NUM_TEXTURE_LAYERS)
    {
        gGL.getTexUnit(unit)->bindManual(target == GL_TEXTURE_3D ? LLTexUnit::TT_TEXTURE_3D : LLTexUnit::TT_TEXTURE, texture);
    }
    else
    {
        glActiveTexture(GL_TEXTURE0 + unit);
        glBindTexture(target, texture);
        glActiveTexture(GL_TEXTURE0 + gGL.getCurrentTexUnitIndex());
    }
    // once per unit and target, however often a loop rebinds it, so restore unbinds each once
    for (const Texture& bound : mTextures)
    {
        if (bound.mUnit == unit && bound.mTarget == target)
        {
            return;
        }
    }
    mTextures.push_back({ unit, target });
}

void FSComputePass::image(U32 binding, GLuint texture, GLenum access, GLenum format, S32 level, bool layered, S32 layer)
{
    glBindImageTexture(binding, texture, level, layered ? GL_TRUE : GL_FALSE, layer, access, format);
    for (Image& bound : mImages)
    {
        if (bound.mBinding == binding)
        {
            bound.mAccess = access;     // unbound with the last access and format, as a raw unbind after it would be
            bound.mFormat = format;
            return;
        }
    }
    mImages.push_back({ binding, access, format });
}

void FSComputePass::storage(U32 binding, GLuint buffer)
{
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, binding, buffer);
    if (std::find(mStorage.begin(), mStorage.end(), binding) == mStorage.end())
    {
        mStorage.push_back(binding);
    }
}

void FSComputePass::dispatch2D(U32 width, U32 height, U32 group_x, U32 group_y)
{
    glDispatchCompute((width + group_x - 1) / group_x, (height + group_y - 1) / group_y, 1);
}

void FSComputePass::dispatch(U32 groups_x, U32 groups_y, U32 groups_z)
{
    glDispatchCompute(groups_x, groups_y, groups_z);
}

void FSComputePass::end(U32 written_as, U32 read_as)
{
    FSGPU::barrier(written_as, read_as);
    restore();
}

void FSComputePass::restore()
{
    mEnded = true;
    for (const Image& image : mImages)
    {
        glBindImageTexture(image.mBinding, 0, 0, GL_FALSE, 0, image.mAccess, image.mFormat);
    }
    for (U32 binding : mStorage)
    {
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, binding, 0);
    }
    bool tracked = false;
    for (const Texture& texture : mTextures)
    {
        if (texture.mUnit < LL_NUM_TEXTURE_LAYERS)
        {
            gGL.getTexUnit(texture.mUnit)->unbind(texture.mTarget == GL_TEXTURE_3D ? LLTexUnit::TT_TEXTURE_3D : LLTexUnit::TT_TEXTURE);
            tracked = true;
        }
        else
        {
            glActiveTexture(GL_TEXTURE0 + texture.mUnit);
            glBindTexture(texture.mTarget, 0);
            glActiveTexture(GL_TEXTURE0 + gGL.getCurrentTexUnitIndex());
        }
    }
    if (tracked)
    {
        gGL.getTexUnit(mPrevUnit)->activate();
    }
    glUseProgram(LLGLSLShader::sCurBoundShader);
}

//-----------------------------------------------------------------------------
// Resources

GLenum FSGPU::glBufferHint(U32 usage)
{
    if (usage & BUFFER_READBACK)
    {
        return GL_STREAM_READ;
    }
    if (usage & BUFFER_UPLOAD)
    {
        return GL_DYNAMIC_DRAW;
    }
    if (!(usage & (BUFFER_STORAGE | BUFFER_INDIRECT | BUFFER_COPY_DST)))
    {
        return GL_STATIC_DRAW;      // written once, from the CPU
    }
    return GL_DYNAMIC_COPY;         // written by the GPU
}

bool FSGPUBuffer::allocate(size_t bytes, U32 usage, const void* data, GLenum gl_hint)
{
    if (!mName)
    {
        glGenBuffers(1, &mName);
        if (!mName)
        {
            return false;
        }
    }
    glBindBuffer(GL_COPY_WRITE_BUFFER, mName);
    glBufferData(GL_COPY_WRITE_BUFFER, (GLsizeiptr)bytes, data, gl_hint ? gl_hint : FSGPU::glBufferHint(usage));
    glBindBuffer(GL_COPY_WRITE_BUFFER, 0);
    mSize = bytes;
    mUsage = usage;
    return true;
}

void FSGPUBuffer::upload(size_t offset, size_t bytes, const void* data)
{
    if (!mName || !bytes || !data)
    {
        return;
    }
    llassert(offset + bytes <= mSize);
    glBindBuffer(GL_COPY_WRITE_BUFFER, mName);
    glBufferSubData(GL_COPY_WRITE_BUFFER, (GLintptr)offset, (GLsizeiptr)bytes, data);
    glBindBuffer(GL_COPY_WRITE_BUFFER, 0);
}

void FSGPUBuffer::copyFrom(GLuint src, size_t src_offset, size_t dst_offset, size_t bytes)
{
    if (!mName || !src || !bytes)
    {
        return;
    }
    llassert(dst_offset + bytes <= mSize);
    glBindBuffer(GL_COPY_READ_BUFFER, src);
    glBindBuffer(GL_COPY_WRITE_BUFFER, mName);
    glCopyBufferSubData(GL_COPY_READ_BUFFER, GL_COPY_WRITE_BUFFER, (GLintptr)src_offset, (GLintptr)dst_offset, (GLsizeiptr)bytes);
    glBindBuffer(GL_COPY_READ_BUFFER, 0);
    glBindBuffer(GL_COPY_WRITE_BUFFER, 0);
}

void FSGPUBuffer::clear(U32 value)
{
    if (!mName)
    {
        return;
    }
    glBindBuffer(GL_COPY_WRITE_BUFFER, mName);
    glClearBufferData(GL_COPY_WRITE_BUFFER, GL_R32UI, GL_RED_INTEGER, GL_UNSIGNED_INT, &value);
    glBindBuffer(GL_COPY_WRITE_BUFFER, 0);
}

void FSGPUBuffer::read(size_t offset, size_t bytes, void* out) const
{
    if (!mName || !bytes || !out)
    {
        return;
    }
    glBindBuffer(GL_COPY_READ_BUFFER, mName);
    glGetBufferSubData(GL_COPY_READ_BUFFER, (GLintptr)offset, (GLsizeiptr)bytes, out);
    glBindBuffer(GL_COPY_READ_BUFFER, 0);
}

const void* FSGPUBuffer::mapRead(size_t offset, size_t bytes)
{
    if (!mName || !bytes)
    {
        return nullptr;
    }
    glBindBuffer(GL_COPY_READ_BUFFER, mName);
    const void* mapped = glMapBufferRange(GL_COPY_READ_BUFFER, (GLintptr)offset, (GLsizeiptr)bytes, GL_MAP_READ_BIT);
    glBindBuffer(GL_COPY_READ_BUFFER, 0);
    return mapped;
}

void FSGPUBuffer::unmap()
{
    if (!mName)
    {
        return;
    }
    glBindBuffer(GL_COPY_READ_BUFFER, mName);
    glUnmapBuffer(GL_COPY_READ_BUFFER);
    glBindBuffer(GL_COPY_READ_BUFFER, 0);
}

void FSGPUBuffer::release()
{
    if (mName)
    {
        glDeleteBuffers(1, &mName);
    }
    mName = 0;
    mSize = 0;
    mUsage = 0;
}

namespace
{
    // The unit FSGPUTexture makes and uploads textures on: the first above LLRender's, so its cache stays right
    constexpr U32 FS_GPU_SCRATCH_UNIT = LL_NUM_TEXTURE_LAYERS;

    void bind_scratch(GLenum target, GLuint name)
    {
        glActiveTexture(GL_TEXTURE0 + FS_GPU_SCRATCH_UNIT);
        glBindTexture(target, name);
    }

    void unbind_scratch(GLenum target)
    {
        glBindTexture(target, 0);
        glActiveTexture(GL_TEXTURE0 + gGL.getCurrentTexUnitIndex());
    }
}

bool FSGPUTexture::allocate(const FSGPUTextureDesc& desc)
{
    release();
    glGenTextures(1, &mName);
    if (!mName)
    {
        return false;
    }
    mDesc = desc;
    mDesc.mLevels = llmax(desc.mLevels, 1u);
    bind_scratch(desc.mTarget, mName);
    if (desc.mTarget == GL_TEXTURE_2D)
    {
        glTexStorage2D(GL_TEXTURE_2D, (GLsizei)mDesc.mLevels, desc.mFormat, (GLsizei)desc.mWidth, (GLsizei)desc.mHeight);
    }
    else
    {
        glTexStorage3D(desc.mTarget, (GLsizei)mDesc.mLevels, desc.mFormat, (GLsizei)desc.mWidth, (GLsizei)desc.mHeight,
                       (GLsizei)desc.mDepth);
    }
    glTexParameteri(desc.mTarget, GL_TEXTURE_MIN_FILTER, desc.mMinFilter);
    glTexParameteri(desc.mTarget, GL_TEXTURE_MAG_FILTER, desc.mMagFilter);
    glTexParameteri(desc.mTarget, GL_TEXTURE_WRAP_S, desc.mWrap);
    glTexParameteri(desc.mTarget, GL_TEXTURE_WRAP_T, desc.mWrap);
    if (desc.mTarget == GL_TEXTURE_3D)
    {
        glTexParameteri(desc.mTarget, GL_TEXTURE_WRAP_R, desc.mWrap);
    }
    unbind_scratch(desc.mTarget);
    return true;
}

void FSGPUTexture::upload(U32 level, U32 x, U32 y, U32 z, U32 width, U32 height, GLenum format, GLenum type, const void* data)
{
    if (!mName)
    {
        return;
    }
    bind_scratch(mDesc.mTarget, mName);
    if (mDesc.mTarget == GL_TEXTURE_2D)
    {
        glTexSubImage2D(GL_TEXTURE_2D, (GLint)level, (GLint)x, (GLint)y, (GLsizei)width, (GLsizei)height, format, type, data);
    }
    else
    {
        glTexSubImage3D(mDesc.mTarget, (GLint)level, (GLint)x, (GLint)y, (GLint)z, (GLsizei)width, (GLsizei)height, 1, format,
                        type, data);
    }
    unbind_scratch(mDesc.mTarget);
}

void FSGPUTexture::release()
{
    if (mName)
    {
        // unbind() activates the unit it clears: the active unit is put back after
        const U32 active = gGL.getCurrentTexUnitIndex();
        bool unbound = false;
        for (U32 i = 0; i < LL_NUM_TEXTURE_LAYERS; ++i)
        {
            LLTexUnit* unit = gGL.getTexUnit(i);
            if (unit && unit->getCurrTexture() == mName)
            {
                unit->unbind(unit->getCurrType());
                unbound = true;
            }
        }
        if (unbound)
        {
            gGL.getTexUnit(active)->activate();
        }
        glDeleteTextures(1, &mName);
    }
    mName = 0;
    mDesc = FSGPUTextureDesc();
}

void FSGPUFence::signal()
{
    reset();
    mSync = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
}

bool FSGPUFence::done(bool flush)
{
    if (!mSync)
    {
        return true;
    }
    const GLenum status = glClientWaitSync(mSync, flush ? GL_SYNC_FLUSH_COMMANDS_BIT : 0, 0);
    if (status == GL_TIMEOUT_EXPIRED)
    {
        return false;
    }
    reset();    // signalled, or the wait failed (a lost fence would otherwise be waited on forever)
    return true;
}

bool FSGPUFence::wait(U64 timeout_ns)
{
    if (!mSync)
    {
        return true;
    }
    const GLenum status = glClientWaitSync(mSync, GL_SYNC_FLUSH_COMMANDS_BIT, timeout_ns);
    if (status == GL_TIMEOUT_EXPIRED)
    {
        return false;
    }
    reset();
    return true;
}

void FSGPUFence::reset()
{
    if (mSync)
    {
        glDeleteSync(mSync);
    }
    mSync = nullptr;
}
