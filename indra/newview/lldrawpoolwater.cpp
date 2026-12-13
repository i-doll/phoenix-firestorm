/**
 * @file lldrawpoolwater.cpp
 * @brief LLDrawPoolWater class implementation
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

#include "fsrender/environment/fswaterppr.h" // <FS:Trish/> FSRenderWaterPPR
#include "llfeaturemanager.h"
#include "lldrawpoolwater.h"

#include "llviewercontrol.h"
#include "lldir.h"
#include "llerror.h"
#include "m3math.h"
#include "llrender.h"

#include "llagent.h"        // for gAgent for getRegion for getWaterHeight
#include "llcubemap.h"
#include "lldrawable.h"
#include "llface.h"
#include "llsky.h"
#include "llviewertexturelist.h"
#include "llviewerregion.h"
#include "llvowater.h"
#include "llworld.h"
#include "pipeline.h"
#include "llviewershadermgr.h"
#include "llenvironment.h"
#include "llsettingssky.h"
#include "llsettingswater.h"
#include "fsrender/environment/fswaterripples.h" // <FS:Trish/> FSRenderWaterRipples
#include "fsrender/environment/fsshoreswells.h" // <FS:Trish/> FSRenderShoreSwells
#include "idweatherrender.h" // <ID:Weather/>

bool LLDrawPoolWater::sSkipScreenCopy = false;
bool LLDrawPoolWater::sNeedsReflectionUpdate = true;
bool LLDrawPoolWater::sNeedsDistortionUpdate = true;
F32 LLDrawPoolWater::sWaterFogEnd = 0.f;

extern bool gCubeSnapshot;

LLDrawPoolWater::LLDrawPoolWater() : LLFacePool(POOL_WATER)
{
    // <FS:Zi> Render speedup for water parameters
    gSavedSettings.getControl("RenderWaterMipNormal")->getCommitSignal()->connect(boost::bind(&LLDrawPoolWater::onRenderWaterMipNormalChanged, this));
    onRenderWaterMipNormalChanged();
    // </FS:Zi>
}

LLDrawPoolWater::~LLDrawPoolWater()
{
}

void LLDrawPoolWater::setTransparentTextures(const LLUUID& transparentTextureId, const LLUUID& nextTransparentTextureId)
{
    LLSettingsWater::ptr_t pwater = LLEnvironment::instance().getCurrentWater();
    mWaterImagep[0] = LLViewerTextureManager::getFetchedTexture(!transparentTextureId.isNull() ? transparentTextureId : pwater->GetDefaultTransparentTextureAssetId());
    mWaterImagep[1] = LLViewerTextureManager::getFetchedTexture(!nextTransparentTextureId.isNull() ? nextTransparentTextureId : (!transparentTextureId.isNull() ? transparentTextureId : pwater->GetDefaultTransparentTextureAssetId()));
    mWaterImagep[0]->addTextureStats(1024.f*1024.f);
    mWaterImagep[1]->addTextureStats(1024.f*1024.f);
}

void LLDrawPoolWater::setOpaqueTexture(const LLUUID& opaqueTextureId)
{
    LLSettingsWater::ptr_t pwater = LLEnvironment::instance().getCurrentWater();
    mOpaqueWaterImagep = LLViewerTextureManager::getFetchedTexture(opaqueTextureId);
    mOpaqueWaterImagep->addTextureStats(1024.f*1024.f);
}

void LLDrawPoolWater::setNormalMaps(const LLUUID& normalMapId, const LLUUID& nextNormalMapId)
{
    LLSettingsWater::ptr_t pwater = LLEnvironment::instance().getCurrentWater();
    mWaterNormp[0] = LLViewerTextureManager::getFetchedTexture(!normalMapId.isNull() ? normalMapId : pwater->GetDefaultWaterNormalAssetId());
    mWaterNormp[1] = LLViewerTextureManager::getFetchedTexture(!nextNormalMapId.isNull() ? nextNormalMapId : (!normalMapId.isNull() ? normalMapId : pwater->GetDefaultWaterNormalAssetId()));
    mWaterNormp[0]->addTextureStats(1024.f*1024.f);
    mWaterNormp[1]->addTextureStats(1024.f*1024.f);
}

void LLDrawPoolWater::prerender()
{
    mShaderLevel = LLCubeMap::sUseCubeMaps ? LLViewerShaderMgr::instance()->getShaderLevel(LLViewerShaderMgr::SHADER_WATER) : 0;
}

S32 LLDrawPoolWater::getNumPostDeferredPasses()
{
    // <FS:Trish> No water in this view: the pass copied the whole screen (colour and depth) for the water shader
    // and set it up to draw nothing, in the main view and every probe face
    if (mDrawFace.empty())
    {
        return 0;
    }
    // </FS:Trish>
    if (LLViewerCamera::getInstance()->getOrigin().mV[2] < 1024.f)
    {
        return 1;
    }

    return 0;
}

void LLDrawPoolWater::beginPostDeferredPass(S32 pass)
{
    LL_PROFILE_GPU_ZONE("water beginPostDeferredPass")
    gGL.setColorMask(true, true);

    if (LLPipeline::sRenderTransparentWater)
    {
        // copy framebuffer contents so far to a texture to be used for
        // reflections and refractions
        LLGLDepthTest depth(GL_TRUE, GL_TRUE, GL_ALWAYS);

        LLRenderTarget& src = gPipeline.mRT->screen;
        // <FS:Trish> Water copy target sized to the pack being rendered, copied with copyContents
        // LLRenderTarget& depth_src = gPipeline.mRT->deferredScreen;
        //LLRenderTarget& dst = gPipeline.mWaterDis;
        LLRenderTarget& dst = gPipeline.getWaterDisTarget(); // <FS:Trish/> sized to the pack being rendered

        // dst.bindTarget();
        // gCopyDepthProgram.bind();
        //
        // S32 diff_map = gCopyDepthProgram.getTextureChannel(LLShaderMgr::DIFFUSE_MAP);
        // S32 depth_map = gCopyDepthProgram.getTextureChannel(LLShaderMgr::DEFERRED_DEPTH);
        //
        // gGL.getTexUnit(diff_map)->bind(&src);
        // gGL.getTexUnit(depth_map)->bind(&depth_src, true);
        //
        // gPipeline.mScreenTriangleVB->setBuffer();
        // gPipeline.mScreenTriangleVB->drawArrays(LLRender::TRIANGLES, 0, 3);
        //
        // dst.flush();
        dst.copyContents(src, 0, 0, src.getWidth(), src.getHeight(), 0, 0, dst.getWidth(), dst.getHeight(),
                    GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT, GL_NEAREST);
        // </FS:Trish>
    }
}

// <FS:Trish> Shoreline foam: uniforms for fsWaterFoamF.glsl, linked into the water shaders only
// when it is enabled
//
// The foam finds the shoreline from the depth behind the water surface. The water's own depth
// (and the G-buffer's) already holds the alpha drawn below the water line, which writes depth for
// every fragment it draws, even nearly invisible ones, so an invisible or see-through prim at the
// edge made a foam outline. fsCaptureFoamDepth copies the opaque scene's depth (alpha masked
// surfaces included where they are solid) before any alpha, and the foam reads that instead.
// The water's screen-space reflections march against it too, so alpha layers in the water don't
// stop their rays.
static LLRenderTarget* sFSFoamDepth = nullptr; // never destroyed at exit: released with the GL buffers
static bool sFSFoamDepthValid = false;         // captured for the view being rendered

static bool fs_water_foam_enabled()
{
    static LLCachedControl<bool> enabled(gSavedSettings, "FSRenderWaterFoam", false);
    return enabled && LLPipeline::sRenderTransparentWater;
}

// The opaque depth is wanted by the foam
static bool fs_water_opaque_depth_wanted()
{
    return fs_water_foam_enabled();
}

// The opaque depth of this view when it was captured (main view), otherwise the water's own
// copy (probes, mirrors: as before). Same size as the screen either way.
static LLRenderTarget* fs_water_opaque_depth(LLRenderTarget& water_dis)
{
    return (sFSFoamDepthValid && sFSFoamDepth) ? sFSFoamDepth : &water_dis;
}

// <FS:Trish> The waves' scroll for waterV.glsl: direction times time, in double precision and
// wrapped to the normal maps' repeat. Done there in floats from the raw session time, it
// stuttered and broke up into blocks after a few hours. For the water and its screen-space
// reflections (renderSSR), which must see the same waves.
static void fs_set_wave_scroll(LLGLSLShader& shader, const LLSettingsWater::ptr_t& pwater)
{
    static LLStaticHashedString s_wave_scroll("fs_wave_scroll");
    static LLStaticHashedString s_wave_scroll2("fs_wave_scroll2");
    const F64 wave_time = LLFrameTimer::getElapsedSeconds() * 0.5; // phase_time, unrounded
    const LLVector2 dir1 = pwater->getWave1Dir();
    const LLVector2 dir2 = pwater->getWave2Dir();
    auto scroll = [wave_time](F32 dir, F64 rate)
    {
        const F64 v = (F64)dir * wave_time * rate;
        return (F32)(v - floor(v));
    };
    shader.uniform4f(s_wave_scroll, scroll(dir1.mV[0], 0.055), scroll(dir1.mV[1], 0.055),
                     scroll(dir2.mV[0], 0.13), scroll(dir2.mV[1], 0.13));
    shader.uniform2f(s_wave_scroll2, scroll(dir1.mV[0], 0.1), scroll(dir1.mV[1], 0.1));
}
// </FS:Trish>

// Whether this view will draw any water: the water pass runs and has faces queued
static bool fs_water_will_draw()
{
    LLDrawPool* pool = gPipeline.findPool(LLDrawPool::POOL_WATER);
    return pool && gPipeline.hasRenderType(LLPipeline::RENDER_TYPE_WATER) &&
           !static_cast<LLFacePool*>(pool)->mDrawFace.empty() &&
           pool->getNumPostDeferredPasses() > 0;
}

// static
void LLDrawPoolWater::fsCaptureFoamDepth(LLRenderTarget& src)
{
    sFSFoamDepthValid = false;
    if (!fs_water_opaque_depth_wanted())
    {
        if (sFSFoamDepth && sFSFoamDepth->isComplete())
        {
            fsReleaseFoamDepth(); // nothing reads it any more
        }
        return;
    }
    if (gCubeSnapshot || LLPipeline::sRenderingHUDs || !src.isComplete() || !fs_water_will_draw())
    {
        return;
    }
    LL_PROFILE_GPU_ZONE("fs foam depth copy");
    const U32 width = src.getWidth();
    const U32 height = src.getHeight();
    if (!sFSFoamDepth)
    {
        sFSFoamDepth = new LLRenderTarget();
    }
    if (!sFSFoamDepth->isComplete() || sFSFoamDepth->getWidth() != width || sFSFoamDepth->getHeight() != height)
    {
        sFSFoamDepth->release();
        // depth only: nothing reads a colour attachment (the shadow maps are allocated the same way)
        if (!sFSFoamDepth->allocate(width, height, 0, true))
        {
            sFSFoamDepth->release();
            return;
        }
    }
    sFSFoamDepth->copyContents(src, 0, 0, width, height, 0, 0, width, height, GL_DEPTH_BUFFER_BIT, GL_NEAREST);
    sFSFoamDepthValid = true;
}

// static
void LLDrawPoolWater::fsReleaseFoamDepth()
{
    sFSFoamDepthValid = false;
    if (sFSFoamDepth)
    {
        sFSFoamDepth->release();
    }
}

// <FS:Trish> Agent space is re-based at every region crossing, which shifted the foam and glint
// patterns (hashed from agent space positions) all at once. The global position of the agent space
// origin, wrapped at 4096 m, is added to agent space xy so they keep to the world; they jump only
// where the wrap falls, every 16 regions.
static void fs_bind_water_world_xy(LLGLSLShader* shader)
{
    static LLStaticHashedString s_world_xy("fs_water_world_xy");
    const LLVector3d origin = gAgent.getPosGlobalFromAgent(LLVector3::zero);
    auto wrap = [](F64 v) { const F64 w = fmod(v, 4096.0); return (F32)(w < 0.0 ? w + 4096.0 : w); };
    shader->uniform2f(s_world_xy, wrap(origin.mdV[VX]), wrap(origin.mdV[VY]));
}
// </FS:Trish>

// Returns the texture unit fs_foam_depth was bound on, or -1
static S32 fs_bind_water_foam(LLGLSLShader* shader, LLRenderTarget& water_dis)
{
    static LLCachedControl<F32> width(gSavedSettings, "FSRenderWaterFoamWidth", 0.6f);
    static LLCachedControl<F32> strength(gSavedSettings, "FSRenderWaterFoamStrength", 0.8f);
    static LLCachedControl<bool> detail_setting(gSavedSettings, "FSRenderWaterFoamDetail", true);
    static LLStaticHashedString s_params("fs_foam_params");
    static LLStaticHashedString s_foam_depth("fs_foam_depth");

    // fsWaterFoamF.glsl is also linked for the ripples' churned-water foam, which takes the phase
    // and the detail setting from here with the shoreline foam off too
    if (shader->getUniformLocation(s_params) < 0)
    {
        return -1;
    }
    fs_bind_water_world_xy(shader);
    const F32 detail = detail_setting ? 1.f : 0.f;

    // Wrapped so the phase keeps its precision; the pattern jumps once an hour
    const F32 phase = (F32)fmod(LLFrameTimer::getElapsedSeconds(), 3600.0);
    if (!fs_water_foam_enabled())
    {
        shader->uniform4f(s_params, 0.f, llclamp((F32)width, 0.05f, 5.f), phase, detail); // no shoreline foam
        return -1;
    }
    shader->uniform4f(s_params, llclamp((F32)strength, 0.f, 1.f), llclamp((F32)width, 0.05f, 5.f), phase, detail);

    LLRenderTarget* depth = fs_water_opaque_depth(water_dis);
    const S32 unit = shader->mActiveTextureChannels;
    if (shader->getUniformLocation(s_foam_depth) < 0 || unit >= llmin(gGLManager.mNumTextureImageUnits, (S32)LL_NUM_TEXTURE_LAYERS))
    {
        // no depth to find the shore with: strength 0, or the foam would read whatever the unit holds
        shader->uniform4f(s_params, 0.f, llclamp((F32)width, 0.05f, 5.f), phase, detail);
        return -1;
    }
    shader->uniform1i(s_foam_depth, unit);
    gGL.getTexUnit(unit)->bind(depth, true);
    return unit;
}

// Sun glints: uniforms for fsWaterGlintF.glsl, linked into the water shader only when enabled
static void fs_bind_water_glints(LLGLSLShader* shader)
{
    static LLCachedControl<bool> enabled(gSavedSettings, "FSRenderSunGlints", false);
    static LLCachedControl<F32> intensity(gSavedSettings, "FSRenderSunGlintsIntensity", 1.f);
    static LLCachedControl<F32> density(gSavedSettings, "FSRenderSunGlintsDensity", 1.f);
    static LLStaticHashedString s_params("fs_glint_params");

    if (!enabled || shader->getUniformLocation(s_params) < 0)
    {
        return;
    }
    fs_bind_water_world_xy(shader);

    // The angle one rendered pixel covers at the centre of the view, for the glints' footprint:
    // the render target's height, which is below the window's under dynamic resolution or upscaling
    LLViewerCamera* camera = LLViewerCamera::getInstance();
    const F32 pixel_angle = 2.f * tanf(camera->getView() * 0.5f) / (F32)llmax((S32)gPipeline.mRT->screen.getHeight(), 1);

    // Wrapped so the phase keeps its precision; the pattern jumps once an hour
    const F32 phase = (F32)fmod(LLFrameTimer::getElapsedSeconds(), 3600.0);
    shader->uniform4f(s_params, llclamp((F32)intensity, 0.f, 4.f), llclamp((F32)density, 0.1f, 4.f), phase, pixel_angle);

    // The moon's glade, only while the moon is the light
    static LLCachedControl<F32> glade(gSavedSettings, "FSRenderMoonGlade", 1.f);
    static LLStaticHashedString s_glade("fs_glint_glade");
    LLEnvironment& environment = LLEnvironment::instance();
    F32 glade_strength = 0.f;
    if (glade > 0.f && !environment.getIsSunUp() && environment.getIsMoonUp())
    {
        LLSettingsSky::ptr_t psky = environment.getCurrentSky();
        glade_strength = llclamp((F32)glade, 0.f, 4.f) * (psky ? llclamp((F32)psky->getMoonBrightness(), 0.f, 1.f) : 1.f);
    }
    shader->uniform1f(s_glade, glade_strength);
}
// </FS:Trish>

void LLDrawPoolWater::renderPostDeferred(S32 pass)
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_DRAWPOOL;
    LLGLDisable blend(GL_BLEND);

    gGL.setColorMask(true, true);

    LLColor3 light_diffuse(0, 0, 0);

    LLEnvironment& environment = LLEnvironment::instance();
    LLSettingsWater::ptr_t pwater = environment.getCurrentWater();
    LLSettingsSky::ptr_t   psky   = environment.getCurrentSky();
    // <FS:Beq> FIRE-34590 - Bugsplat Crash typically in startup state, due to null water.
    if (!pwater || !psky)
    {
        LL_WARNS() << "LLDrawPoolWater::renderPostDeferred: water or sky settings not available" << LL_ENDL;
        return;
    }
    // </FS:Beq>
    LLVector3              light_dir       = environment.getLightDirection();
    bool                   sun_up          = environment.getIsSunUp();
    bool                   moon_up         = environment.getIsMoonUp();
    // <FS:Zi> Render speedup for water parameters
    //bool                   has_normal_mips = gSavedSettings.getBOOL("RenderWaterMipNormal");
    bool                   has_normal_mips = mRenderWaterMipNormal;
    bool                   underwater      = LLViewerCamera::getInstance()->cameraUnderWater();
    // LLColor4               fog_color       = LLColor4(pwater->getWaterFogColor(), 0.f); // <FS:Beq/> set but unused
    // LLColor3               fog_color_linear = linearColor3(fog_color); // <FS:Beq/> set but unused

    if (sun_up)
    {
        light_diffuse += psky->getSunlightColor();
    }
    // moonlight is several orders of magnitude less bright than sunlight,
    // so only use this color when the moon alone is showing
    else if (moon_up)
    {
        light_diffuse += psky->getMoonlightColor();
    }

    // Apply magic numbers translating light direction into intensities
    light_dir.normalize();
    F32 ground_proj_sq = light_dir.mV[0] * light_dir.mV[0] + light_dir.mV[1] * light_dir.mV[1];
    if (0.f < light_diffuse.normalize())  // Normalizing a color? Puzzling...
    {
        light_diffuse *= (1.5f + (6.f * ground_proj_sq));
    }

    LLTexUnit::eTextureFilterOptions filter_mode = has_normal_mips ? LLTexUnit::TFO_ANISOTROPIC : LLTexUnit::TFO_POINT;

    LLColor4      specular(sun_up ? psky->getSunlightColor() : psky->getMoonlightColor());
    F32           phase_time = (F32) LLFrameTimer::getElapsedSeconds() * 0.5f;
    LLGLSLShader *shader     = nullptr;

    // One pass, one of two shaders.  Void water and region water share state.
    // There isn't a good reason anymore to really have void water run in a separate pass.
    // It also just introduced a bunch of weird state consistency stuff that we really don't need.
    // Not to mention, re-binding the the same shader and state for that shader is kind of wasteful.
    // - Geenz 2025-02-11
    // select shader
    if (underwater)
    {
        shader = &gUnderWaterProgram;
    }
    else
    {
        shader = &gWaterProgram;
    }

    // <FS:Trish> Water scratch targets are sized to the pack being rendered
    //gPipeline.bindDeferredShader(*shader, nullptr, &gPipeline.mWaterDis);
    LLRenderTarget& water_dis = gPipeline.getWaterDisTarget();
    // <FS:Trish> Interactive ripples: one simulation step a frame for the main view, before the
    // water shader is bound (it binds its own program and targets). Only when water is in view:
    // with none queued, nothing would show the ripples, and after a pause of over a second the
    // simulation starts over flat anyway.
    if (fs_water_will_draw())
    {
        FSWaterRipples::update(gPipeline.mScreenTriangleVB.get());
        FSShoreSwells::update(); // <FS:Trish/> shore swells' field, likewise only while water is in view
    }
    // </FS:Trish>
    gPipeline.bindDeferredShader(*shader, nullptr, &water_dis);
    // </FS:Trish>

    LLViewerTexture* tex_a = mWaterNormp[0];
    LLViewerTexture* tex_b = mWaterNormp[1];

    F32 blend_factor = (F32)pwater->getBlendFactor();

    if (tex_a && (!tex_b || (tex_a == tex_b)))
    {
        tex_a->setFilteringOption(filter_mode);
        shader->bindTexture(LLViewerShaderMgr::BUMP_MAP, tex_a);
        blend_factor = 0; // only one tex provided, no blending
    }
    else if (tex_b && !tex_a)
    {
        tex_b->setFilteringOption(filter_mode);
        shader->bindTexture(LLViewerShaderMgr::BUMP_MAP, tex_b);
        blend_factor = 0; // only one tex provided, no blending
    }
    else if (tex_b != tex_a)
    {
        tex_a->setFilteringOption(filter_mode);
        tex_b->setFilteringOption(filter_mode);
        shader->bindTexture(LLViewerShaderMgr::BUMP_MAP, tex_a);
        shader->bindTexture(LLViewerShaderMgr::BUMP_MAP2, tex_b);
    }

    // <FS:Trish> Water scratch targets are sized to the pack being rendered
    //shader->bindTexture(LLShaderMgr::WATER_EXCLUSIONTEX, &gPipeline.mWaterExclusionMask);
    shader->bindTexture(LLShaderMgr::WATER_EXCLUSIONTEX, &gPipeline.getWaterExclusionTarget()); // <FS:Trish/>
    // </FS:Trish>

    shader->uniform1f(LLShaderMgr::BLEND_FACTOR, blend_factor);

    F32      fog_density = pwater->getModifiedWaterFogDensity(underwater);

    // <FS:Trish> Water scratch targets are sized to the pack being rendered
    //shader->bindTexture(LLShaderMgr::WATER_SCREENTEX, &gPipeline.mWaterDis);
    shader->bindTexture(LLShaderMgr::WATER_SCREENTEX, &water_dis); // <FS:Trish/>
    // </FS:Trish>
    // <FS:Beq> set but unused "fog_color"
    // if (mShaderLevel == 1)
    // {
    //     fog_color.mV[VALPHA] = (F32)(log(fog_density) / log(2));
    // }
    // </FS:Beq>

    F32 water_height = environment.getWaterHeight();
    F32 camera_height = LLViewerCamera::getInstance()->getOrigin().mV[2];
    shader->uniform1f(LLShaderMgr::WATER_WATERHEIGHT, camera_height - water_height);
    shader->uniform1f(LLShaderMgr::WATER_TIME, phase_time);
    shader->uniform3fv(LLShaderMgr::WATER_EYEVEC, 1, LLViewerCamera::getInstance()->getOrigin().mV);

    shader->uniform3fv(LLShaderMgr::WATER_SPECULAR, 1, light_diffuse.mV);

    shader->uniform2fv(LLShaderMgr::WATER_WAVE_DIR1, 1, pwater->getWave1Dir().mV);
    shader->uniform2fv(LLShaderMgr::WATER_WAVE_DIR2, 1, pwater->getWave2Dir().mV);

    fs_set_wave_scroll(*shader, pwater); // <FS:Trish/>

    shader->uniform3fv(LLShaderMgr::WATER_LIGHT_DIR, 1, light_dir.mV);

    shader->uniform3fv(LLShaderMgr::WATER_NORM_SCALE, 1, pwater->getNormalScale().mV);
    shader->uniform1f(LLShaderMgr::WATER_FRESNEL_SCALE, pwater->getFresnelScale());
    shader->uniform1f(LLShaderMgr::WATER_FRESNEL_OFFSET, pwater->getFresnelOffset());
    shader->uniform1f(LLShaderMgr::WATER_BLUR_MULTIPLIER, fmaxf(0, pwater->getBlurMultiplier()) * 2);

    static LLStaticHashedString s_exposure("exposure");
    static LLStaticHashedString tonemap_mix("tonemap_mix");
    static LLStaticHashedString tonemap_type("tonemap_type");

    static LLCachedControl<F32> exposure(gSavedSettings, "RenderExposure", 1.f);

    F32 e = llclamp(exposure(), 0.5f, 4.f);

    static LLCachedControl<bool> should_auto_adjust(gSavedSettings, "RenderSkyAutoAdjustLegacy", false);

    shader->uniform1f(s_exposure, e);
    static LLCachedControl<U32> tonemap_type_setting(gSavedSettings, "RenderTonemapType", 0U);
    shader->uniform1i(tonemap_type, tonemap_type_setting);
    shader->uniform1f(tonemap_mix, psky->getTonemapMix(should_auto_adjust()));

    F32 sunAngle = llmax(0.f, light_dir.mV[1]);
    F32 scaledAngle = 1.f - sunAngle;

    shader->uniform1i(LLShaderMgr::SUN_UP_FACTOR, sun_up ? 1 : 0);

    // SL-15861 This was changed from getRotatedLightNorm() as it was causing
    // lightnorm in shaders\class1\windlight\atmosphericsFuncs.glsl in have inconsistent additive lighting for 180 degrees of the FOV.
    LLVector4 rotated_light_direction = LLEnvironment::instance().getClampedLightNorm();
    shader->uniform3fv(LLViewerShaderMgr::LIGHTNORM, 1, rotated_light_direction.mV);

    shader->uniform3fv(LLShaderMgr::WL_CAMPOSLOCAL, 1, LLViewerCamera::getInstance()->getOrigin().mV);

    if (LLViewerCamera::getInstance()->cameraUnderWater())
    {
        shader->uniform1f(LLShaderMgr::WATER_REFSCALE, pwater->getScaleBelow());
    }
    else
    {
        shader->uniform1f(LLShaderMgr::WATER_REFSCALE, pwater->getScaleAbove());
    }

    const S32 fs_foam_unit = fs_bind_water_foam(shader, water_dis); // <FS:Trish/>
    // <FS:Trish> Interactive ripples, on the unit after the foam's
    const S32 fs_ripple_unit = FSWaterRipples::bind(*shader, fs_foam_unit >= 0 ? fs_foam_unit + 1 : shader->mActiveTextureChannels);
    // </FS:Trish>
    // <FS:Trish> Shore swells' field, on the unit after those
    const S32 fs_swell_unit = FSShoreSwells::bind(*shader, fs_ripple_unit >= 0 ? fs_ripple_unit + 1
                                                         : (fs_foam_unit >= 0 ? fs_foam_unit + 1 : shader->mActiveTextureChannels));
    // </FS:Trish>
    sFSFoamDepthValid = false; // <FS:Trish/> one view per capture
    fs_bind_water_glints(shader); // <FS:Trish/>
    // <FS:Trish> Snell's window, seen from below the surface
    static LLCachedControl<F32> fs_snell_window(gSavedSettings, "FSRenderSnellsWindow", 0.f);
    static LLStaticHashedString s_snell_window("fs_snell_window");
    shader->uniform1f(s_snell_window, llclamp((F32)fs_snell_window, 0.f, 1.f));
    // </FS:Trish>
    const bool id_water_rain = shader == &gWaterProgram && IDWeatherRender::instance().bindWaterRain(*shader); // <ID:Weather/>

    LLGLDisable cullface(GL_CULL_FACE);

    // Only push the water planes once.
    // Previously we did this twice: once for void water and one for region water.
    // However, the void water and region water shaders are the same exact shader.
    // They also had the same exact state with the sole exception setting an edge water flag.
    // That flag was not actually used anywhere in the shaders.
    // - Geenz 2025-02-11
    pushWaterPlanes(0);

    // clean up
    // <FS:Trish> Shoreline foam's depth, on a unit unbindDeferredShader doesn't know about
    if (fs_foam_unit >= 0)
    {
        gGL.getTexUnit(fs_foam_unit)->unbind(LLTexUnit::TT_TEXTURE);
    }
    // </FS:Trish>
    // <FS:Trish> Interactive ripples' map, likewise
    if (fs_ripple_unit >= 0)
    {
        gGL.getTexUnit(fs_ripple_unit)->unbind(LLTexUnit::TT_TEXTURE);
    }
    // </FS:Trish>
    // <FS:Trish> Shore swells' field, likewise
    if (fs_swell_unit >= 0)
    {
        gGL.getTexUnit(fs_swell_unit)->unbind(LLTexUnit::TT_TEXTURE);
    }
    // </FS:Trish>
    // <ID:Weather>
    if (id_water_rain)
    {
        shader->unbindTexture(LLShaderMgr::ID_SHELTER_MAP);
    }
    // </ID:Weather>
    gPipeline.unbindDeferredShader(*shader);

    gGL.setColorMask(true, false);
}

void LLDrawPoolWater::pushWaterPlanes(int pass)
{
    LLVOWater* water = nullptr;
    for (LLFace* const& face : mDrawFace)
    {
        water = static_cast<LLVOWater*>(face->getViewerObject());

        face->renderIndexed();

        // Note non-void water being drawn, updates required
        // Previously we had some logic to determine if this pass was also our water edge pass.
        // Now we only have one pass.  Check if we're doing a region water plane or void water plane.
        // - Geenz 2025-02-11
        if (!water->getIsEdgePatch())
        {
            sNeedsReflectionUpdate = true;
            sNeedsDistortionUpdate = true;
        }
    }
}

LLViewerTexture *LLDrawPoolWater::getDebugTexture()
{
    return LLViewerTextureManager::getFetchedTexture(IMG_SMOKE);
}

LLColor3 LLDrawPoolWater::getDebugColor() const
{
    return LLColor3(0.f, 1.f, 1.f);
}

// <FS:Trish> GCP: the water's screen-space reflection, traced into the SSR buffer before the
// lighting pass (LLPipeline::renderSSRWater); the water shader reads it back from there
void LLDrawPoolWater::renderSSR()
{
    if (!gSSRWaterProgram.isComplete()) return;
    if (mDrawFace.empty()) return;

    LL_PROFILE_GPU_ZONE("SSR water");

    LLEnvironment& environment = LLEnvironment::instance();
    LLSettingsWater::ptr_t pwater = environment.getCurrentWater();
    if (!pwater) return;

    //bool has_normal_mips = gSavedSettings.getBOOL("RenderWaterMipNormal");
    static LLCachedControl<bool> has_normal_mips(gSavedSettings, "RenderWaterMipNormal", true); // <FS:Trish/> every frame
    LLTexUnit::eTextureFilterOptions filter_mode = has_normal_mips ? LLTexUnit::TFO_ANISOTROPIC : LLTexUnit::TFO_POINT;

    F32 phase_time = (F32)LLFrameTimer::getElapsedSeconds() * 0.5f;
    F32 blend_factor = (F32)pwater->getBlendFactor();

    gPipeline.bindDeferredShader(gSSRWaterProgram);

    LLViewerTexture* tex_a = mWaterNormp[0];
    LLViewerTexture* tex_b = mWaterNormp[1];

    if (tex_a && (!tex_b || (tex_a == tex_b)))
    {
        gSSRWaterProgram.bindTexture(LLViewerShaderMgr::BUMP_MAP, tex_a);
        tex_a->setFilteringOption(filter_mode);
        blend_factor = 0;
    }
    else if (tex_b && !tex_a)
    {
        gSSRWaterProgram.bindTexture(LLViewerShaderMgr::BUMP_MAP, tex_b);
        tex_b->setFilteringOption(filter_mode);
        blend_factor = 0;
    }
    else if (tex_b != tex_a)
    {
        gSSRWaterProgram.bindTexture(LLViewerShaderMgr::BUMP_MAP, tex_a);
        tex_a->setFilteringOption(filter_mode);
        gSSRWaterProgram.bindTexture(LLViewerShaderMgr::BUMP_MAP2, tex_b);
        tex_b->setFilteringOption(filter_mode);
    }

    gSSRWaterProgram.uniform1f(LLShaderMgr::BLEND_FACTOR, blend_factor);

    F32 water_height = environment.getWaterHeight();
    F32 camera_height = LLViewerCamera::getInstance()->getOrigin().mV[2];
    gSSRWaterProgram.uniform1f(LLShaderMgr::WATER_WATERHEIGHT, camera_height - water_height);
    gSSRWaterProgram.uniform1f(LLShaderMgr::WATER_TIME, phase_time);
    gSSRWaterProgram.uniform3fv(LLShaderMgr::WATER_EYEVEC, 1, LLViewerCamera::getInstance()->getOrigin().mV);
    gSSRWaterProgram.uniform2fv(LLShaderMgr::WATER_WAVE_DIR1, 1, pwater->getWave1Dir().mV);
    gSSRWaterProgram.uniform2fv(LLShaderMgr::WATER_WAVE_DIR2, 1, pwater->getWave2Dir().mV);
    fs_set_wave_scroll(gSSRWaterProgram, pwater); // this viewer's waterV.glsl scrolls the waves from these

    LLVector3 light_dir = environment.getLightDirection();
    light_dir.normalize();
    gSSRWaterProgram.uniform3fv(LLShaderMgr::WATER_LIGHT_DIR, 1, light_dir.mV);
    gSSRWaterProgram.uniform3fv(LLShaderMgr::WATER_NORM_SCALE, 1, pwater->getNormalScale().mV);
    gSSRWaterProgram.uniform1f(LLShaderMgr::WATER_BLUR_MULTIPLIER, fmaxf(0, pwater->getBlurMultiplier()) * 2);

    LLVector4 rotated_light_direction = LLEnvironment::instance().getClampedLightNorm();
    gSSRWaterProgram.uniform3fv(LLViewerShaderMgr::LIGHTNORM, 1, rotated_light_direction.mV);
    gSSRWaterProgram.uniform3fv(LLShaderMgr::WL_CAMPOSLOCAL, 1, LLViewerCamera::getInstance()->getOrigin().mV);
    FSWaterPPR::bindForWater(gSSRWaterProgram); // <FS:Trish/> FSRenderWaterPPR: its table, or off
    const bool id_water_rain = IDWeatherRender::instance().bindWaterRain(gSSRWaterProgram); // <ID:Weather/>

    LLGLDisable cullface(GL_CULL_FACE);

    pushWaterPlanes(0);

    // <ID:Weather>
    if (id_water_rain)
    {
        gSSRWaterProgram.unbindTexture(LLShaderMgr::ID_SHELTER_MAP);
    }
    // </ID:Weather>
    gPipeline.unbindDeferredShader(gSSRWaterProgram);
}
// </FS:Trish>

// <FS:Zi> Render speedup for water parameters
void LLDrawPoolWater::onRenderWaterMipNormalChanged()
{
    mRenderWaterMipNormal = (bool)gSavedSettings.getBOOL("RenderWaterMipNormal");
}
// </FS:Zi>
