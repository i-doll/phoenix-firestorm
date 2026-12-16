/**
 * @file lldrawpoolalpha.cpp
 * @brief LLDrawPoolAlpha class implementation
 *
 * $LicenseInfo:firstyear=2002&license=viewerlgpl$
 * Second Life Viewer Source Code
 * Copyright (C) 2010, Linden Research, Inc.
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
 * Linden Research, Inc., 945 Battery Street, San Francisco, CA  94111  USA
 * $/LicenseInfo$
 */

#include "llviewerprecompiledheaders.h"

#include "lldrawpoolalpha.h"

#include "llglheaders.h"
#include "llviewercontrol.h"
#include "llcriticaldamp.h"
#include "llfasttimer.h"
#include "llrender.h"

#include "llcubemap.h"
#include "llsky.h"
#include "lldrawable.h"
#include "llface.h"
#include "llviewercamera.h"
#include "llviewertexturelist.h"    // For debugging
#include "llviewerobjectlist.h" // For debugging
#include "llviewerwindow.h"
#include "pipeline.h"
#include "llviewershadermgr.h"
#include "llviewerregion.h"
#include "lldrawpoolwater.h"
#include "llspatialpartition.h"
#include "llglcommonfunc.h"
#include "llvoavatar.h"
#include "gltfscenemanager.h"

#include "llenvironment.h"
#include "fsrender/environment/fsfoginterior.h" // <FS:Trish/> height fog kept out of interiors
#include "fsrender/environment/fsaerialperspective.h" // <FS:Trish/> FSRenderAerialPerspectiveLUT
#include "fsprecipitation.h" // <FS:Trish/> Weather: the forward alpha's haze
#include "fsrender/gpudriven/fsgpudrivenalpha.h" // <FS:Trish/> FSPerfGPUDrivenAlpha
#include "fsrender/transparency/fsparticlerender.h" // <FS:Trish/> particle draws: cheap lighting, early-out, GPU timings
#include "fsrender/transparency/fsavataralpha.h" // <FS:Trish/> FSRenderCheapAvatarAlpha
#include "fsrender/gbuffer/fsvrs.h" // <FS:Trish/> FSRenderVRSRiggedAlpha
#include "fsrender/transparency/fssoftparticles.h" // <FS:Trish/> FSRenderSoftParticles
#include "fsrender/transparency/fslowresparticles.h" // <FS:Trish/> FSRenderLowResParticles
#include <optional> // <FS:Trish/>
#include "fsrender/transparency/fsdrawpoolalpha.h" // <FS:Trish/> the fork's alpha passes, moved out of this file

bool LLDrawPoolAlpha::sShowDebugAlpha = false;
bool LLDrawPoolAlpha::sShowDebugAlphaRigged = false;

#define current_shader (LLGLSLShader::sCurBoundShaderPtr)

LLVector4 LLDrawPoolAlpha::sWaterPlane;

// minimum alpha before discarding a fragment
static const F32 MINIMUM_ALPHA = 0.004f; // ~ 1/255

// minimum alpha before discarding a fragment when rendering impostors
static const F32 MINIMUM_IMPOSTOR_ALPHA = 0.1f;

LLDrawPoolAlpha::LLDrawPoolAlpha(U32 type) :
        LLRenderPass(type), target_shader(NULL),
        mColorSFactor(LLRender::BF_UNDEF), mColorDFactor(LLRender::BF_UNDEF),
        mAlphaSFactor(LLRender::BF_UNDEF), mAlphaDFactor(LLRender::BF_UNDEF)
{

}

LLDrawPoolAlpha::~LLDrawPoolAlpha()
{
}


void LLDrawPoolAlpha::prerender()
{
    mShaderLevel = LLViewerShaderMgr::instance()->getShaderLevel(LLViewerShaderMgr::SHADER_OBJECT);
}

S32 LLDrawPoolAlpha::getNumPostDeferredPasses()
{
    return 1;
}

// set some common parameters on the given shader to prepare for alpha rendering
// <FS:Trish> Optionally without the rigged variant (fs_prepare_on_bind)
//static void prepare_alpha_shader(LLGLSLShader* shader, bool deferredEnvironment, F32 water_sign)
void prepare_alpha_shader(LLGLSLShader* shader, bool deferredEnvironment, F32 water_sign, bool rigged_too) // rigged_too defaults to true (fsdrawpoolalpha.h)
// </FS:Trish>
{
    static LLCachedControl<F32> displayGamma(gSavedSettings, "RenderDeferredDisplayGamma");
    F32 gamma = displayGamma;

    static LLStaticHashedString waterSign("waterSign");

    // Does this deferred shader need environment uniforms set such as sun_dir, etc. ?
    // NOTE: We don't actually need a gbuffer since we are doing forward rendering (for transparency) post deferred rendering
    // TODO: bindDeferredShader() probably should have the updating of the environment uniforms factored out into updateShaderEnvironmentUniforms()
    // i.e. shaders\class1\deferred\alphaF.glsl
    if (deferredEnvironment)
    {
        shader->mCanBindFast = false;
    }

    shader->bind();
    shader->uniform1f(LLShaderMgr::DISPLAY_GAMMA, (gamma > 0.1f) ? 1.0f / gamma : (1.0f / 2.2f));

    if (LLPipeline::sRenderingHUDs)
    { // for HUD attachments, only the pre-water pass is executed and we never want to clip anything
        LLVector4 near_clip(0, 0, -1, 0);
        shader->uniform1f(waterSign, 1.f);
        shader->uniform4fv(LLShaderMgr::WATER_WATERPLANE, 1, near_clip.mV);
    }
    else
    {
        shader->uniform1f(waterSign, water_sign);
        shader->uniform4fv(LLShaderMgr::WATER_WATERPLANE, 1, LLDrawPoolAlpha::sWaterPlane.mV);
    }
    FSFogInterior::uploadUniforms(*shader); // <FS:Trish/> height fog kept out of the rooms around the main camera
    FSAerialPerspective::uploadUniforms(*shader); // <FS:Trish/> FSRenderAerialPerspectiveLUT: the haze table, main view only
    FSPrecipitation::uploadHazeUniforms(*shader); // <FS:Trish/> Weather: the haze of rain, snow, fog and dust, main view only

    if (LLPipeline::sImpostorRender)
    {
        shader->setMinimumAlpha(MINIMUM_IMPOSTOR_ALPHA);
    }
    else
    {
        shader->setMinimumAlpha(MINIMUM_ALPHA);
    }

    //also prepare rigged variant
    // <FS:Trish> Not when preparing at the first bind (fs_prepare_on_bind): the variant waits for its own
    //if (shader->mRiggedVariant && shader->mRiggedVariant != shader)
    if (rigged_too && shader->mRiggedVariant && shader->mRiggedVariant != shader)
    // </FS:Trish>
    {
        prepare_alpha_shader(shader->mRiggedVariant, deferredEnvironment, water_sign);
    }
}

extern bool gCubeSnapshot;

