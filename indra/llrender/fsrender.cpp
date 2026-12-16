/**
 * @file fsrender.cpp
 * @brief Firestorm's LLRender and LLTexUnit members: filter state cache, sampler objects, premultiplied UI alpha, TAA uniforms. Moved from llrender.cpp (2026-12-11), code unchanged.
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

#include "linden_common.h"

#include "fsrender.h"
#include "fstaajitter.h"

#include "llrender.h"
#include "llgl.h"
#include "llglslshader.h"
#include "llimagegl.h" // LLImageGL::fsMakeNameWritable

bool LLTexUnit::sFSDSABinds = false;

// Never destroyed: a thread's thread_local objects go before the static ones, and gPipeline's render targets,
// released by its destructor after main returned, unregistered their textures from a map already gone (an
// access violation on every exit). One small map per GL thread, left to the process's exit.
std::unordered_map<U32, U32>& filter_cache_state()
{
    thread_local std::unordered_map<U32, U32>* state = new std::unordered_map<U32, U32>();
    return *state;
}

// See LLGLSLShader::sFSLazyTextureEnable
bool LLTexUnit::isEnabledAs(eTextureType type) const
{
    return mIndex >= 0 && type != TT_NONE && mCurrTexType == type && !gGL.mDirty;
}

// Render target filter state cache
//static
void LLTexUnit::registerFilterCacheTexture(U32 tex)
{
    if (tex)
    {
        filter_cache_state()[tex] = 0;
    }
}

//static
void LLTexUnit::unregisterFilterCacheTexture(U32 tex)
{
    filter_cache_state().erase(tex);
}

bool LLTexUnit::isFilteringOptionCached(eTextureFilterOptions option) const
{
    // The state is the texture's, whichever unit is active. A caller that finds it not cached
    // must make this unit active before setTextureFilteringOption, that's where the
    // glTexParameter calls land.
    if (mIndex < 0 || mCurrTexture == 0 || option == TFO_ANISOTROPIC || gGL.mDirty)
    {
        return false;
    }

    auto it = filter_cache_state().find(mCurrTexture);
    return it != filter_cache_state().end()
        && it->second == (FILTER_CACHE_VALID | (mHasMipMaps ? FILTER_CACHE_MIPS : 0) | (U32)option);
}

// Vulkanstorm 0df59c8a39: sampler objects
U32 LLRender::getDepthFetchSampler()
{
    if (!mDepthFetchSampler && gGLManager.mGLVersion >= 3.29f)
    {
        glGenSamplers(1, &mDepthFetchSampler);
        glSamplerParameteri(mDepthFetchSampler, GL_TEXTURE_COMPARE_MODE, GL_NONE);
        glSamplerParameteri(mDepthFetchSampler, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glSamplerParameteri(mDepthFetchSampler, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glSamplerParameteri(mDepthFetchSampler, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glSamplerParameteri(mDepthFetchSampler, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    }
    return mDepthFetchSampler;
}

void LLTexUnit::bindSampler(U32 sampler)
{
    if (mIndex < 0 || mCurrSampler == sampler)
    {
        return;
    }
    gGL.flush();
    glBindSampler(mIndex, sampler);
    mCurrSampler = sampler;
}

// Material shader uniforms that follow the TAA jitter, set with the projection (LLRender::syncMatrices).
void fsSyncJitterUniforms(LLGLSLShader* shader)
{
    // FSRenderTAATextureBias: the material shaders' texture LOD bias follows the
    // jitter, which reloads the projection whenever it is set or cleared (fstaajitter.h)
    if (FSTAAJitter::lodBiasCompiled())
    {
        static LLStaticHashedString s_taa_lod_bias("fs_taa_lod_bias");
        shader->uniform1f(s_taa_lod_bias, FSTAAJitter::lodBias());
    }
    // FSRenderAlphaHash: the same way (no-op for programs without it)
    {
        static LLStaticHashedString s_alpha_hash("fs_alpha_hash");
        if (shader->getUniformLocation(s_alpha_hash) >= 0)
        {
            F32 strength = 0.f;
            F32 offset = 0.f;
            FSTAAJitter::alphaHash(strength, offset);
            shader->uniform3f(s_alpha_hash, strength, offset, offset);
        }
    }
}

void LLRender::fsSetPremultipliedAlpha(bool on)
{
    if (mFSPremultipliedAlpha != on)
    {
        flush();
        mFSPremultipliedAlpha = on;
        // the next blendFunc must reach GL whatever it asks for
        mCurrBlendColorSFactor = mCurrBlendColorDFactor = BF_UNDEF;
        mCurrBlendAlphaSFactor = mCurrBlendAlphaDFactor = BF_UNDEF;
        // and GL must not keep the old func until then: draws that rely on the current blend
        // state would use the wrong form, so issue BT_ALPHA (premultiplied or not) right away
        blendFunc(BF_SOURCE_ALPHA, BF_ONE_MINUS_SOURCE_ALPHA);
    }
}

// Forget bindFast's bound texture on every unit
void LLRender::invalidateFastBinds()
{
    for (LLTexUnit& unit : mTexUnits)
    {
        unit.invalidateFastBind();
    }
}

// LLTexUnit::setTextureAddressModeFast(): true when the texture took the mode here.
bool LLTexUnit::fsAddressModeWritable(eTextureAddressMode mode, eTextureType tex_type)
{
    // FSPerfGPUDrivenPBRBindless: a texture that had a bindless handle can't take new parameters,
    // its image moves to a copy (bound here) first
    // Only 2D textures get handles; one that is locked and already has this mode keeps it
    if (tex_type == TT_TEXTURE)
    {
        const S32 unit = gGL.getCurrentTexUnitIndex();
        if (LLImageGL::fsMakeNameWritable(gGL.getTexUnit(unit)->mCurrTexture, unit, (S32)mode, -1, false))
        {
            return true;
        }
    }
    return false;
}

// LLTexUnit::setTextureFilteringOptionFast(): true when the texture took the filtering here.
bool LLTexUnit::fsFilteringOptionWritable(eTextureFilterOptions option, eTextureType tex_type)
{
    // FSPerfGPUDrivenPBRBindless: a texture that had a bindless handle can't take new parameters,
    // its image moves to a copy (bound here) first
    // Only 2D textures get handles; one that is locked and already has this filtering keeps it
    if (tex_type == TT_TEXTURE)
    {
        const S32 unit = gGL.getCurrentTexUnitIndex();
        if (LLImageGL::fsMakeNameWritable(gGL.getTexUnit(unit)->mCurrTexture, unit, -1, (S32)option, mHasMipMaps))
        {
            return true;
        }
    }
    return false;
}

// LLTexUnit::setTextureFilteringOptionFast(), last
void LLTexUnit::fsRecordFilteringOption(eTextureFilterOptions option, eTextureType tex_type)
{
    // Record what was just applied for the texture bound to the active unit
    if (!filter_cache_state().empty())
    {
        // glTexParameter acts on the active unit, which is not necessarily this one
        const LLTexUnit* active = gGL.getTexUnit(gGL.getCurrentTexUnitIndex());
        if (active && active->mCurrTexType == tex_type && active->mCurrTexture != 0)
        {
            auto it = filter_cache_state().find(active->mCurrTexture);
            if (it != filter_cache_state().end())
            {
                // anisotropic level is a global that can change, never cache it
                it->second = (option == TFO_ANISOTROPIC) ? 0 : (FILTER_CACHE_VALID | (mHasMipMaps ? FILTER_CACHE_MIPS : 0) | (U32)option);
            }
        }
        else
        { // can't tell which texture was affected, forget everything
            for (auto& entry : filter_cache_state())
            {
                entry.second = 0;
            }
        }
    }
}

// LLRender::blendFunc(eBlendFactor, eBlendFactor): true when it blended here (premultiplied).
bool LLRender::fsBlendFuncPremultiplied(eBlendFactor sfactor, eBlendFactor dfactor)
{
    // FSRenderUICap: the UI buffer keeps coverage in alpha, so it stays premultiplied
    // over the frame. Additive types (BT_ADD, BT_ADD_WITH_ALPHA) leave alpha alone: covering it
    // would darken the scene behind the added light. BT_MULT* can't be expressed premultiplied
    // (the result depends on the scene under the buffer) and composites approximately.
    if (mFSPremultipliedAlpha)
    {
        if (dfactor == BF_ONE)
        {
            blendFunc(sfactor, dfactor, BF_ZERO, BF_ONE);
        }
        else
        {
            blendFunc(sfactor, dfactor, BF_ONE, BF_ONE_MINUS_SOURCE_ALPHA);
        }
        return true;
    }
    return false;
}
