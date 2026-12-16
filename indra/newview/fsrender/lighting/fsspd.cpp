/**
 * @file fsspd.cpp
 * @brief FSPerfSinglePassDownsample: mip chains built in one compute dispatch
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

// See fsspd.h. The technique is AMD's FidelityFX Single Pass Downsampler (https://gpuopen.com/fidelityfx-spd/,
// MIT licensed reference); the code here and in fsSinglePassDownsampleC.glsl is this viewer's own.
// Raw GL, outside what LLRender tracks: the source is read on texture unit 42 during the dispatches only, and the
// SSR Hi-Z levels are bound on unit 44 for the trace programs (screenSpaceReflUtil.glsl layout binding). Other
// raw-unit features use 40, 41, 43, 45, 46 and 47. The group counter is shader storage binding 7 during the
// dispatches only (the occlusion culling uses 0 to 6).

#include "llviewerprecompiledheaders.h"

#include "fsrender/lighting/fsspd.h"
#include "fsrender/core/fsgpu.h"
#include "fsrender/core/fsshaderutil.h" // render-architecture: shared compute program build

#include "fsglstream.h"

#include "lldir.h"
#include "llfile.h"
#include "llgl.h"
#include "llglslshader.h"
#include "llrender.h"
#include "llrendertarget.h"
#include "llviewercontrol.h"

#include <sstream>

namespace
{
    constexpr GLuint FS_SPD_UNIT_SOURCE = 42;
    constexpr GLuint FS_SPD_UNIT_HIZ = 44;          // screenSpaceReflUtil.glsl layout binding
    constexpr GLuint FS_SPD_COUNTER_BINDING = 7;    // fsSinglePassDownsampleC.glsl
    constexpr U32 FS_SPD_MAX_IMAGES = 12;
    constexpr U32 FS_SPD_GROUP_LEVELS = 6;          // levels a group makes from its 64x64 tile
    constexpr U32 FS_SPD_TILE = 64;

    struct Program
    {
        GLuint mProgram = 0;
        GLint mSrc = -1;
        GLint mSrcLod = -1;
        GLint mSrcSize = -1;
        GLint mLevels = -1;
        GLint mOp = -1;
        GLint mRule = -1;
        GLint mGroups = -1;
    };

    Program sPrograms[2];       // R32F, R16F
    bool sProgramsTried = false;
    bool sProgramsReady = false;
    U32 sImages = 0;            // image units a dispatch may write (FS_SPD_IMAGES)
    FSGPUBuffer sCounter;

    // The SSR Hi-Z levels 1 and on (as level 0 and on), for a scene map of sHiZSrcWidth x sHiZSrcHeight
    FSGPUTexture sHiZ;
    U32 sHiZWidth = 0;
    U32 sHiZHeight = 0;
    U32 sHiZLevels = 0;
    U32 sHiZSrcWidth = 0;
    U32 sHiZSrcHeight = 0;
    bool sHiZBuilt = false;

    U32 half_size(U32 size)
    {
        return llmax(size >> 1, 1u);
    }

    U32 full_chain_levels(U32 width, U32 height)
    {
        U32 levels = 1;
        while ((llmax(width, height) >> levels) > 0)
        {
            ++levels;
        }
        return levels;
    }

    std::string read_shader(const std::string& file)
    {
        return FSShaderUtil::readShaderFile("deferred", file, "FSPerfSinglePassDownsample");
    }

    GLuint compile_compute(const std::string& body, const std::string& defines, const char* name)
    {
        std::string source = "#version 430 core\n";
        source += defines;
        source += body;
        return FSShaderUtil::buildComputeProgram(source, "FSPerfSinglePassDownsample", name);
    }

    void delete_programs()
    {
        for (Program& p : sPrograms)
        {
            if (p.mProgram)
            {
                glDeleteProgram(p.mProgram);
            }
            p = Program();
        }
        sCounter.release();
        sProgramsReady = false;
    }

    // Once per GL context (releaseGL starts over)
    bool ensure_programs()
    {
        if (sProgramsTried)
        {
            return sProgramsReady;
        }
        sProgramsTried = true;
        const std::string body = read_shader("fsSinglePassDownsampleC.glsl");
        if (body.empty())
        {
            return false;
        }
        // one burst of synchronous calls (limits, compile status, uniform locations) instead of a wait each
        FSGLStream::DirectScope direct;

        GLint compute_images = 0;
        GLint image_units = 0;
        glGetIntegerv(GL_MAX_COMPUTE_IMAGE_UNIFORMS, &compute_images);
        glGetIntegerv(GL_MAX_IMAGE_UNITS, &image_units);
        const S32 images = llmin(llmin(compute_images, image_units), (GLint)FS_SPD_MAX_IMAGES);
        if (images < (S32)FS_SPD_GROUP_LEVELS)
        {
            LL_INFOS("ShaderLoading") << "FSPerfSinglePassDownsample: the driver has " << images
                                      << " image units for compute shaders; the mip chains are built as before" << LL_ENDL;
            return false;
        }
        sImages = (U32)images;

        const char* formats[2] = { "r32f", "r16f" };
        for (U32 i = 0; i < 2; ++i)
        {
            std::string defines = llformat("#define FS_SPD_FORMAT %s\n#define FS_SPD_IMAGES %u\n", formats[i], sImages);
            Program& p = sPrograms[i];
            p.mProgram = compile_compute(body, defines, i ? "the R16F downsampler" : "the R32F downsampler");
            if (!p.mProgram)
            {
                delete_programs();
                return false;
            }
            p.mSrc = glGetUniformLocation(p.mProgram, "fs_spd_src");
            p.mSrcLod = glGetUniformLocation(p.mProgram, "fs_spd_src_lod");
            p.mSrcSize = glGetUniformLocation(p.mProgram, "fs_spd_src_size");
            p.mLevels = glGetUniformLocation(p.mProgram, "fs_spd_levels");
            p.mOp = glGetUniformLocation(p.mProgram, "fs_spd_op");
            p.mRule = glGetUniformLocation(p.mProgram, "fs_spd_rule");
            p.mGroups = glGetUniformLocation(p.mProgram, "fs_spd_groups");
            if (p.mSrc < 0 || p.mSrcSize < 0 || p.mLevels < 0)
            {
                LL_WARNS("ShaderLoading") << "FSPerfSinglePassDownsample: the program lacks its uniforms" << LL_ENDL;
                delete_programs();
                return false;
            }
        }

        // the group counter, 0 between dispatches
        const GLuint zero = 0;
        if (!sCounter.allocate(sizeof(GLuint), FSGPU::BUFFER_STORAGE, &zero, GL_DYNAMIC_DRAW))
        {
            delete_programs();
            return false;
        }

        LL_INFOS("ShaderLoading") << "FSPerfSinglePassDownsample: compute programs ready; up to " << sImages
                                  << " levels per dispatch" << LL_ENDL;
        sProgramsReady = true;
        return true;
    }

    void bind_untracked(GLuint unit, GLuint name)
    {
        glActiveTexture(GL_TEXTURE0 + unit);
        glBindTexture(GL_TEXTURE_2D, name);
        glActiveTexture(GL_TEXTURE0 + gGL.getCurrentTexUnitIndex());
    }

    void release_hiz()
    {
        if (sHiZ.isAllocated())
        {
            bind_untracked(FS_SPD_UNIT_HIZ, 0);
        }
        sHiZ.release();
        sHiZWidth = sHiZHeight = sHiZLevels = 0;
        sHiZSrcWidth = sHiZSrcHeight = 0;
        sHiZBuilt = false;
    }

    bool ensure_hiz(U32 width, U32 height, U32 levels)
    {
        if (sHiZ.isAllocated() && width == sHiZWidth && height == sHiZHeight && levels == sHiZLevels)
        {
            return true;
        }
        release_hiz();
        FSGLStream::DirectScope direct;
        // stored by the downsampler, sampled by it for the next group and by the SSR
        FSGPUTextureDesc desc;
        desc.mWidth = width;
        desc.mHeight = height;
        desc.mLevels = levels;
        desc.mFormat = GL_R32F;
        desc.mUsage = FSGPU::TEXTURE_STORAGE | FSGPU::TEXTURE_SAMPLED;
        desc.mMinFilter = GL_NEAREST_MIPMAP_NEAREST;
        desc.mMagFilter = GL_NEAREST;
        if (!sHiZ.allocate(desc))
        {
            return false;
        }
        sHiZWidth = width;
        sHiZHeight = height;
        sHiZLevels = levels;
        return true;
    }
}

namespace FSSPD
{
    bool enabled()
    {
        static LLCachedControl<bool> setting(gSavedSettings, "FSPerfSinglePassDownsample", false);
        return setting && gGLManager.mGLVersion >= 4.3f && glDispatchCompute && glMemoryBarrier && glBindImageTexture &&
            glTexStorage2D && glBindBufferBase && glBindSampler;
    }

    bool reduce(U32 src, bool src_is_depth, S32 src_lod, U32 width, U32 height, U32 dst, S32 dst_level, U32 levels,
                EOp op, ERule rule, bool half_float)
    {
        if (!src || !dst || !width || !height || !levels || !enabled() || !ensure_programs())
        {
            return false;
        }
        if (op == OP_MEAN && rule != RULE_PLAIN)
        {
            return false;   // the mean of a texel's overlapping footprint isn't what any chain here makes
        }
        const Program& p = sPrograms[half_float ? 1 : 0];
        const GLenum format = half_float ? GL_R16F : GL_R32F;
        gGL.flush();

        FSComputePass pass(p.mProgram);
        glUniform1i(p.mSrc, (GLint)FS_SPD_UNIT_SOURCE);
        glUniform1i(p.mOp, (GLint)op);
        glUniform1i(p.mRule, (GLint)rule);
        pass.storage(FS_SPD_COUNTER_BINDING, sCounter.name());
        // point sampling and no comparison for a depth texture; a texture's own (mipmapped) filtering otherwise,
        // which lets texelFetch reach the level read
        const GLuint depth_sampler = src_is_depth ? gGL.getDepthFetchSampler() : 0;

        GLuint cur_src = src;
        GLint cur_lod = src_lod;
        bool cur_depth = src_is_depth;
        U32 cur_w = width;
        U32 cur_h = height;
        U32 done = 0;
        while (done < levels)
        {
            U32 count = llmin(levels - done, sImages);
            if (count > FS_SPD_GROUP_LEVELS)
            {
                // the last group takes the levels after the sixth only when the sixth fits one tile
                U32 w6 = cur_w;
                U32 h6 = cur_h;
                for (U32 i = 0; i < FS_SPD_GROUP_LEVELS; ++i)
                {
                    w6 = half_size(w6);
                    h6 = half_size(h6);
                }
                if (w6 > FS_SPD_TILE || h6 > FS_SPD_TILE)
                {
                    count = FS_SPD_GROUP_LEVELS;
                }
            }

            pass.texture(FS_SPD_UNIT_SOURCE, cur_src);
            glBindSampler(FS_SPD_UNIT_SOURCE, cur_depth ? depth_sampler : 0);

            for (U32 k = 0; k < count; ++k)
            {
                pass.image(k, dst, GL_READ_WRITE, format, dst_level + (S32)(done + k));
            }

            const U32 w1 = half_size(cur_w);
            const U32 h1 = half_size(cur_h);
            const U32 tile1 = FS_SPD_TILE / 2;
            const U32 groups_x = (w1 + tile1 - 1) / tile1;
            const U32 groups_y = (h1 + tile1 - 1) / tile1;
            glUniform1i(p.mSrcLod, cur_lod);
            glUniform2i(p.mSrcSize, (GLint)cur_w, (GLint)cur_h);
            glUniform1i(p.mLevels, (GLint)count);
            glUniform1ui(p.mGroups, (GLuint)(groups_x * groups_y));
            pass.dispatch(groups_x, groups_y, 1);
            // a further dispatch samples the last level, stores the next ones and counts on the group counter (the
            // last dispatch's barrier is end()'s, below)
            if (done + count < levels)
            {
                FSGPU::barrier(FSGPU::IMAGE_WRITE | FSGPU::STORAGE_WRITE,
                               FSGPU::SAMPLED_READ | FSGPU::IMAGE_WRITE | FSGPU::STORAGE_WRITE);
            }

            // a further dispatch reads the last level made
            for (U32 k = 0; k < count; ++k)
            {
                cur_w = half_size(cur_w);
                cur_h = half_size(cur_h);
            }
            cur_src = dst;
            cur_lod = dst_level + (GLint)(done + count - 1);
            cur_depth = false;
            done += count;
        }

        // the counter's unbind also unbinds the generic binding
        pass.end(FSGPU::IMAGE_WRITE | FSGPU::STORAGE_WRITE, FSGPU::SAMPLED_READ | FSGPU::IMAGE_WRITE | FSGPU::STORAGE_WRITE);
        glBindSampler(FS_SPD_UNIT_SOURCE, 0);
        return true;
    }

    bool buildSSRHiZ(U32 depth_tex, U32 width, U32 height, U32 mip_levels)
    {
        sHiZBuilt = false;
        if (!enabled())
        {
            if (sHiZ.isAllocated())
            {
                release_hiz();  // the setting went off
            }
            return false;
        }
        if (!depth_tex || !width || !height || mip_levels < 2)
        {
            return false;
        }
        // levels 1 to mip_levels - 1 of the depth, as levels 0 and on of a texture half its size
        const U32 w = half_size(width);
        const U32 h = half_size(height);
        const U32 levels = mip_levels - 1;
        if (levels > full_chain_levels(w, h) || !ensure_programs())
        {
            return false;
        }
        if (!ensure_hiz(w, h, levels))
        {
            LL_WARNS_ONCE("Rendering") << "FSPerfSinglePassDownsample: could not make the SSR Hi-Z texture; built as before"
                                       << LL_ENDL;
            return false;
        }
        // the nearest depth, as hiZReduceF.glsl keeps it (the largest under reverse Z)
        const bool reverse_z = LLGLSLShader::sGlobalDefines.count("REVERSE_Z") > 0;
        if (!reduce(depth_tex, true, 0, width, height, sHiZ.name(), 0, levels, reverse_z ? OP_MAX : OP_MIN, RULE_ODD_OVERLAP,
                    false))
        {
            return false;
        }
        sHiZSrcWidth = width;
        sHiZSrcHeight = height;
        sHiZBuilt = true;
        return true;
    }

    void invalidateSSRHiZ()
    {
        sHiZBuilt = false;
    }

    void bindSSRHiZ(LLGLSLShader& shader, U32 width, U32 height)
    {
        static LLStaticHashedString fs_hiz_spd("fs_hiz_spd");
        const bool use = sHiZBuilt && sHiZ.isAllocated() && width == sHiZSrcWidth && height == sHiZSrcHeight;
        shader.uniform1i(fs_hiz_spd, use ? 1 : 0);
        if (use)
        {
            bind_untracked(FS_SPD_UNIT_HIZ, sHiZ.name());
        }
    }

    bool generateMeanMips(LLRenderTarget& rt)
    {
        const U32 width = rt.getWidth();
        const U32 height = rt.getHeight();
        const U32 tex = rt.getTexture();
        if (!tex || width < 2 || height < 2 || (width & (width - 1)) || (height & (height - 1)))
        {
            return false;   // the plain 2x2 mean is glGenerateMipmap's for power of two sizes only
        }
        // down to 1x1, as glGenerateMipmap makes them (the levels are there: the target's first flush made them)
        return reduce(tex, false, 0, width, height, tex, 1, full_chain_levels(width, height) - 1, OP_MEAN, RULE_PLAIN, true);
    }

    void releaseGL()
    {
        release_hiz();
        delete_programs();
        sProgramsTried = false;
        sImages = 0;
    }
}
