/**
 * @file fsdrawpoolwater.cpp
 * @brief LLDrawPoolWater's Firestorm code (shoreline foam and its opaque depth, sun glints, wave scroll,
 * the water's screen-space reflection), kept out of lldrawpoolwater.cpp.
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

#include "fsrender/environment/fsdrawpoolwater.h"

#include "lldrawpoolwater.h"

#include "llagent.h"
#include "llenvironment.h"
#include "llframetimer.h"
#include "llgl.h"
#include "llglslshader.h"
#include "llrender.h"
#include "llrendertarget.h"
#include "llsettingssky.h"
#include "llsettingswater.h"
#include "llviewercamera.h"
#include "llviewercontrol.h"
#include "llviewershadermgr.h"
#include "pipeline.h"
#include "fsrender/environment/fswaterppr.h" // FSRenderWaterPPR
#include "fsrender/environment/fswaterripples.h" // FSRenderWaterRipples
#include "fsrender/environment/fsshoreswells.h" // FSRenderShoreSwells

extern bool gCubeSnapshot;

// Shoreline foam: uniforms for fsWaterFoamF.glsl, linked into the water shaders only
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
static bool sFSFoamDepthShared = false;        // the pre-alpha depth snapshot is that capture (pipeline_gbuffer.cpp)
extern U32 sFSTagDepthHazeFrame;               // the frame fs_take_tag_depth took it in, this pass only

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
    if (sFSFoamDepthValid && sFSFoamDepthShared)
    {
        return &gPipeline.mFSTagDepth;
    }
    return (sFSFoamDepthValid && sFSFoamDepth) ? sFSFoamDepth : &water_dis;
}

// The waves' scroll for waterV.glsl: direction times time, in double precision and
// wrapped to the normal maps' repeat. Done there in floats from the raw session time, it
// stuttered and broke up into blocks after a few hours. For the water and its screen-space
// reflections (renderSSR), which must see the same waves.
void fs_set_wave_scroll(LLGLSLShader& shader, const LLSettingsWater::ptr_t& pwater)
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
    sFSFoamDepthShared = false;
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
    // The same depth at the same point of the frame was just taken for the pre-alpha snapshot (name tags, soft
    // particles, the reactive mask): read that one, and let this copy go
    LLRenderTarget& snapshot = gPipeline.mFSTagDepth;
    if (sFSTagDepthHazeFrame == LLFrameTimer::getFrameCount() && snapshot.isComplete() &&
        snapshot.getWidth() == src.getWidth() && snapshot.getHeight() == src.getHeight())
    {
        if (sFSFoamDepth && sFSFoamDepth->isComplete())
        {
            sFSFoamDepth->release();
        }
        sFSFoamDepthShared = true;
        sFSFoamDepthValid = true;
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

// Agent space is re-based at every region crossing, which shifted the foam and glint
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

// Returns the texture unit fs_foam_depth was bound on, or -1
S32 fs_bind_water_foam(LLGLSLShader* shader, LLRenderTarget& water_dis)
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

// Called from LLDrawPoolWater::renderPostDeferred before the water shader is bound
void fs_update_water_simulations()
{
    // Interactive ripples: one simulation step a frame for the main view, before the
    // water shader is bound (it binds its own program and targets). Only when water is in view:
    // with none queued, nothing would show the ripples, and after a pause of over a second the
    // simulation starts over flat anyway.
    if (fs_water_will_draw())
    {
        FSWaterRipples::update(gPipeline.mScreenTriangleVB.get());
        FSShoreSwells::update(); // shore swells' field, likewise only while water is in view
    }
}

// Called from LLDrawPoolWater::renderPostDeferred once the foam, ripple and swell units are bound
void fs_bind_water_view_extras(LLGLSLShader* shader)
{
    sFSFoamDepthValid = false; // one view per capture
    fs_bind_water_glints(shader);
    // Snell's window, seen from below the surface
    static LLCachedControl<F32> fs_snell_window(gSavedSettings, "FSRenderSnellsWindow", 0.f);
    static LLStaticHashedString s_snell_window("fs_snell_window");
    shader->uniform1f(s_snell_window, llclamp((F32)fs_snell_window, 0.f, 1.f));
}

// Called from LLDrawPoolWater::renderPostDeferred after the water planes are drawn
void fs_unbind_water_units(S32 fs_foam_unit, S32 fs_ripple_unit, S32 fs_swell_unit)
{
    // Shoreline foam's depth, on a unit unbindDeferredShader doesn't know about
    if (fs_foam_unit >= 0)
    {
        gGL.getTexUnit(fs_foam_unit)->unbind(LLTexUnit::TT_TEXTURE);
    }
    // Interactive ripples' map, likewise
    if (fs_ripple_unit >= 0)
    {
        gGL.getTexUnit(fs_ripple_unit)->unbind(LLTexUnit::TT_TEXTURE);
    }
    // Shore swells' field, likewise
    if (fs_swell_unit >= 0)
    {
        gGL.getTexUnit(fs_swell_unit)->unbind(LLTexUnit::TT_TEXTURE);
    }
}

// GCP: the water's screen-space reflection, traced into the SSR buffer before the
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
    static LLCachedControl<bool> has_normal_mips(gSavedSettings, "RenderWaterMipNormal", true); // every frame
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
    FSWaterPPR::bindForWater(gSSRWaterProgram); // FSRenderWaterPPR: its table, or off

    LLGLDisable cullface(GL_CULL_FACE);

    pushWaterPlanes(0);

    gPipeline.unbindDeferredShader(gSSRWaterProgram);
}