void LLDrawPoolAlpha::renderPostDeferred(S32 pass)
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_DRAWPOOL;

    if (LLPipeline::isWaterClip() && getType() == LLDrawPool::POOL_ALPHA_PRE_WATER)
    { // don't render alpha objects on the other side of the water plane if water is opaque
        return;
    }

    if (fsSkipEmptyPreWaterPool()) { return; } // <FS:Trish/> nothing below the water plane (fsdrawpoolalpha.cpp)

    F32 water_sign = 1.f;

    if (getType() == LLDrawPool::POOL_ALPHA_PRE_WATER)
    {
        water_sign = -1.f;
    }

    if (LLPipeline::sUnderWaterRender)
    {
        water_sign *= -1.f;
    }

    // prepare shaders
    llassert(LLPipeline::sRenderDeferred);

    FSPrepPassScope fs_prep_scope(water_sign); // <FS:Trish/> Lazy preparation: marked here, prepared at their first bind in the pass (fs_prepare_on_bind)

    emissive_shader = &gDeferredEmissiveProgram;
    // <FS:Trish> Lazy preparation: marked here, prepared at their first bind in the pass
    //prepare_alpha_shader(emissive_shader, false, water_sign);
    fs_mark_for_prepare(emissive_shader); // <FS:Trish/>
    // </FS:Trish>

    pbr_emissive_shader = &gPBRGlowProgram;
    // <FS:Trish>
    //prepare_alpha_shader(pbr_emissive_shader, false, water_sign);
    fs_mark_for_prepare(pbr_emissive_shader); // <FS:Trish/>
    // </FS:Trish>


    fullbright_shader   =
        (LLPipeline::sImpostorRender) ? &gDeferredFullbrightAlphaMaskProgram :
        (LLPipeline::sRenderingHUDs) ? &gHUDFullbrightAlphaMaskAlphaProgram :
        &gDeferredFullbrightAlphaMaskAlphaProgram;
    // <FS:Trish>
    //prepare_alpha_shader(fullbright_shader, true, water_sign);
    fs_mark_for_prepare(fullbright_shader); // <FS:Trish/>
    // </FS:Trish>

    simple_shader   =
        (LLPipeline::sImpostorRender) ? &gDeferredAlphaImpostorProgram :
        (LLPipeline::sRenderingHUDs) ? &gHUDAlphaProgram :
        &gDeferredAlphaProgram;

    // <FS:Trish>
    //prepare_alpha_shader(simple_shader, true, water_sign); //prime simple shader (loads shadow relevant uniforms)
    fs_mark_for_prepare(simple_shader); // <FS:Trish/>
    fs_mark_for_prepare(&gFSDeferredSkinnedAlphaNoDiscardProgram); // <FS:Trish/> FSRenderAlphaRiggedNoDiscard, prepared as the rigged variant is
    // </FS:Trish>

    LLGLSLShader* materialShader = gDeferredMaterialProgram;
    for (int i = 0; i < LLMaterial::SHADER_COUNT*2; ++i)
    {
        // <FS:Trish>
        //prepare_alpha_shader(&materialShader[i], true, water_sign);
        fs_mark_for_prepare(&materialShader[i]); // <FS:Trish/>
        // </FS:Trish>
    }

    pbr_shader =
        (LLPipeline::sRenderingHUDs) ? &gHUDPBRAlphaProgram :
        &gDeferredPBRAlphaProgram;

    // <FS:Trish> Up front for the program the material preview draws with as the pass left it
    //prepare_alpha_shader(pbr_shader, true, water_sign);
    if (pbr_shader == &gDeferredPBRAlphaProgram)
    {
        prepare_alpha_shader(pbr_shader, true, water_sign);
    }
    else
    {
        fs_mark_for_prepare(pbr_shader);
    }
    // </FS:Trish>

    fs_mark_gdd_alpha_programs_for_prepare(); // <FS:Trish/> FSPerfGPUDrivenAlpha: its copies of the programs above, prepared the same way

    // explicitly unbind here so render loop doesn't make assumptions about the last shader
    // already being setup for rendering
    LLGLSLShader::unbind();

    fsBeginLowResParticles(); // <FS:Trish/> FSRenderLowResParticles

    // <FS:Trish> Hybrid order-independent transparency, when FSRenderAlphaHybridOIT is on; otherwise
    // the passes below, as without it
    // The pre-water pool always takes the sorted passes, without the hybrid OIT or the WBOIT accumulation. What it
    // draws is cut at the water plane (waterSign) and seen through the water fog, where the layering those fix
    // barely shows, yet they cost it a voxel splat and integration, the WBOIT clears, a second glass copy with mips
    // and a composite. The sorted passes still write the depth the water fog needs (forwardRender), and nothing
    // after reads what the OIT passes leave: beginWBOIT clears its targets and takes the glass copy again for the
    // post-water pool, and the voxel grid's warp is built at the frame's first splat and its integration leaves the
    // grid cleared.
    const bool fs_sorted_only = getType() == LLDrawPool::POOL_ALPHA_PRE_WATER;
    //if (!renderHybridOIT())
    if (fs_sorted_only || !renderHybridOIT())
    {
    // </FS:Trish>
    renderPlainCorePrepass(); // <FS:Trish/> FSRenderAlphaPlainCorePrepass: fully opaque blended fragments as depth first (fsdrawpoolalpha.cpp)
    if (!LLPipeline::sRenderingHUDs)
    {
        // <FS:Trish> Two-pass rigged alpha (hair), when FSRenderHairTwoPass is on
        //// first pass, render rigged objects only and render to depth buffer
        //forwardRender(true);
        if (!renderRiggedAlphaTwoPass())
        {
        // first pass, render rigged objects only and render to depth buffer
        forwardRender(true);
        }
        // </FS:Trish>
    }

    // <FS:Trish> Weighted blended order-independent transparency. Rigged alpha (hair, clothing
    // layers) keeps the stock sorted, depth writing first pass above, so everything is ordered
    // against it as before. The non-rigged source-over alpha then accumulates order independently
    // and is composited over the scene. Draws with a custom blend function can't be accumulated:
    // they follow, sorted, along with the glow of every draw. Main camera only; probes, mirrors,
    // HUDs and impostors take the stock path (canUseWBOIT).
    //// second pass, regular forward alpha rendering
    //forwardRender();
    // FSRenderAlphaVBOIT: the accumulation weighed by the voxel transmittance (renderOITAccumulation)
    //if (gPipeline.canUseWBOIT() && gPipeline.beginWBOIT())
    if (!fs_sorted_only && gPipeline.canUseWBOIT() && renderOITAccumulation(false))
    {
        //setWBOITOutput(true);
        //forwardRender(false, WBOIT_ACCUMULATE);
        //setWBOITOutput(false);
        //gPipeline.endWBOIT();

        forwardRender(false, WBOIT_RESIDUAL);

        // Stock alpha writes depth here (water fog below the water plane, screen copy skipped,
        // impostor masks). The accumulation couldn't, or overlapping layers would have rejected
        // each other, so lay the depth down now that the colour is in.
        if (LLDrawPoolWater::sSkipScreenCopy || getType() == LLDrawPool::POOL_ALPHA_PRE_WATER)
        {
            forwardRender(false, WBOIT_DEPTH);
        }
    }
    else
    {
        // second pass, regular forward alpha rendering
        forwardRender();
    }
    // </FS:Trish>
    } // <FS:Trish/> hybrid OIT

    // <FS:Trish> FSRenderLowResParticles: the particle draws the passes above left out
    if (mFSLowRes != FSLowResParticles::OFF)
    {
        renderLowResParticles();
    }
    // </FS:Trish>

    // final pass, render to depth for depth of field effects
    if (!LLPipeline::sImpostorRender && LLPipeline::RenderDepthOfField && !gCubeSnapshot && !LLPipeline::sRenderingHUDs && getType() == LLDrawPool::POOL_ALPHA_POST_WATER)
    {
        //update depth buffer sampler
        simple_shader = fullbright_shader = &gDeferredFullbrightAlphaMaskProgram;

        simple_shader->bind();
        simple_shader->setMinimumAlpha(0.33f);

        // mask off color buffer writes as we're only writing to depth buffer
        gGL.setColorMask(false, false);

        // If the face is more than 90% transparent, then don't update the Depth buffer for Dof
        // We don't want the nearly invisible objects to cause of DoF effects
        renderAlpha(getVertexDataMask() | LLVertexBuffer::MAP_TEXTURE_INDEX | LLVertexBuffer::MAP_TANGENT | LLVertexBuffer::MAP_TEXCOORD1 | LLVertexBuffer::MAP_TEXCOORD2,
            true); // <--- discard mostly transparent faces

        gGL.setColorMask(true, false);
    }
}

