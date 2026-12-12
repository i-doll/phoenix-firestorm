/**
 * @file fstiledsoften.cpp
 * @brief FSPerfTiledSoftenLight: the sun light pass drawn per class of screen tile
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

// See fstiledsoften.h. The technique is from El Garawany's SIGGRAPH 2016 talk on Uncharted 4's deferred lighting;
// the code here, in fsTiledSoftenClassifyC.glsl and fsTiledSoftenV.glsl is this viewer's own.
//
// Raw GL, outside what LLRender tracks: texture unit 54 holds the g-buffer's normal attachment (whose alpha is the
// material flag) during the classify dispatch only, and the tile lists as a buffer texture (fsTiledSoftenV.glsl
// layout binding) during the class draws only. Other raw-unit features use 40 to 48. The draw commands and the tile
// lists are shader storage bindings 0 and 1 during the dispatch only (as the other compute passes, which unbind
// theirs).
//
// GPU data: one DrawArraysIndirectCommand per class (6 vertices, one instance per tile), whose instance counts the
// dispatch counts up, and a list of tiles per class, each of room for every tile of the screen (a tile is in exactly
// one class list), the tile's x in the low 16 bits and its y in the high ones. After the classes, one more command and
// list of the same kind: the tiles with an avatar surface, for the skin scattering (skinProgram).

#include "llviewerprecompiledheaders.h"

#include "fsrender/lighting/fstiledsoften.h"
#include "fsrender/core/fsshaderutil.h" // render-architecture: shared compute program build

#include "fsrender/lighting/fsclusteredlights.h"
#include "fsglstream.h"

#include "lldir.h"
#include "llfile.h"
#include "llframetimer.h"
#include "llgl.h"
#include "llglslshader.h"
#include "llrender.h"
#include "llrendertarget.h"
#include "llvertexbuffer.h"
#include "llviewercontrol.h"
#include "llviewershadermgr.h"

#include <atomic>
#include <sstream>

namespace
{
    constexpr GLuint FS_TILE_UNIT = 54;             // fsTiledSoftenV.glsl layout binding
    constexpr GLuint FS_TILE_COMMAND_BINDING = 0;   // fsTiledSoftenClassifyC.glsl, during the dispatch only
    constexpr GLuint FS_TILE_LIST_BINDING = 1;
    constexpr U32 FS_TILE_SIZE = 16;                // pixels, the work group's size too
    constexpr U32 FS_TILE_STAT_DELAY = 4;           // frames between a sample and reading it back

    const char* const CLASS_NAMES[FSTiledSoften::CLASS_COUNT] = { "sky", "PBR", "legacy", "full" };
    // the lists past the classes: the tiles with an avatar surface (fsTiledSoftenClassifyC.glsl FS_LIST_AVATAR)
    constexpr U32 FS_LIST_AVATAR = FSTiledSoften::CLASS_COUNT;
    constexpr U32 FS_LIST_COUNT = FSTiledSoften::CLASS_COUNT + 1;

    struct DrawCommand
    {
        GLuint mCount;
        GLuint mInstanceCount;
        GLuint mFirst;
        GLuint mBaseInstance;
    };

    // the class builds of the sun light program
    LLGLSLShader sPrograms[FSTiledSoften::CLASS_COUNT];
    bool sProgramsTried = false;
    bool sProgramsReady = false;
    // and those that also light the clustered point lights (FSPerfTiledClusteredLights), built on first use
    LLGLSLShader sClusteredPrograms[FSTiledSoften::CLASS_COUNT];
    bool sClusteredTried = false;
    bool sClusteredReady = false;
    bool sSkin = false;                 // the sun light program lights avatar skin (FS_SKIN_LIGHTING)
    GLuint sSoftenBuiltFrom = 0;        // the sun light program they were built from
    // the skin scattering program over the avatar tiles, built on first use
    LLGLSLShader sSkinProgram;
    bool sSkinTried = false;
    bool sSkinReady = false;
    GLuint sSkinBuiltFrom = 0;          // the skin scattering program it was built from

    // the classify pass
    bool sComputeTried = false;
    GLuint sCompute = 0;
    GLint sLocFlags = -1;
    GLint sLocScreen = -1;
    GLint sLocSkin = -1;
    GLint sLocStride = -1;

    // GPU data, for a screen of sWidth x sHeight
    GLuint sCommands = 0;
    GLuint sLists = 0;
    GLuint sListTexture = 0;
    GLuint sReadback = 0;
    U32 sWidth = 0;
    U32 sHeight = 0;
    U32 sTilesX = 0;
    U32 sTilesY = 0;
    U32 sStride = 0;                    // entries per list: every tile of the screen
    U32 sFailedWidth = 0;               // the size the buffers last failed for
    U32 sFailedHeight = 0;

    // the tile quad, (0, 0) to (1, 1), as two triangles
    LLPointer<LLVertexBuffer> sQuad;

    bool sActive = false;               // classify ran this frame

    // statistics: every 10 s while on
    LLFrameTimer sStatTimer;
    U64 sStatFrames = 0;
    U32 sFrame = 0;
    bool sSamplePending = false;        // a sample was taken, not read back yet
    bool sSampleRequested = false;
    U32 sSampleFrame = 0;
    std::atomic<bool> sSampleReady{ false };
    DrawCommand sSampleValues[FS_LIST_COUNT] = {};

    const LLStaticHashedString sTileBase("fs_tile_base");
    const LLStaticHashedString sTileTarget("fs_tile_target");
    const LLStaticHashedString sClusterLights("fs_cl_lights");
    const LLStaticHashedString sClusterLists("fs_cl_lists");

    bool supported()
    {
        return gGLManager.mGLVersion >= 4.3f && glDispatchCompute && glMemoryBarrier && glBindBufferBase &&
               glDrawArraysIndirect && glTexBuffer && glBindSampler;
    }

    std::string read_shader(const std::string& file)
    {
        return FSShaderUtil::readShaderFile("deferred", file, "FSPerfTiledSoftenLight");
    }

    // Render thread (or main thread, not recording), in stream order: the sample, copied a few frames ago
    void read_sample(U64 name)
    {
        if (gGLManager.mHasDSA && glGetNamedBufferSubData && name) // buffer DSA, as its other DSA users check
        {
            glGetNamedBufferSubData((GLuint)name, 0, sizeof(sSampleValues), sSampleValues);
        }
        sSampleReady.store(true, std::memory_order_release);
    }

    void unload_clustered_programs()
    {
        for (LLGLSLShader& program : sClusteredPrograms)
        {
            program.unload();
        }
        sClusteredReady = false;
        sClusteredTried = false;
    }

    void unload_skin_program()
    {
        sSkinProgram.unload();
        sSkinReady = false;
        sSkinTried = false;
        sSkinBuiltFrom = 0;
    }

    void unload_programs()
    {
        for (LLGLSLShader& program : sPrograms)
        {
            program.unload();
        }
        sProgramsReady = false;
        unload_clustered_programs();    // copies of the same program, built again with these
        unload_skin_program();          // built again on first use too
    }

    // The class builds of the sun light program into programs. clustered: with the clustered point lights
    // (FS_TILED_CLUSTERED, fsClusteredLightUtilF.glsl).
    bool build_programs(LLGLSLShader (&programs)[FSTiledSoften::CLASS_COUNT], bool clustered)
    {
        const LLGLSLShader& soften = gDeferredSoftenProgram;
        FSGLStream::DirectScope direct;
        const GLuint bound = LLGLSLShader::sCurBoundShader;
        bool ok = true;
        for (U32 c = 0; c < FSTiledSoften::CLASS_COUNT && ok; ++c)
        {
            LLGLSLShader& program = programs[c];
            program.unload();   // clears the files, defines and features: set them after
            program.mName = std::string("FS Tiled Soften Shader (") + CLASS_NAMES[c] + (clustered ? ", clustered lights)" : ")");
            program.mFeatures = soften.mFeatures;
            program.mShaderFiles = soften.mShaderFiles;
            program.mDefines = soften.mDefines;
            program.mShaderLevel = soften.mShaderLevel;
            program.mShaderGroup = soften.mShaderGroup;

            // the tile quads in place of the full-screen triangle
            bool vertex = false;
            for (auto& file : program.mShaderFiles)
            {
                if (file.second == GL_VERTEX_SHADER)
                {
                    file.first = "deferred/fsTiledSoftenV.glsl";
                    vertex = true;
                }
            }

            // what the class's tiles leave out (softenLightF.glsl)
            switch (c)
            {
            case FSTiledSoften::CLASS_SKY:
                program.addPermutation("FS_TILE_SKY", "1");
                break;
            case FSTiledSoften::CLASS_PBR:
                program.addPermutation("FS_TILE_NO_LEGACY", "1");
                program.addPermutation("FS_TILE_NO_SKIN", "1");
                break;
            case FSTiledSoften::CLASS_LEGACY:
                program.addPermutation("FS_TILE_NO_PBR", "1");
                program.addPermutation("FS_TILE_NO_SKIN", "1");
                break;
            default:
                program.addPermutation("FS_TILE_FULL", "1");
                break;
            }

            if (clustered)
            {
                program.addPermutation("FS_TILED_CLUSTERED", "1");
                program.mShaderFiles.push_back(std::make_pair(std::string("deferred/fsClusteredLightUtilF.glsl"), (GLenum)GL_FRAGMENT_SHADER));
                // FSRenderSkinTranslucencyLocal: light through thin skin from behind, as the clustered program takes
                // it (the class builds without skin leave it out again, fsClusteredLightUtilF.glsl). Its inputs are
                // the g-buffer reads and the skin uniforms (fs_bind_skin_lighting in pipeline.cpp) the program has
                // already, no texture unit more. Without skin lighting of its own, the sun light program gets the
                // clustered program's skin weight (fsSkinUtil.glsl); its own code only computes that weight then, and
                // nothing it outputs reads it.
                const LLGLSLShader& lights = gFSClusteredLightProgram;
                if (lights.mDefines.count("FS_SKIN_TRANS_LOCAL"))
                {
                    program.addPermutation("FS_SKIN_TRANS_LOCAL", "1");
                    if (!soften.mDefines.count("FS_SKIN_LIGHTING"))
                    {
                        program.addPermutation("FS_SKIN_LIGHTING", "1");
                        if (lights.mDefines.count("FS_SKIN_DETECT_MATERIAL"))
                        {
                            program.addPermutation("FS_SKIN_DETECT_MATERIAL", "1");
                        }
                        program.mShaderFiles.push_back(std::make_pair(std::string("deferred/fsSkinUtil.glsl"), (GLenum)GL_FRAGMENT_SHADER));
                    }
                }
            }

            // A build that fell back to a lower shader class would not light as the sun light program does
            ok = vertex && program.createShader() && program.mShaderLevel == soften.mShaderLevel &&
                 program.getUniformLocation(sTileBase) >= 0 && program.getUniformLocation(sTileTarget) >= 0;
            if (ok && clustered)
            {
                // the light buffers take the two units past the program's own (FSClusteredLights::bindBuffers)
                ok = program.getUniformLocation(sClusterLights) >= 0 && program.getUniformLocation(sClusterLists) >= 0 &&
                     FSClusteredLights::hasRoomFor(program);
            }
            if (!ok)
            {
                if (clustered)
                {
                    LL_WARNS("ShaderLoading") << "FSPerfTiledClusteredLights: " << program.mName
                                              << " failed to build or has no texture units left; the clustered lights keep their own pass"
                                              << LL_ENDL;
                }
                else
                {
                    LL_WARNS("ShaderLoading") << "FSPerfTiledSoftenLight: " << program.mName
                                              << " failed to build; the sun light pass stays full screen" << LL_ENDL;
                }
            }
        }
        glUseProgram(bound);    // building binds the programs
        if (!ok)
        {
            for (LLGLSLShader& program : programs)
            {
                program.unload();
            }
        }
        return ok;
    }

    // Once per shader load (loadShaders starts over), from the sun light program as it was built
    bool ensure_programs()
    {
        if (sProgramsTried)
        {
            return sProgramsReady;
        }
        sProgramsTried = true;

        const LLGLSLShader& soften = gDeferredSoftenProgram;
        if (!soften.isComplete() || soften.mShaderFiles.empty())
        {
            return false;
        }
        sSoftenBuiltFrom = soften.mProgramObject;
        sSkin = soften.mDefines.count("FS_SKIN_LIGHTING") != 0;

        if (!build_programs(sPrograms, false))
        {
            unload_programs();
            return false;
        }
        LL_INFOS("ShaderLoading") << "FSPerfTiledSoftenLight: the tile class programs are ready" << LL_ENDL;
        sProgramsReady = true;
        FSTiledSoften::markUniformsDirty();    // the environment's uniforms on their first bind
        return true;
    }

    // The skin scattering program (gFSSkinSSSProgram, fsSkinSSSF.glsl) as it was built, with the tile quads of the
    // avatar list in place of the full-screen triangle (fsTiledSoftenV.glsl, without the atmospherics that program
    // does not link). The fragment shader is the same, so every pixel drawn computes what it does full screen.
    bool build_skin_program()
    {
        const LLGLSLShader& sss = gFSSkinSSSProgram;
        if (!sss.isComplete() || sss.mShaderFiles.empty())
        {
            return false;
        }
        FSGLStream::DirectScope direct;
        const GLuint bound = LLGLSLShader::sCurBoundShader;
        LLGLSLShader& program = sSkinProgram;
        program.unload();   // clears the files, defines and features: set them after
        program.mName = "FS Skin SSS (avatar tiles)";
        program.mFeatures = sss.mFeatures;
        program.mShaderFiles = sss.mShaderFiles;
        program.mDefines = sss.mDefines;
        program.mShaderLevel = sss.mShaderLevel;
        program.mShaderGroup = sss.mShaderGroup;

        bool vertex = false;
        for (auto& file : program.mShaderFiles)
        {
            if (file.second == GL_VERTEX_SHADER)
            {
                file.first = "deferred/fsTiledSoftenV.glsl";
                vertex = true;
            }
        }
        program.addPermutation("FS_TILE_NO_ATMOS", "1");

        const bool ok = vertex && program.createShader() && program.mShaderLevel == sss.mShaderLevel &&
                        program.getUniformLocation(sTileBase) >= 0 && program.getUniformLocation(sTileTarget) >= 0;
        glUseProgram(bound);    // building binds the program
        if (!ok)
        {
            LL_WARNS("ShaderLoading") << "FSPerfTiledSoftenLight: " << program.mName
                                      << " failed to build; the skin scattering stays full screen" << LL_ENDL;
            program.unload();
        }
        return ok;
    }

    // One indirect draw of list's tiles with shader bound (a tile class, or the avatar list)
    void draw_list(LLGLSLShader& shader, U32 list)
    {
        shader.uniform1i(sTileBase, (GLint)(list * sStride));
        shader.uniform2f(sTileTarget, (F32)sWidth, (F32)sHeight);

        glActiveTexture(GL_TEXTURE0 + FS_TILE_UNIT);
        glBindTexture(GL_TEXTURE_BUFFER, sListTexture);
        glActiveTexture(GL_TEXTURE0 + gGL.getCurrentTexUnitIndex());

        sQuad->setBuffer();
        gGL.syncMatrices();
        glBindBuffer(GL_DRAW_INDIRECT_BUFFER, sCommands);
        glDrawArraysIndirect(GL_TRIANGLES, (const void*)(uintptr_t)(list * sizeof(DrawCommand)));
        glBindBuffer(GL_DRAW_INDIRECT_BUFFER, 0);

        glActiveTexture(GL_TEXTURE0 + FS_TILE_UNIT);
        glBindTexture(GL_TEXTURE_BUFFER, 0);
        glActiveTexture(GL_TEXTURE0 + gGL.getCurrentTexUnitIndex());
    }

    // Once per GL context and shader load (loadShaders starts over)
    bool ensure_compute()
    {
        if (sComputeTried)
        {
            return sCompute != 0;
        }
        sComputeTried = true;
        const std::string body = read_shader("fsTiledSoftenClassifyC.glsl");
        if (body.empty())
        {
            return false;
        }
        FSGLStream::DirectScope direct;

        GLint units = 0;
        glGetIntegerv(GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS, &units);
        if (units <= (GLint)FS_TILE_UNIT)
        {
            LL_INFOS("ShaderLoading") << "FSPerfTiledSoftenLight: the driver has " << units
                                      << " texture units; the sun light pass stays full screen" << LL_ENDL;
            return false;
        }

        std::string source = "#version 430 core\n";
        source += llformat("#define FS_TILE_SIZE %u\n", FS_TILE_SIZE);
        source += body;
        GLuint program = FSShaderUtil::buildComputeProgram(source, "FSPerfTiledSoftenLight", "the classify pass");
        if (!program)
        {
            return false;
        }
        sLocFlags = glGetUniformLocation(program, "fs_tile_flags");
        sLocScreen = glGetUniformLocation(program, "fs_tile_screen");
        sLocSkin = glGetUniformLocation(program, "fs_tile_skin");
        sLocStride = glGetUniformLocation(program, "fs_tile_stride");
        if (sLocFlags < 0 || sLocScreen < 0 || sLocStride < 0)
        {
            LL_WARNS("ShaderLoading") << "FSPerfTiledSoftenLight: the classify pass lacks its uniforms" << LL_ENDL;
            glDeleteProgram(program);
            return false;
        }
        sCompute = program;
        return true;
    }

    void delete_compute()
    {
        if (sCompute)
        {
            glDeleteProgram(sCompute);
        }
        sCompute = 0;
        sComputeTried = false;
    }

    bool ensure_quad()
    {
        if (sQuad)
        {
            return true;
        }
        LLPointer<LLVertexBuffer> quad = new LLVertexBuffer(LLVertexBuffer::MAP_VERTEX);
        if (!quad->allocateBuffer(6, 0))
        {
            return false;
        }
        LLStrider<LLVector3> vert;
        if (!quad->getVertexStrider(vert))
        {
            return false;
        }
        // counter-clockwise, as the full-screen triangle
        vert[0].set(0.f, 0.f, 0.f);
        vert[1].set(1.f, 0.f, 0.f);
        vert[2].set(1.f, 1.f, 0.f);
        vert[3].set(0.f, 0.f, 0.f);
        vert[4].set(1.f, 1.f, 0.f);
        vert[5].set(0.f, 1.f, 0.f);
        quad->unmapBuffer();
        sQuad = quad;
        return true;
    }

    void release_buffers()
    {
        if (sListTexture)
        {
            glDeleteTextures(1, &sListTexture);
        }
        GLuint buffers[3] = { sCommands, sLists, sReadback };
        for (GLuint buffer : buffers)
        {
            if (buffer)
            {
                glDeleteBuffers(1, &buffer);
            }
        }
        sCommands = sLists = sReadback = sListTexture = 0;
        sWidth = sHeight = sTilesX = sTilesY = sStride = 0;
        sSamplePending = false;
        sSampleRequested = false;
        sSampleReady.store(false, std::memory_order_relaxed);
    }

    bool ensure_buffers(U32 width, U32 height)
    {
        if (sCommands && sWidth == width && sHeight == height)
        {
            return true;
        }
        if (width == sFailedWidth && height == sFailedHeight)
        {
            return false;   // not again every frame for the same size
        }
        release_buffers();
        sFailedWidth = width;
        sFailedHeight = height;
        const U32 tiles_x = (width + FS_TILE_SIZE - 1) / FS_TILE_SIZE;
        const U32 tiles_y = (height + FS_TILE_SIZE - 1) / FS_TILE_SIZE;
        const U32 stride = tiles_x * tiles_y;
        if (!stride || tiles_x > 0xFFFF || tiles_y > 0xFFFF)
        {
            return false;
        }

        FSGLStream::DirectScope direct;
        GLint max_texels = 0;
        glGetIntegerv(GL_MAX_TEXTURE_BUFFER_SIZE, &max_texels);
        if ((U64)stride * FS_LIST_COUNT > (U64)llmax(max_texels, 0))
        {
            LL_WARNS_ONCE("Rendering") << "FSPerfTiledSoftenLight: the tile lists are larger than the driver's buffer textures ("
                                       << max_texels << " texels); the sun light pass stays full screen" << LL_ENDL;
            return false;
        }

        GLuint buffers[3] = {};
        glGenBuffers(3, buffers);
        sCommands = buffers[0];
        sLists = buffers[1];
        sReadback = buffers[2];
        glGenTextures(1, &sListTexture);
        if (!sCommands || !sLists || !sReadback || !sListTexture)
        {
            release_buffers();
            return false;
        }
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, sCommands);
        glBufferData(GL_SHADER_STORAGE_BUFFER, sizeof(DrawCommand) * FS_LIST_COUNT, nullptr, GL_DYNAMIC_DRAW);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, sLists);
        glBufferData(GL_SHADER_STORAGE_BUFFER, (GLsizeiptr)stride * FS_LIST_COUNT * sizeof(GLuint), nullptr,
                     GL_DYNAMIC_COPY);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, sReadback);
        glBufferData(GL_SHADER_STORAGE_BUFFER, sizeof(DrawCommand) * FS_LIST_COUNT, nullptr, GL_STREAM_READ);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);

        glActiveTexture(GL_TEXTURE0 + FS_TILE_UNIT);
        glBindTexture(GL_TEXTURE_BUFFER, sListTexture);
        glTexBuffer(GL_TEXTURE_BUFFER, GL_R32UI, sLists);
        glBindTexture(GL_TEXTURE_BUFFER, 0);
        glActiveTexture(GL_TEXTURE0 + gGL.getCurrentTexUnitIndex());

        sWidth = width;
        sHeight = height;
        sTilesX = tiles_x;
        sTilesY = tiles_y;
        sStride = stride;
        sFailedWidth = sFailedHeight = 0;
        return true;
    }

    void log_stats()
    {
        ++sStatFrames;
        if (sSamplePending && !sSampleRequested && sFrame - sSampleFrame >= FS_TILE_STAT_DELAY)
        {
            FSGLStream::recordCall(&read_sample, (U64)sReadback);
            sSampleRequested = true;
        }
        if (sStatTimer.getElapsedTimeF32() < 10.f || (sSamplePending && !sSampleReady.load(std::memory_order_acquire)))
        {
            return;
        }
        std::ostringstream out;
        out << "Tiled sun light pass, last 10 s: " << sStatFrames << " frames, " << sTilesX << "x" << sTilesY << " tiles of "
            << FS_TILE_SIZE << " pixels";
        if (sSamplePending)
        {
            const U32 total = sTilesX * sTilesY;
            out << "; one frame:";
            for (U32 c = 0; c < FSTiledSoften::CLASS_COUNT; ++c)
            {
                const U32 count = sSampleValues[c].mInstanceCount;
                out << (c ? ", " : " ") << CLASS_NAMES[c] << " " << count << " ("
                    << (total ? (U32)((U64)count * 100 / total) : 0) << "%)";
            }
            const U32 avatar = sSampleValues[FS_LIST_AVATAR].mInstanceCount;
            out << "; avatar " << avatar << " (" << (total ? (U32)((U64)avatar * 100 / total) : 0) << "%)";
        }
        LL_INFOS("FSTiledSoften") << out.str() << LL_ENDL;
        sStatTimer.reset();
        sStatFrames = 0;
        sSamplePending = false;
        sSampleRequested = false;
        sSampleReady.store(false, std::memory_order_relaxed);
    }
}

namespace FSTiledSoften
{
    bool classify(LLRenderTarget& gbuffer, LLRenderTarget& screen)
    {
        static LLCachedControl<bool> setting(gSavedSettings, "FSPerfTiledSoftenLight", false);
        sActive = false;
        if (!setting)
        {
            if (sCommands || sProgramsReady)
            {
                // switched off: give the memory and the programs back, built again if it comes back on
                release_buffers();
                unload_programs();
                delete_compute();
                sProgramsTried = false;
                sQuad = nullptr;
                sFailedWidth = sFailedHeight = 0;
            }
            return false;
        }
        if (!supported())
        {
            return false;
        }
        const U32 width = screen.getWidth();
        const U32 height = screen.getHeight();
        const U32 flags = gbuffer.getTexture(2);    // the normal attachment, its alpha the material flag
        if (!width || !height || !flags || gbuffer.getWidth() != width || gbuffer.getHeight() != height)
        {
            return false;   // the pass reads the g-buffer pixel for pixel
        }
        bool rebuild = sProgramsReady &&
            (!gDeferredSoftenProgram.isComplete() || gDeferredSoftenProgram.mProgramObject != sSoftenBuiltFrom);
        for (const LLGLSLShader& built : sPrograms)
        {
            rebuild = rebuild || (sProgramsReady && !built.isComplete());
        }
        for (const LLGLSLShader& built : sClusteredPrograms)
        {
            rebuild = rebuild || (sClusteredReady && !built.isComplete());
        }
        if (rebuild)
        {
            // the sun light program was built again without loadShaders, or these were unloaded: build them again
            unload_programs();
            sProgramsTried = false;
        }
        if (!ensure_compute() || !ensure_programs() || !ensure_quad() || !ensure_buffers(width, height))
        {
            return false;
        }

        LL_PROFILE_GPU_ZONE("tile classify");
        gGL.flush();
        ++sFrame;

        // every class's command back to no instances
        DrawCommand commands[FS_LIST_COUNT];
        for (DrawCommand& command : commands)
        {
            command.mCount = 6;
            command.mInstanceCount = 0;
            command.mFirst = 0;
            command.mBaseInstance = 0;
        }
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, sCommands);
        glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, sizeof(commands), commands);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);

        glUseProgram(sCompute);
        glActiveTexture(GL_TEXTURE0 + FS_TILE_UNIT);
        glBindTexture(GL_TEXTURE_2D, flags);
        glBindSampler(FS_TILE_UNIT, gGL.getDepthFetchSampler());   // point sampling, whatever the texture's own
        glActiveTexture(GL_TEXTURE0 + gGL.getCurrentTexUnitIndex());
        glUniform1i(sLocFlags, (GLint)FS_TILE_UNIT);
        glUniform2i(sLocScreen, (GLint)width, (GLint)height);
        // Skin tiles go to the full class when the sun light pass lights skin: the sun light program itself, or the
        // clustered point lights it may take (FSPerfTiledClusteredLights with FSRenderSkinTranslucencyLocal, whose
        // class builds without skin leave the translucency out). When the merge does not run after all, the full
        // class is the whole program, so those tiles light as before.
        const bool skin = sSkin || (gFSClusteredLightProgram.mDefines.count("FS_SKIN_TRANS_LOCAL") &&
                                    FSClusteredLights::mergeWanted(gDeferredSoftenProgram));
        glUniform1i(sLocSkin, skin ? 1 : 0);
        glUniform1ui(sLocStride, (GLuint)sStride);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, FS_TILE_COMMAND_BINDING, sCommands);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, FS_TILE_LIST_BINDING, sLists);
        glDispatchCompute(sTilesX, sTilesY, 1);
        // the draws read the commands, and the lists through the buffer texture
        glMemoryBarrier(GL_COMMAND_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT | GL_SHADER_STORAGE_BARRIER_BIT |
                        GL_BUFFER_UPDATE_BARRIER_BIT);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, FS_TILE_LIST_BINDING, 0);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, FS_TILE_COMMAND_BINDING, 0);    // also unbinds the generic binding
        glActiveTexture(GL_TEXTURE0 + FS_TILE_UNIT);
        glBindSampler(FS_TILE_UNIT, 0);
        glBindTexture(GL_TEXTURE_2D, 0);
        glActiveTexture(GL_TEXTURE0 + gGL.getCurrentTexUnitIndex());
        glUseProgram(LLGLSLShader::sCurBoundShader);

        // a sample of the counts for the statistics line: copied now, read back a few frames later
        if (!sSamplePending && sStatTimer.getElapsedTimeF32() >= 10.f && glGetNamedBufferSubData && glCopyBufferSubData)
        {
            glBindBuffer(GL_COPY_READ_BUFFER, sCommands);
            glBindBuffer(GL_COPY_WRITE_BUFFER, sReadback);
            glCopyBufferSubData(GL_COPY_READ_BUFFER, GL_COPY_WRITE_BUFFER, 0, 0, sizeof(DrawCommand) * FS_LIST_COUNT);
            glBindBuffer(GL_COPY_READ_BUFFER, 0);
            glBindBuffer(GL_COPY_WRITE_BUFFER, 0);
            sSamplePending = true;
            sSampleRequested = false;
            sSampleReady.store(false, std::memory_order_relaxed);
            sSampleFrame = sFrame;
        }
        log_stats();

        sActive = true;
        return true;
    }

    LLGLSLShader* program(U32 tile_class, bool clustered)
    {
        if (!sActive || tile_class >= CLASS_COUNT)
        {
            return nullptr;
        }
        if (clustered)
        {
            return sClusteredReady ? &sClusteredPrograms[tile_class] : nullptr;
        }
        return &sPrograms[tile_class];
    }

    bool clusteredReady()
    {
        if (!sActive || !sProgramsReady)
        {
            return false;
        }
        if (!sClusteredTried)
        {
            sClusteredTried = true;
            sClusteredReady = build_programs(sClusteredPrograms, true);
            if (sClusteredReady)
            {
                LL_INFOS("ShaderLoading") << "FSPerfTiledClusteredLights: the tile class programs with the clustered lights are ready"
                                          << LL_ENDL;
                for (LLGLSLShader& built : sClusteredPrograms)
                {
                    built.mUniformsDirty = true;    // the environment's uniforms on their first bind
                }
            }
        }
        return sClusteredReady;
    }

    void draw(U32 tile_class)
    {
        LLGLSLShader* shader = LLGLSLShader::sCurBoundShaderPtr;
        if (!sActive || tile_class >= CLASS_COUNT || !shader ||
            (shader != &sPrograms[tile_class] && shader != &sClusteredPrograms[tile_class]) || !sQuad)
        {
            return;
        }
        draw_list(*shader, tile_class);
    }

    LLGLSLShader* skinProgram(const LLRenderTarget& screen)
    {
        if (!sActive || !sQuad || !sCommands || screen.getWidth() != sWidth || screen.getHeight() != sHeight)
        {
            return nullptr;
        }
        const LLGLSLShader& sss = gFSSkinSSSProgram;
        if (sSkinReady && (!sss.isComplete() || sss.mProgramObject != sSkinBuiltFrom || !sSkinProgram.isComplete()))
        {
            // the skin scattering program was built again without loadShaders, or this one was unloaded
            unload_skin_program();
        }
        if (!sSkinTried)
        {
            sSkinTried = true;
            sSkinReady = build_skin_program();
            if (sSkinReady)
            {
                sSkinBuiltFrom = sss.mProgramObject;
                sSkinProgram.mUniformsDirty = true;    // the environment's uniforms on its first bind
                LL_INFOS("ShaderLoading") << "FSPerfTiledSoftenLight: the skin scattering program over the avatar tiles is ready"
                                          << LL_ENDL;
            }
        }
        return sSkinReady ? &sSkinProgram : nullptr;
    }

    void drawSkin()
    {
        LLGLSLShader* shader = LLGLSLShader::sCurBoundShaderPtr;
        if (!sActive || !sSkinReady || shader != &sSkinProgram || !sQuad)
        {
            return;
        }
        draw_list(*shader, FS_LIST_AVATAR);
    }

    void markUniformsDirty()
    {
        for (LLGLSLShader& built : sPrograms)
        {
            built.mUniformsDirty = true;
        }
        for (LLGLSLShader& built : sClusteredPrograms)
        {
            built.mUniformsDirty = true;
        }
        sSkinProgram.mUniformsDirty = true;
    }

    void loadShaders()
    {
        unload_programs();
        sProgramsTried = false;
        sActive = false;
        delete_compute();
    }

    void releaseGL()
    {
        release_buffers();
        loadShaders();
        sQuad = nullptr;
        sFailedWidth = sFailedHeight = 0;
    }
}
