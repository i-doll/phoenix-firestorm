/**
 * @file fsvboit.cpp
 * @brief FSRenderAlphaVBOIT: adaptive voxel-based order-independent transparency over the WBOIT accumulation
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

// See fsvboit.h for the passes and fsVBOITF.glsl for the layout of the data.
//
// GPU data, all at the low resolution grid (the world view's logical size / FSRenderAlphaVBOITResolution, rounded
// up), N physical slices (FSRenderAlphaVBOITSlices):
//  - extinction: R32UI 3D, N / 2 layers, two 16 bit slices per texel; image unit 4 while splatting
//  - overflow:   R32UI 2D, the first slice that overflowed per column (all ones: none); image unit 5
//  - transmittance: R16F 3D, N layers, linear; texture unit 40 while accumulating
//  - warp:       RG32F 1D, the virtual slices + 1 entries of the depth warp; texture unit 41
// Texture and image units 40, 41, 4 and 5 lie outside what LLRender and the shader manager hand out (they keep
// to the first LL_NUM_TEXTURE_LAYERS units and assign only reserved sampler names); the shaders name them with
// layout bindings, so binding them here is all it takes.
//
// The depth warp (adaptive): every alpha group of the frame (the bounds the pool's draws are culled with) covers
// a range of view depth; those ranges are marked on a log scale of FS_VBOIT_VIRTUAL_PER_SLICE x N virtual
// slices from the camera's near to its far plane. If more virtual slices are marked than there are physical
// ones, pairs of virtual slices are merged (the scale halves) until they fit, so the slices are as thin as the
// frame's spread of alpha allows. Each marked virtual slice then gets one physical slice, in order, and the
// empty depths between get none. Fixed (not adaptive): N virtual slices, all marked.
//
// The grid's size: the splat rasterises the alpha with the camera's own projection into the grid, and the
// accumulation looks it up at the screen's uv (gl_FragCoord over the screen's size), so the grid spans the same
// view whatever its size and aspect. It is sized from the world view's logical size (before dynamic resolution,
// the resolution multiplier or divisor), so neither dynamic resolution steps nor snapshots reallocate it.

#include "llviewerprecompiledheaders.h"

#include "fsrender/transparency/fsvboit.h"
#include "fsrender/core/fsgpu.h"
#include "fsrender/core/fsshaderutil.h" // render-architecture: shared compute program build

#include "fsglstream.h"

#include "llcamera.h"
#include "lldir.h"
#include "llfile.h"
#include "llframetimer.h"
#include "llgl.h"
#include "llglslshader.h"
#include "llrender.h"
#include "llrendertarget.h"
#include "llspatialpartition.h"
#include "llviewercamera.h"
#include "llviewercontrol.h"
#include "llviewershadermgr.h"
#include "llviewerwindow.h"
#include "pipeline.h"

#include <cmath>
#include <sstream>
#include <vector>

namespace
{
    constexpr GLuint FS_VBOIT_IMAGE_EXTINCTION = 4;     // fsVBOITF.glsl layout bindings
    constexpr GLuint FS_VBOIT_IMAGE_OVERFLOW = 5;
    constexpr GLuint FS_VBOIT_UNIT_TRANSMITTANCE = 40;
    constexpr GLuint FS_VBOIT_UNIT_WARP = 41;
    constexpr U32 FS_VBOIT_VIRTUAL_PER_SLICE = 32;      // the finest depth warp: 32 virtual slices per physical one

    // compute program
    bool sProgramTried = false;
    GLuint sProgram = 0;
    GLint sSizeLocation = -1;

    // textures
    FSGPUTexture sExtinction;
    FSGPUTexture sOverflow;
    FSGPUTexture sTransmittance;
    GLuint sWarp = 0;           // 1D: made by hand, FSGPUTexture has no 1D textures
    U32 sWidth = 0;
    U32 sHeight = 0;
    U32 sSlices = 0;
    U32 sWarpCapacity = 0;      // entries allocated in sWarp
    LLRenderTarget sSplatTarget;

    // this frame's depth warp and the uniforms that follow from it
    U32 sWarpFrame = U32_MAX;
    bool sWarpRigged = false;
    F32 sLogNear = 0.f;
    F32 sVirtualPerLog = 1.f;
    U32 sVirtual = 0;
    std::vector<S32> sMarks;    // difference array of the marked ranges, sVirtual + 1
    std::vector<F32> sWarpData; // RG per entry

    F32 sInvScreenX = 1.f;
    F32 sGridScaleX = 1.f;      // screen pixels per grid texel, for the splat's reads of screen sized textures
    F32 sGridScaleY = 1.f;
    F32 sInvScreenY = 1.f;
    F32 sBias = 2.5f;
    F32 sCheapBelow = 0.f;      // FSPerfAlphaVBOITCheapHidden

    bool sActive = false;       // between beginSplat and endAccumulation
    bool sGPUDriven = false;

    // The splat programs (FSVBOIT::splatProgram): at most the legacy alpha and fullbright alpha programs, the four
    // blended material programs and the PBR alpha program, each with its rigged variant (hybrid OIT); a fixed
    // array, as the draw pool holds pointers to them
    constexpr U32 FS_VBOIT_MAX_SPLAT = 16;
    LLGLSLShader sSplatPrograms[FS_VBOIT_MAX_SPLAT];
    const LLGLSLShader* sSplatSources[FS_VBOIT_MAX_SPLAT] = {};
    U32 sSplatCount = 0;
    bool sSplatOverflow = false;    // more programs with FS_VBOIT than room: none is used

    std::string read_shader(const std::string& file)
    {
        return FSShaderUtil::readShaderFile("deferred", file, "FSRenderAlphaVBOIT");
    }

    // Once per GL context (releaseGL starts over)
    bool ensure_program()
    {
        if (sProgramTried)
        {
            return sProgram != 0;
        }
        sProgramTried = true;
        const std::string body = read_shader("fsVBOITIntegrateC.glsl");
        if (body.empty())
        {
            return false;
        }
        // one burst of synchronous calls (compile status, uniform location) instead of a wait each
        FSGLStream::DirectScope direct;

        const std::string source = "#version 430 core\n" + body;
        GLuint program = FSShaderUtil::buildComputeProgram(source, "FSRenderAlphaVBOIT", "the integration");
        if (!program)
        {
            return false;
        }
        sProgram = program;
        sSizeLocation = glGetUniformLocation(program, "fs_vboit_size");
        return true;
    }

    void delete_texture(GLuint& name)
    {
        if (name)
        {
            glDeleteTextures(1, &name);
        }
        name = 0;
    }

    void release_textures()
    {
        sExtinction.release();
        sOverflow.release();
        sTransmittance.release();
        delete_texture(sWarp);
        sWidth = sHeight = sSlices = sWarpCapacity = 0;
        sWarpFrame = U32_MAX;
        sSplatTarget.release();
    }

    // Binds name on a unit LLRender doesn't track, leaving its own active unit as it was
    void bind_untracked(GLuint unit, GLenum target, GLuint name)
    {
        glActiveTexture(GL_TEXTURE0 + unit);
        glBindTexture(target, name);
        glActiveTexture(GL_TEXTURE0 + gGL.getCurrentTexUnitIndex());
    }

    GLuint make_texture()
    {
        GLuint name = 0;
        glGenTextures(1, &name);
        return name;
    }

    // One image of the grid: read and written by the splat and the integration, plus extra_usage
    bool make_grid_texture(FSGPUTexture& tex, GLenum target, U32 width, U32 height, U32 depth, GLenum format, GLenum filter,
                           U32 extra_usage = 0)
    {
        FSGPUTextureDesc desc;
        desc.mTarget = target;
        desc.mWidth = width;
        desc.mHeight = height;
        desc.mDepth = depth;
        desc.mFormat = format;
        desc.mUsage = FSGPU::TEXTURE_STORAGE | extra_usage;
        desc.mMinFilter = filter;
        desc.mMagFilter = filter;
        desc.mWrap = GL_CLAMP_TO_EDGE;
        return tex.allocate(desc);
    }

    void set_params(GLenum target, GLint filter)
    {
        glTexParameteri(target, GL_TEXTURE_MIN_FILTER, filter);
        glTexParameteri(target, GL_TEXTURE_MAG_FILTER, filter);
        glTexParameteri(target, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        if (target != GL_TEXTURE_1D)
        {
            glTexParameteri(target, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        }
        if (target == GL_TEXTURE_3D)
        {
            glTexParameteri(target, GL_TEXTURE_WRAP_R, GL_CLAMP_TO_EDGE);
        }
    }

    void dispatch_integration()
    {
        FSComputePass pass(sProgram);
        glUniform3i(sSizeLocation, (GLint)sWidth, (GLint)sHeight, (GLint)sSlices);
        pass.image(0, sExtinction.name(), GL_READ_WRITE, GL_R32UI, 0, true);
        pass.image(1, sOverflow.name(), GL_READ_WRITE, GL_R32UI);
        pass.image(2, sTransmittance.name(), GL_WRITE_ONLY, GL_R16F, 0, true);
        pass.dispatch2D(sWidth, sHeight, 8, 8);
        // the alpha samples the transmittance; the next splat adds into the cleared images
        pass.end(FSGPU::IMAGE_WRITE, FSGPU::SAMPLED_READ | FSGPU::IMAGE_WRITE);
    }

    // the grid whose storage failed: not tried again (each try waits for the render thread) until the size changes
    U32 sFailedWidth = 0;
    U32 sFailedHeight = 0;
    U32 sFailedSlices = 0;

    // The grid and slices as the settings and the screen ask; false if they couldn't be had
    bool ensure_textures(U32 width, U32 height, U32 slices, U32 warp_entries)
    {
        if (sExtinction.isAllocated() && width == sWidth && height == sHeight && slices == sSlices && warp_entries <= sWarpCapacity &&
            sSplatTarget.isComplete())
        {
            return true;
        }
        if (width == sFailedWidth && height == sFailedHeight && slices == sFailedSlices)
        {
            return false;
        }
        release_textures();

        // Errors left by earlier calls aren't this allocation's: cleared first, so the check below sees only its own
        // (out of memory for the 3D grid at a large screen and slice count). Synchronous under the render thread,
        // but only when the grid is (re)made.
        for (U32 i = 0; i < 16 && glGetError() != GL_NO_ERROR; ++i)
        {
        }

        // the grid's images (the transmittance is also sampled by the alpha passes), and the depth warp
        sWarp = make_texture();
        if (!make_grid_texture(sExtinction, GL_TEXTURE_3D, width, height, slices / 2, GL_R32UI, GL_NEAREST) ||
            !make_grid_texture(sTransmittance, GL_TEXTURE_3D, width, height, slices, GL_R16F, GL_LINEAR, FSGPU::TEXTURE_SAMPLED) ||
            !make_grid_texture(sOverflow, GL_TEXTURE_2D, width, height, 1, GL_R32UI, GL_NEAREST) || !sWarp)
        {
            release_textures();
            return false;
        }

        // the warp set up on a unit LLRender doesn't track, its own active unit put back after
        glActiveTexture(GL_TEXTURE0 + FS_VBOIT_UNIT_TRANSMITTANCE);
        glBindTexture(GL_TEXTURE_1D, sWarp);
        glTexStorage1D(GL_TEXTURE_1D, 1, GL_RG32F, (GLsizei)warp_entries);
        set_params(GL_TEXTURE_1D, GL_NEAREST);
        glBindTexture(GL_TEXTURE_1D, 0);
        glActiveTexture(GL_TEXTURE0 + gGL.getCurrentTexUnitIndex());
        if (glGetError() != GL_NO_ERROR)
        {
            // storage that couldn't be had: images without it would be incomplete, and the splat and the alpha
            // passes would read garbage. Released; the caller keeps to plain WBOIT.
            LL_WARNS_ONCE("Rendering") << "FSRenderAlphaVBOIT: could not allocate the " << width << "x" << height << "x"
                                       << slices << " grid; plain WBOIT is used" << LL_ENDL;
            release_textures();
            sFailedWidth = width;
            sFailedHeight = height;
            sFailedSlices = slices;
            return false;
        }

        // the splat's colour is masked off; the target is there to rasterise at the grid's size
        if (!sSplatTarget.allocate(width, height, GL_R8))
        {
            release_textures();
            return false;
        }

        sWidth = width;
        sHeight = height;
        sSlices = slices;
        sWarpCapacity = warp_entries;
        sWarpFrame = U32_MAX;

        // the first dispatch clears the extinction and the overflow marks (the transmittance it writes is unused)
        dispatch_integration();
        LL_INFOS("Rendering") << "FSRenderAlphaVBOIT: " << width << "x" << height << " grid, " << slices << " slices" << LL_ENDL;
        return true;
    }

    // The view depth range of the box ext (agent space) along the camera's view axis
    void depth_range(const LLVector4a* ext, const LLVector3& origin, const LLVector3& at, F32& near_z, F32& far_z)
    {
        const LLVector3 lo(ext[0].getF32ptr());
        const LLVector3 hi(ext[1].getF32ptr());
        const LLVector3 center = (lo + hi) * 0.5f;
        const LLVector3 half = (hi - lo) * 0.5f;
        const F32 mid = (center - origin) * at;
        const F32 radius = fabsf(half.mV[VX] * at.mV[VX]) + fabsf(half.mV[VY] * at.mV[VY]) + fabsf(half.mV[VZ] * at.mV[VZ]);
        near_z = mid - radius;
        far_z = mid + radius;
    }

    void mark_groups(LLCullResult::sg_iterator begin, LLCullResult::sg_iterator end, const LLVector3& origin,
                     const LLVector3& at, F32 near_plane, F32 far_plane, U32 virtual_slices, U32& marked_groups)
    {
        for (LLCullResult::sg_iterator i = begin; i != end; ++i)
        {
            LLSpatialGroup* group = *i;
            if (!group || group->isDead() || !group->getSpatialPartition() || !group->getSpatialPartition()->mRenderByGroup)
            {
                continue;
            }
            LLSpatialBridge* bridge = group->getSpatialPartition()->asBridge();
            const LLVector4a* ext = bridge ? bridge->getSpatialExtents() : group->getExtents();
            F32 z0;
            F32 z1;
            depth_range(ext, origin, at, z0, z1);
            if (z1 < near_plane || z0 > far_plane)
            {
                continue;
            }
            z0 = llclamp(z0, near_plane, far_plane);
            z1 = llclamp(z1, near_plane, far_plane);
            const S32 v0 = llclamp((S32)((logf(z0) - sLogNear) * sVirtualPerLog), 0, (S32)virtual_slices - 1);
            const S32 v1 = llclamp((S32)((logf(z1) - sLogNear) * sVirtualPerLog), 0, (S32)virtual_slices - 1);
            sMarks[v0] += 1;
            sMarks[v1 + 1] -= 1;
            ++marked_groups;
        }
    }

    // This frame's depth warp into sWarpData, its uniforms into the statics
    void build_warp(U32 slices, bool adaptive, bool with_rigged)
    {
        const LLViewerCamera& camera = *LLViewerCamera::getInstance();
        const F32 near_plane = llmax(camera.getNear(), 0.01f);
        const F32 far_plane = llmax(camera.getFar(), near_plane * 2.f);
        const F32 log_range = logf(far_plane / near_plane);
        sLogNear = logf(near_plane);

        U32 virtual_slices = slices;
        static std::vector<U8> occupied;   // kept between frames: assign() below sizes it, without an allocation a frame
        U32 count = 0;
        if (adaptive)
        {
            virtual_slices = slices * FS_VBOIT_VIRTUAL_PER_SLICE;
            sVirtualPerLog = (F32)virtual_slices / log_range;
            sMarks.assign(virtual_slices + 1, 0);
            U32 groups = 0;
            const LLVector3 origin = camera.getOrigin();
            const LLVector3 at = camera.getAtAxis();
            mark_groups(gPipeline.beginAlphaGroups(), gPipeline.endAlphaGroups(), origin, at, near_plane, far_plane,
                        virtual_slices, groups);
            if (with_rigged)
            {
                mark_groups(gPipeline.beginRiggedAlphaGroups(), gPipeline.endRiggedAlphaGroups(), origin, at, near_plane,
                            far_plane, virtual_slices, groups);
            }
            occupied.assign(virtual_slices, 0);
            S32 depth = 0;
            for (U32 v = 0; v < virtual_slices; ++v)
            {
                depth += sMarks[v];
                occupied[v] = depth > 0 ? 1 : 0;
                count += occupied[v];
            }
            // budget: one physical slice spare, for the splat's share behind the last
            while (count > slices - 1 && virtual_slices > slices)
            {
                virtual_slices /= 2;
                count = 0;
                for (U32 v = 0; v < virtual_slices; ++v)
                {
                    occupied[v] = (occupied[2 * v] | occupied[2 * v + 1]);
                    count += occupied[v];
                }
                occupied.resize(virtual_slices);
            }
            if (count == 0)
            {   // nothing marked (all out of range): the fixed scale
                virtual_slices = slices;
                adaptive = false;
            }
        }
        if (!adaptive)
        {
            occupied.assign(virtual_slices, 1);
        }
        sVirtual = virtual_slices;
        sVirtualPerLog = (F32)virtual_slices / log_range;

        sWarpData.resize((virtual_slices + 1) * 2);
        U32 prefix = 0;
        U32 run_start = 0;
        for (U32 v = 0; v <= virtual_slices; ++v)
        {
            const bool here = v < virtual_slices && occupied[v];
            if (here && (v == 0 || !occupied[v - 1]))
            {
                run_start = prefix;
            }
            sWarpData[v * 2] = (F32)prefix;
            sWarpData[v * 2 + 1] = (F32)(here ? run_start : prefix);
            prefix += here ? 1 : 0;
        }
    }
}

namespace FSVBOIT
{
    bool wanted()
    {
        static LLCachedControl<bool> setting(gSavedSettings, "FSRenderAlphaVBOIT", false);
        return setting && gGLManager.mGLVersion >= 4.3f && glDispatchCompute && glMemoryBarrier && glBindImageTexture &&
            glTexStorage3D && glTexStorage1D;
    }

    bool standalone()
    {
        static LLCachedControl<bool> hybrid(gSavedSettings, "FSRenderAlphaHybridOIT", false);
        return !hybrid && wanted();
    }

    bool beginSplat(bool with_rigged)
    {
        sActive = false;
        sGPUDriven = false;
        if (!gFSAlphaVBOITShaders || !wanted())
        {
            if (sExtinction.isAllocated())
            {
                release_textures();     // the setting went off
            }
            return false;
        }
        if (!ensure_program())
        {
            return false;
        }
        LLRenderTarget* screen = LLRenderTarget::getCurrentBoundTarget();
        if (!screen)
        {
            return false;
        }

        static LLCachedControl<U32> resolution(gSavedSettings, "FSRenderAlphaVBOITResolution", 8);
        static LLCachedControl<U32> slices_setting(gSavedSettings, "FSRenderAlphaVBOITSlices", 128);
        static LLCachedControl<bool> adaptive(gSavedSettings, "FSRenderAlphaVBOITAdaptive", true);
        static LLCachedControl<F32> bias(gSavedSettings, "FSRenderAlphaVBOITBias", 2.5f);
        static LLCachedControl<bool> gpu_driven(gSavedSettings, "FSRenderAlphaVBOITGPUDriven", true);
        static LLCachedControl<F32> cheap_below(gSavedSettings, "FSPerfAlphaVBOITCheapHidden", 0.03f);

        const U32 divisor = llclamp((U32)resolution, 2u, 16u);
        const U32 slices = llclamp(((U32)slices_setting + 1u) & ~1u, 32u, 256u);
        // the world view's logical size (see the top of this file); the bound screen's if there is none
        U32 view_width = gViewerWindow ? (U32)llmax(gViewerWindow->getWorldViewWidthRaw(), 0) : 0;
        U32 view_height = gViewerWindow ? (U32)llmax(gViewerWindow->getWorldViewHeightRaw(), 0) : 0;
        if (view_width == 0 || view_height == 0)
        {
            view_width = screen->getWidth();
            view_height = screen->getHeight();
        }
        const U32 width = (view_width + divisor - 1) / divisor;
        const U32 height = (view_height + divisor - 1) / divisor;
        if (!ensure_textures(width, height, slices, slices * FS_VBOIT_VIRTUAL_PER_SLICE + 1))
        {
            LL_WARNS_ONCE("Rendering") << "FSRenderAlphaVBOIT: could not allocate its textures, transparency stays WBOIT"
                                       << LL_ENDL;
            return false;
        }

        // the warp once a frame (both alpha pools share it); again if the rigged bounds come to count
        const U32 frame = LLFrameTimer::getFrameCount();
        if (frame != sWarpFrame || (with_rigged && !sWarpRigged))
        {
            build_warp(slices, adaptive, with_rigged);
            sWarpFrame = frame;
            sWarpRigged = with_rigged;
            bind_untracked(FS_VBOIT_UNIT_WARP, GL_TEXTURE_1D, sWarp);
            glActiveTexture(GL_TEXTURE0 + FS_VBOIT_UNIT_WARP);
            glTexSubImage1D(GL_TEXTURE_1D, 0, 0, (GLsizei)(sVirtual + 1), GL_RG, GL_FLOAT, sWarpData.data());
            glActiveTexture(GL_TEXTURE0 + gGL.getCurrentTexUnitIndex());
        }
        sInvScreenX = 1.f / (F32)screen->getWidth();
        sInvScreenY = 1.f / (F32)screen->getHeight();
        sGridScaleX = (F32)screen->getWidth() / (F32)llmax(sWidth, 1u);
        sGridScaleY = (F32)screen->getHeight() / (F32)llmax(sHeight, 1u);
        sBias = llclamp((F32)bias, 0.f, 6.f);
        sCheapBelow = llclamp((F32)cheap_below, 0.f, 0.25f);
        sGPUDriven = gpu_driven;

        bind_untracked(FS_VBOIT_UNIT_WARP, GL_TEXTURE_1D, sWarp);
        glBindImageTexture(FS_VBOIT_IMAGE_EXTINCTION, sExtinction.name(), 0, GL_TRUE, 0, GL_READ_WRITE, GL_R32UI);
        glBindImageTexture(FS_VBOIT_IMAGE_OVERFLOW, sOverflow.name(), 0, GL_FALSE, 0, GL_READ_WRITE, GL_R32UI);
        sSplatTarget.bindTarget();
        sActive = true;
        return true;
    }

    void endSplat()
    {
        if (!sActive)
        {
            return;
        }
        LL_PROFILE_GPU_ZONE("vboit integrate");
        sSplatTarget.flush();   // back to the screen
        glBindImageTexture(FS_VBOIT_IMAGE_EXTINCTION, 0, 0, GL_FALSE, 0, GL_READ_WRITE, GL_R32UI);
        glBindImageTexture(FS_VBOIT_IMAGE_OVERFLOW, 0, 0, GL_FALSE, 0, GL_READ_WRITE, GL_R32UI);
        FSGPU::barrier(FSGPU::IMAGE_WRITE, FSGPU::IMAGE_READ | FSGPU::IMAGE_WRITE);
        dispatch_integration();
        bind_untracked(FS_VBOIT_UNIT_TRANSMITTANCE, GL_TEXTURE_3D, sTransmittance.name());
    }

    void endAccumulation()
    {
        if (!sActive)
        {
            return;
        }
        bind_untracked(FS_VBOIT_UNIT_TRANSMITTANCE, GL_TEXTURE_3D, 0);
        bind_untracked(FS_VBOIT_UNIT_WARP, GL_TEXTURE_1D, 0);
        sActive = false;
        sGPUDriven = false;
    }

    bool gpuDriven()
    {
        return sActive && sGPUDriven;
    }

    bool active()
    {
        return sActive;
    }

    void applyUniforms(LLGLSLShader& shader)
    {
        static LLStaticHashedString fs_vboit_depth("fs_vboit_depth");
        static LLStaticHashedString fs_vboit_sample("fs_vboit_sample");
        shader.uniform4f(fs_vboit_depth, sLogNear, sVirtualPerLog, (F32)sVirtual, (F32)sSlices);
        shader.uniform4f(fs_vboit_sample, sInvScreenX, sInvScreenY, sBias, sCheapBelow);
        static LLStaticHashedString fs_vboit_grid_scale("fs_vboit_grid_scale");
        shader.uniform2f(fs_vboit_grid_scale, sGridScaleX, sGridScaleY);
    }

    void deferUniforms(LLGLSLShader& shader)
    {
        static LLStaticHashedString fs_vboit_depth("fs_vboit_depth");
        static LLStaticHashedString fs_vboit_sample("fs_vboit_sample");
        shader.fsDeferUniform4f(fs_vboit_depth, sLogNear, sVirtualPerLog, (F32)sVirtual, (F32)sSlices);
        shader.fsDeferUniform4f(fs_vboit_sample, sInvScreenX, sInvScreenY, sBias, sCheapBelow);
        static LLStaticHashedString fs_vboit_grid_scale("fs_vboit_grid_scale");
        shader.fsDeferUniform2f(fs_vboit_grid_scale, sGridScaleX, sGridScaleY);
    }

    void clearSplatPrograms()
    {
        for (U32 i = 0; i < FS_VBOIT_MAX_SPLAT; ++i)
        {
            sSplatPrograms[i].unload();
            sSplatSources[i] = nullptr;
        }
        sSplatCount = 0;
        sSplatOverflow = false;
    }

    void noteSplatSource(const LLGLSLShader& shader)
    {
        if (!shader.mDefines.count("FS_VBOIT"))
        {
            return;
        }
        U32 slot = 0;
        while (slot < sSplatCount && sSplatSources[slot] != &shader)
        {
            ++slot;
        }
        if (slot == sSplatCount)
        {
            if (sSplatCount == FS_VBOIT_MAX_SPLAT)
            {
                sSplatOverflow = true;
                return;
            }
            ++sSplatCount;
        }
        LLGLSLShader& splat = sSplatPrograms[slot];
        splat.unload();
        sSplatSources[slot] = &shader;
        splat.mName = shader.mName + " (VBOIT Splat)";
        splat.mFeatures = shader.mFeatures;
        splat.mShaderFiles = shader.mShaderFiles;
        splat.mShaderLevel = shader.mShaderLevel;
        splat.mShaderGroup = shader.mShaderGroup;
        splat.clearPermutations();
        splat.mDefines = shader.mDefines;   // FS_WBOIT, FS_VBOIT, FS_HAIR, HAS_SKIN, ... as the program has them
        splat.addPermutation("FS_VBOIT_SPLAT", "1");
    }

    bool buildSplatPrograms()
    {
        if (sSplatOverflow || sSplatCount == 0)
        {
            LL_WARNS("ShaderLoading") << "FSRenderAlphaVBOIT: " << (sSplatOverflow ? "more alpha programs than splat programs"
                                      : "no alpha program to copy") << ", transparency stays WBOIT" << LL_ENDL;
            clearSplatPrograms();
            return false;
        }
        // Built and checked here, outside a parallel compile batch, so a failure leaves plain WBOIT instead of
        // failing the whole deferred load
        LLShaderMgr* mgr = LLShaderMgr::instance();
        const bool batching = mgr->mFSBatching;
        mgr->mFSBatching = false;
        bool success = true;
        for (U32 i = 0; i < sSplatCount && success; ++i)
        {
            if (!sSplatPrograms[i].createShader())
            {
                LL_WARNS("ShaderLoading") << "FSRenderAlphaVBOIT: " << sSplatPrograms[i].mName
                                          << " failed to build, transparency stays WBOIT" << LL_ENDL;
                success = false;
            }
        }
        mgr->mFSBatching = batching;
        if (!success)
        {
            clearSplatPrograms();
        }
        return success;
    }

    LLGLSLShader* splatProgram(const LLGLSLShader* shader)
    {
        if (!shader)
        {
            return nullptr;
        }
        for (U32 i = 0; i < sSplatCount; ++i)
        {
            if (sSplatSources[i] == shader)
            {
                return sSplatPrograms[i].isComplete() ? &sSplatPrograms[i] : nullptr;
            }
        }
        return nullptr;
    }

    void splatPrograms(std::vector<LLGLSLShader*>& programs)
    {
        for (U32 i = 0; i < sSplatCount; ++i)
        {
            if (sSplatPrograms[i].isComplete())
            {
                programs.push_back(&sSplatPrograms[i]);
            }
        }
    }

    void releaseTargets()
    {
        if (sExtinction.isAllocated() || sSplatTarget.isComplete())
        {
            release_textures();
        }
    }

    void releaseGL()
    {
        release_textures();
        if (sProgram)
        {
            glDeleteProgram(sProgram);
        }
        sProgram = 0;
        sSizeLocation = -1;
        sProgramTried = false;
    }
}