// <FS:Trish> WBOIT phase
//void LLDrawPoolAlpha::forwardRender(bool rigged)
void LLDrawPoolAlpha::forwardRender(bool rigged, EWBOITPhase wboit_phase)
// </FS:Trish>
{
    gPipeline.enableLightsDynamic();

    LLGLSPipelineAlpha gls_pipeline_alpha;

    //enable writing to alpha for emissive effects
    gGL.setColorMask(true, true);

    bool write_depth = rigged ||
        LLDrawPoolWater::sSkipScreenCopy
        // we want depth written so that rendered alpha will
        // contribute to the alpha mask used for impostors
        || LLPipeline::sImpostorRenderAlphaDepthPass
        || getType() == LLDrawPoolAlpha::POOL_ALPHA_PRE_WATER; // needed for accurate water fog

    fsPassDepthWrites(write_depth, wboit_phase); // <FS:Trish/> WBOIT phase and two-pass rigged alpha

    // <FS:Trish> FSRenderAlphaVBOIT splat: into the grid's target, which has no depth buffer; a layer hidden by
    // the opaque scene only adds extinction behind what it could cover. Colour off, the shaders write images.
    //LLGLDepthTest depth(GL_TRUE, write_depth ? GL_TRUE : GL_FALSE);
    LLGLDepthTest depth(wboit_phase == WBOIT_SPLAT ? GL_FALSE : GL_TRUE, write_depth ? GL_TRUE : GL_FALSE);
    if (wboit_phase == WBOIT_SPLAT)
    {
        gGL.setColorMask(false, false);
    }
    // </FS:Trish>
    mFSWriteDepth = write_depth; // <FS:Trish/>

    mColorSFactor = LLRender::BF_SOURCE_ALPHA;           // } regular alpha blend
    mColorDFactor = LLRender::BF_ONE_MINUS_SOURCE_ALPHA; // }
    mAlphaSFactor = LLRender::BF_ZERO;                         // } glow suppression
    mAlphaDFactor = LLRender::BF_ONE_MINUS_SOURCE_ALPHA;       // }
    // <FS:Trish> WBOIT accumulation: the shaders write colour * alpha * weight to add up in the
    // first target's rgb and alpha * weight to add up in the second's red. The stock alpha
    // factors multiply the first target's alpha by (1 - alpha): the revealage.
    if (wboit_phase == WBOIT_ACCUMULATE || wboit_phase == WBOIT_SPLAT) // <FS:Trish/> FSRenderAlphaVBOIT
    {
        mColorSFactor = LLRender::BF_ONE;
        mColorDFactor = LLRender::BF_ONE;
    }
    // </FS:Trish>
    gGL.blendFunc(mColorSFactor, mColorDFactor, mAlphaSFactor, mAlphaDFactor);

    // <FS:Trish> Two-pass rigged alpha: once, before the first pass
    //if (rigged && mType == LLDrawPool::POOL_ALPHA_POST_WATER)
    if (rigged && mType == LLDrawPool::POOL_ALPHA_POST_WATER &&
        (mHairPass == HAIR_CORE || (mHairPass == HAIR_OFF && !mFSHybridOIT && mFSDistanceSplit != FS_SPLIT_FAR))) // the hybrid's first rigged pass is its core
    // </FS:Trish>
    { // draw GLTF scene to depth buffer before rigged alpha
        LL::GLTFSceneManager::instance().render(false, false);
        LL::GLTFSceneManager::instance().render(false, true);
        LL::GLTFSceneManager::instance().render(false, false, true);
        LL::GLTFSceneManager::instance().render(false, true, true);
    }

    // If the face is more than 90% transparent, then don't update the Depth buffer for Dof
    // We don't want the nearly invisible objects to cause of DoF effects
    // <FS:Trish> WBOIT phase
    //renderAlpha(getVertexDataMask() | LLVertexBuffer::MAP_TEXTURE_INDEX | LLVertexBuffer::MAP_TANGENT | LLVertexBuffer::MAP_TEXCOORD1 | LLVertexBuffer::MAP_TEXCOORD2, false, rigged);
    renderAlpha(getVertexDataMask() | LLVertexBuffer::MAP_TEXTURE_INDEX | LLVertexBuffer::MAP_TANGENT | LLVertexBuffer::MAP_TEXCOORD1 | LLVertexBuffer::MAP_TEXCOORD2,
        wboit_phase == WBOIT_DEPTH || mHairPass == HAIR_DEPTH || mHairPass == HAIR_OPAQUE, rigged, wboit_phase);
    // </FS:Trish>

    gGL.setColorMask(true, false);

    // <FS:Trish> WBOIT: highlights go on the scene once, with the residual pass
    //if (!rigged && (LLPipeline::sRenderingHUDs || getType() == LLDrawPoolAlpha::POOL_ALPHA_POST_WATER))
    if (!rigged && (wboit_phase == WBOIT_OFF || wboit_phase == WBOIT_RESIDUAL) && mHairPass == HAIR_OFF &&
        mFSDistanceSplit != FS_SPLIT_FAR && // FSRenderAlphaHybridOITDistance: drawn once, with the residual pass
        (LLPipeline::sRenderingHUDs || getType() == LLDrawPoolAlpha::POOL_ALPHA_POST_WATER))
    // </FS:Trish>
    { //render "highlight alpha" on final non-rigged pass for non-HUDs (HUDs only run pre-water alpha pass)
        // NOTE -- hacky call here protected by !rigged instead of alongside "forwardRender"
        // so renderDebugAlpha is executed while gls_pipeline_alpha and depth GL state
        // variables above are still in scope
        // <FS:Trish> FSRenderTAA: the main view draws it after the resolve (fsdrawpoolalpha.cpp)
        //renderDebugAlpha();
        fsRenderDebugAlpha();
        // </FS:Trish>
    }
}

void LLDrawPoolAlpha::renderDebugAlpha()
{
    if (sShowDebugAlpha && !gCubeSnapshot && !LLPipeline::sReflectionRender)
    {
        gHighlightProgram.bind();
        gGL.diffuseColor4f(1, 0, 0, 1);
        gGL.getTexUnit(0)->bindFast(LLViewerFetchedTexture::getSmokeImage());


        renderAlphaHighlight();

        pushUntexturedBatches(LLRenderPass::PASS_ALPHA_MASK);
        //pushUntexturedBatches(LLRenderPass::PASS_ALPHA_INVISIBLE); // <FS:Trish/> [secondlife/viewer#2937] Moved to the green invisible highlight below

        // Material alpha mask
        gGL.diffuseColor4f(0, 0, 1, 1);
        pushUntexturedBatches(LLRenderPass::PASS_MATERIAL_ALPHA_MASK);
        pushUntexturedBatches(LLRenderPass::PASS_NORMMAP_MASK);
        pushUntexturedBatches(LLRenderPass::PASS_SPECMAP_MASK);
        pushUntexturedBatches(LLRenderPass::PASS_NORMSPEC_MASK);
        pushUntexturedBatches(LLRenderPass::PASS_FULLBRIGHT_ALPHA_MASK);
        pushUntexturedBatches(LLRenderPass::PASS_GLTF_PBR_ALPHA_MASK);

        // <FS:Trish> [secondlife/viewer#2937] Fully transparent faces show in green, like invisiprims
        gGL.diffuseColor4f(0, 1, 0, 1);
        pushUntexturedBatches(LLRenderPass::PASS_INVISIBLE);
        pushUntexturedBatches(LLRenderPass::PASS_ALPHA_INVISIBLE);
        // </FS:Trish>
        // <FS:Beq> FIRE-32132 et al. Allow rigged mesh transparency highlights to be toggled
        if (sShowDebugAlphaRigged)
        {
        // </FS:Beq>
        gHighlightProgram.mRiggedVariant->bind();
        gGL.diffuseColor4f(0, 1, 0, 1);// <FS:Beq/> FIRE-32132 et al. (can plain PASS_ALPHA_MASK_RIGGED exist?) paint it green if so.
        pushRiggedBatches(LLRenderPass::PASS_ALPHA_MASK_RIGGED, false);
        //pushRiggedBatches(LLRenderPass::PASS_ALPHA_INVISIBLE_RIGGED, false); // <FS:Trish/> [secondlife/viewer#2937] Moved to the green invisible highlight below

        // Material alpha mask
        gGL.diffuseColor4f(0, 1, 1, 1);// <FS:Beq/> FIRE-32132 et al. Allow rigged mesh transparency highlights to be toggled
        pushRiggedBatches(LLRenderPass::PASS_MATERIAL_ALPHA_MASK_RIGGED, false);
        pushRiggedBatches(LLRenderPass::PASS_NORMMAP_MASK_RIGGED, false);
        pushRiggedBatches(LLRenderPass::PASS_SPECMAP_MASK_RIGGED, false);
        pushRiggedBatches(LLRenderPass::PASS_NORMSPEC_MASK_RIGGED, false);
        pushRiggedBatches(LLRenderPass::PASS_FULLBRIGHT_ALPHA_MASK_RIGGED, false);
        pushRiggedBatches(LLRenderPass::PASS_GLTF_PBR_ALPHA_MASK_RIGGED, false);

        gGL.diffuseColor4f(0, 1, 0, 1);
        pushRiggedBatches(LLRenderPass::PASS_INVISIBLE_RIGGED, false);
        pushRiggedBatches(LLRenderPass::PASS_ALPHA_INVISIBLE_RIGGED, false); // <FS:Trish/> [secondlife/viewer#2937] With the other invisible faces
        // <FS:Beq> FIRE-32132 et al. Allow rigged mesh transparency highlights to be toggled
        }
        // </FS:Beq>
        LLGLSLShader::sCurBoundShaderPtr->unbind();
    }
}

