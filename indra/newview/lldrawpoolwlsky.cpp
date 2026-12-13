/**
 * @file lldrawpoolwlsky.cpp
 * @brief LLDrawPoolWLSky class implementation
 *
 * $LicenseInfo:firstyear=2007&license=viewerlgpl$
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

#include "lldrawpoolwlsky.h"

#include "idvolumetricclouds.h" // <ID:VolumetricClouds/>

#include "llerror.h"
#include "llface.h"
#include "llimage.h"
#include "llrender.h"
#include "llenvironment.h"
#include "llglslshader.h"
#include "llgl.h"

#include "llviewerregion.h"
#include "llviewershadermgr.h"
#include "llviewercamera.h"
#include "pipeline.h"
#include "llsky.h"
#include "llvowlsky.h"
#include "llsettingsvo.h"
#include "llviewercontrol.h"
#include "llagent.h" // <FS:Trish/> FSRenderSeaHorizon
#include "idweather.h" // <ID:Weather/>
#include "idweatherrender.h" // <ID:Weather/>

extern bool gCubeSnapshot;

static LLStaticHashedString sCamPosLocal("camPosLocal");
static LLStaticHashedString sCustomAlpha("custom_alpha");

static LLGLSLShader* cloud_shader = NULL;
static LLGLSLShader* sky_shader   = NULL;
static LLGLSLShader* sun_shader   = NULL;
static LLGLSLShader* moon_shader  = NULL;

static float sStarTime;

// <FS:Trish> Moonlight for the sky's night touches: how bright the sky sets the moon, faded in
// over its first few degrees above the horizon. 0 while the sun is up or the moon is down.
static F32 fs_moonlight_share()
{
    LLEnvironment& environment = LLEnvironment::instance();
    LLSettingsSky::ptr_t psky = environment.getCurrentSky();
    if (!psky || environment.getIsSunUp() || !environment.getIsMoonUp())
    {
        return 0.f;
    }
    const F32 t = llclamp(environment.getMoonDirection().mV[VZ] / 0.08f, 0.f, 1.f);
    return llclamp((F32)psky->getMoonBrightness(), 0.f, 1.f) * t * t * (3.f - 2.f * t);
}
// </FS:Trish>

LLDrawPoolWLSky::LLDrawPoolWLSky(void) :
    LLDrawPool(POOL_WL_SKY)
{
}

LLDrawPoolWLSky::~LLDrawPoolWLSky()
{
}

LLViewerTexture *LLDrawPoolWLSky::getDebugTexture()
{
    return NULL;
}

void LLDrawPoolWLSky::beginDeferredPass(S32 pass)
{
    sky_shader = &gDeferredWLSkyProgram;
    cloud_shader = &gDeferredWLCloudProgram;

    sun_shader = &gDeferredWLSunProgram;

    moon_shader = &gDeferredWLMoonProgram;
}

void LLDrawPoolWLSky::endDeferredPass(S32 pass)
{
    sky_shader   = nullptr;
    cloud_shader = nullptr;
    sun_shader   = nullptr;
    moon_shader  = nullptr;

    // clear the depth buffer so haze shaders can use unwritten depth as a mask
    glClear(GL_DEPTH_BUFFER_BIT);
}

void LLDrawPoolWLSky::renderDome(const LLVector3& camPosLocal, F32 camHeightLocal, LLGLSLShader * shader) const
{
    llassert_always(NULL != shader);

    gGL.matrixMode(LLRender::MM_MODELVIEW);
    gGL.pushMatrix();

    //chop off translation
    if (LLPipeline::sReflectionRender && camPosLocal.mV[2] > 256.f)
    {
        gGL.translatef(camPosLocal.mV[0], camPosLocal.mV[1], 256.f-camPosLocal.mV[2]*0.5f);
    }
    else
    {
        gGL.translatef(camPosLocal.mV[0], camPosLocal.mV[1], camPosLocal.mV[2]);
    }


    // the windlight sky dome works most conveniently in a coordinate system
    // where Y is up, so permute our basis vectors accordingly.
    gGL.rotatef(120.f, 1.f / F_SQRT3, 1.f / F_SQRT3, 1.f / F_SQRT3);

    gGL.scalef(0.333f, 0.333f, 0.333f);

    gGL.translatef(0.f,-camHeightLocal, 0.f);

    // Draw WL Sky
    shader->uniform3f(sCamPosLocal, 0.f, camHeightLocal, 0.f);

    gSky.mVOWLSkyp->drawDome();

    gGL.matrixMode(LLRender::MM_MODELVIEW);
    gGL.popMatrix();
}

extern LLPointer<LLImageGL> gEXRImage;

static bool use_hdri_sky()
{
    static LLCachedControl<F32> hdri_split(gSavedSettings, "RenderHDRISplitScreen", 1.f);
    static LLCachedControl<bool> irradiance_only(gSavedSettings, "RenderHDRIIrradianceOnly", false);

    return gCubeSnapshot && (!irradiance_only || !gPipeline.mReflectionMapManager.isRadiancePass()) ? gEXRImage.notNull() : // always use HDRI for reflection probes when available
        gEXRImage.notNull() ? hdri_split > 0.f : // fallback to EEP sky when split screen is zero
        false; // no HDRI available, always use EEP sky

}

void LLDrawPoolWLSky::renderSkyHazeDeferred(const LLVector3& camPosLocal, F32 camHeightLocal) const
{
    if (!gSky.mVOSkyp)
    {
        return;
    }

    LLVector3 const & origin = LLViewerCamera::getInstance()->getOrigin();

    if (gPipeline.canUseWindLightShaders() && gPipeline.hasRenderType(LLPipeline::RENDER_TYPE_SKY))
    {
        if (use_hdri_sky())
        {
            sky_shader = &gEnvironmentMapProgram;
            sky_shader->bind();
            S32 idx = sky_shader->enableTexture(LLShaderMgr::ENVIRONMENT_MAP);
            if (idx > -1)
            {
                gGL.getTexUnit(idx)->bind(gEXRImage);
            }

            static LLCachedControl<F32> hdri_exposure(gSavedSettings, "RenderHDRIExposure", 0.0f);
            static LLCachedControl<F32> hdri_rotation(gSavedSettings, "RenderHDRIRotation", 0.f);
            static LLCachedControl<F32> hdri_split(gSavedSettings, "RenderHDRISplitScreen", 1.f);
            static LLStaticHashedString hdri_split_screen("hdri_split_screen");

            LLMatrix3 rot;
            rot.setRot(0.f, hdri_rotation*DEG_TO_RAD, 0.f);

            sky_shader->uniform1f(LLShaderMgr::SKY_HDR_SCALE, powf(2.f, hdri_exposure));
            sky_shader->uniformMatrix3fv(LLShaderMgr::DEFERRED_ENV_MAT, 1, GL_FALSE, (F32*) rot.mMatrix);
            sky_shader->uniform1f(hdri_split_screen, gCubeSnapshot ? 1.f : hdri_split);
        }
        else
        {
            sky_shader->bind();
        }

        LLGLSPipelineDepthTestSkyBox sky(true, true);

        sky_shader->uniform1i(LLShaderMgr::CUBE_SNAPSHOT, gCubeSnapshot ? 1 : 0);

        LLSettingsSky::ptr_t psky = LLEnvironment::instance().getCurrentSky();

        LLViewerTexture* rainbow_tex = gSky.mVOSkyp->getRainbowTex();
        LLViewerTexture* halo_tex  = gSky.mVOSkyp->getHaloTex();

        sky_shader->bindTexture(LLShaderMgr::RAINBOW_MAP, rainbow_tex);
        sky_shader->bindTexture(LLShaderMgr::HALO_MAP,  halo_tex);

        F32 moisture_level  = (float)psky->getSkyMoistureLevel();
        F32 droplet_radius  = (float)psky->getSkyDropletRadius();
        F32 ice_level       = (float)psky->getSkyIceLevel();

        // hobble halos and rainbows when there's no light source to generate them
        if (!psky->getIsSunUp() && !psky->getIsMoonUp())
        {
            moisture_level = 0.0f;
            ice_level      = 0.0f;
        }

        sky_shader->uniform1f(LLShaderMgr::MOISTURE_LEVEL, moisture_level);
        sky_shader->uniform1f(LLShaderMgr::DROPLET_RADIUS, droplet_radius);
        sky_shader->uniform1f(LLShaderMgr::ICE_LEVEL, ice_level);

        sky_shader->uniform1f(LLShaderMgr::SUN_MOON_GLOW_FACTOR, psky->getSunMoonGlowFactor());

        sky_shader->uniform1i(LLShaderMgr::SUN_UP_FACTOR, psky->getIsSunUp() ? 1 : 0);

        // <FS:Trish> The moon's aureole and corona
        static LLCachedControl<F32> moon_corona(gSavedSettings, "FSRenderMoonCorona", 0.f);
        static LLStaticHashedString s_moon_corona("fs_moon_corona");
        sky_shader->uniform1f(s_moon_corona, moon_corona > 0.f ? llmin((F32)moon_corona, 4.f) * fs_moonlight_share() : 0.f);
        // The twilight bands, from just before sunset to about nine degrees below the horizon
        static LLCachedControl<F32> twilight(gSavedSettings, "FSRenderTwilightBands", 0.f);
        static LLStaticHashedString s_twilight("fs_twilight");
        {
            LLEnvironment& environment = LLEnvironment::instance();
            const LLVector3 sun = environment.getSunDirection();
            const F32 set = llclamp((0.12f - sun.mV[VZ]) / 0.12f, 0.f, 1.f);          // 1 once the sun is down
            const F32 dark = llclamp((sun.mV[VZ] + 0.22f) / 0.1f, 0.f, 1.f);         // 0 once it's night
            const F32 strength = twilight > 0.f ? llmin((F32)twilight, 2.f) * set * set * (3.f - 2.f * set) * dark * dark * (3.f - 2.f * dark) : 0.f;
            // Agent space (z up) to the sky's (y up), as LLEnvironment::toLightNorm does it
            sky_shader->uniform4f(s_twilight, sun.mV[VY], sun.mV[VZ], sun.mV[VX], strength);
        }
        // The sea to the horizon: the water ends at the draw distance, and from a camera above it the
        // sky showed below the horizon between the water's edge and the horizon. Below the horizon the
        // sky is drawn as the distant sea looks instead, the sky mirrored in it. Not on mainland, where
        // land beyond the draw distance would turn into sea.
        static LLCachedControl<bool> sea_horizon(gSavedSettings, "FSRenderSeaHorizon", false);
        static LLStaticHashedString s_sea_horizon("fs_sea_horizon");
        {
            LLVector4 sea(0.f, 0.f, 0.f, 0.f);
            LLViewerRegion* region = gAgent.getRegion();
            LLEnvironment& environment = LLEnvironment::instance();
            LLSettingsWater::ptr_t pwater = environment.getCurrentWater();
            if (sea_horizon && region && pwater && region->getOwner() != GOVERNOR_LINDEN_ID &&
                origin.mV[VZ] > environment.getWaterHeight())
            {
                const LLColor3 fog = pwater->getWaterFogColor();
                sea.set(fog.mV[VRED], fog.mV[VGREEN], fog.mV[VBLUE], 1.f);
            }
            sky_shader->uniform4f(s_sea_horizon, sea.mV[VX], sea.mV[VY], sea.mV[VZ], sea.mV[VW]);
        }
        // </FS:Trish>
        // <ID:Weather>
        static LLStaticHashedString s_id_lightning("id_lightning");
        sky_shader->uniform4fv(s_id_lightning, 1, IDWeather::instance().lightningGlow().mV);
        static LLStaticHashedString s_id_aurora("id_aurora");
        F32 aurora = IDWeather::instance().auroraLook().mV[VX];
        LLRenderTarget* aurora_map = nullptr;
        if (aurora > 0.f && !(gCubeSnapshot && !gPipeline.mHeroProbeManager.isMirrorPass() && !gPipeline.mReflectionMapManager.isRadiancePass()))
        {
            aurora *= IDWeather::instance().auroraNight();
            aurora_map = aurora > 0.f ? IDWeatherRender::instance().auroraMap() : nullptr;
        }
        S32 aurora_channel = -1;
        if (aurora_map)
        {
            aurora_channel = sky_shader->bindTexture(LLShaderMgr::ID_AURORA_MAP, aurora_map, false, LLTexUnit::TFO_BILINEAR);
            if (aurora_channel > -1)
            {
                gGL.getTexUnit(aurora_channel)->setTextureAddressMode(LLTexUnit::TAM_CLAMP);
            }
        }
        if (aurora_channel < 0)
        {
            aurora = 0.f;
        }
        sky_shader->uniform4f(s_id_aurora, aurora, 0.f, 0.f, aurora > 0.f ? 1.f : 0.f);
        // </ID:Weather>

        /// Render the skydome
        renderDome(origin, camHeightLocal, sky_shader);

        // <ID:Weather>
        if (aurora_channel > -1)
        {
            sky_shader->unbindTexture(LLShaderMgr::ID_AURORA_MAP);
        }
        // </ID:Weather>

        sky_shader->unbind();
    }
}

void LLDrawPoolWLSky::renderStarsDeferred(const LLVector3& camPosLocal) const
{
    if (!gSky.mVOSkyp || use_hdri_sky())
    {
        return;
    }

    LLGLSPipelineBlendSkyBox gls_sky(true, false);

    gGL.setSceneBlendType(LLRender::BT_ADD_WITH_ALPHA);

    F32 star_alpha = LLEnvironment::instance().getCurrentSky()->getStarBrightness() / 500.0f;

    // If start_brightness is not set, exit
    if(star_alpha < 0.001f)
    {
        LL_DEBUGS("SKY") << "star_brightness below threshold." << LL_ENDL;
        return;
    }

    gDeferredStarProgram.bind();

    LLViewerTexture* tex_a = gSky.mVOSkyp->getBloomTex();
    LLViewerTexture* tex_b = gSky.mVOSkyp->getBloomTexNext();

    F32 blend_factor = (F32)LLEnvironment::instance().getCurrentSky()->getBlendFactor();

    // <FS:Trish> Bind the current and next star textures through the program's channels (starsF now reads
    // altDiffuseMap, and its channel isn't guaranteed to be unit 1); with one texture both get it
    //if (tex_a && (!tex_b || (tex_a == tex_b)))
    //{
    //    // Bind current and next sun textures
    //    gGL.getTexUnit(0)->bind(tex_a);
    //    gGL.getTexUnit(1)->unbind(LLTexUnit::TT_TEXTURE);
    //    blend_factor = 0;
    //}
    //else if (tex_b && !tex_a)
    //{
    //    gGL.getTexUnit(0)->bind(tex_b);
    //    gGL.getTexUnit(1)->unbind(LLTexUnit::TT_TEXTURE);
    //    blend_factor = 0;
    //}
    //else if (tex_b != tex_a)
    //{
    //    gGL.getTexUnit(0)->bind(tex_a);
    //    gGL.getTexUnit(1)->bind(tex_b);
    //}
    if (tex_a && (!tex_b || (tex_a == tex_b)))
    {
        gDeferredStarProgram.bindTexture(LLShaderMgr::DIFFUSE_MAP, tex_a);
        gDeferredStarProgram.bindTexture(LLShaderMgr::ALTERNATE_DIFFUSE_MAP, tex_a);
        blend_factor = 0;
    }
    else if (tex_b && !tex_a)
    {
        gDeferredStarProgram.bindTexture(LLShaderMgr::DIFFUSE_MAP, tex_b);
        gDeferredStarProgram.bindTexture(LLShaderMgr::ALTERNATE_DIFFUSE_MAP, tex_b);
        blend_factor = 0;
    }
    else if (tex_b != tex_a)
    {
        gDeferredStarProgram.bindTexture(LLShaderMgr::DIFFUSE_MAP, tex_a);
        gDeferredStarProgram.bindTexture(LLShaderMgr::ALTERNATE_DIFFUSE_MAP, tex_b);
    }
    // </FS:Trish>

    gGL.pushMatrix();
    gGL.translatef(camPosLocal.mV[0], camPosLocal.mV[1], camPosLocal.mV[2]);
    gGL.rotatef(gFrameTimeSeconds*0.01f, 0.f, 0.f, 1.f);
    gDeferredStarProgram.uniform1f(LLShaderMgr::BLEND_FACTOR, blend_factor);

    if (LLPipeline::sReflectionRender)
    {
        star_alpha = 1.0f;
    }
    gDeferredStarProgram.uniform1f(sCustomAlpha, star_alpha);

    // <FS:Trish> starsV.glsl only uses mod(time, 1.25). Session seconds as a float lose their fraction
    // after a day or so and the twinkle starts to stutter, then freezes; wrap in double first.
    //sStarTime = (F32)LLFrameTimer::getElapsedSeconds() * 0.5f;
    sStarTime = (F32)fmod(LLFrameTimer::getElapsedSeconds().value() * 0.5, 1.25);
    // </FS:Trish>

    gDeferredStarProgram.uniform1f(LLShaderMgr::WATER_TIME, sStarTime);

    // <FS:Trish> Stars dim toward the horizon and in bright moonlight. Not in reflections,
    // which show them at full brightness anyway.
    static LLCachedControl<bool> star_extinction(gSavedSettings, "FSRenderStarExtinction", false);
    static LLStaticHashedString s_star_params("fs_star_params");
    const bool extinction = star_extinction && !LLPipeline::sReflectionRender;
    gDeferredStarProgram.uniform2f(s_star_params, extinction ? 0.08f : 0.f, extinction ? 0.5f * fs_moonlight_share() : 0.f);
    // </FS:Trish>

    gSky.mVOWLSkyp->drawStars();

    // <FS:Trish> unbound through the channels they were bound to
    //gGL.getTexUnit(0)->unbind(LLTexUnit::TT_TEXTURE);
    //gGL.getTexUnit(1)->unbind(LLTexUnit::TT_TEXTURE);
    gDeferredStarProgram.unbindTexture(LLShaderMgr::DIFFUSE_MAP);
    gDeferredStarProgram.unbindTexture(LLShaderMgr::ALTERNATE_DIFFUSE_MAP);
    // </FS:Trish>

    gDeferredStarProgram.unbind();

    gGL.popMatrix();
}

void LLDrawPoolWLSky::renderSkyCloudsDeferred(const LLVector3& camPosLocal, F32 camHeightLocal, LLGLSLShader* cloudshader) const
{
    if (use_hdri_sky())
    {
        return;
    }

    if (gPipeline.canUseWindLightShaders() && gPipeline.hasRenderType(LLPipeline::RENDER_TYPE_CLOUDS) && gSky.mVOSkyp && gSky.mVOSkyp->getCloudNoiseTex())
    {
        LLSettingsSky::ptr_t psky = LLEnvironment::instance().getCurrentSky();

        LLGLSPipelineBlendSkyBox pipeline(true, true);

        cloudshader->bind();

        LLPointer<LLViewerTexture> cloud_noise      = gSky.mVOSkyp->getCloudNoiseTex();
        LLPointer<LLViewerTexture> cloud_noise_next = gSky.mVOSkyp->getCloudNoiseTexNext();

        gGL.getTexUnit(0)->unbind(LLTexUnit::TT_TEXTURE);
        gGL.getTexUnit(1)->unbind(LLTexUnit::TT_TEXTURE);

        F32 cloud_variance = psky ? (F32)psky->getCloudVariance() : 0.0f;
        F32 blend_factor   = psky ? (F32)psky->getBlendFactor() : 0.0f;

        if (psky->getCloudScrollRate().isExactlyZero())
        {
            blend_factor = 0.f;
        }

        // if we even have sun disc textures to work with...
        if (cloud_noise || cloud_noise_next)
        {
            if (cloud_noise && (!cloud_noise_next || (cloud_noise == cloud_noise_next)))
            {
                // Bind current and next sun textures
                cloudshader->bindTexture(LLShaderMgr::CLOUD_NOISE_MAP, cloud_noise, LLTexUnit::TT_TEXTURE);
                blend_factor = 0;
            }
            else if (cloud_noise_next && !cloud_noise)
            {
                cloudshader->bindTexture(LLShaderMgr::CLOUD_NOISE_MAP, cloud_noise_next, LLTexUnit::TT_TEXTURE);
                blend_factor = 0;
            }
            else if (cloud_noise_next != cloud_noise)
            {
                cloudshader->bindTexture(LLShaderMgr::CLOUD_NOISE_MAP, cloud_noise, LLTexUnit::TT_TEXTURE);
                cloudshader->bindTexture(LLShaderMgr::CLOUD_NOISE_MAP_NEXT, cloud_noise_next, LLTexUnit::TT_TEXTURE);
            }
        }

        cloudshader->uniform1f(LLShaderMgr::BLEND_FACTOR, blend_factor);
        cloudshader->uniform1f(LLShaderMgr::CLOUD_VARIANCE, cloud_variance);
        cloudshader->uniform1f(LLShaderMgr::SUN_MOON_GLOW_FACTOR, psky->getSunMoonGlowFactor());
        // <FS:Trish> Silver lining, with the moon's as bright as the sky sets it
        static LLCachedControl<F32> silver_lining(gSavedSettings, "FSRenderCloudSilverLining", 0.f);
        static LLStaticHashedString s_silver_lining("fs_silver_lining");
        F32 lining = llclamp((F32)silver_lining, 0.f, 4.f);
        if (!psky->getIsSunUp())
        {
            lining *= fs_moonlight_share();
        }
        cloudshader->uniform1f(s_silver_lining, lining);
        // </FS:Trish>

        /// Render the skydome
        renderDome(camPosLocal, camHeightLocal, cloudshader);

        cloudshader->unbind();

        gGL.getTexUnit(0)->unbind(LLTexUnit::TT_TEXTURE);
        gGL.getTexUnit(1)->unbind(LLTexUnit::TT_TEXTURE);
    }
}

void LLDrawPoolWLSky::renderHeavenlyBodies()
{
    if (!gSky.mVOSkyp || use_hdri_sky()) return;

    LLGLSPipelineBlendSkyBox gls_skybox(true, true); // SL-14113 we need moon to write to depth to clip stars behind

    LLVector3 const & origin = LLViewerCamera::getInstance()->getOrigin();
    gGL.pushMatrix();
    gGL.translatef(origin.mV[0], origin.mV[1], origin.mV[2]);

    LLFace * face = gSky.mVOSkyp->mFace[LLVOSky::FACE_SUN];

    F32 blend_factor = (F32)LLEnvironment::instance().getCurrentSky()->getBlendFactor();
    bool can_use_vertex_shaders = gPipeline.shadersLoaded();
    bool can_use_windlight_shaders = gPipeline.canUseWindLightShaders();


    if (gSky.mVOSkyp->getSun().getDraw() && face && face->getGeomCount())
    {
        LLPointer<LLViewerTexture> tex_a = face->getTexture(LLRender::DIFFUSE_MAP);
        LLPointer<LLViewerTexture> tex_b = face->getTexture(LLRender::ALTERNATE_DIFFUSE_MAP);

        gGL.getTexUnit(0)->unbind(LLTexUnit::TT_TEXTURE);
        gGL.getTexUnit(1)->unbind(LLTexUnit::TT_TEXTURE);

        // if we even have sun disc textures to work with...
        if (tex_a || tex_b)
        {
            // if and only if we have a texture defined, render the sun disc
            if (can_use_vertex_shaders && can_use_windlight_shaders)
            {
                sun_shader->bind();

                if (tex_a && (!tex_b || (tex_a == tex_b)))
                {
                    // Bind current and next sun textures
                    sun_shader->bindTexture(LLShaderMgr::DIFFUSE_MAP, tex_a, LLTexUnit::TT_TEXTURE);
                    blend_factor = 0;
                }
                else if (tex_b && !tex_a)
                {
                    sun_shader->bindTexture(LLShaderMgr::DIFFUSE_MAP, tex_b, LLTexUnit::TT_TEXTURE);
                    blend_factor = 0;
                }
                else if (tex_b != tex_a)
                {
                    sun_shader->bindTexture(LLShaderMgr::DIFFUSE_MAP, tex_a, LLTexUnit::TT_TEXTURE);
                    sun_shader->bindTexture(LLShaderMgr::ALTERNATE_DIFFUSE_MAP, tex_b, LLTexUnit::TT_TEXTURE);
                }

                LLColor4 color(gSky.mVOSkyp->getSun().getInterpColor());

                sun_shader->uniform4fv(LLShaderMgr::DIFFUSE_COLOR, 1, color.mV);
                sun_shader->uniform1f(LLShaderMgr::BLEND_FACTOR, blend_factor);
                // <FS:Trish> Limb darkening
                static LLCachedControl<bool> sun_detail(gSavedSettings, "FSRenderSunDiscDetail", false);
                static LLStaticHashedString s_sun_limb("fs_sun_limb");
                sun_shader->uniform1f(s_sun_limb, sun_detail ? 0.4f : 0.f);
                // </FS:Trish>

                face->renderIndexed();

                gGL.getTexUnit(0)->unbind(LLTexUnit::TT_TEXTURE);
                gGL.getTexUnit(1)->unbind(LLTexUnit::TT_TEXTURE);

                sun_shader->unbind();
            }
        }
    }

    face = gSky.mVOSkyp->mFace[LLVOSky::FACE_MOON];

    if (gSky.mVOSkyp->getMoon().getDraw() && face && face->getTexture(LLRender::DIFFUSE_MAP) && face->getGeomCount() && moon_shader)
    {
        LLViewerTexture* tex_a = face->getTexture(LLRender::DIFFUSE_MAP);
        LLViewerTexture* tex_b = face->getTexture(LLRender::ALTERNATE_DIFFUSE_MAP);

        LLColor4 color(gSky.mVOSkyp->getMoon().getInterpColor());

        if (can_use_vertex_shaders && can_use_windlight_shaders && (tex_a || tex_b))
        {
            moon_shader->bind();

            if (tex_a && (!tex_b || (tex_a == tex_b)))
            {
                // Bind current and next sun textures
                moon_shader->bindTexture(LLShaderMgr::DIFFUSE_MAP, tex_a, LLTexUnit::TT_TEXTURE);
                //blend_factor = 0;
            }
            else if (tex_b && !tex_a)
            {
                moon_shader->bindTexture(LLShaderMgr::DIFFUSE_MAP, tex_b, LLTexUnit::TT_TEXTURE);
                //blend_factor = 0;
            }
            else if (tex_b != tex_a)
            {
                moon_shader->bindTexture(LLShaderMgr::DIFFUSE_MAP, tex_a, LLTexUnit::TT_TEXTURE);
                //moon_shader->bindTexture(LLShaderMgr::ALTERNATE_DIFFUSE_MAP, tex_b, LLTexUnit::TT_TEXTURE);
            }

            LLSettingsSky::ptr_t psky = LLEnvironment::instance().getCurrentSky();

            F32 moon_brightness = (float)psky->getMoonBrightness();

            moon_shader->uniform1f(LLShaderMgr::MOON_BRIGHTNESS, moon_brightness);
            moon_shader->uniform3fv(LLShaderMgr::MOONLIGHT_COLOR, 1, gSky.mVOSkyp->getMoon().getColor().mV);
            moon_shader->uniform4fv(LLShaderMgr::DIFFUSE_COLOR, 1, color.mV);
            //moon_shader->uniform1f(LLShaderMgr::BLEND_FACTOR, blend_factor);
            moon_shader->uniform3fv(LLShaderMgr::DEFERRED_MOON_DIR, 1, psky->getMoonDirection().mV); // shader: moon_dir

            face->renderIndexed();

            gGL.getTexUnit(0)->unbind(LLTexUnit::TT_TEXTURE);
            gGL.getTexUnit(1)->unbind(LLTexUnit::TT_TEXTURE);

            moon_shader->unbind();
        }
    }

    gGL.popMatrix();
}

void LLDrawPoolWLSky::renderDeferred(S32 pass)
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_DRAWPOOL; //LL_RECORD_BLOCK_TIME(FTM_RENDER_WL_SKY);
    if (!gPipeline.hasRenderType(LLPipeline::RENDER_TYPE_SKY) || gSky.mVOSkyp.isNull())
    {
        return;
    }

    // TODO: remove gSky.mVOSkyp and fold sun/moon into LLVOWLSky
    gSky.mVOSkyp->updateGeometry(gSky.mVOSkyp->mDrawable);

    const F32 camHeightLocal = LLEnvironment::instance().getCamHeight();

    LLVector3 const & origin = LLViewerCamera::getInstance()->getOrigin();

    if (gPipeline.canUseWindLightShaders())
    {
        renderSkyHazeDeferred(origin, camHeightLocal);
        renderHeavenlyBodies();
        if (!gCubeSnapshot)
        {
            renderStarsDeferred(origin);
        }

        if ((!gCubeSnapshot || gPipeline.mReflectionMapManager.isRadiancePass()) // don't draw clouds in irradiance maps to avoid popping
            && !IDVolumetricClouds::instance().isActive()) // <ID:VolumetricClouds/>
        {
            renderSkyCloudsDeferred(origin, camHeightLocal, cloud_shader);
        }
    }
}



LLViewerTexture* LLDrawPoolWLSky::getTexture()
{
    return NULL;
}

void LLDrawPoolWLSky::resetDrawOrders()
{
}

//static
void LLDrawPoolWLSky::cleanupGL()
{
}

//static
void LLDrawPoolWLSky::restoreGL()
{
}
