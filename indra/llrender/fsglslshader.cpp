/**
 * @file fsglslshader.cpp
 * @brief Firestorm's LLGLSLShader members and helpers: parallel shader compile, uniform array and matrix caches. Moved from llglslshader.cpp (2026-12-11), code unchanged.
 *
 * $LicenseInfo:firstyear=2026&license=fsviewerlgpl$
 * Second Life Viewer Source Code
 * Copyright (C) 2010, Linden Research, Inc.
 *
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

#include "linden_common.h"

#include "fsglslshader.h"

#include "llglslshader.h"
#include "llshadermgr.h"
#include "llrender.h"

bool LLGLSLShader::sFSLazyTextureEnable = false;
bool LLGLSLShader::sFSHeightFog = false;

// LLShaderMgr::loadShaderFile generates diffuseLookup (and its samplers) into every
// fragment file it is given indexed texture channels for. A program has one definition of it, so
// only the program's first fragment file gets the channels; later fragment files (helpers such as
// fsSoftParticlesF.glsl) and other stages get 0.
S32 fsIndexedChannelsFor(GLenum type, S32 channels, bool& lookup_done)
{
    if (type != GL_FRAGMENT_SHADER || channels <= 0 || lookup_done)
    {
        return type == GL_FRAGMENT_SHADER ? 0 : channels;
    }
    lookup_done = true;
    return channels;
}

// LLGLSLShader::unloadInternal: see fsglslshader.h. A few hundred entries, searched only when a program is unloaded.
bool fsIsSharedShaderObject(GLuint object)
{
    const LLShaderMgr* mgr = LLShaderMgr::fsInstanceOrNull();
    if (!mgr || !object)
    {
        return false;
    }
    for (const auto& entry : mgr->mFragmentShaderObjects)
    {
        if (entry.second == object)
        {
            return true;
        }
    }
    for (const auto& entry : mgr->mVertexShaderObjects)
    {
        if (entry.second == object)
        {
            return true;
        }
    }
    return false;
}

// Fork blocks with fixed binding points outside the enum above, set once per link
// (and per load from the binary cache, which also comes through here). Looking the index up at
// every bind instead cost a main-to-render-thread sync each time.
// Called from LLGLSLShader::mapUniforms.
void fsBindUniformBlocks(GLuint program_object)
{
    static const std::pair<const char*, GLuint> fs_ubos[] =
    {
        { "FSAvatarCapsules", 13 }, // FSAvatarOcclusion::UBO_BINDING (fsavatarocclusion.h)
        { "FSAvatarWeather", 16 }, // Weather: FSAvatarWeather::UBO_BINDING (fsavatarweather.h); 14, 15: the batched lights
    };
    for (const auto& fs_ubo : fs_ubos)
    {
        GLuint fs_index = glGetUniformBlockIndex(program_object, fs_ubo.first);
        if (fs_index != GL_INVALID_INDEX)
        {
            glUniformBlockBinding(program_object, fs_index, fs_ubo.second);
        }
    }
}

// Parallel shader compile (FSPerfParallelShaderCompile, LLShaderMgr::fsRunBatched)
bool LLGLSLShader::fsSubmitShader()
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_SHADER;

    LLShaderMgr* mgr = LLShaderMgr::instance();

    // This program's own objects are covered by its link status; only shared objects
    // (loadBasicShaders) stay on the manager's list to be checked one by one
    const size_t first_object = mgr->mFSPendingObjects.size();
    bool submitted = true;
    bool fs_lookup_done = false; // diffuseLookup into the first fragment file only
    for (const auto& file : mShaderFiles)
    {
        //GLuint handle = mgr->loadShaderFile(file.first, mShaderLevel, file.second, &mDefines, mFeatures.mIndexedTextureChannels);
        GLuint handle = mgr->loadShaderFile(file.first, mShaderLevel, file.second, &mDefines, fsIndexedChannelsFor(file.second, mFeatures.mIndexedTextureChannels, fs_lookup_done));
        if (handle)
        {
            attachObject(handle);
        }
        else
        {
            submitted = false;
        }
    }
    mgr->mFSPendingObjects.resize(first_object);

    if (!submitted)
    {
        // Missing file or GL error before the compile even started: take the classic path,
        // which has the shader level fallback
        return fsCreateShaderSync();
    }

    if (!mgr->attachShaderFeatures(this))
    {
        unloadInternal();
        return false;
    }

    // As mapAttributes(): reserved attributes get consistent locations before linking
    for (U32 i = 0; i < mgr->mReservedAttribs.size(); i++)
    {
        glBindAttribLocation(mProgramObject, i, (const GLchar*)mgr->mReservedAttribs[i].c_str());
    }
    glLinkProgram(mProgramObject);

    mFSPending = true;
    mgr->fsAddPendingProgram(this);
    return true;
}

bool LLGLSLShader::fsCreateShaderSync()
{
    LLShaderMgr* mgr = LLShaderMgr::instance();
    const bool batching = mgr->mFSBatching;
    mgr->mFSBatching = false;
    const bool success = createShader();
    mgr->mFSBatching = batching;
    return success;
}

bool LLGLSLShader::fsResolveShader()
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_SHADER;
    FSGLStream::DirectScope fs_direct_gl; // render thread: one hand-over of the context instead of a wait per call

    mFSPending = false;

    LLShaderMgr* mgr = LLShaderMgr::instance();
    if (mProgramObject == 0 || !mgr->fsCheckLinkStatus(mProgramObject))
    {
        // Left as is: the batch is loaded again the classic way, which logs the error
        return false;
    }

    // As link()
    mgr->saveCachedProgramBinary(this);

    mFSLinked = true;
    const bool success = fsFinishCreateShader(true);
    mFSLinked = false;
    return success && mProgramObject != 0;
}

// For the uniform*v calls of count 2 and more, which used to upload every time: true when the
// program already holds these count elements (words 32 bit words each, of the call's type tag) at
// location, otherwise remembers them. The caller also checks the first element against mValue, the last
// value any call put at location, so a single value set there since is caught. Arrays are only ever set
// whole from their first location (uniforms are looked up by name). Larger arrays aren't cached.
bool LLGLSLShader::fsArrayUnchanged(GLint location, U32 count, U8 type, U8 words, const void* v)
{
    constexpr GLint MAX_CACHED_LOCATION = 4096;
    constexpr U32 MAX_CACHED_WORDS = 256;
    if (count < 2 || location < 0 || location >= MAX_CACHED_LOCATION || !v)
    {
        return false;
    }
    if ((size_t)location >= mFSArrayValue.size())
    {
        mFSArrayValue.resize((size_t)location + 1);
    }
    FSArrayValue& held = mFSArrayValue[location];
    const U32 total = count * words;
    if (total > MAX_CACHED_WORDS)
    {
        held.mCount = 0;
        return false;
    }
    if (held.mCount == count && held.mType == type && memcmp(held.mWords.data(), v, (size_t)total * sizeof(U32)) == 0)
    {
        return true;
    }
    const U32* words_in = static_cast<const U32*>(v);
    held.mWords.assign(words_in, words_in + total);
    held.mCount = count;
    held.mType = type;
    return false;
}

// True when the program already holds this single matrix at location (the call can be skipped);
// otherwise remembers it. Arrays and transposed matrices aren't cached: they make what is known unknown.
bool LLGLSLShader::fsMatrixUnchanged(GLint location, U32 count, GLboolean transpose, const GLfloat* v, U8 size)
{
    constexpr GLint MAX_CACHED_LOCATION = 4096;
    if (location < 0 || location >= MAX_CACHED_LOCATION || !v)
    {
        return false;
    }
    if (count != 1 || transpose)
    {
        for (GLint loc = location; loc < location + (GLint)count && (size_t)loc < mFSMatValue.size(); ++loc)
        {
            mFSMatValue[loc].mSize = 0;
        }
        return false;
    }
    if ((size_t)location >= mFSMatValue.size())
    {
        mFSMatValue.resize((size_t)location + 1);
    }
    FSMatrixValue& held = mFSMatValue[location];
    const size_t bytes = (size_t)size * sizeof(F32);
    if (held.mSize == size && memcmp(held.mV, v, bytes) == 0)
    {
        return true;
    }
    memcpy(held.mV, v, bytes);
    held.mSize = size;
    return false;
}

// createShader(): inside a batch, true with the program submitted (result: fsSubmitShader()'s).
bool LLGLSLShader::fsSubmitIfBatching(bool& result)
{
    // Parallel shader compile: inside a batch, submit and finish later
    LLShaderMgr::instance()->fsNoteProgramCreated(this, mUsingBinaryProgram);
    if (!mUsingBinaryProgram && LLShaderMgr::instance()->fsIsBatching())
    {
        result = fsSubmitShader();
        return true;
    }
    return false;
}

// bind(): true when a batched program can't be used yet (it failed, and is loaded again the classic way).
bool LLGLSLShader::fsSkipPendingBind()
{
    // Parallel shader compile: finish a batched program before its first use. If it
    // failed, its batch is loaded again the classic way, so skip this use rather than assert.
    if (mFSPending && !LLShaderMgr::instance()->fsResolvePendingProgram(this) && mProgramObject == 0)
    {
        return true;
    }
    return false;
}

// Deferred uniforms (fsglslshadermembers.h)
void LLGLSLShader::fsDefer(const LLStaticHashedString& name, bool is_int, U8 count, GLfloat x, GLfloat y, GLfloat z, GLfloat w)
{
    for (FSDeferredUniform& held : mFSDeferred)
    {
        if (held.mName == &name || *held.mName == name) // the same name from another static: the hash
        {
            held = { &name, { x, y, z, w }, count, is_int };
            return;
        }
    }
    mFSDeferred.push_back({ &name, { x, y, z, w }, count, is_int });
}

void LLGLSLShader::fsDeferUniform1i(const LLStaticHashedString& name, GLint v)
{
    fsDefer(name, true, 1, (GLfloat)v, 0.f, 0.f, 0.f);
}

void LLGLSLShader::fsDeferUniform1f(const LLStaticHashedString& name, GLfloat v)
{
    fsDefer(name, false, 1, v, 0.f, 0.f, 0.f);
}

void LLGLSLShader::fsDeferUniform2f(const LLStaticHashedString& name, GLfloat x, GLfloat y)
{
    fsDefer(name, false, 2, x, y, 0.f, 0.f);
}

void LLGLSLShader::fsDeferUniform4f(const LLStaticHashedString& name, GLfloat x, GLfloat y, GLfloat z, GLfloat w)
{
    fsDefer(name, false, 4, x, y, z, w);
}

// bind(), with the program bound: the values in the order they were first deferred
void LLGLSLShader::fsApplyDeferred()
{
    for (const FSDeferredUniform& held : mFSDeferred)
    {
        if (held.mInt)
        {
            uniform1i(*held.mName, (GLint)held.mV[0]);
        }
        else if (held.mCount == 1)
        {
            uniform1f(*held.mName, held.mV[0]);
        }
        else if (held.mCount == 2)
        {
            uniform2f(*held.mName, held.mV[0], held.mV[1]);
        }
        else
        {
            uniform4f(*held.mName, held.mV[0], held.mV[1], held.mV[2], held.mV[3]);
        }
    }
    mFSDeferred.clear();
}