void LLDrawPoolAlpha::renderAlphaHighlight()
{
    for (int pass = 0; pass < 2; ++pass)
    { //two passes, one rigged and one not
        const LLVOAvatar* lastAvatar = nullptr;
        U64 lastMeshId = 0;
        bool skipLastSkin = false;

        LLCullResult::sg_iterator begin = pass == 0 ? gPipeline.beginAlphaGroups() : gPipeline.beginRiggedAlphaGroups();
        LLCullResult::sg_iterator end = pass == 0 ? gPipeline.endAlphaGroups() : gPipeline.endRiggedAlphaGroups();

        for (LLCullResult::sg_iterator i = begin; i != end; ++i)
        {
            LLSpatialGroup* group = *i;
            if (group->getSpatialPartition()->mRenderByGroup &&
                !group->isDead())
            {
                LLSpatialGroup::drawmap_elem_t& draw_info = group->mDrawMap[LLRenderPass::PASS_ALPHA+pass]; // <-- hacky + pass to use PASS_ALPHA_RIGGED on second pass

                for (LLSpatialGroup::drawmap_elem_t::iterator k = draw_info.begin(); k != draw_info.end(); ++k)
                {
                    LLDrawInfo& params = **k;

                    bool rigged = (params.mAvatar != nullptr);
                    gHighlightProgram.bind(rigged);

                    if (rigged)
                    {
                        if (!uploadMatrixPalette(params.mAvatar, params.mSkinInfo, lastAvatar, lastMeshId, skipLastSkin))
                        { // failed to upload matrix palette, skip rendering
                            continue;
                        }
                    }

                    // <FS:Beq> FIRE-32132 et al. Allow rigged mesh transparency highlights to be toggled
                    if (rigged && !sShowDebugAlphaRigged)
                    {
                        // if we don't want to show rigged alpha highlights then skip
                        continue;
                    }
                    else if (rigged && sShowDebugAlphaRigged)
                    {
                        // if we do and this is rigged then use a different colour
                        gGL.diffuseColor4f(1, 0.5, 0, 1);
                    }
                    else // NB dangling else to drop through to "normal behaviour"
                    // </FS:Beq>
                    gGL.diffuseColor4f(1, 0, 0, 1);
                    LLRenderPass::applyModelMatrix(params);
                    params.mVertexBuffer->setBuffer();
                    params.mVertexBuffer->drawRange(LLRender::TRIANGLES, params.mStart, params.mEnd, params.mCount, params.mOffset);
                }
            }
        }
    }

    // make sure static version of highlight shader is bound before returning
    gHighlightProgram.bind();
}

inline bool IsFullbright(LLDrawInfo& params)
{
    return params.mFullbright;
}

inline bool IsMaterial(LLDrawInfo& params)
{
    return params.mMaterial != nullptr;
}

inline bool IsEmissive(LLDrawInfo& params)
{
    return params.mVertexBuffer->hasDataType(LLVertexBuffer::TYPE_EMISSIVE);
}

inline void Draw(LLDrawInfo* draw, U32 mask)
{
    draw->mVertexBuffer->setBuffer();
    LLRenderPass::applyModelMatrix(*draw);
    draw->mVertexBuffer->drawRange(LLRender::TRIANGLES, draw->mStart, draw->mEnd, draw->mCount, draw->mOffset);
}

bool LLDrawPoolAlpha::TexSetup(LLDrawInfo* draw, bool use_material)
{
    bool tex_setup = false;

    if (draw->mGLTFMaterial)
    {
        if (draw->mTextureMatrix)
        {
            tex_setup = true;
            gGL.getTexUnit(0)->activate();
            gGL.matrixMode(LLRender::MM_TEXTURE);
            gGL.loadMatrix((GLfloat*)draw->mTextureMatrix->mMatrix);
            gPipeline.mTextureMatrixOps++;
        }
    }
    else
    {
        if (!LLPipeline::sRenderingHUDs && use_material && current_shader)
        {
            if (draw->mNormalMap)
            {
                current_shader->bindTexture(LLShaderMgr::BUMP_MAP, draw->mNormalMap);
            }

            if (draw->mSpecularMap)
            {
                current_shader->bindTexture(LLShaderMgr::SPECULAR_MAP, draw->mSpecularMap);
            }
        }
        // <FS:Trish> FSRenderAlphaRiggedNoDiscard: the no discard rigged program is the rigged variant's twin
        //else if (current_shader == simple_shader || current_shader == simple_shader->mRiggedVariant)
        else if (current_shader == simple_shader || current_shader == simple_shader->mRiggedVariant ||
                 current_shader == &gFSDeferredSkinnedAlphaNoDiscardProgram)
        // </FS:Trish>
        {
            current_shader->bindTexture(LLShaderMgr::BUMP_MAP, LLViewerFetchedTexture::sFlatNormalImagep);
            current_shader->bindTexture(LLShaderMgr::SPECULAR_MAP, LLViewerFetchedTexture::sWhiteImagep);
        }
        if (draw->mTextureList.size() > 1)
        {
            for (U32 i = 0; i < draw->mTextureList.size(); ++i)
            {
                if (draw->mTextureList[i].notNull())
                {
                    gGL.getTexUnit(i)->bindFast(draw->mTextureList[i]);
                }
            }
        }
        else
        { //not batching textures or batch has only 1 texture -- might need a texture matrix
            if (draw->mTexture.notNull())
            {
                if (use_material)
                {
                    current_shader->bindTexture(LLShaderMgr::DIFFUSE_MAP, draw->mTexture);
                }
                else
                {
                    gGL.getTexUnit(0)->bindFast(draw->mTexture);
                }

                if (draw->mTextureMatrix)
                {
                    tex_setup = true;
                    gGL.getTexUnit(0)->activate();
                    gGL.matrixMode(LLRender::MM_TEXTURE);
                    gGL.loadMatrix((GLfloat*)draw->mTextureMatrix->mMatrix);
                    gPipeline.mTextureMatrixOps++;
                }
            }
            else
            {
                gGL.getTexUnit(0)->unbindFast(LLTexUnit::TT_TEXTURE);
            }
        }
    }

    return tex_setup;
}

void LLDrawPoolAlpha::RestoreTexSetup(bool tex_setup)
{
    if (tex_setup)
    {
        gGL.getTexUnit(0)->activate();
        gGL.matrixMode(LLRender::MM_TEXTURE);
        gGL.loadIdentity();
        gGL.matrixMode(LLRender::MM_MODELVIEW);
    }
}

void LLDrawPoolAlpha::drawEmissive(LLDrawInfo* draw)
{
    LLGLSLShader::sCurBoundShaderPtr->uniform1f(LLShaderMgr::EMISSIVE_BRIGHTNESS, 1.f);
    LLRenderPass::fsApplyAvatarWeather(*draw); // <FS:Trish/> Weather: the glow programs read the slot too
    draw->mVertexBuffer->setBuffer();
    draw->mVertexBuffer->drawRange(LLRender::TRIANGLES, draw->mStart, draw->mEnd, draw->mCount, draw->mOffset);
}


void LLDrawPoolAlpha::renderEmissives(std::vector<LLDrawInfo*>& emissives)
{
    fs_prepare_on_bind(*emissive_shader, false); // <FS:Trish/>
    emissive_shader->bind();
    emissive_shader->uniform1f(LLShaderMgr::EMISSIVE_BRIGHTNESS, 1.f);
    // <FS:Trish> Soft particles: the glow fades with the particle
    if (sFSSoftOn)
    {
        FSSoftParticles::apply(*emissive_shader, sFSSoftGroup, false);
    }
    // </FS:Trish>

    for (LLDrawInfo* draw : emissives)
    {
        bool tex_setup = TexSetup(draw, false);
        drawEmissive(draw);
        RestoreTexSetup(tex_setup);
    }

    // <FS:Trish> Soft particles: the program is the glow pool's too, which draws every glowing face
    // with it next frame and would fade them all against the depth they sit on: it leaves here with
    // no fade (the glow pool clears it too; this keeps the program clean for any other user)
    if (sFSSoftOn && sFSSoftGroup)
    {
        FSSoftParticles::apply(*emissive_shader, false, false);
    }
    // </FS:Trish>
}

