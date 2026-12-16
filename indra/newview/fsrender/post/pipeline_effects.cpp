/**
 * @file pipeline_effects.cpp
 * @brief Rendering pipeline: rays, volumetrics, dust, bloom, lens effects and colour grading. Split from pipeline.cpp (2026-12-03, render-architecture), code moved unchanged.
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

// ---- pipeline.cpp lines 19219-21090 (from LLPipeline::releaseFSPostTargets) ----

// <FS:Trish> Sun rays, bloom, colour grading and lens effects

void LLPipeline::releaseFSPostTargets()
{
    releaseAvatarOnlyTargets();
    mSunRayMap.release();
    mUnderwaterRayMap.release(); // <FS:Trish/> Underwater light rays
    mSpotVolumeMap.release();
    // <FS:Trish> FSRenderSpotVolumetricTemporal
    mFSSpotVolumeHistory[0].release();
    mFSSpotVolumeHistory[1].release();
    mFSSpotVolumeHistoryFrame = 0;
    // </FS:Trish>
    for (LLRenderTarget& level : mBloomLevels)
    {
        level.release();
    }
    mBloomLevelCount = 0;
    // <FS:Trish> FSRenderBloomStreaks: the streak pair, sized from a bloom level
    mBloomStreak[0].release();
    mBloomStreak[1].release();
    // </FS:Trish>
    // <FS:Trish> FSRenderBloomLensDirt
    mFSLensDirtMask.release();
    mFSLensDirtMaskStrength = -1.f;
    // </FS:Trish>
    FSLensFlare::release(); // <FS:Trish/> FSRenderLensFlareHQ
}

// (Re)allocate a post target when its size no longer matches; true when it is usable
bool fs_ensure_target(LLRenderTarget& target, U32 width, U32 height, U32 format)
{
    return fsEnsureTarget(target, width, height, format) != FSTargetResult::Failed;
}

// <FS:Trish> Underwater light rays: sUnderWaterRender is reset before renderFinalize, which runs
// the post passes, so they ask the camera
static bool fs_camera_under_water()
{
    return LLViewerCamera::getInstance()->cameraUnderWater() && LLWorld::getInstance()->getAllowRenderWater();
}
// </FS:Trish>

// <FS:Trish> FSRenderMergePostPasses: full screen post passes that can be one are drawn as one, with the
// same math: the rays' composite with the projector light's, the vignette in the lens effects pass
bool fs_merge_post_passes()
{
    static LLCachedControl<bool> merge(gSavedSettings, "FSRenderMergePostPasses", false);
    return merge;
}

// The rays' composite as renderSunRays draws it
void fs_composite_rays(LLRenderTarget& screen, LLRenderTarget& depth, LLVertexBuffer* tri, LLRenderTarget* map,
                       const LLColor3& color)
{
    static LLStaticHashedString s_ray_color("ray_color");
    screen.bindTarget();
    gGL.setColorMask(true, false); // the screen's alpha is glow
    LLGLEnable blend(GL_BLEND);
    gGL.setSceneBlendType(LLRender::BT_ADD);

    gFSSunRaysCompositeProgram.bind();
    gFSSunRaysCompositeProgram.bindTexture(LLShaderMgr::DEFERRED_DIFFUSE, map, false, LLTexUnit::TFO_POINT);
    gFSSunRaysCompositeProgram.bindTexture(LLShaderMgr::DEFERRED_DEPTH, &depth, true);
    gFSSunRaysCompositeProgram.uniform2f(LLShaderMgr::DEFERRED_SCREEN_RES, (GLfloat)screen.getWidth(), (GLfloat)screen.getHeight());
    gFSSunRaysCompositeProgram.uniform3fv(s_ray_color, 1, color.mV);
    fsDrawScreenTriangle(tri);
    gFSSunRaysCompositeProgram.unbind();

    gGL.setSceneBlendType(LLRender::BT_ALPHA);
    gGL.setColorMask(true, true);
    screen.flush();
}

// Holds the rays' composite back, when the merged program can draw it
static bool fs_hold_rays(LLRenderTarget* map, const LLColor3& color)
{
    if (!fs_merge_post_passes() || !gFSVolumetricCompositeProgram.isComplete())
    {
        return false;
    }
    sFSPendingRayMap = map;
    sFSPendingRayColor = color;
    return true;
}
// </FS:Trish>

// Light scattered in the air toward the camera, darkened wherever the sun shadow maps say the
// sunlight is blocked: shafts through foliage, windows and clouds of particles. Marched at
// reduced resolution, then filtered up and added to the HDR scene.
void LLPipeline::renderSunRays()
{
    static LLCachedControl<bool> enabled(gSavedSettings, "FSRenderSunRays", false);
    static LLCachedControl<F32> strength(gSavedSettings, "FSRenderSunRaysStrength", 0.5f);
    static LLCachedControl<F32> density(gSavedSettings, "FSRenderSunRaysDensity", 0.002f);
    static LLCachedControl<F32> anisotropy(gSavedSettings, "FSRenderSunRaysAnisotropy", 0.6f);
    static LLCachedControl<S32> steps(gSavedSettings, "FSRenderSunRaysSteps", 24);
    static LLCachedControl<F32> max_distance(gSavedSettings, "FSRenderSunRaysDistance", 128.f);
    static LLCachedControl<F32> resolution(gSavedSettings, "FSRenderSunRaysResolution", 0.5f);
    static LLCachedControl<bool> sky_color(gSavedSettings, "FSRenderSunRaysSkyColor", true);
    static LLCachedControl<LLColor4> tint(gSavedSettings, "FSRenderSunRaysTint", LLColor4::white);
    static LLCachedControl<bool> sky_haze(gSavedSettings, "FSRenderSunRaysSkyHaze", true);
    static LLCachedControl<F32> height_falloff(gSavedSettings, "FSRenderSunRaysHeightFalloff", 0.005f);
    static LLCachedControl<bool> moon_rays(gSavedSettings, "FSRenderSunRaysMoon", true);

    if (!enabled)
    {
        mSunRayMap.release(); // as renderSpotVolumetrics frees its map
        return;
    }

    if (strength <= 0.f || density <= 0.f || RenderShadowDetail <= 0 ||
        gSnapshotNoPost || sUnderWaterRender ||
        !gFSSunRaysProgram.isComplete() || !gFSSunRaysCompositeProgram.isComplete())
    {
        return;
    }
    // <FS:Trish> Under water the underwater light rays scatter the sunlight instead
    static LLCachedControl<bool> underwater_rays(gSavedSettings, "FSRenderUnderwaterRays", false);
    if (underwater_rays && fs_camera_under_water())
    {
        return;
    }
    // </FS:Trish>

    // The shadow maps follow the sun while it is up, else the moon
    LLEnvironment& environment = LLEnvironment::instance();
    LLSettingsSky::ptr_t psky = environment.getCurrentSky();
    const bool sun_up = environment.getIsSunUp();
    if (!psky || (!sun_up && (!moon_rays || !environment.getIsMoonUp())))
    {
        return;
    }

    // Fade in over the first few degrees above the horizon, so the rays don't pop on or off
    // as the light rises, sets or hands over between sun and moon
    const F32 elevation = (sun_up ? environment.getSunDirection() : environment.getMoonDirection()).mV[VZ];
    const F32 fade_t = llclamp(elevation / 0.08f, 0.f, 1.f);
    const F32 fade = fade_t * fade_t * (3.f - 2.f * fade_t);
    if (fade <= 0.f)
    {
        return;
    }

    LLColor3 light(1.f, 1.f, 1.f);
    if (sky_color)
    {
        // The sky's light colour, then reddened and dimmed by the extra air it crosses when
        // low, relative to overhead, the way the sky's own lighting does it
        light = linearColor3(sun_up ? LLColor3(mSunDiffuse.mV) : LLColor3(mMoonDiffuse.mV));
        const LLColor3 atten = psky->getLightAttenuation(psky->getMaxY());
        const F32 extra_air = 1.f / llmax(elevation, 0.02f) - 1.f;
        for (S32 i = 0; i < 3; ++i)
        {
            light.mV[i] *= expf(-atten.mV[i] * extra_air);
        }
    }
    const LLColor4 tint_color = tint; // alpha unused
    const LLColor3 tint_linear = linearColor3(tint_color);
    light.mV[VRED] *= tint_linear.mV[VRED];
    light.mV[VGREEN] *= tint_linear.mV[VGREEN];
    light.mV[VBLUE] *= tint_linear.mV[VBLUE];
    // Moonlight shares the sun's colour in the sky settings, scale it down to moonlight
    light *= (F32)strength * fade * (sun_up ? 1.f : llclamp(psky->getMoonBrightness(), 0.f, 1.f) * 0.25f);

    // Hazier skies scatter more, gently: half to twice the set density
    F32 ray_density = (F32)density;
    if (sky_haze)
    {
        ray_density *= llclamp(sqrtf(llmax(psky->getHazeDensity(), 0.f) / 0.7f), 0.5f, 2.f);
    }

    // World up in view space, for the density falling off with height
    LLViewerCamera* camera = LLViewerCamera::getInstance();
    const LLVector3 up_view(-camera->getLeftAxis().mV[VZ], camera->getUpAxis().mV[VZ], -camera->getAtAxis().mV[VZ]);

    LL_PROFILE_GPU_ZONE("sun rays");

    const F32 scale = llclamp((F32)resolution, 0.25f, 1.f);
    const U32 width = llmax((U32)(mRT->screen.getWidth() * scale), 1u);
    const U32 height = llmax((U32)(mRT->screen.getHeight() * scale), 1u);
    if (!fs_ensure_target(mSunRayMap, width, height, GL_RG16F)) // scattering, distance marched to
    {
        return;
    }

    LLGLDepthTest depth(GL_FALSE, GL_FALSE);
    LLGLDisable cull(GL_CULL_FACE);

    static LLStaticHashedString s_ray_steps("ray_steps");
    static LLStaticHashedString s_ray_max_dist("ray_max_dist");
    static LLStaticHashedString s_ray_density("ray_density");
    static LLStaticHashedString s_ray_anisotropy("ray_anisotropy");
    static LLStaticHashedString s_ray_height_falloff("ray_height_falloff");
    static LLStaticHashedString s_ray_up("ray_up");
    static LLStaticHashedString s_ray_color("ray_color");

    // March
    {
        LLGLDisable blend(GL_BLEND);
        mSunRayMap.bindTarget();
        bindDeferredShader(gFSSunRaysProgram); // depth, shadow maps, their matrices and the light directions
        gFSSunRaysProgram.uniform1i(LLShaderMgr::SUN_UP_FACTOR, sun_up ? 1 : 0);
        gFSSunRaysProgram.uniform1i(s_ray_steps, llclamp(FSFrameBudget::apply(FSBudgetKnob::SunRaySteps, (S32)steps, 8), 4, 128)); // <FS:Trish/> FSRenderFrameBudget
        gFSSunRaysProgram.uniform1f(s_ray_max_dist, llclamp((F32)max_distance, 8.f, 1024.f));
        gFSSunRaysProgram.uniform1f(s_ray_density, ray_density);
        gFSSunRaysProgram.uniform1f(s_ray_anisotropy, llclamp((F32)anisotropy, 0.f, 0.95f));
        gFSSunRaysProgram.uniform1f(s_ray_height_falloff, llclamp((F32)height_falloff, 0.f, 0.1f));
        gFSSunRaysProgram.uniform3fv(s_ray_up, 1, up_view.mV);
        fsDrawScreenTriangle(mScreenTriangleVB);
        unbindDeferredShader(gFSSunRaysProgram);
        mSunRayMap.flush();
    }

    // <FS:Trish> FSRenderMergePostPasses: renderSpotVolumetrics adds them in its own composite
    if (fs_hold_rays(&mSunRayMap, light))
    {
        mFSDustSunColor = light * (1.f / (F32)strength); // Dust motes
        mFSDustSunValid = true;
        return;
    }
    // </FS:Trish>

    // Composite onto the HDR scene
    {
        mRT->screen.bindTarget();
        gGL.setColorMask(true, false); // the screen's alpha is glow
        LLGLEnable blend(GL_BLEND);
        gGL.setSceneBlendType(LLRender::BT_ADD);

        gFSSunRaysCompositeProgram.bind();
        gFSSunRaysCompositeProgram.bindTexture(LLShaderMgr::DEFERRED_DIFFUSE, &mSunRayMap, false, LLTexUnit::TFO_POINT);
        gFSSunRaysCompositeProgram.bindTexture(LLShaderMgr::DEFERRED_DEPTH, &mRT->deferredScreen, true);
        gFSSunRaysCompositeProgram.uniform2f(LLShaderMgr::DEFERRED_SCREEN_RES, (GLfloat)mRT->screen.getWidth(), (GLfloat)mRT->screen.getHeight());
        gFSSunRaysCompositeProgram.uniform3fv(s_ray_color, 1, light.mV);
        fsDrawScreenTriangle(mScreenTriangleVB);
        gFSSunRaysCompositeProgram.unbind();
        mFSDustSunColor = light * (1.f / (F32)strength); // <FS:Trish/> Dust motes
        mFSDustSunValid = true; // <FS:Trish/> Dust motes

        gGL.setSceneBlendType(LLRender::BT_ALPHA);
        gGL.setColorMask(true, true);
        mRT->screen.flush();
    }
}

// <FS:Trish> Underwater light rays: while the camera is under water, sunlight scattered in the
// water toward the camera, in shafts that carry the caustic pattern down from the surface
// (fsUnderwaterRaysF, linked with fsCausticsF). Marched at reduced resolution and added to the
// scene by the sun rays composite, which renderSunRays doesn't draw under water.
void LLPipeline::renderUnderwaterRays()
{
    static LLCachedControl<bool> enabled(gSavedSettings, "FSRenderUnderwaterRays", false);
    static LLCachedControl<F32> strength(gSavedSettings, "FSRenderUnderwaterRaysStrength", 1.f);
    static LLCachedControl<F32> density(gSavedSettings, "FSRenderUnderwaterRaysDensity", 0.04f);
    static LLCachedControl<F32> clarity(gSavedSettings, "FSRenderUnderwaterRaysClarity", 30.f);
    static LLCachedControl<F32> shafts(gSavedSettings, "FSRenderUnderwaterRaysShafts", 1.f);
    static LLCachedControl<S32> steps(gSavedSettings, "FSRenderUnderwaterRaysSteps", 24);
    static LLCachedControl<F32> max_distance(gSavedSettings, "FSRenderUnderwaterRaysDistance", 48.f);
    static LLCachedControl<F32> resolution(gSavedSettings, "FSRenderSunRaysResolution", 0.5f);
    static LLCachedControl<F32> caustic_scale(gSavedSettings, "FSRenderWaterCausticsScale", 1.5f);
    static LLCachedControl<F32> caustic_speed(gSavedSettings, "FSRenderWaterCausticsSpeed", 1.f);

    if (!enabled)
    {
        mUnderwaterRayMap.release();
        return;
    }

    if (!fs_camera_under_water() || gCubeSnapshot || gSnapshotNoPost || strength <= 0.f || density <= 0.f ||
        RenderShadowDetail <= 0 || !gFSUnderwaterRaysProgram.isComplete() || !gFSSunRaysCompositeProgram.isComplete())
    {
        return;
    }

    LLEnvironment& environment = LLEnvironment::instance();
    LLSettingsSky::ptr_t psky = environment.getCurrentSky();
    LLSettingsWater::ptr_t pwater = environment.getCurrentWater();
    if (!psky || !pwater || !environment.getIsSunUp())
    {
        return;
    }

    // Fade in over the first few degrees of sun, as the sun rays
    const F32 elevation = environment.getSunDirection().mV[VZ];
    const F32 fade_t = llclamp(elevation / 0.08f, 0.f, 1.f);
    const F32 fade = fade_t * fade_t * (3.f - 2.f * fade_t);
    if (fade <= 0.f)
    {
        return;
    }

    // Sunlight, tinted by the water: the fog colour's hue at full brightness
    LLColor3 light = linearColor3(LLColor3(mSunDiffuse.mV));
    const LLColor3 water = linearColor3(pwater->getWaterFogColor());
    const F32 water_max = llmax(llmax(water.mV[VRED], water.mV[VGREEN]), llmax(water.mV[VBLUE], 0.001f));
    for (S32 i = 0; i < 3; ++i)
    {
        light.mV[i] *= llclamp(water.mV[i] / water_max, 0.f, 1.f);
    }
    light *= (F32)strength * fade;

    LL_PROFILE_GPU_ZONE("underwater rays");

    const F32 scale = llclamp((F32)resolution, 0.25f, 1.f);
    const U32 width = llmax((U32)(mRT->screen.getWidth() * scale), 1u);
    const U32 height = llmax((U32)(mRT->screen.getHeight() * scale), 1u);
    if (!fs_ensure_target(mUnderwaterRayMap, width, height, GL_RG16F)) // scattering, distance marched to
    {
        return;
    }

    LLGLDepthTest depth(GL_FALSE, GL_FALSE);
    LLGLDisable cull(GL_CULL_FACE);

    static LLStaticHashedString s_ray_steps("ray_steps");
    static LLStaticHashedString s_ray_max_dist("ray_max_dist");
    static LLStaticHashedString s_ray_density("ray_density");
    static LLStaticHashedString s_ray_extinction("ray_extinction");
    static LLStaticHashedString s_ray_anisotropy("ray_anisotropy");
    static LLStaticHashedString s_ray_shafts("ray_shafts");
    static LLStaticHashedString s_ray_color("ray_color");
    static LLStaticHashedString s_caustic_params("fs_caustic_params");
    static LLStaticHashedString s_caustic_inv_view("fs_caustic_inv_view");

    // The caustic pattern of the floor (fs_bind_water_caustics), also when floor caustics are off
    constexpr F64 wrap = 6283.185307179586; // 1000 turns of the phase, seamless
    const F32 phase = (F32)fmod(LLFrameTimer::getElapsedSeconds() * llclamp((F32)caustic_speed, 0.f, 10.f), wrap);
    // plus the wrapped global offset the floor's caustics get, so the shafts line up with them and keep to
    // the world across region crossings (fs_agent_origin_wrapped)
    glm::mat4 inv_view = glm::inverse(get_current_modelview());
    const glm::vec2 world_xy = fs_agent_origin_wrapped();
    inv_view[3].x += world_xy.x;
    inv_view[3].y += world_xy.y;

    // March
    {
        LLGLDisable blend(GL_BLEND);
        mUnderwaterRayMap.bindTarget();
        bindDeferredShader(gFSUnderwaterRaysProgram); // depth, shadow maps, their matrices and the light directions
        gFSUnderwaterRaysProgram.uniform4fv(LLShaderMgr::WATER_WATERPLANE, 1, LLDrawPoolAlpha::sWaterPlane.mV);
        gFSUnderwaterRaysProgram.uniform1i(s_ray_steps, llclamp(FSFrameBudget::apply(FSBudgetKnob::UnderwaterRaySteps, (S32)steps, 8), 4, 128)); // <FS:Trish/> FSRenderFrameBudget
        gFSUnderwaterRaysProgram.uniform1f(s_ray_max_dist, llclamp((F32)max_distance, 4.f, 256.f));
        gFSUnderwaterRaysProgram.uniform1f(s_ray_density, llclamp((F32)density, 0.f, 1.f));
        // Clarity: metres for the light to fall to about a third
        gFSUnderwaterRaysProgram.uniform1f(s_ray_extinction, 1.f / llclamp((F32)clarity, 1.f, 500.f));
        gFSUnderwaterRaysProgram.uniform1f(s_ray_anisotropy, 0.7f);
        gFSUnderwaterRaysProgram.uniform1f(s_ray_shafts, llclamp((F32)shafts, 0.f, 1.f));
        gFSUnderwaterRaysProgram.uniform4f(s_caustic_params, 1.f, 1.f / llclamp((F32)caustic_scale, 0.1f, 20.f), phase, 0.f);
        gFSUnderwaterRaysProgram.uniformMatrix4fv(s_caustic_inv_view, 1, GL_FALSE, glm::value_ptr(inv_view));
        fsDrawScreenTriangle(mScreenTriangleVB);
        unbindDeferredShader(gFSUnderwaterRaysProgram);
        mUnderwaterRayMap.flush();
    }

    // <FS:Trish> FSRenderMergePostPasses: renderSpotVolumetrics adds them in its own composite
    if (fs_hold_rays(&mUnderwaterRayMap, light))
    {
        return;
    }
    // </FS:Trish>

    // Composite onto the HDR scene, as the sun rays
    {
        mRT->screen.bindTarget();
        gGL.setColorMask(true, false); // the screen's alpha is glow
        LLGLEnable blend(GL_BLEND);
        gGL.setSceneBlendType(LLRender::BT_ADD);

        gFSSunRaysCompositeProgram.bind();
        gFSSunRaysCompositeProgram.bindTexture(LLShaderMgr::DEFERRED_DIFFUSE, &mUnderwaterRayMap, false, LLTexUnit::TFO_POINT);
        gFSSunRaysCompositeProgram.bindTexture(LLShaderMgr::DEFERRED_DEPTH, &mRT->deferredScreen, true);
        gFSSunRaysCompositeProgram.uniform2f(LLShaderMgr::DEFERRED_SCREEN_RES, (GLfloat)mRT->screen.getWidth(), (GLfloat)mRT->screen.getHeight());
        gFSSunRaysCompositeProgram.uniform3fv(s_ray_color, 1, light.mV);
        fsDrawScreenTriangle(mScreenTriangleVB);
        gFSSunRaysCompositeProgram.unbind();

        gGL.setSceneBlendType(LLRender::BT_ALPHA);
        gGL.setColorMask(true, true);
        mRT->screen.flush();
    }
}
// </FS:Trish>

// Volumetric projector light: light cones in the air from the nearest projectors.
// Each light is ray marched through its range at reduced resolution (fsSpotVolumetricF), its
// shadow map (when it holds a shadow slot) darkening the air behind what blocks it and its
// texture colouring the cone. The lights add up in mSpotVolumeMap, which is filtered up and added
// to the HDR scene the way the sun rays are.
void LLPipeline::renderSpotVolumetrics()
{
    static LLCachedControl<bool> enabled(gSavedSettings, "FSRenderSpotVolumetric", false);
    static LLCachedControl<F32> strength(gSavedSettings, "FSRenderSpotVolumetricStrength", 0.15f);
    static LLCachedControl<F32> density(gSavedSettings, "FSRenderSpotVolumetricDensity", 0.01f);
    static LLCachedControl<S32> max_lights(gSavedSettings, "FSRenderSpotVolumetricMaxLights", 4);
    static LLCachedControl<F32> resolution(gSavedSettings, "FSRenderSpotVolumetricResolution", 0.5f);
    static LLCachedControl<S32> steps(gSavedSettings, "FSRenderSpotVolumetricSteps", 8);
    static LLCachedControl<bool> unshadowed(gSavedSettings, "FSRenderSpotVolumetricUnshadowed", false);
    static LLCachedControl<F32> anisotropy(gSavedSettings, "FSRenderSpotVolumetricAnisotropy", 0.3f);
    static LLCachedControl<bool> dust_motes(gSavedSettings, "FSRenderDustMotes", false); // <FS:Trish/> Dust motes
    static LLCachedControl<bool> temporal_setting(gSavedSettings, "FSRenderSpotVolumetricTemporal", false); // <FS:Trish/>
    // <FS:Trish> Point lights glowing in fog (FSRenderPointLightScatter): drawn into the same map
    // before the projectors, so they share its resolution, temporal resolve and composite
    static LLCachedControl<F32> point_strength(gSavedSettings, "FSRenderPointLightScatterStrength", 1.f);
    static LLCachedControl<S32> point_max_lights(gSavedSettings, "FSRenderPointLightScatterMaxLights", 16);
    static LLCachedControl<bool> spot_height_fog(gSavedSettings, "FSRenderSpotVolumetricUseHeightFog", true);
    const bool fs_points = FSClusteredLights::scatterWanted();
    // </FS:Trish>

    if (!enabled && !fs_points) // <FS:Trish/>
    {
        mSpotVolumeMap.release();
        // <FS:Trish> FSRenderSpotVolumetricTemporal
        mFSSpotVolumeHistory[0].release();
        mFSSpotVolumeHistory[1].release();
        mFSSpotVolumeHistoryFrame = 0;
        // </FS:Trish>
        return;
    }

    // <FS:Trish> The projector cones only when their own settings ask for them (with the height
    // fog's air, their density setting is not used)
    const bool fs_spots = enabled && strength > 0.f && (density > 0.f || spot_height_fog);
    if ((!fs_spots && !fs_points) || gSnapshotNoPost || sUnderWaterRender ||
        !gFSSpotVolumetricProgram.isComplete() || !gFSSpotVolumetricCompositeProgram.isComplete())
    // </FS:Trish>
    {
        return;
    }

    // The projectors to march, nearest first: those holding a shadow slot, then the other
    // projectors near the camera (all of them, if asked for, else those within the near range)
    struct VolumeLight
    {
        LLDrawable* mDrawable;
        F32 mDistance;
        S32 mSlot;      // shadow slot, -1 for none
        F32 mWeight;    // fade in and out, 0 to 1
    };
    // kept between frames (cleared, not freed): no allocations a frame
    static std::vector<VolumeLight> lights;
    lights.clear();
    static LLCachedControl<F32> near_range(gSavedSettings, "FSRenderSpotVolumetricNearRange", 20.f);

    LLViewerCamera* camera = LLViewerCamera::getInstance();
    const LLVector3 eye = camera->getOrigin();
    auto usable = [&](LLDrawable* drawable) -> LLVOVolume*
    {
        LLVOVolume* volume = drawable ? drawable->getVOVolume() : nullptr;
        if (!fs_spots || !volume || !volume->isLightSpotlight() || (volume->isAttachment() && !sRenderAttachedLights)) // <FS:Trish/> no cones while only the glow runs
        {
            return nullptr;
        }
        const F32 s = volume->getLightRadius() * 1.5f;
        if (s <= 0.001f || volume->getLightLinearColor().magVecSquared() < 0.001f)
        {
            return nullptr;
        }
        LLVector4a center;
        center.load3(drawable->getPositionAgent().mV);
        LLVector4a radius;
        radius.splat(s);
        return camera->AABBInFrustumNoFarClip(center, radius) ? volume : nullptr;
    };

    const U32 shadow_slots = RenderShadowDetail > 1 ? fsSpotShadowCount() : 0;
    for (U32 slot = 0; slot < shadow_slots; slot++)
    {
        LLDrawable* drawable = mShadowSpotLight[slot];
        if (usable(drawable) && mSpotShadow[slot].isComplete())
        {
            lights.push_back({ drawable, dist_vec(eye, drawable->getPositionAgent()), (S32)slot, 0.f });
        }
    }
    const F32 near_limit = llmax((F32)near_range, 0.f);
    if (unshadowed || near_limit > 0.f)
    {
        for (const Light& light : mNearbyLights)
        {
            LLDrawable* drawable = light.drawable;
            bool listed = false;
            for (const VolumeLight& l : lights)
            {
                listed |= l.mDrawable == drawable;
            }
            if (!listed && usable(drawable))
            {
                const F32 distance = dist_vec(eye, drawable->getPositionAgent());
                if (unshadowed || distance < near_limit)
                {
                    lights.push_back({ drawable, distance, -1, 0.f });
                }
            }
        }
    }
    std::sort(lights.begin(), lights.end(), [](const VolumeLight& a, const VolumeLight& b) { return a.mDistance < b.mDistance; });

    // The nearest max_lights are wanted. A light fades in when it becomes one of them and out
    // when it stops being one, rather than popping, and goes on being drawn while it fades out.
    // The weights live as long as the light stays a candidate: one that leaves the frustum or
    // the nearby lights is dropped at once. The pointers are only compared, never followed.
    static std::unordered_map<const LLDrawable*, F32> s_weights;
    static std::unordered_map<const LLDrawable*, F32> weights;  // swapped with s_weights below; cleared, not freed
    weights.clear();
    const size_t wanted = (size_t)llclamp((S32)max_lights, 1, 16);
    const F32 step = llclamp(gFrameIntervalSeconds.value(), 0.f, 0.1f) / 0.35f;
    static std::vector<VolumeLight> drawn;  // swapped with lights below
    drawn.clear();
    for (size_t i = 0; i < lights.size(); ++i)
    {
        auto it = s_weights.find(lights[i].mDrawable);
        F32 w = it != s_weights.end() ? it->second : 0.f;
        w = i < wanted ? llmin(w + step, 1.f) : llmax(w - step, 0.f);
        if (w > 0.f && drawn.size() < wanted + 4)
        {
            weights[lights[i].mDrawable] = w;
            drawn.push_back(lights[i]);
            drawn.back().mWeight = w;
        }
    }
    s_weights.swap(weights);
    lights.swap(drawn);
    // <FS:Trish> The point light glow's lists, from the light pass's lights
    const bool fs_points_drawn = fs_points && gFSClusteredLights.prepareScatter(point_max_lights);
    if (lights.empty() && !fs_points_drawn)
    // </FS:Trish>
    {
        return;
    }

    LL_PROFILE_GPU_ZONE("spot volumetrics");

    const F32 scale = llclamp((F32)resolution, 0.25f, 1.f);
    const U32 width = llmax((U32)(mRT->screen.getWidth() * scale), 1u);
    const U32 height = llmax((U32)(mRT->screen.getHeight() * scale), 1u);
    if (!fs_ensure_target(mSpotVolumeMap, width, height, GL_RGBA16F)) // scattered light, distance marched to
    {
        return;
    }

    LLGLDepthTest depth(GL_FALSE, GL_FALSE);
    LLGLDisable cull(GL_CULL_FACE);

    static LLStaticHashedString s_vol_shadow_matrix("vol_shadow_matrix");
    static LLStaticHashedString s_vol_shadowed("vol_shadowed");
    static LLStaticHashedString s_vol_shadow_fade("vol_shadow_fade");
    static LLStaticHashedString s_vol_steps("vol_steps");
    static LLStaticHashedString s_vol_density("vol_density");
    static LLStaticHashedString s_vol_anisotropy("vol_anisotropy");
    static LLStaticHashedString s_vol_strength("vol_strength");
    static LLStaticHashedString s_vol_frame_offset("vol_frame_offset"); // <FS:Trish/>
    const glm::mat4 modelview = get_current_modelview();
    // <FS:Trish> FSRenderSpotVolumetricTemporal: half the steps, a start offset that moves every
    // frame, and a resolve that blends with the last frames
    const bool temporal = temporal_setting && gFSSpotVolumetricTemporalProgram.isComplete();
    const S32 budget_steps = FSFrameBudget::apply(FSBudgetKnob::SpotVolumetricSteps, (S32)steps, 4); // FSRenderFrameBudget
    const S32 march_steps = temporal ? llmax(budget_steps / 2, 4) : budget_steps;
    // </FS:Trish>
    const glm::mat4 trans(0.5f, 0.0f, 0.0f, 0.0f,
                          0.0f, 0.5f, 0.0f, 0.0f,
                          0.0f, 0.0f, 0.5f, 0.0f,
                          0.5f, 0.5f, 0.5f, 1.0f);

    // March, one additive draw per light
    {
        LLGLSLShader& shader = gFSSpotVolumetricProgram;
        mSpotVolumeMap.bindTarget();
        glClearColor(0, 0, 0, 0);
        mSpotVolumeMap.clear(GL_COLOR_BUFFER_BIT);
        LLGLEnable blend(GL_BLEND);
        gGL.setSceneBlendType(LLRender::BT_ADD);

        // <FS:Trish> The point light glow first, writing the distances into alpha for the map
        bool fs_glow_drawn = false;
        if (fs_points_drawn)
        {
            gGL.setColorMask(true, true);
            fs_glow_drawn = gFSClusteredLights.drawScatter(mRT->deferredScreen, mScreenTriangleVB,
                                                           (F32)point_strength / (fs_spots ? (F32)strength : 1.f),
                                                           (F32)anisotropy, point_max_lights);
        }
        // </FS:Trish>

        shader.bind();
        shader.bindTexture(LLShaderMgr::DEFERRED_DEPTH, &mRT->deferredScreen, true);
        shader.uniform1i(s_vol_steps, llclamp(march_steps, 4, 64)); // <FS:Trish/>
        shader.uniform1f(s_vol_frame_offset, temporal ? fmodf((F32)(LLFrameTimer::getFrameCount() % 4096) * 0.618034f, 1.f) : 0.f); // <FS:Trish/>
        shader.uniform1f(s_vol_density, (F32)density);
        FSClusteredLights::setAirUniforms(shader, spot_height_fog); // <FS:Trish/> FSRenderSpotVolumetricUseHeightFog
        shader.uniform1f(s_vol_anisotropy, llclamp((F32)anisotropy, 0.f, 0.9f));
        shader.uniform1f(LLShaderMgr::DEFERRED_SPOT_SHADOW_BIAS, RenderSpotShadowBias);
        const S32 shadow_channel = shader.enableTexture(LLShaderMgr::DEFERRED_SHADOW0);
        const S32 proj_channel = shader.enableTexture(LLShaderMgr::DEFERRED_PROJECTION);

        bool first = !fs_glow_drawn; // <FS:Trish/> the glow wrote the distances
        for (const VolumeLight& light : lights)
        {
            LLDrawable* drawablep = light.mDrawable;
            LLVOVolume* volume = drawablep->getVOVolume();

            // The projector's frustum and texture parameters, as setupSpotLight sets them (it
            // can't be called here: it also ranks the lights for the shadow slots)
            LLVector3 params = volume->getSpotLightParams();
            F32 fov = params.mV[0];
            F32 focus = params.mV[1];

            LLVector3 pos = drawablep->getPositionAgent();
            LLQuaternion quat = volume->getRenderRotation();
            LLVector3 scale3 = volume->getScale();

            LLVector3 at_axis(0, 0, -scale3.mV[2] * 0.5f);
            at_axis *= quat;
            LLVector3 np = pos + at_axis;
            at_axis.normVec();
            F32 dist = (scale3.mV[1] * 0.5f) / tanf(fov * 0.5f);
            LLVector3 origin = np - at_axis * dist;

            LLMatrix4 light_mat(quat, LLVector4(origin, 1.f));
            glm::mat4 light_to_screen = modelview * glm::make_mat4((F32*)light_mat.mMatrix);
            glm::mat4 screen_to_light = glm::inverse(light_to_screen);

            F32 s = volume->getLightRadius() * 1.5f;
            F32 near_clip = dist;
            F32 far_clip = s + dist - scale3.mV[VZ];
            F32 proj_range = far_clip - near_clip;

            glm::vec3 p1 = mul_mat4_vec3(light_to_screen, glm::vec3(0, 0, -(near_clip + 0.01f)));
            glm::vec3 p2 = mul_mat4_vec3(light_to_screen, glm::vec3(0, 0, -(near_clip + 1.f)));
            glm::vec3 n = glm::normalize(p2 - p1);
            glm::vec3 screen_origin = mul_mat4_vec3(light_to_screen, glm::vec3(0, 0, 0));
            glm::vec3 center = mul_mat4_vec3(modelview, glm::vec3(pos.mV[0], pos.mV[1], pos.mV[2]));

            screen_to_light = trans * glm::perspective(fov, scale3.mV[VX] / scale3.mV[VY], near_clip, far_clip) * screen_to_light;

            shader.uniformMatrix4fv(LLShaderMgr::PROJECTOR_MATRIX, 1, false, glm::value_ptr(screen_to_light));
            shader.uniform3fv(LLShaderMgr::PROJECTOR_N, 1, glm::value_ptr(n));
            shader.uniform3fv(LLShaderMgr::PROJECTOR_ORIGIN, 1, glm::value_ptr(screen_origin));
            shader.uniform1f(LLShaderMgr::PROJECTOR_RANGE, proj_range);
            shader.uniform3fv(LLShaderMgr::LIGHT_CENTER, 1, glm::value_ptr(center));
            shader.uniform1f(LLShaderMgr::LIGHT_SIZE, s);
            shader.uniform1f(LLShaderMgr::LIGHT_FALLOFF, volume->getLightFalloff(DEFERRED_LIGHT_FALLOFF));
            LLColor3 col = volume->getLightLinearColor() * light.mWeight;
            shader.uniform3fv(LLShaderMgr::DIFFUSE_COLOR, 1, col.mV);

            LLViewerTexture* img = volume->getLightTexture();
            if (!img)
            {
                img = LLViewerFetchedTexture::sWhiteImagep;
            }
            if (proj_channel > -1 && img)
            {
                gGL.getTexUnit(proj_channel)->bind(img);
                F32 lod_range = logf((F32)img->getWidth()) / logf(2.f);
                shader.uniform1f(LLShaderMgr::PROJECTOR_FOCUS, focus);
                shader.uniform1f(LLShaderMgr::PROJECTOR_LOD, lod_range);
            }

            // The shadow map of its slot, else the light passes through everything. A depth map
            // stays bound either way, so the shadow sampler's unit never holds another kind.
            LLRenderTarget* shadow_map = light.mSlot >= 0 ? &mSpotShadow[light.mSlot] : (mSpotShadow[0].isComplete() ? &mSpotShadow[0] : nullptr);
            if (shadow_channel > -1)
            {
                if (shadow_map)
                {
                    gGL.getTexUnit(shadow_channel)->bind(shadow_map, true);
                }
                else
                {
                    gGL.getTexUnit(shadow_channel)->unbind(LLTexUnit::TT_TEXTURE);
                }
            }
            shader.uniform1i(s_vol_shadowed, light.mSlot >= 0 && shadow_channel > -1 ? 1 : 0);
            if (light.mSlot >= 0)
            {
                const glm::mat4& m = light.mSlot < 2 ? mSunShadowMatrix[4 + light.mSlot] : mFSSpotShadowMatrix[light.mSlot];
                shader.uniformMatrix4fv(s_vol_shadow_matrix, 1, GL_FALSE, glm::value_ptr(m));
                shader.uniform1f(s_vol_shadow_fade, 1.f - mSpotLightFade[light.mSlot]);
            }

            // <FS:Trish> Dust motes: the nearest lights also light the motes
            if (dust_motes && mFSDustSpotCount < FS_DUST_MAX_SPOTS)
            {
                const bool shadowed = light.mSlot >= 0 && shadow_channel > -1;
                FSDustSpot& dust = mFSDustSpots[mFSDustSpotCount++];
                dust.mProj = screen_to_light;
                dust.mShadowMatrix = shadowed ? (light.mSlot < 2 ? mSunShadowMatrix[4 + light.mSlot] : mFSSpotShadowMatrix[light.mSlot]) : glm::mat4(1.f);
                dust.mCenter.set(center.x, center.y, center.z, s);
                dust.mOrigin.set(screen_origin.x, screen_origin.y, screen_origin.z, volume->getLightFalloff(DEFERRED_LIGHT_FALLOFF));
                dust.mColor.set(col.mV[0], col.mV[1], col.mV[2], shadowed ? 1.f - mSpotLightFade[light.mSlot] : -1.f);
                dust.mSlot = shadowed ? light.mSlot : -1;
            }
            // </FS:Trish>

            // The first light also writes the distances into alpha, the others add colour only,
            // so the others only need the pixels their light's sphere covers: a scissor around
            // its projected bounds, unless the camera is in or near it
            gGL.setColorMask(true, first);
            bool scissored = false;
            S32 scissor_rect[4] = { 0, 0, 0, 0 };
            if (!first)
            {
                const glm::mat4 view_proj = get_current_projection() * modelview;
                F32 min_x = 1.f, min_y = 1.f, max_x = -1.f, max_y = -1.f;
                bool behind = false;
                for (S32 corner = 0; corner < 8 && !behind; ++corner)
                {
                    const glm::vec4 c = view_proj * glm::vec4(pos.mV[VX] + ((corner & 1) ? s : -s),
                                                               pos.mV[VY] + ((corner & 2) ? s : -s),
                                                               pos.mV[VZ] + ((corner & 4) ? s : -s), 1.f);
                    if (c.w < 0.1f)
                    {
                        behind = true; // a corner at or behind the camera: the bounds are the screen
                        break;
                    }
                    min_x = llmin(min_x, c.x / c.w);
                    max_x = llmax(max_x, c.x / c.w);
                    min_y = llmin(min_y, c.y / c.w);
                    max_y = llmax(max_y, c.y / c.w);
                }
                if (!behind)
                {
                    const S32 x0 = llclamp((S32)floorf((min_x * 0.5f + 0.5f) * width) - 2, 0, (S32)width);
                    const S32 x1 = llclamp((S32)ceilf((max_x * 0.5f + 0.5f) * width) + 2, 0, (S32)width);
                    const S32 y0 = llclamp((S32)floorf((min_y * 0.5f + 0.5f) * height) - 2, 0, (S32)height);
                    const S32 y1 = llclamp((S32)ceilf((max_y * 0.5f + 0.5f) * height) + 2, 0, (S32)height);
                    if (x1 <= x0 || y1 <= y0)
                    {
                        continue; // off screen
                    }
                    scissor_rect[0] = x0;
                    scissor_rect[1] = y0;
                    scissor_rect[2] = x1 - x0;
                    scissor_rect[3] = y1 - y0;
                    scissored = true;
                }
            }
            first = false;
            if (scissored)
            {
                LLGLEnable scissor_test(GL_SCISSOR_TEST);
                glScissor(scissor_rect[0], scissor_rect[1], scissor_rect[2], scissor_rect[3]);
                fsDrawScreenTriangle(mScreenTriangleVB);
            }
            else
            {
                fsDrawScreenTriangle(mScreenTriangleVB);
            }
        }

        shader.disableTexture(LLShaderMgr::DEFERRED_PROJECTION);
        shader.disableTexture(LLShaderMgr::DEFERRED_SHADOW0);
        shader.unbind();
        gGL.setColorMask(true, true);
        mSpotVolumeMap.flush();
    }

    // <FS:Trish> FSRenderSpotVolumetricTemporal: resolve against the history; the composite then
    // filters the resolved light up instead of this frame's march
    LLRenderTarget* fs_volume = &mSpotVolumeMap;
    if (temporal)
    {
        const U32 frame = LLFrameTimer::getFrameCount();
        // not across a teleport, region crossing, camera cut or resize, nor into or out of a snapshot (FSFrameData)
        const FSFrameData& fs_fd = FSFrameData::get();
        // nor across a change of the composite's multiplier: the point glow is drawn divided by the projector
        // strength and multiplied back after, so the history was in other units, and moving the slider flashed it
        const F32 fs_vol_scale = fs_spots ? (F32)strength : 1.f;
        bool history = mFSSpotVolumeHistoryFrame != 0 && mFSSpotVolumeHistoryFrame + 1 == frame && fs_fd.mActive &&
                       fs_fd.mHistoryValid && mFSSpotVolumeHistoryScale == fs_vol_scale;
        for (LLRenderTarget& target : mFSSpotVolumeHistory)
        {
            if (!target.isComplete() || target.getWidth() != width || target.getHeight() != height)
            {
                history = false;
                if (!fs_ensure_target(target, width, height, GL_RGBA16F))
                {
                    history = false;
                }
            }
        }
        if (mFSSpotVolumeHistory[0].isComplete() && mFSSpotVolumeHistory[1].isComplete())
        {
            LLRenderTarget& prev = mFSSpotVolumeHistory[mFSSpotVolumeHistoryIndex];
            LLRenderTarget& next = mFSSpotVolumeHistory[1 - mFSSpotVolumeHistoryIndex];
            static LLStaticHashedString s_inv_proj("fs_vol_inv_proj");
            static LLStaticHashedString s_reproject("fs_vol_reproject");
            static LLStaticHashedString s_history("fs_vol_history");
            static LLStaticHashedString s_to_prev_view("fs_vol_to_prev_view");
            const glm::mat4 proj = get_current_projection();
            // this frame's camera space to last frame's, then last frame's projection (a zoom changes it; the same
            // unjittered matrix as get_current_projection, FSFrameData::captureCamera)
            //const glm::mat4 reproject = proj * gGLInverseDeltaModelView;
            const glm::mat4 prev_proj = fs_fd.mActive && fs_fd.mHasPrevCamera ? fs_fd.mPrevCamera.mProj : proj;
            const glm::mat4 reproject = prev_proj * gGLInverseDeltaModelView;

            LLGLSLShader& resolve = gFSSpotVolumetricTemporalProgram;
            next.bindTarget();
            resolve.bind();
            resolve.bindTexture(LLShaderMgr::DEFERRED_DIFFUSE, &mSpotVolumeMap, false, LLTexUnit::TFO_POINT);
            resolve.bindTexture(LLShaderMgr::DEFERRED_SPECULAR, &prev, false, LLTexUnit::TFO_BILINEAR);
            resolve.uniformMatrix4fv(s_inv_proj, 1, GL_FALSE, glm::value_ptr(glm::inverse(proj)));
            resolve.uniformMatrix4fv(s_reproject, 1, GL_FALSE, glm::value_ptr(reproject));
            resolve.uniformMatrix4fv(s_to_prev_view, 1, GL_FALSE, glm::value_ptr(gGLInverseDeltaModelView));
            resolve.uniform1f(s_history, history ? 0.85f : 0.f);
            {
                LLGLDisable blend(GL_BLEND);
                fsDrawScreenTriangle(mScreenTriangleVB);
            }
            resolve.unbind();
            next.flush();

            mFSSpotVolumeHistoryIndex = 1 - mFSSpotVolumeHistoryIndex;
            mFSSpotVolumeHistoryFrame = frame;
            mFSSpotVolumeHistoryScale = fs_vol_scale;
            fs_volume = &next;
        }
    }
    else if (mFSSpotVolumeHistoryFrame != 0)
    {
        mFSSpotVolumeHistory[0].release();
        mFSSpotVolumeHistory[1].release();
        mFSSpotVolumeHistoryFrame = 0;
    }
    // </FS:Trish>

    // Composite onto the HDR scene
    {
        mRT->screen.bindTarget();
        gGL.setColorMask(true, false); // the screen's alpha is glow
        LLGLEnable blend(GL_BLEND);
        gGL.setSceneBlendType(LLRender::BT_ADD);

        // <FS:Trish> FSRenderMergePostPasses: the rays renderSunRays or renderUnderwaterRays held back, in the same pass
        if (sFSPendingRayMap)
        {
            static LLStaticHashedString s_ray_color("ray_color");
            LLGLSLShader& merged = gFSVolumetricCompositeProgram;
            merged.bind();
            merged.bindTexture(LLShaderMgr::DEFERRED_DIFFUSE, sFSPendingRayMap, false, LLTexUnit::TFO_POINT);
            merged.bindTexture(LLShaderMgr::DEFERRED_SPECULAR, fs_volume, false, LLTexUnit::TFO_POINT);
            merged.bindTexture(LLShaderMgr::DEFERRED_DEPTH, &mRT->deferredScreen, true);
            merged.uniform2f(LLShaderMgr::DEFERRED_SCREEN_RES, (GLfloat)mRT->screen.getWidth(), (GLfloat)mRT->screen.getHeight());
            merged.uniform3fv(s_ray_color, 1, sFSPendingRayColor.mV);
            merged.uniform1f(s_vol_strength, fs_spots ? (F32)strength : 1.f);
            fsDrawScreenTriangle(mScreenTriangleVB);
            merged.unbind();
            sFSPendingRayMap = nullptr;
        }
        else
        {
        // </FS:Trish>
        gFSSpotVolumetricCompositeProgram.bind();
        gFSSpotVolumetricCompositeProgram.bindTexture(LLShaderMgr::DEFERRED_DIFFUSE, fs_volume, false, LLTexUnit::TFO_POINT); // <FS:Trish/>
        gFSSpotVolumetricCompositeProgram.bindTexture(LLShaderMgr::DEFERRED_DEPTH, &mRT->deferredScreen, true);
        gFSSpotVolumetricCompositeProgram.uniform1f(s_vol_strength, fs_spots ? (F32)strength : 1.f); // <FS:Trish/> the glow scales itself
        fsDrawScreenTriangle(mScreenTriangleVB);
        gFSSpotVolumetricCompositeProgram.unbind();
        } // <FS:Trish/>

        gGL.setSceneBlendType(LLRender::BT_ALPHA);
        gGL.setColorMask(true, true);
        mRT->screen.flush();
    }
}

// <FS:Trish> Dust motes: tiny specks floating in the sunbeams and projector cones, sharp at full
// resolution. One full screen draw (fsDustMotesF) walks each pixel's view ray through a world
// fixed grid of cells near the camera, finds the first mote on it and lights it with the sun
// shadow and the projectors the volumetric passes used this frame, added to the HDR scene before
// exposure.
// Pixels where the volumetric maps saw no lit air are skipped. Nothing runs unless the sun rays
// or the volumetric projector light ran this frame, so it is off underwater and in snapshots
// without post processing, like them; reflection probes never reach the post passes.
void LLPipeline::renderDustMotes()
{
    static LLCachedControl<bool> enabled(gSavedSettings, "FSRenderDustMotes", false);
    static LLCachedControl<F32> density(gSavedSettings, "FSRenderDustMotesDensity", 2.f);
    static LLCachedControl<F32> mote_size(gSavedSettings, "FSRenderDustMotesSize", 1.5f);
    static LLCachedControl<F32> brightness(gSavedSettings, "FSRenderDustMotesBrightness", 1.f);
    static LLCachedControl<F32> range(gSavedSettings, "FSRenderDustMotesRange", 12.f);
    static LLCachedControl<F32> turbulence(gSavedSettings, "FSRenderDustMotesTurbulence", 1.f);

    // What the volumetric passes lit this frame, cleared so it never carries into the next
    const bool sun_on = mFSDustSunValid;
    const U32 spot_count = llmin(mFSDustSpotCount, FS_DUST_MAX_SPOTS);
    mFSDustSunValid = false;
    mFSDustSpotCount = 0;

    if (!enabled || (!sun_on && spot_count == 0) || brightness <= 0.f || density <= 0.f ||
        gCubeSnapshot || gSnapshotNoPost || sUnderWaterRender || !gFSDustMotesProgram.isComplete())
    {
        return;
    }

    LL_PROFILE_ZONE_SCOPED_CATEGORY_PIPELINE;
    LL_PROFILE_GPU_ZONE("dust motes");

    // The grid: cells sized so the range spans at most 24 of them, one mote at most per cell
    const F32 dust_range = llclamp((F32)range, 2.f, 30.f);
    const F32 cell = llclamp(dust_range / 24.f, 0.25f, 1.25f);
    const F32 probability = llclamp((F32)density * cell * cell * cell, 0.f, 1.f);

    // The points: every cell whose mote can be within the range, as offsets from the camera's
    // cell. Built once per grid radius (at most 51^3 points).
    const S32 radius = (S32)ceilf(dust_range / cell) + 1;
    if (sFSDustPoints.isNull() || sFSDustPointsRadius != radius)
    {
        fs_release_dust_points();
        const S32 side = 2 * radius + 1;
        const U32 count = (U32)(side * side * side);
        LLPointer<LLVertexBuffer> vb = new LLVertexBuffer(LLVertexBuffer::MAP_VERTEX);
        if (vb->allocateBuffer(count, 0))
        {
            LLStrider<LLVector3> vert;
            vb->getVertexStrider(vert);
            for (S32 z = -radius; z <= radius; ++z)
            {
                for (S32 y = -radius; y <= radius; ++y)
                {
                    for (S32 x = -radius; x <= radius; ++x)
                    {
                        (vert++)->set((F32)x, (F32)y, (F32)z);
                    }
                }
            }
            vb->unmapBuffer();
            sFSDustPoints = vb;
            sFSDustPointsRadius = radius;
        }
    }
    if (sFSDustPoints.isNull())
    {
        return;
    }

    // Time, wrapped in double precision: each mote drifts on its own, and all its motion runs on
    // whole turns of the shader's 960 second cycle, so the wrap is seamless
    constexpr F64 DRIFT_CYCLE = 960.0;
    const F32 drift_time = (F32)fmod(LLFrameTimer::getElapsedSeconds(), DRIFT_CYCLE);
    LLViewerCamera* camera = LLViewerCamera::getInstance();
    // With FSRenderWindEffects the whole grid is carried by the region's wind: the camera is placed
    // in air that has moved by the wind's drift (zero without the option). Motes still enter and
    // leave at the range's soft edge, so the moving grid never pops.
    const LLVector3d cam_global = gAgent.getPosGlobalFromAgent(camera->getOrigin()) - FSWindField::dustDriftOffset();
    F32 cam_cell[3];
    F32 cell_base[3];
    for (S32 i = 0; i < 3; ++i)
    {
        // The camera in cells of the world fixed grid, split into a whole cell (wrapped, the hash
        // wraps with it) and the position inside it, so the shader works with small numbers
        const F64 g = cam_global.mdV[i] / (F64)cell;
        const F64 whole = floor(g);
        cam_cell[i] = (F32)(g - whole);
        F64 wrapped = fmod(whole, 65536.0);
        if (wrapped < 0.0)
        {
            wrapped += 65536.0;
        }
        cell_base[i] = (F32)wrapped;
    }

    const glm::mat4 view_to_world = glm::mat4(glm::transpose(glm::mat3(get_current_modelview()))); // rotation only

    // Colours scaled so brightness 1 makes a backlit mote about as bright as a sunlit surface
    const F32 gain = (F32)brightness * 0.15f;
    const LLColor3 sun_color = sun_on ? mFSDustSunColor * gain : LLColor3::black;

    F32 spot_proj[FS_DUST_MAX_SPOTS * 16] = {};
    F32 spot_shadow_matrix[FS_DUST_MAX_SPOTS * 16] = {};
    F32 spot_center[FS_DUST_MAX_SPOTS * 4] = {};
    F32 spot_origin[FS_DUST_MAX_SPOTS * 4] = {};
    F32 spot_color[FS_DUST_MAX_SPOTS * 4] = {};
    for (U32 i = 0; i < spot_count; ++i)
    {
        const FSDustSpot& spot = mFSDustSpots[i];
        memcpy(spot_proj + i * 16, glm::value_ptr(spot.mProj), sizeof(F32) * 16);
        memcpy(spot_shadow_matrix + i * 16, glm::value_ptr(spot.mShadowMatrix), sizeof(F32) * 16);
        memcpy(spot_center + i * 4, spot.mCenter.mV, sizeof(F32) * 4);
        memcpy(spot_origin + i * 4, spot.mOrigin.mV, sizeof(F32) * 4);
        spot_color[i * 4 + 0] = spot.mColor.mV[0] * gain;
        spot_color[i * 4 + 1] = spot.mColor.mV[1] * gain;
        spot_color[i * 4 + 2] = spot.mColor.mV[2] * gain;
        spot_color[i * 4 + 3] = spot.mColor.mV[3];
    }

    static LLStaticHashedString s_proj("dust_proj");
    static LLStaticHashedString s_spot_shadow[FS_DUST_MAX_SPOTS] = {
        LLStaticHashedString("dust_spot_shadow0"), LLStaticHashedString("dust_spot_shadow1"),
        LLStaticHashedString("dust_spot_shadow2"), LLStaticHashedString("dust_spot_shadow3") };
    static LLStaticHashedString s_sun_on("dust_sun_on");
    static LLStaticHashedString s_sun_color("dust_sun_color");
    static LLStaticHashedString s_spot_count("dust_spot_count");
    static LLStaticHashedString s_spot_proj("dust_spot_proj");
    static LLStaticHashedString s_spot_shadow_matrix("dust_spot_shadow_matrix");
    static LLStaticHashedString s_spot_center("dust_spot_center");
    static LLStaticHashedString s_spot_origin("dust_spot_origin");
    static LLStaticHashedString s_spot_color("dust_spot_color");
    static LLStaticHashedString s_view_to_world("dust_view_to_world");
    static LLStaticHashedString s_cam_cell("dust_cam_cell");
    static LLStaticHashedString s_cell_base("dust_cell_base");
    static LLStaticHashedString s_cell_size("dust_cell_size");
    static LLStaticHashedString s_range("dust_range");
    static LLStaticHashedString s_probability("dust_probability");
    static LLStaticHashedString s_size("dust_size");
    static LLStaticHashedString s_time("dust_time");
    static LLStaticHashedString s_turbulence("dust_turbulence");

    LLGLDepthTest depth(GL_FALSE, GL_FALSE);
    LLGLDisable cull(GL_CULL_FACE);

    mRT->screen.bindTarget();
    gGL.setColorMask(true, false); // the screen's alpha is glow
    LLGLEnable blend(GL_BLEND);
    gGL.setSceneBlendType(LLRender::BT_ADD);

    LLGLSLShader& shader = gFSDustMotesProgram;
    bindDeferredShader(shader); // depth, sun shadow maps, their matrices and the light directions

    // The shader's own samplers go on the units after the ones the program reserved, as
    // fsBeginExtraSpotShadows does
    S32 units[FS_DUST_MAX_SPOTS];
    S32 unit_count = 0;
    S32 next = shader.mActiveTextureChannels;
    const S32 limit = llmin(gGLManager.mNumTextureImageUnits, (S32)LL_NUM_TEXTURE_LAYERS);
    auto take_unit = [&](const LLStaticHashedString& name) -> S32
    {
        if (shader.getUniformLocation(name) < 0 || next >= limit)
        {
            return -1;
        }
        shader.uniform1i(name, next);
        units[unit_count++] = next;
        return next++;
    };

    // Each mote is lit where it is (one shadow tap), so the volumetric passes only say whether
    // there is light this frame
    const bool sun_mask = sun_on;
    const bool spot_mask = spot_count > 0;

    // Each projector's shadow map. Unused samplers still get a depth map, so a shadow sampler's
    // unit never holds another kind of texture.
    LLRenderTarget* any_depth = mSpotShadow[0].isComplete() ? &mSpotShadow[0] : (mRT->shadow[0].isComplete() ? &mRT->shadow[0] : nullptr);
    for (U32 i = 0; i < FS_DUST_MAX_SPOTS; ++i)
    {
        const S32 unit = take_unit(s_spot_shadow[i]);
        const S32 slot = i < spot_count ? mFSDustSpots[i].mSlot : -1;
        LLRenderTarget* map = (slot >= 0 && mSpotShadow[slot].isComplete()) ? &mSpotShadow[slot] : any_depth;
        if (slot >= 0 && (unit < 0 || map != &mSpotShadow[slot]))
        {
            spot_color[i * 4 + 3] = -1.f; // its map is gone or has no unit: unshadowed
        }
        if (unit < 0)
        {
            continue;
        }
        if (map)
        {
            gGL.getTexUnit(unit)->bind(map, true);
        }
        else
        {
            gGL.getTexUnit(unit)->unbind(LLTexUnit::TT_TEXTURE);
        }
    }

    shader.uniform1i(LLShaderMgr::SUN_UP_FACTOR, LLEnvironment::instance().getIsSunUp() ? 1 : 0);
    shader.uniform1i(s_sun_on, sun_mask ? 1 : 0);
    shader.uniform3fv(s_sun_color, 1, sun_color.mV);
    shader.uniform1i(s_spot_count, spot_mask ? (S32)spot_count : 0);
    shader.uniformMatrix4fv(s_spot_proj, FS_DUST_MAX_SPOTS, GL_FALSE, spot_proj);
    shader.uniformMatrix4fv(s_spot_shadow_matrix, FS_DUST_MAX_SPOTS, GL_FALSE, spot_shadow_matrix);
    shader.uniform4fv(s_spot_center, FS_DUST_MAX_SPOTS, spot_center);
    shader.uniform4fv(s_spot_origin, FS_DUST_MAX_SPOTS, spot_origin);
    shader.uniform4fv(s_spot_color, FS_DUST_MAX_SPOTS, spot_color);
    shader.uniformMatrix4fv(s_view_to_world, 1, GL_FALSE, glm::value_ptr(view_to_world));
    // <FS:Trish> FSRenderReverseZ: the motes are rasterised with it, like everything syncMatrices projects
    shader.uniformMatrix4fv(s_proj, 1, GL_FALSE, glm::value_ptr(FSReverseZ::rasterProjection(get_current_projection())));
    // </FS:Trish>
    shader.uniform3fv(s_cam_cell, 1, cam_cell);
    shader.uniform3fv(s_cell_base, 1, cell_base);
    shader.uniform1f(s_cell_size, cell);
    shader.uniform1f(s_range, dust_range);
    shader.uniform1f(s_probability, probability);
    shader.uniform1f(s_size, llclamp((F32)mote_size, 0.25f, 6.f));
    shader.uniform1f(s_time, drift_time);
    shader.uniform1f(s_turbulence, llclamp((F32)turbulence, 0.f, 2.f) * 0.07f); // cells, at most 0.14

    if (sun_mask || spot_mask)
    {
        // Point sizes come from the vertex shader
        glEnable(GL_PROGRAM_POINT_SIZE);
        sFSDustPoints->setBuffer();
        sFSDustPoints->drawArrays(LLRender::POINTS, 0, sFSDustPoints->getNumVerts());
        glDisable(GL_PROGRAM_POINT_SIZE);
    }

    for (S32 i = 0; i < unit_count; ++i)
    {
        gGL.getTexUnit(units[i])->unbind(LLTexUnit::TT_TEXTURE);
    }
    unbindDeferredShader(shader);

    gGL.setSceneBlendType(LLRender::BT_ALPHA);
    gGL.setColorMask(true, true);
    mRT->screen.flush();
}
// </FS:Trish>

// Lens dirt: scales the summed bloom by 1 + mask * strength, with a procedural smudge mask fixed
// to the screen, so bright lights and the sun light up the grime on the lens. A blend of
// (dst colour, one) does the multiply in place, without another target.
// <FS:Trish> The mask depends only on the bloom's size and the strength, so it is drawn once into
// mask (each half resolution pixel hashing 27 noise cells) and copied in on the frames after,
// one texel read per pixel, until the size or the strength changes. mask_strength: the strength
// mask holds, -1 for none.
static void fs_apply_lens_dirt(LLRenderTarget& bloom, LLRenderTarget& mask, F32& mask_strength, LLVertexBuffer* vb)
// </FS:Trish>
{
    static LLCachedControl<bool> enabled(gSavedSettings, "FSRenderBloomLensDirt", false);
    static LLCachedControl<F32> strength(gSavedSettings, "FSRenderBloomLensDirtStrength", 1.f);
    static LLStaticHashedString s_strength("dirt_strength");

    const F32 dirt = llclamp((F32)strength, 0.f, 10.f);
    if (!enabled || dirt <= 0.f || !gFSLensDirtProgram.isComplete())
    {
        // <FS:Trish> The cached mask
        mask.release();
        mask_strength = -1.f;
        // </FS:Trish>
        return;
    }

    LL_PROFILE_GPU_ZONE("lens dirt");

    // <FS:Trish> Draw the mask times the strength when the bloom's size or the strength changed. Its
    // alpha is 0, as the shader writes it, so the blend below keeps the bloom's alpha as before.
    const U32 width = bloom.getWidth();
    const U32 height = bloom.getHeight();
    bool cached = gCopyProgram.isComplete();
    if (cached && (!mask.isComplete() || mask.getWidth() != width || mask.getHeight() != height || mask_strength != dirt))
    {
        mask_strength = -1.f;
        if (fs_ensure_target(mask, width, height, GL_RGBA16F))
        {
            LLGLDisable no_blend(GL_BLEND);
            mask.bindTarget();
            gFSLensDirtProgram.bind();
            gFSLensDirtProgram.uniform2f(LLShaderMgr::DEFERRED_SCREEN_RES, (F32)width, (F32)height);
            gFSLensDirtProgram.uniform1f(s_strength, dirt);
            fsDrawScreenTriangle(vb);
            gFSLensDirtProgram.unbind();
            mask.flush();
            mask_strength = dirt;
        }
        else
        {
            cached = false;
        }
    }
    // </FS:Trish>

    LLGLEnable blend(GL_BLEND);
    gGL.blendFunc(LLRender::BF_DEST_COLOR, LLRender::BF_ONE);
    bloom.bindTarget();
    // <FS:Trish> The cached mask, texel for texel; the procedural pass if it could not be kept
    if (cached)
    {
        gCopyProgram.bind();
        gCopyProgram.bindTexture(LLShaderMgr::DIFFUSE_MAP, &mask, false, LLTexUnit::TFO_POINT);
        fsDrawScreenTriangle(vb);
        gCopyProgram.unbindTexture(LLShaderMgr::DIFFUSE_MAP);
        gCopyProgram.unbind();
    }
    else
    {
        gFSLensDirtProgram.bind();
        gFSLensDirtProgram.uniform2f(LLShaderMgr::DEFERRED_SCREEN_RES, (F32)width, (F32)height);
        gFSLensDirtProgram.uniform1f(s_strength, dirt);
        fsDrawScreenTriangle(vb);
        gFSLensDirtProgram.unbind();
    }
    // </FS:Trish>
    bloom.flush();
    gGL.setSceneBlendType(LLRender::BT_ALPHA);
}

// Bloom from the HDR scene: the bright parts at half resolution, blurred down a chain of ever
// smaller levels and summed back up into the first. The tonemap pass adds the result in.
void LLPipeline::renderBloom()
{
    static LLCachedControl<bool> enabled(gSavedSettings, "FSRenderBloom", false);
    static LLCachedControl<F32> threshold(gSavedSettings, "FSRenderBloomThreshold", 1.f);
    static LLCachedControl<F32> knee(gSavedSettings, "FSRenderBloomKnee", 0.5f);
    static LLCachedControl<S32> levels(gSavedSettings, "FSRenderBloomLevels", 6);
    static LLCachedControl<F32> exposure(gSavedSettings, "RenderExposure", 1.f);
    // <FS:Trish> FSRenderBloomHQFilter, for the prefilter, down and up passes
    static LLCachedControl<bool> bloom_hq(gSavedSettings, "FSRenderBloomHQFilter", true);
    static LLStaticHashedString s_bloom_hq("fs_bloom_hq");
    // </FS:Trish>
    // <FS:Trish> FSRenderDualFilterBlur: the down and up passes with the dual filter (Bjorge 2015), 5 and 8
    // taps a level instead of 13 and 13. The prefilter (threshold and firefly weights) stays as above.
    static LLCachedControl<bool> dual_filter(gSavedSettings, "FSRenderDualFilterBlur", false);
    static LLStaticHashedString s_dual_offset("dual_offset");
    const bool fs_dual = dual_filter && gFSDualFilterDownProgram.isComplete() && gFSDualFilterUpProgram.isComplete();
    LLGLSLShader& fs_down_program = fs_dual ? gFSDualFilterDownProgram : gFSBloomDownProgram;
    LLGLSLShader& fs_up_program = fs_dual ? gFSDualFilterUpProgram : gFSBloomUpProgram;
    // </FS:Trish>

    mBloomLevelCount = 0;
    if (!enabled)
    {
        for (LLRenderTarget& level : mBloomLevels)
        {
            level.release(); // a no-op on a released target
        }
        mBloomStreak[0].release();
        mBloomStreak[1].release();
        // <FS:Trish> FSRenderBloomLensDirt
        mFSLensDirtMask.release();
        mFSLensDirtMaskStrength = -1.f;
        // </FS:Trish>
        return;
    }
    // the tonemap pass only reads bloom when it runs the post programs
    if (mFSNoPost || gSnapshotNoPost ||
        !gFSBloomPrefilterProgram.isComplete() || !gFSBloomDownProgram.isComplete() || !gFSBloomUpProgram.isComplete())
    {
        return;
    }

    LL_PROFILE_GPU_ZONE("bloom");

    // Each level is half the previous, down to 8 pixels or the level count
    const U32 max_levels = (U32)llclamp((S32)levels, 1, (S32)FS_BLOOM_MAX_LEVELS);
    U32 width = mRT->screen.getWidth() / 2;
    U32 height = mRT->screen.getHeight() / 2;
    U32 count = 0;
    while (count < max_levels && width >= 8 && height >= 8)
    {
        if (!fs_ensure_target(mBloomLevels[count], width, height, GL_RGBA16F))
        {
            break;
        }
        ++count;
        width /= 2;
        height /= 2;
    }
    // <FS:Trish> Levels past this count (FSRenderBloomLevels lowered, a smaller screen) are not drawn or read: freed
    for (U32 i = count; i < FS_BLOOM_MAX_LEVELS; ++i)
    {
        mBloomLevels[i].release(); // a no-op on a released target
    }
    // </FS:Trish>
    if (count == 0)
    {
        return;
    }

    LLGLDepthTest depth(GL_FALSE, GL_FALSE);
    LLGLDisable cull(GL_CULL_FACE);

    static LLStaticHashedString s_src_texel("src_texel");
    static LLStaticHashedString s_exposure("exposure");
    static LLStaticHashedString s_threshold("bloom_threshold");
    static LLStaticHashedString s_knee("bloom_knee");

    {
        LLGLDisable blend(GL_BLEND);

        // Bright pass, full resolution scene into the first level
        mBloomLevels[0].bindTarget();
        gFSBloomPrefilterProgram.bind();
        gFSBloomPrefilterProgram.bindTexture(LLShaderMgr::DEFERRED_DIFFUSE, &mRT->screen, false, LLTexUnit::TFO_BILINEAR);
        gFSBloomPrefilterProgram.bindTexture(LLShaderMgr::EXPOSURE_MAP, &mExposureMap);
        gFSBloomPrefilterProgram.uniform2f(s_src_texel, 1.f / (F32)mRT->screen.getWidth(), 1.f / (F32)mRT->screen.getHeight());
        gFSBloomPrefilterProgram.uniform1f(s_exposure, llclamp((F32)exposure, 0.5f, 4.f)); // as tonemap() clamps it
        gFSBloomPrefilterProgram.uniform1f(s_threshold, llmax((F32)threshold, 0.f));
        gFSBloomPrefilterProgram.uniform1f(s_knee, llmax((F32)knee, 0.f));
        // <FS:Trish> FSRenderBloomHQFilter: firefly weights that keep the shape of evenly bright areas
        gFSBloomPrefilterProgram.uniform1i(s_bloom_hq, bloom_hq ? 1 : 0);
        // </FS:Trish>
        // <FS:Trish> The bright pass cap: the levels are summed into the first one, the streaks add up to
        // 1.2 * 6 * strength times the level count in blue, and the lens dirt multiplies by up to 1 + its
        // strength, all in half float. The cap keeps the end result finite (60,000 of 65,504).
        {
            static LLCachedControl<F32> cap_streaks(gSavedSettings, "FSRenderAnamorphicStreaks", 0.05f);
            static LLCachedControl<bool> cap_dirt_on(gSavedSettings, "FSRenderBloomLensDirt", false);
            static LLCachedControl<F32> cap_dirt(gSavedSettings, "FSRenderBloomLensDirtStrength", 1.f);
            static LLStaticHashedString s_bloom_cap("fs_bloom_cap");
            const F32 streak_gain = 1.2f * 6.f * llclamp((F32)cap_streaks, 0.f, 4.f);
            const F32 dirt_gain = cap_dirt_on ? llclamp((F32)cap_dirt, 0.f, 10.f) : 0.f;
            const F32 headroom = (F32)count * (1.f + streak_gain) * (1.f + dirt_gain);
            gFSBloomPrefilterProgram.uniform1f(s_bloom_cap, llmin(60000.f / headroom, 8000.f));
        }
        // </FS:Trish>
        fsDrawScreenTriangle(mScreenTriangleVB);
        gFSBloomPrefilterProgram.unbind();
        mBloomLevels[0].flush();

        // Down the chain
        // <FS:Trish> FSRenderDualFilterBlur: either program
        //gFSBloomDownProgram.bind();
        fs_down_program.bind();
        // </FS:Trish>
        // <FS:Trish> FSRenderBloomHQFilter: the 13 tap down and round 13 tap up kernels
        //gFSBloomDownProgram.uniform1i(s_bloom_hq, bloom_hq ? 1 : 0);
        if (fs_dual)
        {
            // FSRenderDualFilterBlur: the paper's offset, one source texel. Wider would leave gaps between the
            // taps; the up pass makes up the blur the 13 tap kernel had over this one.
            fs_down_program.uniform1f(s_dual_offset, 1.f);
        }
        else
        {
            fs_down_program.uniform1i(s_bloom_hq, bloom_hq ? 1 : 0);
        }
        // </FS:Trish>
        for (U32 i = 1; i < count; ++i)
        {
            LLRenderTarget& src = mBloomLevels[i - 1];
            mBloomLevels[i].bindTarget();
            // <FS:Trish> FSRenderDualFilterBlur
            //gFSBloomDownProgram.bindTexture(LLShaderMgr::DEFERRED_DIFFUSE, &src, false, LLTexUnit::TFO_BILINEAR);
            //gFSBloomDownProgram.uniform2f(s_src_texel, 1.f / (F32)src.getWidth(), 1.f / (F32)src.getHeight());
            fs_down_program.bindTexture(LLShaderMgr::DEFERRED_DIFFUSE, &src, false, LLTexUnit::TFO_BILINEAR);
            fs_down_program.uniform2f(s_src_texel, 1.f / (F32)src.getWidth(), 1.f / (F32)src.getHeight());
            // </FS:Trish>
            fsDrawScreenTriangle(mScreenTriangleVB);
            mBloomLevels[i].flush();
        }
        // <FS:Trish> FSRenderDualFilterBlur
        //gFSBloomDownProgram.unbind();
        fs_down_program.unbind();
        // </FS:Trish>
    }

    // <FS:Trish> FSRenderLensFlareHQ: the brightest small lights, from the levels before the up pass adds into them
    FSLensFlare::pickLights(mBloomLevels, count, mRT->deferredScreen, mScreenTriangleVB);
    // </FS:Trish>

    // Anamorphic streaks: blur the second level sideways before the up pass adds the smaller levels
    // into it, so only its own bright parts streak
    static LLCachedControl<F32> streaks(gSavedSettings, "FSRenderAnamorphicStreaks", 0.05f);
    static LLStaticHashedString s_streak_step("streak_step");
    static LLStaticHashedString s_streak_gain("streak_gain");
    const F32 streak_strength = llclamp((F32)streaks, 0.f, 4.f);
    bool streaked = false;
    if (streak_strength > 0.f && count >= 2 && gFSBloomStreakProgram.isComplete())
    {
        LLRenderTarget& src = mBloomLevels[1];
        if (fs_ensure_target(mBloomStreak[0], src.getWidth(), src.getHeight(), GL_RGBA16F) &&
            fs_ensure_target(mBloomStreak[1], src.getWidth(), src.getHeight(), GL_RGBA16F))
        {
            LL_PROFILE_GPU_ZONE("bloom streaks");
            LLGLDisable blend(GL_BLEND);
            gFSBloomStreakProgram.bind();
            gFSBloomStreakProgram.uniform2f(s_src_texel, 1.f / (F32)src.getWidth(), 1.f / (F32)src.getHeight());
            gFSBloomStreakProgram.uniform3f(s_streak_gain, 1.f, 1.f, 1.f);
            // Steps of 1, 3, 9 and 27 texels: tapers out over about 120 texels each way, a quarter of the screen width
            LLRenderTarget* pass_src[4] = { &src, &mBloomStreak[0], &mBloomStreak[1], &mBloomStreak[0] };
            LLRenderTarget* pass_dst[4] = { &mBloomStreak[0], &mBloomStreak[1], &mBloomStreak[0], &mBloomStreak[1] };
            const F32 pass_step[4] = { 1.f, 3.f, 9.f, 27.f };
            for (U32 i = 0; i < 4; ++i)
            {
                pass_dst[i]->bindTarget();
                gFSBloomStreakProgram.bindTexture(LLShaderMgr::DEFERRED_DIFFUSE, pass_src[i], false, LLTexUnit::TFO_BILINEAR);
                gFSBloomStreakProgram.uniform1f(s_streak_step, pass_step[i]);
                fsDrawScreenTriangle(mScreenTriangleVB);
                pass_dst[i]->flush();
            }
            gFSBloomStreakProgram.unbind();
            streaked = true;
        }
    }
    else
    {
        mBloomStreak[0].release();
        mBloomStreak[1].release();
    }

    // Back up, each level added onto the next larger one
    {
        LLGLEnable blend(GL_BLEND);
        gGL.setSceneBlendType(LLRender::BT_ADD);
        // <FS:Trish> FSRenderDualFilterBlur: either program
        //gFSBloomUpProgram.bind();
        fs_up_program.bind();
        // </FS:Trish>
        // <FS:Trish> FSRenderBloomHQFilter
        //gFSBloomUpProgram.uniform1i(s_bloom_hq, bloom_hq ? 1 : 0);
        if (fs_dual)
        {
            // FSRenderDualFilterBlur: 1.09 times the 5 tap down's offset of one source texel (2.18 texels on the
            // axes, 1.09 on the diagonals, about twice the paper's). Its variance per axis, 1.33 * 1.09^2 = 1.58
            // source texels squared, is the round 13 tap up's 1.33 plus the 0.25 (in this level's texels) the
            // 5 tap down falls short of the 13 tap one, so the summed bloom keeps the size it has with the
            // smooth filter. Every level's up pass pairs with the down pass that made it.
            fs_up_program.uniform1f(s_dual_offset, 1.09f);
        }
        else
        {
            fs_up_program.uniform1i(s_bloom_hq, bloom_hq ? 1 : 0);
        }
        // </FS:Trish>
        for (S32 i = (S32)count - 1; i > 0; --i)
        {
            LLRenderTarget& src = mBloomLevels[i];
            mBloomLevels[i - 1].bindTarget();
            // <FS:Trish> FSRenderDualFilterBlur
            //gFSBloomUpProgram.bindTexture(LLShaderMgr::DEFERRED_DIFFUSE, &src, false, LLTexUnit::TFO_BILINEAR);
            //gFSBloomUpProgram.uniform2f(s_src_texel, 1.f / (F32)src.getWidth(), 1.f / (F32)src.getHeight());
            fs_up_program.bindTexture(LLShaderMgr::DEFERRED_DIFFUSE, &src, false, LLTexUnit::TFO_BILINEAR);
            fs_up_program.uniform2f(s_src_texel, 1.f / (F32)src.getWidth(), 1.f / (F32)src.getHeight());
            // </FS:Trish>
            fsDrawScreenTriangle(mScreenTriangleVB);
            mBloomLevels[i - 1].flush();
        }
        // <FS:Trish> FSRenderDualFilterBlur
        //gFSBloomUpProgram.unbind();
        fs_up_program.unbind();
        // </FS:Trish>

        // The streaks, tinted the cool blue of an anamorphic flare, added into the summed bloom.
        // The tonemap pass divides the bloom by the level count, so the gain takes it back out.
        if (streaked)
        {
            gFSBloomStreakProgram.bind();
            mBloomLevels[0].bindTarget();
            gFSBloomStreakProgram.bindTexture(LLShaderMgr::DEFERRED_DIFFUSE, &mBloomStreak[1], false, LLTexUnit::TFO_BILINEAR);
            gFSBloomStreakProgram.uniform2f(s_src_texel, 1.f / (F32)mBloomStreak[1].getWidth(), 1.f / (F32)mBloomStreak[1].getHeight());
            gFSBloomStreakProgram.uniform1f(s_streak_step, 0.f);
            const F32 gain = streak_strength * 6.f * (F32)count;
            gFSBloomStreakProgram.uniform3f(s_streak_gain, 0.55f * gain, 0.75f * gain, 1.2f * gain);
            fsDrawScreenTriangle(mScreenTriangleVB);
            mBloomLevels[0].flush();
            gFSBloomStreakProgram.unbind();
        }
        gGL.setSceneBlendType(LLRender::BT_ALPHA);
    }

    fs_apply_lens_dirt(mBloomLevels[0], mFSLensDirtMask, mFSLensDirtMaskStrength, mScreenTriangleVB); // <FS:Trish/> the cached mask

    mBloomLevelCount = count;
}

// White balance as a linear sRGB matrix: von Kries adaptation in CAT02 space from D65 to the
// white of a black body at this temperature, with tint moving it toward green (positive) or
// magenta. Lower temperatures warm the image. Normalised so white keeps its brightness.
static void fs_white_balance_matrix(F32 kelvin, F32 tint, F32 out[9])
{
    // Chromaticity of a black body, Kim et al. cubic spline fit, valid 1667 K to 25000 K
    auto planckian_xy = [](F32 t, F32& x, F32& y)
    {
        t = llclamp(t, 1667.f, 25000.f);
        const F64 t1 = 1.0 / t, t2 = t1 * t1, t3 = t2 * t1;
        F64 xc = t <= 4000.f
            ? -0.2661239e9 * t3 - 0.2343589e6 * t2 + 0.8776956e3 * t1 + 0.179910
            : -3.0258469e9 * t3 + 2.1070379e6 * t2 + 0.2226347e3 * t1 + 0.240390;
        F64 yc;
        if (t <= 2222.f)
        {
            yc = -1.1063814 * xc * xc * xc - 1.34811020 * xc * xc + 2.18555832 * xc - 0.20219683;
        }
        else if (t <= 4000.f)
        {
            yc = -0.9549476 * xc * xc * xc - 1.37418593 * xc * xc + 2.09137015 * xc - 0.16748867;
        }
        else
        {
            yc = 3.0817580 * xc * xc * xc - 5.87338670 * xc * xc + 3.75112997 * xc - 0.37001483;
        }
        x = (F32)xc;
        y = (F32)yc;
    };

    auto mul = [](const F32 a[9], const F32 b[9], F32 r[9])
    {
        for (S32 i = 0; i < 3; ++i)
        {
            for (S32 j = 0; j < 3; ++j)
            {
                r[i * 3 + j] = a[i * 3] * b[j] + a[i * 3 + 1] * b[3 + j] + a[i * 3 + 2] * b[6 + j];
            }
        }
    };
    auto apply = [](const F32 m[9], const F32 v[3], F32 r[3])
    {
        for (S32 i = 0; i < 3; ++i)
        {
            r[i] = m[i * 3] * v[0] + m[i * 3 + 1] * v[1] + m[i * 3 + 2] * v[2];
        }
    };

    static const F32 rgb_to_xyz[9] = { 0.4124564f, 0.3575761f, 0.1804375f,
                                       0.2126729f, 0.7151522f, 0.0721750f,
                                       0.0193339f, 0.1191920f, 0.9503041f };
    static const F32 xyz_to_rgb[9] = { 3.2404542f, -1.5371385f, -0.4985314f,
                                      -0.9692660f,  1.8760108f,  0.0415560f,
                                       0.0556434f, -0.2040259f,  1.0572252f };
    static const F32 xyz_to_lms[9] = { 0.7328f, 0.4296f, -0.1624f,
                                      -0.7036f, 1.6975f,  0.0061f,
                                       0.0030f, 0.0136f,  0.9834f };
    static const F32 lms_to_xyz[9] = { 1.0961238f, -0.2788690f, 0.1827452f,
                                       0.4543690f,  0.4735332f, 0.0720978f,
                                      -0.0096276f, -0.0056980f, 1.0153256f };

    // Both whites from the same fit, so 6500 K with no tint comes out as the identity
    F32 ref_x, ref_y, x, y;
    planckian_xy(6500.f, ref_x, ref_y);
    planckian_xy(kelvin, x, y);
    y += tint * 0.02f;

    const F32 ref_xyz[3] = { ref_x / ref_y, 1.f, (1.f - ref_x - ref_y) / ref_y };
    const F32 dst_xyz[3] = { x / y, 1.f, (1.f - x - y) / y };
    F32 ref_lms[3], dst_lms[3];
    apply(xyz_to_lms, ref_xyz, ref_lms);
    apply(xyz_to_lms, dst_xyz, dst_lms);

    const F32 adapt[9] = { dst_lms[0] / ref_lms[0], 0.f, 0.f,
                           0.f, dst_lms[1] / ref_lms[1], 0.f,
                           0.f, 0.f, dst_lms[2] / ref_lms[2] };

    F32 t0[9], t1[9], t2[9];
    mul(xyz_to_lms, rgb_to_xyz, t0);
    mul(adapt, t0, t1);
    mul(lms_to_xyz, t1, t2);
    mul(xyz_to_rgb, t2, out);

    // Keep white's luminance
    const F32 white[3] = { 1.f, 1.f, 1.f };
    F32 w[3];
    apply(out, white, w);
    const F32 luma = 0.2126f * w[0] + 0.7152f * w[1] + 0.0722f * w[2];
    if (luma > 0.f)
    {
        for (S32 i = 0; i < 9; ++i)
        {
            out[i] /= luma;
        }
    }
}

// A lookup table, either a .cube file (Resolve, Photoshop and most grading tools export these)
// or a PNG strip of size*size by size pixels, laid out as fsColorGrade expects: one slice per
// blue step left to right, red across each slice, green increasing down the image. A bare file
// name is looked for in the user settings "luts" folder.
void LLPipeline::loadColorGradeLUT(const std::string& name)
{
    mColorGradeLUTName = name;
    mColorGradeLUT = nullptr;
    mColorGradeLUTSize = 0;

    if (name.empty())
    {
        return;
    }

    std::string path = name;
    if (!LLFile::isfile(path))
    {
        path = gDirUtilp->getExpandedFilename(LL_PATH_USER_SETTINGS, "luts", name);
    }
    if (!LLFile::isfile(path))
    {
        LL_WARNS("ColorGrade") << "Lookup table not found: " << name << LL_ENDL;
        return;
    }

    LLPointer<LLImageRaw> strip;
    S32 size = 0;
    std::string ext = gDirUtilp->getExtension(path);
    LLStringUtil::toLower(ext);

    if (ext == "cube")
    {
        llifstream file(path.c_str());
        std::string line;
        S32 index = 0;
        while (file.good() && std::getline(file, line))
        {
            LLStringUtil::trim(line);
            if (line.empty() || line[0] == '#')
            {
                continue;
            }
            if (line.compare(0, 11, "LUT_3D_SIZE") == 0)
            {
                size = atoi(line.c_str() + 11);
                if (size < 2 || size > 64)
                {
                    LL_WARNS("ColorGrade") << "Unsupported lookup table size " << size << " in " << path << LL_ENDL;
                    return;
                }
                strip = new LLImageRaw(size * size, size, 3);
                continue;
            }
            if (!isdigit((U8)line[0]) && line[0] != '-' && line[0] != '.')
            {
                continue; // TITLE, DOMAIN_MIN, DOMAIN_MAX, LUT_1D_SIZE...
            }
            if (!strip || index >= size * size * size)
            {
                continue;
            }
            F32 r = 0.f, g = 0.f, b = 0.f;
            if (sscanf(line.c_str(), "%f %f %f", &r, &g, &b) != 3)
            {
                continue;
            }
            // Red varies fastest, then green, then blue
            const S32 ri = index % size;
            const S32 gi = (index / size) % size;
            const S32 bi = index / (size * size);
            U8* px = strip->getData() + ((gi * size * size) + bi * size + ri) * 3;
            px[0] = (U8)llclamp(ll_round(r * 255.f), 0, 255);
            px[1] = (U8)llclamp(ll_round(g * 255.f), 0, 255);
            px[2] = (U8)llclamp(ll_round(b * 255.f), 0, 255);
            ++index;
        }
        if (!strip || index != size * size * size)
        {
            LL_WARNS("ColorGrade") << "Incomplete or 1D lookup table in " << path << LL_ENDL;
            return;
        }
    }
    else if (ext == "png")
    {
        LLPointer<LLImagePNG> png = new LLImagePNG;
        LLPointer<LLImageRaw> raw = new LLImageRaw;
        if (!png->load(path) || !png->decode(raw, 0.f) || raw->getComponents() < 3)
        {
            LL_WARNS("ColorGrade") << "Could not read lookup table " << path << LL_ENDL;
            return;
        }
        size = raw->getHeight();
        if (size < 2 || size > 64 || raw->getWidth() != size * size)
        {
            LL_WARNS("ColorGrade") << "Lookup table " << path << " is not a size*size by size strip" << LL_ENDL;
            return;
        }
        // Decoded images are stored bottom row first, the strip has green 0 at the top
        strip = new LLImageRaw(size * size, size, 3);
        const S32 comps = raw->getComponents();
        for (S32 row = 0; row < size; ++row)
        {
            const U8* src = raw->getData() + (size - 1 - row) * size * size * comps;
            U8* dst = strip->getData() + row * size * size * 3;
            for (S32 x = 0; x < size * size; ++x)
            {
                dst[x * 3] = src[x * comps];
                dst[x * 3 + 1] = src[x * comps + 1];
                dst[x * 3 + 2] = src[x * comps + 2];
            }
        }
    }
    else
    {
        LL_WARNS("ColorGrade") << "Lookup tables must be .cube or .png: " << path << LL_ENDL;
        return;
    }

    // No mipmaps (the shader reads exact slices) and no compression (it would shift colours)
    mColorGradeLUT = new LLImageGL(strip, false, false);
    mColorGradeLUTSize = size;
    LL_INFOS("ColorGrade") << "Loaded " << size << "^3 lookup table " << path << LL_ENDL;
}

void LLPipeline::bindColorGrading(LLGLSLShader* shader)
{
    static LLCachedControl<bool> enabled(gSavedSettings, "FSColorGrade", false);
    static LLCachedControl<F32> temperature(gSavedSettings, "FSColorGradeTemperature", 6500.f);
    static LLCachedControl<F32> tint(gSavedSettings, "FSColorGradeTint", 0.f);
    static LLCachedControl<F32> lift(gSavedSettings, "FSColorGradeLift", 0.f);
    static LLCachedControl<F32> gamma(gSavedSettings, "FSColorGradeGamma", 1.f);
    static LLCachedControl<F32> gain(gSavedSettings, "FSColorGradeGain", 1.f);
    static LLCachedControl<F32> contrast(gSavedSettings, "FSColorGradeContrast", 1.f);
    static LLCachedControl<F32> saturation(gSavedSettings, "FSColorGradeSaturation", 1.f);
    static LLCachedControl<F32> vibrance(gSavedSettings, "FSColorGradeVibrance", 0.f);
    static LLCachedControl<LLColor4> shadow_tint(gSavedSettings, "FSColorGradeShadowTint", LLColor4::white);
    static LLCachedControl<LLColor4> highlight_tint(gSavedSettings, "FSColorGradeHighlightTint", LLColor4::white);
    static LLCachedControl<F32> split_balance(gSavedSettings, "FSColorGradeSplitBalance", 0.f);
    static LLCachedControl<std::string> lut_name(gSavedSettings, "FSColorGradeLUT", "");
    static LLCachedControl<F32> lut_strength(gSavedSettings, "FSColorGradeLUTStrength", 1.f);

    static LLStaticHashedString s_enabled("grade_enabled");
    static LLStaticHashedString s_white_balance("grade_white_balance");
    static LLStaticHashedString s_lift("grade_lift");
    static LLStaticHashedString s_gamma("grade_gamma");
    static LLStaticHashedString s_gain("grade_gain");
    static LLStaticHashedString s_contrast("grade_contrast");
    static LLStaticHashedString s_saturation("grade_saturation");
    static LLStaticHashedString s_vibrance("grade_vibrance");
    static LLStaticHashedString s_shadow_tint("grade_shadow_tint");
    static LLStaticHashedString s_highlight_tint("grade_highlight_tint");
    static LLStaticHashedString s_split_balance("grade_split_balance");
    static LLStaticHashedString s_lut_size("grade_lut_size");
    static LLStaticHashedString s_lut_strength("grade_lut_strength");

    shader->uniform1i(s_enabled, enabled ? 1 : 0);
    if (!enabled)
    {
        return;
    }

    // Cached: the matrix only changes with the two settings
    static F32 last_kelvin = -1.f;
    static F32 last_tint = -100.f;
    static F32 white_balance[9];
    if (last_kelvin != temperature || last_tint != tint)
    {
        last_kelvin = temperature;
        last_tint = tint;
        fs_white_balance_matrix(llclamp((F32)temperature, 1667.f, 25000.f), llclamp((F32)tint, -1.f, 1.f), white_balance);
    }
    // Row major above, GL wants it transposed. No by-name matrix setter, so set it directly.
    const GLint wb_location = shader->getUniformLocation(s_white_balance);
    if (wb_location >= 0)
    {
        glUniformMatrix3fv(wb_location, 1, GL_TRUE, white_balance);
    }

    shader->uniform1f(s_lift, (F32)lift);
    shader->uniform1f(s_gamma, llmax((F32)gamma, 0.01f));
    shader->uniform1f(s_gain, (F32)gain);
    shader->uniform1f(s_contrast, (F32)contrast);
    shader->uniform1f(s_saturation, (F32)saturation);
    shader->uniform1f(s_vibrance, (F32)vibrance);
    const LLColor4 shadow = shadow_tint;
    const LLColor4 highlight = highlight_tint;
    shader->uniform3f(s_shadow_tint, shadow.mV[VRED], shadow.mV[VGREEN], shadow.mV[VBLUE]);
    shader->uniform3f(s_highlight_tint, highlight.mV[VRED], highlight.mV[VGREEN], highlight.mV[VBLUE]);
    shader->uniform1f(s_split_balance, (F32)split_balance);

    if (lut_name() != mColorGradeLUTName)
    {
        loadColorGradeLUT(lut_name());
    }

    S32 channel = mColorGradeLUT.notNull() ? shader->enableTexture(LLShaderMgr::ALTERNATE_DIFFUSE_MAP) : -1;
    if (channel > -1)
    {
        gGL.getTexUnit(channel)->bind(mColorGradeLUT);
        gGL.getTexUnit(channel)->setTextureFilteringOption(LLTexUnit::TFO_BILINEAR);
        gGL.getTexUnit(channel)->setTextureAddressMode(LLTexUnit::TAM_CLAMP);
        shader->uniform1f(s_lut_size, (F32)mColorGradeLUTSize);
        shader->uniform1f(s_lut_strength, llclamp((F32)lut_strength, 0.f, 1.f));
    }
    else
    {
        shader->uniform1f(s_lut_size, 0.f);
    }
}

// Chromatic aberration, lens flare and film grain on the finished, anti-aliased image
bool LLPipeline::renderLensEffects(LLRenderTarget* src, LLRenderTarget* dst)
{
    static LLCachedControl<F32> ca_pixels(gSavedSettings, "FSRenderChromaticAberration", 0.f);
    static LLCachedControl<bool> ca_dof_only(gSavedSettings, "FSRenderChromaticAberrationDoFOnly", true);
    static LLCachedControl<F32> flare_strength(gSavedSettings, "FSRenderLensFlare", 0.f);
    static LLCachedControl<F32> grain_strength(gSavedSettings, "FSRenderFilmGrain", 0.f);
    static LLCachedControl<F32> grain_size(gSavedSettings, "FSRenderFilmGrainSize", 1.5f);

    if (gSnapshotNoPost || !gFSLensEffectsProgram.isComplete())
    {
        return false;
    }

    // With depth of field off there is no blur for the aberration to follow
    F32 ca = llmax((F32)ca_pixels, 0.f);
    const bool ca_dof = ca_dof_only;
    if (ca_dof && !mLensDoF.mActive)
    {
        ca = 0.f;
    }
    // Scale with the target, so snapshots larger than the window and dynamic resolution look the
    // same. The world view, not the window, is what the main target covers; a large snapshot sets
    // the world view to the image size, so it takes the screen height from before the snapshot.
    const F32 target_scale = (F32)dst->getHeight() / llmax(gViewerWindow->getFSScreenEquivalentHeightRaw(), 1.f);
    ca *= target_scale;

    F32 flare = llmax((F32)flare_strength, 0.f);
    const F32 grain = llclamp((F32)grain_strength, 0.f, 1.f);
    const bool flare_hq = flare > 0.f && FSLensFlare::enabled(); // <FS:Trish/> FSRenderLensFlareHQ

    // Where the sun or moon lands on screen
    LLVector3 sun_screen(0.f, 0.f, 0.f);
    LLColor3 flare_color(1.f, 1.f, 1.f);
    F32 flare_ghosts = 1.f;
    if (flare > 0.f)
    {
        LLEnvironment& environment = LLEnvironment::instance();
        const bool sun_up = environment.getIsSunUp();
        if (!sun_up && !environment.getIsMoonUp())
        {
            // <FS:Trish> FSRenderLensFlareHQ: the bright lights on screen still flare
            if (!flare_hq)
            {
                flare = 0.f;
            }
            // </FS:Trish>
        }
        else
        {
            const LLVector4& dir = sun_up ? mTransformedSunDir : mTransformedMoonDir;
            glm::vec4 clip = get_current_projection() * glm::vec4(dir.mV[VX], dir.mV[VY], dir.mV[VZ], 0.f);
            if (clip.w > 1e-4f)
            {
                sun_screen.set(clip.x / clip.w * 0.5f + 0.5f, clip.y / clip.w * 0.5f + 0.5f, 1.f);
            }
            // Only the colour: the strength is set below
            LLColor3 light = sun_up ? LLColor3(mSunDiffuse.mV) : LLColor3(mMoonDiffuse.mV);
            const F32 peak = llmax(light.mV[0], llmax(light.mV[1], light.mV[2]));
            flare_color = peak > 0.f ? light * (1.f / peak) : LLColor3::white;
            if (!sun_up)
            {
                // The moon is far dimmer than the sun, but the flare lands on the finished image,
                // where the night is exposed up: a fixed share of the sun's flare glared out of the
                // dark. Its own strength, scaled by how bright the sky sets the moon, and mostly
                // the glow around it: ghosts need a light far brighter than the moon.
                static LLCachedControl<F32> moon_flare(gSavedSettings, "FSRenderLensFlareMoon", 0.15f);
                LLSettingsSky::ptr_t psky = environment.getCurrentSky();
                const F32 moon_brightness = psky ? llclamp((F32)psky->getMoonBrightness(), 0.f, 1.f) : 1.f;
                // <FS:Trish> FSRenderLensFlareHQ: only the moon's own flare, not that of the lights on screen
                if (flare_hq)
                {
                    flare_color *= llclamp((F32)moon_flare, 0.f, 1.f) * moon_brightness;
                }
                else
                {
                    flare *= llclamp((F32)moon_flare, 0.f, 1.f) * moon_brightness;
                }
                // </FS:Trish>
                flare_ghosts = 0.15f;
            }
        }
    }

    if (ca <= 0.f && flare <= 0.f && grain <= 0.f)
    {
        return false;
    }

    LL_PROFILE_GPU_ZONE("lens effects");

    static LLStaticHashedString s_ca_pixels("ca_pixels");
    static LLStaticHashedString s_ca_dof("ca_dof");
    static LLStaticHashedString s_flare_strength("flare_strength");
    static LLStaticHashedString s_flare_color("flare_color");
    static LLStaticHashedString s_sun_screen("sun_screen");
    static LLStaticHashedString s_flare_ghosts("flare_ghosts");
    static LLStaticHashedString s_grain_strength("grain_strength");
    static LLStaticHashedString s_grain_size("grain_size");
    static LLStaticHashedString s_grain_seed("grain_seed");

    LLGLDepthTest depth(GL_FALSE, GL_FALSE);
    LLGLDisable blend(GL_BLEND);

    // FSRenderLensFlareHQ: the lights' places and strengths once for the frame, not in every pixel
    FSLensFlare::prepareLights(flare_hq && flare > 0.f, dst->getWidth(), dst->getHeight(), mExposureMap, mScreenTriangleVB);

    dst->bindTarget();
    LLGLSLShader& shader = gFSLensEffectsProgram;
    shader.bind();
    shader.bindTexture(LLShaderMgr::DEFERRED_DIFFUSE, src, false, LLTexUnit::TFO_BILINEAR);
    shader.bindTexture(LLShaderMgr::DEFERRED_DEPTH, &mRT->deferredScreen, true);
    shader.uniform2f(LLShaderMgr::DEFERRED_SCREEN_RES, (GLfloat)dst->getWidth(), (GLfloat)dst->getHeight());

    shader.uniform1f(s_ca_pixels, ca);
    shader.uniform1i(s_ca_dof, ca_dof ? 1 : 0);
    shader.uniform1f(LLShaderMgr::DOF_FOCAL_DISTANCE, mLensDoF.mFocalDistance);
    shader.uniform1f(LLShaderMgr::DOF_BLUR_CONSTANT, mLensDoF.mBlurConstant);
    shader.uniform1f(LLShaderMgr::DOF_TAN_PIXEL_ANGLE, mLensDoF.mTanPixelAngle);
    shader.uniform1f(LLShaderMgr::DOF_MAGNIFICATION, mLensDoF.mMagnification);
    shader.uniform1f(LLShaderMgr::DOF_MAX_COF, mLensDoF.mMaxCoF);

    shader.uniform1f(s_flare_strength, flare);
    shader.uniform3fv(s_flare_color, 1, flare_color.mV);
    shader.uniform3fv(s_sun_screen, 1, sun_screen.mV);
    shader.uniform1f(s_flare_ghosts, flare_ghosts);
    FSLensFlare::setupLensPass(shader, flare_hq && flare > 0.f, src); // <FS:Trish/> FSRenderLensFlareHQ

    shader.uniform1f(s_grain_strength, grain * 0.25f);
    // grain size is set in screen pixels, the shader works in target pixels
    shader.uniform1f(s_grain_size, llmax(llclamp((F32)grain_size, 1.f, 8.f) * target_scale, 0.25f));
    shader.uniform1f(s_grain_seed, (F32)(LLFrameTimer::getFrameCount() % 4096) * 0.6180339f);

    // FSRenderMergePostPasses: the vignette too, as renderVignette would draw it next (renderFinalize decides)
    static LLStaticHashedString s_vignette("vignette");
    static LLStaticHashedString s_vignette_quantize("vignette_quantize");
    if (sFSFoldVignette)
    {
        shader.uniform3fv(s_vignette, 1, RenderVignette.mV);
        shader.uniform2f(s_vignette_quantize, sFSVignetteQuantize[0], sFSVignetteQuantize[1]);
    }
    else
    {
        shader.uniform3f(s_vignette, 0.f, 0.f, 0.f);
    }

    fsDrawScreenTriangle(mScreenTriangleVB);
    shader.unbind();
    dst->flush();
    return true;
}
