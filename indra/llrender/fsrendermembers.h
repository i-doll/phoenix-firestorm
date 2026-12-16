/**
 * @file fsrendermembers.h
 * @brief The fork's LLRender members, kept out of llrender.h. That header includes this file once, as the last
 * thing in the LLRender class body, just before its closing brace. No include guard: it is only ever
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

// Included inside class LLRender (llrender.h), once, at the end of the class body: no include guard.

public:
    // Vulkanstorm 0df59c8a39: sampler object (GL 3.3) that reads a depth texture as plain depth: compare
    // mode off, nearest filtering, clamp to edge, whatever the texture's own state. Created on
    // first use; 0 below GL 3.3.
    U32 getDepthFetchSampler();

    // FSRenderUICap: while on, the two factor blendFunc blends alpha as coverage
    // (one, one minus source alpha), so a UI drawn into a cleared buffer comes out premultiplied
    // and composites over the scene exactly as drawing it there directly would
    void fsSetPremultipliedAlpha(bool on);
    bool fsBlendFuncPremultiplied(eBlendFactor sfactor, eBlendFactor dfactor); // blendFunc(): true when blended here
    bool mFSPremultipliedAlpha = false;

    U32 getLightHash() const { return mLightHash; } // changes whenever a light's state does

    void invalidateFastBinds(); // see LLTexUnit::invalidateFastBind

    // Alchemy PBR port (af229ee18e3)
    // The GBuffer normal attachment is GL_RGBA16 when the deferred targets are HDR and
    // GL_RGB10_A2 when they are not, which changes how many bits its blue channel has to spend
    // on the packed geometric normal -- 16 versus 10. Latched by addDeferredAttachments from the
    // same decision that picks the format, because llrender cannot read settings and a shader
    // compiled against the wrong assumption unpacks noise.
    static bool sGBufferNormHDR;

private:
    U32             mDepthFetchSampler = 0; // Vulkanstorm 0df59c8a39: see getDepthFetchSampler()