void LLDrawPoolAlpha::renderPbrEmissives(std::vector<LLDrawInfo*>& emissives)
{
    fs_prepare_on_bind(*pbr_emissive_shader, false); // <FS:Trish/>
    pbr_emissive_shader->bind();

    std::optional<LLGLDisable> double_sided_cull; // <FS:Trish/>

    for (LLDrawInfo* draw : emissives)
    {
        llassert(draw->mGLTFMaterial);
        // <FS:Trish> Face culling stays off across consecutive double sided draws (fsdrawpoolalpha.cpp)
        //LLGLDisable cull_face(draw->mGLTFMaterial->mDoubleSided ? GL_CULL_FACE : 0);
        fs_double_sided_cull(draw, double_sided_cull);
        // </FS:Trish>
        draw->mGLTFMaterial->bind(draw->mTexture);
        LLRenderPass::fsApplyAvatarWeather(*draw); // <FS:Trish/> Weather: the glow programs read the slot too
        draw->mVertexBuffer->setBuffer();
        draw->mVertexBuffer->drawRange(LLRender::TRIANGLES, draw->mStart, draw->mEnd, draw->mCount, draw->mOffset);
    }
}

void LLDrawPoolAlpha::renderRiggedEmissives(std::vector<LLDrawInfo*>& emissives)
{
    LLGLDepthTest depth(GL_TRUE, GL_FALSE); //disable depth writes since "emissive" is additive so sorting doesn't matter
    LLGLSLShader* shader = emissive_shader->mRiggedVariant;
    fs_prepare_on_bind(*shader, false); // <FS:Trish/>
    shader->bind();
    shader->uniform1f(LLShaderMgr::EMISSIVE_BRIGHTNESS, 1.f);

    const LLVOAvatar* lastAvatar = nullptr;
    U64 lastMeshId = 0;
    bool skipLastSkin = false;

    for (LLDrawInfo* draw : emissives)
    {
        LL_PROFILE_ZONE_NAMED_CATEGORY_DRAWPOOL("Emissives");

        if (uploadMatrixPalette(draw->mAvatar, draw->mSkinInfo, lastAvatar, lastMeshId, skipLastSkin))
        {
            bool tex_setup = TexSetup(draw, false);
            drawEmissive(draw);
            RestoreTexSetup(tex_setup);
        }
    }
}

void LLDrawPoolAlpha::renderRiggedPbrEmissives(std::vector<LLDrawInfo*>& emissives)
{
    LLGLDepthTest depth(GL_TRUE, GL_FALSE); //disable depth writes since "emissive" is additive so sorting doesn't matter
    fs_prepare_on_bind(*pbr_emissive_shader->mRiggedVariant, false); // <FS:Trish/>
    pbr_emissive_shader->bind(true);

    const LLVOAvatar* lastAvatar = nullptr;
    U64 lastMeshId = 0;
    bool skipLastSkin = false;

    std::optional<LLGLDisable> double_sided_cull; // <FS:Trish/>

    for (LLDrawInfo* draw : emissives)
    {
        if (!uploadMatrixPalette(draw->mAvatar, draw->mSkinInfo, lastAvatar, lastMeshId, skipLastSkin))
        { // failed to upload matrix palette, skip rendering
            continue;
        }

        // <FS:Trish> Face culling stays off across consecutive double sided draws
        //LLGLDisable cull_face(draw->mGLTFMaterial->mDoubleSided ? GL_CULL_FACE : 0);
        fs_double_sided_cull(draw, double_sided_cull);
        // </FS:Trish>
        draw->mGLTFMaterial->bind(draw->mTexture);
        LLRenderPass::fsApplyAvatarWeather(*draw); // <FS:Trish/> Weather: the glow programs read the slot too
        draw->mVertexBuffer->setBuffer();
        draw->mVertexBuffer->drawRange(LLRender::TRIANGLES, draw->mStart, draw->mEnd, draw->mCount, draw->mOffset);
    }
}

