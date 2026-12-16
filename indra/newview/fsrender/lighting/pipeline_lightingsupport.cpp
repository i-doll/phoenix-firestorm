/**
 * @file pipeline_lightingsupport.cpp
 * @brief Rendering pipeline: atmospherics, water haze, spot light setup and probes. Split from pipeline.cpp (2026-12-03, render-architecture), code moved unchanged.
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
#include "fsrender/core/fsframedata.h" // <FS:Trish/> FSRenderTAA, FSRenderFSR: the SSR jitter offset
#include "fsrender/post/fsfsr.h"
#include "fstaajitter.h"
#include "fsrender/gbuffer/fsvrs.h" // <FS:Trish/> FSRenderVRSLighting
#include "idvolumetricclouds.h" // <ID:VolumetricClouds/>

// ---- pipeline.cpp lines 15202-15897 (from LLPipeline::doAtmospherics) ----

void LLPipeline::doAtmospherics()
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_PIPELINE;

    if (sImpostorRender)
    { // do not attempt atmospherics on impostors
        return;
    }

    if (RenderDeferredAtmospheric)
    {
        // <FS:Trish> The haze draws with depth test and writes off, so it can read the scene depth in place
        // (mRT->deferredScreen shares mRT->screen's depth, as the soften and full screen light passes read it)
        // instead of a copy. The copy stays under opaque water: there this runs just before the water pass, and
        // the opaque water shader reads the depth this left in the water displacement target.
        const bool fs_copy_depth = sUnderWaterRender && !sRenderTransparentWater;
        if (fs_copy_depth)
        // </FS:Trish>
        {
            // copy depth buffer for use in haze shader (use water displacement map as temp storage)
            LLGLDepthTest depth(GL_TRUE, GL_TRUE, GL_ALWAYS);

            LLRenderTarget& src = gPipeline.mRT->screen;
            //LLRenderTarget& dst = gPipeline.mWaterDis;
            LLRenderTarget& dst = gPipeline.getWaterDisTarget(); // <FS:Trish/>

            src.flush();
            dst.copyContents(src, 0, 0, src.getWidth(), src.getHeight(), 0, 0, dst.getWidth(), dst.getHeight(),
                             GL_DEPTH_BUFFER_BIT, GL_NEAREST);
            mRT->screen.bindTarget();
        }

        // <FS:Trish> FSRenderVRSLighting: the lighting rates again, from the depth the forward pools have added to
        // since the deferred lighting (their silhouettes would otherwise get no edge check)
        FSVRS::prepareLighting();
        // </FS:Trish>

        LLGLEnable blend(GL_BLEND);
        gGL.blendFunc(LLRender::BF_ONE, LLRender::BF_SOURCE_ALPHA, LLRender::BF_ZERO, LLRender::BF_SOURCE_ALPHA);
        gGL.setColorMask(true, true);

        // apply haze
        LLGLSLShader& haze_shader = gHazeProgram;

        LL_PROFILE_GPU_ZONE("haze");
        //bindDeferredShader(haze_shader, nullptr, &mWaterDis);
        bindDeferredShader(haze_shader, nullptr, fs_copy_depth ? &getWaterDisTarget() : nullptr); // <FS:Trish/>

        LLEnvironment& environment = LLEnvironment::instance();
        haze_shader.uniform1i(LLShaderMgr::SUN_UP_FACTOR, environment.getIsSunUp() ? 1 : 0);
        haze_shader.uniform3fv(LLShaderMgr::LIGHTNORM, 1, environment.getClampedLightNorm().mV);

        haze_shader.uniform4fv(LLShaderMgr::WATER_WATERPLANE, 1, LLDrawPoolAlpha::sWaterPlane.mV);
        FSFogInterior::uploadUniforms(haze_shader); // <FS:Trish/> height fog kept out of the rooms around the main camera
        FSWindField::uploadHeightFogUniforms(haze_shader); // <FS:Trish/> height fog patches drifting with the wind (FSRenderWindEffects)
        FSAerialPerspective::uploadUniforms(haze_shader); // <FS:Trish/> FSRenderAerialPerspectiveLUT

        LLGLDepthTest depth(GL_FALSE);

        // full screen blit
        mScreenTriangleVB->setBuffer();
        // <FS:Trish> FSRenderVRSLighting: the haze is smooth in depth, the edge check keeps silhouettes per pixel
        //mScreenTriangleVB->drawArrays(LLRender::TRIANGLES, 0, 3);
        {
            FSVRSLightingScope fs_vrs(mRT->screen);
            mScreenTriangleVB->drawArrays(LLRender::TRIANGLES, 0, 3);
        }
        // </FS:Trish>

        unbindDeferredShader(haze_shader);

        IDVolumetricClouds::instance().onHazeApplied(); // <ID:VolumetricClouds/>

        gGL.setSceneBlendType(LLRender::BT_ALPHA);
    }
}

void LLPipeline::doWaterHaze()
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_PIPELINE;
    if (sImpostorRender)
    { // do not attempt water haze on impostors
        return;
    }

    if (RenderDeferredAtmospheric)
    {
        // <FS:Trish> The pre-alpha depth snapshot (fs_take_tag_depth: name tags, soft particles, the reactive mask)
        // took the same depth a moment ago: read that copy.
        // Only with transparent water, whose pass copies its own depth into the water target before reading
        // it; opaque water reads what this copy left there.
        LLRenderTarget* fs_haze_depth = &getWaterDisTarget();
        if (LLPipeline::sRenderTransparentWater &&
            sFSTagDepthHazeFrame == LLFrameTimer::getFrameCount() &&
            mFSTagDepth.isComplete() && mFSTagDepth.getWidth() == mRT->screen.getWidth() &&
            mFSTagDepth.getHeight() == mRT->screen.getHeight())
        {
            fs_haze_depth = &mFSTagDepth;
        }
        else
        // </FS:Trish>
        // copy depth buffer for use in haze shader (use water displacement map as temp storage)
        {
            LLGLDepthTest depth(GL_TRUE, GL_TRUE, GL_ALWAYS);

            LLRenderTarget& src = gPipeline.mRT->screen;
            //LLRenderTarget& dst = gPipeline.mWaterDis;
            LLRenderTarget& dst = gPipeline.getWaterDisTarget(); // <FS:Trish/>

            src.flush();
            dst.copyContents(src, 0, 0, src.getWidth(), src.getHeight(), 0, 0, dst.getWidth(), dst.getHeight(),
                    GL_DEPTH_BUFFER_BIT, GL_NEAREST);
            mRT->screen.bindTarget();
        }

        LLGLEnable blend(GL_BLEND);
        gGL.blendFunc(LLRender::BF_ONE, LLRender::BF_SOURCE_ALPHA, LLRender::BF_ZERO, LLRender::BF_SOURCE_ALPHA);

        gGL.setColorMask(true, true);

        // apply haze
        LLGLSLShader& haze_shader = gHazeWaterProgram;

        LL_PROFILE_GPU_ZONE("haze");
        //bindDeferredShader(haze_shader, nullptr, &mWaterDis);
        bindDeferredShader(haze_shader, nullptr, fs_haze_depth); // <FS:Trish/>

        haze_shader.uniform4fv(LLShaderMgr::WATER_WATERPLANE, 1, LLDrawPoolAlpha::sWaterPlane.mV);

        static LLStaticHashedString above_water_str("above_water");
        haze_shader.uniform1i(above_water_str, sUnderWaterRender ? -1 : 1);

        //haze_shader.bindTexture(LLShaderMgr::WATER_EXCLUSIONTEX, &mWaterExclusionMask);
        haze_shader.bindTexture(LLShaderMgr::WATER_EXCLUSIONTEX, &getWaterExclusionTarget()); // <FS:Trish/>

        if (LLPipeline::sUnderWaterRender)
        {
            LLGLDepthTest depth(GL_FALSE);

            // full screen blit
            mScreenTriangleVB->setBuffer();
            mScreenTriangleVB->drawArrays(LLRender::TRIANGLES, 0, 3);
        }
        else
        {
            //render water patches like LLDrawPoolWater does
            LLGLDepthTest depth(GL_TRUE, GL_FALSE);
            LLGLDisable   cull(GL_CULL_FACE);

            gGLLastMatrix = NULL;
            gGL.loadMatrix(gGLModelView);

            if (mWaterPool)
            {
                mWaterPool->pushFaceGeometry();
            }
        }

        unbindDeferredShader(haze_shader);


        gGL.setSceneBlendType(LLRender::BT_ALPHA);
    }
}

void LLPipeline::doWaterExclusionMask()
{
    // <FS:Trish> Sized to the pack being rendered
    //mWaterExclusionMask.bindTarget();
    //glClearColor(1, 1, 1, 1);
    //mWaterExclusionMask.clear();
    //mWaterExclusionPool->render();
    //
    //mWaterExclusionMask.flush();
    LLRenderTarget& exclusion_mask = getWaterExclusionTarget();
    exclusion_mask.bindTarget();
    glClearColor(1, 1, 1, 1);
    exclusion_mask.clear();
    mWaterExclusionPool->render();

    exclusion_mask.flush();
    // </FS:Trish>
    glClearColor(0, 0, 0, 0);
}

// <FS:Trish> FSSpotLightBatch::add repeats the projection maths below for the batched lights; keep the two in step
//void LLPipeline::setupSpotLight(LLGLSLShader& shader, LLDrawable* drawablep)
void LLPipeline::setupSpotLight(LLGLSLShader& shader, LLDrawable* drawablep, bool fs_rank)
// </FS:Trish>
{
    //construct frustum
    LLVOVolume* volume = drawablep->getVOVolume();
    LLVector3 params = volume->getSpotLightParams();

    F32 fov = params.mV[0];
    F32 focus = params.mV[1];

    LLVector3 pos = drawablep->getPositionAgent();
    LLQuaternion quat = volume->getRenderRotation();
    LLVector3 scale = volume->getScale();

    //get near clip plane
    LLVector3 at_axis(0,0,-scale.mV[2]*0.5f);
    at_axis *= quat;

    LLVector3 np = pos+at_axis;
    at_axis.normVec();

    //get origin that has given fov for plane np, at_axis, and given scale
    F32 dist = (scale.mV[1]*0.5f)/tanf(fov*0.5f);

    LLVector3 origin = np - at_axis*dist;

    //matrix from volume space to agent space
    LLMatrix4 light_mat(quat, LLVector4(origin,1.f));

    glm::mat4 light_to_agent(glm::make_mat4((F32*) light_mat.mMatrix));
    glm::mat4 light_to_screen = get_current_modelview() * light_to_agent;

    glm::mat4 screen_to_light = glm::inverse(light_to_screen);

    F32 s = volume->getLightRadius()*1.5f;
    F32 near_clip = dist;
    F32 width = scale.mV[VX];
    F32 height = scale.mV[VY];
    F32 far_clip = s+dist-scale.mV[VZ];

    F32 fovy = fov; // radians
    F32 aspect = width/height;

    glm::mat4 trans(0.5f, 0.0f, 0.0f, 0.0f,
                        0.0f, 0.5f, 0.0f, 0.0f,
                        0.0f, 0.0f, 0.5f, 0.0f,
                        0.5f, 0.5f, 0.5f, 1.0f);

    glm::vec3 p1(0, 0, -(near_clip+0.01f));
    glm::vec3 p2(0, 0, -(near_clip+1.f));

    glm::vec3 screen_origin(0, 0, 0);

    p1 = mul_mat4_vec3(light_to_screen, p1);
    p2 = mul_mat4_vec3(light_to_screen, p2);
    screen_origin = mul_mat4_vec3(light_to_screen, screen_origin);

    glm::vec3 n = p2-p1;
    n = glm::normalize(n);

    F32 proj_range = far_clip - near_clip;
    glm::mat4 light_proj = glm::perspective(fovy, aspect, near_clip, far_clip);
    screen_to_light = trans * light_proj * screen_to_light;
    shader.uniformMatrix4fv(LLShaderMgr::PROJECTOR_MATRIX, 1, false, glm::value_ptr(screen_to_light));
    shader.uniform1f(LLShaderMgr::PROJECTOR_NEAR, near_clip);
    shader.uniform3fv(LLShaderMgr::PROJECTOR_P, 1, glm::value_ptr(p1));
    shader.uniform3fv(LLShaderMgr::PROJECTOR_N, 1, glm::value_ptr(n));
    shader.uniform3fv(LLShaderMgr::PROJECTOR_ORIGIN, 1, glm::value_ptr(screen_origin));
    shader.uniform1f(LLShaderMgr::PROJECTOR_RANGE, proj_range);
    shader.uniform1f(LLShaderMgr::PROJECTOR_AMBIANCE, params.mV[2]);
    S32 s_idx = -1;

    // <FS:Trish> Up to six projector shadows. Slots past the first two bind their own map, or
    // light unshadowed when it can't be bound.
    //for (U32 i = 0; i < 2; i++)
    const U32 fs_spot_count = fsSpotShadowCount();
    for (U32 i = 0; i < fs_spot_count; i++)
    // </FS:Trish>
    {
        if (mShadowSpotLight[i] == drawablep)
        {
            s_idx = i;
        }
    }

    // <FS:Trish>
    if (s_idx >= 2 && !fsBindExtraSpotShadow(shader, (U32)s_idx))
    {
        s_idx = -1;
    }
    fsBindSpotColoredShadow(shader, s_idx); // coloured projector shadows
    // </FS:Trish>

    shader.uniform1i(LLShaderMgr::PROJECTOR_SHADOW_INDEX, s_idx);

    if (s_idx >= 0)
    {
        shader.uniform1f(LLShaderMgr::PROJECTOR_SHADOW_FADE, 1.f-mSpotLightFade[s_idx]);
    }
    else
    {
        shader.uniform1f(LLShaderMgr::PROJECTOR_SHADOW_FADE, 1.f);
    }

    // <FS:Trish> The ranking is in fsRankSpotShadowCandidate, shared with the batched spotlights
    // (FSPerfBatchedSpotLights), which rank every light before the stock loops run
    //// make sure we're not already targeting the same spot light with both shadow maps
    //llassert(mTargetShadowSpotLight[0] != mTargetShadowSpotLight[1] || mTargetShadowSpotLight[0].isNull());
    //
    //if (!gCubeSnapshot)
    //{
    //    LLDrawable* potential = drawablep;
    //    //determine if this light is higher priority than one of the existing spot shadows
    //    F32 m_pri = volume->getSpotLightPriority();
    //    ...
    //}
    //
    //// make sure we didn't end up targeting the same spot light with both shadow maps
    //llassert(mTargetShadowSpotLight[0] != mTargetShadowSpotLight[1] || mTargetShadowSpotLight[0].isNull());
    if (fs_rank)
    {
        fsRankSpotShadowCandidate(drawablep);
    }
    // </FS:Trish>

    LLViewerTexture* img = volume->getLightTexture();

    if (img == NULL)
    {
        img = LLViewerFetchedTexture::sWhiteImagep;
    }

    S32 channel = shader.enableTexture(LLShaderMgr::DEFERRED_PROJECTION);

    if (channel > -1)
    {
        if (img)
        {
            gGL.getTexUnit(channel)->bind(img);

            F32 lod_range = logf((F32)img->getWidth())/logf(2.f);

            shader.uniform1f(LLShaderMgr::PROJECTOR_FOCUS, focus);
            shader.uniform1f(LLShaderMgr::PROJECTOR_LOD, lod_range);
            shader.uniform1f(LLShaderMgr::PROJECTOR_AMBIENT_LOD, llclamp((proj_range-focus)/proj_range*lod_range, 0.f, 1.f));
        }
    }

}

// <FS:Trish> setupSpotLight's shadow slot ranking, moved out unchanged: a light drawn by
// FSSpotLightBatch skips setupSpotLight but must still compete for next frame's shadow slots
// (mTargetShadowSpotLight), or a batched light could never become a shadowed one.
void LLPipeline::fsRankSpotShadowCandidate(LLDrawable* drawablep)
{
    // make sure we're not already targeting the same spot light with both shadow maps
    llassert(mTargetShadowSpotLight[0] != mTargetShadowSpotLight[1] || mTargetShadowSpotLight[0].isNull());

    if (!gCubeSnapshot)
    {
        LLVOVolume* volume = drawablep->getVOVolume();
        const U32 fs_spot_count = fsSpotShadowCount();

        LLDrawable* potential = drawablep;
        //determine if this light is higher priority than one of the existing spot shadows
        F32 m_pri = volume->getSpotLightPriority();
        // Worn lights rank below in-world ones, or a light rig near the camera takes every
        // shadow slot from the scene. From the i-doll fork, by Amalthea Skydancer.
        bool m_worn = volume->getRootEdit()->isAttachment();

        for (U32 i = 0; i < fs_spot_count; i++)
        {
            F32 pri = 0.f;
            bool worn = true; // an empty slot loses to any light

            if (mTargetShadowSpotLight[i].notNull())
            {
                LLVOVolume* target = mTargetShadowSpotLight[i]->getVOVolume();
                pri = target->getSpotLightPriority();
                worn = target->getRootEdit()->isAttachment();
            }

            if ((!m_worn && worn) || (m_worn == worn && m_pri > pri))
            {
                LLDrawable* temp = mTargetShadowSpotLight[i];
                mTargetShadowSpotLight[i] = potential;
                potential = temp;
                m_pri = pri;
                m_worn = worn;
            }
        }
    }

    // make sure we didn't end up targeting the same spot light with both shadow maps
    llassert(mTargetShadowSpotLight[0] != mTargetShadowSpotLight[1] || mTargetShadowSpotLight[0].isNull());
}

// Whether the light holds a shadow slot this frame. Only such lights can get a shadow index
// other than -1 in setupSpotLight, so every other light is drawn unshadowed.
bool LLPipeline::fsHasSpotShadowSlot(const LLDrawable* drawablep) const
{
    const U32 count = fsSpotShadowCount();
    for (U32 i = 0; i < count; i++)
    {
        if (mShadowSpotLight[i].get() == drawablep)
        {
            return true;
        }
    }
    return false;
}
// </FS:Trish>

void LLPipeline::unbindDeferredShader(LLGLSLShader &shader)
{
    LLRenderTarget* deferred_target       = &mRT->deferredScreen;
    // <FS:Trish> Light map has its own 8 bit target
    //LLRenderTarget* deferred_light_target = &mRT->deferredLight;
    LLRenderTarget* deferred_light_target = &mRT->lightMap;
    // </FS:Trish>

    stop_glerror();
    shader.disableTexture(LLShaderMgr::NORMAL_MAP, deferred_target->getUsage());
    shader.disableTexture(LLShaderMgr::DEFERRED_DIFFUSE, deferred_target->getUsage());
    shader.disableTexture(LLShaderMgr::DEFERRED_SPECULAR, deferred_target->getUsage());
    shader.disableTexture(LLShaderMgr::DEFERRED_EMISSIVE, deferred_target->getUsage());
    shader.disableTexture(LLShaderMgr::DEFERRED_BRDF_LUT);
    //shader.disableTexture(LLShaderMgr::DEFERRED_DEPTH, deferred_depth_target->getUsage());
    shader.disableTexture(LLShaderMgr::DEFERRED_DEPTH, deferred_target->getUsage());
    shader.disableTexture(LLShaderMgr::DEFERRED_LIGHT, deferred_light_target->getUsage());
    shader.disableTexture(LLShaderMgr::DIFFUSE_MAP);
    shader.disableTexture(LLShaderMgr::DEFERRED_BLOOM);

    for (U32 i = 0; i < 4; i++)
    {
        if (shader.disableTexture(LLShaderMgr::DEFERRED_SHADOW0+i) > -1)
        {
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_COMPARE_MODE, GL_NONE);
        }
    }

    for (U32 i = 4; i < 6; i++)
    {
        if (shader.disableTexture(LLShaderMgr::DEFERRED_SHADOW0+i) > -1)
        {
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_COMPARE_MODE, GL_NONE);
        }
    }

    shader.disableTexture(LLShaderMgr::DEFERRED_NOISE);

    if (!LLPipeline::sReflectionProbesEnabled)
    {
        S32 channel = shader.disableTexture(LLShaderMgr::ENVIRONMENT_MAP, LLTexUnit::TT_CUBE_MAP);
        if (channel > -1)
        {
            LLCubeMap* cube_map = gSky.mVOSkyp ? gSky.mVOSkyp->getCubeMap() : NULL;
            if (cube_map)
            {
                cube_map->disable();
            }
        }
    }

    unbindReflectionProbes(shader);

    // <ID:VolumetricClouds>
    shader.disableTexture(LLShaderMgr::ID_CLOUD_SHADOW);
    shader.disableTexture(LLShaderMgr::ID_CLOUD_SCENE);
    shader.disableTexture(LLShaderMgr::ID_CLOUD_DEPTH);
    // Only bound while a fog layer is present; otherwise the unit may hold another pass's 2D texture.
    const S32 froxel_channel = shader.getTextureChannel(LLShaderMgr::ID_CLOUD_FROXEL);
    if (froxel_channel > -1 && gGL.getTexUnit(froxel_channel)->getCurrType() == LLTexUnit::TT_TEXTURE_3D)
    {
        shader.disableTexture(LLShaderMgr::ID_CLOUD_FROXEL, LLTexUnit::TT_TEXTURE_3D);
    }
    // </ID:VolumetricClouds>

    gGL.getTexUnit(0)->unbind(LLTexUnit::TT_TEXTURE);
    gGL.getTexUnit(0)->activate();
    shader.unbind();
}

void LLPipeline::setEnvMat(LLGLSLShader& shader)
{
    F32* m = gGLModelView;

    F32 mat[] = { m[0], m[1], m[2],
                    m[4], m[5], m[6],
                    m[8], m[9], m[10] };

    shader.uniformMatrix3fv(LLShaderMgr::DEFERRED_ENV_MAT, 1, true, mat);
}

void LLPipeline::bindReflectionProbes(LLGLSLShader& shader)
{
    if (!sReflectionProbesEnabled)
    {
        return;
    }

    S32 channel = shader.enableTexture(LLShaderMgr::REFLECTION_PROBES, LLTexUnit::TT_CUBE_MAP_ARRAY);
    bool bound = false;
    if (channel > -1 && mReflectionMapManager.mTexture.notNull())
    {
        mReflectionMapManager.mTexture->bind(channel);
        bound = true;
    }

    channel = shader.enableTexture(LLShaderMgr::SH_COEFFS, LLTexUnit::TT_TEXTURE);
    if (channel > -1 && mReflectionMapManager.mSHCoeffs.isComplete())
    {
        mReflectionMapManager.mSHCoeffs.bindTexture(0, channel, LLTexUnit::TFO_POINT);
        bound = true;
    }

    if (RenderMirrors)
    {
        channel = shader.enableTexture(LLShaderMgr::HERO_PROBE, LLTexUnit::TT_CUBE_MAP_ARRAY);
        if (channel > -1 && mHeroProbeManager.mTexture.notNull())
        {
            mHeroProbeManager.mTexture->bind(channel);
            bound = true;
        }
        FSMirrorPlanar::bind(shader, !mFSPassUniformsSet); // <FS:Trish/> FSRenderMirrorPlanar
    }


    // <FS:Trish> The probe uniform buffer and the environment matrix hold for the whole pass
    //if (bound)
    if (bound && !mFSPassUniformsSet)
    // </FS:Trish>
    {
        mReflectionMapManager.setUniforms();

        setEnvMat(shader);
    }

    // <FS:Trish> GCP: the shaders that trace (the SSR passes, and the alpha shaders of the
    // post-deferred pass) get the previous frame's scene map, its Hi-Z depth and the trace settings;
    // the others read the SSR buffer in its place, by roughness through its mips.
    //// reflection probe shaders generally sample the scene map as well for SSR
    //channel = shader.enableTexture(LLShaderMgr::SCENE_MAP);
    //if (channel > -1)
    //{
    //    gGL.getTexUnit(channel)->bind(&mSceneMap);
    //}
    //
    //shader.uniform1f(LLShaderMgr::DEFERRED_SSR_ITR_COUNT, (GLfloat)RenderScreenSpaceReflectionIterations);
    //shader.uniform1f(LLShaderMgr::DEFERRED_SSR_DIST_BIAS, RenderScreenSpaceReflectionDistanceBias);
    //shader.uniform1f(LLShaderMgr::DEFERRED_SSR_RAY_STEP, RenderScreenSpaceReflectionRayStep);
    //shader.uniform1f(LLShaderMgr::DEFERRED_SSR_GLOSSY_SAMPLES, (GLfloat)RenderScreenSpaceReflectionGlossySamples);
    //shader.uniform1f(LLShaderMgr::DEFERRED_SSR_REJECT_BIAS, RenderScreenSpaceReflectionDepthRejectBias);
    //mPoissonOffset++;
    //
    //if (mPoissonOffset > 128 - RenderScreenSpaceReflectionGlossySamples)
    //    mPoissonOffset = 0;
    //
    //shader.uniform1f(LLShaderMgr::DEFERRED_SSR_NOISE_SINE, (GLfloat)mPoissonOffset);
    //shader.uniform1f(LLShaderMgr::DEFERRED_SSR_ADAPTIVE_STEP_MULT, RenderScreenSpaceReflectionAdaptiveStepMultiplier);
    //
    //channel = shader.enableTexture(LLShaderMgr::SCENE_DEPTH);
    //if (channel > -1)
    //{
    //    gGL.getTexUnit(channel)->bind(&mSceneMap, true);
    //}
    // Determine if this shader is performing the SSR trace (needs previous
    // frame scene map + trace uniforms) or reading pre-computed SSR results
    // from the SSR buffer.  Forward alpha shaders also need trace bindings
    // so transparent surfaces can trace their own SSR inline rather than
    // reading incorrect opaque-surface SSR from the pre-computed buffer.
    const bool inSSRTracePass = RenderScreenSpaceReflections &&
                                ((&shader == &gScreenSpaceReflTraceProgram)
                              || (&shader == &gSSRAlphaProgram)
                              || (&shader == &gSkinnedSSRAlphaProgram)
                              || (&shader == &gSSRWaterProgram)
                              || (mInForwardAlphaPass && &shader != &gWaterProgram));

    channel = shader.enableTexture(LLShaderMgr::SCENE_MAP);
    if (channel > -1)
    {
        // Screen-space indirect light (fsIndirectHalfF.glsl) reads the lit scene itself
        const bool fs_reads_scene = (&shader == &gFSIndirectHalfProgram);
        // <FS:Trish> A program that reads the SSR buffer, which isn't there this frame (it failed to allocate): the
        // scene map bound below in its place is no reflection, and the program is told so (reflectionProbeF.glsl)
        static LLStaticHashedString s_ssr_none("fs_ssr_none");
        shader.uniform1i(s_ssr_none, (RenderScreenSpaceReflections && !inSSRTracePass && !fs_reads_scene && !gCubeSnapshot &&
                                      !mSSRBuffer.isComplete()) ? 1 : 0);
        // </FS:Trish>
        if (RenderScreenSpaceReflections && !inSSRTracePass && !fs_reads_scene && mSSRBuffer.isComplete() && !gCubeSnapshot)
        {
            // Lighting pass: bind pre-computed SSR buffer with trilinear for mip sampling
            // (bind activates the unit, so the parameter reaches this texture)
            gGL.getTexUnit(channel)->bind(&mSSRBuffer);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);

            // Pass mip scale for roughness -> mip level mapping
            static LLStaticHashedString sSsrMipScale("ssrMipScale");
            shader.uniform1f(sSsrMipScale, (float)(mSSRBuffer.getMipLevels() - 1));
        }
        else
        {
            // Trace pass: the previous frame's lit scene for ray marching. Fallback / cube
            // snapshot: probes should not see the main camera's SSR buffer.
            gGL.getTexUnit(channel)->bind(&mSceneMap);
        }
    }

    if (inSSRTracePass)
    {
        // The settings hold for the whole pass: once per program (mFSPassUniformsSet)
        if (!mFSPassUniformsSet)
        {
            // Set all SSR trace uniforms (only needed for trace shaders)
            static LLCachedControl<S32> traceIterations(gSavedSettings, "RenderScreenSpaceReflectionIterations", 48);
            static LLCachedControl<F32> traceMaxThickness(gSavedSettings, "RenderScreenSpaceReflectionMaxThickness", 1.f);
            static LLCachedControl<F32> traceDepthBias(gSavedSettings, "RenderScreenSpaceReflectionDepthBias", 0.f);
            static LLCachedControl<F32> traceMaxDepth(gSavedSettings, "RenderScreenSpaceReflectionMaxDepth", 256.f);
            static LLCachedControl<F32> traceMaxRoughness(gSavedSettings, "RenderScreenSpaceReflectionMaxRoughness", 1.f);

            //shader.uniform1i(LLShaderMgr::DEFERRED_SSR_ITR_COUNT, traceIterations); // <FS:Trish/> FSRenderFrameBudget
            shader.uniform1i(LLShaderMgr::DEFERRED_SSR_ITR_COUNT, FSFrameBudget::apply(FSBudgetKnob::SSRIterations, traceIterations, 16));
            shader.uniform1f(LLShaderMgr::DEFERRED_SSR_MAX_THICKNESS, traceMaxThickness);
            shader.uniform1f(LLShaderMgr::DEFERRED_SSR_DEPTH_BIAS, traceDepthBias);
            //shader.uniform1f(LLShaderMgr::DEFERRED_SSR_GLOSSY_SAMPLES, (GLfloat)RenderScreenSpaceReflectionGlossySamples); // <FS:Trish/> FSRenderFrameBudget
            shader.uniform1f(LLShaderMgr::DEFERRED_SSR_GLOSSY_SAMPLES, (GLfloat)FSFrameBudget::apply(FSBudgetKnob::SSRGlossySamples, RenderScreenSpaceReflectionGlossySamples, 1));

            // <FS:Trish> GCP hit tests: the surface thickness as a fraction of the view depth (capped by the
            // thickness above, in metres), and the magnification at which hits start to fade
            static LLCachedControl<F32> traceThicknessFraction(gSavedSettings, "FSRenderSSRThicknessFraction", 0.02f);
            static LLCachedControl<F32> traceMaxStretch(gSavedSettings, "RenderScreenSpaceReflectionMaxStretch", 2.f);
            static LLStaticHashedString sThicknessFraction("thicknessFraction");
            static LLStaticHashedString sMaxStretch("maxStretch");
            shader.uniform1f(sThicknessFraction, traceThicknessFraction);
            shader.uniform1f(sMaxStretch, traceMaxStretch);
            // </FS:Trish>

            // The care package advances this seed at every bind of the SSR trace programs, a new
            // glossy ray pattern every frame for its temporal anti-aliasing to average out. This
            // viewer's reflections are not accumulated over frames: a pattern that changes every
            // frame only crawls, so it stays still (mPoissonOffset stays 0).
            //bool isSSRTraceProgram = (&shader == &gScreenSpaceReflTraceProgram)
            //                      || (&shader == &gSSRAlphaProgram)
            //                      || (&shader == &gSkinnedSSRAlphaProgram)
            //                      || (&shader == &gSSRWaterProgram);
            //if (isSSRTraceProgram)
            //{
            //    mPoissonOffset++;
            //    if (mPoissonOffset > 128 - RenderScreenSpaceReflectionGlossySamples)
            //        mPoissonOffset = 0;
            //}

            shader.uniform1f(LLShaderMgr::DEFERRED_SSR_NOISE_SINE, (GLfloat)mPoissonOffset);
            shader.uniform1f(LLShaderMgr::DEFERRED_SSR_MAX_Z, traceMaxDepth());
            shader.uniform1f(LLShaderMgr::DEFERRED_SSR_MAX_ROUGHNESS, traceMaxRoughness());

            // The care package corrects here for its SMAA T2x jitter between the scene map's frame
            // and this one.
            // <FS:Trish> FSRenderTAA, FSRenderFSR: the trace projects with this frame's jittered projection while
            // the scene map was drawn last frame, with last frame's jitter. Off by the difference, a reflection moved by a new
            // sub-pixel amount every frame, which a grazing angle stretches into visible dancing.
            //static LLStaticHashedString sSSRJitterOffset("ssrJitterOffset");
            //shader.uniform2f(sSSRJitterOffset, 0.f, 0.f);
            static LLStaticHashedString sSSRJitterOffset("ssrJitterOffset");
            F32 fs_jitter_u = 0.f;
            F32 fs_jitter_v = 0.f;
            const FSFrameData& fs_frame = FSFrameData::get();
            if (FSTAAJitter::active())
            {
                fs_jitter_u -= fs_frame.mJitterX * 0.5f;    // NDC to texture coordinates
                fs_jitter_v -= fs_frame.mJitterY * 0.5f;
            }
            // the scene map is staged before the resolve (fsStageScreenSpaceReflections): last frame's jitter under TAA
            // and FSR alike (0 when last frame had none)
            fs_jitter_u += fs_frame.mPrevJitterX * 0.5f;
            fs_jitter_v += fs_frame.mPrevJitterY * 0.5f;
            shader.uniform2f(sSSRJitterOffset, fs_jitter_u, fs_jitter_v);
            // Last frame's projection for the trace through the scene map (screenSpaceReflUtil.glsl), in the form
            // projection_matrix takes: this frame's jitter and depth convention, which the offset above corrects
            static LLStaticHashedString s_prev_proj("fs_ssr_prev_proj");
            static LLStaticHashedString s_prev_inv_proj("fs_ssr_prev_inv_proj");
            const glm::mat4 fs_cur_proj = get_current_projection();
            const glm::mat4 fs_prev_plain = fs_frame.mActive && fs_frame.mHasPrevCamera ? fs_frame.mPrevCamera.mProj : fs_cur_proj;
            // the matrix projection_matrix comes from (gGL's, jittered under TAA or FSR) with this frame's plain
            // projection swapped for last frame's: jitter and depth convention are applied on the left
            const glm::mat4 fs_prev_proj = FSReverseZ::rasterProjection(gGL.getProjectionMatrix() * glm::inverse(fs_cur_proj) * fs_prev_plain);
            shader.uniformMatrix4fv(s_prev_proj, 1, GL_FALSE, glm::value_ptr(fs_prev_proj));
            shader.uniformMatrix4fv(s_prev_inv_proj, 1, GL_FALSE, glm::value_ptr(glm::inverse(fs_prev_proj)));
            // </FS:Trish>

            static LLStaticHashedString sHiZMipCount("hizMipCount");
            shader.uniform1i(sHiZMipCount, (GLint)mSceneMap.getMipLevels());

            // <FS:Trish> Rays that pass behind an avatar and come out behind the wall or floor beyond
            // it count as hitting that surface (screenSpaceReflUtil.glsl)
            static LLCachedControl<bool> fsSSRPrecise(gSavedSettings, "FSRenderSSRPrecise", true);
            static LLStaticHashedString sSSRPrecise("ssrPrecise");
            shader.uniform1i(sSSRPrecise, fsSSRPrecise ? 1 : 0);
            // </FS:Trish>
        }

        channel = shader.enableTexture(LLShaderMgr::SCENE_DEPTH);
        if (channel > -1)
        {
            gGL.getTexUnit(channel)->bind(&mSceneMap, true);
        }
        // FSPerfSinglePassDownsample: the Hi-Z levels after the first, when built in one dispatch
        FSSPD::bindSSRHiZ(shader, mSceneMap.getWidth(), mSceneMap.getHeight());
    }
    // </FS:Trish>
}

void LLPipeline::unbindReflectionProbes(LLGLSLShader& shader)
{
    S32 channel = shader.disableTexture(LLShaderMgr::REFLECTION_PROBES, LLTexUnit::TT_CUBE_MAP_ARRAY);
    if (channel > -1 && mReflectionMapManager.mTexture.notNull())
    {
        mReflectionMapManager.mTexture->unbind();
        if (channel == 0)
        {
            gGL.getTexUnit(channel)->enable(LLTexUnit::TT_TEXTURE);
        }
    }
}


inline float sgn(float a)
{
    if (a > 0.0F) return (1.0F);
    if (a < 0.0F) return (-1.0F);
    return (0.0F);
}

glm::mat4 look(const LLVector3 pos, const LLVector3 dir, const LLVector3 up)
{
    LLVector3 dirN;
    LLVector3 upN;
    LLVector3 lftN;

    lftN = dir % up;
    lftN.normVec();

    upN = lftN % dir;
    upN.normVec();

    dirN = dir;
    dirN.normVec();

    F32 ret[16];
    ret[ 0] = lftN[0];
    ret[ 1] = upN[0];
    ret[ 2] = -dirN[0];
    ret[ 3] = 0.f;

    ret[ 4] = lftN[1];
    ret[ 5] = upN[1];
    ret[ 6] = -dirN[1];
    ret[ 7] = 0.f;

    ret[ 8] = lftN[2];
    ret[ 9] = upN[2];
    ret[10] = -dirN[2];
    ret[11] = 0.f;

    ret[12] = -(lftN*pos);
    ret[13] = -(upN*pos);
    ret[14] = dirN*pos;
    ret[15] = 1.f;

    return glm::make_mat4(ret);
}
