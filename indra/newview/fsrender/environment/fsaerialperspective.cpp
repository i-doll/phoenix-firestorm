/**
 * @file fsaerialperspective.cpp
 * @brief FSRenderAerialPerspectiveLUT: the sky's haze baked into a froxel table once per frame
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

// See fsaerialperspective.h for the idea and fsAerialPerspectiveF.glsl for the table's layout.
//
// GPU data: one RGBA16F 3D texture of columns x rows x slices, linear, written by the bake program as image unit 3
// (bound only while it runs) and read by the haze and alpha programs on texture unit 45. Both lie outside what
// LLRender and the shader manager hand out; the shaders name them with layout bindings, so binding them here is all
// it takes. The raw units in use (outside LLRender's LL_NUM_TEXTURE_LAYERS), kept here as the one list:
//   texture units: 40, 41 FSRenderAlphaVBOIT; 42, 44 the Hi-Z pyramid (fsspd.cpp); 43 FSRenderVolumetricFog's grid;
//     45 this table; 46 FSRenderWaterPPR's source (and the motion vectors' compute input, during their dispatch);
//     47 compute depth inputs during a dispatch only (water PPR, volumetric fog, screen-space shadows); 48 the probe
//     interior roof map (fsfoginterior.cpp); 51, 52 the volumetric fog's columns and surface light; 54 the tiled
//     soften (fstiledsoften.cpp); 60 and up the probe relight (fsproberelight.cpp)
//   image units: 3 this bake; 4, 5 FSRenderAlphaVBOIT; 6, 7 FSRenderVolumetricFog's inject (grid, surface light);
//     0 and 1 by the compute passes during their dispatches only
//
// The bake is an ordinary fragment program, one fragment per column over a grid sized render target, like the
// volumetric fog's inject pass: it gets the sky's uniforms through the viewer's own paths (it is in the shader list,
// and bindDeferredShader gives it the sun and moon directions), so the table is made by exactly the code and values
// of the per pixel haze.
//
// The glow's threshold (fs_ap_grid.w): the haze's sun glow is pow(glow.x * b, glow.z), b = 1 - dot(v, lightnorm)
// * max(0, dot(v, light)) its base. Over one texel, a direction step of at most d radians, b changes by at most
// 2 d, so the glow by a share of up to |glow.z| 2 d / b. Linear interpolation over a step that changes a power by a
// share e is off by about e^2 / 8 of it; up to e = 0.2 (half a percent), the table is used, that is where
// b >= 10 d |glow.z|. d is the larger of the column and row steps at the centre of the view, where they are widest.

#include "llviewerprecompiledheaders.h"

#include "fsrender/environment/fsaerialperspective.h"
#include "fsrender/core/fsdrawutil.h" // render-architecture: fsDrawScreenTriangle
#include "fsrender/core/fsframedata.h" // render-architecture: FSFrameData::isScenePass
#include "fsrender/core/fsrenderlifecycle.h"

#include "llenvironment.h"
#include "llframetimer.h"
#include "llgl.h"
#include "llglslshader.h"
#include "llrender.h"
#include "llrendertarget.h"
#include "llviewercamera.h"
#include "llviewercontrol.h"
#include "llviewershadermgr.h"
#include "pipeline.h"

#include <cmath>

LLGLSLShader gFSAerialPerspectiveBakeProgram;

namespace
{
    constexpr GLuint FS_AP_IMAGE_OUT = 3;           // fsAerialPerspectiveBakeF.glsl layout binding
    constexpr GLuint FS_AP_UNIT_VOLUME = 45;        // fsAerialPerspectiveF.glsl layout binding
    constexpr F32 FS_AP_GLOW_STEP_SHARE = 10.f;     // the glow's threshold per radian of texel step (see above)

    GLuint sVolume = 0;
    U32 sColumns = 0;
    U32 sRows = 0;
    U32 sSlices = 0;
    LLRenderTarget sTarget;     // the grid's size, for the fragments; its colour is masked off and never written

    // this frame's table
    U32 sBuiltFrame = U32_MAX;
    F32 sAP[3] = { 0.f, 1.f, 0.f };             // fs_ap without its x
    F32 sGrid[4] = { 1.f, 1.f, 1.f, 0.f };      // fs_ap_grid
    F32 sProj[4] = { 1.f, 1.f, 0.f, 0.f };      // fs_ap_proj

    // FS_AERIAL_LUT among the global defines, read once per shader load instead of a map lookup per program bind
    S32 sDefineKnown = -1;  // -1 not read yet, else 0 or 1
    bool lut_define()
    {
        if (sDefineKnown < 0)
        {
            sDefineKnown = LLGLSLShader::sGlobalDefines.count("FS_AERIAL_LUT") ? 1 : 0;
        }
        return sDefineKnown != 0;
    }
    void forget_define()
    {
        sDefineKnown = -1;
    }
    FSRenderLifecycle::Registration sLifecycle("FSAerialPerspective", &forget_define, nullptr);

    void release_textures()
    {
        if (sVolume)
        {
            glDeleteTextures(1, &sVolume);
        }
        sVolume = 0;
        sColumns = sRows = sSlices = 0;
        sBuiltFrame = U32_MAX;
        sTarget.release();
    }

    // Binds name on a unit LLRender doesn't track, leaving its own active unit as it was
    void bind_untracked(GLuint unit, GLenum target, GLuint name)
    {
        glActiveTexture(GL_TEXTURE0 + unit);
        glBindTexture(target, name);
        glActiveTexture(GL_TEXTURE0 + gGL.getCurrentTexUnitIndex());
    }

    bool ensure_textures(U32 columns, U32 rows, U32 slices)
    {
        if (sVolume && columns == sColumns && rows == sRows && slices == sSlices && sTarget.isComplete())
        {
            return true;
        }
        release_textures();

        glGenTextures(1, &sVolume);
        if (!sVolume)
        {
            return false;
        }
        // set up on a unit LLRender doesn't track, its own active unit put back after
        glActiveTexture(GL_TEXTURE0 + FS_AP_UNIT_VOLUME);
        glBindTexture(GL_TEXTURE_3D, sVolume);
        glTexStorage3D(GL_TEXTURE_3D, 1, GL_RGBA16F, (GLsizei)columns, (GLsizei)rows, (GLsizei)slices);
        glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_R, GL_CLAMP_TO_EDGE);
        glBindTexture(GL_TEXTURE_3D, 0);
        glActiveTexture(GL_TEXTURE0 + gGL.getCurrentTexUnitIndex());

        if (!sTarget.allocate(columns, rows, GL_R8))
        {
            release_textures();
            return false;
        }

        sColumns = columns;
        sRows = rows;
        sSlices = slices;
        LL_INFOS("Rendering") << "FSRenderAerialPerspectiveLUT: " << columns << "x" << rows << " columns, " << slices
                              << " slices" << LL_ENDL;
        return true;
    }
}

namespace FSAerialPerspective
{
    bool wanted()
    {
        static LLCachedControl<bool> setting(gSavedSettings, "FSRenderAerialPerspectiveLUT", false);
        return setting && gGLManager.mGLVersion >= 4.3f && glBindImageTexture && glMemoryBarrier && glTexStorage3D;
    }

    void render()
    {
        if (!FSFrameData::isScenePass())
        {
            return;     // this frame's table, if any, stays for the main view's passes
        }
        sBuiltFrame = U32_MAX;

        if (!lut_define() || !wanted())
        {
            if (sVolume)
            {
                bind_untracked(FS_AP_UNIT_VOLUME, GL_TEXTURE_3D, 0);
                release_textures();
            }
            return;
        }
        if (!gFSAerialPerspectiveBakeProgram.isComplete() || !LLEnvironment::instance().getCurrentEnvironmentInstance())
        {
            return;
        }
        LLSettingsSky::ptr_t psky = LLEnvironment::instance().getCurrentSky();
        if (!psky || !LLRenderTarget::getCurrentBoundTarget())
        {
            return;
        }

        // The table's columns are in the camera's uv space, so their count follows the view's aspect, not its size
        static LLCachedControl<U32> columns_setting(gSavedSettings, "FSRenderAerialPerspectiveLUTResolution", 96);
        static LLCachedControl<U32> slices_setting(gSavedSettings, "FSRenderAerialPerspectiveLUTSlices", 32);
        const glm::mat4 proj = get_current_projection();
        sProj[0] = proj[0][0];
        sProj[1] = proj[1][1];
        sProj[2] = proj[2][0];
        sProj[3] = proj[2][1];
        if (fabsf(sProj[0]) < 1e-4f || fabsf(sProj[1]) < 1e-4f)
        {
            return;
        }
        const F32 aspect = fabsf(sProj[1] / sProj[0]);   // width over height
        const U32 columns = llclamp((U32)columns_setting, 32u, 256u);
        const U32 rows = llclamp((U32)lltrunc((F32)columns / llmax(aspect, 0.1f) + 0.5f), 16u, 256u);
        const U32 slices = llclamp((U32)slices_setting, 16u, 128u);
        if (!ensure_textures(columns, rows, slices))
        {
            LL_WARNS_ONCE("Rendering") << "FSRenderAerialPerspectiveLUT: could not allocate its table, the haze stays per pixel"
                                       << LL_ENDL;
            return;
        }

        LL_PROFILE_GPU_ZONE("aerial perspective");

        // The last slice: the distance of the frustum's far corners
        const F32 corner_x = (1.f + fabsf(sProj[2])) / fabsf(sProj[0]);
        const F32 corner_y = (1.f + fabsf(sProj[3])) / fabsf(sProj[1]);
        const F32 far_clip = llmax(LLViewerCamera::getInstance()->getFar(), 1.f);
        const F32 range = far_clip * sqrtf(1.f + corner_x * corner_x + corner_y * corner_y);

        // The slices are spread evenly in the haze's opacity at the mean extinction of its three channels, as
        // calcAtmosphericVars has it (combined_haze * density_multiplier * distance_multiplier). Any spread is
        // consistent, as the bake and the lookup both take it from here; this one keeps the attenuation close to
        // linear from slice to slice. Evenly in distance where the haze is thin over the whole range.
        const LLColor3 blue_density = psky->getBlueDensity();
        const F32 haze_density = psky->getHazeDensity();
        F32 mean_haze = 0.f;
        for (S32 i = 0; i < 3; ++i)
        {
            mean_haze += llmax(blue_density.mV[i] + haze_density, 1e-6f);
        }
        mean_haze /= 3.f;
        F32 k = mean_haze * llmax(psky->getDensityMultiplier(), 0.f) * llmax(psky->getDistanceMultiplier(), 0.f);
        if (!std::isfinite(k) || k * range < 1e-4f)
        {
            k = 0.f;
        }
        sAP[0] = range;
        sAP[1] = k;
        sAP[2] = (k > 0.f) ? (F32)(1.0 / -std::expm1(-(F64)k * (F64)range)) : 1.f / range;

        // The glow's threshold per unit of |glow.z|: the larger texel step, in radians, at the centre of the view
        const F32 step_x = (2.f / fabsf(sProj[0])) / (F32)(columns - 1);
        const F32 step_y = (2.f / fabsf(sProj[1])) / (F32)(rows - 1);
        sGrid[0] = (F32)columns;
        sGrid[1] = (F32)rows;
        sGrid[2] = (F32)slices;
        sGrid[3] = FS_AP_GLOW_STEP_SHARE * llmax(step_x, step_y);

        static LLStaticHashedString s_ap("fs_ap");
        static LLStaticHashedString s_grid("fs_ap_grid");
        static LLStaticHashedString s_proj("fs_ap_proj");

        LLGLSLShader& shader = gFSAerialPerspectiveBakeProgram;
        // not on a sampler unit while it is written (the bake program links the lookup's sampler too)
        bind_untracked(FS_AP_UNIT_VOLUME, GL_TEXTURE_3D, 0);
        glBindImageTexture(FS_AP_IMAGE_OUT, sVolume, 0, GL_TRUE, 0, GL_WRITE_ONLY, GL_RGBA16F);
        sTarget.bindTarget();
        {
            LLGLDisable blend(GL_BLEND);
            LLGLDepthTest depth(GL_FALSE, GL_FALSE);
            LLGLDisable cull(GL_CULL_FACE);

            // the sun and moon directions in view space; the sky's values come with the program's environment
            // uniforms (it is in the shader list). The light norm and sun up factor as the haze pass sets them.
            gPipeline.bindDeferredShader(shader);
            LLEnvironment& environment = LLEnvironment::instance();
            shader.uniform1i(LLShaderMgr::SUN_UP_FACTOR, environment.getIsSunUp() ? 1 : 0);
            shader.uniform3fv(LLShaderMgr::LIGHTNORM, 1, environment.getClampedLightNorm().mV);
            shader.uniform4f(s_ap, 1.f, sAP[0], sAP[1], sAP[2]);
            shader.uniform4fv(s_grid, 1, sGrid);
            shader.uniform4fv(s_proj, 1, sProj);

            // the fragments only store into the image: no colour writes into the grid sized target
            gGL.setColorMask(false, false);
            fsDrawScreenTriangle(gPipeline.mScreenTriangleVB);
            gGL.setColorMask(true, true);
            gPipeline.unbindDeferredShader(shader);
        }
        sTarget.flush();    // back to the screen
        glBindImageTexture(FS_AP_IMAGE_OUT, 0, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
        glMemoryBarrier(GL_TEXTURE_FETCH_BARRIER_BIT);
        bind_untracked(FS_AP_UNIT_VOLUME, GL_TEXTURE_3D, sVolume);

        sBuiltFrame = LLFrameTimer::getFrameCount();
    }

    void uploadUniforms(LLGLSLShader& shader)
    {
        if (!lut_define())
        {
            return;
        }
        static LLStaticHashedString s_ap("fs_ap");
        const bool active = sVolume && sBuiltFrame == LLFrameTimer::getFrameCount() && FSFrameData::isScenePass();
        if (!active)
        {
            shader.uniform4f(s_ap, 0.f, 1.f, 0.f, 1.f);
            return;
        }
        static LLStaticHashedString s_grid("fs_ap_grid");
        static LLStaticHashedString s_proj("fs_ap_proj");
        shader.uniform4f(s_ap, 1.f, sAP[0], sAP[1], sAP[2]);
        shader.uniform4fv(s_grid, 1, sGrid);
        shader.uniform4fv(s_proj, 1, sProj);
    }

    void releaseGL()
    {
        if (sVolume)
        {
            bind_untracked(FS_AP_UNIT_VOLUME, GL_TEXTURE_3D, 0);
        }
        release_textures();
    }
}