// <FS:Trish> WBOIT phase
//void LLDrawPoolAlpha::renderAlpha(U32 mask, bool depth_only, bool rigged)
void LLDrawPoolAlpha::renderAlpha(U32 mask, bool depth_only, bool rigged, EWBOITPhase wboit_phase)
// </FS:Trish>
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_DRAWPOOL;
    bool initialized_lighting = false;
    bool light_enabled = true;

    const FSAlphaNeedsGlow needs_glow(mFSWriteDepth); // <FS:Trish/> FSPerfAlphaGlowSkip (fsdrawpoolalpha.cpp)

    const LLVOAvatar* lastAvatar = nullptr;
    U64 lastMeshId = 0;
    const LLGLSLShader* lastAvatarShader = nullptr;
    bool skipLastSkin = false;

    // <FS:Trish> Program switches: a program is fully bound once per pass, the switch back after a group's glow pass
    // waits for the next draw (fsBindProgram, fsdrawpoolalpha.cpp)
    static std::vector<LLGLSLShader*> fs_pass_programs;    // fully bound in this pass (kept between passes, cleared)
    fs_pass_programs.clear();
    LLGLSLShader* fs_glow_return = nullptr;         // the program the glow pass interrupted
    bool fs_glow_rebind = false;
    auto fs_bind_program = [&](LLGLSLShader& shader) { fsBindProgram(shader, fs_pass_programs, fs_glow_return, fs_glow_rebind); };
    // </FS:Trish>

    // <FS:Trish> FSRenderLowResParticles (fslowresparticles.h): the pool's own colour passes skip the particle draws the
    // layer takes (their glow too); its layer and edge passes draw only those
    const bool fs_lrp_only = mFSLowRes == FSLowResParticles::LAYER || mFSLowRes == FSLowResParticles::EDGE;
    const bool fs_lrp_skip = mFSLowRes == FSLowResParticles::SKIP && !depth_only && !rigged;
    // </FS:Trish>

    const auto [fs_no_discard, fs_accumulated_only, fs_gdd, fs_gdd_glow] = fsGDDAlphaPassFlags(depth_only, rigged, wboit_phase, fs_lrp_only, MINIMUM_ALPHA); // <FS:Trish/> FSPerfGPUDrivenAlpha, FSRenderAlphaRiggedNoDiscard (fsdrawpoolalpha.cpp)

    // <FS:Trish> FSRenderCheapAvatarAlpha (fsavataralpha.cpp): whether this pass may light the alpha of distant
    // avatars cheaply. A GPU-driven run is drawn with one bind of its program, so its draws share one lighting:
    // the run's flags go on the program as it binds, and a draw of another lighting starts a new run. With GPU
    // timings on, a rigged pass is the zone "alpha avatars" whole.
    const bool fs_avatar_pass = FSAvatarAlpha::beginPass();
    S32 fs_gdd_run_flags = 0;
    // FSPerfGPUDrivenAlpha in a hybrid OIT hair pass: a run holds split draws only, which the loop draws with the
    // pass's fs_hair_pass; their program (one of the copies, which setHairUniforms leaves at HAIR_OFF) takes it here
    const bool fs_gdd_hair = fs_gdd && mHairPass != HAIR_OFF;
    const fs_gdd_alpha_bind_t fs_gdd_bind = !fs_avatar_pass && !fs_gdd_hair ? fs_gdd_alpha_bind_t(fs_bind_program) :
        fs_gdd_alpha_bind_t([&](LLGLSLShader& shader)
        {
            fs_bind_program(shader);
            if (LLGLSLShader::sCurBoundShaderPtr == &shader)
            {
                if (fs_avatar_pass)
                {
                    FSParticleRender::apply(shader, fs_gdd_run_flags);
                }
                if (fs_gdd_hair)
                {
                    static LLStaticHashedString fs_hair_pass("fs_hair_pass");
                    shader.uniform1i(fs_hair_pass, (S32)mHairPass);
                }
            }
        });
    std::optional<LLFSGPUZone::Scope> fs_rigged_zone;
    if (rigged && LLFSGPUZone::sActive.load(std::memory_order_relaxed))
    {
        fs_rigged_zone.emplace("alpha avatars");
    }
    // </FS:Trish>

    // <FS:Trish> FSRenderVRSRiggedAlpha (fsvrs.cpp): a rigged colour pass of the main view shaded at 2x2, full
    // rate again when this scope ends
    FSVRSRiggedScope fs_vrs_rigged{ rigged && !depth_only && wboit_phase != WBOIT_SPLAT && FSVRS::beginRiggedAlpha() }; // not the VBOIT splat: one atomic per coarse block would under-count
    // </FS:Trish>

    // <FS:Trish> Soft particles: whether this pass can fade them (main view, no rigged or depth only pass)
    sFSSoftOn = FSSoftParticles::enabled();
    const bool fs_soft_pass = sFSSoftOn && !depth_only && !rigged && FSSoftParticles::beginPass();
    sFSSoftGroup = false;
    // </FS:Trish>

    LLCullResult::sg_iterator begin;
    LLCullResult::sg_iterator end;

    if (rigged)
    {
        begin = gPipeline.beginRiggedAlphaGroups();
        end = gPipeline.endRiggedAlphaGroups();
    }
    else
    {
        begin = gPipeline.beginAlphaGroups();
        end = gPipeline.endAlphaGroups();
    }

    LLEnvironment& env = LLEnvironment::instance();
    F32 water_height = env.getWaterHeight();

    bool above_water = getType() == LLDrawPool::POOL_ALPHA_POST_WATER;
    if (LLPipeline::sUnderWaterRender)
    {
        above_water = !above_water;
    }


    for (LLCullResult::sg_iterator i = begin; i != end; ++i)
    {
        LL_PROFILE_ZONE_NAMED_CATEGORY_DRAWPOOL("renderAlpha - group");
        LLSpatialGroup* group = *i;
        llassert(group);
        llassert(group->getSpatialPartition());

        if (group->getSpatialPartition()->mRenderByGroup &&
            !group->isDead())
        {

            LLSpatialBridge* bridge = group->getSpatialPartition()->asBridge();
            const LLVector4a* ext = bridge ? bridge->getSpatialExtents() : group->getExtents();

            if (!LLPipeline::sRenderingHUDs) // ignore above/below water for HUD render
            {
                if (above_water)
                { // reject any spatial groups that have no part above water
                    if (ext[1].getF32ptr()[2] < water_height)
                    {
                        continue;
                    }
                }
                else
                { // reject any spatial groups that he no part below water
                    if (ext[0].getF32ptr()[2] > water_height)
                    {
                        continue;
                    }
                }
            }

            if (fsOutsideDistanceSplit(ext)) { continue; } // <FS:Trish/> FSRenderAlphaHybridOITDistance (fsdrawpoolalpha.cpp)

            static std::vector<LLDrawInfo*> emissives;
            static std::vector<LLDrawInfo*> rigged_emissives;
            static std::vector<LLDrawInfo*> pbr_emissives;
            static std::vector<LLDrawInfo*> pbr_rigged_emissives;

            emissives.resize(0);
            rigged_emissives.resize(0);
            pbr_emissives.resize(0);
            pbr_rigged_emissives.resize(0);

            bool is_particle_or_hud_particle = group->getSpatialPartition()->mPartitionType == LLViewerRegion::PARTITION_PARTICLE
                                                      || group->getSpatialPartition()->mPartitionType == LLViewerRegion::PARTITION_HUD_PARTICLE;

            // <FS:LO> Dont suspend partical processing while particles are hidden, just skip over drawing them
            if(!(gPipeline.sRenderParticles) && (
                                                 group->getSpatialPartition()->mPartitionType == LLViewerRegion::PARTITION_PARTICLE ||
                                                 group->getSpatialPartition()->mPartitionType == LLViewerRegion::PARTITION_HUD_PARTICLE))
            {
                continue;
            }
            // </FS:LO>

            // <FS:Trish> FSRenderLowResParticles: its layer and edge passes draw in-world particles only
            if (fs_lrp_only && group->getSpatialPartition()->mPartitionType != LLViewerRegion::PARTITION_PARTICLE)
            {
                continue;
            }
            // </FS:Trish>

            sFSSoftGroup = fs_soft_pass && group->getSpatialPartition()->mPartitionType == LLViewerRegion::PARTITION_PARTICLE; // <FS:Trish/>

            // <FS:Trish> Particle draws and FSRenderCheapAvatarAlpha: the group's kind, its wearer and its GPU zone (fsdrawpoolalpha.cpp)
            std::optional<LLFSGPUZone::Scope> fs_particle_zone;
            const bool fs_particle_group = fs_begin_particle_group(group, depth_only, fs_particle_zone);
            const LLVOAvatar* fs_group_avatar = nullptr;
            std::optional<LLFSGPUZone::Scope> fs_attachment_zone;
            const bool fs_attachment_group = fs_begin_attachment_group(group, rigged, fs_avatar_pass, fs_group_avatar, fs_attachment_zone);
            // FSRenderCheapAlphaDistance: the flags of a group of in-world alpha (neither an avatar's nor particles),
            // and with the stats on its place in the log of the biggest alpha groups on screen
            const S32 fs_scene_flags = (fs_avatar_pass || FSAvatarAlpha::statsOn()) && !rigged && !fs_attachment_group && !is_particle_or_hud_particle ?
                FSAvatarAlpha::sceneGroup(group, ext, group->mDrawMap[LLRenderPass::PASS_ALPHA], !depth_only && wboit_phase != WBOIT_DEPTH && mHairPass != HAIR_DEPTH) : 0;
            // </FS:Trish>

            bool disable_cull = is_particle_or_hud_particle;
            LLGLDisable cull(disable_cull ? GL_CULL_FACE : 0);

            LLSpatialGroup::drawmap_elem_t& draw_info = rigged ? group->mDrawMap[LLRenderPass::PASS_ALPHA_RIGGED] : group->mDrawMap[LLRenderPass::PASS_ALPHA];

            // <FS:Trish> Face culling stays off across consecutive double sided draws instead of
            // being switched off and back on around each of them. Nothing is drawn between two
            // draws, and culling is back on before the glow pass.
            std::optional<LLGLDisable> double_sided_cull;
            // </FS:Trish>

            bool fs_gdd_group = fs_gdd_begin_group(fs_gdd, is_particle_or_hud_particle, draw_info, lastAvatar, lastAvatarShader); // <FS:Trish/> FSPerfGPUDrivenAlpha (fsdrawpoolalpha.cpp)

            for (LLSpatialGroup::drawmap_elem_t::iterator k = draw_info.begin(); k != draw_info.end(); ++k)
            {
                LLDrawInfo& params = **k;
                if ((bool)params.mAvatar != rigged)
                {
                    continue;
                }

                if (fs_lrp_skip_draw(fs_lrp_skip, fs_lrp_only, fs_particle_group, params)) { continue; } // <FS:Trish/> FSRenderLowResParticles (fsdrawpoolalpha.cpp)

                LL_PROFILE_ZONE_NAMED_CATEGORY_DRAWPOOL("ra - push batch");

                LLRenderPass::applyModelMatrix(params);

                // <FS:Trish> WBOIT: only plain source-over blending can be accumulated. The
                // residual phase draws the rest and queues the glow of the accumulated draws
                // (the model matrix above is what the glow pass below draws them with).
                // Hybrid OIT: its core pass takes the same draws as its accumulation; the rest are
                // drawn sorted by its residual pass
                // FSRenderAlphaCorePrepass: its pass takes the core's draws
                // (fs_accumulated_only; the rule is shared with FSPerfGPUDrivenAlpha's run planning)
                if (fs_accumulated_only)
                {
                    const bool accumulated = fsGDDAlphaAccumulated(params);
                    if (wboit_phase == WBOIT_RESIDUAL && accumulated)
                    {
                        if (!depth_only && getType() != LLDrawPool::POOL_ALPHA_PRE_WATER &&
                            params.mVertexBuffer->hasDataType(LLVertexBuffer::TYPE_EMISSIVE) &&
                            needs_glow(params))
                        {
                            if (params.mAvatar != nullptr)
                            {
                                (params.mGLTFMaterial.isNull() ? rigged_emissives : pbr_rigged_emissives).push_back(&params);
                            }
                            else
                            {
                                (params.mGLTFMaterial.isNull() ? emissives : pbr_emissives).push_back(&params);
                            }
                        }
                        continue;
                    }
                    if (wboit_phase != WBOIT_RESIDUAL && !accumulated)
                    {
                        continue;
                    }
                }
                // </FS:Trish>

                // <FS:Trish> FSPerfGPUDrivenAlpha: a draw of a run joins it. What the code below does for it
                // besides drawing: culling back on (it is never double sided), the lighting state it tracks, and
                // its glow, drawn with the group's as before (where it queues a split draw's, fs_gdd_glow). In a
                // hair pass the run's draws are all split ones (fsGDDAlphaBeginPass), so the pass's fs_hair_pass
                // is theirs. Any other draw first draws the pending run.
                if (fs_gdd_group)
                {
                    const S32 fs_command = fsGDDAlphaCommand((size_t)(k - draw_info.begin()));
                    if (fs_command >= 0)
                    {
                        double_sided_cull.reset();
                        initialized_lighting = true;
                        light_enabled = !params.mFullbright;
                        // FSRenderCheapAvatarAlpha: the pending run is drawn first when this draw is lit otherwise
                        // (FSRenderCheapAlphaDistance: an in-world group's draws carry the group's flags)
                        {
                            const LLVOAvatar* fs_avatar = params.mAvatar.notNull() ? params.mAvatar.get() : fs_group_avatar;
                            const S32 fs_avatar_flags = !fs_avatar_pass ? 0 : fs_avatar ? FSAvatarAlpha::flags(fs_avatar) : fs_scene_flags;
                            if (fs_avatar_flags != fs_gdd_run_flags)
                            {
                                fsGDDAlphaFlush(fs_gdd_bind);
                                fs_gdd_run_flags = fs_avatar_flags;
                            }
                            if (!depth_only) // as the stock draw below notes it
                            {
                                FSAvatarAlpha::noteDraw(fs_avatar, fs_avatar_flags);
                            }
                        }
                        fsGDDAlphaQueue(fs_command, fs_gdd_bind);
                        if (fs_gdd_glow && getType() != LLDrawPool::POOL_ALPHA_PRE_WATER &&
                            params.mVertexBuffer->hasDataType(LLVertexBuffer::TYPE_EMISSIVE) && needs_glow(params))
                        {
                            (params.mAvatar != nullptr ? rigged_emissives : emissives).push_back(&params);
                        }
                        continue;
                    }
                    fsGDDAlphaFlush(fs_gdd_bind);
                }
                // </FS:Trish>

                LLMaterial* mat = NULL;
                LLGLTFMaterial *gltf_mat = params.mGLTFMaterial;

                // <FS:Trish> Kept across draws, see double_sided_cull
                //LLGLDisable cull_face(gltf_mat && gltf_mat->mDoubleSided ? GL_CULL_FACE : 0);
                const bool double_sided = gltf_mat && gltf_mat->mDoubleSided;
                if (double_sided != double_sided_cull.has_value())
                {
                    if (double_sided)
                    {
                        double_sided_cull.emplace(GL_CULL_FACE);
                    }
                    else
                    {
                        double_sided_cull.reset();
                    }
                }
                // </FS:Trish>

                if (gltf_mat && gltf_mat->mAlphaMode == LLGLTFMaterial::ALPHA_MODE_BLEND)
                {
                    target_shader = pbr_shader;
                    if (params.mAvatar != nullptr)
                    {
                        target_shader = target_shader->mRiggedVariant;
                    }

                    if (fsNoSplatProgram(wboit_phase, target_shader)) { continue; } // <FS:Trish/> FSRenderAlphaVBOIT: the program's splat copy (fsdrawpoolalpha.cpp)

                    // shader must be bound before LLGLTFMaterial::bind
                    if (current_shader != target_shader)
                    {
                        // <FS:Trish>
                        //gPipeline.bindDeferredShaderFast(*target_shader);
                        fs_bind_program(*target_shader); // <FS:Trish/>
                        // </FS:Trish>
                    }

                    params.mGLTFMaterial->bind(params.mTexture);
                }
                else
                {
                    // <FS:Trish> Second Life viewer PR #6868 (secondlife/viewer#5237, legacy hair black on impostors): impostors need unlit colour (they're lit later), so they skip
                    // the lit material shaders
                    //mat = LLPipeline::sRenderingHUDs ? nullptr : params.mMaterial;
                    mat = (LLPipeline::sRenderingHUDs || LLPipeline::sImpostorRender) ? nullptr : params.mMaterial;
                    // </FS:Trish>

                    if (params.mFullbright)
                    {
                        // Turn off lighting if it hasn't already been so.
                        if (light_enabled || !initialized_lighting)
                        {
                            initialized_lighting = true;
                            target_shader = fullbright_shader;

                            light_enabled = false;
                        }
                    }
                    // Turn on lighting if it isn't already.
                    else if (!light_enabled || !initialized_lighting)
                    {
                        initialized_lighting = true;
                        target_shader = simple_shader;
                        light_enabled = true;
                    }

                    if (LLPipeline::sRenderingHUDs)
                    {
                        target_shader = fullbright_shader;
                    }
                    else if (mat)
                    {
                        U32 mask = params.mShaderMask;

                        llassert(mask < LLMaterial::SHADER_COUNT);
                        target_shader = &(gDeferredMaterialProgram[mask]);
                    }
                    else if (!params.mFullbright)
                    {
                        target_shader = simple_shader;
                    }
                    else
                    {
                        target_shader = fullbright_shader;
                    }

                    if (params.mAvatar != nullptr)
                    {
                        llassert(target_shader->mRiggedVariant != nullptr);
                        // <FS:Trish> FSRenderAlphaRiggedNoDiscard: the legacy alpha program's rigged variant without the
                        // alpha test, where the draw could never fail it
                        //target_shader = target_shader->mRiggedVariant;
                        if (fs_no_discard && target_shader == simple_shader && FSAvatarAlpha::noDiscardDraw(params))
                        {
                            target_shader = &gFSDeferredSkinnedAlphaNoDiscardProgram;
                        }
                        else
                        {
                            target_shader = target_shader->mRiggedVariant;
                        }
                        // </FS:Trish>
                    }

                    if (fsNoSplatProgram(wboit_phase, target_shader)) { continue; } // <FS:Trish/> FSRenderAlphaVBOIT: the program's splat copy (as above)

                    if (current_shader != target_shader)
                    {// If we need shaders, and we're not ALREADY using the proper shader, then bind it
                    // (this way we won't rebind shaders unnecessarily).
                        // <FS:Trish>
                        //gPipeline.bindDeferredShaderFast(*target_shader);
                        fs_bind_program(*target_shader); // <FS:Trish/>
                        // </FS:Trish>

                        if (params.mFullbright)
                        { // make sure the bind the exposure map for fullbright shaders so they can cancel out exposure
                            LLGLSLShader::sFSLazyTextureEnable = true; // <FS:Trish/> the bind below activates the unit if it binds
                            S32 channel = target_shader->enableTexture(LLShaderMgr::EXPOSURE_MAP);
                            LLGLSLShader::sFSLazyTextureEnable = false; // <FS:Trish/>
                            if (channel > -1)
                            {
                                gGL.getTexUnit(channel)->bind(&gPipeline.mExposureMap);
                            }
                        }
                    }

                    LLVector4 spec_color(1, 1, 1, 1);
                    F32 env_intensity = 0.0f;
                    F32 brightness = 1.0f;

                    // We have a material.  Supply the appropriate data here.
                    if (mat)
                    {
                        spec_color = params.mSpecColor;
                        env_intensity = params.mEnvIntensity;
                        brightness = params.mFullbright ? 1.f : 0.f;
                    }

                    if (current_shader)
                    {
                        current_shader->uniform4f(LLShaderMgr::SPECULAR_COLOR, spec_color.mV[VRED], spec_color.mV[VGREEN], spec_color.mV[VBLUE], spec_color.mV[VALPHA]);
                        current_shader->uniform1f(LLShaderMgr::ENVIRONMENT_INTENSITY, env_intensity);
                        current_shader->uniform1f(LLShaderMgr::EMISSIVE_BRIGHTNESS, brightness);
                    }
                }

                bool hair_split = false; // <FS:Trish/> two-pass rigged alpha: whether the draw is split (fsHairSplit)
                if (fsHairSplit(params, hair_split)) { continue; } // <FS:Trish/> core, fringe and depth of the split draws only (fsdrawpoolalpha.cpp)

                if (params.mAvatar && !uploadMatrixPalette(params.mAvatar, params.mSkinInfo, lastAvatar, lastMeshId, lastAvatarShader, skipLastSkin))
                {
                    continue;
                }

                bool tex_setup = TexSetup(&params, (mat != nullptr));

                {
                    // <FS:Trish> WBOIT accumulation keeps its additive blend for every draw (fsdrawpoolalpha.cpp)
                    //gGL.blendFunc((LLRender::eBlendFactor) params.mBlendFuncSrc, (LLRender::eBlendFactor) params.mBlendFuncDst, mAlphaSFactor, mAlphaDFactor);
                    fsDrawBlendFunc(params, wboit_phase);
                    // </FS:Trish>

                    bool reset_minimum_alpha = false;
                    if (!LLPipeline::sImpostorRender &&
                        params.mBlendFuncDst != LLRender::BF_SOURCE_ALPHA &&
                        params.mBlendFuncSrc != LLRender::BF_SOURCE_ALPHA)
                    { // this draw call has a custom blend function that may require rendering of "invisible" fragments
                        current_shader->setMinimumAlpha(0.f);
                        reset_minimum_alpha = true;
                    }

                    // <FS:Trish> Fade-in: applyModelMatrix set it before this batch's program was bound
                    LLRenderPass::fsApplyFadeIn(params);
                    // </FS:Trish>
                    // <FS:Trish> Weather: so did the avatar's slot. The batch's own wearer, not fs_avatar: that one
                    // also names a HUD's wearer, and a worn prim's only while FSRenderCheapAvatarAlpha is on.
                    LLRenderPass::fsApplyAvatarWeather(params);
                    // </FS:Trish>

                    // <FS:Trish> Soft particles: additive draws (source factor one) fade their colour too
                    if (sFSSoftOn)
                    {
                        FSSoftParticles::apply(*current_shader, sFSSoftGroup, params.mBlendFuncSrc == LLRender::BF_ONE);
                    }
                    // </FS:Trish>

                    // <FS:Trish> Particle draws: the early-out only where a discarded fragment changes
                    // nothing, source alpha blending in a colour pass that writes no depth
                    // FSRenderCheapAvatarAlpha: the draws of avatars carry their avatar's flags, every other
                    // draw 0 (so does every draw while it is off). FSRenderCheapAlphaDistance: an in-world
                    // group's draws carry the group's flags.
                    {
                        const LLVOAvatar* fs_avatar = params.mAvatar.notNull() ? params.mAvatar.get() : fs_group_avatar;
                        const S32 fs_avatar_flags = !fs_avatar_pass ? 0 : fs_avatar ? FSAvatarAlpha::flags(fs_avatar) : fs_scene_flags;
                        const S32 fs_particle_flags = fs_particle_group ?
                            FSParticleRender::flags(params.mBlendFuncSrc == LLRender::BF_SOURCE_ALPHA && !depth_only && !mFSWriteDepth) : fs_avatar_flags;
                        FSParticleRender::apply(*current_shader, fs_particle_flags);
                        if (fs_particle_group)
                        {
                            FSParticleRender::noteDraw(fs_particle_flags, params.mCount);
                        }
                        else if (!depth_only)
                        {
                            FSAvatarAlpha::noteDraw(fs_avatar, fs_avatar_flags);
                        }
                    }
                    // </FS:Trish>

                    params.mVertexBuffer->setBuffer();
                    params.mVertexBuffer->drawRange(LLRender::TRIANGLES, params.mStart, params.mEnd, params.mCount, params.mOffset);
                    stop_glerror();

                    if (reset_minimum_alpha)
                    {
                        current_shader->setMinimumAlpha(MINIMUM_ALPHA);
                    }
                }

                // If this alpha mesh has glow, then draw it a second time to add the destination-alpha (=glow).  Interleaving these state-changing calls is expensive, but glow must be drawn Z-sorted with alpha.
                // <FS:Trish> WBOIT: no glow while accumulating, the residual phase adds it
                //if (getType() != LLDrawPool::POOL_ALPHA_PRE_WATER &&
                if (wboit_phase != WBOIT_ACCUMULATE && wboit_phase != WBOIT_SPLAT && getType() != LLDrawPool::POOL_ALPHA_PRE_WATER &&
                // </FS:Trish>
                    // <FS:Trish> Two-pass rigged alpha: a split draw's glow goes with its fringe pass
                    (mHairPass == HAIR_OFF || hair_split == (mHairPass == HAIR_FRINGE)) &&
                    !(mFSHybridOIT && mHairPass == HAIR_CORE) && // the hybrid's residual pass queues it
                    // </FS:Trish>
                    // <FS:Trish> FSPerfAlphaGlowSkip
                    //params.mVertexBuffer->hasDataType(LLVertexBuffer::TYPE_EMISSIVE))
                    params.mVertexBuffer->hasDataType(LLVertexBuffer::TYPE_EMISSIVE) && needs_glow(params))
                    // </FS:Trish>
                {
                    if (params.mAvatar != nullptr)
                    {
                        if (params.mGLTFMaterial.isNull())
                        {
                            rigged_emissives.push_back(&params);
                        }
                        else
                        {
                            pbr_rigged_emissives.push_back(&params);
                        }
                    }
                    else
                    {
                        if (params.mGLTFMaterial.isNull())
                        {
                            emissives.push_back(&params);
                        }
                        else
                        {
                            pbr_emissives.push_back(&params);
                        }
                    }
                }

                if (tex_setup)
                {
                    gGL.getTexUnit(0)->activate();
                    gGL.matrixMode(LLRender::MM_TEXTURE);
                    gGL.loadIdentity();
                    gGL.matrixMode(LLRender::MM_MODELVIEW);
                }
            }

            // <FS:Trish> FSPerfGPUDrivenAlpha: the group's last run, before the glow pass
            if (fs_gdd_group)
            {
                fsGDDAlphaFlush(fs_gdd_bind);
            }
            // </FS:Trish>

            double_sided_cull.reset(); // <FS:Trish/> culling back on for the glow pass

            // render emissive faces into alpha channel for bloom effects
            // <FS:Trish> WBOIT: not into the accumulation targets
            // FSRenderAlphaVBOIT: nor the splat's
            //if (!depth_only)
            if (!depth_only && wboit_phase != WBOIT_ACCUMULATE && wboit_phase != WBOIT_SPLAT)
            // </FS:Trish>
            {
                gPipeline.enableLightsDynamic();

                // <FS:Trish> Without glow draws in this group, switching to the glow blend and
                // back is two blend calls for nothing: every draw sets its own blend, and the
                // scene blend is set again after the loop
                // Not in a reflection probe face: glow goes to the alpha channel only, and the probe's cube maps have
                // no alpha (R11G11B10 or RGB8)
                //if (!emissives.empty() || !pbr_emissives.empty() || !rigged_emissives.empty() || !pbr_rigged_emissives.empty())
                if (!gCubeSnapshot &&
                    (!emissives.empty() || !pbr_emissives.empty() || !rigged_emissives.empty() || !pbr_rigged_emissives.empty()))
                {
                // </FS:Trish>
                // install glow-accumulating blend mode
                // don't touch color, add to alpha (glow)
                gGL.blendFunc(LLRender::BF_ZERO, LLRender::BF_ONE, LLRender::BF_ONE, LLRender::BF_ONE);

                // <FS:Trish> FSRenderLowResParticles: the layer's glow goes into its own attachment (its colour
                // attachment's alpha is the transmittance)
                const bool fs_lrp_glow = mFSLowRes == FSLowResParticles::LAYER;
                if (fs_lrp_glow)
                {
                    FSLowResParticles::glowTarget(true);
                }
                // </FS:Trish>

                bool rebind = false;
                LLGLSLShader* lastShader = current_shader;
                if (!emissives.empty())
                {
                    light_enabled = true;
                    renderEmissives(emissives);
                    rebind = true;
                }

                if (!pbr_emissives.empty())
                {
                    light_enabled = true;
                    renderPbrEmissives(pbr_emissives);
                    rebind = true;
                }

                if (!rigged_emissives.empty())
                {
                    light_enabled = true;
                    renderRiggedEmissives(rigged_emissives);
                    rebind = true;
                }

                if (!pbr_rigged_emissives.empty())
                {
                    light_enabled = true;
                    renderRiggedPbrEmissives(pbr_rigged_emissives);
                    rebind = true;
                }

                // restore our alpha blend mode
                gGL.blendFunc(mColorSFactor, mColorDFactor, mAlphaSFactor, mAlphaDFactor);

                // <FS:Trish> FSRenderLowResParticles: back to the colour attachment
                if (fs_lrp_glow)
                {
                    FSLowResParticles::glowTarget(false);
                }
                // </FS:Trish>

                // <FS:Trish> At the next draw, if it wants this program (fs_bind_program, fsdrawpoolalpha.cpp)
                //if (lastShader && rebind)
                //{
                //    lastShader->bind();
                //}
                if (lastShader && rebind)
                {
                    fs_defer_glow_rebind(lastShader, emissives, fs_glow_return, fs_glow_rebind);
                }
                // </FS:Trish>
                } // <FS:Trish/>
            }
        }
    }

    fs_end_alpha_pass(fs_gdd); // <FS:Trish/> FSPerfGPUDrivenAlpha, FSRenderCheapAvatarAlpha

    // <FS:Trish> The pass ends with the program the stock loop would leave bound
    if (fs_glow_return)
    {
        fs_glow_return->bind();
        fs_glow_return = nullptr;
    }
    // </FS:Trish>

    gGL.setSceneBlendType(LLRender::BT_ALPHA);

    LLVertexBuffer::unbind();

    if (!light_enabled)
    {
        gPipeline.enableLightsDynamic();
    }
}
