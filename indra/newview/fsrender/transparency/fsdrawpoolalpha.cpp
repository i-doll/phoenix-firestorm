/**
 * @file fsdrawpoolalpha.cpp
 * @brief LLDrawPoolAlpha's Firestorm passes (order independent transparency, two-pass rigged alpha, low
 * resolution particles) and the lazy preparation of its programs, kept out of lldrawpoolalpha.cpp.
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

#include "llviewerprecompiledheaders.h"

#include "fsrender/transparency/fsdrawpoolalpha.h"

#include "lldrawpoolalpha.h"

#include "llglheaders.h"
#include "llviewercontrol.h"
#include "llfasttimer.h"
#include "llrender.h"
#include "llglstates.h"

#include "lldrawable.h"
#include "llface.h"
#include "llfetchedgltfmaterial.h"
#include "llviewercamera.h"
#include "pipeline.h"
#include "llviewershadermgr.h"
#include "llviewerregion.h"
#include "lldrawpoolwater.h"
#include "llspatialpartition.h"
#include "gltfscenemanager.h"

#include "llenvironment.h"
#include "fsrender/gpudriven/fsgpudrivenalpha.h" // FSPerfGPUDrivenAlpha
#include "fsrender/gbuffer/fstagdepth.h" // FSNameTagIgnoreAlpha: opaque alpha cores hide name tags
#include "fsrender/transparency/fsvboit.h" // FSRenderAlphaVBOIT
#include "fsrender/transparency/fslowresparticles.h" // FSRenderLowResParticles
#include "fsreversez.h" // FSRenderAlphaCorePrepass: its depth offset
#include "fsrender/post/fstaa.h" // FSRenderTAA: "Highlight Transparent" after the resolve
#include "fsrender/gbuffer/fsvrs.h" // FSRenderVRSRiggedAlpha
#include "fsrender/transparency/fsavataralpha.h" // FSRenderCheapAvatarAlpha
#include "fsrender/transparency/fsparticlerender.h" // particle draws
#include "idvolumetricclouds.h" // <ID:VolumetricClouds/>

#include <algorithm> // std::find
#include <vector>

extern bool gCubeSnapshot;

// Lazy preparation. A pass used to prepare every program it might bind, about 86 of them
// (each a program switch, a handful of uniforms, and for most a full bind at its first use after),
// though it binds only a few. Now renderPostDeferred marks them with the pass number, and each is
// prepared exactly as before (prepare_alpha_shader, same water sign) at its first bind in the pass,
// right before that bind, so it draws with the same uniforms and takes the same full first bind.
// Programs the pass doesn't bind keep the uniforms they have. Of these programs, only the PBR alpha
// one is read with them elsewhere (the material preview, llgltfmaterialpreviewmgr.cpp), so it is still
// prepared up front.
U32 sFSPrepPass = 0;         // the pass in progress, 0 outside one
U32 sFSPrepPassCounter = 0;
F32 sFSPrepWaterSign = 1.f;

void fs_mark_for_prepare(LLGLSLShader* shader)
{
    shader->mFSAlphaPrepPass = sFSPrepPass;
    if (shader->mRiggedVariant && shader->mRiggedVariant != shader)
    {
        shader->mRiggedVariant->mFSAlphaPrepPass = sFSPrepPass;
    }
}

// deferredEnvironment as the stock preparation of this program had it: false for the glow programs only
void fs_prepare_on_bind(LLGLSLShader& shader, bool deferredEnvironment)
{
    if (sFSPrepPass != 0 && shader.mFSAlphaPrepPass == sFSPrepPass)
    {
        shader.mFSAlphaPrepPass = 0;
        prepare_alpha_shader(&shader, deferredEnvironment, sFSPrepWaterSign, false);
    }
}

// FSPerfGPUDrivenAlpha: its copies of the alpha programs renderPostDeferred marks, prepared the same way
void fs_mark_gdd_alpha_programs_for_prepare()
{
    static std::vector<LLGLSLShader*> fs_gdd_programs;
    fs_gdd_programs.clear();
    fsGDDAlphaPrograms(fs_gdd_programs);
    // FSRenderAlphaVBOIT: the splat programs and FSPerfGPUDrivenAlpha's copies of them, the same way
    fsGDDAlphaSplatPrograms(fs_gdd_programs);
    FSVBOIT::splatPrograms(fs_gdd_programs);
    for (LLGLSLShader* shader : fs_gdd_programs)
    {
        fs_mark_for_prepare(shader);
    }
}

// Whether renderAlpha would draw any group of this pass: the same rejection test it applies
// (outside HUDs) to the alpha and rigged alpha groups, before anything else about the group
bool fs_alpha_groups_on_side(bool above_water)
{
    const F32 water_height = LLEnvironment::instance().getWaterHeight();
    for (int pass = 0; pass < 2; ++pass)
    {
        LLCullResult::sg_iterator begin = pass == 0 ? gPipeline.beginAlphaGroups() : gPipeline.beginRiggedAlphaGroups();
        LLCullResult::sg_iterator end = pass == 0 ? gPipeline.endAlphaGroups() : gPipeline.endRiggedAlphaGroups();
        for (LLCullResult::sg_iterator i = begin; i != end; ++i)
        {
            LLSpatialGroup* group = *i;
            if (!group->getSpatialPartition()->mRenderByGroup || group->isDead())
            {
                continue;
            }
            LLSpatialBridge* bridge = group->getSpatialPartition()->asBridge();
            const LLVector4a* ext = bridge ? bridge->getSpatialExtents() : group->getExtents();
            if (above_water ? !(ext[1].getF32ptr()[2] < water_height) : !(ext[0].getF32ptr()[2] > water_height))
            {
                return true;
            }
        }
    }
    return false;
}

// FSRenderAlphaGlassScattering: renderHybridOIT moves glass-like fragments from its core pass to its fringe
static bool sFSGlassSplit = false;

// Weighted blended order-independent transparency: the non-rigged alpha shaders are
// built with FS_WBOIT while FSRenderAlphaWBOIT is on. fs_wboit picks their output: 0 the stock
// colour, 1 the weighted accumulation terms. Rigged variants are switched only by the hybrid OIT, which accumulates
// the rigged fringe too.
// FSRenderAlphaVBOIT: 3 the accumulation weighed by the transmittance (FSVBOIT::EOutput), with the
// pass's uniforms; FSPerfGPUDrivenAlpha's copies of the programs too, as they may draw those passes. 2, the
// extinction splat, sets up the splat programs (FSVBOIT::splatProgram) and their copies instead: only they hold
// the splat's image atomics, and renderAlpha draws the splat with them.
//void LLDrawPoolAlpha::setWBOITOutput(bool enable)
void LLDrawPoolAlpha::setWBOITOutput(S32 output)
{
    static LLStaticHashedString fs_wboit("fs_wboit");
    const bool vboit = output == FSVBOIT::OUTPUT_SPLAT || output == FSVBOIT::OUTPUT_VBOIT;

    // kept between calls (cleared, not freed): these run several times per alpha pass
    static std::vector<LLGLSLShader*> shaders;
    shaders.assign({ simple_shader, fullbright_shader, pbr_shader });
    for (U32 i = 0; i < LLMaterial::SHADER_COUNT; ++i)
    {
        if ((i & 0x3) == LLMaterial::DIFFUSE_ALPHA_MODE_BLEND)
        {
            shaders.push_back(&gDeferredMaterialProgram[i]);
        }
    }
    // FSRenderAlphaVBOIT: the splat draws with the splat programs (FSVBOIT::splatProgram), which take
    // its uniforms instead; the programs above keep the output they have (stock, set after the last accumulation)
    const bool splat = output == FSVBOIT::OUTPUT_SPLAT;
    auto fs_target = [splat](LLGLSLShader* shader) { return splat ? FSVBOIT::splatProgram(shader) : shader; };

    // FSRenderAlphaVBOIT: FSPerfGPUDrivenAlpha's copies, of the splat programs for the splat (the rigged ones
    // only in the hybrid OIT, whose fringe they may draw, as the stock rigged variants above)
    static std::vector<LLGLSLShader*> gdd;
    gdd.clear();
    if (splat)
    {
        fsGDDAlphaSplatPrograms(gdd);
    }
    else
    {
        fsGDDAlphaPrograms(gdd);
    }

    for (LLGLSLShader* stock : shaders)
    {
        // FSRenderAlphaVBOIT: or its splat program
        LLGLSLShader* shader = fs_target(stock);
        if (shader && shader->isComplete())
        {
            // FSRenderAlphaVBOIT: a splat program isn't in the shader list LLEnvironment marks dirty every
            // frame; the bind takes the environment uniforms (the mirror clip among them) as its program's would
            if (splat)
            {
                shader->mUniformsDirty = true;
            }
            // set at the program's next bind, not by binding it now (LLGLSLShader::fsDeferUniform1i)
            //shader->bind();
            // FSRenderAlphaVBOIT
            //shader->uniform1i(fs_wboit, enable ? 1 : 0);
            shader->fsDeferUniform1i(fs_wboit, output);
            if (vboit)
            {
                FSVBOIT::deferUniforms(*shader);
            }
        }
        // the hybrid OIT accumulates the rigged fringe too
        // FSRenderAlphaVBOIT: or its splat program
        //LLGLSLShader* rigged = shader && mFSHybridOIT ? shader->mRiggedVariant : nullptr;
        LLGLSLShader* rigged = stock && mFSHybridOIT && stock->mRiggedVariant != stock ? fs_target(stock->mRiggedVariant) : nullptr;
        if (rigged && rigged != shader && rigged->isComplete())
        {
            rigged->mUniformsDirty = rigged->mUniformsDirty || splat; // FSRenderAlphaVBOIT, as above
            //rigged->bind();
            // FSRenderAlphaVBOIT
            //rigged->uniform1i(fs_wboit, enable ? 1 : 0);
            rigged->fsDeferUniform1i(fs_wboit, output);
            if (vboit)
            {
                FSVBOIT::deferUniforms(*rigged);
            }
        }
    }

    // FSRenderAlphaVBOIT: the multi-draw copies, non-rigged, and rigged in the hybrid OIT
    for (LLGLSLShader* shader : gdd)
    {
        if (shader && (!shader->mFeatures.mFSGDDSkinning || mFSHybridOIT) && shader->isComplete())
        {
            shader->fsDeferUniform1i(fs_wboit, output);
            if (vboit)
            {
                FSVBOIT::deferUniforms(*shader);
            }
        }
    }

    LLGLSLShader::unbind(); // so a program bound before this takes the new values at its next bind
}

// FSRenderAlphaVBOIT (fsvboit.cpp): the splat and its integration ahead of the WBOIT accumulation, which
// then weighs each fragment by the transmittance in front of it. Without it (setting off, no OpenGL 4.3, not
// allocated), plain WBOIT. The splat binds its own low resolution target, so it goes before the WBOIT targets.
bool LLDrawPoolAlpha::renderOITAccumulation(bool with_rigged)
{
    const bool vboit = FSVBOIT::beginSplat(with_rigged);
    if (vboit)
    {
        LL_PROFILE_GPU_ZONE("vboit splat");
        setWBOITOutput(FSVBOIT::OUTPUT_SPLAT);
        if (with_rigged)
        {
            forwardRender(true, WBOIT_SPLAT);
        }
        forwardRender(false, WBOIT_SPLAT);
        FSVBOIT::endSplat();
    }

    // FSRenderAlphaGlassScattering: the scene copy and the glass composite only for a pool with glass-like draws (the
    // hybrid OIT decided it for its split already)
    const bool glass_draws = mFSHybridOIT ? sFSGlassSplit : fsPoolHasGlass();
    if (!gPipeline.beginWBOIT(glass_draws))
    {
        if (vboit)
        {
            setWBOITOutput(FSVBOIT::OUTPUT_STOCK);
            FSVBOIT::endAccumulation();
        }
        return false;
    }
    setWBOITOutput(vboit ? FSVBOIT::OUTPUT_VBOIT : FSVBOIT::OUTPUT_WBOIT);
    // FSRenderAlphaGlassScattering: the glass terms while beginWBOIT has the scene copy for them
    const bool glass = gPipeline.mFSGlassActive;
    if (glass)
    {
        setGlassUniforms((sFSGlassSplit ? FS_GLASS_SPLIT : FS_GLASS_OFF) | FS_GLASS_WRITE);
    }
    if (with_rigged)
    {
        // The rigged programs are never glass (HAS_SKIN): their zeros for the glass attachment blend to exactly what
        // was there, yet every hair layer paid a third blended RGBA16F write for them. Left out of their pass (draw
        // buffers are the framebuffer's: a target bound and flushed inside puts all three back, which is harmless).
        const bool fs_two_buffers = glass && LLRenderTarget::getCurrentBoundTarget() == &gPipeline.mWBOITTarget;
        if (fs_two_buffers)
        {
            static const GLenum two_buffers[] = { GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1 };
            glDrawBuffers(2, two_buffers);
        }
        forwardRender(true, WBOIT_ACCUMULATE);
        if (fs_two_buffers && LLRenderTarget::getCurrentBoundTarget() == &gPipeline.mWBOITTarget)
        {
            static const GLenum three_buffers[] = { GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1, GL_COLOR_ATTACHMENT2 };
            glDrawBuffers(3, three_buffers);
        }
    }
    forwardRender(false, WBOIT_ACCUMULATE);
    if (glass)
    {
        setGlassUniforms(sFSGlassSplit ? FS_GLASS_SPLIT : FS_GLASS_OFF);
    }
    setWBOITOutput(FSVBOIT::OUTPUT_STOCK);
    FSVBOIT::endAccumulation();
    gPipeline.endWBOIT();
    return true;
}

// FSRenderAlphaGlassScattering: fs_glass (EGlassMode bits) and the uniforms of the glass terms on every program the
// accumulation, the hybrid's core and fringe passes and their splat may draw with: the non-rigged alpha programs,
// their splat programs and FSPerfGPUDrivenAlpha's copies of both. The rigged variants are never glass (HAS_SKIN).
void LLDrawPoolAlpha::setGlassUniforms(S32 mode)
{
    static LLStaticHashedString fs_glass("fs_glass");
    static LLStaticHashedString fs_glass_params("fs_glass_params");
    static LLStaticHashedString fs_glass_zproj("fs_glass_zproj");
    static LLStaticHashedString fs_glass_scene_depth("fs_glass_scene_depth");

    // kept between calls (cleared, not freed): these run several times per alpha pass
    static std::vector<LLGLSLShader*> shaders;
    shaders.assign({ simple_shader, fullbright_shader, pbr_shader });
    for (U32 i = 0; i < LLMaterial::SHADER_COUNT; ++i)
    {
        if ((i & 0x3) == LLMaterial::DIFFUSE_ALPHA_MODE_BLEND)
        {
            shaders.push_back(&gDeferredMaterialProgram[i]);
        }
    }
    static std::vector<LLGLSLShader*> programs;
    programs.clear();
    for (LLGLSLShader* shader : shaders)
    {
        programs.push_back(shader);
        programs.push_back(FSVBOIT::splatProgram(shader));
    }
    fsGDDAlphaPrograms(programs);
    fsGDDAlphaSplatPrograms(programs);

    const F32* params = gPipeline.mFSGlassParams;
    const F32* zproj = gPipeline.mFSGlassZProj;
    for (LLGLSLShader* shader : programs)
    {
        if (shader && shader->isComplete() && shader->getUniformLocation(fs_glass) >= 0)
        {
            // at the program's next bind (LLGLSLShader::fsDeferUniform1i)
            shader->fsDeferUniform1i(fs_glass, mode);
            if (mode & FS_GLASS_WRITE)
            {
                shader->fsDeferUniform4f(fs_glass_params, params[0], params[1], params[2], params[3]);
                shader->fsDeferUniform2f(fs_glass_zproj, zproj[0], zproj[1]);
                // the layout binding's unit, for programs below GLSL 4.20
                shader->fsDeferUniform1i(fs_glass_scene_depth, (GLint)LLPipeline::FS_GLASS_DEPTH_UNIT);
            }
        }
    }
    LLGLSLShader::unbind(); // so a program bound before this takes the new values at its next bind
}

// FSRenderAlphaGlassScattering: the draws the accumulation takes (renderAlpha's non-rigged groups on this pool's side
// of the water, particles left out, plain source-over blending), checked against the shaders' rule for glass-like:
//  - PBR blend (pbralphaF): perceptual roughness below 0.85 and metallic below 0.5. Both are the factor times the
//    ORM texture (white without one), so with a texture any factor may come out lower;
//  - legacy blended material (class3 materialF): environment intensity (times the specular map's alpha, at most
//    1) above 0.02, or glossiness above 0.35 (specular AA only lowers it). The uniforms the draw gets are these;
//  - everything else (no material, fullbright, rigged, particles) never.
// The GPU-driven alpha multi-draws (FSPerfGPUDrivenAlpha) take their records from the same draw infos.
// Only draws this pool will draw on screen count, since the answer costs a full screen copy with mips: inside the
// hybrid OIT the near groups only (the far ones were drawn sorted already, without the copy), and for a region cell
// a face that could be glass in the view (fs_glass_face_in_view).

// Whether a face of this region cell that could be one of its glass-like draws is in the view. The cell was culled as
// a whole and can span much of a region while its only glass is one small window out of sight. The draws don't name
// their faces (alpha batches are distance sorted, which clears LLFace::mDrawInfo), so every face with a material of
// its own counts, by its extents: every glass-like draw has one (GLTF or legacy), so a glass face in the view is
// always found. A cell's drawables are static, their face extents in agent space like the camera. A face without
// usable extents counts as in the view.
static bool fs_glass_face_in_view(LLSpatialGroup* group, LLCamera& camera)
{
    for (LLSpatialGroup::element_iter it = group->getDataBegin(); it != group->getDataEnd(); ++it)
    {
        LLDrawable* drawable = (LLDrawable*)(*it)->getDrawable();
        if (!drawable || drawable->isDead() || drawable->isState(LLDrawable::FORCE_INVISIBLE))
        {
            continue;
        }
        const S32 faces = drawable->getNumFaces();
        for (S32 f = 0; f < faces; ++f)
        {
            const LLFace* face = drawable->getFace(f);
            const LLTextureEntry* te = face ? face->getTextureEntry() : nullptr;
            if (!te || (!te->getGLTFRenderMaterial() && !te->getMaterialParamsPtr()))
            {
                continue;
            }
            const LLVector4a* ext = face->mExtents;
            for (S32 k = 0; k < 3; ++k)
            {
                const F32 lo = ext[0][k];
                const F32 hi = ext[1][k];
                if (!llfinite(lo) || !llfinite(hi) || lo > hi)
                {
                    return true;
                }
            }
            LLVector4a center;
            center.setAdd(ext[0], ext[1]);
            center.mul(0.5f);
            LLVector4a radius;
            radius.setSub(ext[1], ext[0]);
            radius.mul(0.5f);
            if (camera.AABBInFrustumNoFarClip(center, radius) > 0)
            {
                return true;
            }
        }
    }
    return false;
}

bool LLDrawPoolAlpha::fsPoolHasGlass()
{
    if (!gPipeline.fsGlassScatterWanted())
    {
        return false;
    }

    LL_PROFILE_ZONE_SCOPED_CATEGORY_DRAWPOOL;

    bool above_water = getType() == LLDrawPool::POOL_ALPHA_POST_WATER;
    if (LLPipeline::sUnderWaterRender)
    {
        above_water = !above_water;
    }
    const F32 water_height = LLEnvironment::instance().getWaterHeight();

    // FSRenderAlphaHybridOITDistance: the same distance test renderAlpha applies to the near groups
    LLViewerCamera* camera = LLViewerCamera::getInstance();
    const bool near_only = mFSHybridOIT && mFSDistanceSplit == FS_SPLIT_NEAR;
    LLVector4a cam;
    cam.load3(camera->getOrigin().mV);

    auto glass_like = [](const LLDrawInfo& params)
    {
        if (params.mAvatar.notNull() ||
            params.mBlendFuncSrc != LLRender::BF_SOURCE_ALPHA || params.mBlendFuncDst != LLRender::BF_ONE_MINUS_SOURCE_ALPHA)
        {
            return false;
        }
        const LLFetchedGLTFMaterial* gltf = params.mGLTFMaterial.get();
        if (gltf && gltf->mAlphaMode == LLGLTFMaterial::ALPHA_MODE_BLEND)
        {
            const S32 orm = LLGLTFMaterial::GLTF_TEXTURE_INFO_METALLIC_ROUGHNESS;
            const bool orm_tex = gltf->mMetallicRoughnessTexture.notNull() || gltf->mLocalBakeTextures[orm].notNull() ||
                gltf->mTextureId[orm].notNull();
            return (orm_tex || gltf->mRoughnessFactor < 0.85f) && (orm_tex || gltf->mMetallicFactor < 0.5f);
        }
        if (params.mMaterial.notNull() && (params.mShaderMask & 0x3) == LLMaterial::DIFFUSE_ALPHA_MODE_BLEND)
        {
            return params.mEnvIntensity > 0.02f || params.mSpecColor.mV[VALPHA] > 0.35f;
        }
        return false;
    };

    for (LLCullResult::sg_iterator i = gPipeline.beginAlphaGroups(); i != gPipeline.endAlphaGroups(); ++i)
    {
        LLSpatialGroup* group = *i;
        if (!group || group->isDead() || !group->getSpatialPartition()->mRenderByGroup)
        {
            continue;
        }
        const U32 partition = group->getSpatialPartition()->mPartitionType;
        if (partition == LLViewerRegion::PARTITION_PARTICLE || partition == LLViewerRegion::PARTITION_HUD_PARTICLE)
        {
            continue;
        }
        LLSpatialBridge* bridge = group->getSpatialPartition()->asBridge();
        const LLVector4a* ext = bridge ? bridge->getSpatialExtents() : group->getExtents();
        if (above_water ? ext[1].getF32ptr()[2] < water_height : ext[0].getF32ptr()[2] > water_height)
        {
            continue;
        }
        if (near_only)
        {
            LLVector4a closest;
            closest.setMax(ext[0], cam);
            closest.setMin(closest, ext[1]);
            LLVector4a delta;
            delta.setSub(closest, cam);
            if (delta.getLength3().getF32() > mFSSplitDistance)
            {
                continue;
            }
        }

        const auto draws = group->mDrawMap.find(LLRenderPass::PASS_ALPHA);
        if (draws == group->mDrawMap.end())
        {
            continue;
        }
        bool group_glass = false;
        for (const LLPointer<LLDrawInfo>& info : draws->second)
        {
            if (info.notNull() && glass_like(*info))
            {
                group_glass = true;
                break;
            }
        }
        // a bridge (an attachment, a moving linkset) is one object, culled by its own box already
        if (group_glass && (bridge || fs_glass_face_in_view(group, *camera)))
        {
            return true;
        }
    }
    return false;
}

// Two-pass rigged alpha (FSRenderHairTwoPass). Layered alpha blended rigged mesh (hair,
// clothing layers) can't be sorted within one mesh, and the stock pass writes depth for every
// fragment it blends, so whichever layer happens to draw first hides the layers behind it, soft
// edges included. Here the solid core of every layer (coverage at or above the threshold) is drawn
// first and writes depth, so the cores are depth sorted per pixel. The soft fringe follows, blended
// and depth tested against the cores but not writing depth, so the wisps can't cut holes into the
// layers behind them. A last depth only pass writes the depth the stock pass would have written,
// so everything drawn after (non-rigged alpha, WBOIT, water fog, depth of field) sees the stock
// depth. Draws the split can't apply to (custom blend functions, shaders without FS_HAIR) are drawn
// once, stock, in the first pass. Main camera and mirrors only; impostors and reflection probes keep
// the stock pass. Returns false when the stock pass should run instead.
// FSRenderAlphaCorePrepass. The core pass draws back to front, blended, writing depth, so every layer of a hair
// mesh (and every avatar behind another) is lit in full where its core is, even under a nearer core that then
// covers it. A fully opaque fragment (coverage at least 0.998, and at least the threshold) hides whatever is behind
// it, so its depth can go down first: here, depth only, the shaders stopping before the lighting (fs_hair_pass 4).
// The core pass then rejects the layers behind it before shading them, and draws the opaque fragment itself (same
// program, same inputs, the same depth, which the depth test passes). What it draws is what it drew before: a
// layer it rejects now would have been covered by a fully opaque one. Rigged draws only (hair and clothing layers,
// where the overdraw is); the core's own draws, the same split. Not with FSRenderVRSRiggedAlpha, whose coarse
// shading could reject a fragment in the core that this full rate pass found opaque, leaving depth without colour.
// The depth goes down a little behind the surface (a polygon offset away from the camera): should a draw's vertices
// come out a rounding step apart between the two passes (skin-once serving one and not the other), the core still
// passes over its own prepass depth; it then writes its exact depth.
// FSRenderAlphaVBOIT on its own: the GLTF scene's alpha, as forwardRender draws it before the first rigged pass
void LLDrawPoolAlpha::renderGLTFAlpha()
{
    gPipeline.enableLightsDynamic();
    LLGLSPipelineAlpha gls_pipeline_alpha;
    gGL.setColorMask(true, true);
    LLGLDepthTest depth(GL_TRUE, GL_TRUE);
    gGL.blendFunc(LLRender::BF_SOURCE_ALPHA, LLRender::BF_ONE_MINUS_SOURCE_ALPHA, LLRender::BF_ZERO, LLRender::BF_ONE_MINUS_SOURCE_ALPHA);
    LL::GLTFSceneManager::instance().render(false, false);
    LL::GLTFSceneManager::instance().render(false, true);
    LL::GLTFSceneManager::instance().render(false, false, true);
    LL::GLTFSceneManager::instance().render(false, true, true);
    gGL.setColorMask(true, false);
}

// FSRenderAlphaVBOIT on its own (vboit_only): whatever the setting, and the non-rigged alpha too. Without the hybrid's
// cores, a nearly opaque layer (animesh ears, a solid hair cap) and the layers just behind it in the same voxel slice
// blended evenly, and it looked half see-through; its fully opaque fragments as depth first reject those behind them.
void LLDrawPoolAlpha::renderCorePrepass(bool vboit_only)
{
    static LLCachedControl<bool> prepass(gSavedSettings, "FSRenderAlphaCorePrepass", true);
    static LLCachedControl<bool> vrs_rigged(gSavedSettings, "FSRenderVRSRiggedAlpha", false);
    const bool no_rigged = gPipeline.beginRiggedAlphaGroups() == gPipeline.endRiggedAlphaGroups();
    // FSRenderVRSRiggedAlpha only drops the rigged half: voxel OIT on its own still needs the non-rigged prepass
    const bool rigged = !no_rigged && !vrs_rigged;
    if ((!prepass && !vboit_only) || LLPipeline::sImpostorRender || gCubeSnapshot || LLPipeline::sRenderingHUDs ||
        (!rigged && !vboit_only))
    {
        return;
    }

    LL_PROFILE_GPU_ZONE("alpha oit core prepass");
    LLGLEnable offset(GL_POLYGON_OFFSET_FILL);
    FSReverseZ::polygonOffset(1.f, 2.f); // away from the camera under either depth convention
    const EHairPass pass = mHairPass;
    mHairPass = HAIR_OPAQUE;
    // FSPerfAlphaCorePrepassAtCut: in the hybrid OIT, every core fragment (at or above the threshold) goes down as depth,
    // not only the fully opaque ones. The core pass then lights only the nearest core layer of each pixel instead of
    // every layer behind it too; a core layer behind a nearly opaque one no longer shows its last few percent.
    static LLCachedControl<bool> at_cut_setting(gSavedSettings, "FSPerfAlphaCorePrepassAtCut", false);
    const bool at_cut = at_cut_setting && mFSHybridOIT && !vboit_only;
    if (at_cut)
    {
        setHairOpaqueAtCut(true);
    }
    if (rigged)
    {
        forwardRender(true);
    }
    if (vboit_only)
    {
        forwardRender(false);
    }
    if (at_cut)
    {
        setHairOpaqueAtCut(false); // the name tag depth below keeps the fully opaque cores only
    }
    // FSNameTagIgnoreAlpha: the rigged cores once more, into the UI's copy of the depth before alpha, so a name tag
    // behind fully opaque rigged alpha (a head's BOM skin worn with an alpha layer, a solid hair cap) is hidden as
    // behind the opaque body; see-through hair still doesn't cut into it (fstagdepth.h)
    if (rigged && FSTagDepth::beginCores(gPipeline))
    {
        LL_PROFILE_GPU_ZONE("alpha tag depth cores");
        forwardRender(true);
        FSTagDepth::endCores();
    }
    mHairPass = pass;
}

// FSRenderAlphaPlainCorePrepass: the core prepass for the plain sorted passes (neither the hybrid OIT nor VBOIT on its
// own). Their non-rigged pass writes no depth, so a fully opaque blended fragment drawn first is painted over by a
// layer behind it drawn later: another part of the same mesh, or a mesh the sort by object put after it. Here the
// fully opaque fragments (coverage at least 0.998) of every plain source-over draw, rigged and not, go down as depth
// first, a little behind the surface as in renderCorePrepass, so the passes after reject what they hide and still
// draw the opaque fragment itself. Fragments below that coverage blend as before. Rigged layers already hide each
// other (their pass writes depth): for them it only skips lighting the hidden layers. With FSRenderHairTwoPass, the
// rigged draws are left to its own prepass (FSRenderAlphaCorePrepass). Draws whose program has no fs_hair_pass (built
// without the setting) are skipped by fsHairSplit, so they put down no depth.
void LLDrawPoolAlpha::renderPlainCorePrepass()
{
    static LLCachedControl<bool> plain(gSavedSettings, "FSRenderAlphaPlainCorePrepass", false);
    static LLCachedControl<bool> two_pass(gSavedSettings, "FSRenderHairTwoPass", false);
    static LLCachedControl<bool> vrs_rigged(gSavedSettings, "FSRenderVRSRiggedAlpha", false);
    if (!plain || LLPipeline::sImpostorRender || gCubeSnapshot || LLPipeline::sRenderingHUDs || LLPipeline::sShadowRender)
    {
        return;
    }
    // FSRenderVRSRiggedAlpha: its coarse shading could reject a fragment this full rate pass found opaque
    const bool rigged = !two_pass && !vrs_rigged && gPipeline.beginRiggedAlphaGroups() != gPipeline.endRiggedAlphaGroups();

    LL_PROFILE_GPU_ZONE("alpha plain core prepass");
    setHairUniforms(0.f, false); // the prepass's own cut, 0.998: the shaders take the larger of it and fs_hair_cut
    {
        LLGLEnable offset(GL_POLYGON_OFFSET_FILL);
        FSReverseZ::polygonOffset(1.f, 2.f); // away from the camera under either depth convention
        mHairPass = HAIR_OPAQUE;
        if (rigged)
        {
            forwardRender(true);
        }
        forwardRender(false);
        mHairPass = HAIR_OFF;
    }
    // fsHairSplit left the programs it drew with at the depth only pass: back to plain output for the passes after
    setHairUniforms(0.f, true);
}

bool LLDrawPoolAlpha::renderRiggedAlphaTwoPass()
{
    static LLCachedControl<bool> two_pass(gSavedSettings, "FSRenderHairTwoPass", false);
    static LLCachedControl<F32> threshold_setting(gSavedSettings, "FSRenderHairAlphaThreshold", 0.9f);

    if (!two_pass || LLPipeline::sImpostorRender || gCubeSnapshot)
    {
        return false;
    }

    LL_PROFILE_ZONE_SCOPED_CATEGORY_DRAWPOOL;

    const F32 threshold = llclamp((F32)threshold_setting, 0.05f, 1.f);
    setHairUniforms(threshold, false);

    renderCorePrepass(); // FSRenderAlphaCorePrepass
    mHairPass = HAIR_CORE;
    forwardRender(true);
    mHairPass = HAIR_FRINGE;
    forwardRender(true);
    mHairPass = HAIR_DEPTH;
    forwardRender(true);
    mHairPass = HAIR_OFF;

    // the same shaders draw rigged alpha everywhere else (probes, impostors, the other pool)
    setHairUniforms(threshold, true);

    return true;
}

// Every program the hair split draws with: the alpha programs' rigged variants and the static ones (which have FS_HAIR in
// the hybrid OIT), their splat programs (FSRenderAlphaVBOIT, which the hybrid OIT's fringe splat draws with), and
// FSPerfGPUDrivenAlpha's copies of all of these. Only those built with the split (an fs_hair_pass uniform).
void LLDrawPoolAlpha::fsHairPrograms(std::vector<LLGLSLShader*>& out)
{
    static LLStaticHashedString fs_hair_pass("fs_hair_pass");

    // kept between calls (cleared, not freed): these run several times per alpha pass
    static std::vector<LLGLSLShader*> shaders;
    shaders.assign({ simple_shader, fullbright_shader, pbr_shader });
    for (U32 i = 0; i < LLMaterial::SHADER_COUNT; ++i)
    {
        if ((i & 0x3) == LLMaterial::DIFFUSE_ALPHA_MODE_BLEND)
        {
            shaders.push_back(&gDeferredMaterialProgram[i]);
        }
    }

    static std::vector<LLGLSLShader*> all;
    all.clear();
    for (LLGLSLShader* shader : shaders)
    {
        LLGLSLShader* rigged = shader ? shader->mRiggedVariant : nullptr;
        rigged = rigged != shader ? rigged : nullptr;
        for (LLGLSLShader* variant : { rigged, shader, FSVBOIT::splatProgram(rigged), FSVBOIT::splatProgram(shader) })
        {
            all.push_back(variant);
        }
    }
    fsGDDAlphaPrograms(all);
    fsGDDAlphaSplatPrograms(all);

    out.clear();
    for (LLGLSLShader* variant : all)
    {
        if (variant && variant->isComplete() && variant->getUniformLocation(fs_hair_pass) >= 0)
        {
            out.push_back(variant);
        }
    }
}

// The pass itself is set per draw in renderAlpha (FSPerfGPUDrivenAlpha: a run sets it at its program's bind). Here: the
// threshold, and back to stock output.
void LLDrawPoolAlpha::setHairUniforms(F32 threshold, bool reset)
{
    static LLStaticHashedString fs_hair_pass("fs_hair_pass");
    static LLStaticHashedString fs_hair_cut("fs_hair_cut");
    static LLStaticHashedString fs_hair_opaque_at_cut("fs_hair_opaque_at_cut");

    static std::vector<LLGLSLShader*> programs;
    fsHairPrograms(programs);
    // at each program's next bind (LLGLSLShader::fsDeferUniform1i): binding every one of them here, several times a
    // frame, cost more than the draws that use a few
    for (LLGLSLShader* variant : programs)
    {
        variant->fsDeferUniform1i(fs_hair_pass, (S32)HAIR_OFF);
        if (!reset)
        {
            variant->fsDeferUniform1f(fs_hair_cut, threshold);
        }
        else
        {
            variant->fsDeferUniform1i(fs_hair_opaque_at_cut, 0); // FSPerfAlphaCorePrepassAtCut
        }
    }

    LLGLSLShader::unbind(); // so a program bound before this takes the new values at its next bind
}

void LLDrawPoolAlpha::setHairOpaqueAtCut(bool at_cut)
{
    static LLStaticHashedString fs_hair_opaque_at_cut("fs_hair_opaque_at_cut");

    static std::vector<LLGLSLShader*> programs;
    fsHairPrograms(programs);
    for (LLGLSLShader* variant : programs)
    {
        variant->fsDeferUniform1i(fs_hair_opaque_at_cut, at_cut ? 1 : 0); // at its next bind, as setHairUniforms
    }

    LLGLSLShader::unbind(); // so a program bound before this takes the new values at its next bind
}

// Hybrid order-independent transparency (FSRenderAlphaHybridOIT). Sorting by object can't
// order hair against glass, or the layers of one mesh, and stock rigged alpha writes depth for every
// fragment it blends, so a wisp of hair cuts a hole into any alpha behind it. WBOIT alone is accurate
// for faint layers but turns stacked, nearly opaque ones soft. Here every plain source-over alpha draw,
// rigged or not, is split at FSRenderHairAlphaThreshold:
//  1. the solid core (coverage at or above it) is drawn blended and writes depth, so cores are depth
//     sorted per pixel against each other and the scene;
//  2. the soft rest (below it) is accumulated by WBOIT, depth tested against the cores, writing no
//     depth, and composited: hair wisps, glass and particles blend with each other in any order;
//  3. draws with a custom blend function follow sorted, with the glow of every draw, as with WBOIT;
//  4. depth is laid down where the stock passes write it (rigged alpha; non-rigged below the water
//     plane), for the water fog and depth of field after.
// Main camera only (canUseWBOIT); reflection probes, mirrors, impostors and HUDs take the other paths.
bool LLDrawPoolAlpha::renderHybridOIT()
{
    static LLCachedControl<bool> hybrid(gSavedSettings, "FSRenderAlphaHybridOIT", false);
    static LLCachedControl<F32> threshold_setting(gSavedSettings, "FSRenderHairAlphaThreshold", 0.9f);

    // FSRenderAlphaVBOIT on its own: these passes without the solid cores. The transmittance orders the layers, so the
    // fringe takes every fragment (a cut no alpha reaches): a splat and an accumulation of all alpha, rigged too,
    // instead of about five draws of it. Without the voxel shaders (OpenGL under 4.3) the plain paths below.
    const bool vboit_only = !hybrid && FSVBOIT::standalone() && gFSAlphaVBOITShaders;
    if (!(hybrid || vboit_only) || !gFSAlphaHybridOITShaders || LLPipeline::sRenderingHUDs || !gPipeline.canUseWBOIT())
    {
        return false;
    }

    LL_PROFILE_ZONE_SCOPED_CATEGORY_DRAWPOOL;

    const F32 threshold = vboit_only ? 2.f : llclamp((F32)threshold_setting, 0.05f, 1.f);

    // FSRenderAlphaHybridOITDistance: alpha groups farther than this are drawn first, once, as sorted alpha (the stock
    // path), and only the nearer ones take the passes below (about five draws of every surface). They lie behind the
    // near ones, so first is their place in the order; far away the layering the passes fix is a few pixels at most.
    static LLCachedControl<F32> split_distance(gSavedSettings, "FSRenderAlphaHybridOITDistance", 32.f);
    mFSSplitDistance = llmax((F32)split_distance, 0.f);
    if (mFSSplitDistance > 0.f)
    {
        LL_PROFILE_GPU_ZONE("alpha oit far");
        mFSDistanceSplit = FS_SPLIT_FAR;
        mHairPass = HAIR_OFF;
        forwardRender(true);
        forwardRender(false);
        mFSDistanceSplit = FS_SPLIT_NEAR;
    }

    mFSHybridOIT = true;
    setHairUniforms(threshold, false);

    // FSRenderAlphaGlassScattering: glass panes are mostly cores (alpha at or above the threshold). Drawn there, they
    // would be in the scene the fringe's glass copy is taken from, unrefracted and untinted: glass-like fragments are
    // left to the fringe instead, whatever their alpha (the fringe draws them sorted if its targets can't be had).
    // Only while the pool has glass-like draws: without any, the split changes nothing.
    sFSGlassSplit = fsPoolHasGlass();
    if (sFSGlassSplit)
    {
        setGlassUniforms(FS_GLASS_SPLIT);
    }

    // FSRenderGPUTimings: the two pools apart, the passes below are inside
    LL_PROFILE_GPU_ZONE(getType() == LLDrawPool::POOL_ALPHA_PRE_WATER ? "alpha oit pre water" : "alpha oit post water");

    if (vboit_only)
    {
        // the core pass drew the GLTF scene's alpha before rigged alpha (forwardRender); without it, here
        if (getType() == LLDrawPool::POOL_ALPHA_POST_WATER)
        {
            renderGLTFAlpha();
        }
        // the fully opaque fragments as depth (the core prepass's own cut, 0.998: the shaders take the larger of it and
        // fs_hair_cut, which goes back to the no-core cut after)
        setHairUniforms(0.f, false);
        renderCorePrepass(true);
        setHairUniforms(threshold, false);
    }
    else
    {
    // FSRenderAlphaCorePrepass
    renderCorePrepass();

    // 1. solid cores, writing depth
    {
        LL_PROFILE_GPU_ZONE("alpha oit core");
        mHairPass = HAIR_CORE;
        forwardRender(true);
        forwardRender(false);
    }
    }

    // 2. the soft rest, order independent. Without the targets it is blended in sorted order
    // instead, still tested against the cores.
    {
        LL_PROFILE_GPU_ZONE("alpha oit fringe");
        mHairPass = HAIR_FRINGE;
        // FSRenderAlphaVBOIT: the fringe weighed by the voxel transmittance too (renderOITAccumulation)
        //if (gPipeline.beginWBOIT())
        //{
        //    setWBOITOutput(true);
        //    forwardRender(true, WBOIT_ACCUMULATE);
        //    forwardRender(false, WBOIT_ACCUMULATE);
        //    setWBOITOutput(false);
        //    gPipeline.endWBOIT();
        //}
        //else
        if (!renderOITAccumulation(true))
        {
            forwardRender(true);
            forwardRender(false);
        }
    }

    // 3. custom blends and glow; the shaders back to their stock output first
    mHairPass = HAIR_OFF;
    setHairUniforms(threshold, true);
    {
        LL_PROFILE_GPU_ZONE("alpha oit residual");
        forwardRender(true, WBOIT_RESIDUAL);
        forwardRender(false, WBOIT_RESIDUAL);
    }

    // 4. the stock depth
    {
        LL_PROFILE_GPU_ZONE("alpha oit depth");
        mHairPass = HAIR_DEPTH;
        forwardRender(true);
        mHairPass = HAIR_OFF;
        if (LLDrawPoolWater::sSkipScreenCopy || getType() == LLDrawPool::POOL_ALPHA_PRE_WATER)
        {
            forwardRender(false, WBOIT_DEPTH);
        }
    }

    setHairUniforms(threshold, true);
    // FSRenderAlphaGlassScattering
    if (sFSGlassSplit)
    {
        sFSGlassSplit = false;
        setGlassUniforms(FS_GLASS_OFF);
    }
    mFSHybridOIT = false;
    mFSDistanceSplit = FS_SPLIT_ALL;    // FSRenderAlphaHybridOITDistance
    return true;
}

// FSRenderLowResParticles (fslowresparticles.h): the particle draws the pool's passes skipped (mFSLowRes
// SKIP), into the low resolution layer, composited over the screen, then drawn again at full resolution on the edge
// pixels. Without the layer, or when it can't be composited, they are drawn at full resolution here instead, over the
// pool's other alpha, as the stock pass draws them otherwise.
void LLDrawPoolAlpha::renderLowResParticles()
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_DRAWPOOL;

    const U32 mask = getVertexDataMask() | LLVertexBuffer::MAP_TEXTURE_INDEX | LLVertexBuffer::MAP_TANGENT |
        LLVertexBuffer::MAP_TEXCOORD1 | LLVertexBuffer::MAP_TEXCOORD2;

    // As forwardRender sets up a non-rigged colour pass of this pool that writes no depth; the layer pass changes
    // the blend function of each draw (renderAlpha)
    auto draw_particles = [&](FSLowResParticles::EMode mode)
    {
        mFSLowRes = mode;
        gPipeline.enableLightsDynamic();
        LLGLSPipelineAlpha gls_pipeline_alpha;
        gGL.setColorMask(true, true);
        LLGLDepthTest depth(GL_TRUE, GL_FALSE);
        mFSWriteDepth = false;
        mColorSFactor = LLRender::BF_SOURCE_ALPHA;
        mColorDFactor = LLRender::BF_ONE_MINUS_SOURCE_ALPHA;
        mAlphaSFactor = LLRender::BF_ZERO;
        mAlphaDFactor = LLRender::BF_ONE_MINUS_SOURCE_ALPHA;
        gGL.blendFunc(mColorSFactor, mColorDFactor, mAlphaSFactor, mAlphaDFactor);
        renderAlpha(mask, false, false, WBOIT_OFF);
        gGL.setColorMask(true, false);
    };

    bool composited = false;
    if (FSLowResParticles::beginLayer())
    {
        {
            LL_PROFILE_GPU_ZONE("particles low res");
            draw_particles(FSLowResParticles::LAYER);
        }
        FSLowResParticles::endLayer();

        bool edge = false;
        {
            LL_PROFILE_GPU_ZONE("particles composite");
            edge = FSLowResParticles::beginEdge();
        }
        if (edge)
        {
            {
                LL_PROFILE_GPU_ZONE("particles edges");
                draw_particles(FSLowResParticles::EDGE);
            }
            FSLowResParticles::endEdge();
            composited = true;
        }
    }

    if (!composited)
    {
        // on the screen, depth tested against the scene: the stock draws
        draw_particles(FSLowResParticles::EDGE);
    }

    mFSLowRes = FSLowResParticles::OFF;
}

// The rest of this file holds parts of LLDrawPoolAlpha's passes from lldrawpoolalpha.cpp, moved here unchanged
// (2026-12-11) and called from where they stood.

// Soft particles (FSRenderSoftParticles): set by renderAlpha for the group being drawn, read
// by renderEmissives for its glow. With the setting on, every draw sets the fade (off for all but
// particles), so no program keeps a particle's fade into another draw or pass.
bool sFSSoftOn = false;      // the setting, for this renderAlpha call
bool sFSSoftGroup = false;   // the group is in-world particles and the pass can fade them

// renderPostDeferred, before its passes
void LLDrawPoolAlpha::fsBeginLowResParticles()
{
    // FSRenderLowResParticles (fslowresparticles.h): the post-water pool of the main view leaves the
    // colour draws of its in-world particles to a low resolution layer, drawn and composited after its other
    // alpha whatever the alpha mode (renderLowResParticles below)
    mFSLowRes = FSLowResParticles::OFF;
    if (getType() == LLDrawPool::POOL_ALPHA_POST_WATER && !LLDrawPoolWater::sSkipScreenCopy &&
        FSLowResParticles::beginPool(!LLPipeline::sUnderWaterRender))
    {
        mFSLowRes = FSLowResParticles::SKIP;
    }
}

// forwardRender: whether the pass writes depth, by its WBOIT phase and hair pass
void LLDrawPoolAlpha::fsPassDepthWrites(bool& write_depth, EWBOITPhase wboit_phase)
{
    // WBOIT: overlapping accumulated layers must not reject each other, their depth
    // is laid down afterwards by the depth only phase
    if (wboit_phase == WBOIT_ACCUMULATE || wboit_phase == WBOIT_SPLAT)
    {
        write_depth = false;
    }
    else if (wboit_phase == WBOIT_DEPTH)
    {
        write_depth = true;
        gGL.setColorMask(false, false);
    }

    // Two-pass rigged alpha: the soft fringe tests against the solid core's depth
    // without writing its own; the depth only pass then lays down what the stock pass writes
    if (mHairPass == HAIR_FRINGE)
    {
        write_depth = false;
    }
    else if (mHairPass == HAIR_CORE)
    {   // non-rigged too, in the hybrid OIT
        write_depth = true;
    }
    else if (mHairPass == HAIR_DEPTH)
    {
        gGL.setColorMask(false, false);
    }
    else if (mHairPass == HAIR_OPAQUE)
    {   // FSRenderAlphaCorePrepass
        write_depth = true;
        gGL.setColorMask(false, false);
    }
}

// forwardRender, in place of renderDebugAlpha()
void LLDrawPoolAlpha::fsRenderDebugAlpha()
{
        // FSRenderTAA: the main view draws it after the resolve, unjittered (fs_render_taa_overlays)
        //renderDebugAlpha();
        if (FSTAA::deferringOverlays() && !LLPipeline::sRenderingHUDs)
        {
            if (sShowDebugAlpha)
            {
                FSTAA::noteDebugAlphaDeferred();
            }
        }
        else
        {
            renderDebugAlpha();
        }
}

// renderPbrEmissives and renderRiggedPbrEmissives, in place of
// LLGLDisable cull_face(draw->mGLTFMaterial->mDoubleSided ? GL_CULL_FACE : 0);
void fs_double_sided_cull(LLDrawInfo* draw, std::optional<LLGLDisable>& double_sided_cull)
{
        // Face culling stays off across consecutive double sided draws instead of
        // being switched off and back on around each of them
        if (draw->mGLTFMaterial->mDoubleSided != double_sided_cull.has_value())
        {
            if (draw->mGLTFMaterial->mDoubleSided)
            {
                double_sided_cull.emplace(GL_CULL_FACE);
            }
            else
            {
                double_sided_cull.reset();
            }
        }
}

// renderAlpha: which kind of FSPerfGPUDrivenAlpha pass this is (FS_GDD_ALPHA_PASS_NONE: no multi-draws)
EFSGDDAlphaPass LLDrawPoolAlpha::fsGDDAlphaPassKind(bool depth_only, EWBOITPhase wboit_phase)
{
    EFSGDDAlphaPass fs_gdd_kind = FS_GDD_ALPHA_PASS_NONE;
    if (mHairPass == HAIR_OFF || mFSHybridOIT)
    {
        if (mHairPass == HAIR_OPAQUE)
        {
            fs_gdd_kind = FS_GDD_ALPHA_PASS_PREPASS;
        }
        else if (mHairPass == HAIR_DEPTH || wboit_phase == WBOIT_DEPTH)
        {   // the plain WBOIT pass's depth phase stays as it was
            fs_gdd_kind = mFSHybridOIT ? FS_GDD_ALPHA_PASS_DEPTH : FS_GDD_ALPHA_PASS_NONE;
        }
        else if (wboit_phase == WBOIT_SPLAT)
        {
            fs_gdd_kind = FS_GDD_ALPHA_PASS_SPLAT;
        }
        else if (wboit_phase == WBOIT_ACCUMULATE)
        {
            fs_gdd_kind = FS_GDD_ALPHA_PASS_ACCUMULATE;
        }
        else if (depth_only || wboit_phase != WBOIT_OFF)
        {   // depth of field, the residual phase
            fs_gdd_kind = FS_GDD_ALPHA_PASS_NONE;
        }
        else if (mHairPass == HAIR_CORE)
        {
            fs_gdd_kind = FS_GDD_ALPHA_PASS_CORE;
        }
        else if (mHairPass == HAIR_FRINGE)
        {
            fs_gdd_kind = FS_GDD_ALPHA_PASS_FRINGE;
        }
        else
        {
            fs_gdd_kind = FS_GDD_ALPHA_PASS_FORWARD;
        }
    }
    return fs_gdd_kind;
}

// FSRenderVRSRiggedAlpha (fsvrs.cpp): full rate again when renderAlpha's scope ends
FSVRSRiggedScope::~FSVRSRiggedScope()
{
            if (mOn)
            {
                FSVRS::endRiggedAlpha();
            }
}

// renderAlpha, each draw's blend function
void LLDrawPoolAlpha::fsDrawBlendFunc(LLDrawInfo& params, EWBOITPhase wboit_phase)
{
                    // WBOIT accumulation keeps its additive blend for every draw
                    //gGL.blendFunc((LLRender::eBlendFactor) params.mBlendFuncSrc, (LLRender::eBlendFactor) params.mBlendFuncDst, mAlphaSFactor, mAlphaDFactor);
                    if (wboit_phase == WBOIT_ACCUMULATE || wboit_phase == WBOIT_SPLAT) // FSRenderAlphaVBOIT
                    {
                        gGL.blendFunc(mColorSFactor, mColorDFactor, mAlphaSFactor, mAlphaDFactor);
                    }
                    // FSRenderLowResParticles: the layer's alpha is the background's transmittance (cleared to 1), scaled
                    // by the draw's own destination factor
                    else if (mFSLowRes == FSLowResParticles::LAYER)
                    {
                        gGL.blendFunc((LLRender::eBlendFactor) params.mBlendFuncSrc, (LLRender::eBlendFactor) params.mBlendFuncDst,
                                      LLRender::BF_ZERO, (LLRender::eBlendFactor) params.mBlendFuncDst);
                    }
                    else
                    {
                        gGL.blendFunc((LLRender::eBlendFactor) params.mBlendFuncSrc, (LLRender::eBlendFactor) params.mBlendFuncDst, mAlphaSFactor, mAlphaDFactor);
                    }
}

// The end of renderAlpha's loop over the groups
void fs_end_alpha_pass(bool fs_gdd)
{
    // FSPerfGPUDrivenAlpha
    if (fs_gdd)
    {
        fsGDDAlphaEndPass();
    }

    // FSRenderCheapAvatarAlpha: no program keeps an avatar's flag past this pass (the rigged and
    // PBR programs draw elsewhere too, the GLTF scene for one)
    if (FSAvatarAlpha::endPass())
    {
        FSParticleRender::resetAll();
    }
}

// renderPostDeferred, after the water clip test
bool LLDrawPoolAlpha::fsSkipEmptyPreWaterPool()
{
    // The pre-water pool draws only what reaches below the water plane (above it, under
    // water), usually nothing. With no such group its passes draw nothing: the GLTF scene, the
    // highlights and the depth of field pass belong to the post-water pool, and the WBOIT composite
    // of an empty accumulation discards every pixel. Skip them and the program preparation, leaving
    // the state they would have left.
    if (getType() == LLDrawPool::POOL_ALPHA_PRE_WATER && !LLPipeline::sRenderingHUDs &&
        !fs_alpha_groups_on_side(LLPipeline::sUnderWaterRender))
    {
        LLGLSLShader::unbind();
        gPipeline.enableLightsDynamic();
        gGL.setSceneBlendType(LLRender::BT_ALPHA);
        LLVertexBuffer::unbind();
        gGL.setColorMask(true, false);
        return true;
    }
    return false;
}

// renderAlpha, FSPerfAlphaGlowSkip
FSAlphaNeedsGlow::FSAlphaNeedsGlow(const bool& write_depth) : mFSWriteDepth(write_depth)
{
    // FSPerfAlphaGlowSkip: a draw whose faces all have no glow adds nothing in the glow
    // pass (it adds glow times coverage to alpha), so it is left out of it. Not when that pass
    // writes depth (non-rigged, depth writing alpha passes): there the legacy glow shader writes
    // depth for fragments the alpha draw discarded, and that stays as it is.
    static LLCachedControl<bool> glow_skip_setting(gSavedSettings, "FSPerfAlphaGlowSkip", false);
    glow_skip = glow_skip_setting;
}

bool FSAlphaNeedsGlow::operator()(const LLDrawInfo& draw) const
{
        return !(glow_skip && draw.mFSGlowFree && (draw.mAvatar.notNull() || !mFSWriteDepth));
}

// renderAlpha's fs_bind_program
// Program switches are what this loop does most besides drawing: draws stay in their
// sorted order, so the program goes back and forth between the legacy, material, fullbright,
// PBR and rigged variants, and around every glow pass. Each switch used to set the pass's probe
// and SSR uniforms again (and rebind the probe uniform buffer); they don't change within a
// pass, so a program gets them once here and only its textures afterwards. The switch back after
// a group's glow pass waits for the next draw, which often wants another program anyway.
// fs_glow_rebind: the glow pass of a soft particle group puts the scene depth on the last texture unit (FSSoftParticles::apply),
// past every alpha program's own samplers. Only an interrupted program whose samplers reach that unit would need
// its textures back on their units, not only the program (set where the glow pass ends).
void LLDrawPoolAlpha::fsBindProgram(LLGLSLShader& shader, std::vector<LLGLSLShader*>& fs_pass_programs, LLGLSLShader*& fs_glow_return,
                                    bool& fs_glow_rebind)
{
        fs_prepare_on_bind(shader, true); // the pass's preparation, at the program's first bind in it
        if (fs_glow_return == &shader && !fs_glow_rebind)
        {   // as the stock rebind after the glow pass: its textures are still on their units
            fs_glow_return = nullptr;
            shader.bind();
            // <ID:VolumetricClouds> the emissive draws may have reused the cloud texture units
            IDVolumetricClouds::instance().bindForSampling(shader);
            // </ID:VolumetricClouds>
            return;
        }
        fs_glow_return = nullptr;
        fs_glow_rebind = false;
        const bool known = std::find(fs_pass_programs.begin(), fs_pass_programs.end(), &shader) != fs_pass_programs.end();
        gPipeline.bindDeferredShaderFast(shader, known);
        if (!known)
        {
            fs_pass_programs.push_back(&shader);
        }
        // FSRenderLowResParticles: the layer's size as the screen's, after the bind (bindDeferredShader sets it)
        if (mFSLowRes == FSLowResParticles::LAYER && LLGLSLShader::sCurBoundShaderPtr == &shader)
        {
            FSLowResParticles::noteProgram(shader);
        }
}

// renderAlpha, before its loop over the groups
LLDrawPoolAlpha::FSGDDAlphaPassFlags LLDrawPoolAlpha::fsGDDAlphaPassFlags(bool depth_only, bool rigged, EWBOITPhase wboit_phase, bool fs_lrp_only,
                                                                          F32 MINIMUM_ALPHA)
{
    // FSPerfGPUDrivenAlpha: runs of consecutive draws of a group as multi-draws, in their place
    // (fsgpudrivenalpha.cpp). Not for HUDs, impostors and reflection probes, the depth of field pass, the WBOIT
    // residual phase, nor FSRenderHairTwoPass outside the hybrid OIT; their programs are bound as the stock ones are
    // (fs_bind_program).
    // FSRenderAlphaRiggedNoDiscard: whether this pass may draw rigged draws of the legacy alpha program that could
    // never fail the alpha test (FSAvatarAlpha::noDiscardDraw) with the program built without it. Only the plain
    // rigged colour pass: the hair, hybrid OIT and WBOIT passes rely on the program's own tests, an impostor bake or
    // HUD pass picks other programs anyway.
    static LLCachedControl<bool> fs_no_discard_setting(gSavedSettings, "FSRenderAlphaRiggedNoDiscard", true);
    const bool fs_no_discard = fs_no_discard_setting && rigged && !depth_only && wboit_phase == WBOIT_OFF && mHairPass == HAIR_OFF &&
        !mFSHybridOIT && !LLPipeline::sImpostorRender && !LLPipeline::sRenderingHUDs && simple_shader == &gDeferredAlphaProgram &&
        gFSDeferredSkinnedAlphaNoDiscardProgram.isComplete();
    // FSRenderAlphaVBOITGPUDriven: the VBOIT splat and accumulation of non-rigged draws too, the multi-draws blending as
    // the accumulation does (the splat's colour is masked off). The splat draws with the copies of the splat programs.
    //const bool fs_gdd_vboit = !rigged && FSVBOIT::gpuDriven() && (wboit_phase == WBOIT_ACCUMULATE || wboit_phase == WBOIT_SPLAT);
    //const bool fs_gdd = !depth_only && wboit_phase == WBOIT_OFF && mHairPass == HAIR_OFF && !gCubeSnapshot &&
    //    fsGDDAlphaBeginPass(rigged, simple_shader, fullbright_shader, mAlphaSFactor, mAlphaDFactor, MINIMUM_ALPHA, fs_no_discard);
    // FSRenderLowResParticles: nor its layer and edge passes, which draw particles only
    //const bool fs_gdd = !depth_only && (wboit_phase == WBOIT_OFF || fs_gdd_vboit) && mHairPass == HAIR_OFF && !gCubeSnapshot && !fs_lrp_only &&
    //    fsGDDAlphaBeginPass(rigged, simple_shader, fullbright_shader, mAlphaSFactor, mAlphaDFactor, MINIMUM_ALPHA, fs_no_discard,
    //                        mColorSFactor, mColorDFactor, wboit_phase == WBOIT_SPLAT);
    // The hybrid OIT's passes too, rigged and not: its core prepass and depth pass (depth only), its core, and its
    // fringe (the splat and accumulation, rigged ones too, or drawn sorted without the WBOIT targets); and its WBOIT
    // depth phase. A hair pass takes only the draws the loop below splits (their program has fs_hair_pass), and
    // every run's program gets the pass's fs_hair_pass at its bind (fs_gdd_bind), as the loop sets it per split draw.
    // The splat and accumulation only while FSVBOIT::gpuDriven (fsGDDAlphaBeginPass checks).
    EFSGDDAlphaPass fs_gdd_kind = fsGDDAlphaPassKind(depth_only, wboit_phase); // (fsdrawpoolalpha.cpp)
    // the draws the loop takes in this pass: the accumulated ones only in the WBOIT phases and the hybrid's core and
    // prepass (the same filter as below)
    const bool fs_accumulated_only = wboit_phase != WBOIT_OFF || (mFSHybridOIT && (mHairPass == HAIR_CORE || mHairPass == HAIR_OPAQUE));
    // (the runs plan around the draws the filter drops in the hybrid's passes only; the plain WBOIT pass's splat and
    // accumulation plan as they did)
    const bool fs_gdd = fs_gdd_kind != FS_GDD_ALPHA_PASS_NONE && !gCubeSnapshot && !fs_lrp_only &&
        fsGDDAlphaBeginPass(fs_gdd_kind, rigged, simple_shader, fullbright_shader, mAlphaSFactor, mAlphaDFactor, MINIMUM_ALPHA,
                            fs_no_discard, mColorSFactor, mColorDFactor, mHairPass != HAIR_OFF, fs_accumulated_only && mFSHybridOIT);
    // A run's draws queue their glow where the loop below queues a split draw's: the plain pass and the fringe drawn
    // sorted. Not the hybrid's core (its residual phase queues it), its prepass and depth pass, nor the splat and
    // accumulation (whose glow pass is skipped anyway)
    const bool fs_gdd_glow = wboit_phase != WBOIT_ACCUMULATE && wboit_phase != WBOIT_SPLAT &&
        (mHairPass == HAIR_OFF || mHairPass == HAIR_FRINGE) && !(mFSHybridOIT && mHairPass == HAIR_CORE);
    return { fs_no_discard, fs_accumulated_only, fs_gdd, fs_gdd_glow };
}

// renderAlpha, per group, after the water side test
bool LLDrawPoolAlpha::fsOutsideDistanceSplit(const LLVector4a* ext)
{
            // FSRenderAlphaHybridOITDistance: the near groups or the far ones, by the distance from the camera
            // to the group's box
            if (mFSDistanceSplit != FS_SPLIT_ALL)
            {
                LLVector4a cam;
                cam.load3(LLViewerCamera::getInstance()->getOrigin().mV);
                LLVector4a closest;
                closest.setMax(ext[0], cam);
                closest.setMin(closest, ext[1]);
                LLVector4a delta;
                delta.setSub(closest, cam);
                const bool is_far = delta.getLength3().getF32() > mFSSplitDistance;
                if (is_far != (mFSDistanceSplit == FS_SPLIT_FAR))
                {
                    return true;
                }
            }
            return false;
}

// renderAlpha, per group
bool fs_begin_particle_group(LLSpatialGroup* group, bool depth_only, std::optional<LLFSGPUZone::Scope>& fs_particle_zone)
{
            // Particle draws (fsparticlerender.cpp): in-world particles tell the legacy alpha
            // program what it may skip, and with FSRenderGPUTimings on the group's draws and glow are a
            // GPU zone of their own
            const bool fs_particle_group = group->getSpatialPartition()->mPartitionType == LLViewerRegion::PARTITION_PARTICLE;
            if (fs_particle_group && FSParticleRender::openZone())
            {
                fs_particle_zone.emplace("alpha particles");
            }
            if (fs_particle_group && !depth_only)
            {
                FSParticleRender::noteGroup(group);
            }
            return fs_particle_group;
}

// renderAlpha, per group
bool fs_begin_attachment_group(LLSpatialGroup* group, bool rigged, bool fs_avatar_pass, const LLVOAvatar*& fs_group_avatar,
                               std::optional<LLFSGPUZone::Scope>& fs_attachment_zone)
{
            // FSRenderCheapAvatarAlpha: the wearer of a group of non-rigged attachments (a rigged draw
            // names its avatar itself); with GPU timings on, such a group is part of the zone "alpha avatars"
            const bool fs_attachment_group = !rigged && group->getSpatialPartition()->mPartitionType == LLViewerRegion::PARTITION_AVATAR;
            fs_group_avatar = fs_attachment_group && (fs_avatar_pass || FSAvatarAlpha::statsOn()) ?
                FSAvatarAlpha::groupAvatar(group) : nullptr;
            if (fs_attachment_group && FSAvatarAlpha::openZone())
            {
                fs_attachment_zone.emplace("alpha avatars");
            }
            return fs_attachment_group;
}

// renderAlpha, per group, before its draws
bool fs_gdd_begin_group(bool fs_gdd, bool is_particle_or_hud_particle, const std::vector<LLPointer<LLDrawInfo>>& draw_info,
                        const LLVOAvatar*& lastAvatar, const LLGLSLShader*& lastAvatarShader)
{
            // FSPerfGPUDrivenAlpha: which of the group's draws go into multi-draws, uploaded. Not
            // particles: their buffers are rebuilt every frame, the arena would copy them every frame.
            bool fs_gdd_group = false;
            if (fs_gdd && !is_particle_or_hud_particle)
            {
                bool palettes_moved = false;
                fs_gdd_group = fsGDDAlphaBeginGroup(draw_info, palettes_moved);
                if (palettes_moved)
                {   // the palette range uploadMatrixPalette would keep for the next rigged draw is in storage that is gone
                    lastAvatar = nullptr;
                    lastAvatarShader = nullptr;
                }
            }
            else if (fs_gdd)
            {
                fsGDDAlphaNoteParticles(draw_info.size()); // FSPerfGPUDrivenAlphaStats
            }
            return fs_gdd_group;
}

// renderAlpha, per draw
bool fs_lrp_skip_draw(bool fs_lrp_skip, bool fs_lrp_only, bool fs_particle_group, const LLDrawInfo& params)
{
                // FSRenderLowResParticles: a particle draw whose blend function the layer can hold is left
                // out of the pool's colour passes (glow included), and only such draws go into the layer and edge passes
                if (fs_lrp_skip || fs_lrp_only)
                {
                    const bool fs_layer_draw = fs_particle_group && FSLowResParticles::layerDraw(params.mBlendFuncSrc, params.mBlendFuncDst);
                    if (fs_layer_draw == fs_lrp_skip)
                    {
                        return true;
                    }
                }
                return false;
}

// renderAlpha, per draw, once its program is picked
bool LLDrawPoolAlpha::fsNoSplatProgram(EWBOITPhase wboit_phase, LLGLSLShader*& target_shader)
{
                    // FSRenderAlphaVBOIT: the splat draws with the program's splat copy, the only one
                    // holding the splat's image atomics; a program without one adds nothing to the splat
                    if (wboit_phase == WBOIT_SPLAT)
                    {
                        target_shader = FSVBOIT::splatProgram(target_shader);
                        if (!target_shader)
                        {
                            return true;
                        }
                    }
                    return false;
}

#define current_shader (LLGLSLShader::sCurBoundShaderPtr) // as lldrawpoolalpha.cpp has it

// renderAlpha, per draw, once its program is bound
bool LLDrawPoolAlpha::fsHairSplit(LLDrawInfo& params, bool& hair_split)
{
                // Two-pass rigged alpha: only plain source-over draws with an FS_HAIR shader
                // are split into core, fringe and depth; the rest are drawn once, stock, in the core pass
                if (mHairPass != HAIR_OFF)
                {
                    static LLStaticHashedString fs_hair_pass("fs_hair_pass");
                    const bool hair_shader = current_shader && current_shader->getUniformLocation(fs_hair_pass) >= 0;
                    hair_split = hair_shader &&
                        params.mBlendFuncSrc == LLRender::BF_SOURCE_ALPHA &&
                        params.mBlendFuncDst == LLRender::BF_ONE_MINUS_SOURCE_ALPHA;
                    if (!hair_split && mHairPass != HAIR_CORE)
                    {
                        return true;
                    }
                    if (hair_shader)
                    {
                        current_shader->uniform1i(fs_hair_pass, hair_split ? (S32)mHairPass : (S32)HAIR_OFF);
                    }
                }
                return false;
}

#undef current_shader

// renderAlpha, after a group's glow pass, in place of the stock rebind of the program it interrupted
void fs_defer_glow_rebind(LLGLSLShader* lastShader, const std::vector<LLDrawInfo*>& emissives, LLGLSLShader*& fs_glow_return,
                          bool& fs_glow_rebind)
{
                    fs_glow_return = lastShader;
                    // renderEmissives bound the soft particle depth, on the last unit (as FSSoftParticles::apply
                    // picks it): a full rebind only when the interrupted program's own samplers reach that unit
                    //fs_glow_rebind = sFSSoftGroup && !emissives.empty();
                    const S32 fs_soft_unit = llmin(gGLManager.mNumTextureImageUnits, (S32)LL_NUM_TEXTURE_LAYERS) - 1;
                    fs_glow_rebind = sFSSoftGroup && !emissives.empty() && lastShader->mActiveTextureChannels > fs_soft_unit;
}
