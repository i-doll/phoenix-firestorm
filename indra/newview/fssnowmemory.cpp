/**
 * @file fssnowmemory.cpp
 * @brief Weather: lying snow, the memory of how deep the snow lies around the camera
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

#include "fssnowmemory.h"

#include "fsavatarweather.h"
#include "fsshelter.h"
#include "fssnowtrails.h"
#include "fsweather.h"
#include "fsweathermath.h"
#include "llagent.h"
#include "llglslshader.h"
#include "llglstates.h"
#include "llrender.h"
#include "llvertexbuffer.h"
#include "llviewerparcelmgr.h"
#include "llviewershadermgr.h"
#include "pipeline.h"

extern bool gCubeSnapshot;

LLRenderTarget* FSSnowMemory::current()
{
    return mValid && mMaps[mCurrent].isComplete() ? &mMaps[mCurrent] : nullptr;
}

void FSSnowMemory::release()
{
    mMaps[0].release();
    mMaps[1].release();
    mValid = false;
    mFailed = false;
    if (FSSnowTrails::instanceExists())
    {
        FSSnowTrails::instance().release(); // the trail map goes with the memory
    }
}

void FSSnowMemory::update(F32 dt)
{
    if (gCubeSnapshot)
    {
        return;
    }
    if (!mTeleport.connected())
    {
        // a real teleport (local ones too) forgets the cells, the snow trails and the avatars' snow and wetness; a region
        // crossing only shifts them
        mTeleport = LLViewerParcelMgr::getInstance()->setTeleportFinishedCallback([this](const LLVector3d&, const bool&)
        {
            clearCells();
            FSSnowTrails::instance().clear();
            FSAvatarWeather::instance().clear();
        });
    }

    const FSWeather& weather = FSWeather::instance();
    const bool snowing = weather.gathering(); // snow or dust falling, as FSWeather::update steps the level
    if (!weather.lyingSnow() || !(weather.snowLying() || snowing))
    {
        if (mMaps[0].isComplete() || mMaps[1].isComplete() || mFailed)
        {
            release();
        }
        return;
    }

    // No roof map (first frames, context loss, shader reload): not drawn, so nothing grows or melts
    FSShelterMap& shelter = FSShelterMap::instance();
    LLGLSLShader& program = gFSSnowMemoryProgram;
    LLVertexBuffer* screen_tri = gPipeline.mScreenTriangleVB;
    if (!shelter.target() || !program.isComplete() || !screen_tri || !gAgent.getRegion() || mFailed)
    {
        fsweathersnap::note(fsweathersnap::SNOW_MEMORY, !shelter.target() ? "held: no roof map" : "held: no program, region or memory", false);
        return;
    }

    if (!mMaps[0].isComplete() || !mMaps[1].isComplete())
    {
        release();
        if (!mMaps[0].allocate(RES, RES, GL_RG32F) || !mMaps[1].allocate(RES, RES, GL_RG32F))
        {
            LL_WARNS("FSWeather") << "Could not allocate the " << RES << "x" << RES << " snow memory" << LL_ENDL;
            release();
            mFailed = true;
            return;
        }
    }

    // The roof map's square, its corner on a grid of whole cells in global coordinates
    const F64 size = shelter.size();
    const F64 cell = size / RES;
    const LLVector2& centre = shelter.centre();
    const LLVector3d centre_global = gAgent.getPosGlobalFromAgent(LLVector3(centre.mV[VX], centre.mV[VY], 0.f));
    const S64 corner_x = (S64)floor((centre_global.mdV[VX] - 0.5 * size) / cell);
    const S64 corner_y = (S64)floor((centre_global.mdV[VY] - 0.5 * size) / cell);
    if (cell != mCell)
    {
        mValid = false; // the roof map changed size
        mCell = cell;
    }
    // Past the square either way, every cell is new: clamped so the shift stays small in F32
    const S64 shift_x = llclamp(corner_x - mCornerX, (S64)-RES, (S64)RES);
    const S64 shift_y = llclamp(corner_y - mCornerY, (S64)-RES, (S64)RES);
    mCornerX = corner_x;
    mCornerY = corner_y;
    // Agent z is global z (region origins sit at z 0), so the stored heights hold across a crossing
    const LLVector3 corner = gAgent.getPosAgentFromGlobal(LLVector3d((F64)corner_x * cell, (F64)corner_y * cell, 0.0));

    const fsweather::WindState& wind = weather.wind();
    const F32 wind_speed = wind.velocity.length();
    const LLVector2 wind_dir = wind_speed > 1e-4f ? wind.velocity * (1.f / wind_speed) : LLVector2(0.f, 0.f);
    // melts at the rate FSWeather::update melts the level (rain, sun, sand and wind: FSWeather::meltRate)
    const F32 melt_rate = weather.meltRate();

    static LLStaticHashedString s_prev("fs_snow_prev");
    static LLStaticHashedString s_corner("fs_snow_corner");
    static LLStaticHashedString s_shift("fs_snow_shift");
    static LLStaticHashedString s_step("fs_snow_step");
    static LLStaticHashedString s_wind("fs_snow_wind");

    LL_PROFILE_ZONE_SCOPED_CATEGORY_PIPELINE;
    LL_PROFILE_GPU_ZONE("snow memory");

    gGL.flush();
    LLGLDepthTest depth(GL_FALSE, GL_FALSE);
    LLGLDisable blend(GL_BLEND);
    LLGLDisable cull(GL_CULL_FACE);
    LLGLDisable scissor(GL_SCISSOR_TEST);
    gGL.setColorMask(true, true);

    LLRenderTarget& read = mMaps[mCurrent];
    LLRenderTarget& write = mMaps[1 - mCurrent];
    program.bind();
    write.bindTarget();
    read.bindTexture(0, 0, LLTexUnit::TFO_POINT);
    program.uniform1i(s_prev, 0);
    shelter.bindUniforms(program, 1);
    // The lee of what falls, as the roof map bakes it (FSWeather::slowFall: snow, dust and drizzle drift far; sleet and
    // hail fall fast, in rain's lee); without it each cell marches the map
    const bool slow = weather.slowFall();
    shelter.bindLee(program, 2, slow);
    program.uniform4f(s_corner, corner.mV[VX], corner.mV[VY], (F32)cell, mValid ? 1.f : 0.f);
    program.uniform2f(s_shift, (F32)shift_x, (F32)shift_y);
    // the build rate: sand builds slower than snow (FSWeather::lyingAmount); the melt rate a second once nothing falls
    // a script holding the level ("snowdepth"): no time passes for the cells, so they neither build nor melt
    const F32 step_dt = weather.snowLevelHeld() ? 0.f : dt;
    program.uniform4f(s_step, step_dt, snowing ? weather.lyingAmount() : weather.amount(), snowing ? 1.f : 0.f, melt_rate);
    program.uniform4f(s_wind, wind_dir.mV[VX], wind_dir.mV[VY], fsweather::windSlope(wind_speed, slow), weather.snowLevel());
    static LLStaticHashedString s_cap("fs_snow_cap");
    program.uniform1f(s_cap, weather.lyingCap()); // sleet's and hail's thin cover (fsweather::snowCellStep's cap)
    screen_tri->setBuffer();
    screen_tri->drawArrays(LLRender::TRIANGLES, 0, 3);
    write.flush();
    gGL.getTexUnit(2)->unbind(LLTexUnit::TT_TEXTURE);
    gGL.getTexUnit(1)->unbind(LLTexUnit::TT_TEXTURE);
    gGL.getTexUnit(0)->unbind(LLTexUnit::TT_TEXTURE);
    program.unbind();

    mCurrent = 1 - mCurrent;
    mValid = true;
    fsweathersnap::note(fsweathersnap::SNOW_MEMORY, "drawn", true);
}

void FSSnowMemory::bindUniforms(LLGLSLShader& shader, S32 unit)
{
    static LLStaticHashedString s_mem("fs_snow_mem");
    static LLStaticHashedString s_xform("fs_snow_mem_xform");
    static LLStaticHashedString s_general("fs_snow_general");

    shader.uniform1f(s_general, FSWeather::instance().snowLevel());
    LLRenderTarget* mem = current();
    if (unit < 0 || unit >= llmin(gGLManager.mNumTextureImageUnits, (S32)LL_NUM_TEXTURE_LAYERS))
    {
        LL_WARNS_ONCE("FSWeather") << "No texture unit left in " << shader.mName << " for the snow memory" << LL_ENDL;
        mem = nullptr;
    }
    else
    {
        shader.uniform1i(s_mem, unit); // always its own unit, so the sampler never shares one with another sampler
    }
    if (!mem)
    {
        shader.uniform4f(s_xform, 0.f, 0.f, 1.f, 0.f);
        return;
    }

    LLTexUnit* tex_unit = gGL.getTexUnit(unit);
    tex_unit->bind(mem);
    tex_unit->setTextureFilteringOption(LLTexUnit::TFO_BILINEAR);
    tex_unit->setTextureAddressMode(LLTexUnit::TAM_CLAMP);
    gGL.getTexUnit(0)->activate();

    // agent space now: the corner is global, so a region crossing since the draw moves it with the frame
    const LLVector3 corner = gAgent.getPosAgentFromGlobal(LLVector3d((F64)mCornerX * mCell, (F64)mCornerY * mCell, 0.0));
    shader.uniform4f(s_xform, corner.mV[VX], corner.mV[VY], (F32)(mCell * RES), 1.f);
}
