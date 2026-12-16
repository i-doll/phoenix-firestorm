/**
 * @file fstexunitmembers.h
 * @brief The fork's LLTexUnit members, kept out of llrender.h. That header includes this file once, as the last
 * thing in the LLTexUnit class body, just before its closing brace. No include guard: it is only ever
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

// Included inside class LLTexUnit (llrender.h), once, at the end of the class body: no include guard.

public:
    // FSPerfDSATextureBinds (GL 4.5 only): bindFast binds with glBindTextureUnit, which needs no
    // glActiveTexture first
    static bool sFSDSABinds;

    // Filter state cache for render target textures (per GL thread).
    // Registered texture names get their filtering state recorded whenever it is set through
    // LLTexUnit, so LLRenderTarget::bindTexture can skip redundant glTexParameter calls.
    static void registerFilterCacheTexture(U32 tex);
    static void unregisterFilterCacheTexture(U32 tex);
    // True when setTextureFilteringOption(option) on this unit would not change any GL state
    bool isFilteringOptionCached(eTextureFilterOptions option) const;

    // Forget what bindFast last bound on this unit, so its next call really binds.
    // Must be called by anything that binds a texture on this unit without going through
    // LLTexUnit, or that deletes a texture which may be bound.
    void invalidateFastBind() { mFastBoundTex = 0; }

    // True when enable(type) would change nothing: the unit already has this texture type and
    // the GL state is known. LLGLSLShader::enableTexture then leaves the active unit alone while
    // LLGLSLShader::sFSLazyTextureEnable is set, and the bind that follows activates the unit
    // only if it really binds something.
    bool isEnabledAs(eTextureType type) const;

    // setTextureAddressModeFast() and setTextureFilteringOptionFast() (fsrender.cpp): FSPerfGPUDrivenPBRBindless,
    // true when the texture took the parameters here; then the filter state cache records what was applied
    bool fsAddressModeWritable(eTextureAddressMode mode, eTextureType tex_type);
    bool fsFilteringOptionWritable(eTextureFilterOptions option, eTextureType tex_type);
    void fsRecordFilteringOption(eTextureFilterOptions option, eTextureType tex_type);

    // Vulkanstorm 0df59c8a39: GL 3.3 sampler objects: bind a sampler object to this unit, where it
    // overrides the bound texture's own filtering, wrap and compare state; 0 restores the
    // texture's state. Whoever binds a sampler must bind 0 again after its pass.
    void bindSampler(U32 sampler);
    U32 getCurrSampler() const { return mCurrSampler; }

protected:
    U32                 mCurrSampler = 0; // Vulkanstorm 0df59c8a39: sampler object bound to this unit
    // texture name and target bindFast last bound on this unit (0 = unknown)
    U32                 mFastBoundTex = 0;
    eTextureType        mFastBoundType = TT_NONE;
