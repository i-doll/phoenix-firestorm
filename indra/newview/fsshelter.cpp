/**
 * @file fsshelter.cpp
 * @brief Weather: overhead shelter map, the depth of the static scene seen straight down around the camera
 *
 * $LicenseInfo:firstyear=2026:license=fsviewerlgpl$
 * Phoenix Firestorm Viewer Source Code
 * Copyright (C) 2026, Trish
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

#include "fsshelter.h"

#include "fsblocktimer.h"
#include "fsreversez.h"
#include "fsweather.h"
#include "fsweathermath.h"
#include "llagent.h"
#include "llcamera.h"
#include "llglslshader.h"
#include "llglstates.h"
#include "llrender.h"
#include "llvertexbuffer.h"
#include "llviewercamera.h"
#include "llviewercontrol.h"
#include "llviewerobjectlist.h"
#include "llviewerregion.h"
#include "llviewershadermgr.h"
#include "llvoavatarself.h"
#include "pipeline.h"

#include "glm/gtc/matrix_transform.hpp"
#include "glm/gtc/type_ptr.hpp"

#include <cmath>

extern bool gCubeSnapshot;

namespace
{
    // When the scene under the map may have changed: a second after the object count changed by enough (see
    // scene_changed), else this often
    constexpr F32 SCENE_CHANGED_REDRAW_S = 1.f;
    constexpr F32 SAFETY_REDRAW_S = 10.f;
    // Riding a moving linkset: redrawn once its root moved this far or turned this much (cos of half of about 1
    // degree: 0.5 m at the map's 30 m edge), at most RIDING_REDRAW_HZ times a second unless it moved RIDING_FAST_M
    constexpr F32 RIDING_MOVE_M = 0.05f;
    constexpr F32 RIDING_FAST_M = 0.5f;
    constexpr F32 RIDING_TURN_COS = 0.99996f;
    constexpr F32 RIDING_REDRAW_HZ = 15.f;

    LLTrace::BlockTimerStatHandle FTM_FS_SHELTER_MAP("FS Weather Shelter Map");

    // The object count moved far enough from the last draw's to count as a scene change: in a busy region objects
    // come and go at the edge of the draw distance all the time, and any change at all kept the redraws at their
    // short interval. A rez, a derez or a load after a teleport still counts.
    bool scene_changed(S32 objects, S32 drawn)
    {
        if (drawn < 0)
        {
            return true;
        }
        const S32 step = llmax(16, drawn / 100);
        return std::abs(objects - drawn) >= step;
    }
    // The lee map is baked again when the wind turned more than this (cos of about 1 degree: 0.2 m at the snow's 12 m
    // reach) or its slope changed by more than this share, at most every LEE_MIN_GAP_S (the drops lag the wind by no
    // more than that); a redraw or a switch between rain and snow bakes it at once
    constexpr F32 LEE_TURN_COS = 0.99985f;
    constexpr F32 LEE_SLOPE_SHARE = 0.02f;
    constexpr F32 LEE_MIN_GAP_S = 0.2f;
    constexpr F32 LEE_CALM = 1e-4f; // fs_lee_height's calm slope

    // fs_shelter_min_alpha of the stippling shadow alpha programs, 0 giving back the sun shadows' stipple.
    // During the pass: blended GLTF surfaces count whole from SHELTER_MIN_ALPHA (after the tint); the
    // alpha mask programs, which draw masked faces with their own cutoff, only lose the stipple
    // (LLPipeline::renderAlphaObjects raises it to SHELTER_MIN_ALPHA for the blended faces it draws).
    // Only the non-rigged programs: the pass draws no rigged batches.
    void set_shelter_min_alpha(bool on)
    {
        static LLStaticHashedString s_min_alpha("fs_shelter_min_alpha");
        const std::pair<LLGLSLShader*, F32> programs[] = {
            { &gDeferredShadowAlphaMaskProgram, fsweather::SHELTER_NO_STIPPLE },
            { &gDeferredShadowFullbrightAlphaMaskProgram, fsweather::SHELTER_NO_STIPPLE },
            { &gDeferredShadowGLTFAlphaBlendProgram, fsweather::SHELTER_MIN_ALPHA } };
        for (const auto& [program, value] : programs)
        {
            if (program->isComplete())
            {
                program->bind();
                program->uniform1f(s_min_alpha, on ? value : 0.f);
            }
        }
        // The leaves' alpha point sampled, 16 times finer than a map texel: a canopy stays whole in the map
        // (LLShaderMgr::loadShaderFile, fs_shelter_lod_bias), 0 giving back the sun shadows' filtering
        static LLStaticHashedString s_lod_bias("fs_shelter_lod_bias");
        for (LLGLSLShader* program : { &gDeferredShadowAlphaMaskProgram, &gDeferredShadowFullbrightAlphaMaskProgram,
                                       &gDeferredTreeShadowProgram, &gDeferredShadowGLTFAlphaMaskProgram })
        {
            if (program->isComplete())
            {
                program->bind();
                program->uniform1f(s_lod_bias, on ? -4.f : 0.f);
            }
        }
        LLGLSLShader::unbind();
    }
}

void FSShelterMap::want(bool on, const Params& p)
{
    mForce = true; // a user came or went (a feature switched on, the debug view): drawn at once
    if (on)
    {
        ++mUsers;
        mParams = p;
    }
    else if (mUsers > 0 && --mUsers == 0)
    {
        release();
    }
}

LLRenderTarget* FSShelterMap::target()
{
    return mValid && mOut.isComplete() ? &mOut : nullptr;
}

void FSShelterMap::release()
{
    mTarget.release();
    mOut.release();
    mRows.release();
    mLee.release();
    mValid = false;
    mLeeValid = false;
    mForce = true;
    releaseFar();
}

void FSShelterMap::releaseFar()
{
    mFar.mTarget.release();
    mFar.mOut.release();
    mFar.mRows.release();
    mFar.mValid = false;
    mFar.mForce = true;
}

F32 FSShelterMap::farReach()
{
    static LLCachedControl<F32> reach(gSavedSettings, "FSWeatherGroundReach", 200.f);
    return reach > 0.f ? llmin((F32)reach, 250.f) : 0.f; // NaN: off
}

void FSShelterMap::render()
{
    static LLCachedControl<bool> debug(gSavedSettings, "FSWeatherShelterDebug", false);
    if (debug != mDebugUser)
    {
        mDebugUser = debug;
        want(mDebugUser); // so it can be looked at with the weather off
    }
    if (mUsers == 0 || gCubeSnapshot || !LLPipeline::sRenderDeferred)
    {
        if (!gCubeSnapshot)
        {
            fsweathersnap::note(fsweathersnap::ROOF_MAP, "not wanted", false);
        }
        return;
    }

    LL_PROFILE_ZONE_SCOPED_CATEGORY_PIPELINE;
    LL_PROFILE_GPU_ZONE("shelter map");

    // drawn, cleared and allocated (24 bit depth) as the shadow maps are
    FSReverseZ::StandardScope standard_depth;

    const U32 res = llclamp(mParams.resolution, 16U, 4096U);
    LLGLSLShader& combine = gFSShelterCombineProgram;
    LLVertexBuffer* screen_tri = gPipeline.mScreenTriangleVB;
    if (!combine.isComplete() || !screen_tri)
    {
        fsweathersnap::note(fsweathersnap::ROOF_MAP, "combine program not complete", false);
        return;
    }
    if (!mTarget.isComplete() || mTarget.getWidth() != res || !mOut.isComplete() || !mRows.isComplete() || !mLee.isComplete())
    {
        release();
        // the lee map holds agent z heights and -1e9 for none: 32 bit, as 16 bit floats can't keep the 5 cm bias
        if (!mTarget.allocate(res, res, GL_RG32F, true) || !mOut.allocate(res, res, GL_RGBA32F) || !mRows.allocate(res, res, GL_R16F)
            || !mLee.allocate(res, res, GL_R32F))
        {
            LL_WARNS_ONCE("FSWeather") << "Could not allocate the " << res << "x" << res << " shelter map" << LL_ENDL;
            release();
            fsweathersnap::note(fsweathersnap::ROOF_MAP, "allocation failed", false);
            return;
        }
    }

    LLViewerCamera& camera = *LLViewerCamera::getInstance();
    const LLVector3 origin = camera.getOrigin();

    // Drawn on need only: otherwise the last map, centre, top and matrix stay. A teleport or region crossing
    // changes the region (and moves the camera far past 4 m), so the old map is never used at the new place.
    const U64 region = gAgent.getRegion() ? gAgent.getRegion()->getHandle() : 0;
    // Riding a moving linkset (a bus, train, gondola): its roof moves with the camera, and a tall one stays in the
    // map (lldrawable.cpp), so a held map would trail it by up to 4 m. Redrawn while it moves, once the root moved
    // RIDING_MOVE_M or turned about a degree, at most RIDING_REDRAW_HZ times a second: a boat bobbing in place or an
    // idling vehicle no longer costs a draw every frame.
    // shortcut: only a seated agent counts; standing in a moving lift or train still waits for 4 m or 1 s,
    // upgrade by taking the speed of the linkset under the agent's feet if rain is seen leaking in there.
    bool riding = false;
    bool ride_due = false;
    LLVector3 root_at;
    LLQuaternion root_rot;
    if (isAgentAvatarValid() && gAgentAvatarp->isSitting())
    {
        const LLViewerObject* seat = dynamic_cast<const LLViewerObject*>(gAgentAvatarp->getParent());
        const LLViewerObject* root = seat ? seat->getRootEdit() : nullptr;
        riding = root && root->getVelocity().length() > fsweather::SHELTER_RIDDEN_MOVING_MPS;
        if (riding)
        {
            root_at = root->getPositionAgent();
            root_rot = root->getRotationRegion();
            const F32 moved_m = dist_vec(root_at, mRiddenAt);
            const bool moved = moved_m > RIDING_MOVE_M || std::fabs(dot(root_rot, mRiddenRot)) < RIDING_TURN_COS;
            // a fast vehicle moves past RIDING_FAST_M between capped draws: drawn at once then, as every frame before
            ride_due = moved && (moved_m > RIDING_FAST_M || mSinceDraw.getElapsedTimeF32() >= 1.f / RIDING_REDRAW_HZ);
        }
    }
    const bool changed = mForce || ride_due || region != mDrawnRegion; // params change only in want(), which forces
    // The scene under the map: there is no cheap signal for a prim that moved or changed, but objects arriving or
    // leaving (loading after a teleport, a rez, a derez) change the object count, which is free to read. After such
    // a change the map is a second old at most, as before; with none, a slow safety redraw catches the rest.
    const S32 objects = gObjectList.getNumObjects();
    const F32 max_age = scene_changed(objects, mDrawnObjects) ? SCENE_CHANGED_REDRAW_S : SAFETY_REDRAW_S;
    if (region != mFar.mDrawnRegion)
    {
        mFar.mValid = false; // agent space moved with the region: the far map is in the old one's until drawn again
    }
    if (!fsweather::shelterNeedsRedraw(mValid, mDrawnAt, origin, mSinceDraw.getElapsedTimeF32(), changed, 4.f, max_age))
    {
        fsweathersnap::note(fsweathersnap::ROOF_MAP, mValid ? "held as drawn before" : "held, never drawn", false);
        updateLee(); // the wind may have turned
        renderFar(origin, region, objects); // in a frame the near map is not drawn in
        return;
    }
    mForce = false;
    mDrawnAt = origin;
    mDrawnRegion = region;
    mDrawnObjects = objects;
    mSinceDraw.reset();
    mRiddenAt = root_at;
    mRiddenRot = root_rot;
    mLeeValid = false; // baked again for the new map below

    const F32 size = llmax(mParams.size_m, 1.f);
    mDepth = llmax(mParams.above_m + mParams.below_m, 1.f);
    mCentre = fsweather::shelterCentre(mCentre, LLVector2(origin.mV[VX], origin.mV[VY]), size / (F32)res);
    mTop = origin.mV[VZ] + mParams.above_m;
    drawMap(mTarget, mOut, mRows, LLVector3(mCentre.mV[VX], mCentre.mV[VY], mTop), size, mDepth, mWorldToMap);

    mValid = true;
    ++mDrawSerial;
    fsweathersnap::note(fsweathersnap::ROOF_MAP, "redrawn", true);
    updateLee();
    if (ride_due)
    {
        renderFar(origin, region, objects); // the near map may be redrawn every few frames while riding: the far one may not wait
    }
}

void FSShelterMap::drawMap(LLRenderTarget& target, LLRenderTarget& out, LLRenderTarget& rows, const LLVector3& eye_pos, F32 size,
                           F32 depth_m, glm::mat4& world_to_map)
{
    FS_RECORD_BLOCK_TIME(FTM_FS_SHELTER_MAP); // the near and far maps' draws, in the FSHitch and FSProfile lines
    LLViewerCamera& camera = *LLViewerCamera::getInstance();
    LLGLSLShader& combine = gFSShelterCombineProgram;
    LLVertexBuffer* screen_tri = gPipeline.mScreenTriangleVB;

    // straight down, +x east and +y north on the map
    const glm::vec3 eye(eye_pos.mV[VX], eye_pos.mV[VY], eye_pos.mV[VZ]);
    const glm::mat4 view = glm::lookAt(eye, eye - glm::vec3(0.f, 0.f, 1.f), glm::vec3(0.f, 1.f, 0.f));
    const glm::mat4 proj = glm::ortho(-0.5f * size, 0.5f * size, -0.5f * size, 0.5f * size, 0.f, depth_m);

    const glm::mat4 saved_view = get_current_modelview();
    const glm::mat4 saved_proj = get_current_projection();
    const glm::mat4 last_view = get_last_modelview();
    const glm::mat4 last_proj = get_last_projection();
    const LLViewerCamera::eCameraID saved_camera = LLViewerCamera::sCurCameraID;
    // the map's own viewport goes into gGLViewport below, which a target flushed with nothing bound under it restores
    S32 saved_viewport[4];
    memcpy(saved_viewport, gGLViewport, sizeof(saved_viewport));

    // No avatars, animesh bodies, water or rigged passes. Alpha blended surfaces are in whatever
    // RenderAlphaBlendShadows says.
    gPipeline.pushRenderTypeMask();
    gPipeline.andRenderTypeMask(LLPipeline::RENDER_TYPE_SIMPLE,
                                LLPipeline::RENDER_TYPE_ALPHA,
                                LLPipeline::RENDER_TYPE_ALPHA_PRE_WATER,
                                LLPipeline::RENDER_TYPE_ALPHA_POST_WATER,
                                LLPipeline::RENDER_TYPE_GRASS,
                                LLPipeline::RENDER_TYPE_GLTF_PBR,
                                LLPipeline::RENDER_TYPE_FULLBRIGHT,
                                LLPipeline::RENDER_TYPE_BUMP,
                                LLPipeline::RENDER_TYPE_VOLUME,
                                LLPipeline::RENDER_TYPE_TREE,
                                LLPipeline::RENDER_TYPE_TERRAIN,
                                LLPipeline::RENDER_TYPE_PASS_ALPHA,
                                LLPipeline::RENDER_TYPE_PASS_ALPHA_MASK,
                                LLPipeline::RENDER_TYPE_PASS_FULLBRIGHT_ALPHA_MASK,
                                LLPipeline::RENDER_TYPE_PASS_GRASS,
                                LLPipeline::RENDER_TYPE_PASS_SIMPLE,
                                LLPipeline::RENDER_TYPE_PASS_BUMP,
                                LLPipeline::RENDER_TYPE_PASS_FULLBRIGHT,
                                LLPipeline::RENDER_TYPE_PASS_SHINY,
                                LLPipeline::RENDER_TYPE_PASS_FULLBRIGHT_SHINY,
                                LLPipeline::RENDER_TYPE_PASS_MATERIAL,
                                LLPipeline::RENDER_TYPE_PASS_MATERIAL_ALPHA,
                                LLPipeline::RENDER_TYPE_PASS_MATERIAL_ALPHA_MASK,
                                LLPipeline::RENDER_TYPE_PASS_MATERIAL_ALPHA_EMISSIVE,
                                LLPipeline::RENDER_TYPE_PASS_SPECMAP,
                                LLPipeline::RENDER_TYPE_PASS_SPECMAP_BLEND,
                                LLPipeline::RENDER_TYPE_PASS_SPECMAP_MASK,
                                LLPipeline::RENDER_TYPE_PASS_SPECMAP_EMISSIVE,
                                LLPipeline::RENDER_TYPE_PASS_NORMMAP,
                                LLPipeline::RENDER_TYPE_PASS_NORMMAP_BLEND,
                                LLPipeline::RENDER_TYPE_PASS_NORMMAP_MASK,
                                LLPipeline::RENDER_TYPE_PASS_NORMMAP_EMISSIVE,
                                LLPipeline::RENDER_TYPE_PASS_NORMSPEC,
                                LLPipeline::RENDER_TYPE_PASS_NORMSPEC_BLEND,
                                LLPipeline::RENDER_TYPE_PASS_NORMSPEC_MASK,
                                LLPipeline::RENDER_TYPE_PASS_NORMSPEC_EMISSIVE,
                                LLPipeline::RENDER_TYPE_PASS_GLTF_PBR,
                                LLPipeline::RENDER_TYPE_PASS_GLTF_PBR_ALPHA_MASK,
                                LLPipeline::END_RENDER_TYPES);

    // culled to the box under the map: updateCull walks every region
    LLCamera shelter_cam = camera;
    shelter_cam.setOriginAndLookAt(LLVector3(eye.x, eye.y, eye.z), LLVector3::y_axis, LLVector3(eye.x, eye.y, eye.z - 1.f));
    set_current_modelview(view);
    set_current_projection(proj);
    LLViewerCamera::updateFrustumPlanes(shelter_cam, false, false, true);
    world_to_map = proj * view;

    LLViewerCamera::sCurCameraID = LLViewerCamera::CAMERA_SHELTER;
    set_shelter_min_alpha(true);
    gGL.setColorMask(false, false);

    target.bindTarget();
    target.getViewport(gGLViewport);
    gGL.setColorMask(true, true);
    glClearColor(1.f, 1.f, 1.f, 1.f); // the alpha tested casters' tops: none
    target.clear();
    glClearColor(0.f, 0.f, 0.f, 0.f);
    gGL.setColorMask(false, false);

    static LLCullResult result;
    LLPipeline::sShelterRender = true;
    gPipeline.renderShadow(view, proj, shelter_cam, result, false, true);
    LLPipeline::sShelterRender = false;

    porous(false); // in case a section left it on
    target.flush();
    memcpy(gGLViewport, saved_viewport, sizeof(saved_viewport)); // before the flushes below fall back to it

    // the combined map (fsShelterCombineF.glsl): the foliage tent along x into rows, then along y with the rest
    {
        static LLStaticHashedString s_depth("fs_shelter_depth");
        static LLStaticHashedString s_foliage("fs_shelter_foliage_top");
        static LLStaticHashedString s_rows("fs_shelter_rows");
        static LLStaticHashedString s_pass("fs_shelter_pass");
        static LLStaticHashedString s_depth_m("fs_shelter_depth_m");
        LLGLDepthTest depth(GL_FALSE, GL_FALSE);
        LLGLDisable blend(GL_BLEND);
        gGL.setColorMask(true, true);
        combine.bind();
        target.bindTexture(0, 0, LLTexUnit::TFO_POINT);
        combine.uniform1i(s_foliage, 0);
        gGL.getTexUnit(1)->bind(&target, true);
        gGL.getTexUnit(1)->setTextureFilteringOption(LLTexUnit::TFO_POINT);
        combine.uniform1i(s_depth, 1);
        combine.uniform1i(s_rows, 2);
        combine.uniform1f(s_depth_m, depth_m); // metres per unit of depth
        screen_tri->setBuffer();
        for (S32 pass = 0; pass < 2; ++pass)
        {
            LLRenderTarget& dst = pass == 0 ? rows : out;
            if (pass == 1)
            {
                rows.bindTexture(0, 2, LLTexUnit::TFO_POINT);
            }
            combine.uniform1i(s_pass, pass);
            dst.bindTarget();
            screen_tri->drawArrays(LLRender::TRIANGLES, 0, 3);
            dst.flush();
        }
        gGL.getTexUnit(2)->unbind(LLTexUnit::TT_TEXTURE);
        gGL.getTexUnit(1)->unbind(LLTexUnit::TT_TEXTURE);
        gGL.getTexUnit(0)->unbind(LLTexUnit::TT_TEXTURE);
        combine.unbind();
        gGL.getTexUnit(0)->activate();
    }

    set_shelter_min_alpha(false);
    gGL.setColorMask(true, true);
    LLViewerCamera::sCurCameraID = saved_camera;
    gPipeline.popRenderTypeMask();
    set_current_modelview(saved_view);
    set_current_projection(saved_proj);
    set_last_modelview(last_view);
    set_last_projection(last_proj);
    // the caller's viewport, whether or not a target was bound under the map's
    memcpy(gGLViewport, saved_viewport, sizeof(saved_viewport));
    if (!LLRenderTarget::getCurrentBoundTarget())
    {
        glViewport(gGLViewport[0], gGLViewport[1], gGLViewport[2], gGLViewport[3]);
    }
}

void FSShelterMap::renderFar(const LLVector3& origin, U64 region, S32 objects)
{
    const F32 reach = farReach();
    // off, or no farther than the near map reaches: nothing drawn or held
    if (reach <= 0.5f * llmax(mParams.size_m, 1.f))
    {
        if (mFar.mOut.isComplete() || mFar.mValid)
        {
            releaseFar();
        }
        return;
    }
    const U32 res = FAR_RES;
    if (!mFar.mTarget.isComplete() || mFar.mTarget.getWidth() != res || !mFar.mOut.isComplete() || !mFar.mRows.isComplete())
    {
        releaseFar();
        if (!mFar.mTarget.allocate(res, res, GL_RG32F, true) || !mFar.mOut.allocate(res, res, GL_RGBA32F)
            || !mFar.mRows.allocate(res, res, GL_R16F))
        {
            LL_WARNS_ONCE("FSWeather") << "Could not allocate the " << res << "x" << res
                                       << " far shelter map: the ground's weather stops at the near map" << LL_ENDL;
            releaseFar();
            return;
        }
    }
    // covers reach from the camera wherever it moved since the draw (it is redrawn after FAR_MOVE_M)
    const F32 size = 2.f * (reach + FAR_MOVE_M);
    const bool changed = mFar.mForce || region != mFar.mDrawnRegion || size != mFar.mSize;
    const F32 max_age = scene_changed(objects, mFar.mDrawnObjects) ? FAR_CHANGED_REDRAW_S : FAR_SAFETY_REDRAW_S;
    if (!fsweather::shelterNeedsRedraw(mFar.mValid, mFar.mDrawnAt, origin, mFar.mSinceDraw.getElapsedTimeF32(), changed,
                                       FAR_MOVE_M, max_age))
    {
        return;
    }
    LL_PROFILE_GPU_ZONE("far shelter map");
    mFar.mForce = false;
    mFar.mDrawnAt = origin;
    mFar.mDrawnRegion = region;
    mFar.mDrawnObjects = objects;
    mFar.mSinceDraw.reset();
    mFar.mSize = size;
    // hills far off rise and fall more than the near map's 60 m: a surface past the depth is left out (open ground)
    constexpr F32 FAR_ABOVE_M = 100.f;
    constexpr F32 FAR_BELOW_M = 100.f;
    mFar.mDepth = FAR_ABOVE_M + FAR_BELOW_M;
    const F32 texel = size / (F32)res;
    mFar.mCentre = LLVector2(std::floor(origin.mV[VX] / texel + 0.5f) * texel, std::floor(origin.mV[VY] / texel + 0.5f) * texel);
    mFar.mTop = origin.mV[VZ] + FAR_ABOVE_M;
    drawMap(mFar.mTarget, mFar.mOut, mFar.mRows, LLVector3(mFar.mCentre.mV[VX], mFar.mCentre.mV[VY], mFar.mTop), size,
            mFar.mDepth, mFar.mWorldToMap);
    mFar.mValid = true;
}

bool FSShelterMap::bindFarUniforms(LLGLSLShader& shader, S32 unit, S32 fallback_unit)
{
    static LLStaticHashedString s_map("fs_shelter_far_map");
    static LLStaticHashedString s_mat("fs_shelter_far_mat");
    static LLStaticHashedString s_range("fs_shelter_far_range");
    if (shader.getUniformLocation(s_range) < 0)
    {
        return false; // the program has no far map reads
    }
    const bool room = unit >= 0 && unit < llmin(gGLManager.mNumTextureImageUnits, (S32)LL_NUM_TEXTURE_LAYERS);
    if (!room || !farValid() || farReach() <= 0.f)
    {
        if (fallback_unit >= 0)
        {
            shader.uniform1i(s_map, fallback_unit);
        }
        shader.uniform2f(s_range, 0.f, 0.f);
        return false;
    }
    shader.uniform1i(s_map, unit);
    LLTexUnit* tex_unit = gGL.getTexUnit(unit);
    tex_unit->bind(&mFar.mOut);
    tex_unit->setTextureFilteringOption(LLTexUnit::TFO_POINT); // depths, as the near map's
    tex_unit->setTextureAddressMode(LLTexUnit::TAM_CLAMP);
    gGL.getTexUnit(0)->activate();
    shader.uniformMatrix4fv(s_mat, 1, GL_FALSE, glm::value_ptr(mFar.mWorldToMap));
    shader.uniform2f(s_range, mFar.mTop, mFar.mDepth);
    return true;
}

void FSShelterMap::updateLee()
{
    LLGLSLShader& program = gFSShelterLeeProgram;
    LLVertexBuffer* screen_tri = gPipeline.mScreenTriangleVB;
    if (!mValid || !mOut.isComplete() || !mLee.isComplete() || !program.isComplete() || !screen_tri)
    {
        mLeeValid = false; // the consumers march the map themselves
        return;
    }

    // the wind as the drops and the snow memory take it this frame (fsprecipitation.cpp, fssnowmemory.cpp)
    bool snow = false;
    LLVector2 dir(0.f, 0.f);
    F32 slope = 0.f;
    if (FSWeather::instanceExists())
    {
        const FSWeather& weather = FSWeather::instance();
        const LLVector2& velocity = weather.wind().velocity;
        const F32 speed = velocity.length();
        snow = weather.slowFall(); // dust and drizzle drift as slowly as snow (fsprecipitation.cpp)
        dir = speed > 1e-4f ? velocity * (1.f / speed) : LLVector2(0.f, 0.f);
        slope = fsweather::windSlope(speed, snow);
    }
    const bool calm = slope < LEE_CALM;
    const bool was_calm = mLeeSlope < LEE_CALM;
    bool stale = !mLeeValid || snow != mLeeSnow || calm != was_calm;
    if (!stale && !calm && mSinceLee.getElapsedTimeF32() >= LEE_MIN_GAP_S)
    {
        stale = dir * mLeeDir < LEE_TURN_COS || std::fabs(slope - mLeeSlope) > LEE_SLOPE_SHARE * mLeeSlope;
    }
    if (!stale)
    {
        return;
    }

    LL_PROFILE_ZONE_SCOPED_CATEGORY_PIPELINE;
    LL_PROFILE_GPU_ZONE("shelter lee");
    static LLStaticHashedString s_wind("fs_lee_wind");

    gGL.flush();
    LLGLDepthTest depth(GL_FALSE, GL_FALSE);
    LLGLDisable blend(GL_BLEND);
    LLGLDisable cull(GL_CULL_FACE);
    LLGLDisable scissor(GL_SCISSOR_TEST);
    gGL.setColorMask(true, true);
    program.bind();
    bindUniforms(program, 0); // the map just drawn
    program.uniform4f(s_wind, dir.mV[VX], dir.mV[VY], slope, snow ? 1.f : 0.f);
    mLee.bindTarget();
    screen_tri->setBuffer();
    screen_tri->drawArrays(LLRender::TRIANGLES, 0, 3);
    mLee.flush();
    gGL.getTexUnit(0)->unbind(LLTexUnit::TT_TEXTURE);
    program.unbind();

    mLeeValid = true;
    mLeeSnow = snow;
    mLeeDir = dir;
    mLeeSlope = slope;
    mSinceLee.reset();
}

bool FSShelterMap::bindLee(LLGLSLShader& shader, S32 unit, bool snow)
{
    static LLStaticHashedString s_lee("fs_shelter_lee");
    static LLStaticHashedString s_has("fs_has_lee");
    if (unit < 0 || unit >= llmin(gGLManager.mNumTextureImageUnits, (S32)LL_NUM_TEXTURE_LAYERS))
    {
        shader.uniform1i(s_has, 0);
        return false;
    }
    shader.uniform1i(s_lee, unit); // always its own unit, so the sampler never shares one with another sampler
    const bool ok = mValid && mLeeValid && mLee.isComplete() && mOut.isComplete() && mLeeSnow == snow;
    shader.uniform1i(s_has, ok ? 1 : 0);
    if (ok)
    {
        LLTexUnit* tex_unit = gGL.getTexUnit(unit);
        tex_unit->bind(&mLee);
        tex_unit->setTextureFilteringOption(LLTexUnit::TFO_POINT); // heights, nearest as the march read them
        tex_unit->setTextureAddressMode(LLTexUnit::TAM_CLAMP);
        gGL.getTexUnit(0)->activate();
    }
    return ok;
}

bool FSShelterMap::bindUniforms(LLGLSLShader& shader, S32 unit)
{
    static LLStaticHashedString s_map("fs_shelter_map");
    static LLStaticHashedString s_mat("fs_shelter_mat");
    static LLStaticHashedString s_range("fs_shelter_range");

    if (unit < 0)
    {
        unit = shader.mActiveTextureChannels;
    }
    if (unit >= llmin(gGLManager.mNumTextureImageUnits, (S32)LL_NUM_TEXTURE_LAYERS))
    {
        LL_WARNS_ONCE("FSWeather") << "No texture unit left in " << shader.mName << " for the shelter map" << LL_ENDL;
        shader.uniform2f(s_range, 0.f, 0.f);
        return false;
    }
    // always its own unit, so the sampler never shares one with another sampler
    shader.uniform1i(s_map, unit);
    LLRenderTarget* map = target();
    if (!map)
    {
        shader.uniform2f(s_range, 0.f, 0.f);
        return true;
    }

    LLTexUnit* tex_unit = gGL.getTexUnit(unit);
    tex_unit->bind(map);
    tex_unit->setTextureFilteringOption(LLTexUnit::TFO_POINT); // depths, not to be blended across a roof's edge
    tex_unit->setTextureAddressMode(LLTexUnit::TAM_CLAMP);
    gGL.getTexUnit(0)->activate();

    shader.uniformMatrix4fv(s_mat, 1, GL_FALSE, glm::value_ptr(mWorldToMap));
    shader.uniform2f(s_range, mTop, mDepth);
    return true;
}

void FSShelterMap::drawDebug(LLRenderTarget* dst, LLVertexBuffer* screen_tri)
{
    static LLCachedControl<bool> debug(gSavedSettings, "FSWeatherShelterDebug", false);
    static LLStaticHashedString s_mip("mipLevel");
    LLRenderTarget* map = target();
    LLGLSLShader& shader = gDeferredBufferVisualProgram;
    if (!debug || !map || !dst || !screen_tri || !shader.isComplete())
    {
        return;
    }
    const S32 side = (S32)llmin(dst->getWidth(), dst->getHeight()) / 3;
    if (side < 16)
    {
        return;
    }
    LL_PROFILE_GPU_ZONE("shelter map debug");

    LLGLDepthTest depth(GL_FALSE, GL_FALSE);
    LLGLDisable blend(GL_BLEND);
    dst->bindTarget();
    glViewport((S32)dst->getWidth() - side - 8, 8, side, side);
    shader.bind();
    shader.bindTexture(LLShaderMgr::DEFERRED_DIFFUSE, map, false, LLTexUnit::TFO_POINT);
    shader.uniform1f(s_mip, 0.f);
    screen_tri->setBuffer();
    screen_tri->drawArrays(LLRender::TRIANGLES, 0, 3);
    shader.unbindTexture(LLShaderMgr::DEFERRED_DIFFUSE);
    shader.unbind();
    dst->flush();
}

void FSShelterMap::porous(bool on)
{
    if (on == (mPorousDepth != nullptr) || (on && !LLPipeline::sShelterRender))
    {
        return;
    }
    gGL.flush();
    if (on)
    {
        // tested against the solid depth, writing none: the nearest foliage top wins in the colour
        mPorousDepth = std::make_unique<LLGLDepthTest>(GL_TRUE, GL_FALSE, GL_LESS);
        mPorousBlend = std::make_unique<LLGLEnable>(GL_BLEND);
        glBlendEquationSeparate(GL_MIN, GL_MIN);
        gGL.setColorMask(true, false);
    }
    else
    {
        gGL.setColorMask(false, false);
        glBlendEquationSeparate(GL_FUNC_ADD, GL_FUNC_ADD); // what the rest of the viewer expects
        mPorousBlend.reset();
        mPorousDepth.reset();
    }
}
