/**
 * @file fswaterppr.cpp
 * @brief FSRenderWaterPPR: pixel-projected reflections of the scene in the water plane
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

// See fswaterppr.h. The table is two R32UI images at least the staged scene's size (fsWaterPPRC.glsl: the nearest
// mirrored depth and the winning source pixel). They only grow: dynamic resolution and snapshots change the staged
// scene's size often, and both shaders address them with texelFetch inside fs_ppr_size, the size in use, so a
// larger image serves as is. They shrink once the size in use has stayed well below theirs for a while.
// The source image is read by the water's SSR program through usampler2D fs_ppr_source on texture unit 46, outside
// what LLRender tracks; the compute pass reads the depth on unit 47. Both are bound here and the active unit put back.
// The other raw units are listed in fsaerialperspective.cpp.

#include "llviewerprecompiledheaders.h"

#include "fsrender/environment/fswaterppr.h"
#include "fsrender/core/fsgpu.h"
#include "fsrender/core/fsshaderutil.h" // render-architecture: shared compute program build

#include "fsglstream.h"

#include "lldir.h"
#include "llfile.h"
#include "llgl.h"
#include "llglslshader.h"
#include "llrender.h"
#include "llviewercontrol.h"

#include <sstream>

namespace
{
    constexpr GLuint FS_PPR_UNIT_SOURCE = 46;   // screenSpaceReflWaterF.glsl layout binding
    constexpr GLuint FS_PPR_UNIT_DEPTH = 47;

    bool sProgramTried = false;
    GLuint sProgram = 0;
    GLint sSizeLoc = -1;
    GLint sPlaneLoc = -1;
    GLint sProjLoc = -1;
    GLint sInvProjLoc = -1;
    GLint sPhaseLoc = -1;
    GLint sDepthLoc = -1;

    constexpr U32 FS_PPR_SHRINK_FRAMES = 300;   // builds in a row at under half the images' area before they shrink

    FSGPUTexture sKey;
    FSGPUTexture sSource;
    U32 sWidth = 0;             // the size in use (the staged scene's)
    U32 sHeight = 0;
    U32 sAllocWidth = 0;        // the images' size
    U32 sAllocHeight = 0;
    U32 sSmallFrames = 0;

    bool sBuilt = false;        // this frame's table is ready for the water
    F32 sPlane[4] = { 0.f, 0.f, 1.f, 0.f };

    bool enabled()
    {
        static LLCachedControl<bool> setting(gSavedSettings, "FSRenderWaterPPR", false);
        return setting && gGLManager.mGLVersion >= 4.3f && glDispatchCompute && glMemoryBarrier && glBindImageTexture &&
            glTexStorage2D;
    }

    std::string read_shader(const std::string& file)
    {
        return FSShaderUtil::readShaderFile("deferred", file, "FSRenderWaterPPR");
    }

    // Once per GL context (releaseGL starts over)
    bool ensure_program()
    {
        if (sProgramTried)
        {
            return sProgram != 0;
        }
        sProgramTried = true;
        const std::string body = read_shader("fsWaterPPRC.glsl");
        if (body.empty())
        {
            return false;
        }
        FSGLStream::DirectScope direct;

        std::string source = "#version 430 core\n";
        if (LLGLSLShader::sGlobalDefines.count("REVERSE_Z"))
        {
            source += "#define REVERSE_Z 1\n";
        }
        source += body;
        GLuint program = FSShaderUtil::buildComputeProgram(source, "FSRenderWaterPPR", "the projection");
        if (!program)
        {
            return false;
        }
        sProgram = program;
        sSizeLoc = glGetUniformLocation(program, "fs_ppr_size");
        sPlaneLoc = glGetUniformLocation(program, "fs_ppr_plane");
        sProjLoc = glGetUniformLocation(program, "fs_ppr_proj");
        sInvProjLoc = glGetUniformLocation(program, "fs_ppr_inv_proj");
        sPhaseLoc = glGetUniformLocation(program, "fs_ppr_phase");
        sDepthLoc = glGetUniformLocation(program, "fs_ppr_depth");
        return true;
    }

    void release_images()
    {
        sKey.release();
        sSource.release();
        sWidth = sHeight = 0;
        sAllocWidth = sAllocHeight = 0;
        sSmallFrames = 0;
        sBuilt = false;
    }

    // usage: both are loaded, stored and cleared (glClearTexSubImage); the source is also sampled by the water
    bool make_image(FSGPUTexture& image, U32 width, U32 height, U32 usage)
    {
        FSGPUTextureDesc desc;
        desc.mWidth = width;
        desc.mHeight = height;
        desc.mFormat = GL_R32UI;
        desc.mUsage = usage;
        desc.mMinFilter = desc.mMagFilter = GL_NEAREST;
        return image.allocate(desc);
    }

    // Images that hold width x height, grown when they don't and shrunk to it after a long stretch well below
    bool ensure_images(U32 width, U32 height)
    {
        if (sKey.isAllocated() && sSource.isAllocated() && width <= sAllocWidth && height <= sAllocHeight)
        {
            if ((U64)width * height * 2 < (U64)sAllocWidth * sAllocHeight)
            {
                ++sSmallFrames;
            }
            else
            {
                sSmallFrames = 0;
            }
            if (sSmallFrames < FS_PPR_SHRINK_FRAMES)
            {
                sWidth = width;
                sHeight = height;
                return true;
            }
        }
        const U32 alloc_width = (sKey.isAllocated() && sSmallFrames < FS_PPR_SHRINK_FRAMES) ? llmax(width, sAllocWidth) : width;
        const U32 alloc_height = (sKey.isAllocated() && sSmallFrames < FS_PPR_SHRINK_FRAMES) ? llmax(height, sAllocHeight) : height;
        release_images();
        const U32 image_usage = FSGPU::TEXTURE_STORAGE | FSGPU::TEXTURE_COPY_DST;
        if (!make_image(sKey, alloc_width, alloc_height, image_usage) ||
            !make_image(sSource, alloc_width, alloc_height, image_usage | FSGPU::TEXTURE_SAMPLED))
        {
            release_images();
            return false;
        }
        sAllocWidth = alloc_width;
        sAllocHeight = alloc_height;
        sWidth = width;
        sHeight = height;
        return true;
    }

    void bind_untracked(GLuint unit, GLuint name)
    {
        glActiveTexture(GL_TEXTURE0 + unit);
        glBindTexture(GL_TEXTURE_2D, name);
        glActiveTexture(GL_TEXTURE0 + gGL.getCurrentTexUnitIndex());
    }
}

namespace FSWaterPPR
{
    bool build(U32 depth_tex, U32 width, U32 height, const F32 plane[4], const F32* proj, const F32* inv_proj)
    {
        sBuilt = false;
        if (!enabled())
        {
            if (sKey.isAllocated() || sSource.isAllocated())
            {
                release_images();   // the setting went off
            }
            return false;
        }
        if (!depth_tex || !width || !height || !ensure_program())
        {
            return false;
        }
        // The camera within 25 cm of the water's plane (plane[3]: its distance, the camera at the origin): the
        // mirrored scene lands on a line, which reflects nothing useful and piles every pixel's writes onto it. The
        // water marches its reflections then.
        if (std::fabs(plane[3]) < 0.25f)
        {
            return false;
        }
        if (!ensure_images(width, height))
        {
            LL_WARNS_ONCE("Rendering") << "FSRenderWaterPPR: could not allocate its images; the water marches its reflections"
                                       << LL_ENDL;
            return false;
        }
        LL_PROFILE_GPU_ZONE("water ppr");
        gGL.flush();

        for (U32 i = 0; i < 4; ++i)
        {
            sPlane[i] = plane[i];
        }

        FSComputePass pass(sProgram);
        pass.texture(FS_PPR_UNIT_DEPTH, depth_tex);
        // Point sampling with compare mode off, whatever the depth texture's own state: on AMD a texelFetch through
        // a depth texture whose state isn't complete for it returns 0, and every pixel would read as sky
        glBindSampler(FS_PPR_UNIT_DEPTH, gGL.getDepthFetchSampler());
        glUniform1i(sDepthLoc, (GLint)FS_PPR_UNIT_DEPTH);
        glUniform2i(sSizeLoc, (GLint)width, (GLint)height);
        glUniform4fv(sPlaneLoc, 1, plane);
        glUniformMatrix4fv(sProjLoc, 1, GL_FALSE, proj);
        glUniformMatrix4fv(sInvProjLoc, 1, GL_FALSE, inv_proj);
        pass.image(0, sKey.name(), GL_READ_WRITE, GL_R32UI);
        pass.image(1, sSource.name(), GL_READ_WRITE, GL_R32UI);

        const GLuint groups_x = (width + 7) / 8;
        const GLuint groups_y = (height + 7) / 8;
        // Phase 0 clears both images to all ones. A clear command (OpenGL 4.4) where the driver has one; it is
        // ordered before the dispatches that follow without a barrier. The clearing dispatch otherwise.
        GLint first_phase = 0;
        if (glClearTexSubImage)
        {
            const GLuint none = 0xFFFFFFFFu;
            glClearTexSubImage(sKey.name(), 0, 0, 0, 0, (GLsizei)width, (GLsizei)height, 1, GL_RED_INTEGER, GL_UNSIGNED_INT, &none);
            glClearTexSubImage(sSource.name(), 0, 0, 0, 0, (GLsizei)width, (GLsizei)height, 1, GL_RED_INTEGER, GL_UNSIGNED_INT, &none);
            first_phase = 1;
        }
        for (GLint phase = first_phase; phase < 3; ++phase)
        {
            if (phase > first_phase)
            {
                FSGPU::barrier(FSGPU::IMAGE_WRITE, FSGPU::IMAGE_READ | FSGPU::IMAGE_WRITE);
            }
            glUniform1i(sPhaseLoc, phase);
            pass.dispatch(groups_x, groups_y, 1);
        }
        // the SSR samples the source; the next frame's passes store into both again
        pass.end(FSGPU::IMAGE_WRITE, FSGPU::SAMPLED_READ | FSGPU::IMAGE_WRITE);
        glBindSampler(FS_PPR_UNIT_DEPTH, 0);
        sBuilt = true;
        return true;
    }

    void bindForWater(LLGLSLShader& shader)
    {
        static LLStaticHashedString fs_water_ppr("fs_water_ppr");
        static LLStaticHashedString fs_ppr_plane("fs_ppr_plane");
        static LLStaticHashedString fs_ppr_size("fs_ppr_size");
        shader.uniform1f(fs_water_ppr, sBuilt ? 1.f : 0.f);
        if (!sBuilt)
        {
            return;
        }
        shader.uniform4f(fs_ppr_plane, sPlane[0], sPlane[1], sPlane[2], sPlane[3]);
        shader.uniform2f(fs_ppr_size, (F32)sWidth, (F32)sHeight);
        bind_untracked(FS_PPR_UNIT_SOURCE, sSource.name());
    }

    void unbind()
    {
        if (sBuilt)
        {
            bind_untracked(FS_PPR_UNIT_SOURCE, 0);
        }
        sBuilt = false;
    }

    void releaseIfOff()
    {
        if ((sKey.isAllocated() || sSource.isAllocated()) && !enabled())
        {
            release_images();
        }
    }

    void releaseGL()
    {
        release_images();
        if (sProgram)
        {
            glDeleteProgram(sProgram);
        }
        sProgram = 0;
        sProgramTried = false;
    }
}
