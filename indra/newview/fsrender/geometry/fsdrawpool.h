/**
 * @file fsdrawpool.h
 * @brief What lldrawpool.cpp and fsdrawpool.cpp share: the fork's matrix palette upload; the avatar shadow
 * pass helpers lldrawpoolavatar.cpp calls; the glow and bump pool helpers lldrawpoolsimple.cpp and
 * lldrawpoolbump.cpp call.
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

#ifndef FS_DRAWPOOL_H
#define FS_DRAWPOOL_H

#include "stdtypes.h"
#include "llvoavatar.h" // LLVOAvatar::MatrixPaletteCache

class LLDrawInfo;
class LLMeshSkinInfo;
class LLViewerTexture;

// Uploads a palette to the bound program unless it has this build already, or with
// FSPerfRiggedPaletteBuffer writes it into this frame's palette buffer (once) and binds its range
void fs_upload_palette(const LLVOAvatar::MatrixPaletteCache& mpc, U32 count, const LLVOAvatar* avatar,
                       const LLMeshSkinInfo* skin);

// RenderAvatarShadowDetail (lldrawpoolavatar.cpp): the avatar shadow passes set up, and the pass a shadow pass
// number stands for
S32 fsAvatarShadowDetail();
S32 fsAvatarShadowPass(S32 pass);

// LLDrawPoolGlow::renderPostDeferred: true in a reflection probe face, where glow (alpha only) draws nothing
bool fsSkipGlowInCubeSnapshot();

// LLDrawPoolBump::renderDeferred: Skip repeated alpha cutoff and bump binds
// Faces are sorted by bumpmap then texture, so the alpha-mask cutoff and the
// bump-image bind (an image lookup + texture bind) repeat across runs of faces.
// Skip them when unchanged. (bindBumpMap's only side effect, addTextureStats, is
// max-based on the source texture, so skipping a repeat is a no-op there too.)
struct FSBumpBinds
{
    void bind(LLDrawInfo& params, S32 bump_channel);

    U8 lastBump = 255;
    LLViewerTexture* lastBumpTex = nullptr;
    F32 lastAlpha = -1.f;
};

#endif // FS_DRAWPOOL_H
