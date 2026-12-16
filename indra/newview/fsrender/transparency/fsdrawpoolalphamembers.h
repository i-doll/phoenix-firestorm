/**
 * @file fsdrawpoolalphamembers.h
 * @brief The fork's LLDrawPoolAlpha members, kept out of lldrawpoolalpha.h. That header includes this file once, as the last
 * thing in the LLDrawPoolAlpha class body, just before its closing brace. No include guard: it is only ever
 * included there, inside the class, so it must not be included anywhere else.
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

// Included inside class LLDrawPoolAlpha (lldrawpoolalpha.h), once, at the end of the class body: no include guard.

private:
    // Switch the non-rigged alpha shaders between stock and WBOIT output (FSVBOIT::EOutput)
    //void setWBOITOutput(bool enable);
    void setWBOITOutput(S32 output);
    // One order-independent accumulation of the source-over draws: WBOIT, with FSRenderAlphaVBOIT the extinction
    // splat and integration first. with_rigged: the rigged draws too (hybrid OIT). False without the targets.
    bool renderOITAccumulation(bool with_rigged);
    // FSRenderAlphaGlassScattering: the shaders' fs_glass bits. SPLIT: glass-like fragments leave the hybrid's core
    // pass for its fringe; WRITE: the accumulation writes the glass terms (uniforms from LLPipeline::fsCopyGlassScene)
    enum EGlassMode
    {
        FS_GLASS_OFF = 0,
        FS_GLASS_SPLIT = 1,
        FS_GLASS_WRITE = 2,
    };
    void setGlassUniforms(S32 mode);
    // Whether any draw this pool's accumulation takes could be glass-like by the shaders' rule (a conservative
    // superset: textures and specular AA can only make fewer fragments glass-like). False: no scene copy, mips,
    // glass attachment or glass composite for this pool this frame. False too while the setting is off.
    bool fsPoolHasGlass();

    // Two-pass rigged alpha (FSRenderHairTwoPass). The values are the shaders' fs_hair_pass.
    enum EHairPass
    {
        HAIR_OFF = 0,   // stock: one sorted, blended, depth writing pass
        HAIR_CORE,      // coverage at or above the threshold only, blended, writes depth
        HAIR_FRINGE,    // coverage below the threshold only, blended over the core, no depth writes
        HAIR_DEPTH,     // depth only, every fragment the stock pass would have written
        HAIR_OPAQUE,    // FSRenderAlphaCorePrepass: depth only, the fully opaque part of the core, ahead of the core pass
    };
    // FSRenderAlphaCorePrepass: the core's fully opaque fragments as depth first, so the layers they hide are
    // rejected before the core pass lights them
    void renderCorePrepass(bool vboit_only = false);
    // FSRenderAlphaPlainCorePrepass: the same for the plain sorted passes, rigged and not
    void renderPlainCorePrepass();
    void renderGLTFAlpha();             // FSRenderAlphaVBOIT on its own: the GLTF alpha the core pass drew
    bool renderRiggedAlphaTwoPass();
    void setHairUniforms(F32 threshold, bool reset);
    // FSPerfAlphaCorePrepassAtCut: the hair programs' prepass cut, the threshold (true) or fully opaque only (false)
    void setHairOpaqueAtCut(bool at_cut);
    void fsHairPrograms(std::vector<LLGLSLShader*>& out);   // every program setHairUniforms sets
    EHairPass mHairPass = HAIR_OFF;
    // Hybrid order-independent transparency (FSRenderAlphaHybridOIT): solid cores of all blended alpha
    // depth sorted, the soft rest accumulated by WBOIT. False when the stock or older paths apply.
    bool renderHybridOIT();
    bool mFSHybridOIT = false;          // inside renderHybridOIT
    // FSRenderAlphaHybridOITDistance: which groups renderAlpha takes while the hybrid OIT splits them by distance
    enum EFSDistanceSplit : U8 { FS_SPLIT_ALL, FS_SPLIT_NEAR, FS_SPLIT_FAR };
    EFSDistanceSplit mFSDistanceSplit = FS_SPLIT_ALL;
    F32 mFSSplitDistance = 0.f;         // metres from the camera to the group's box

    // Whether the current forwardRender pass writes depth (FSPerfAlphaGlowSkip)
    bool mFSWriteDepth = false;

    // FSRenderLowResParticles (fslowresparticles.h): the FSLowResParticles::EMode of the passes, OFF
    // (0) but in the main view's post-water pool. renderLowResParticles draws the particles its passes skipped.
    S32 mFSLowRes = 0;
    void renderLowResParticles();
    // Parts of renderPostDeferred, forwardRender and renderAlpha (fsdrawpoolalpha.cpp)
    void fsBeginLowResParticles();
    void fsPassDepthWrites(bool& write_depth, EWBOITPhase wboit_phase);
    void fsRenderDebugAlpha();
    EFSGDDAlphaPass fsGDDAlphaPassKind(bool depth_only, EWBOITPhase wboit_phase);
    void fsDrawBlendFunc(LLDrawInfo& params, EWBOITPhase wboit_phase);
    // renderPostDeferred: true when the pre-water pool has nothing below the water plane, the state left as its passes
    // would have left it
    bool fsSkipEmptyPreWaterPool();
    // renderAlpha's program switches: the pass's preparation and full bind at a program's first bind in the pass
    void fsBindProgram(LLGLSLShader& shader, std::vector<LLGLSLShader*>& fs_pass_programs, LLGLSLShader*& fs_glow_return,
                       bool& fs_glow_rebind);
    // renderAlpha's FSPerfGPUDrivenAlpha and FSRenderAlphaRiggedNoDiscard flags for the pass
    struct FSGDDAlphaPassFlags
    {
        bool fs_no_discard;
        bool fs_accumulated_only;
        bool fs_gdd;
        bool fs_gdd_glow;
    };
    FSGDDAlphaPassFlags fsGDDAlphaPassFlags(bool depth_only, bool rigged, EWBOITPhase wboit_phase, bool fs_lrp_only, F32 MINIMUM_ALPHA);
    // renderAlpha, FSRenderAlphaHybridOITDistance: true when the group is on the side of the split this pass leaves out
    bool fsOutsideDistanceSplit(const LLVector4a* ext);
    // renderAlpha, FSRenderAlphaVBOIT: the splat draws with the program's splat copy. True: the program has none
    bool fsNoSplatProgram(EWBOITPhase wboit_phase, LLGLSLShader*& target_shader);
    // renderAlpha, two-pass rigged alpha: whether the draw is split (hair_split). True: the pass skips the draw
    bool fsHairSplit(LLDrawInfo& params, bool& hair_split);
