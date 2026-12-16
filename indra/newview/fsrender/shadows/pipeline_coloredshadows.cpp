/**
 * @file pipeline_coloredshadows.cpp
 * @brief Rendering pipeline: coloured shadows and shadow geometry. Split from pipeline.cpp (2026-12-03, render-architecture), code moved unchanged.
 *
 * $LicenseInfo:firstyear=2005&license=viewerlgpl$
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

#include "fsrender/core/pipeline_internal.h"

// ---- pipeline.cpp lines 6785-7124 (from LLPipeline::fsGetNearbyLights) ----
// </FS:Trish>

// <FS:Trish> FSRenderVolumetricFog
void LLPipeline::fsGetNearbyLights(std::vector<LLDrawable*>& out) const
{
    out.clear();
    out.reserve(mNearbyLights.size());
    for (const Light& light : mNearbyLights)
    {
        if (light.drawable.notNull())
        {
            out.push_back(light.drawable.get());
        }
    }
}
// </FS:Trish>

// <FS:Trish> Coloured shadows (FSRenderColoredShadows). Sunlight through alpha-blended surfaces
// is tinted by their colour and opacity. Sun cascades 0-1 each get an RGBA8 colour map sharing
// the cascade's shadow depth buffer. While the cascade renders, the alpha-blended casters are
// drawn into it with multiplicative blending over a white clear, depth tested against the opaque
// casters and never writing depth, so only translucent surfaces in front of the nearest opaque
// caster count. The soften pass (fsColoredShadowF.glsl) multiplies the sunlight by the map.
// With the setting on, these casters stop going into the depth of cascades 0-1 through
// RenderAlphaBlendShadows, so the glass tints instead of blocking.

// Called by generateSunShadow before each sun cascade: allocates or re-shares the cascade's
// colour target when needed, and says whether renderShadow should draw coloured casters for it.
bool LLPipeline::prepareColoredShadowCascade(U32 cascade)
{
    static LLCachedControl<bool> colored_shadows(gSavedSettings, "FSRenderColoredShadows", false);

    if (cascade >= FS_COLORED_SHADOW_CASCADES || gCubeSnapshot || mRT != &mMainRT)
    {
        return false;
    }

    LLRenderTarget& target = mColoredShadowTarget[cascade];
    if (!colored_shadows || !gFSColoredShadowShaders || !sRenderDeferred || RenderShadowDetail <= 0)
    {
        if (target.isComplete())
        {
            releaseColoredShadowTarget(cascade);
        }
        return false;
    }

    LLRenderTarget& shadow = mRT->shadow[cascade];
    const U32 depth = shadow.getDepth();
    if (!depth || shadow.isBoundInStack())
    {
        return false;
    }

    if (!target.isComplete() || mColoredShadowDepth[cascade] != depth ||
        target.getWidth() != shadow.getWidth() || target.getHeight() != shadow.getHeight())
    {
        releaseColoredShadowTarget(cascade);
        if (!target.allocate(shadow.getWidth(), shadow.getHeight(), GL_RGBA8))
        {
            LL_WARNS_ONCE("Rendering") << "Could not allocate the coloured shadow targets, shadows stay grey" << LL_ENDL;
            releaseColoredShadowTarget(cascade);
            return false;
        }
        // depth tested against the opaque casters of this cascade, never written
        shadow.shareDepthBuffer(target);
        mColoredShadowDepth[cascade] = depth;
    }
    return true;
}

// Called by renderShadow after the opaque and alpha masked casters of a cascade that
// prepareColoredShadowCascade accepted, with the cascade's matrices and render map in place.
// Also by a projector's shadow pass that fsBeginSpotColoredShadow accepted (mFSSpotColoredSlot).
void LLPipeline::renderColoredShadowCasters()
{
    if (mFSSpotColoredSlot >= 0 && mFSSpotColoredSlot < (S32)FS_MAX_SPOT_SHADOWS)
    {
        const U32 slot = (U32)mFSSpotColoredSlot;
        mFSSpotColoredDrawn[slot] = drawColoredShadowCasters(mFSSpotColoredTarget[slot]);
        return;
    }
    if (mColoredShadowCascade < 0 || mColoredShadowCascade >= (S32)FS_COLORED_SHADOW_CASCADES)
    {
        return;
    }
    const U32 cascade = (U32)mColoredShadowCascade;
    if (drawColoredShadowCasters(mColoredShadowTarget[cascade]))
    {
        mColoredShadowFrame[cascade] = LLFrameTimer::getFrameCount();
    }
}

// Draws the source-over alpha-blended casters of the current shadow pass into target, whose
// depth is the pass's shadow depth. False when there are none (the map then reads as white).
bool LLPipeline::drawColoredShadowCasters(LLRenderTarget& target, LLDrawInfo** casters_begin, LLDrawInfo** casters_end)
{
    auto* begin = casters_begin ? casters_begin : beginRenderMap(LLRenderPass::PASS_ALPHA);
    auto* end = casters_begin ? casters_end : endRenderMap(LLRenderPass::PASS_ALPHA);
    if (begin == end || !target.isComplete())
    {   // nothing translucent in this pass: its map isn't marked as drawn and reads as white
        return false;
    }

    LL_PROFILE_ZONE_SCOPED_CATEGORY_PIPELINE;
    LL_PROFILE_GPU_ZONE("shadow colored casters");

    static LLCachedControl<F32> absorption_setting(gSavedSettings, "FSRenderColoredShadowAbsorption", 0.25f);
    static const LLStaticHashedString s_absorption("colored_shadow_absorption");
    const F32 absorption = llclamp((F32)absorption_setting, 0.f, 1.f);
    const S32 sun_up = LLEnvironment::instance().getIsSunUp() ? 1 : 0;
    const U32 target_width = target.getWidth();

    target.bindTarget();
    gGL.setColorMask(true, true);
    static const GLfloat white[] = { 1.f, 1.f, 1.f, 1.f };   // nothing filtered yet
    glClearBufferfv(GL_COLOR, 0, white);

    {
        LLGLDepthTest depth(GL_TRUE, GL_FALSE, GL_LEQUAL);
        LLGLEnable blend(GL_BLEND);
        gGL.blendFunc(LLRender::BF_ZERO, LLRender::BF_SOURCE_COLOR); // dst *= transmittance
        gGL.setColorMask(true, false);

        gGL.loadMatrix(gGLModelView);
        gGLLastMatrix = NULL;

        LLGLSLShader* bound = nullptr;
        auto bind_caster = [&](LLGLSLShader& program, bool rigged)
        {
            LLGLSLShader* want = rigged && program.mRiggedVariant ? program.mRiggedVariant : &program;
            if (bound != want)
            {
                program.bind(rigged);
                LLGLSLShader::sCurBoundShaderPtr->uniform1i(LLShaderMgr::SUN_UP_FACTOR, sun_up);
                LLGLSLShader::sCurBoundShaderPtr->uniform1f(LLShaderMgr::DEFERRED_SHADOW_TARGET_WIDTH, (F32)target_width);
                LLGLSLShader::sCurBoundShaderPtr->uniform1f(s_absorption, absorption);
                bound = want;
            }
        };

        for (S32 pass = 0; pass < 2; ++pass)
        {
            const bool rigged = pass == 1;
            const LLVOAvatar* last_avatar = nullptr;
            U64 last_mesh_id = 0;
            bool skip_last_skin = false;
            const LLVOAvatar* last_avatar_gltf = nullptr;
            U64 last_mesh_id_gltf = 0;
            bool skip_last_skin_gltf = false;
            LLFetchedGLTFMaterial* last_mat_gltf = nullptr;
            LLViewerTexture* last_tex_gltf = nullptr;

            for (LLCullResult::drawinfo_iterator i = begin; i != end; )
            {
                LLDrawInfo* params = *i;
                LLCullResult::increment_iterator(i, end);

                if (rigged != (params->mAvatar != nullptr))
                {
                    continue;
                }
                if (rigged && fsShadowSkipsAvatar(params->mAvatar)) continue; // <FS:Trish/> FSRenderAvatarShadowCascades: no tint where the avatar casts no depth

                // Only plain source-over blending filters light: additive and other custom blends
                // (glow, light beams) don't, and a legacy material in this pass for another reason
                // keeps something other than opacity in its diffuse alpha (as for WBOIT).
                const bool source_over = params->mBlendFuncSrc == LLRender::BF_SOURCE_ALPHA &&
                    params->mBlendFuncDst == LLRender::BF_ONE_MINUS_SOURCE_ALPHA &&
                    (!params->mMaterial || params->mGLTFMaterial ||
                     (params->mShaderMask & 0x3) == LLMaterial::DIFFUSE_ALPHA_MODE_BLEND);
                if (!source_over)
                {
                    continue;
                }

                if (params->mGLTFMaterial)
                {
                    bind_caster(gFSColoredShadowPBRProgram, rigged);
                    if (rigged)
                    {
                        LLRenderPass::pushRiggedGLTFBatch(*params, last_avatar_gltf, last_mesh_id_gltf, skip_last_skin_gltf, last_mat_gltf, last_tex_gltf);
                    }
                    else
                    {
                        LLRenderPass::pushGLTFBatch(*params, last_mat_gltf, last_tex_gltf);
                    }
                }
                else
                {
                    bind_caster(gFSColoredShadowProgram, rigged);
                    last_mat_gltf = nullptr; // pushBatch clobbers texture units
                    last_tex_gltf = nullptr;
                    if (!rigged || mSimplePool->uploadMatrixPalette(params->mAvatar, params->mSkinInfo, last_avatar, last_mesh_id, skip_last_skin))
                    {
                        mSimplePool->pushBatch(*params, true, true);
                    }
                }
            }
        }

        gGL.loadMatrix(gGLModelView);
        gGLLastMatrix = NULL;
        gGL.setSceneBlendType(LLRender::BT_ALPHA);
    }

    target.flush(); // back to the cascade's or projector's shadow map
    return true;
}

// From bindShadowMaps: the colour maps of programs built with FS_COLORED_SHADOW (the soften
// program). A map not drawn for the main camera this frame is read as white.
void LLPipeline::bindColoredShadowMaps(LLGLSLShader& shader)
{
    if (shader.getTextureChannel(LLShaderMgr::FS_COLORED_SHADOW_MAP0) < 0 &&
        shader.getTextureChannel(LLShaderMgr::FS_COLORED_SHADOW_MAP1) < 0)
    {
        return;
    }

    static const LLStaticHashedString s_valid("colored_shadow_valid");
    const U32 frame = LLFrameTimer::getFrameCount();
    F32 valid[FS_COLORED_SHADOW_CASCADES] = {};
    for (U32 k = 0; k < FS_COLORED_SHADOW_CASCADES; ++k)
    {
        LLRenderTarget& target = mColoredShadowTarget[k];
        const bool drawn = !gCubeSnapshot && mRT == &mMainRT && target.isComplete() && mColoredShadowFrame[k] == frame;
        const S32 channel = shader.enableTexture(LLShaderMgr::FS_COLORED_SHADOW_MAP0 + k);
        if (channel < 0)
        {
            continue;
        }
        if (drawn)
        {
            gGL.getTexUnit(channel)->bind(&target);
            gGL.getTexUnit(channel)->activate(); // enableTexture may have left it inactive (sFSLazyTextureEnable)
            gGL.getTexUnit(channel)->setTextureFilteringOption(LLTexUnit::TFO_BILINEAR);
            gGL.getTexUnit(channel)->setTextureAddressMode(LLTexUnit::TAM_CLAMP);
            valid[k] = 1.f;
        }
        else
        {
            gGL.getTexUnit(channel)->bindFast(LLViewerFetchedTexture::sWhiteImagep);
        }
    }
    shader.uniform2f(s_valid, valid[0], valid[1]);
}

void LLPipeline::releaseColoredShadowTarget(U32 cascade)
{
    if (cascade < FS_COLORED_SHADOW_CASCADES)
    {
        mColoredShadowTarget[cascade].release();
        mColoredShadowDepth[cascade] = 0;
        mColoredShadowFrame[cascade] = 0;
    }
}
// </FS:Trish>

void LLPipeline::renderGeomShadow(LLCamera& camera)
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_PIPELINE;
    LL_PROFILE_GPU_ZONE("renderGeomShadow");
    U32 cur_type = 0;

    // <FS:Trish> Weather: no face culling in the shelter map (terrain, trees)
    //LLGLEnable cull(GL_CULL_FACE);
    LLGLEnable cull(sShelterRender ? 0 : GL_CULL_FACE);
    // </FS:Trish>

    LLVertexBuffer::unbind();

    pool_set_t::iterator iter1 = mPools.begin();

    while ( iter1 != mPools.end() )
    {
        LLDrawPool *poolp = *iter1;

        cur_type = poolp->getType();

        pool_set_t::iterator iter2 = iter1;
        // <FS:Trish> FSPerfShadowStaticCache: terrain goes with the static casters
        //if (hasRenderType(poolp->getType()) && poolp->getNumShadowPasses() > 0)
        if (hasRenderType(poolp->getType()) && poolp->getNumShadowPasses() > 0 && fsShadowPoolAllowed(cur_type))
        // </FS:Trish>
        {
            poolp->prerender() ;

            gGLLastMatrix = NULL;
            gGL.loadMatrix(gGLModelView);

            for( S32 i = 0; i < poolp->getNumShadowPasses(); i++ )
            {
                LLVertexBuffer::unbind();
                poolp->beginShadowPass(i);
                for (iter2 = iter1; iter2 != mPools.end(); iter2++)
                {
                    LLDrawPool *p = *iter2;
                    if (p->getType() != cur_type)
                    {
                        break;
                    }

                    p->renderShadow(i);
                }
                poolp->endShadowPass(i);
                LLVertexBuffer::unbind();
            }
        }
        else
        {
            // Skip all pools of this type
            for (iter2 = iter1; iter2 != mPools.end(); iter2++)
            {
                LLDrawPool *p = *iter2;
                if (p->getType() != cur_type)
                {
                    break;
                }
            }
        }
        iter1 = iter2;
        stop_glerror();
    }

    gGLLastMatrix = NULL;
    gGL.loadMatrix(gGLModelView);
}


static U32 sIndicesDrawnCount = 0;

void LLPipeline::addTrianglesDrawn(S32 index_count)
{
    sIndicesDrawnCount += index_count;
}

void LLPipeline::recordTrianglesDrawn()
{
    assertInitialized();
    U32 count = sIndicesDrawnCount / 3;
    sIndicesDrawnCount = 0;
    add(LLStatViewer::TRIANGLES_DRAWN, LLUnits::Triangles::fromValue(count));
}
