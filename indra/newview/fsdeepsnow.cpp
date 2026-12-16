/**
 * @file fsdeepsnow.cpp
 * @brief Weather: deep snow, a raised layer of lying snow around the user's avatar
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

#include "fsdeepsnow.h"

#include "fsrender/gbuffer/fsvrs.h"
#include "fsreversez.h"
#include "fsshelter.h"
#include "fssnowmemory.h"
#include "fssnowtrails.h"
#include "fsweather.h"
#include "llagent.h"
#include "llagentcamera.h"
#include "llappviewer.h"
#include "llframetimer.h"
#include "llgl.h"
#include "llglheaders.h"
#include "llglslshader.h"
#include "llglstates.h"
#include "llrender.h"
#include "llvertexbuffer.h"
#include "llviewercamera.h"
#include "llviewercontrol.h"
#include "llviewerregion.h"
#include "llviewershadermgr.h"
#include "llvlcomposition.h"
#include "llvoavatarself.h"
#include "pipeline.h"

#include "glm/gtc/type_ptr.hpp"

extern bool gCubeSnapshot; // llviewerdisplay.cpp

namespace
{
    // Deep snow carving (FSWeatherDeepSnowCarve): full out to the trails' range (FSSnowTrails::range, where the trail map's
    // prints have faded out), so the nodes draw no print anywhere they show; a print looked blurred on the coarser rings
    // and sharpened in steps as it came near. CARVE_FADE_M past the range the nodes would take over, with nothing left.
    constexpr F32 CARVE_FADE_M = 1.f;
    constexpr U32 CARVE_MIN_QUALITY = 2; // FSWeatherQuality: high only
}

void FSDeepSnow::update()
{
    // No cover whole anywhere near: the general level, with a margin, since the memory can run a little above it
    // (it holds while the roof map is gone and the general level melts, and steps once per tile in tiled snapshots).
    // Below 0.6 the memory's cells are at most transiently above 0.65, where the layer's thickness is still about 0.
    const FSWeather& weather = FSWeather::instance();
    // Weather: lying sand (mostly sand) has no deep layer, only the flat cover
    if (!weather.active() || !weather.lyingSnow() || !weather.deepSnow() || !weather.snowLying()
        || weather.snowLevel() <= 0.6f || weather.sand() > 0.5f)
    {
        fsweathersnap::note(fsweathersnap::DEEP_SNOW, "off (setting, lying level 0.6 or below, or sand)", false);
        if (mNodes.isComplete() || mVAO || mFailed)
        {
            release();
        }
        return;
    }

    // No roof map or snow memory (first frames, context loss, shader reload), no avatar in the world (logging in,
    // teleporting), or 2 bit G-buffer flags (no room for the deep snow mark): not drawn this frame
    FSShelterMap& shelter = FSShelterMap::instance();
    FSSnowMemory& memory = FSSnowMemory::instance();
    LLGLSLShader& program = gFSDeepSnowNodeProgram;
    LLVertexBuffer* screen_tri = gPipeline.mScreenTriangleVB;
    if (gCubeSnapshot || mFailed || !shelter.target() || !memory.current() || !program.isComplete()
        || !gFSDeepSnowProgram.isComplete() || !screen_tri || !LLRender::sGBufferNormHDR
        || !isAgentAvatarValid() || !gAgent.getRegion() || gAgent.getTeleportState() != LLAgent::TELEPORT_NONE)
    {
        fsweathersnap::note(fsweathersnap::DEEP_SNOW, (!shelter.target() || !memory.current()) ? "no roof map or snow memory"
                                                      : !LLRender::sGBufferNormHDR ? "G-buffer has no room for its mark"
                                                      : "not ready (program, avatar or teleport)", false);
        return;
    }

    const fsweather::DeepSnowGrid grid = fsweather::deepSnowGrid(weather.quality(), weather.deepSnowRange());
    // Inside both the roof map and the snow memory: the memory's square is the roof map's with its corner floored to
    // whole cells, so the roof map's square less one cell each side lies inside both. The grid reaches that far from
    // its centre (near the camera, on which the map is centred; see below), on the extension rings past the detail range.
    const F32 half = 0.5f * shelter.size() - shelter.size() / (F32)FSSnowMemory::RES;
    // Past it, the far roof map, when drawn, carries the layer on out to the range (it reaches that far from the camera
    // wherever the camera moved since its draw); without it the near maps' edge is as far as anything may lie
    const bool far_map = shelter.farValid() && grid.reach > half;
    const F32 outer = far_map ? llmax(half, llmin(grid.reach, FSShelterMap::farReach())) : half;
    const S32 extension = fsweather::deepSnowExtension(grid, outer);
    const S32 cells = grid.n + 2 * extension; // per side
    const U32 res = (U32)cells + 1;
    const U32 map_res = shelter.target()->getWidth();
    if (!mNodes.isComplete() || mNodes.getWidth() != res || !mVAO || mEdge.getWidth() != map_res)
    {
        release();
        glGenVertexArrays(1, &mVAO);
        if (!mVAO || !mNodes.allocate(res, res, GL_RGBA32F) || !mEnd.allocate(map_res, map_res, GL_R16F)
            || !mEdge.allocate(map_res, map_res, GL_R16F))
        {
            LL_WARNS("FSWeather") << "Could not allocate the " << res << "x" << res << " deep snow nodes or the "
                                  << map_res << "x" << map_res << " edge field" << LL_ENDL;
            release();
            mFailed = true;
            return;
        }
    }

    // The centre follows what the camera looks at, its focus (the avatar, or what the user cams to), and snaps in
    // global coordinates, so moving steps the whole grid one fine cell at a time. On the camera itself, orbiting around
    // the avatar slid the grid under the snow by metres and its edges along walls and drops shifted as they were
    // sampled again; around the focus the grid stays put while the camera orbits, and still follows a camera that
    // moves away. A far focus is held inside a square around the roof map's centre (DEEP_FOCUS_MAX m, or less for a
    // short reach or a small map), not a circle around the camera: the map's centre moves only when the map is
    // redrawn, so orbiting a far focus no longer swings the grid around. In mouselook the focus is a metre in front of
    // the camera and turns with it, so the camera itself is the centre there. The grid's far side may reach past the
    // roof map, where the nodes fade out before the maps end as everywhere. The grid draw and soften take this same
    // agent space centre.
    mGrid = grid;
    mExtension = extension;
    mOuter = outer;
    const LLVector3d camera_global = gAgent.getPosGlobalFromAgent(LLViewerCamera::getInstance()->getOrigin());
    LLVector3d target = gAgentCamera.cameraMouselook() ? camera_global : gAgentCamera.getFocusGlobal();
    {
        constexpr F64 DEEP_FOCUS_MAX = 10.0;
        const F64 box = llmin(DEEP_FOCUS_MAX, llmin(0.5 * (F64)grid.reach, 0.5 * (F64)half));
        const LLVector2& map_centre = shelter.centre();
        const LLVector3d map_global = gAgent.getPosGlobalFromAgent(LLVector3(map_centre.mV[VX], map_centre.mV[VY], 0.f));
        target.mdV[VX] = llclamp(target.mdV[VX], map_global.mdV[VX] - box, map_global.mdV[VX] + box);
        target.mdV[VY] = llclamp(target.mdV[VY], map_global.mdV[VY] - box, map_global.mdV[VY] + box);
        target.mdV[VZ] = camera_global.mdV[VZ]; // horizontally: the grid lies in xy
    }
    const LLVector3d centre_global = fsweather::deepSnowCentre(target, grid);
    mCentre = gAgent.getPosAgentFromGlobal(centre_global);
    mPhase[0] = fsweather::deepSnowPhase(centre_global.mdV[VX], grid);
    mPhase[1] = fsweather::deepSnowPhase(centre_global.mdV[VY], grid);
    const LLVector2& map_centre = shelter.centre();
    mMaps.set(map_centre.mV[VX] - half, map_centre.mV[VY] - half, map_centre.mV[VX] + half, map_centre.mV[VY] + half);
    if (far_map)
    {
        // a texel in from its edge, so the surface's bilinear taps stay inside
        const F32 far_half = 0.5f * shelter.farSize() - shelter.farSize() / (F32)FSShelterMap::FAR_RES;
        const LLVector2& far_centre = shelter.farCentre();
        mFar.set(far_centre.mV[VX] - far_half, far_centre.mV[VY] - far_half, far_centre.mV[VX] + far_half, far_centre.mV[VY] + far_half);
    }
    else
    {
        mFar.set(0.f, 0.f, 0.f, 0.f);
    }
    // The grid's square wholly outside the maps (the maps not yet re-centred under the camera): every node would be
    // invalid, so no node pass; mNodesFrame stays stale and render() draws nothing
    const LLVector4& reach_maps = far_map ? mFar : mMaps;
    if (mCentre.mV[VX] + outer <= reach_maps.mV[VX] || mCentre.mV[VX] - outer >= reach_maps.mV[VZ]
        || mCentre.mV[VY] + outer <= reach_maps.mV[VY] || mCentre.mV[VY] - outer >= reach_maps.mV[VW])
    {
        fsweathersnap::note(fsweathersnap::DEEP_SNOW, "grid outside the maps", false);
        return;
    }

    static LLStaticHashedString s_grid("fs_deep_grid");
    static LLStaticHashedString s_maps("fs_deep_maps");
    static LLStaticHashedString s_far("fs_deep_far");
    static LLStaticHashedString s_water("fs_snow_water_z");
    static LLStaticHashedString s_region_count("fs_snow_region_count");
    static LLStaticHashedString s_region_rect("fs_snow_region_rect");
    static LLStaticHashedString s_region_water("fs_snow_region_water");
    static LLStaticHashedString s_pass("fs_deep_pass");
    static LLStaticHashedString s_end("fs_deep_end");
    static LLStaticHashedString s_edge("fs_deep_edge");

    // Carving: the grid's fragments carve the near prints, so the nodes leave them out there (fs_deep_carve). Decided
    // here once a frame; render() draws with the carving program exactly when the nodes were drawn for it.
    static LLCachedControl<bool> carve_setting(gSavedSettings, "FSWeatherDeepSnowCarve", true);
    const bool carve = carve_setting && weather.quality() >= CARVE_MIN_QUALITY && gFSDeepSnowCarveProgram.isComplete()
                    && FSSnowTrails::instance().target() != nullptr;

    // FSPerfDeepSnowNodeRate: the nodes are baked again at most this many times a second while nothing they are placed
    // by changed: the grid's square, the maps' squares, the carving (with the camera it is centred on), a roof map or
    // trail map draw. Between bakes only
    // the snow memory moves (snow building up or melting, a few millimetres a second), which the nodes then show up
    // to one bake late; the layer's per pixel end and the carved prints read the memory and the trails live.
    // 0: baked every frame, as before.
    static LLCachedControl<F32> node_rate(gSavedSettings, "FSPerfDeepSnowNodeRate", 10.f);
    NodeKey key;
    key.mGeom[0] = mCentre.mV[VX];
    key.mGeom[1] = mCentre.mV[VY];
    key.mGeom[2] = mCentre.mV[VZ];
    key.mGeom[3] = mOuter;
    for (S32 i = 0; i < 4; ++i)
    {
        key.mGeom[4 + i] = mMaps.mV[i];
        key.mGeom[8 + i] = mFar.mV[i];
    }
    key.mGeom[12] = gAgent.getRegion()->getWaterHeight();
    if (carve)
    {
        const LLVector3 cam = LLViewerCamera::getInstance()->getOrigin();
        key.mGeom[13] = cam.mV[VX];
        key.mGeom[14] = cam.mV[VY];
        key.mGeom[15] = FSSnowTrails::range();
    }
    key.mSerial[0] = shelter.drawSerial();
    key.mSerial[1] = FSSnowTrails::instance().drawSerial();
    key.mSerial[2] = (U32)cells;
    key.mSerial[3] = carve ? 1 : 0;
    const F64 now = LLFrameTimer::getElapsedSeconds();
    if (node_rate > 0.f && mNodesFrame != 0 && mNodesFrame + 1 == gFrameCount && carve == mCarve
        && now - mNodesBaked < 1.0 / (F64)node_rate && std::memcmp(&key, &mNodesKey, sizeof(NodeKey)) == 0)
    {
        mNodesFrame = gFrameCount; // last bake's nodes stand for this frame
        fsweathersnap::note(fsweathersnap::DEEP_SNOW, "nodes kept from the last bake, layer not drawn yet", false);
        return;
    }
    mNodesKey = key;
    mNodesBaked = now;
    mCarve = carve;

    LL_PROFILE_ZONE_SCOPED_CATEGORY_PIPELINE;
    LL_PROFILE_GPU_ZONE("deep snow nodes");

    gGL.flush();
    LLGLDepthTest depth(GL_FALSE, GL_FALSE);
    LLGLDisable blend(GL_BLEND);
    LLGLDisable cull(GL_CULL_FACE);
    LLGLDisable scissor(GL_SCISSOR_TEST);
    gGL.setColorMask(true, true);

    program.bind();
    shelter.bindUniforms(program, 0);
    memory.bindUniforms(program, 1);
    FSSnowTrails::instance().bindUniforms(program, 2); // no trail map: fs_trail_rect.w 0, the layer unpressed
    bindCarve(program);
    program.uniform4f(s_grid, mCentre.mV[VX], mCentre.mV[VY], mOuter, (F32)cells);
    bindLattice(program);
    program.uniform4f(s_maps, mMaps.mV[VX], mMaps.mV[VY], mMaps.mV[VZ], mMaps.mV[VW]);
    program.uniform4f(s_far, mFar.mV[VX], mFar.mV[VY], mFar.mV[VZ], mFar.mV[VW]);
    shelter.bindFarUniforms(program, 5, 0); // the surface past the near map; none: the sampler on the near map's unit
    program.uniform1f(s_water, gAgent.getRegion()->getWaterHeight()); // outside every listed region
    fs_bind_region_waters(program, s_region_count, s_region_rect, s_region_water);
    screen_tri->setBuffer();
    {
        // the edge field at the roof map's texels: the end mask, then the distance from it
        LL_PROFILE_GPU_ZONE("deep snow edge field");
        // only the texels the nodes and the grid's fragments read (the grid's square, a texel more for the bilinear
        // reads), and the end mask 4 more for the blur: the map's corners through its own matrix, so its axes' signs
        // need not be known
        const glm::mat4& to_map = shelter.worldToMap();
        // the lattice's outermost nodes, which may lie a little past the far reach (as bindLattice gives them)
        const S32 half_n = std::max(grid.n, 2) / 2;
        F32 extent = mOuter;
        for (S32 a = 0; a < 2; ++a)
        {
            for (S32 m : { -half_n - extension, half_n + extension })
            {
                extent = std::max(extent, std::fabs(fsweather::deepSnowAxis(m, mPhase[a], half_n))
                                              * fsweather::deepSnowFineCell(grid));
            }
        }
        auto texel_rect = [&](F32 margin_texels)
        {
            const F32 out = extent + (margin_texels + 1.f) * shelter.size() / (F32)map_res;
            glm::vec4 a = to_map * glm::vec4(mCentre.mV[VX] - out, mCentre.mV[VY] - out, 0.f, 1.f);
            glm::vec4 b = to_map * glm::vec4(mCentre.mV[VX] + out, mCentre.mV[VY] + out, 0.f, 1.f);
            const F32 x0 = (std::min(a.x, b.x) * 0.5f + 0.5f) * map_res, x1 = (std::max(a.x, b.x) * 0.5f + 0.5f) * map_res;
            const F32 y0 = (std::min(a.y, b.y) * 0.5f + 0.5f) * map_res, y1 = (std::max(a.y, b.y) * 0.5f + 0.5f) * map_res;
            const S32 l = llclamp((S32)std::floor(x0), 0, (S32)map_res), r = llclamp((S32)std::ceil(x1), 0, (S32)map_res);
            const S32 d = llclamp((S32)std::floor(y0), 0, (S32)map_res), u = llclamp((S32)std::ceil(y1), 0, (S32)map_res);
            glScissor(l, d, r - l, u - d);
        };
        LLGLEnable scissor(GL_SCISSOR_TEST);
        program.uniform1i(s_pass, 0);
        mEnd.bindTarget();
        texel_rect(5.f); // the blur's 4, and one for the field's own reach
        screen_tri->drawArrays(LLRender::TRIANGLES, 0, 3);
        mEnd.flush();
        LLTexUnit* end_unit = gGL.getTexUnit(3);
        end_unit->bind(&mEnd);
        end_unit->setTextureFilteringOption(LLTexUnit::TFO_POINT); // texelFetch only
        end_unit->setTextureAddressMode(LLTexUnit::TAM_CLAMP);
        program.uniform1i(s_end, 3);
        program.uniform1i(s_pass, 1);
        mEdge.bindTarget();
        texel_rect(1.f);
        screen_tri->drawArrays(LLRender::TRIANGLES, 0, 3);
        mEdge.flush();
        end_unit->unbind(LLTexUnit::TT_TEXTURE);
    }
    LLTexUnit* edge_unit = gGL.getTexUnit(4);
    edge_unit->bind(&mEdge);
    edge_unit->setTextureFilteringOption(LLTexUnit::TFO_BILINEAR);
    edge_unit->setTextureAddressMode(LLTexUnit::TAM_CLAMP);
    program.uniform1i(s_edge, 4);
    program.uniform1i(s_pass, 2);
    mNodes.bindTarget();
    screen_tri->drawArrays(LLRender::TRIANGLES, 0, 3);
    mNodes.flush();
    edge_unit->unbind(LLTexUnit::TT_TEXTURE);
    gGL.getTexUnit(5)->unbind(LLTexUnit::TT_TEXTURE);
    gGL.getTexUnit(2)->unbind(LLTexUnit::TT_TEXTURE);
    gGL.getTexUnit(1)->unbind(LLTexUnit::TT_TEXTURE);
    gGL.getTexUnit(0)->unbind(LLTexUnit::TT_TEXTURE);
    program.unbind();

    mNodesFrame = gFrameCount;
    fsweathersnap::note(fsweathersnap::DEEP_SNOW, "nodes drawn, layer not drawn yet", false);
}

void FSDeepSnow::render(LLCamera& camera)
{
    // the carving program exactly when this frame's nodes left the near prints to it
    LLGLSLShader& program = mCarve && gFSDeepSnowCarveProgram.isComplete() ? gFSDeepSnowCarveProgram : gFSDeepSnowProgram;
    if (mNodesFrame != gFrameCount || !mNodes.isComplete() || !mVAO || !program.isComplete()
        || &camera != LLViewerCamera::getInstance() || LLViewerCamera::sCurCameraID != LLViewerCamera::CAMERA_WORLD
        || gCubeSnapshot || LLPipeline::sShadowRender || LLPipeline::sShelterRender || LLPipeline::sReflectionRender
        || LLPipeline::sImpostorRender || LLPipeline::sRenderingHUDs)
    {
        return;
    }

    static LLStaticHashedString s_nodes("fs_deep_nodes");
    static LLStaticHashedString s_grid("fs_deep_grid");
    static LLStaticHashedString s_cam("fs_deep_cam");
    static LLStaticHashedString s_view_rot("fs_deep_view_rot");
    static LLStaticHashedString s_proj("fs_deep_proj");
    static LLStaticHashedString s_pbr("fs_deep_pbr");
    static LLStaticHashedString s_below("fs_deep_below");
    static LLStaticHashedString s_below_on("fs_deep_below_on");
    static LLStaticHashedString s_maps("fs_deep_maps");
    static LLStaticHashedString s_edge("fs_deep_edge");

    LL_PROFILE_ZONE_SCOPED_CATEGORY_PIPELINE;
    LL_PROFILE_GPU_ZONE("deep snow");

    // Vertices relative to the camera, turned by the view's rotation only: agent space metres stay small in F32
    const LLVector3 cam = LLViewerCamera::getInstance()->getOrigin();
    const glm::mat4 view_rot = glm::mat4(glm::mat3(get_current_modelview()));
    const glm::mat4 proj = FSReverseZ::rasterProjection(get_current_projection());

    gGL.flush();
    LLVertexBuffer::unbind();
    const bool below = copyBelow();
    LLGLDepthTest depth(GL_TRUE, GL_TRUE, GL_LEQUAL);
    LLGLDisable cull(GL_CULL_FACE); // seen from below through glass floors; the rings decide the triangles' order
    LLGLDisable blend(GL_BLEND);
    gGL.setColorMask(true, true); // the G-buffer's alpha channels carry data (the normal's flag)

    program.bind();
    LLTexUnit* unit = gGL.getTexUnit(0);
    unit->bind(&mNodes);
    unit->setTextureFilteringOption(LLTexUnit::TFO_POINT); // texelFetch only
    unit->setTextureAddressMode(LLTexUnit::TAM_CLAMP);
    program.uniform1i(s_nodes, 0);
    const S32 cells = mGrid.n + 2 * mExtension; // per side
    program.uniform4f(s_grid, mCentre.mV[VX], mCentre.mV[VY], mOuter, (F32)cells);
    bindLattice(program);
    program.uniform3fv(s_cam, 1, cam.mV);
    program.uniformMatrix4fv(s_view_rot, 1, GL_FALSE, glm::value_ptr(view_rot));
    program.uniformMatrix4fv(s_proj, 1, GL_FALSE, glm::value_ptr(proj));
    // Each pixel is written as the surface below it writes itself, PBR or legacy, from the copied flag, so soften
    // lights the layer as it lights the flat cover around it (a PBR floor on legacy terrain too). Where the copy holds
    // no surface (or there is none) the terrain decides, PBR or legacy as LLDrawPoolTerrain::renderFullShader tests.
    LLTexUnit* below_unit = gGL.getTexUnit(1);
    if (below)
    {
        below_unit->bind(&mBelow);
        below_unit->setTextureFilteringOption(LLTexUnit::TFO_POINT); // texelFetch only
        program.uniform1i(s_below, 1);
    }
    program.uniform1f(s_below_on, below ? 1.f : 0.f);
    // the layer's end is cut per pixel on the memory's level, as soften reads it for the flat cover
    FSSnowMemory::instance().bindUniforms(program, 2);
    // and where something stands above it on the roof map (as the flat cover ends), and where the fade reaches 0
    FSShelterMap::instance().bindUniforms(program, 3);
    // the region's global origin, wrapped, for the world-fixed wobble of that test (fs_shelter_warp), as the flat
    // cover takes it (fs_bind_rain_ground), so both end on the same line
    static LLStaticHashedString s_rain_offset("fs_rain_offset");
    const LLVector2 rain_offset = FSWeather::instance().rainOffset();
    program.uniform2f(s_rain_offset, rain_offset.mV[VX], rain_offset.mV[VY]);
    program.uniform4f(s_maps, mMaps.mV[VX], mMaps.mV[VY], mMaps.mV[VZ], mMaps.mV[VW]);
    // carving: the trail map (its own unit) and the fade; the plain program declares neither
    const bool carve = &program == &gFSDeepSnowCarveProgram;
    if (carve)
    {
        FSSnowTrails::instance().bindUniforms(program, 5);
        bindCarve(program);
    }
    // past the near map, the far map's square for the fade, and the far map itself: the fragments end the layer per
    // pixel there too, where the ground is too steep for it and where it floats over the ground (fsDeepSnowF.glsl).
    // Without the far map (none drawn, no unit) its sampler goes on the near map's unit and fs_shelter_far_range is 0.
    static LLStaticHashedString s_far("fs_deep_far");
    program.uniform4f(s_far, mFar.mV[VX], mFar.mV[VY], mFar.mV[VZ], mFar.mV[VW]);
    const bool far_bound = FSShelterMap::instance().bindFarUniforms(program, 6, 3);
    // and on the edge field's 0 contour (update())
    LLTexUnit* edge_unit = gGL.getTexUnit(4);
    edge_unit->bind(&mEdge);
    edge_unit->setTextureFilteringOption(LLTexUnit::TFO_BILINEAR);
    edge_unit->setTextureAddressMode(LLTexUnit::TAM_CLAMP);
    program.uniform1i(s_edge, 4);
    LLViewerRegion* region = gAgent.getRegion();
    LLVLComposition* comp = region ? region->getComposition() : nullptr;
    const bool pbr_terrain = gLocalTerrainMaterials.makeMaterialsReady(false, false)
        || (comp && comp->getMaterialType() != LLTerrainMaterials::Type::TEXTURE);
    program.uniform1f(s_pbr, pbr_terrain ? 1.f : 0.f);
    static S32 s_logged_pbr = -1;
    if (s_logged_pbr != (S32)pbr_terrain)
    {
        s_logged_pbr = (S32)pbr_terrain;
        LL_INFOS("FSWeather") << "Deep snow over no surface written as " << (pbr_terrain ? "PBR" : "legacy") << " terrain"
                              << LL_ENDL;
    }

    // An empty vertex array object of its own: the global one may hold enabled arrays of some other buffer.
    // The global object goes back afterwards, known by name: asking GL for the binding stalls on the GL stream.
    LLVertexBuffer::fsUseDefaultVAO(); // the trackers then agree with what is bound after the draw
    glBindVertexArray(mVAO);
    // full rate: a coarse block (FSRenderVRS) takes its discards at the block's centre, outside the triangle at its
    // edges, and left dashed holes along them
    const bool vrs_paused = FSVRS::pauseGBuffer();
    glDrawArrays(GL_TRIANGLES, 0, (GLsizei)(cells * cells * 6));
    if (vrs_paused)
    {
        FSVRS::resumeGBuffer();
    }
    glBindVertexArray(LLVertexBuffer::fsDefaultVAO());

    edge_unit->unbind(LLTexUnit::TT_TEXTURE);
    if (far_bound)
    {
        gGL.getTexUnit(6)->unbind(LLTexUnit::TT_TEXTURE);
    }
    if (carve)
    {
        gGL.getTexUnit(5)->unbind(LLTexUnit::TT_TEXTURE);
    }
    gGL.getTexUnit(3)->unbind(LLTexUnit::TT_TEXTURE);
    gGL.getTexUnit(2)->unbind(LLTexUnit::TT_TEXTURE);
    if (below)
    {
        below_unit->unbind(LLTexUnit::TT_TEXTURE);
    }
    unit->unbind(LLTexUnit::TT_TEXTURE);
    program.unbind();

    mDrawnFrame = gFrameCount;
    fsweathersnap::note(fsweathersnap::DEEP_SNOW, "drawn", true);
}

bool FSDeepSnow::copyBelow()
{
    LLRenderTarget* gbuffer = LLRenderTarget::getCurrentBoundTarget();
    if (!gbuffer || gbuffer->getNumTextures() < 3 || !gbuffer->getFSInternalFormat(2))
    {
        return false;
    }
    const U32 w = gbuffer->getWidth();
    const U32 h = gbuffer->getHeight();
    const U32 format = gbuffer->getFSInternalFormat(2); // RGBA16 with the HDR G-buffer, which deep snow needs
    if (mBelow.getWidth() != w || mBelow.getHeight() != h || mBelow.getFSInternalFormat(0) != format)
    {
        mBelow.release();
        if (!mBelow.allocate(w, h, format))
        {
            return false;
        }
    }
    LL_PROFILE_GPU_ZONE("deep snow below");
    const U32 gbuffer_fbo = LLRenderTarget::sCurFBO;
    mBelow.bindTarget(); // sets sCurFBO to its own
    const U32 below_fbo = LLRenderTarget::sCurFBO;
    glBindFramebuffer(GL_READ_FRAMEBUFFER, gbuffer_fbo);
    glReadBuffer(GL_COLOR_ATTACHMENT2);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, below_fbo);
    glBlitFramebuffer(0, 0, w, h, 0, 0, w, h, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    glReadBuffer(GL_COLOR_ATTACHMENT0); // the read buffer belongs to the G-buffer's framebuffer: back to its default
    glBindFramebuffer(GL_FRAMEBUFFER, below_fbo);
    mBelow.flush(); // binds the G-buffer again with its draw buffers and its whole viewport (no glGet: it stalls on the GL stream)
    return true;
}

bool FSDeepSnow::active() const
{
    return mDrawnFrame != 0 && mDrawnFrame == gFrameCount;
}

void FSDeepSnow::bindUniforms(LLGLSLShader& shader)
{
    static LLStaticHashedString s_rect("fs_deep_rect");
    static LLStaticHashedString s_maps("fs_deep_maps");
    static LLStaticHashedString s_far("fs_deep_far");
    const bool on = active();
    shader.uniform4f(s_rect, mCentre.mV[VX], mCentre.mV[VY], on ? mOuter : 1.f, on ? 1.f : 0.f);
    shader.uniform4f(s_maps, mMaps.mV[VX], mMaps.mV[VY], mMaps.mV[VZ], mMaps.mV[VW]);
    shader.uniform4f(s_far, mFar.mV[VX], mFar.mV[VY], mFar.mV[VZ], mFar.mV[VW]);
    bindLattice(shader);
}

void FSDeepSnow::bindCarve(LLGLSLShader& shader) const
{
    static LLStaticHashedString s_carve("fs_deep_carve");
    const LLVector3 cam = LLViewerCamera::getInstance()->getOrigin();
    const F32 reach = FSSnowTrails::range();
    shader.uniform4f(s_carve, cam.mV[VX], cam.mV[VY], reach, mCarve ? reach + CARVE_FADE_M : 0.f);
}

void FSDeepSnow::bindLattice(LLGLSLShader& shader) const
{
    static LLStaticHashedString s_lattice("fs_deep_lattice");
    shader.uniform4f(s_lattice, 0.5f * (F32)std::max(mGrid.n, 2), (F32)mPhase[0], (F32)mPhase[1],
                     mGrid.n > 0 ? fsweather::deepSnowFineCell(mGrid) : 1.f);
    static LLStaticHashedString s_extent("fs_deep_extent");
    shader.uniform2f(s_extent, (F32)mExtension, mOuter);
}

void FSDeepSnow::release()
{
    mNodes.release();
    mEnd.release();
    mEdge.release();
    mBelow.release();
    if (mVAO)
    {
        glDeleteVertexArrays(1, &mVAO);
        mVAO = 0;
    }
    mFailed = false;
    mNodesFrame = 0;
    mDrawnFrame = 0;
    mCarve = false;
}
