/**
 * @file fsscreenspaceshadows.cpp
 * @brief FSRenderScreenSpaceShadows: screen-space contact shadows for the sun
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

// See fsscreenspaceshadows.h, and fsScreenSpaceShadowsC.glsl for how the compute pass walks the screen.
//
// The light's point on the screen is the projection of its direction, (x, y) / w of proj * (dir, 0). With w > 0
// the light is in front of the camera and the rays run toward that point; with w < 0 it is behind, the point is
// the projection of the opposite direction, and the rays run away from it. Near w = 0 the light is side on and the
// point is far off screen, the rays nearly parallel: it is pulled in to FS_SSS_MAX_REACH pixels from the screen's
// centre (keeping its direction), close enough for float precision in the shader and too far to bend a 64 pixel
// ray by a measurable amount.
//
// FSRenderScreenSpaceShadowsHalfRes runs the compute pass on a grid of half the screen's width and height: a
// first dispatch (fsScreenSpaceShadowsDownC.glsl) writes the nearest view distance of each 2x2 block into an R32F
// image, the trace reads that in place of the depth buffer and writes a half-size R8 visibility, and the fragment
// pass (fsScreenSpaceShadowsF.glsl, FS_SSS_UPSAMPLE) brings it back to full size matching distances, so shadow
// edges don't bleed across silhouettes. A quarter of the pixels, each ray twice as long on the grid (the pixel
// count per ray is the same), and the depth conversion done once per texel instead of once per line read.
//
// The compute passes read through texture unit 47, outside what LLRender tracks, and only for the length of
// their dispatches, as fswaterppr.cpp does for its own pass (the two never overlap); the images are written
// through image unit 0, also bound for the dispatches only. The fragment pass binds the images through the
// program's own texture channels.

#include "llviewerprecompiledheaders.h"

#include "fsrender/shadows/fsscreenspaceshadows.h"
#include "fsrender/core/fsgpu.h"
#include "fsrender/core/fsdrawutil.h" // render-architecture: fsDrawScreenTriangle
#include "fsrender/core/fsshaderutil.h" // render-architecture: shared compute program build
#include "fsrender/core/fsframedata.h"      // FSRenderTemporalFilter, the jitter
#include "fsrender/core/fstemporalfilter.h"
#include "fstaajitter.h"
#include "pipeline.h"

#include "fsglstream.h"
#include "fsreversez.h"

#include "lldir.h"
#include "llfile.h"
#include "llgl.h"
#include "llglslshader.h"
#include "llrender.h"
#include "llrendertarget.h"
#include "llshadermgr.h"
#include "llvertexbuffer.h"
#include "llviewercontrol.h"
#include "llviewershadermgr.h"

#include <glm/gtc/type_ptr.hpp>

#include <cmath>
#include <sstream>

extern bool gCubeSnapshot;

namespace
{
    constexpr GLuint FS_SSS_UNIT_DEPTH = 47;    // during the dispatches only
    constexpr S32 FS_SSS_WAVE = 64;             // pixels per work group (fsScreenSpaceShadowsC.glsl)
    constexpr S32 FS_SSS_BAND_VEC4 = 65;        // fs_sss_band_start's size (fsScreenSpaceShadowsC.glsl)
    constexpr S32 FS_SSS_MAX_BANDS = FS_SSS_BAND_VEC4 * 4 - 1;  // the last entry is the total
    constexpr U32 FS_SSS_DOWN_GROUP = 8;        // fsScreenSpaceShadowsDownC.glsl's work group, 8 x 8
    constexpr U32 FS_SSS_MAX_GROUPS_X = 65535;  // the dispatch size every OpenGL 4.3 driver allows per axis
    constexpr F64 FS_SSS_MAX_REACH = 524288.0;  // the light's point is kept this close to the screen's centre (pixels)

    // A compute program and its uniforms (those a program doesn't use stay -1, which glUniform ignores)
    struct ComputeProgram
    {
        bool mTried = false;
        GLuint mProgram = 0;
        GLint mLocDepth = -1;
        GLint mLocSize = -1;
        GLint mLocScreen = -1;
        GLint mLocProj = -1;
        GLint mLocInvProj = -1;
        GLint mLocLightDir = -1;
        GLint mLocParams = -1;
        GLint mLocPixelAngle = -1;
        GLint mLocLight = -1;
        GLint mLocAxis = -1;
        GLint mLocBand0 = -1;
        GLint mLocBands = -1;
        GLint mLocBandStart = -1;
        GLint mLocHalfSize = -1;
    };

    // the trace at full resolution from the depth buffer [0], and at half from the half-size distances [1]
    ComputeProgram sTrace[2];
    // the half-size distances from the depth buffer
    ComputeProgram sDown;

    // the trace's visibility (R8, the trace's grid size)
    FSGPUTexture sImage;
    FSTemporalFilter sTemporal("Screen space shadows");    // FSRenderTemporalFilter: the visibility's history
    U32 sWidth = 0;
    U32 sHeight = 0;
    // the half-size view distances (R32F), with FSRenderScreenSpaceShadowsHalfRes
    FSGPUTexture sDist;
    U32 sDistWidth = 0;
    U32 sDistHeight = 0;

    // the fragment passes: the multiply over the light map at full size, the same from half size, and the march
    // without compute shaders
    LLGLSLShader sApplyProgram;
    LLGLSLShader sUpsampleProgram;
    LLGLSLShader sMarchProgram;
    bool sApplyTried = false;
    bool sUpsampleTried = false;
    bool sMarchTried = false;

    enum FragmentKind
    {
        FRAGMENT_APPLY,
        FRAGMENT_UPSAMPLE,
        FRAGMENT_MARCH
    };

    const LLStaticHashedString sSize("fs_sss_size");
    const LLStaticHashedString sScreen("fs_sss_screen");
    const LLStaticHashedString sProj("fs_sss_proj");
    const LLStaticHashedString sInvProj("fs_sss_inv_proj");
    const LLStaticHashedString sLightDir("fs_sss_light_dir");
    const LLStaticHashedString sParams("fs_sss_params");
    const LLStaticHashedString sPixelAngle("fs_sss_pixel_angle");

    bool compute_supported()
    {
        return gGLManager.mGLVersion >= 4.3f && glDispatchCompute && glMemoryBarrier && glBindImageTexture && glTexStorage2D;
    }

    std::string read_shader(const std::string& file)
    {
        return FSShaderUtil::readShaderFile("deferred", file, "FSRenderScreenSpaceShadows");
    }

    // Once per shader load (loadShaders starts over): fsScreenSpaceShadowsUtil.glsl, then body_file
    bool ensure_compute(ComputeProgram& prog, const char* body_file, const char* defines)
    {
        if (prog.mTried)
        {
            return prog.mProgram != 0;
        }
        prog.mTried = true;
        if (!compute_supported())
        {
            return false;
        }
        const std::string util = read_shader("fsScreenSpaceShadowsUtil.glsl");
        const std::string body = read_shader(body_file);
        if (util.empty() || body.empty())
        {
            return false;
        }
        FSGLStream::DirectScope direct;

        std::string source = "#version 430 core\n";
        if (LLGLSLShader::sGlobalDefines.count("REVERSE_Z"))
        {
            source += "#define REVERSE_Z 1\n";
        }
        source += defines;
        source += util;
        source += "\n";
        source += body;
        GLuint program = FSShaderUtil::buildComputeProgram(source, "FSRenderScreenSpaceShadows", std::string(body_file) + " (" + defines + ")", "the fragment march is used");
        if (!program)
        {
            return false;
        }
        prog.mProgram = program;
        prog.mLocDepth = glGetUniformLocation(program, "depthMap");
        prog.mLocSize = glGetUniformLocation(program, "fs_sss_size");
        prog.mLocScreen = glGetUniformLocation(program, "fs_sss_screen");
        prog.mLocProj = glGetUniformLocation(program, "fs_sss_proj");
        prog.mLocInvProj = glGetUniformLocation(program, "fs_sss_inv_proj");
        prog.mLocLightDir = glGetUniformLocation(program, "fs_sss_light_dir");
        prog.mLocParams = glGetUniformLocation(program, "fs_sss_params");
        prog.mLocPixelAngle = glGetUniformLocation(program, "fs_sss_pixel_angle");
        prog.mLocLight = glGetUniformLocation(program, "fs_sss_light");
        prog.mLocAxis = glGetUniformLocation(program, "fs_sss_axis");
        prog.mLocBand0 = glGetUniformLocation(program, "fs_sss_band0");
        prog.mLocBands = glGetUniformLocation(program, "fs_sss_bands");
        prog.mLocBandStart = glGetUniformLocation(program, "fs_sss_band_start");
        prog.mLocHalfSize = glGetUniformLocation(program, "fs_sss_half_size");
        return true;
    }

    void unload_compute(ComputeProgram& prog)
    {
        if (prog.mProgram)
        {
            glDeleteProgram(prog.mProgram);
        }
        prog = ComputeProgram();
    }

    // Built on first use: the setting doesn't rebuild the shaders
    bool ensure_fragment(LLGLSLShader& shader, bool& tried, FragmentKind kind)
    {
        if (tried)
        {
            return shader.isComplete();
        }
        tried = true;
        shader.mName = kind == FRAGMENT_MARCH      ? "FS Screen Space Shadows March"
                       : kind == FRAGMENT_UPSAMPLE ? "FS Screen Space Shadows Upsample"
                                                   : "FS Screen Space Shadows Apply";
        shader.mShaderFiles.clear();
        shader.clearPermutations();
        shader.mShaderFiles.push_back(std::make_pair("deferred/postDeferredNoTCV.glsl", GL_VERTEX_SHADER));
        shader.mShaderFiles.push_back(std::make_pair("deferred/fsScreenSpaceShadowsF.glsl", GL_FRAGMENT_SHADER));
        if (kind != FRAGMENT_APPLY)
        {
            shader.addPermutation(kind == FRAGMENT_MARCH ? "FS_SSS_MARCH" : "FS_SSS_UPSAMPLE", "1");
            shader.mShaderFiles.push_back(std::make_pair("deferred/fsScreenSpaceShadowsUtil.glsl", GL_FRAGMENT_SHADER));
        }
        shader.mShaderLevel = LLViewerShaderMgr::instance()->getShaderLevel(LLViewerShaderMgr::SHADER_DEFERRED);
        if (!shader.createShader())
        {
            LL_WARNS("ShaderLoading") << shader.mName << " failed to build, screen-space shadows stay off" << LL_ENDL;
            shader.unload();
            return false;
        }
        return true;
    }

    void release_texture(FSGPUTexture& tex, U32& width, U32& height)
    {
        tex.release();
        width = height = 0;
    }

    void release_images()
    {
        release_texture(sImage, sWidth, sHeight);
        release_texture(sDist, sDistWidth, sDistHeight);
    }

    // usage: written by the compute passes, sampled by the fragment passes, plus extra_usage
    bool ensure_texture(FSGPUTexture& tex, U32& cur_width, U32& cur_height, GLenum format, U32 width, U32 height, U32 extra_usage = 0)
    {
        if (tex.isAllocated() && cur_width == width && cur_height == height)
        {
            return true;
        }
        release_texture(tex, cur_width, cur_height);
        FSGPUTextureDesc desc;
        desc.mWidth = width;
        desc.mHeight = height;
        desc.mFormat = format;
        desc.mUsage = FSGPU::TEXTURE_STORAGE | FSGPU::TEXTURE_SAMPLED | extra_usage;
        desc.mMinFilter = GL_NEAREST;
        desc.mMagFilter = GL_NEAREST;
        desc.mWrap = GL_CLAMP_TO_EDGE;
        if (!tex.allocate(desc))
        {
            return false;
        }
        cur_width = width;
        cur_height = height;
        return true;
    }

    // The visibility image. The dispatches write every texel each frame, so it isn't cleared per frame; it is
    // cleared to lit once when made (OpenGL 4.4, where the driver has it), so a texel a float rounding slip
    // might miss keeps a lit value or its own last one, never undefined memory.
    bool ensure_image(U32 width, U32 height)
    {
        if (sImage.isAllocated() && sWidth == width && sHeight == height)
        {
            return true;
        }
        if (!ensure_texture(sImage, sWidth, sHeight, GL_R8, width, height, FSGPU::TEXTURE_COPY_DST))
        {
            return false;
        }
        if (glClearTexImage)
        {
            const GLubyte lit = 255;
            glClearTexImage(sImage.name(), 0, GL_RED, GL_UNSIGNED_BYTE, &lit);
        }
        return true;
    }

    // One sector of the screen around the light's point: the pixels whose offset from it is largest along the
    // major axis (0 x, 1 y) in direction dir. See fsScreenSpaceShadowsC.glsl. The line count is worked out as the
    // shader does, per band (one spare for the shader's float rounding), and the bands' first groups are kept as a
    // running total, so the dispatch has only as many groups as the bands have lines.
    struct Sector
    {
        S32 mAxis = 0;
        S32 mDir = 1;
        F32 mFirstM = 0.f;  // the major offset of the first pixel on screen
        F32 mCount = 0.f;   // pixels along the major axis
        S32 mBands = 0;
        U32 mGroups = 0;    // the lines of all the bands
        GLint mStarts[FS_SSS_BAND_VEC4 * 4] = {};   // band b's first group; [mBands] is mGroups
    };

    enum SectorResult
    {
        SECTOR_EMPTY,
        SECTOR_OK,
        SECTOR_TOO_LARGE
    };

    SectorResult make_sector(S32 axis, S32 dir, F64 lx, F64 ly, U32 width, U32 height, Sector& out)
    {
        const F64 l_major = axis == 0 ? lx : ly;
        const F64 l_minor = axis == 0 ? ly : lx;
        const F64 size_major = axis == 0 ? (F64)width : (F64)height;
        const F64 size_minor = axis == 0 ? (F64)height : (F64)width;

        // the pixel centres on screen along the major axis, as offsets from the light's point in direction dir
        const F64 m_lo = dir > 0 ? 0.5 - l_major : l_major - size_major + 0.5;
        const F64 m_hi = dir > 0 ? size_major - 0.5 - l_major : l_major - 0.5;
        if (m_hi < 0.0)
        {
            return SECTOR_EMPTY;
        }
        const F64 frac = dir > 0 ? 0.5 - l_major : l_major - 0.5;
        const F64 m_first = frac - floor(frac);
        const F64 u0 = llmax(ceil(llmax(m_lo, 0.0) - m_first), 0.0);
        const F64 u1 = floor(m_hi - m_first);
        if (u1 < u0)
        {
            return SECTOR_EMPTY;
        }
        const F64 count = u1 - u0 + 1.0;
        const F64 first_m = m_first + u0;
        const S32 bands = (S32)ceil(count / FS_SSS_WAVE);
        if (bands > FS_SSS_MAX_BANDS)
        {
            return SECTOR_TOO_LARGE;
        }

        const F64 n_lo = -l_minor;
        const F64 n_hi = size_minor - l_minor;
        U32 groups = 0;
        for (S32 b = 0; b < bands; ++b)
        {
            out.mStarts[b] = (GLint)groups;
            const F64 lead = first_m + (F64)b * FS_SSS_WAVE;
            const F64 tail = lead + (FS_SSS_WAVE - 1);
            const F64 m_near = llmax(lead, 0.5);
            const F64 q_lo = llmax(n_lo < 0.0 ? n_lo / m_near : n_lo / tail, -1.0);
            const F64 q_hi = llmin(n_hi > 0.0 ? n_hi / m_near : n_hi / tail, 1.0);
            if (q_lo > q_hi)
            {
                continue;   // no lines: the band's first group is the next's
            }
            const F64 scale = llmax(tail, 1.0);
            groups += (U32)(ceil(q_hi * scale) - floor(q_lo * scale) + 1.0) + 1;
        }
        if (!groups)
        {
            return SECTOR_EMPTY;
        }
        for (S32 b = bands; b < FS_SSS_BAND_VEC4 * 4; ++b)
        {
            out.mStarts[b] = (GLint)groups;
        }
        out.mAxis = axis;
        out.mDir = dir;
        out.mFirstM = (F32)first_m;
        out.mCount = (F32)count;
        out.mBands = bands;
        out.mGroups = groups;
        return SECTOR_OK;
    }

    // The compute passes into sImage (the trace's grid: the screen, or half of it). False leaves the fragment
    // march to do it at full size.
    bool run_compute(LLRenderTarget& gbuffer, U32 width, U32 height, bool half, const glm::mat4& proj,
                     const glm::mat4& depth_proj, const glm::mat4& inv_depth_proj, const glm::vec3& light_dir,
                     const F32 params[4])
    {
        ComputeProgram& trace = sTrace[half ? 1 : 0];
        if (!ensure_compute(trace, "fsScreenSpaceShadowsC.glsl", half ? "#define FS_SSS_LINEAR 1\n" : ""))
        {
            return false;
        }
        if (half && !ensure_compute(sDown, "fsScreenSpaceShadowsDownC.glsl", ""))
        {
            return false;
        }

        // The trace's grid, and the screen's size in its texels (half the full size, not rounded up)
        const U32 grid_w = half ? (width + 1) / 2 : width;
        const U32 grid_h = half ? (height + 1) / 2 : height;
        const F64 screen_w = half ? 0.5 * width : (F64)width;
        const F64 screen_h = half ? 0.5 * height : (F64)height;

        if (!ensure_image(grid_w, grid_h) ||
            (half && !ensure_texture(sDist, sDistWidth, sDistHeight, GL_R32F, grid_w, grid_h)))
        {
            LL_WARNS_ONCE("Rendering") << "FSRenderScreenSpaceShadows: could not allocate its images; the fragment march is used"
                                       << LL_ENDL;
            return false;
        }
        if (!half && sDist.isAllocated())
        {
            release_texture(sDist, sDistWidth, sDistHeight);    // back to full size: give the memory back
        }

        // The light's point on the screen, in the grid's texels
        const glm::vec4 clip = proj * glm::vec4(light_dir, 0.f);
        F64 w = clip.w;
        const bool toward = w > 0.0;
        if (fabs(w) < 1e-6)
        {
            w = toward ? 1e-6 : -1e-6;
        }
        F64 lx = ((F64)clip.x / w * 0.5 + 0.5) * screen_w;
        F64 ly = ((F64)clip.y / w * 0.5 + 0.5) * screen_h;
        {
            const F64 cx = 0.5 * screen_w;
            const F64 cy = 0.5 * screen_h;
            const F64 dx = lx - cx;
            const F64 dy = ly - cy;
            const F64 reach = sqrt(dx * dx + dy * dy);
            if (reach > FS_SSS_MAX_REACH)
            {
                lx = cx + dx * (FS_SSS_MAX_REACH / reach);
                ly = cy + dy * (FS_SSS_MAX_REACH / reach);
            }
        }

        // Sectors without a pixel on screen are left out
        Sector sectors[4];
        S32 sector_count = 0;
        for (S32 axis = 0; axis < 2; ++axis)
        {
            for (S32 dir = -1; dir <= 1; dir += 2)
            {
                const SectorResult result = make_sector(axis, dir, lx, ly, grid_w, grid_h, sectors[sector_count]);
                if (result == SECTOR_TOO_LARGE)
                {
                    LL_WARNS_ONCE("Rendering") << "FSRenderScreenSpaceShadows: the screen is too large for the compute pass; the fragment march is used"
                                               << LL_ENDL;
                    return false;
                }
                if (result == SECTOR_OK)
                {
                    ++sector_count;
                }
            }
        }

        // a pixel's size one metre away on the trace's grid, from the vertical field of view
        const F32 pixel_angle = 2.f / (llmax(fabsf(proj[1][1]), 1e-4f) * (F32)screen_h);

        if (half)
        {
            // The nearest view distance of each 2x2 block
            FSComputePass pass(sDown.mProgram);
            pass.texture(FS_SSS_UNIT_DEPTH, gbuffer.getDepth());
            glUniform1i(sDown.mLocDepth, (GLint)FS_SSS_UNIT_DEPTH);
            glUniform2i(sDown.mLocSize, (GLint)width, (GLint)height);
            glUniform2i(sDown.mLocHalfSize, (GLint)grid_w, (GLint)grid_h);
            glUniformMatrix4fv(sDown.mLocInvProj, 1, GL_FALSE, glm::value_ptr(inv_depth_proj));
            pass.image(0, sDist.name(), GL_WRITE_ONLY, GL_R32F);
            pass.dispatch2D(grid_w, grid_h, FS_SSS_DOWN_GROUP, FS_SSS_DOWN_GROUP);
            pass.end(FSGPU::IMAGE_WRITE, FSGPU::SAMPLED_READ);
        }

        FSComputePass pass(trace.mProgram);
        // the trace reads the nearest distances in place of the depth buffer at half resolution
        pass.texture(FS_SSS_UNIT_DEPTH, half ? sDist.name() : gbuffer.getDepth());
        glUniform1i(trace.mLocDepth, (GLint)FS_SSS_UNIT_DEPTH);
        glUniform2i(trace.mLocSize, (GLint)grid_w, (GLint)grid_h);
        glUniform2f(trace.mLocScreen, (GLfloat)screen_w, (GLfloat)screen_h);
        glUniformMatrix4fv(trace.mLocProj, 1, GL_FALSE, glm::value_ptr(depth_proj));
        glUniformMatrix4fv(trace.mLocInvProj, 1, GL_FALSE, glm::value_ptr(inv_depth_proj));
        glUniform3f(trace.mLocLightDir, light_dir.x, light_dir.y, light_dir.z);
        glUniform4fv(trace.mLocParams, 1, params);
        glUniform1f(trace.mLocPixelAngle, pixel_angle);
        glUniform3f(trace.mLocLight, (GLfloat)lx, (GLfloat)ly, toward ? 1.f : -1.f);

        pass.image(0, sImage.name(), GL_WRITE_ONLY, GL_R8);
        for (S32 i = 0; i < sector_count; ++i)
        {
            const Sector& sector = sectors[i];
            glUniform2i(trace.mLocAxis, sector.mAxis, sector.mDir);
            glUniform2f(trace.mLocBand0, sector.mFirstM, sector.mCount);
            glUniform1i(trace.mLocBands, sector.mBands);
            glUniform4iv(trace.mLocBandStart, (sector.mBands + 1 + 3) / 4, sector.mStarts);
            // the groups as rows of at most FS_SSS_MAX_GROUPS_X, evened out so the last row is nearly full
            const U32 rows = (sector.mGroups + FS_SSS_MAX_GROUPS_X - 1) / FS_SSS_MAX_GROUPS_X;
            const U32 cols = (sector.mGroups + rows - 1) / rows;
            pass.dispatch(cols, rows, 1);
        }
        // the filter samples it; the next frame's trace stores into it again
        pass.end(FSGPU::IMAGE_WRITE, FSGPU::SAMPLED_READ | FSGPU::IMAGE_WRITE);
        return true;
    }
}

namespace FSScreenSpaceShadows
{
    void render(LLRenderTarget& light_map, LLRenderTarget& gbuffer, LLVertexBuffer* screen_triangle,
                const LLVector3& light_dir)
    {
        static LLCachedControl<bool> enabled(gSavedSettings, "FSRenderScreenSpaceShadows", false);
        static LLCachedControl<bool> half_res(gSavedSettings, "FSRenderScreenSpaceShadowsHalfRes", true);
        static LLCachedControl<F32> length(gSavedSettings, "FSRenderScreenSpaceShadowsLength", 0.5f);
        static LLCachedControl<F32> thickness(gSavedSettings, "FSRenderScreenSpaceShadowsThickness", 0.25f);
        static LLCachedControl<F32> strength(gSavedSettings, "FSRenderScreenSpaceShadowsStrength", 1.f);
        static LLCachedControl<F32> bias(gSavedSettings, "FSRenderScreenSpaceShadowsBias", 1.f);

        if (!enabled)
        {
            if (sImage.isAllocated() || sDist.isAllocated())
            {
                release_images();   // switched off: give the memory back
            }
            sTemporal.release();    // and the history's
            return;
        }
        if (gCubeSnapshot || !screen_triangle || !gbuffer.getDepth() || length <= 0.f || strength <= 0.f)
        {
            return;
        }
        const U32 width = light_map.getWidth();
        const U32 height = light_map.getHeight();
        if (!width || !height || gbuffer.getWidth() != width || gbuffer.getHeight() != height)
        {
            return;
        }
        const F32 dir_len = light_dir.length();
        if (!(dir_len > 0.f))
        {
            return;
        }

        LL_PROFILE_ZONE_NAMED_CATEGORY_PIPELINE("renderDeferredLighting - screen space shadows");
        LL_PROFILE_GPU_ZONE("screen space shadows");
        gGL.flush();

        // The projection the depth buffer was drawn with, jitter included (TAA, FSR): with the plain one the march
        // stepped through a depth that sat a different fraction of a pixel away every frame, so at grazing angles a
        // ray hit on one frame and missed on the next, and the shadow flickered.
        //const glm::mat4 proj = get_current_projection();
        const FSFrameData& fs_frame = FSFrameData::get();
        const glm::mat4 proj = FSTAAJitter::active()
            ? glm::mat4(FSFrameData::jittered(glm::dmat4(get_current_projection()), fs_frame.mJitterX, fs_frame.mJitterY))
            : get_current_projection();
        // the projection that decodes the depth buffer (FSRenderReverseZ: reversed); x, y and w are the same
        const glm::mat4 depth_proj = FSReverseZ::depthProjection(proj);
        const glm::mat4 inv_depth_proj = glm::inverse(depth_proj);
        const glm::vec3 dir(light_dir.mV[VX] / dir_len, light_dir.mV[VY] / dir_len, light_dir.mV[VZ] / dir_len);
        const F32 params[4] = { llclamp((F32)length, 0.01f, 10.f), llclamp((F32)thickness, 0.01f, 10.f),
                                llclamp((F32)strength, 0.f, 1.f), llclamp((F32)bias, 0.f, 8.f) };

        // The compute pass only while the program that applies it builds; the fragment march otherwise
        const bool half = half_res;
        LLGLSLShader& apply = half ? sUpsampleProgram : sApplyProgram;
        bool& apply_tried = half ? sUpsampleTried : sApplyTried;
        bool computed = compute_supported() &&
                        ensure_fragment(apply, apply_tried, half ? FRAGMENT_UPSAMPLE : FRAGMENT_APPLY) &&
                        run_compute(gbuffer, width, height, half, proj, depth_proj, inv_depth_proj, dir, params);
        if (!computed && !ensure_fragment(sMarchProgram, sMarchTried, FRAGMENT_MARCH))
        {
            return;
        }
        LLGLSLShader& shader = computed ? apply : sMarchProgram;
        const bool upsample = computed && half;
        // FSRenderTemporalFilter: the computed visibility blended with its reprojected history
        GLuint visibility = sImage.name();
        static LLCachedControl<F32> temporal_weight(gSavedSettings, "FSRenderTemporalFilterContactShadows", 0.8f);
        if (computed && temporal_weight > 0.f &&
            sTemporal.apply(gPipeline, sImage.name(), sWidth, sHeight, GL_R8, temporal_weight, 0.5f,
                            upsample ? FSTemporalFilter::MODE_NEAREST_OF_BLOCK : 0u))
        {
            visibility = sTemporal.texture();
        }
        else if (temporal_weight <= 0.f)
        {
            sTemporal.release();
        }

        LLGLDepthTest depth(GL_FALSE, GL_FALSE);
        LLGLDisable cull(GL_CULL_FACE);
        LLGLEnable blend(GL_BLEND);
        gGL.blendFunc(LLRender::BF_DEST_COLOR, LLRender::BF_ZERO);   // the light map times (visibility, 1, 1, 1)

        shader.bind();
        bool ready = true;
        if (computed)
        {
            const S32 channel = shader.enableTexture(LLShaderMgr::DEFERRED_DIFFUSE);
            if (channel > -1)
            {
                gGL.getTexUnit(channel)->bindManual(LLTexUnit::TT_TEXTURE, visibility);
            }
            else
            {
                ready = false;
            }
            if (upsample)
            {
                const S32 dist_channel = shader.enableTexture(LLShaderMgr::DEFERRED_SPECULAR);
                if (dist_channel > -1)
                {
                    gGL.getTexUnit(dist_channel)->bindManual(LLTexUnit::TT_TEXTURE, sDist.name());
                }
                else
                {
                    ready = false;
                }
                // the full-size depth, for each pixel's own distance
                shader.bindTexture(LLShaderMgr::DEFERRED_DEPTH, &gbuffer, true, LLTexUnit::TFO_POINT);
                shader.uniform2i(sSize, (GLint)width, (GLint)height);
                shader.uniformMatrix4fv(sInvProj, 1, GL_FALSE, glm::value_ptr(inv_depth_proj));
            }
        }
        else
        {
            // a pixel's size one metre away, from the vertical field of view
            const F32 pixel_angle = 2.f / (llmax(fabsf(proj[1][1]), 1e-4f) * (F32)height);
            shader.bindTexture(LLShaderMgr::DEFERRED_DEPTH, &gbuffer, true, LLTexUnit::TFO_POINT);
            shader.uniform2i(sSize, (GLint)width, (GLint)height);
            shader.uniform2f(sScreen, (F32)width, (F32)height);
            shader.uniformMatrix4fv(sProj, 1, GL_FALSE, glm::value_ptr(depth_proj));
            shader.uniformMatrix4fv(sInvProj, 1, GL_FALSE, glm::value_ptr(inv_depth_proj));
            shader.uniform3f(sLightDir, dir.x, dir.y, dir.z);
            shader.uniform4f(sParams, params[0], params[1], params[2], params[3]);
            shader.uniform1f(sPixelAngle, pixel_angle);
        }
        if (ready)
        {
            fsDrawScreenTriangle(screen_triangle);
        }
        if (computed)
        {
            shader.disableTexture(LLShaderMgr::DEFERRED_DIFFUSE);
            if (upsample)
            {
                shader.disableTexture(LLShaderMgr::DEFERRED_SPECULAR);
                shader.disableTexture(LLShaderMgr::DEFERRED_DEPTH);
            }
        }
        else
        {
            shader.disableTexture(LLShaderMgr::DEFERRED_DEPTH);
        }
        shader.unbind();
        gGL.setSceneBlendType(LLRender::BT_ALPHA);
    }

    void loadShaders()
    {
        sApplyProgram.unload();
        sUpsampleProgram.unload();
        sMarchProgram.unload();
        sApplyTried = false;
        sUpsampleTried = false;
        sMarchTried = false;
        unload_compute(sTrace[0]);
        unload_compute(sTrace[1]);
        unload_compute(sDown);
    }

    void release()
    {
        release_images();
        sTemporal.release();
        loadShaders();
    }
}
