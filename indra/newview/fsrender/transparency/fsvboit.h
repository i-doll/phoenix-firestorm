/**
 * @file fsvboit.h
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

#ifndef FS_VBOIT_H
#define FS_VBOIT_H

#include <vector>

class LLGLSLShader;

// After Drobot, "Adaptive Voxel-Based Order Independent Transparency" (SIGGRAPH 2025 Advances in Real-Time
// Rendering, https://advances.realtimerendering.com/s2025/content/AVBOIT_SIG2025_MDROBOT-final.pdf).
//
// Rides on FSRenderAlphaWBOIT (and the hybrid OIT's fringe): the same accumulated draws, targets and composite,
// with the weight of each fragment the transmittance in front of it instead of WBOIT's guess from its distance.
// Per alpha pool, before the accumulation (LLDrawPoolAlpha::renderOITAccumulation):
//  1. splat: the accumulated draws once more, rasterised over a low resolution grid (FSRenderAlphaVBOITResolution)
//     with the colour masked off; the splat programs (splatProgram, fsVBOITF.glsl) add each fragment's extinction
//     to the depth slices around it with atomics;
//  2. integrate: a compute pass (fsVBOITIntegrateC.glsl) sums them front to back into a 3D table of the
//     transmittance in front of every slice, clearing the extinction for the next splat;
//  3. accumulate: the stock WBOIT pass with the shaders in mode 3, weighing by that table.
// Adaptive (FSRenderAlphaVBOITAdaptive): the slices go only where the frame's alpha groups are, through a 1D
// depth warp built here from their bounds; without it they are spread on a log scale from near to far.
// FSRenderAlphaVBOITGPUDriven lets FSPerfGPUDrivenAlpha draw the splat and the accumulation as multi-draws.
//
// Main camera only, where WBOIT runs. Needs OpenGL 4.3 (compute shaders, image atomics in fragment shaders);
// without it, or if anything fails to build or allocate, the pass stays plain WBOIT.
namespace FSVBOIT
{
    // The fs_wboit values of the alpha shaders built with FS_WBOIT
    enum EOutput
    {
        OUTPUT_STOCK = 0,       // sorted alpha blending
        OUTPUT_WBOIT = 1,       // WBOIT accumulation, weighed by distance
        OUTPUT_SPLAT = 2,       // the extinction splat: setWBOITOutput sets up the splat programs (splatProgram) only
        OUTPUT_VBOIT = 3,       // WBOIT accumulation, weighed by the transmittance table
    };

    // For the shader loader: the setting is on and the driver can run it, so the WBOIT programs get FS_VBOIT and
    // fsVBOITF.glsl (LLViewerShaderMgr::loadShadersDeferred)
    bool wanted();
    // FSRenderAlphaVBOIT on its own (without FSRenderAlphaHybridOIT; FSRenderAlphaWBOIT doesn't matter): all blended
    // alpha, rigged too, is splatted and accumulated weighed by the transmittance, the hybrid OIT's passes without its
    // solid cores (renderHybridOIT). wanted() too.
    bool standalone();

    // Before a pool's accumulation, with the screen bound: builds this frame's depth warp, binds the low
    // resolution splat target and the images. False when this pass stays plain WBOIT (the target is then left
    // as it was). with_rigged: the rigged draws accumulate too (hybrid OIT), so their bounds count.
    bool beginSplat(bool with_rigged);
    // After the splat draws: back to the screen, integrated, the tables bound for the accumulation
    void endSplat();
    // After the accumulation: the tables unbound
    void endAccumulation();
    // Whether the splat and the accumulation may go through FSPerfGPUDrivenAlpha (inside a VBOIT pass only)
    bool gpuDriven();
    // Between beginSplat and endAccumulation
    bool active();

    // The per pass uniforms, on a program built with FS_VBOIT (it is bound)
    void applyUniforms(LLGLSLShader& shader);
    // The same, deferred to the program's next bind (LLGLSLShader::fsDeferUniform4f), with this pass's values
    void deferUniforms(LLGLSLShader& shader);

    // The splat programs. A fragment shader holding image stores or atomics loses early depth testing, so the
    // splat (fsVBOITF.glsl's fsVBOITSplat) is compiled only into copies of the programs built with FS_VBOIT, with
    // FS_VBOIT_SPLAT added, which LLDrawPoolAlpha binds in the splat pass only; the programs every other alpha
    // pass draws with hold no image writes. A copy is the same sources, defines and features as its program, so
    // its alpha (textures, vertex colour, alpha modes, the hybrid OIT's core and fringe split) is the same; it
    // returns right after the alpha, so the lighting is compiled out.
    // The shader loader (LLViewerShaderMgr::loadShadersDeferred): clearSplatPrograms first, noteSplatSource with
    // each program as it is built (its defines and features as createShader sees them; programs without FS_VBOIT
    // are ignored), then buildSplatPrograms, outside the parallel compile batch. False: a copy failed to build (or
    // none was noted); they are all unloaded and the pass stays plain WBOIT (gFSAlphaVBOITShaders).
    void clearSplatPrograms();
    void noteSplatSource(const LLGLSLShader& shader);
    bool buildSplatPrograms();
    // The splat copy of a program, nullptr if it has none built
    LLGLSLShader* splatProgram(const LLGLSLShader* shader);
    // Every splat copy built
    void splatPrograms(std::vector<LLGLSLShader*>& programs);

    void releaseTargets();      // the textures and the splat target (screen resized, WBOIT off)
    void releaseGL();           // those and the compute program (the GL context goes)
}

#endif // FS_VBOIT_H
