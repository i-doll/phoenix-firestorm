/**
 * @file fsgl.cpp
 * @brief Firestorm's LLGLManager members and GL entry point pointers. Moved from llgl.cpp (2026-12-11), code unchanged.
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

#include "linden_common.h"

#include "fsgl.h"

#include "llgl.h"

// Copied from llgl.cpp, where it is defined for the .cpp only (LLGLManager::fsInitExtensions)
#if LL_SDL_WINDOW
#  include "llwindowsdl.h"
#  include "SDL3/SDL.h"
#  define LL_GET_PROC_ADDRESS(func) SDL_GL_GetProcAddress(func)
#elif LL_WINDOWS
#  include "llwindowwin32.h"
#  define LL_GET_PROC_ADDRESS(func) LLWindowWin32::getProcAddress(func)
#endif

S32 LLGLManager::getAvailableVRAMMegabytes() const
{
    if (mHasNVXGpuMemoryInfo)
    {
        GLint available_kb = 0;
        glGetIntegerv(GL_GPU_MEMORY_INFO_CURRENT_AVAILABLE_VIDMEM_NVX, &available_kb);
        return available_kb > 0 ? available_kb / 1024 : -1;
    }
    if (mHasATIMemInfo)
    {
        // Free memory in the texture pool first, then the largest free block and the same for
        // shared memory. Only the first one matters here.
        GLint texture_free_kb[4] = {};
        glGetIntegerv(GL_TEXTURE_FREE_MEMORY_ATI, texture_free_kb);
        return texture_free_kb[0] > 0 ? texture_free_kb[0] / 1024 : -1;
    }
    return -1;
}

// Parallel shader compile
#if LL_GL_FUNC_POINTER
PFNGLMAXSHADERCOMPILERTHREADSKHRPROC fs_glMaxShaderCompilerThreads = nullptr;
// GL_NV_shading_rate_image (FSRenderVRS)
PFNGLBINDSHADINGRATEIMAGENVPROC fs_glBindShadingRateImageNV = nullptr;
PFNGLSHADINGRATEIMAGEPALETTENVPROC fs_glShadingRateImagePaletteNV = nullptr;
PFNGLSHADINGRATEIMAGEBARRIERNVPROC fs_glShadingRateImageBarrierNV = nullptr;
#endif

void LLGLManager::fsSetMaxShaderCompilerThreads()
{
#if LL_GL_FUNC_POINTER
    if (mHasParallelShaderCompile && fs_glMaxShaderCompilerThreads)
    {
        // 0xFFFFFFFF asks for the implementation's maximum
        // FSRenderThread: this pointer isn't proxied, run it where the context is
        FSGLStream::runSync([]() { fs_glMaxShaderCompilerThreads(0xFFFFFFFFu); });
    }
#endif
}

// Called by LLGLManager::initExtensions() before it sets mInited and loads the versioned entry points.
void LLGLManager::fsInitExtensions()
{
    // OpenGL DSA (fe85b9f7a70)
    // The DSA call sites in this tree use the OpenGL 4.5 entry points loaded
    // below. Do not enable the path from the extension string alone.
    mHasDSA = mGLVersion >= 4.49f;

    // Parallel shader compile (FSPerfParallelShaderCompile). Loaded outside the
    // version-ordered loader below, which returns early on older contexts.
#if LL_GL_FUNC_POINTER
    fs_glMaxShaderCompilerThreads = nullptr;
    if (mGLExtensions.contains("GL_KHR_parallel_shader_compile"))
    {
        fs_glMaxShaderCompilerThreads = (PFNGLMAXSHADERCOMPILERTHREADSKHRPROC)LL_GET_PROC_ADDRESS("glMaxShaderCompilerThreadsKHR");
    }
    if (!fs_glMaxShaderCompilerThreads && mGLExtensions.contains("GL_ARB_parallel_shader_compile"))
    {
        fs_glMaxShaderCompilerThreads = (PFNGLMAXSHADERCOMPILERTHREADSKHRPROC)LL_GET_PROC_ADDRESS("glMaxShaderCompilerThreadsARB");
    }
    mHasParallelShaderCompile = fs_glMaxShaderCompilerThreads != nullptr;
#endif
    LL_INFOS("RenderInit") << "Parallel shader compile available: " << mHasParallelShaderCompile << LL_ENDL;

    // Variable rate shading (FSRenderVRS): NVIDIA Turing and newer
#if LL_GL_FUNC_POINTER
    fs_glBindShadingRateImageNV = nullptr;
    fs_glShadingRateImagePaletteNV = nullptr;
    fs_glShadingRateImageBarrierNV = nullptr;
    if (mGLExtensions.contains("GL_NV_shading_rate_image"))
    {
        fs_glBindShadingRateImageNV = (PFNGLBINDSHADINGRATEIMAGENVPROC)LL_GET_PROC_ADDRESS("glBindShadingRateImageNV");
        fs_glShadingRateImagePaletteNV = (PFNGLSHADINGRATEIMAGEPALETTENVPROC)LL_GET_PROC_ADDRESS("glShadingRateImagePaletteNV");
        fs_glShadingRateImageBarrierNV = (PFNGLSHADINGRATEIMAGEBARRIERNVPROC)LL_GET_PROC_ADDRESS("glShadingRateImageBarrierNV");
    }
    mHasNVShadingRateImage = fs_glBindShadingRateImageNV && fs_glShadingRateImagePaletteNV && fs_glShadingRateImageBarrierNV;
#endif
    LL_INFOS("RenderInit") << "NV shading rate image available: " << mHasNVShadingRateImage << LL_ENDL;

    // Representative fragment test for occlusion queries (FSPerfRepresentativeFragmentTest):
    // NVIDIA Turing and newer. State only, no entry points.
    mHasNVRepresentativeFragmentTest = mGLExtensions.contains("GL_NV_representative_fragment_test");
    LL_INFOS("RenderInit") << "NV representative fragment test available: " << mHasNVRepresentativeFragmentTest << LL_ENDL;

    // Single pass sun shadow cascades (FSPerfShadowSinglePass): the vertex shader picks the
    // viewport (gl_ViewportIndex). Needs viewport arrays (OpenGL 4.1, loaded below) and one of these.
    mFSVertexViewportIndex = 0;
    if (mGLVersion >= 4.09f)
    {
        if (mGLExtensions.contains("GL_ARB_shader_viewport_layer_array"))
        {
            mFSVertexViewportIndex = 1;
        }
        else if (mGLExtensions.contains("GL_NV_viewport_array2"))
        {
            mFSVertexViewportIndex = 2;
        }
        else if (mGLExtensions.contains("GL_AMD_vertex_shader_viewport_index"))
        {
            mFSVertexViewportIndex = 3;
        }
    }
    LL_INFOS("RenderInit") << "Vertex shader viewport index: " << mFSVertexViewportIndex << LL_ENDL;

    // GPU-driven draws (FSPerfGPUDrivenDraws): glMultiDrawElementsIndirect with base instances and
    // glCopyBufferSubData (OpenGL 4.3, loaded below), and a shader storage block the vertex shader can read.
    mFSHasGPUDrivenDraws = false;
    if (mGLVersion >= 4.29f && !mIsApple &&
        mGLExtensions.contains("GL_ARB_shader_storage_buffer_object") &&
        mGLExtensions.contains("GL_ARB_multi_draw_indirect"))
    {
        GLint vs_blocks = 0;
        glGetIntegerv(GL_MAX_VERTEX_SHADER_STORAGE_BLOCKS, &vs_blocks);
        mFSHasGPUDrivenDraws = vs_blocks >= 1;
    }
    LL_INFOS("RenderInit") << "GPU-driven draws available: " << mFSHasGPUDrivenDraws << LL_ENDL;
    // Bindless textures for the GPU-driven PBR pass (FSPerfGPUDrivenPBRBindless)
    for (void*& proc : mFSBindlessProcs)
    {
        proc = nullptr;
    }
#if LL_WINDOWS || LL_SDL_WINDOW // LL_GET_PROC_ADDRESS is only defined for these
    if (mFSHasGPUDrivenDraws && mGLExtensions.contains("GL_ARB_bindless_texture"))
    {
        mFSBindlessProcs[0] = (void*)LL_GET_PROC_ADDRESS("glGetTextureSamplerHandleARB");
        mFSBindlessProcs[1] = (void*)LL_GET_PROC_ADDRESS("glMakeTextureHandleResidentARB");
        mFSBindlessProcs[2] = (void*)LL_GET_PROC_ADDRESS("glMakeTextureHandleNonResidentARB");
        if (!mFSBindlessProcs[0] || !mFSBindlessProcs[1] || !mFSBindlessProcs[2])
        {
            mFSBindlessProcs[0] = mFSBindlessProcs[1] = mFSBindlessProcs[2] = nullptr;
        }
    }
#endif
    LL_INFOS("RenderInit") << "Bindless textures available: " << (mFSBindlessProcs[0] != nullptr) << LL_ENDL;

    // Reverse-Z depth (FSRenderReverseZ): glClipControl is core in OpenGL 4.5 (loaded with
    // the rest below), and GL_ARB_clip_control gives older contexts the same entry point
#if LL_GL_FUNC_POINTER
    if (mGLVersion < 4.49f && mGLExtensions.contains("GL_ARB_clip_control"))
    {
        glClipControl = (PFNGLCLIPCONTROLPROC)LL_GET_PROC_ADDRESS("glClipControl");
    }
#endif
}

// Called by LLGLManager::initExtensions() once the OpenGL 4.5 entry points are loaded.
void LLGLManager::fsCheckDSAEntryPoints()
{
#if LL_GL_FUNC_POINTER
    // OpenGL DSA (fe85b9f7a70): needs every entry point it calls; off on AMD/Windows
    if (mHasDSA && (!glCreateBuffers || !glNamedBufferData || !glNamedBufferSubData ||
                    !glCreateTextures || !glTextureSubImage2D))
    {
        LL_WARNS("RenderInit") << "Disabling OpenGL DSA: driver did not expose all required entry points ("
                               << mGLVendor << ", " << mGLRenderer << ", " << mDriverVersionVendorString << ")"
                               << LL_ENDL;
        mHasDSA = false;
    }

#if LL_WINDOWS
    if (mHasDSA && mIsAMD)
    {
        LL_WARNS("RenderInit") << "Disabling OpenGL DSA on AMD/Windows; using legacy texture and VBO updates ("
                               << mGLRenderer << ", " << mDriverVersionVendorString << ")" << LL_ENDL;
        mHasDSA = false;
    }
#endif
#endif
}
