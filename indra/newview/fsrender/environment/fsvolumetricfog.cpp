/**
 * @file fsvolumetricfog.cpp
 * @brief FSRenderVolumetricFog: froxel lighting for the height fog near the camera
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

// See fsvolumetricfog.h for the idea and fsVolumetricFogInjectF.glsl for the lighting.
//
// GPU data: one RGBA16F 3D texture of columns x rows x slices (the fog's colour, the opacity so far), linear,
// written by the inject program as image unit 6 and read by the fog's programs on texture unit 43. Both lie
// outside what LLRender and the shader manager hand out (they keep to the first LL_NUM_TEXTURE_LAYERS units and
// assign only reserved sampler names); the shaders name them with layout bindings, so binding them here is all
// it takes. FSRenderAlphaVBOIT uses image units 4 and 5 and texture units 40 and 41. The split passes below also
// use texture unit 51 (the column data, during the inject only), texture unit 47 and image units 0 and 1 (during
// their dispatches only, as the other compute passes do), and leave them unbound. FSRenderAlphaFroxelLighting's
// surface light is image unit 7 for the inject and texture unit 52 where it is read (fsHeightFogF.glsl). The full list of raw
// units is in fsaerialperspective.cpp.
//
// The passes, each frame (render_split):
//  1. fog columns (compute, fsVolumetricFogC.glsl): the farthest opaque depth under each column, then per column
//     the last slice anything can read (its own and its eight neighbours' farthest depth, plus a slice) and its
//     local lights. RGBA32F 3D, columns x rows x 17: layer 0 the light count and the last slice, then the lights.
//  2. fog inject (fragment, fsVolumetricFogInjectF.glsl with FS_VFOG_FROXEL): one fragment per froxel over an
//     RGBA16F atlas where each column owns a block of 16 x slices / 16 texels; it writes the froxel's light and
//     optical depth. Froxels past the column's last slice are discarded, so a view of walls and ground near the
//     camera lights only the few slices in front of them.
//  3. fog integrate (compute, fsVolumetricFogC.glsl): one invocation per column walks the atlas front to back
//     with the same Hillaire step as before and writes the same grid the fog reads, the last value repeated past
//     the last slice.
// The inject stays a fragment program built by the shader manager, a copy of the column walk's with one define
// more, for the reasons the column walk was one: it reaches the sky's, the fog's, the shadow maps' and the
// probes' uniforms through the viewer's own paths (LLEnvironment, bindDeferredShader) and lights the fog with
// exactly the code and values of the plain fog. Only what needs none of that (the depth, the light choice, the
// integration) is compute. The light choice is made once per column, so every froxel of a column has the same
// lights, and is the column walk's own code; the integration keeps float precision in the column's registers,
// and the 30 MB atlas in between holds the optical depth scaled into the half floats' normal range.
// Why split: one fragment per column walked 128 slices with four shadow taps and up to 16 lights each, about
// 30 000 long chains of dependent texture reads, too few to hide their latency (2.8 ms on an RTX 5060 Ti at
// 1920x990, 8 pixel columns, 128 slices).
//
// The single pass column walk (gFSVolumetricFogInjectProgram, one fragment per column integrating as it goes)
// is kept for when the compute programs or the per froxel program fail to build or the atlas can't be had.
//
// Shadow filtering: four comparison taps per froxel at fixed points spread over the froxel (its screen footprint
// and its depth), each a hardware 2x2 PCF tap in the cascade that covers it. Wronski's exponential shadow map
// (a downsampled, blurred copy of the cascades) would filter better per tap but needs a copy and a separable
// blur of each cascade every frame, its own targets and a light leaking tuning; the froxels are already
// coarse, the taps cover their volume, and the result is stable from frame to frame without any temporal
// filter, because the offsets do not move.

#include "llviewerprecompiledheaders.h"

#include "fsrender/environment/fsvolumetricfog.h"
#include "fsrender/core/fsdrawutil.h" // render-architecture: fsDrawScreenTriangle
#include "fsrender/core/fsframedata.h" // render-architecture: FSFrameData::isScenePass
#include "fsrender/core/fsrenderlifecycle.h"
#include "fsrender/core/fsshaderutil.h"

#include "fsrender/environment/fsfoginterior.h"
#include "idweatherfog.h" // <ID:Weather/>

#include "fsglstream.h"
#include "fsreversez.h"

#include "lldrawable.h"
#include "lldrawpoolalpha.h"
#include "llenvironment.h"
#include "llframetimer.h"
#include "llgl.h"
#include "llglslshader.h"
#include "llrender.h"
#include "llrendertarget.h"
#include "llviewercamera.h"
#include "llviewercontrol.h"
#include "llviewershadermgr.h"
#include "llviewerwindow.h"
#include "llvovolume.h"
#include "pipeline.h"

#include "glm/gtc/type_ptr.hpp"

#include <cmath>
#include <vector>

LLGLSLShader gFSVolumetricFogInjectProgram;

namespace
{
    constexpr GLuint FS_VFOG_IMAGE_OUT = 6;         // fsVolumetricFogInjectF.glsl layout binding
    constexpr GLuint FS_VFOG_UNIT_VOLUME = 43;      // fsHeightFogF.glsl layout binding
    constexpr U32 FS_VFOG_MAX_LIGHTS = 32;          // fsVolumetricFogInjectF.glsl FS_VFOG_MAX_LIGHTS
    constexpr F32 FS_VFOG_NEAR = 0.5f;              // view depth of the first slice boundary (m)
    constexpr F32 FS_VFOG_FADE_START = 0.85f;       // share of the range where the light eases to the plain fog's
    constexpr U64 FS_VFOG_MAX_TEXELS = 16u * 1024u * 1024u; // 128 MB at RGBA16F; coarser columns past it
    constexpr F32 FS_VFOG_LIGHT_FALLOFF = 0.5f;     // the stock deferred lights' fudge (DEFERRED_LIGHT_FALLOFF in pipeline.cpp)

    GLuint sVolume = 0;
    U32 sWidth = 0;
    U32 sHeight = 0;
    U32 sSlices = 0;
    LLRenderTarget sTarget;     // the grid's size, for the fragments; its colour is masked off and never written

    // this frame's grid
    U32 sBuiltFrame = U32_MAX;
    F32 sRange = 128.f;
    F32 sProj[4] = { 1.f, 1.f, 0.f, 0.f };

    std::vector<F32> sLightData;

    // The split passes (see the top of the file)
    constexpr GLuint FS_VFOG_UNIT_COLUMNS = 51;     // fsVolumetricFogInjectF.glsl layout binding (FS_VFOG_FROXEL)
    constexpr GLuint FS_VFOG_UNIT_COMPUTE = 47;     // fsVolumetricFogC.glsl layout binding: the depth, then the atlas
    constexpr U32 FS_VFOG_COLUMN_LIGHTS = 16;       // fsVolumetricFogInjectF.glsl FS_VFOG_COLUMN_LIGHTS
    constexpr U32 FS_VFOG_BLOCK_ACROSS = 16;        // a column's slices across its atlas block (fewer on a very wide grid)

    enum { STAGE_DEPTH = 0, STAGE_COLUMNS, STAGE_INTEGRATE, STAGE_COUNT };
    struct ComputeProgram
    {
        GLuint mProgram = 0;
        GLint mSize = -1;
        GLint mDecode = -1;
        GLint mGrid = -1;
        GLint mProj = -1;
        GLint mDepth = -1;
        GLint mLights = -1;
        GLint mLightCount = -1;
        GLint mBlock = -1;
    };
    ComputeProgram sCompute[STAGE_COUNT];
    bool sComputeTried = false;     // built, or failed, since the last shader load
    LLGLSLShader sFroxelProgram;    // gFSVolumetricFogInjectProgram with FS_VFOG_FROXEL
    bool sFroxelTried = false;
    bool sSplitWarned = false;      // the fallback to the column walk was logged

    GLuint sFar = 0;                // R32F 2D, columns x rows: the farthest opaque view depth under each column
    GLuint sColumns = 0;            // RGBA32F 3D, columns x rows x (1 + FS_VFOG_COLUMN_LIGHTS)
    LLRenderTarget sAtlas;          // RGBA16F, the inject's light and scaled optical depth per froxel
    U32 sBlockAcross = 0;
    U32 sBlockDown = 0;
    bool sSplitAllocFailed = false; // for this grid size: not tried again until it changes

    // FSRenderAlphaFroxelLighting: the light a surface gets in each froxel (fsVolumetricFogInjectF.glsl), for the
    // cheap tier of the forward alpha (fsFroxelSurfaceLight in fsHeightFogF.glsl). RGBA16F 3D, the grid's size,
    // linear: rgb the local lights' irradiance, a the sun's visibility. Written by the inject as image unit 7,
    // read on texture unit 52 (fsHeightFogF.glsl layout binding). Only with the split passes and the setting on.
    constexpr GLuint FS_VFOG_IMAGE_SURFACE = 7;     // fsVolumetricFogInjectF.glsl layout binding
    constexpr GLuint FS_VFOG_UNIT_SURFACE = 52;     // fsHeightFogF.glsl layout binding
    GLuint sSurface = 0;
    U32 sSurfaceFrame = U32_MAX;    // the frame whose grid has it

    void release_surface()
    {
        if (sSurface)
        {
            glActiveTexture(GL_TEXTURE0 + FS_VFOG_UNIT_SURFACE);
            glBindTexture(GL_TEXTURE_3D, 0);
            glActiveTexture(GL_TEXTURE0 + gGL.getCurrentTexUnitIndex());
            glDeleteTextures(1, &sSurface);
        }
        sSurface = 0;
        sSurfaceFrame = U32_MAX;
    }

    void release_split_textures()
    {
        release_surface();
        if (sFar)
        {
            glDeleteTextures(1, &sFar);
        }
        if (sColumns)
        {
            glDeleteTextures(1, &sColumns);
        }
        sFar = sColumns = 0;
        sBlockAcross = sBlockDown = 0;
        sAtlas.release();
    }

    void release_textures()
    {
        if (sVolume)
        {
            glDeleteTextures(1, &sVolume);
        }
        sVolume = 0;
        sWidth = sHeight = sSlices = 0;
        sBuiltFrame = U32_MAX;
        sTarget.release();
        release_split_textures();
        sSplitAllocFailed = false;
    }

    // Binds name on a unit LLRender doesn't track, leaving its own active unit as it was
    void bind_untracked(GLuint unit, GLenum target, GLuint name)
    {
        glActiveTexture(GL_TEXTURE0 + unit);
        glBindTexture(target, name);
        glActiveTexture(GL_TEXTURE0 + gGL.getCurrentTexUnitIndex());
    }

    void delete_compute_programs()
    {
        for (ComputeProgram& program : sCompute)
        {
            if (program.mProgram)
            {
                glDeleteProgram(program.mProgram);
            }
            program = ComputeProgram();
        }
    }

    // After every shader load (the global defines, reverse-Z among them, may have changed) and when the GL
    // objects go: built again on first use
    // FS_VOLUMETRIC_FOG among the global defines, read once per shader load instead of a map lookup per program
    // bind (the defines are set before the shaders load; forget_programs runs after every load)
    S32 sDefineKnown = -1;  // -1 not read yet, else 0 or 1
    bool fog_define()
    {
        if (sDefineKnown < 0)
        {
            sDefineKnown = LLGLSLShader::sGlobalDefines.count("FS_VOLUMETRIC_FOG") ? 1 : 0;
        }
        return sDefineKnown != 0;
    }

    void forget_programs()
    {
        sDefineKnown = -1;
        delete_compute_programs();
        sComputeTried = false;
        sFroxelProgram.unload();
        sFroxelTried = false;
        sSplitWarned = false;
    }

    FSRenderLifecycle::Registration sLifecycle("FSRenderVolumetricFog", &forget_programs, nullptr);

    bool ensure_compute_programs()
    {
        if (sComputeTried)
        {
            return sCompute[STAGE_DEPTH].mProgram && sCompute[STAGE_COLUMNS].mProgram && sCompute[STAGE_INTEGRATE].mProgram;
        }
        sComputeTried = true;
        if (!glDispatchCompute)
        {
            return false;
        }
        const std::string body = FSShaderUtil::readShaderFile("deferred", "fsVolumetricFogC.glsl", "FSRenderVolumetricFog");
        if (body.empty())
        {
            return false;
        }
        // one burst of synchronous calls (compile status, uniform locations) instead of a wait each
        FSGLStream::DirectScope direct;

        std::string head = "#version 430 core\n";
        if (LLGLSLShader::sGlobalDefines.count("REVERSE_Z"))
        {
            head += "#define REVERSE_Z 1\n";
        }
        static const char* const STAGE_DEFINES[STAGE_COUNT] = { "FS_VFOG_STAGE_DEPTH", "FS_VFOG_STAGE_COLUMNS",
                                                                "FS_VFOG_STAGE_INTEGRATE" };
        static const char* const STAGE_NAMES[STAGE_COUNT] = { "the depth reduction", "the column setup", "the integration" };
        for (U32 i = 0; i < STAGE_COUNT; ++i)
        {
            const std::string source = head + "#define " + STAGE_DEFINES[i] + " 1\n" + body;
            const GLuint id = FSShaderUtil::buildComputeProgram(source, "FSRenderVolumetricFog", STAGE_NAMES[i],
                                                                "the single pass column walk is used");
            if (!id)
            {
                delete_compute_programs();
                return false;
            }
            ComputeProgram& program = sCompute[i];
            program.mProgram = id;
            program.mSize = glGetUniformLocation(id, "fs_vfog_size");
            program.mDecode = glGetUniformLocation(id, "fs_vfog_decode");
            program.mGrid = glGetUniformLocation(id, "fs_vfog_grid");
            program.mProj = glGetUniformLocation(id, "fs_vfog_proj");
            program.mDepth = glGetUniformLocation(id, "fs_vfog_depth");
            program.mLights = glGetUniformLocation(id, "fs_vfog_lights");
            program.mLightCount = glGetUniformLocation(id, "fs_vfog_light_count");
            program.mBlock = glGetUniformLocation(id, "fs_vfog_block");
        }
        return true;
    }

    // The column walk's program with FS_VFOG_FROXEL: the same files, features, defines and shader level, so the
    // froxels are lit by the same code and get the same uniforms. Not in the shader manager's list: render()
    // marks its environment uniforms for upload on its one bind per frame, as the list's programs get them.
    bool ensure_froxel_program()
    {
        if (sFroxelTried)
        {
            return sFroxelProgram.isComplete();
        }
        const LLGLSLShader& walk = gFSVolumetricFogInjectProgram;
        if (!walk.isComplete() || walk.mShaderFiles.empty())
        {
            return false;   // tried again once it is built
        }
        sFroxelTried = true;

        FSGLStream::DirectScope direct;
        const GLuint bound = LLGLSLShader::sCurBoundShader;
        LLGLSLShader* const bound_ptr = LLGLSLShader::sCurBoundShaderPtr;
        sFroxelProgram.unload();    // clears the files, defines and features: set them after
        sFroxelProgram.mName = "FS Volumetric Fog Inject (per froxel)";
        sFroxelProgram.mFeatures = walk.mFeatures;
        sFroxelProgram.mShaderFiles = walk.mShaderFiles;
        sFroxelProgram.mDefines = walk.mDefines;
        sFroxelProgram.mShaderLevel = walk.mShaderLevel;
        sFroxelProgram.mShaderGroup = walk.mShaderGroup;
        sFroxelProgram.addPermutation("FS_VFOG_FROXEL", "1");
        // a build that fell back to a lower shader class would not light as the column walk does
        const bool ok = sFroxelProgram.createShader() && sFroxelProgram.mShaderLevel == walk.mShaderLevel;
        // building binds the program and unbinds it (LLGLSLShader::unbind clears the bound shader's bookkeeping):
        // the program and the bookkeeping go back to what was bound
        glUseProgram(bound);
        LLGLSLShader::sCurBoundShader = bound;
        LLGLSLShader::sCurBoundShaderPtr = bound_ptr;
        if (!ok)
        {
            LL_WARNS("ShaderLoading") << sFroxelProgram.mName << " failed to build, the single pass column walk is used"
                                      << LL_ENDL;
            sFroxelProgram.unload();
            return false;
        }
        return true;
    }

    void set_nearest_clamp(GLenum target)
    {
        glTexParameteri(target, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(target, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(target, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(target, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        if (target == GL_TEXTURE_3D)
        {
            glTexParameteri(target, GL_TEXTURE_WRAP_R, GL_CLAMP_TO_EDGE);
        }
    }

    // The split passes' textures for the grid ensure_textures allocated (released with it)
    bool ensure_split_textures()
    {
        if (sFar && sColumns && sAtlas.isComplete())
        {
            return true;
        }
        if (sSplitAllocFailed || !sWidth || !sHeight || !sSlices)
        {
            return false;
        }
        release_split_textures();
        sSplitAllocFailed = true;   // until it all succeeds

        // The atlas: each column a block of slices, 16 across unless that makes it wider than a texture can be
        const U32 max_size = gGLManager.mGLMaxTextureSize > 0 ? (U32)gGLManager.mGLMaxTextureSize : 0u;
        U32 across = FS_VFOG_BLOCK_ACROSS;
        while (across > 1 && sWidth * across > max_size)
        {
            across /= 2;
        }
        const U32 down = (sSlices + across - 1) / across;
        if (sWidth * across > max_size || sHeight * down > max_size)
        {
            return false;
        }

        glGenTextures(1, &sFar);
        glGenTextures(1, &sColumns);
        if (!sFar || !sColumns)
        {
            release_split_textures();
            return false;
        }
        // set up on a unit LLRender doesn't track, its own active unit put back after
        glActiveTexture(GL_TEXTURE0 + FS_VFOG_UNIT_COMPUTE);
        glBindTexture(GL_TEXTURE_2D, sFar);
        glTexStorage2D(GL_TEXTURE_2D, 1, GL_R32F, (GLsizei)sWidth, (GLsizei)sHeight);
        set_nearest_clamp(GL_TEXTURE_2D);
        glBindTexture(GL_TEXTURE_2D, 0);
        glBindTexture(GL_TEXTURE_3D, sColumns);
        glTexStorage3D(GL_TEXTURE_3D, 1, GL_RGBA32F, (GLsizei)sWidth, (GLsizei)sHeight, (GLsizei)(1 + FS_VFOG_COLUMN_LIGHTS));
        set_nearest_clamp(GL_TEXTURE_3D);
        glBindTexture(GL_TEXTURE_3D, 0);
        glActiveTexture(GL_TEXTURE0 + gGL.getCurrentTexUnitIndex());

        if (!sAtlas.allocate(sWidth * across, sHeight * down, GL_RGBA16F))
        {
            release_split_textures();
            return false;
        }
        sBlockAcross = across;
        sBlockDown = down;
        sSplitAllocFailed = false;
        LL_INFOS("Rendering") << "FSRenderVolumetricFog: per froxel inject atlas " << sWidth * across << "x" << sHeight * down
                              << LL_ENDL;
        return true;
    }

    // FSRenderAlphaFroxelLighting's volume for the grid ensure_textures allocated (released with it)
    bool ensure_surface_texture()
    {
        if (sSurface)
        {
            return true;
        }
        if (!sWidth || !sHeight || !sSlices)
        {
            return false;
        }
        glGenTextures(1, &sSurface);
        if (!sSurface)
        {
            return false;
        }
        glActiveTexture(GL_TEXTURE0 + FS_VFOG_UNIT_SURFACE);
        glBindTexture(GL_TEXTURE_3D, sSurface);
        glTexStorage3D(GL_TEXTURE_3D, 1, GL_RGBA16F, (GLsizei)sWidth, (GLsizei)sHeight, (GLsizei)sSlices);
        glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_R, GL_CLAMP_TO_EDGE);
        glBindTexture(GL_TEXTURE_3D, 0);
        glActiveTexture(GL_TEXTURE0 + gGL.getCurrentTexUnitIndex());
        return true;
    }

    // The split passes can run this frame; the reason they can't is logged once
    bool split_ready()
    {
        const bool ok = ensure_compute_programs() && ensure_froxel_program() && ensure_split_textures();
        if (!ok && !sSplitWarned)
        {
            sSplitWarned = true;
            LL_WARNS("Rendering") << "FSRenderVolumetricFog: the per froxel passes are unavailable (see above), the grid is "
                                     "lit by the single pass column walk" << LL_ENDL;
        }
        return ok;
    }

    bool ensure_textures(U32 width, U32 height, U32 slices)
    {
        if (sVolume && width == sWidth && height == sHeight && slices == sSlices && sTarget.isComplete())
        {
            return true;
        }
        release_textures();

        glGenTextures(1, &sVolume);
        if (!sVolume)
        {
            return false;
        }
        // set up on a unit LLRender doesn't track, its own active unit put back after
        glActiveTexture(GL_TEXTURE0 + FS_VFOG_UNIT_VOLUME);
        glBindTexture(GL_TEXTURE_3D, sVolume);
        glTexStorage3D(GL_TEXTURE_3D, 1, GL_RGBA16F, (GLsizei)width, (GLsizei)height, (GLsizei)slices);
        glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_R, GL_CLAMP_TO_EDGE);
        glBindTexture(GL_TEXTURE_3D, 0);
        glActiveTexture(GL_TEXTURE0 + gGL.getCurrentTexUnitIndex());

        if (!sTarget.allocate(width, height, GL_R8))
        {
            release_textures();
            return false;
        }

        sWidth = width;
        sHeight = height;
        sSlices = slices;
        LL_INFOS("Rendering") << "FSRenderVolumetricFog: " << width << "x" << height << " columns, " << slices << " slices"
                              << LL_ENDL;
        return true;
    }

    // The local lights whose range reaches into the grid, nearest first, as fsVolumetricFogInjectF.glsl takes them
    U32 collect_lights(LLViewerCamera& camera, const glm::mat4& modelview, F32 reach)
    {
        sLightData.clear();

        static std::vector<LLDrawable*> drawables;
        gPipeline.fsGetNearbyLights(drawables);

        const LLVector3 origin = camera.getOrigin();
        U32 count = 0;
        for (LLDrawable* drawable : drawables)
        {
            if (count >= FS_VFOG_MAX_LIGHTS)
            {
                break;
            }
            if (!drawable || drawable->isDead())
            {
                continue;
            }
            LLVOVolume* volume = drawable->getVOVolume();
            if (!volume || (volume->isAttachment() && !LLPipeline::sRenderAttachedLights))
            {
                continue;
            }

            // The stock light volume's half size and colour (LLPipeline::renderDeferredLighting)
            const F32 size = volume->getLightRadius() * 1.5f;
            if (size <= 0.001f)
            {
                continue;
            }
            const LLColor3 color = volume->getLightLinearColor();
            if (color.magVecSquared() < 0.001f)
            {
                continue;
            }

            const LLVector3 pos = drawable->getPositionAgent();
            if ((pos - origin).length() > reach + size)
            {
                continue;
            }
            LLVector4a center;
            center.load3(pos.mV);
            LLVector4a radius;
            radius.splat(size);
            if (camera.AABBInFrustumNoFarClip(center, radius) == 0)
            {
                continue;
            }

            const glm::vec4 view_pos = modelview * glm::vec4(pos.mV[VX], pos.mV[VY], pos.mV[VZ], 1.f);

            // Projectors: their axis and the cosine of the half angle of a round cone about as wide as their
            // frustum (the root mean square of its vertical and horizontal half angles' tangents)
            glm::vec3 axis(0.f);
            F32 cos_half = -2.f;    // a point light
            if (volume->isLightSpotlight())
            {
                const LLVector3& params = volume->getSpotLightParams();
                const LLVector3 scale = volume->getScale();
                const F32 fov = llclamp(params.mV[0], 0.01f, 3.1f);
                const F32 aspect = scale.mV[VY] > 0.001f ? scale.mV[VX] / scale.mV[VY] : 1.f;
                const F32 tan_half = tanf(fov * 0.5f) * sqrtf((1.f + aspect * aspect) * 0.5f);
                cos_half = 1.f / sqrtf(1.f + tan_half * tan_half);

                LLVector3 at(0.f, 0.f, -1.f);
                at *= volume->getRenderRotation();
                const glm::vec4 view_at = modelview * glm::vec4(at.mV[VX], at.mV[VY], at.mV[VZ], 0.f);
                axis = glm::normalize(glm::vec3(view_at));
            }

            sLightData.insert(sLightData.end(), { view_pos.x, view_pos.y, view_pos.z, size,
                                                  color.mV[VRED], color.mV[VGREEN], color.mV[VBLUE],
                                                  volume->getLightFalloff(FS_VFOG_LIGHT_FALLOFF),
                                                  axis.x, axis.y, axis.z, cos_half });
            ++count;
        }
        return count;
    }
}

namespace FSVolumetricFog
{
    bool wanted()
    {
        static LLCachedControl<bool> setting(gSavedSettings, "FSRenderVolumetricFog", false);
        static LLCachedControl<bool> height_fog(gSavedSettings, "FSRenderHeightFog", false);
        // <ID:Weather>
        //return setting && height_fog && gGLManager.mGLVersion >= 4.3f && glBindImageTexture && glMemoryBarrier &&
        //    glTexStorage3D;
        return (idWeatherFogWanted() ? idWeatherFogWantsVolume() : (setting && height_fog)) && gGLManager.mGLVersion >= 4.3f &&
            glBindImageTexture && glMemoryBarrier && glTexStorage3D;
        // </ID:Weather>
    }

    void render()
    {
        if (!FSFrameData::isScenePass())
        {
            return;     // this frame's grid, if any, stays for the main view's passes
        }
        sBuiltFrame = U32_MAX;

        if (!fog_define() || !wanted())
        {
            if (sVolume)
            {
                release_textures();
            }
            return;
        }
        if (!gFSVolumetricFogInjectProgram.isComplete() || LLPipeline::sUnderWaterRender || !LLGLSLShader::sFSHeightFog)
        {
            return;
        }
        LLRenderTarget* screen = LLRenderTarget::getCurrentBoundTarget();
        if (!screen || !LLEnvironment::instance().getCurrentEnvironmentInstance())
        {
            return;
        }

        // The grid's columns are in the camera's uv space, so its size need not follow the bound screen's: it is
        // sized from the world view's logical size (before dynamic resolution, the resolution multiplier or
        // divisor), and neither dynamic resolution steps nor snapshots reallocate it. The bound screen's size if
        // the window has none.
        U32 view_width = gViewerWindow ? (U32)llmax(gViewerWindow->getWorldViewWidthRaw(), 0) : 0;
        U32 view_height = gViewerWindow ? (U32)llmax(gViewerWindow->getWorldViewHeightRaw(), 0) : 0;
        if (view_width == 0 || view_height == 0)
        {
            view_width = screen->getWidth();
            view_height = screen->getHeight();
        }

        static LLCachedControl<U32> resolution(gSavedSettings, "FSRenderVolumetricFogResolution", 8);
        static LLCachedControl<U32> slices_setting(gSavedSettings, "FSRenderVolumetricFogSlices", 128);
        static LLCachedControl<F32> range_setting(gSavedSettings, "FSRenderVolumetricFogRange", 128.f);
        static LLCachedControl<bool> shadows(gSavedSettings, "FSRenderVolumetricFogShadows", true);
        static LLCachedControl<F32> sky_ambient(gSavedSettings, "FSRenderVolumetricFogSkyAmbient", 1.f);
        static LLCachedControl<bool> local_lights(gSavedSettings, "FSRenderVolumetricFogLocalLights", true);
        static LLCachedControl<F32> local_strength(gSavedSettings, "FSRenderVolumetricFogLocalLightStrength", 1.f);
        static LLCachedControl<bool> alpha_froxel(gSavedSettings, "FSRenderAlphaFroxelLighting", true);

        const U32 slices = llclamp((U32)slices_setting, 32u, 256u);
        U32 divisor = llclamp((U32)resolution, 4u, 16u);
        U32 width = 0;
        U32 height = 0;
        do
        {
            width = (view_width + divisor - 1) / divisor;
            height = (view_height + divisor - 1) / divisor;
        } while ((U64)width * height * slices > FS_VFOG_MAX_TEXELS && ++divisor <= 64u);
        if (!ensure_textures(width, height, slices))
        {
            LL_WARNS_ONCE("Rendering") << "FSRenderVolumetricFog: could not allocate its grid, the height fog stays plain"
                                       << LL_ENDL;
            return;
        }
        if (!alpha_froxel && sSurface)
        {
            release_surface();  // its memory back while the setting is off
        }

        LL_PROFILE_GPU_ZONE("volumetric fog");

        // The main camera's projection, which the grid's columns follow: its scale and off centre terms
        const glm::mat4 proj = get_current_projection();
        const glm::mat4 modelview = get_current_modelview();
        sProj[0] = proj[0][0];
        sProj[1] = proj[1][1];
        sProj[2] = proj[2][0];
        sProj[3] = proj[2][1];
        sRange = llclamp((F32)range_setting, 32.f, 512.f);

        // Distance to the grid's far corner, for the lights that can reach into it
        const F32 corner_x = (1.f + fabsf(sProj[2])) / llmax(fabsf(sProj[0]), 1e-3f);
        const F32 corner_y = (1.f + fabsf(sProj[3])) / llmax(fabsf(sProj[1]), 1e-3f);
        const F32 reach = sRange * sqrtf(1.f + corner_x * corner_x + corner_y * corner_y);

        LLViewerCamera& camera = *LLViewerCamera::getInstance();
        // <ID:Weather>
        //const F32 light_strength = local_lights ? llclamp((F32)local_strength, 0.f, 8.f) : 0.f;
        const F32 light_strength = idWeatherFogLightStrength(local_lights ? llclamp((F32)local_strength, 0.f, 8.f) : 0.f, (F32)local_strength);
        // </ID:Weather>
        // the surface light takes the local lights too, whatever the fog's own light strength
        const U32 light_count = (light_strength > 0.f || alpha_froxel) ? collect_lights(camera, modelview, reach) : 0;

        static LLStaticHashedString s_grid("fs_vfog_grid");
        static LLStaticHashedString s_proj("fs_vfog_proj");
        static LLStaticHashedString s_depth("fs_vfog_depth");
        static LLStaticHashedString s_inject("fs_vfog_inject");
        static LLStaticHashedString s_lights("fs_vfog_lights");
        static LLStaticHashedString s_light_count("fs_vfog_light_count");
        static LLStaticHashedString s_atlas("fs_vfog_atlas");

        // w: the ratio of a slice boundary's depth to the one before, for the column walk's running product
        const F64 log_range = std::log((F64)sRange / (F64)FS_VFOG_NEAR);
        const F32 depth_params[4] = { FS_VFOG_NEAR, sRange, (F32)log_range, (F32)std::exp(log_range / (F64)slices) };
        const bool shadowed = shadows && LLPipeline::RenderShadowDetail > 0;
        const F32 sky = LLPipeline::sReflectionProbesEnabled ? llclamp((F32)sky_ambient, 0.f, 1.f) : 0.f;

        // Binds an inject program (the column walk or the per froxel one) with everything it lights by
        auto bind_inject = [&](LLGLSLShader& shader)
        {
            // the shadow maps, their matrices, the probes' SH and the light directions; the sky's and the
            // fog's values come with the program's environment uniforms
            gPipeline.bindDeferredShader(shader);
            LLEnvironment& environment = LLEnvironment::instance();
            shader.uniform1i(LLShaderMgr::SUN_UP_FACTOR, environment.getIsSunUp() ? 1 : 0);
            shader.uniform3fv(LLShaderMgr::LIGHTNORM, 1, environment.getClampedLightNorm().mV);
            shader.uniform4fv(LLShaderMgr::WATER_WATERPLANE, 1, LLDrawPoolAlpha::sWaterPlane.mV);
            FSFogInterior::uploadUniforms(shader); // the sheltered air around the camera, as the haze pass gets it

            shader.uniform4f(s_grid, (F32)width, (F32)height, (F32)slices, 1.f / (F32)slices);
            shader.uniform4f(s_proj, sProj[0], sProj[1], sProj[2], sProj[3]);
            shader.uniform4f(s_depth, depth_params[0], depth_params[1], depth_params[2], depth_params[3]);
            shader.uniform4f(s_inject, shadowed ? 1.f : 0.f, sky, FS_VFOG_FADE_START, light_strength);
            shader.uniform1i(s_light_count, (GLint)light_count);
            if (light_count > 0)
            {
                shader.uniform4fv(s_lights, light_count * 3, sLightData.data());
            }
        };

        // The split passes need the g-buffer's depth for the depth clamp
        LLRenderTarget& gbuffer = gPipeline.mRT->deferredScreen;
        const GLuint depth_texture = gbuffer.getDepth();
        if (depth_texture && gbuffer.getWidth() && gbuffer.getHeight() && split_ready())
        {
            gGL.flush();

            // 1. Per column: the farthest opaque depth, then the last slice to light and the local lights
            {
                LL_PROFILE_GPU_ZONE("fog columns");
                // the projection that decodes the depth buffer (FSRenderReverseZ: reversed); its view depth terms
                // don't depend on a jitter's off centre terms
                const glm::mat4 inv_depth_proj = glm::inverse(FSReverseZ::depthProjection(proj));

                const ComputeProgram& reduce = sCompute[STAGE_DEPTH];
                bind_untracked(FS_VFOG_UNIT_COMPUTE, GL_TEXTURE_2D, depth_texture);
                glUseProgram(reduce.mProgram);
                glUniform4i(reduce.mSize, (GLint)width, (GLint)height, (GLint)gbuffer.getWidth(), (GLint)gbuffer.getHeight());
                glUniform4f(reduce.mDecode, inv_depth_proj[2][2], inv_depth_proj[3][2], inv_depth_proj[2][3], inv_depth_proj[3][3]);
                glBindImageTexture(0, sFar, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_R32F);
                glDispatchCompute(width, height, 1);     // a work group per column
                glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT);
                bind_untracked(FS_VFOG_UNIT_COMPUTE, GL_TEXTURE_2D, 0);

                const ComputeProgram& columns = sCompute[STAGE_COLUMNS];
                glUseProgram(columns.mProgram);
                glUniform4f(columns.mGrid, (F32)width, (F32)height, (F32)slices, 1.f / (F32)slices);
                glUniform4f(columns.mProj, sProj[0], sProj[1], sProj[2], sProj[3]);
                glUniform4fv(columns.mDepth, 1, depth_params);
                glUniform1i(columns.mLightCount, (GLint)light_count);
                if (light_count > 0)
                {
                    glUniform4fv(columns.mLights, (GLsizei)(light_count * 3), sLightData.data());
                }
                glBindImageTexture(0, sFar, 0, GL_FALSE, 0, GL_READ_ONLY, GL_R32F);
                glBindImageTexture(1, sColumns, 0, GL_TRUE, 0, GL_WRITE_ONLY, GL_RGBA32F);
                glDispatchCompute((width + 7) / 8, (height + 7) / 8, 1);
                glMemoryBarrier(GL_TEXTURE_FETCH_BARRIER_BIT | GL_SHADER_IMAGE_ACCESS_BARRIER_BIT);
                glBindImageTexture(0, 0, 0, GL_FALSE, 0, GL_READ_ONLY, GL_R32F);
                glBindImageTexture(1, 0, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA32F);
                glUseProgram(LLGLSLShader::sCurBoundShader);
            }

            // FSRenderAlphaFroxelLighting: the surface light comes out of the same inject, on the same froxels
            const bool surface = alpha_froxel && ensure_surface_texture();
            static LLStaticHashedString s_surface("fs_vfog_surface");

            // 2. Per froxel: its light and optical depth into the atlas
            {
                LL_PROFILE_GPU_ZONE("fog inject");
                // not on a sampler unit while the integration writes it (the inject program links the fog's sampler too)
                bind_untracked(FS_VFOG_UNIT_VOLUME, GL_TEXTURE_3D, 0);
                bind_untracked(FS_VFOG_UNIT_SURFACE, GL_TEXTURE_3D, 0);     // the same, for the surface light
                bind_untracked(FS_VFOG_UNIT_COLUMNS, GL_TEXTURE_3D, sColumns);
                if (surface)
                {
                    glBindImageTexture(FS_VFOG_IMAGE_SURFACE, sSurface, 0, GL_TRUE, 0, GL_WRITE_ONLY, GL_RGBA16F);
                }
                sAtlas.bindTarget();
                {
                    LLGLDisable blend(GL_BLEND);
                    LLGLDepthTest depth(GL_FALSE, GL_FALSE);
                    LLGLDisable cull(GL_CULL_FACE);

                    sFroxelProgram.mUniformsDirty = true;  // the environment's uniforms on this frame's one bind
                    bind_inject(sFroxelProgram);
                    sFroxelProgram.uniform4f(s_atlas, (F32)sBlockAcross, (F32)sBlockDown, 0.f, 0.f);
                    // the sun's shadow for the surfaces whenever there are shadow maps, whatever the fog's setting
                    sFroxelProgram.uniform4f(s_surface, surface ? 1.f : 0.f,
                                             (surface && LLPipeline::RenderShadowDetail > 0) ? 1.f : 0.f, 0.f, 0.f);
                    gGL.setColorMask(true, true);           // the alpha holds the optical depth
                    fsDrawScreenTriangle(gPipeline.mScreenTriangleVB);
                    gPipeline.unbindDeferredShader(sFroxelProgram);
                }
                sAtlas.flush();     // back to the screen
                bind_untracked(FS_VFOG_UNIT_COLUMNS, GL_TEXTURE_3D, 0);
                if (surface)
                {
                    glBindImageTexture(FS_VFOG_IMAGE_SURFACE, 0, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
                    // the inject's image stores, for the integration's fill below
                    glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT);
                }
            }

            // 3. Per column: the slices integrated front to back into the grid the fog reads. The atlas was drawn
            // into, which later commands see without a barrier.
            {
                LL_PROFILE_GPU_ZONE("fog integrate");
                const ComputeProgram& integrate = sCompute[STAGE_INTEGRATE];
                bind_untracked(FS_VFOG_UNIT_COMPUTE, GL_TEXTURE_2D, sAtlas.getTexture());
                glUseProgram(integrate.mProgram);
                // w: fill the surface light's slices past the last, as the fog's
                glUniform4i(integrate.mSize, (GLint)width, (GLint)height, (GLint)slices, surface ? 1 : 0);
                glUniform2i(integrate.mBlock, (GLint)sBlockAcross, (GLint)sBlockDown);
                glBindImageTexture(0, sVolume, 0, GL_TRUE, 0, GL_WRITE_ONLY, GL_RGBA16F);
                glBindImageTexture(1, sColumns, 0, GL_TRUE, 0, GL_READ_ONLY, GL_RGBA32F);
                if (surface)
                {
                    glBindImageTexture(2, sSurface, 0, GL_TRUE, 0, GL_READ_WRITE, GL_RGBA16F);
                }
                glDispatchCompute((width + 7) / 8, (height + 7) / 8, 1);
                glMemoryBarrier(GL_TEXTURE_FETCH_BARRIER_BIT);
                glBindImageTexture(0, 0, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
                glBindImageTexture(1, 0, 0, GL_FALSE, 0, GL_READ_ONLY, GL_RGBA32F);
                if (surface)
                {
                    glBindImageTexture(2, 0, 0, GL_FALSE, 0, GL_READ_WRITE, GL_RGBA16F);
                }
                bind_untracked(FS_VFOG_UNIT_COMPUTE, GL_TEXTURE_2D, 0);
                glUseProgram(LLGLSLShader::sCurBoundShader);
            }
            bind_untracked(FS_VFOG_UNIT_VOLUME, GL_TEXTURE_3D, sVolume);

            sBuiltFrame = LLFrameTimer::getFrameCount();
            if (surface)
            {
                // the forward alpha's cheap tier samples it from here on (fsFroxelSurfaceLight)
                bind_untracked(FS_VFOG_UNIT_SURFACE, GL_TEXTURE_3D, sSurface);
                sSurfaceFrame = sBuiltFrame;
            }
            return;
        }

        // The single pass column walk
        LLGLSLShader& shader = gFSVolumetricFogInjectProgram;
        // not on a sampler unit while it is written (the inject program links the fog's sampler too)
        bind_untracked(FS_VFOG_UNIT_VOLUME, GL_TEXTURE_3D, 0);
        glBindImageTexture(FS_VFOG_IMAGE_OUT, sVolume, 0, GL_TRUE, 0, GL_WRITE_ONLY, GL_RGBA16F);
        sTarget.bindTarget();
        {
            LLGLDisable blend(GL_BLEND);
            LLGLDepthTest depth(GL_FALSE, GL_FALSE);
            LLGLDisable cull(GL_CULL_FACE);

            // (it is in the shader list, which marks its environment uniforms for upload)
            bind_inject(shader);

            // the fragments only store into the image: no colour writes into the grid sized target
            gGL.setColorMask(false, false);
            fsDrawScreenTriangle(gPipeline.mScreenTriangleVB);
            gGL.setColorMask(true, true);
            gPipeline.unbindDeferredShader(shader);
        }
        sTarget.flush();    // back to the screen
        glBindImageTexture(FS_VFOG_IMAGE_OUT, 0, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
        glMemoryBarrier(GL_TEXTURE_FETCH_BARRIER_BIT);
        bind_untracked(FS_VFOG_UNIT_VOLUME, GL_TEXTURE_3D, sVolume);

        sBuiltFrame = LLFrameTimer::getFrameCount();
    }

    void uploadUniforms(LLGLSLShader& shader)
    {
        if (!fog_define())
        {
            return;
        }
        static LLStaticHashedString s_vfog("fs_vfog");
        static LLStaticHashedString s_alpha_froxel("fs_alpha_froxel");
        const U32 frame = LLFrameTimer::getFrameCount();
        const bool active = sVolume && sBuiltFrame == frame && FSFrameData::isScenePass();
        if (!active)
        {
            shader.uniform4f(s_vfog, 0.f, 0.f, 1.f, 1.f);
            shader.uniform1f(s_alpha_froxel, 0.f);
            return;
        }
        static LLStaticHashedString s_grid("fs_vfog_grid");
        static LLStaticHashedString s_proj("fs_vfog_proj");
        shader.uniform4f(s_vfog, 1.f, sRange, FS_VFOG_NEAR, 1.f / logf(sRange / FS_VFOG_NEAR));
        // FSRenderAlphaFroxelLighting: the cheap alpha tier's light from this frame's grid (never HUDs, whose
        // pass isn't a scene pass anyway); the cheap tier as before without it
        const bool surface = sSurface && sSurfaceFrame == frame && !LLPipeline::sRenderingHUDs;
        shader.uniform1f(s_alpha_froxel, surface ? 1.f : 0.f);
        shader.uniform4f(s_grid, (F32)sWidth, (F32)sHeight, (F32)sSlices, 1.f / (F32)sSlices);
        shader.uniform4f(s_proj, sProj[0], sProj[1], sProj[2], sProj[3]);
    }

    void releaseTargets()
    {
        if (sVolume)
        {
            bind_untracked(FS_VFOG_UNIT_VOLUME, GL_TEXTURE_3D, 0);
        }
        release_textures();
    }

    void releaseGL()
    {
        releaseTargets();
        forget_programs();
    }
}
