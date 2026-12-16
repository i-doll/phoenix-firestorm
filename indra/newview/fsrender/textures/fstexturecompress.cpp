/**
 * @file fstexturecompress.cpp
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

#include "llviewerprecompiledheaders.h"

#include "fsrender/textures/fstexturecompress.h"
#include "fsrender/core/fsgpu.h"

#include "fsrender/core/fsframehooks.h"
#include "fsrender/core/fsrenderlifecycle.h"
#include "fsrender/core/fsshaderutil.h"

#include "fsglstream.h"
#include "llglslshader.h"
#include "llimagegl.h"
#include "llrender.h"
#include "llviewertexture.h"
#include "llviewercontrol.h"

#include <unordered_set>
#include <vector>

namespace
{
    constexpr GLuint SOURCE_UNIT = 1;   // the texture read, through LLTexUnit so its cache stays right

    struct Program
    {
        GLuint mProgram = 0;
        GLint mLevel = -1;
        GLint mSize = -1;
        GLint mSRGB = -1;
        GLint mOffset = -1;
    };
    enum Mode { MODE_BC1, MODE_BC3, MODE_BC5, MODE_BC7, MODE_COUNT };
    const char* const MODE_NAMES[MODE_COUNT] = { "the BC1 encoder", "the BC3 encoder", "the BC5 encoder", "the BC7 encoder" };

    bool is_bc7(U32 format)
    {
        return format == GL_COMPRESSED_RGBA_BPTC_UNORM || format == GL_COMPRESSED_SRGB_ALPHA_BPTC_UNORM;
    }
    Program sPrograms[MODE_COUNT];
    bool sTried = false;
    bool sReady = false;

    struct Scratch
    {
        GLuint mTexture = 0;
        S32 mWidth = 0;                 // in blocks
        S32 mHeight = 0;
    };
    Scratch sScratch[2];                // RG32UI (BC1), RGBA32UI (BC3, BC5, BC7)

    std::vector<LLPointer<LLImageGL>> sPending;
    std::unordered_set<LLImageGL*> sQueued;

    // stats for the log line
    U32 sDone = 0;
    F64 sLastLog = 0.0;

    bool setting()
    {
        static LLCachedControl<bool> on(gSavedSettings, "FSRenderTextureCompress", false);
        return on;
    }

    void delete_gl()
    {
        for (Program& p : sPrograms)
        {
            if (p.mProgram)
            {
                glDeleteProgram(p.mProgram);
            }
            p = Program();
        }
        for (Scratch& s : sScratch)
        {
            if (s.mTexture)
            {
                LLImageGL::deleteTextures(1, &s.mTexture);
            }
            s = Scratch();
        }
        sTried = false;
        sReady = false;
    }

    void release_gl()
    {
        delete_gl();
        sPending.clear();
        sQueued.clear();
    }

    void shaders_loaded()
    {
        for (Program& p : sPrograms)
        {
            if (p.mProgram)
            {
                glDeleteProgram(p.mProgram);
            }
            p = Program();
        }
        sTried = false;
        sReady = false;
    }

    bool ensure_programs()
    {
        if (sTried)
        {
            return sReady;
        }
        sTried = true;
        const std::string body = FSShaderUtil::readShaderFile("deferred", "fsBCEncodeC.glsl", "FSRenderTextureCompress");
        if (body.empty())
        {
            return false;
        }
        FSGLStream::DirectScope direct;
        for (U32 i = 0; i < MODE_COUNT; ++i)
        {
            std::string source = "#version 430 core\n";
            source += llformat("#define FS_BC_ALPHA %u\n#define FS_BC_RG %u\n#define FS_BC_BC7 %u\n", i == MODE_BC3 ? 1u : 0u,
                               i == MODE_BC5 ? 1u : 0u, i == MODE_BC7 ? 1u : 0u);
            source += body;
            Program& p = sPrograms[i];
            p.mProgram = FSShaderUtil::buildComputeProgram(source, "FSRenderTextureCompress", MODE_NAMES[i],
                                                           "textures stay uncompressed");
            if (!p.mProgram)
            {
                delete_gl();
                sTried = true;
                return false;
            }
            p.mLevel = glGetUniformLocation(p.mProgram, "fs_bc_level");
            p.mSize = glGetUniformLocation(p.mProgram, "fs_bc_size");
            p.mSRGB = glGetUniformLocation(p.mProgram, "fs_bc_srgb");
            p.mOffset = glGetUniformLocation(p.mProgram, "fs_bc_offset");
            glUseProgram(p.mProgram);
            glUniform1i(glGetUniformLocation(p.mProgram, "fs_bc_src"), (GLint)SOURCE_UNIT);
            glUniform1i(glGetUniformLocation(p.mProgram, "fs_bc_dst"), 0);
        }
        glUseProgram(LLGLSLShader::sCurBoundShader);
        sReady = true;
        return true;
    }

    // A scratch texture of at least w x h blocks; a mip atlas: level 0 at the left, the smaller ones in a column
    // to its right, so no level overwrites one whose copy may still be pending
    bool ensure_scratch(bool alpha, S32 w, S32 h)
    {
        Scratch& s = sScratch[alpha ? 1 : 0];
        if (s.mTexture && s.mWidth >= w && s.mHeight >= h)
        {
            return true;
        }
        if (s.mTexture)
        {
            LLImageGL::deleteTextures(1, &s.mTexture);
        }
        s.mWidth = llmax(w, s.mWidth);
        s.mHeight = llmax(h, s.mHeight);
        LLImageGL::generateTextures(1, &s.mTexture, GL_TEXTURE_2D);
        if (!s.mTexture)
        {
            s = Scratch();
            return false;
        }
        LLTexUnit* unit = gGL.getTexUnit(0);
        unit->bindManual(LLTexUnit::TT_TEXTURE, s.mTexture);
        glTexStorage2D(GL_TEXTURE_2D, 1, alpha ? GL_RGBA32UI : GL_RG32UI, s.mWidth, s.mHeight);
        unit->unbind(LLTexUnit::TT_TEXTURE);
        return true;
    }

    S32 blocks(S32 texels)
    {
        return (texels + 3) / 4;
    }

    // Whether the image can be encoded now, and as what
    bool eligible(LLImageGL* img, U32& format, bool& alpha, bool& srgb, S32& levels)
    {
        static LLCachedControl<U32> min_size(gSavedSettings, "FSRenderTextureCompressMinSize", 64);
        if (img->getNumRefs() <= 1 || !img->getHasGLTexture() || img->mFSCompressedFormat || img->fsHasReadback() ||
            img->getTarget() != LLTexUnit::TT_TEXTURE || !img->fsAllowCompression() || !img->getFSHasMipMaps() ||
            img->getDiscardLevel() < 0 || img->getFormatType() != GL_UNSIGNED_BYTE)
        {
            return false;
        }
        // only colour (BC1, BC3), only a PBR normal map (BC5, BC7 under FSRenderSpecularAA) or only a PBR metallic-roughness map (BC7, linear, no
        // alpha): anything taken for more than one use, or as other data (legacy normal, specular), stays as it is
        const bool as_normal = img->mFSRoles == LLImageGL::FS_ROLE_NORMAL;
        const bool as_orm = img->mFSRoles == LLImageGL::FS_ROLE_ORM;
        if (img->mFSRoles != LLImageGL::FS_ROLE_COLOR && !as_normal && !as_orm)
        {
            return false;
        }
        static LLCachedControl<bool> normals(gSavedSettings, "FSRenderTextureCompressNormals", true);
        if (as_normal && !normals)
        {
            return false;
        }
        static LLCachedControl<bool> orm_maps(gSavedSettings, "FSRenderTextureCompressMetallicRoughness", true);
        if (as_orm && !orm_maps)
        {
            return false;
        }
        const bool rgba_primary = img->getPrimaryFormat() == GL_RGBA;
        switch (img->fsFormatInternal())
        {
        case GL_RGB:
        case GL_RGB8:
            alpha = false;
            srgb = false;
            break;
        case GL_RGBA:
        case GL_RGBA8:
            alpha = rgba_primary;
            srgb = false;
            break;
        case GL_SRGB:
        case GL_SRGB8:
            alpha = false;
            srgb = true;
            break;
        case GL_SRGB_ALPHA:
        case GL_SRGB8_ALPHA8:
            alpha = rgba_primary;
            srgb = true;
            break;
        default:
            return false;
        }
        const S32 discard = img->getDiscardLevel();
        const S32 w = img->getWidth(discard);
        const S32 h = img->getHeight(discard);
        // powers of two only: a level of another size isn't a whole number of 4x4 blocks, and the size
        // dataFormatBytes gives it then is less than GL wants (GL_INVALID_VALUE: the level, and so the texture, missing)
        if (w < (S32)min_size || h < (S32)min_size || (w & (w - 1)) || (h & (h - 1)))
        {
            return false;
        }
        if (as_normal)
        {
            if (srgb)
            {
                return false;   // a normal map's values are linear
            }
            alpha = false;
            // FSRenderSpecularAA: BC7 with z kept, at the same size. Its filter reads how much shorter than unit a
            // mip's averaged normal is (detail that cancelled out, which it turns into roughness); BC5 holds x and
            // y only and the shaders rebuild z at unit length, so distant bumpy surfaces kept their sparkle. BC5
            // keeps x and y a little more exactly otherwise. A map already encoded keeps its format until reloaded.
            static LLCachedControl<bool> specular_aa(gSavedSettings, "FSRenderSpecularAA", false);
            static LLCachedControl<F32> specular_aa_strength(gSavedSettings, "FSRenderSpecularAAStrength", 0.25f);
            format = specular_aa && specular_aa_strength > 0.f ? GL_COMPRESSED_RGBA_BPTC_UNORM : GL_COMPRESSED_RG_RGTC2;
        }
        else if (as_orm)
        {
            // occlusion, roughness and metallic in r, g and b; glTF gives its alpha no use. BC7, not BC1: BC1's one
            // four-entry line through all three channels can't follow channels that vary independently (metallic
            // edges over a roughness gradient), which showed as blotchy, stepped reflections; BC7 picks per block
            // between one 16-level line and a channel on a line of its own (about 14 dB better, at twice BC1's
            // size). It keeps the texture's own sRGB-ness so the shaders read the same values (it is linear data,
            // normally RGB8).
            alpha = false;
            format = srgb ? GL_COMPRESSED_SRGB_ALPHA_BPTC_UNORM : GL_COMPRESSED_RGBA_BPTC_UNORM;
        }
        else
        {
            format = alpha ? (srgb ? GL_COMPRESSED_SRGB_ALPHA_S3TC_DXT5_EXT : GL_COMPRESSED_RGBA_S3TC_DXT5_EXT)
                           : (srgb ? GL_COMPRESSED_SRGB_ALPHA_S3TC_DXT1_EXT : GL_COMPRESSED_RGBA_S3TC_DXT1_EXT);
        }
        // the levels the texture has (as fsMakeWritable counts them), down to 4x4
        const S32 total = llmax(img->getMaxDiscardLevel() - discard + 1, 1);
        levels = 0;
        while (levels < total && llmin(w >> levels, h >> levels) >= 4)
        {
            ++levels;
        }
        return levels > 0;
    }

    // Encodes img's levels into a fresh BC texture and gives it to img. False: nothing changed.
    bool encode(LLImageGL* img, U32 format, bool alpha, bool srgb, S32 levels)
    {
        // BC3, BC5 and BC7 blocks are 128 bits (an RGBA32UI scratch texel), BC1's 64 (RG32UI)
        const bool wide = alpha || format == GL_COMPRESSED_RG_RGTC2 || is_bc7(format);
        const Mode mode = format == GL_COMPRESSED_RG_RGTC2 ? MODE_BC5 : is_bc7(format) ? MODE_BC7 : alpha ? MODE_BC3 : MODE_BC1;
        const S32 discard = img->getDiscardLevel();
        const S32 w = img->getWidth(discard);
        const S32 h = img->getHeight(discard);
        const S32 bw0 = blocks(w);
        const S32 bh0 = blocks(h);
        // the atlas: level 0, then the rest in a column to its right (each at most half the one above)
        if (!ensure_scratch(wide, bw0 + (levels > 1 ? blocks(w >> 1) : 0), bh0 + levels))
        {
            return false;
        }
        const Scratch& scratch = sScratch[wide ? 1 : 0];
        const Program& prog = sPrograms[mode];

        GLuint fresh = 0;
        LLImageGL::generateTextures(1, &fresh, GL_TEXTURE_2D);
        if (!fresh)
        {
            return false;
        }
        gGL.flush();
        LLTexUnit* unit0 = gGL.getTexUnit(0);
        unit0->bindManual(LLTexUnit::TT_TEXTURE, fresh);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL, 0);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, levels - 1);
        for (S32 l = 0; l < levels; ++l)
        {
            const S32 lw = llmax(w >> l, 1);
            const S32 lh = llmax(h >> l, 1);
            glCompressedTexImage2D(GL_TEXTURE_2D, l, format, lw, lh, 0, (GLsizei)LLImageGL::dataFormatBytes(format, lw, lh), nullptr);
        }
        unit0->unbind(LLTexUnit::TT_TEXTURE);

        {
            FSComputePass pass(prog.mProgram);
            pass.texture(SOURCE_UNIT, img->getTexName());
            glUniform1i(prog.mSRGB, srgb ? 1 : 0);
            pass.image(0, scratch.mTexture, GL_WRITE_ONLY, wide ? GL_RGBA32UI : GL_RG32UI);
            S32 y = 0;
            for (S32 l = 0; l < levels; ++l)
            {
                const S32 lw = llmax(w >> l, 1);
                const S32 lh = llmax(h >> l, 1);
                const S32 bw = blocks(lw);
                const S32 bh = blocks(lh);
                const S32 x0 = l == 0 ? 0 : bw0;
                const S32 y0 = l == 0 ? 0 : y;
                glUniform1i(prog.mLevel, l);
                glUniform2i(prog.mSize, lw, lh);
                glUniform2i(prog.mOffset, x0, y0);
                pass.dispatch((GLuint)((bw + 7) / 8), (GLuint)((bh + 7) / 8), 1);
                // the copy reads the scratch, the next level's dispatch stores into it again
                FSGPU::barrier(FSGPU::IMAGE_WRITE, FSGPU::TEXTURE_TRANSFER | FSGPU::IMAGE_WRITE);
                glCopyImageSubData(scratch.mTexture, GL_TEXTURE_2D, 0, x0, y0, 0, fresh, GL_TEXTURE_2D, l, 0, 0, 0, bw, bh, 1);
                if (l > 0)
                {
                    y += bh;
                }
            }
            // no end(): each level's barrier is above, before its copy; the pass unbinds and restores as it goes out of scope
        }
        unit0->activate();

        img->fsAdoptCompressed(fresh, format, levels);
        sDone++;
        return true;
    }

    // AfterPresent: a few of the queued textures
    void process(FSFrameHookContext&)
    {
        if (!setting())
        {
            // switched off: the queue (it holds references to the images) and the programs and scratch textures go
            // (textures already compressed stay as they are)
            release_gl();
            return;
        }
        if (sPending.empty())
        {
            return;
        }
        // only when there is work: an idle frame spends no zone of the frame's budget on it
        LL_PROFILE_GPU_ZONE("texture compress");
        if (!ensure_programs())
        {
            sPending.clear();
            sQueued.clear();
            return;
        }
        static LLCachedControl<U32> per_frame(gSavedSettings, "FSRenderTextureCompressPerFrame", 16);
        constexpr S64 MAX_TEXELS = 8 * 1024 * 1024;     // a frame's worth: a few tenths of a millisecond
        U32 count = 0;
        S64 texels = 0;
        size_t i = 0;
        for (; i < sPending.size() && count < (U32)per_frame && texels < MAX_TEXELS; ++i)
        {
            // a texture name without waiting for the render thread: with the stream's pool empty, glCreateTextures
            // would wait for everything queued (a frame's stall after a teleport's burst of loads). The rest wait for
            // a later frame, when the pool has refilled.
            if (!FSGLStream::reserveTextures(GL_TEXTURE_2D, 1))
            {
                break;
            }
            LLImageGL* img = sPending[i].get();
            sQueued.erase(img);
            U32 format = 0;
            bool alpha = false;
            bool srgb = false;
            S32 levels = 0;
            if (!img || !eligible(img, format, alpha, srgb, levels))
            {
                continue;
            }
            if (encode(img, format, alpha, srgb, levels))
            {
                ++count;
                // a BC7 texel costs about four of BC1's (two candidate encodings, 16 levels)
                texels += (S64)img->getWidth(img->getDiscardLevel()) * img->getHeight(img->getDiscardLevel()) * (is_bc7(format) ? 4 : 1);
            }
        }
        sPending.erase(sPending.begin(), sPending.begin() + i);

        const F64 now = LLTimer::getTotalSeconds();
        if (sDone && now - sLastLog > 30.0)
        {
            sLastLog = now;
            const FSTextureCompress::Stats st = FSTextureCompress::stats();
            LL_INFOS("FSTextureCompress") << "FSRenderTextureCompress: " << st.mHeld << " textures held compressed in "
                                          << (st.mHeldBytes >> 20) << " MB, " << (st.mSavedBytes >> 20)
                                          << " MB less than uncompressed (colour " << st.mColor << ", normal " << st.mNormal
                                          << ", metallic-roughness " << st.mOrm << "); all textures "
                                          << (LLImageGL::getTextureBytesAllocated() >> 20) << " MB; " << sDone
                                          << " encodes since login, " << sPending.size() << " queued" << LL_ENDL;
        }
    }

    bool process_active()
    {
        // and once more after it is switched off, to let go of what it holds
        return !sPending.empty() || (!setting() && (sTried || sScratch[0].mTexture || sScratch[1].mTexture));
    }

    // LLImageGL::sFSNewTexture, main thread
    void note_new_texture(LLImageGL* img)
    {
        if (!img || !setting() || sQueued.count(img))
        {
            return;
        }
        sQueued.insert(img);
        sPending.emplace_back(img);
    }

    struct Install
    {
        Install() { LLImageGL::sFSNewTexture = &note_new_texture; }
    };
    Install sInstall;

    LLTrace::BlockTimerStatHandle FTM_FS_TEXTURE_COMPRESS("FS Texture Compress");
    FSFrameHooks::Registration sProcess(FSFramePoint::AfterPresent, 500, "FS Texture Compress", FTM_FS_TEXTURE_COMPRESS,
                                        &process, &process_active,
                                        { FSFrameHooks::readsWrites(FSFrameResource::TEXTURES, FSGPU::SAMPLED_READ,
                                                                    FSGPU::TEXTURE_TRANSFER) });
    FSRenderLifecycle::Registration sLifecycle("FSTextureCompress", &shaders_loaded, &release_gl);
}

namespace FSTextureCompress
{
    bool enabled()
    {
        return setting();
    }

    // What is held compressed now, against what the same levels take uncompressed (RGB counted as the RGBA8 the
    // driver keeps). A walk of every image: worked out at most once a second.
    Stats stats()
    {
        static Stats cached;
        static F64 last = -1.0;
        const F64 now = LLTimer::getTotalSeconds();
        if (last >= 0.0 && now - last < 1.0)
        {
            cached.mQueued = (U32)sPending.size();
            cached.mEncodes = sDone;
            return cached;
        }
        last = now;
        Stats st;
        for (LLImageGL* img : LLImageGL::sImageList)
        {
            if (!img || !img->mFSCompressedFormat || img->getDiscardLevel() < 0)
            {
                continue;
            }
            const S32 w = img->getWidth(img->getDiscardLevel());
            const S32 h = img->getHeight(img->getDiscardLevel());
            const U64 held = (U64)LLImageGL::dataFormatBytes(img->mFSCompressedFormat, w, h) * 4 / 3;
            const U64 full = (U64)w * h * 4 * 4 / 3;
            ++st.mHeld;
            st.mHeldBytes += held;
            st.mSavedBytes += full > held ? full - held : 0;
            if (img->mFSCompressedRole == LLImageGL::FS_ROLE_NORMAL)
            {
                ++st.mNormal;
            }
            else if (img->mFSCompressedRole == LLImageGL::FS_ROLE_ORM)
            {
                ++st.mOrm;
            }
            else
            {
                ++st.mColor;
            }
        }
        st.mQueued = (U32)sPending.size();
        st.mEncodes = sDone;
        cached = st;
        return st;
    }
}

// LLViewerTexture::addFace: what the texture is used as, moved from llviewertexture.cpp
void LLViewerTexture::fsNoteTextureRole(U32 ch)
{
    // FSRenderTextureCompress: what it is used as
    if (mGLTexturep.notNull())
    {
        // PBR faces bind their material's maps here too: base colour and emissive are colour, the GLTF normal a normal map,
        // the metallic-roughness map an ORM map.
        // Channel 1 is the legacy normal map on faces (ALTERNATE_DIFFUSE_MAP shares it, only for the sky's sun and moon):
        // data, as its alpha holds the environment intensity
        U8 role = LLImageGL::FS_ROLE_DATA;
        if (ch == LLRender::DIFFUSE_MAP || ch == LLRender::BASECOLOR_MAP || ch == LLRender::EMISSIVE_MAP)
        {
            role = LLImageGL::FS_ROLE_COLOR;
        }
        else if (ch == LLRender::GLTF_NORMAL_MAP)
        {
            role = LLImageGL::FS_ROLE_NORMAL;
        }
        else if (ch == LLRender::METALLIC_ROUGHNESS_MAP)
        {
            role = LLImageGL::FS_ROLE_ORM;
        }
        mGLTexturep->fsAddRole(role);
    }
}
