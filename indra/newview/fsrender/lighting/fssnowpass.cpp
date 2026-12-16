/**
 * @file fssnowpass.cpp
 * @brief Weather: the rain's and the lying cover's material change, worked out once per pixel before the lighting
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

#include "fsrender/lighting/fssnowpass.h"

#include "fsrender/avatars/fsavatarocclusion.h"
#include "fsrender/core/fsshaderprograms.h"
#include "fsrender/core/pipeline_internal.h"
#include "fsprecipitation.h" // the G-buffer's camera for the pass
#include "fsshelter.h"
#include "fsweather.h"
#include "llappviewer.h" // gFrameCount
#include "llenvironment.h"
#include "llgl.h"
#include "llglheaders.h"
#include "llglslshader.h"
#include "llglstates.h"
#include "llrender.h"
#include "llshadermgr.h"
#include "llvertexbuffer.h"
#include "pipeline.h"

FSSnowPass::Slot* FSSnowPass::slotFor(const LLRenderTarget& gbuffer)
{
    const U32 w = gbuffer.getWidth();
    const U32 h = gbuffer.getHeight();
    Slot* slot = nullptr;
    for (Slot& s : mSlots)
    {
        if (s.mKey == &gbuffer)
        {
            slot = &s;
            break;
        }
    }
    if (!slot)
    {
        for (Slot& s : mSlots)
        {
            if (!s.mKey)
            {
                slot = &s;
                break;
            }
        }
    }
    if (!slot)
    {
        return nullptr; // a fourth G-buffer: none is drawn into in one frame today
    }
    if (slot->mKey == &gbuffer && slot->mLayer.isComplete() && slot->mLayer.getWidth() == w && slot->mLayer.getHeight() == h)
    {
        return slot;
    }
    if (slot->mKey == &gbuffer && slot->mFailedWidth == w && slot->mFailedHeight == h)
    {
        return nullptr; // failed at this size for this G-buffer: tried again when its size changes
    }

    slot->mLayer.release();
    slot->mKey = &gbuffer;
    slot->mFailedWidth = 0;
    slot->mFailedHeight = 0;
    mAllocated = true;
    // The colour and roughness in 8 bits; the normal and the four amounts in 16 bit channels (two bytes packed in
    // each of z and w, fsWeatherLayerF.glsl fs_wx_pack2). Formats every GL 4 driver renders to.
    const bool ok = slot->mLayer.allocate(w, h, GL_RGBA8) && slot->mLayer.addColorAttachment(GL_RGBA16);
    if (!ok)
    {
        LL_WARNS("FSWeather") << "Could not allocate the weather's " << w << "x" << h
                              << " ground layer: no rain or snow on the ground in this view until its size changes" << LL_ENDL;
        // only this slot goes: the other views' layers stay, and the slot keeps its key so the failed size is
        // remembered for this G-buffer
        slot->mLayer.release();
        slot->mFailedWidth = w;
        slot->mFailedHeight = h;
        return nullptr;
    }
    return slot;
}

void FSSnowPass::renderBeforeSSR(LLVertexBuffer* screen_tri)
{
    render(screen_tri);
    mEarlyKey = gPipeline.mRT ? &gPipeline.mRT->deferredScreen : nullptr;
    mEarlyFrame = gFrameCount;
}

void FSSnowPass::renderEarly(LLVertexBuffer* screen_tri)
{
    const bool drawn = mEarlyKey && mEarlyFrame == gFrameCount && gPipeline.mRT && mEarlyKey == &gPipeline.mRT->deferredScreen;
    if (!drawn)
    {
        renderBeforeSSR(screen_tri);
    }
}

void FSSnowPass::render(LLVertexBuffer* screen_tri)
{
    // drawn already this frame, before the screen-space reflections' trace, over this same G-buffer: kept as it is
    const bool early = mEarlyKey && mEarlyFrame == gFrameCount && gPipeline.mRT && mEarlyKey == &gPipeline.mRT->deferredScreen;
    mEarlyKey = nullptr;
    if (early)
    {
        return;
    }
    mActive = nullptr;
    // the snapshot diagnostic (fsweathersnap): the main view's pass only, not probe faces or mirrors
    const bool log_view = fsweathersnap::recording() && !gCubeSnapshot && gPipeline.mRT == &gPipeline.mMainRT;
    const FSWeather& weather = FSWeather::instance();
    const bool snow = weather.snowLying() && weather.lyingSnow();
    const bool wet = weather.groundActive() && weather.wetGround();
    if (!snow && !wet)
    {
        if (log_view)
        {
            fsweathersnap::note(fsweathersnap::GROUND, "dry and bare", false);
        }
        if (mAllocated)
        {
            release();
        }
        return;
    }
    LLGLSLShader& program = gFSSnowPassProgram;
    if (!program.isComplete() || !screen_tri || !gPipeline.mRT)
    {
        if (log_view)
        {
            fsweathersnap::note(fsweathersnap::GROUND, "program not complete", false);
        }
        return;
    }
    const LLRenderTarget& gbuffer = gPipeline.mRT->deferredScreen;
    if (log_view)
    {
        fsweathersnap::noteTarget(gbuffer.getWidth(), gbuffer.getHeight());
    }
    LL_PROFILE_ZONE_SCOPED_CATEGORY_PIPELINE;

    // The layer is made ready before the program and its maps are bound: allocating a render target binds its new
    // textures on unit 0, over the G-buffer map the program reads there. Allocated after the binds (the first frame at
    // a new G-buffer size, so the first frame of every snapshot), the layer was drawn from that empty texture and came
    // out blank: no puddles, wet ground or snow cover in the saved picture.
    // After a long run with nothing to draw the layers are released (IDLE_RELEASE_FRAMES) and not allocated again
    // until a frame draws: that frame goes without the layer, the next allocates it.
    Slot* ready = mIdleFrames < IDLE_RELEASE_FRAMES ? slotFor(gbuffer) : nullptr;

    // positions from the depth (inv_proj) and to agent space (fs_rain_inv_view) with the camera the G-buffer was drawn
    // with, whatever the passes between left in the GL matrices
    const FSPrecipitation::SceneCameraScope scene_camera(log_view ? "ground layer" : "ground layer (other view)");
    gPipeline.bindDeferredShader(program);
    // the maps, the levels, the inverse view, deep snow and the cheap cover in probe faces, as the sun pass took them
    const bool draws = fs_bind_rain_ground(program, -1, fs_snow_has_units(program, -1, 3), fs_snow_has_units(program, -1, 4));
    // the far roof map on the unit after the roof map's four (the snow's three, the trails or puddle ripples): the
    // ground's weather beyond the near map (FSShelterMap's far map, fsDeepSnowUtilF.glsl); none in probe captures,
    // whose faces are small and blurred
    if (draws && !gCubeSnapshot)
    {
        FSShelterMap::instance().bindFarUniforms(program, program.mActiveTextureChannels + 5,
                                                 program.getTextureChannel(LLShaderMgr::DEFERRED_DEPTH));
    }
    Slot* slot = draws ? ready : nullptr;
    // Nothing to draw for a while (the roof map or the snow memory not there): the layers are released rather than
    // held for a draw that may not come
    mIdleFrames = draws ? 0 : llmin(mIdleFrames + 1, IDLE_RELEASE_FRAMES);
    if (mIdleFrames >= IDLE_RELEASE_FRAMES && mAllocated)
    {
        release();
        mIdleFrames = IDLE_RELEASE_FRAMES; // release() reset it: stay idle until a frame draws
    }
    if (log_view)
    {
        fsweathersnap::note(fsweathersnap::GROUND, !draws ? "nothing to draw (no roof map, or snow memory or its textures not ready)"
                                                   : slot ? "drawn" : "no layer (allocation failed or no slot)", slot != nullptr);
    }
    if (slot)
    {
        LL_PROFILE_GPU_ZONE("weather ground layer");
        FSAvatarOcclusion::bind(program); // the capsules the cover stays off
        static LLStaticHashedString s_sand("fs_snow_sand");
        program.uniform1f(s_sand, weather.sand()); // Weather: the cover's material, snow or sand (fsSnowCoverF.glsl)
        // The height of the sun, or of the moon while the sun is down (agent space z of its direction): at a low light
        // the snow's detail normal is flattened a little (fsSnowCoverF.glsl fs_snow_layer). Ideas from i-doll's weather
        // work (https://github.com/i-doll/phoenix-firestorm, feat/weather).
        static LLStaticHashedString s_light_z("fs_snow_light_z");
        LLEnvironment& environment = LLEnvironment::instance();
        const LLVector3 light = environment.getIsSunUp() ? environment.getSunDirection() : environment.getMoonDirection();
        program.uniform1f(s_light_z, llclamp(light.mV[VZ], 0.f, 1.f));
        // and its whole direction, for the snow trails' own soft shadow toward the light (fsSnowCoverF.glsl)
        static LLStaticHashedString s_light_dir("fs_snow_light_dir");
        LLVector3 light_dir = light;
        if (light_dir.normalize() <= 0.f)
        {
            light_dir.setVec(0.f, 0.f, 1.f); // no direction: straight up, which casts no trail shadow
        }
        program.uniform3f(s_light_dir, light_dir.mV[VX], light_dir.mV[VY], light_dir.mV[VZ]);
        // The tint (FSWeatherTint): the lying cover in its colour and the puddles' faint film (fsSnowPassF.glsl), zeros
        // with no tint. Ideas from i-doll's weather work (https://github.com/i-doll/phoenix-firestorm, feat/weather).
        static LLStaticHashedString s_tint_cover("fs_tint_cover");
        static LLStaticHashedString s_tint_puddle("fs_tint_puddle");
        const fsweather::WeatherTint& tint = weather.tint();
        program.uniform4f(s_tint_cover, tint.cover.mV[VX], tint.cover.mV[VY], tint.cover.mV[VZ], tint.cover_amount);
        program.uniform4f(s_tint_puddle, tint.puddle.mV[VX], tint.puddle.mV[VY], tint.puddle.mV[VZ], tint.puddle_amount);

        gGL.flush();
        LLGLDepthTest depth(GL_FALSE, GL_FALSE);
        LLGLDisable blend(GL_BLEND);
        LLGLDisable scissor(GL_SCISSOR_TEST);
        gGL.setColorMask(true, true);

        slot->mLayer.bindTarget();
        // only the amounts are cleared: the colour is read only where the cover is above 0, which the pass wrote
        static const GLfloat zero[4] = { 0.f, 0.f, 0.f, 0.f };
        glClearBufferfv(GL_COLOR, 1, zero);
        screen_tri->setBuffer();
        screen_tri->drawArrays(LLRender::TRIANGLES, 0, 3);
        slot->mLayer.flush();
        mActive = slot;
    }
    gPipeline.unbindDeferredShader(program);
}

namespace
{
// the readers' layer uniforms (fsWeatherLayerF.glsl), built on first use
const LLStaticHashedString& layer_c_name()
{
    static LLStaticHashedString s("fs_wx_layer_c");
    return s;
}
const LLStaticHashedString& layer_m_name()
{
    static LLStaticHashedString s("fs_wx_layer_m");
    return s;
}
const LLStaticHashedString& layer_on_name()
{
    static LLStaticHashedString s("fs_wx_on");
    return s;
}
}

bool FSSnowPass::bindLayer(LLGLSLShader& shader, S32 unit)
{
    if (!mActive)
    {
        return false;
    }
    mActive->mLayer.bindTexture(0, unit, LLTexUnit::TFO_POINT);
    mActive->mLayer.bindTexture(1, unit + 1, LLTexUnit::TFO_POINT);
    shader.uniform1i(layer_c_name(), unit);
    shader.uniform1i(layer_m_name(), unit + 1);
    shader.uniform1f(layer_on_name(), 1.f);
    gGL.getTexUnit(0)->activate();
    return true;
}

void FSSnowPass::unbindLayer(LLGLSLShader& shader, S32 unit)
{
    shader.uniform1i(layer_c_name(), unit);
    shader.uniform1i(layer_m_name(), unit);
    shader.uniform1f(layer_on_name(), 0.f);
}

void FSSnowPass::bindLight(LLGLSLShader& shader)
{
    if (shader.getUniformLocation(layer_m_name()) < 0)
    {
        return; // built without the weather (FS_WEATHER), or the layer read compiled away
    }
    // past the program's own units and the extra ones the clustered lights (buffers, shadow cubes) and the projector
    // shadows take (fsclusteredlights.cpp, pipeline_spotshadows.cpp: at most three)
    const S32 unit = shader.mActiveTextureChannels + 3;
    const S32 limit = llmin(gGLManager.mNumTextureImageUnits, (S32)LL_NUM_TEXTURE_LAYERS);
    const bool room = unit + 1 < limit;
    if (mActive && !room)
    {
        LL_WARNS_ONCE("FSWeather") << shader.mName << " has no texture units left for the weather's ground layer: lamps light the dry ground" << LL_ENDL;
    }
    if (!room || !bindLayer(shader, unit))
    {
        const S32 depth_unit = shader.getTextureChannel(LLShaderMgr::DEFERRED_DEPTH);
        unbindLayer(shader, depth_unit >= 0 ? depth_unit : 0);
    }
}

void FSSnowPass::endLighting()
{
    mActive = nullptr;
    mEarlyKey = nullptr;
}

void FSSnowPass::release()
{
    for (Slot& s : mSlots)
    {
        s.mLayer.release();
        s.mKey = nullptr;
        s.mFailedWidth = 0;
        s.mFailedHeight = 0;
    }
    mActive = nullptr;
    mEarlyKey = nullptr;
    mIdleFrames = 0;
    mAllocated = false;
}
