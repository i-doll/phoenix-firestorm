/**
 * @file fsdrawpool.cpp
 * @brief LLRenderPass's Firestorm code (fade-in and skin SSS uniforms, palette uploads once per program or
 * into the palette buffer), kept out of lldrawpool.cpp, and LLDrawPoolAvatar's (shadow pass detail, impostor
 * depth and fade out), kept out of lldrawpoolavatar.cpp.
 *
 * $LicenseInfo:firstyear=2026&license=viewerlgpl$
 * Phoenix Firestorm Viewer Source Code
 * Copyright (C) 2010, Linden Research, Inc.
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

#include "fsrender/geometry/fsdrawpool.h"

#include "lldrawpool.h"
#include "lldrawpoolavatar.h"
#include "lldrawpoolbump.h"

#include "llappviewer.h" // gFrameTimeSeconds
#include "llframetimer.h"
#include "llgl.h"
#include "llglslshader.h"
#include "llrender.h"
#include "llspatialpartition.h" // LLDrawInfo
#include "llviewercontrol.h"
#include "llviewershadermgr.h"
#include "llvoavatar.h"
#include "pipeline.h"
#include "fsrender/geometry/fsskinpalettebuffer.h"
#include "fsrender/geometry/fsskinonce.h"
#include "fsrender/gbuffer/fsmotionvectors.h" // FSRenderMotionVectorsObjects: impostor cards
#include "fsavatarweather.h" // Weather

extern bool gCubeSnapshot; // FSRenderFadeLOD

// Skin SSS (FSRenderSkinSSS): which rigged batches don't mark their pixels as avatar skin. An
// animesh (attached ears, tails, wings) never does; with FSRenderSkinBakesOnly only faces showing one of
// the avatar's bakes (Bakes on Mesh) do, so mesh clothing, hair and jewellery stay out whatever their colour.
// static
bool LLRenderPass::fsSkinExcluded(const LLDrawInfo& params)
{
    static LLCachedControl<bool> skin_sss(gSavedSettings, "FSRenderSkinSSS", false);
    static LLCachedControl<bool> bakes_only(gSavedSettings, "FSRenderSkinBakesOnly", true);
    if (!skin_sss)
    {
        return false;
    }
    const LLVOAvatar* avatar = params.mAvatar.get();
    if (avatar && avatar->isControlAvatar())
    {
        return true;
    }
    return bakes_only && !params.mFSSkinBake;
}

// The rigged g-buffer programs take the skin bias back off through fs_skin_exclude (LLShaderMgr::loadShaderFile).
// Set for every rigged batch, so no value is left over from another batch of the same palette or program.
// static
void LLRenderPass::fsApplySkinExclude(const LLDrawInfo& params)
{
    static LLCachedControl<bool> skin_sss(gSavedSettings, "FSRenderSkinSSS", false);
    if (!skin_sss || params.mAvatar.isNull())
    {
        return;
    }
    LLGLSLShader* shader = LLGLSLShader::sCurBoundShaderPtr;
    if (!shader)
    {
        return;
    }
    const F32 exclude = fsSkinExcluded(params) ? 1.f : 0.f;

    // Runs of batches share the value, so the program is only touched when the value or the program
    // changes (once a frame at least, in case a program was rebuilt and lost it)
    static LLGLSLShader* last_shader = nullptr;
    static F32 last_exclude = 0.f;
    static U32 last_frame = 0;
    const U32 frame = LLFrameTimer::getFrameCount();
    if (shader == last_shader && exclude == last_exclude && frame == last_frame)
    {
        return;
    }
    last_shader = shader;
    last_exclude = exclude;
    last_frame = frame;
    static LLStaticHashedString s_skin_exclude("fs_skin_exclude");
    shader->uniform1f(s_skin_exclude, exclude);
}

// static
void LLRenderPass::fsApplyAvatarWeather(const LLDrawInfo& params)
{
    fsApplyAvatarWeather(params.mFSWeatherAvatar.get(), params.mFSWeatherFace);
}

// static
void LLRenderPass::fsApplyAvatarWeather(const LLVOAvatar* avatar, bool face)
{
    LLGLSLShader* shader = LLGLSLShader::sCurBoundShaderPtr;
    if (!shader)
    {
        return;
    }
    // world draws (no avatar) must not touch the singleton: getInstance() locks a mutex, and this runs for every draw
    S32 slot = 0;
    if (avatar)
    {
        const FSAvatarWeather& weather = FSAvatarWeather::fast();
        slot = weather.anyWeather() ? weather.slot(avatar) : 0;
        if (slot != 0)
        {
            weather.bindSnow(*shader, true); // every avatar draw: the units may have been taken since; cheap when bound
            if (face)
            {
                slot |= (S32)(FS_GDD_WEATHER_FACE_BIT >> FS_GDD_WEATHER_SLOT_SHIFT); // 64, as the GPU-driven records pass it
            }
        }
    }

    // Cached like fs_skin_exclude: world draws (slot 0) touch a program once a frame at most
    static LLGLSLShader* last_shader = nullptr;
    static S32 last_slot = 0;
    static U32 last_frame = 0;
    static F32 last_view[16] = {};
    const U32 frame = LLFrameTimer::getFrameCount();
    // the view only matters with a slot; a mirror or probe pass may change it within the frame
    const bool view_changed = slot != 0 && memcmp(last_view, gGLModelView, sizeof(last_view)) != 0;
    if (shader == last_shader && slot == last_slot && frame == last_frame && !view_changed)
    {
        return;
    }
    last_shader = shader;
    last_slot = slot;
    last_frame = frame;
    static LLStaticHashedString s_av_slot("fs_av_slot");
    shader->uniform1i(s_av_slot, slot);
    if (slot == 0)
    {
        FSAvatarWeather::fast().bindSnow(*shader, false); // the snow's samplers on their own units, off
    }
    else
    {
        // fsAvatarWeatherF.glsl turns the avatar's up (agent space) to eye space with it, as its normals are
        memcpy(last_view, gGLModelView, sizeof(last_view));
        static LLStaticHashedString s_av_view("fs_av_view");
        shader->uniformMatrix4fv(s_av_view, 1, GL_FALSE, gGLModelView);
    }
}

// static
void LLRenderPass::fsApplyAvatarWeatherView()
{
    if (LLGLSLShader* shader = LLGLSLShader::sCurBoundShaderPtr)
    {
        static LLStaticHashedString s_av_view("fs_av_view");
        shader->uniformMatrix4fv(s_av_view, 1, GL_FALSE, gGLModelView);
        FSAvatarWeather::instance().bindSnow(*shader, true); // the records carry the slots
    }
}
// Fade-in (FSRenderFadeIn): an object's batches carry the time its faces were first
// batched for as long as it fades in (LLVolumeGeometryManager::registerFace); the world programs
// dissolve it into view with a screen-door pattern (fsFadeInF.glsl) as this falls from 1 to 0
// static
F32 LLRenderPass::fsFadeInHidden(const LLDrawInfo& params)
{
    if (params.mFSFadeStart < 0.f)
    {
        return 0.f;
    }
    static LLCachedControl<F32> fade_time(gSavedSettings, "FSRenderFadeInTime", 0.6f);
    const F32 duration = fade_time;
    const F32 elapsed = (F32)gFrameTimeSeconds - params.mFSFadeStart;
    // FSRenderFadeLOD: a batch of an object's old shape shows where its new shape is still hidden, given
    // as minus that part (never 0, which would show it whole)
    if (params.mFSFadeOut)
    {
        if (duration <= 0.f || elapsed >= duration)
        {
            return -1.e-4f;
        }
        const F32 x = llmax(elapsed, 0.f) / duration;
        return -llmax(1.f - x * x * (3.f - 2.f * x), 1.e-4f);
    }
    if (duration <= 0.f || elapsed >= duration)
    {
        return 0.f;
    }
    const F32 x = llmax(elapsed, 0.f) / duration;
    return 1.f - x * x * (3.f - 2.f * x); // smoothstep: eases in and out of the dissolve
}

// static
void LLRenderPass::fsApplyFadeIn(const LLDrawInfo& params)
{
    static LLCachedControl<bool> fade_in(gSavedSettings, "FSRenderFadeIn", false);
    if (!fade_in)
    {
        return;
    }
    LLGLSLShader* shader = LLGLSLShader::sCurBoundShaderPtr;
    if (!shader)
    {
        return;
    }
    const F32 hidden = fsFadeInHidden(params);

    // Nearly every batch leaves it at 0, so the program is only touched when the value or the
    // program changes (once a frame at least, in case a program was rebuilt and lost it)
    static LLGLSLShader* last_shader = nullptr;
    static F32 last_hidden = 0.f;
    static U32 last_frame = 0;
    const U32 frame = LLFrameTimer::getFrameCount();
    if (shader == last_shader && hidden == last_hidden && frame == last_frame)
    {
        return;
    }
    last_shader = shader;
    last_hidden = hidden;
    last_frame = frame;
    shader->uniform1f(LLShaderMgr::FS_FADE_HIDE, hidden);
}

// Whether the bound program already has palette build `serial` (LLGLSLShader::mFSPaletteSerial);
// records it as uploaded otherwise. Serials are unique per build and kept while the joints don't move.
static inline bool fs_palette_uploaded(U32 serial)
{
    LLGLSLShader* shader = LLGLSLShader::sCurBoundShaderPtr;
    if (serial != 0 && shader->mFSPaletteSerial == serial)
    {
        return true;
    }
    shader->mFSPaletteSerial = serial;
    return false;
}

// Uploads a palette to the bound program unless it has this build already, or with
// FSPerfRiggedPaletteBuffer writes it into this frame's palette buffer (once) and binds its range
void fs_upload_palette(const LLVOAvatar::MatrixPaletteCache& mpc, U32 count, const LLVOAvatar* avatar,
                       const LLMeshSkinInfo* skin)
{
    FSSkinOnce::noteSkin(avatar, skin, mpc.mFSBuildSerial); // FSRenderSkinOnce: the palette the next draws use
    if (FSSkinPaletteBuffer::active())
    {
        FSSkinPaletteBuffer::bind(mpc.mFSBuildSerial, mpc.mGLMp.data(), count, mpc.mSkinOrigin);
        return;
    }
    if (!fs_palette_uploaded(mpc.mFSBuildSerial))
    {
        LLGLSLShader::sCurBoundShaderPtr->uniformMatrix3x4fv(LLViewerShaderMgr::AVATAR_MATRIX,
            count,
            false,
            (GLfloat*)&(mpc.mGLMp[0]));
        LLGLSLShader::sCurBoundShaderPtr->uniform1i(LLViewerShaderMgr::AVATAR_MATRIX_SIZE, count);
        LLGLSLShader::sCurBoundShaderPtr->uniform3fv(LLViewerShaderMgr::SKIN_ORIGIN, 1, mpc.mSkinOrigin.mV);
    }
}

// Skip setting up avatar shadow passes disabled by RenderAvatarShadowDetail.
S32 fsAvatarShadowDetail()
{
    static LLCachedControl<S32> detail(gSavedSettings, "RenderAvatarShadowDetail", 2);
    return llclamp((S32)detail, 0, 2);
}

S32 fsAvatarShadowPass(S32 pass)
{
    // With detail 1 the second pass is the mask, not the disabled blend pass.
    return fsAvatarShadowDetail() == 1 && pass == LLDrawPoolAvatar::SHADOW_PASS_AVATAR_ALPHA_BLEND
        ? LLDrawPoolAvatar::SHADOW_PASS_AVATAR_ALPHA_MASK : pass;
}

// FSRenderImpostorDepth: the impostor's depth buffer, on a unit past the program's own
// (LLDrawPoolAvatar::renderAvatars)
// static
void LLDrawPoolAvatar::fsRenderImpostor(LLVOAvatar* avatarp)
{
    static LLCachedControl<bool> fs_impostor_depth(gSavedSettings, "FSRenderImpostorDepth", false);
    static LLStaticHashedString s_imp_depth_map("fs_impostor_depth");
    static LLStaticHashedString s_imp_depth("fs_imp_depth");
    S32 fs_depth_unit = -1;
    if (sVertexProgram && sVertexProgram->getUniformLocation(s_imp_depth) >= 0)
    {
        const S32 unit = sVertexProgram->mActiveTextureChannels;
        if (fs_impostor_depth && LLPipeline::sRenderDeferred && !LLPipeline::sReflectionRender && !LLPipeline::sShadowRender &&
            avatarp->mImpostor.isComplete() && avatarp->mImpostor.getDepth() && avatarp->mFSImpostorDistance > 0.f &&
            unit < llmin(gGLManager.mNumTextureImageUnits, (S32)LL_NUM_TEXTURE_LAYERS))
        {
            gGL.getTexUnit(unit)->bindManual(LLTexUnit::TT_TEXTURE, avatarp->mImpostor.getDepth());
            sVertexProgram->uniform1i(s_imp_depth_map, unit);
            sVertexProgram->uniform4f(s_imp_depth, avatarp->mFSImpostorDepthAB.mV[0], avatarp->mFSImpostorDepthAB.mV[1],
                                      avatarp->mFSImpostorDistance, 1.f);
            fs_depth_unit = unit;
        }
        else
        {
            sVertexProgram->uniform4f(s_imp_depth, 0.f, 0.f, 0.f, 0.f);
        }
    }
    avatarp->renderImpostor(avatarp->getMutedAVColor(), sDiffuseChannel);
    if (fs_depth_unit >= 0)
    {
        sVertexProgram->uniform4f(s_imp_depth, 0.f, 0.f, 0.f, 0.f);
        gGL.getTexUnit(fs_depth_unit)->unbind(LLTexUnit::TT_TEXTURE);
    }
    // FSRenderMotionVectorsObjects: the card's own motion (a no-op outside the main view's G-buffer)
    if (LLPipeline::sRenderDeferred)
    {
        FSMotionVectors::noteImpostorDraw(avatarp, fs_depth_unit >= 0);
    }
}

// FSRenderFadeLOD: an avatar the rank cut just turned from impostor to fully drawn
// keeps its impostor for a moment, dissolving away over it (impostorF.glsl), instead of the
// sprite vanishing in one frame. The main view's G-buffer pass only.
// static
void LLDrawPoolAvatar::fsRenderImpostorFadeOut(LLVOAvatar* avatarp, bool impostor, S32 normal_channel, S32 specular_channel)
{
    if (!impostor && sVertexProgram == &gDeferredImpostorProgram && !LLPipeline::sReflectionRender &&
        !LLPipeline::sShadowRender && !LLPipeline::sImpostorRender && !gCubeSnapshot &&
        avatarp->mImpostor.isComplete() && LLVOAvatar::AOA_NORMAL == avatarp->getOverallAppearance())
    {
        const F32 fade = avatarp->fsImpostorFadeOut();
        if (fade > 0.f)
        {
            static LLStaticHashedString s_impostor_fade("fs_impostor_fade");
            const U32 num_tex = avatarp->mImpostor.getNumTextures();
            if (normal_channel > -1 && num_tex >= 3)
            {
                avatarp->mImpostor.bindTexture(2, normal_channel);
            }
            if (specular_channel > -1 && num_tex >= 2)
            {
                avatarp->mImpostor.bindTexture(1, specular_channel);
            }
            sVertexProgram->uniform1f(s_impostor_fade, fade);
            avatarp->renderImpostor(avatarp->getMutedAVColor(), sDiffuseChannel);
            sVertexProgram->uniform1f(s_impostor_fade, 0.f);
            FSMotionVectors::noteImpostorDraw(avatarp, false);
        }
    }
}

// LLDrawPoolGlow::renderPostDeferred: Glow writes alpha only, and a reflection probe's cube maps have no alpha (R11G11B10 or RGB8):
// in a probe face this drew every glowing batch for nothing
// (true: renderPostDeferred returns)
bool fsSkipGlowInCubeSnapshot()
{
    extern bool gCubeSnapshot;
    if (gCubeSnapshot)
    {
        return true;
    }
    return false;
}

// LLDrawPoolBump::renderDeferred: Skip repeated alpha cutoff and bump binds
void FSBumpBinds::bind(LLDrawInfo& params, S32 bump_channel)
{
    if (params.mAlphaMaskCutoff != lastAlpha)
    {
        lastAlpha = params.mAlphaMaskCutoff;
        LLGLSLShader::sCurBoundShaderPtr->setMinimumAlpha(lastAlpha);
    }

    if (params.mBump != lastBump || params.mTexture.get() != lastBumpTex)
    {
        lastBump = params.mBump;
        lastBumpTex = params.mTexture.get();
        LLDrawPoolBump::bindBumpMap(params, bump_channel);
    }
}
