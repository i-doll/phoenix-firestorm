/**
 * @file fstexturecompress.h
 * @brief FSRenderTextureCompress: textures encoded on the GPU as BC1, BC3, BC5 or BC7 after they load.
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

#ifndef FS_TEXTURECOMPRESS_H
#define FS_TEXTURECOMPRESS_H

#include "stdtypes.h"

// Every texture that gets new pixels (LLImageGL::sFSNewTexture) is queued; a few a frame (at AfterPresent) are
// encoded by fsBCEncodeC.glsl into a fresh BC texture, level by level, which then replaces the image's GL texture
// (LLImageGL::fsAdoptCompressed). Only textures of one role (LLImageGL::mFSRoles): colour (diffuse, base colour,
// emissive), PBR normal maps (BC5, or BC7 under FSRenderSpecularAA; FSRenderTextureCompressNormals) or PBR metallic-roughness maps (BC7, linear,
// FSRenderTextureCompressMetallicRoughness); not legacy normal or specular maps, which keep a value in alpha. With
// mips, 8 bits a channel, at least FSRenderTextureCompressMinSize on each side. RGB: BC1 (an eighth of the memory
// the driver gives it as RGBA8); RGBA: BC3 (a quarter). Any later upload makes the texture uncompressed again,
// and it is queued again.
namespace FSTextureCompress
{
    bool enabled();

    struct Stats
    {
        U32 mHeld = 0;          // textures held compressed now
        U32 mColor = 0;         // of them colour (BC1, BC3)
        U32 mNormal = 0;        // PBR normal maps (BC5 or BC7)
        U32 mOrm = 0;           // PBR metallic-roughness maps (BC7)
        U64 mHeldBytes = 0;     // what they take, all levels
        U64 mSavedBytes = 0;    // less than the same levels uncompressed
        U32 mQueued = 0;        // waiting to be encoded
        U32 mEncodes = 0;       // since login
    };
    // Main thread; walks every image at most once a second
    Stats stats();
}

#endif // FS_TEXTURECOMPRESS_H
