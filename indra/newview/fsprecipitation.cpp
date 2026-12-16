/**
 * @file fsprecipitation.cpp
 * @brief Weather: the rain and snow draw pass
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

#include "fsprecipitation.h"
#include "fsrender/post/fsfsr.h"
#include "fsrender/core/fsframehooks.h" // Weather: lens drops
#include "fsrender/core/fsgpu.h"

#include "fsavatarweather.h" // Weather: fs_weather_ray_hit, the lens drops' cover
#include "fsreversez.h"
#include "fsshelter.h"
#include "fsthunder.h" // Weather: lightning bolts
#include "fsweather.h"
#include "fsweathermath.h"
#include "llagent.h"
#include "llappviewer.h" // gFrameIntervalSeconds
#include "llframetimer.h"
#include "llenvironment.h"
#include "llglslshader.h"
#include "llglstates.h"
#include "llrender.h"
#include "llvertexbuffer.h"
#include "llviewercamera.h"
#include "llviewercontrol.h"
#include "llviewershadermgr.h"
#include "llviewerregion.h" // Weather: the fog layer's base
#include "llviewerwindow.h" // gViewerWindow: the drops' pixel size in large snapshots
#include "llvoavatar.h" // Weather: breath vapour
#include "llworld.h"
#include "pipeline.h"
#include "v4math.h"

#include "glm/gtc/type_ptr.hpp"

#include <algorithm>
#include <cmath>
#include <unordered_map>

extern bool gCubeSnapshot;
extern bool gSnapshot; // Weather: snapshots draw the lens as it stands
extern bool gSnapshotNoPost; // llviewerdisplay.cpp: a snapshot without post effects, no lens either

namespace
{
    // The quad every drop is drawn from: x across, y along, triangle strip order
    LLPointer<LLVertexBuffer> sQuad;

    const F32 BOX[3] = { 44.f, 44.f, 30.f };
    const F32 FULL_COUNT = 135000.f; // amount 1 at high quality; tested in-world as heavy enough
    const F64 SPLASH_BOX = 36.0; // metres; SPLASH_BOX in fsPrecipitationV.glsl
    const F32 SPLASH_FULL_SPOTS = 4000.f; // amount 1 at high quality
    const U32 SPLASH_DROPLETS = 6; // per spot, the 6u in splash()
    const F32 QUALITY_SHARE[3] = { 0.45f, 0.7f, 1.f };
    // CYCLE in fsPrecipitationV.glsl: every fall and flutter there takes whole turns of it
    const F64 CYCLE = 600.0;
    // A rain streak is as long as the drop falls in one frame (fs_streak_time), so it reads the same at any frame
    // rate: the frame time smoothed over a few frames (no flicker from one uneven frame) and clamped, between 144 fps
    // and 20 fps (the 0.05 s the streaks always had)
    const F32 STREAK_MIN_S = 1.f / 144.f;
    const F32 STREAK_MAX_S = 0.05f;
    const F32 STREAK_SMOOTH = 0.1f; // share of the new frame time each frame
    // Weather: dust's colour, a multiplier of the light: its haze and its motes
    const LLColor3 DUST_OCHRE(0.80f, 0.60f, 0.38f);
    // Weather: blowing snow or sand (fs_splash 3), lifted off the lying cover by a strong wind
    const F64 BLOW_BOX = 44.0; // metres; BLOW_BOX in fsPrecipitationV.glsl
    const F32 BLOW_FULL_GRAINS = 24000.f; // full strength at high quality

    F32 streak_time()
    {
        static F32 s_time = STREAK_MAX_S;
        static U32 s_frame = 0;
        const U32 frame = LLFrameTimer::getFrameCount();
        if (frame != s_frame) // once a frame: the scene and display parts and tiled snapshots share it
        {
            s_frame = frame;
            const F32 dt = gFrameIntervalSeconds.value();
            if (dt > 0.f) // NaN too
            {
                s_time += (llclamp(dt, STREAK_MIN_S, STREAK_MAX_S) - s_time) * STREAK_SMOOTH;
            }
        }
        return s_time;
    }

    // x modulo m in [0, m), in double so it stays exact far from the origin
    F32 wrap(F64 x, F64 m)
    {
        F64 r = std::fmod(x, m);
        if (r < 0.0)
        {
            r += m;
        }
        return (F32)llclamp(r, 0.0, m);
    }

    // Weather: how many grains blow now: the wind and the cover (fsweather::blowStrength) times the quality's share;
    // none while no cover lies
    U32 blow_count(const FSWeather& weather, F32& strength)
    {
        strength = 0.f;
        if (!weather.snowLying() || !weather.lyingSnow())
        {
            return 0;
        }
        strength = fsweather::blowStrength(weather.wind().velocity.length(), weather.snowLevel());
        return (U32)(strength * BLOW_FULL_GRAINS * QUALITY_SHARE[llmin(weather.quality(), 2U)] + 0.5f);
    }

    // Weather: the blowing grains' travel along the wind, once a frame (the scene and display parts and tiled snapshots
    // share it), wrapped at four boxes: a grain moves at one to four quarters of it, so its wrap is whole boxes
    LLVector2 blow_drift(const FSWeather& weather)
    {
        static LLVector2 s_drift;
        static U32 s_frame = 0;
        const U32 frame = LLFrameTimer::getFrameCount();
        if (frame != s_frame)
        {
            s_frame = frame;
            const F32 dt = llclamp(gFrameIntervalSeconds.value(), 0.f, 0.25f); // NaN takes 0
            s_drift += weather.wind().velocity * dt;
            s_drift.mV[VX] = wrap(s_drift.mV[VX], 4.0 * BLOW_BOX);
            s_drift.mV[VY] = wrap(s_drift.mV[VY], 4.0 * BLOW_BOX);
        }
        return s_drift;
    }

    // Weather: debris (FSWeatherDebris), falling leaves and tumbleweeds, drawn in this pass (fs_splash 4 and 5,
    // fsPrecipitationV.glsl leaf() and tumbleweed()). Ideas from i-doll's weather work
    // (https://github.com/i-doll/phoenix-firestorm, feat/weather), done our own way.
    const F32 LEAF_BOX[3] = { 40.f, 40.f, 24.f }; // LEAF_BOX in fsPrecipitationV.glsl; 40 divides the wind drift's wrap (4400 m)
    const F64 TUMBLE_BOX = 64.0;                  // TUMBLE_BOX in fsPrecipitationV.glsl
    const F32 TUMBLE_ROLL_PERIOD = 1200.f;        // metres, TUMBLE_ROLL in fsPrecipitationV.glsl
    struct TumbleState
    {
        U32 frame = 0;
        F32 strength = 0.f;  // eased toward fsweather::tumbleweedTarget, so a gust or a lull does not pop them
        LLVector2 drift;     // their travel along the wind, wrapped at four boxes (each rolls at 2 to 4 quarters of it)
        F32 roll = 0.f;      // the distance rolled, wrapped at TUMBLE_ROLL_PERIOD (the spin, a whole number of turns there)
    };
    TumbleState sTumble;

    // Once a frame (the scene and display parts and tiled snapshots share it); 0 while debris is off
    const TumbleState& step_tumble(const FSWeather& weather)
    {
        const U32 frame = LLFrameTimer::getFrameCount();
        if (frame == sTumble.frame)
        {
            return sTumble;
        }
        const bool gap = sTumble.frame == 0 || frame - sTumble.frame > 30; // first use, or after a gap: no easing
        sTumble.frame = frame;
        const F32 dt = llclamp(gFrameIntervalSeconds.value(), 0.f, 0.25f); // NaN takes 0
        const LLVector2& vel = weather.wind().velocity;
        const F32 cover = weather.snowLying() ? weather.snowLevel() : 0.f;
        const F32 target = fsweather::tumbleweedTarget(vel.length(), weather.dust() && weather.amount() > 0.f, cover);
        sTumble.strength = gap ? target : fsweather::easeToward(sTumble.strength, target, dt, 8.f);
        sTumble.drift += vel * dt;
        sTumble.drift.mV[VX] = wrap(sTumble.drift.mV[VX], 4.0 * TUMBLE_BOX);
        sTumble.drift.mV[VY] = wrap(sTumble.drift.mV[VY], 4.0 * TUMBLE_BOX);
        sTumble.roll = wrap((F64)sTumble.roll + (F64)(vel.length() * dt), TUMBLE_ROLL_PERIOD);
        return sTumble;
    }

    // How many drops fall now: the amount times each kind's share and the quality's
    U32 drop_count(const FSWeather& weather)
    {
        const F32 SNOW_SHARE = 2.2f; // snow at amount 1 is denser than rain; 1.6 tested in-world as too light for a blizzard
        const F32 DUST_SHARE = 0.8f; // Weather: dust, fine motes and wisps; its haze carries most of the storm
        const F32 SLEET_SHARE = 1.2f; // Weather: rain streaks and wet flakes, about half each
        const F32 HAIL_SHARE = 0.35f; // Weather: fewer, larger pellets
        const F32 DRIZZLE_SHARE = 1.8f; // Weather: many fine faint drops
        const F32 amount = llclamp(weather.amount(), 0.f, 1.f);
        const FSWeather::Kind kind = weather.kind();
        // Weather: snow density setting; at 3 the most is about 900k instances, no buffers sized by it
        const F32 kind_share = weather.snow() ? SNOW_SHARE * weather.snowDensity() : weather.dust() ? DUST_SHARE
                               : kind == FSWeather::Kind::Sleet ? SLEET_SHARE : kind == FSWeather::Kind::Hail ? HAIL_SHARE
                               : kind == FSWeather::Kind::Drizzle ? DRIZZLE_SHARE : 1.f;
        return (U32)(amount * kind_share * FULL_COUNT * QUALITY_SHARE[llmin(weather.quality(), 2U)] + 0.5f);
    }

    // Weather: the haze (fsWeatherHazeF.glsl), worked out once a frame by FSPrecipitation::renderHaze for its own
    // pass over the opaque scene, the forward alpha's uniforms (uploadHazeUniforms) and the bolts' fading
    struct HazeState
    {
        U32 frame = U32_MAX;      // the frame renderHaze drew it in: none in any other frame
        F32 white_k = 0.f;        // fs_white_k: 1 / the whiteout's visibility, 0 for none
        LLVector4 fog;            // fs_fog, x 0 for none
        LLColor3 fog_color = LLColor3(1.f, 1.f, 1.f);
        F32 fog_lit = 0.35f;
        LLVector2 fog_offset;
        F32 sheltered = 0.f;      // fs_cam_sheltered
        glm::mat4 view_to_agent = glm::mat4(1.f);
        LLVector3 cam_agent;
    };
    HazeState sHaze;
    bool sHazeCompiled = false; // FS_WEATHER among the global defines: the forward alpha has the haze's uniforms
    constexpr F32 HAZE_ROOF_CLEAR_M = 8.f; // FS_HAZE_ROOF_CLEAR in fsWeatherHazeF.glsl

    // The main view's own passes: not a reflection probe, water reflection, shadow, impostor or HUD pass, not an
    // avatar-only snapshot (the haze pass skips those, so hazed hair over an unhazed body would show), and the camera
    // above water (the haze pass does not run below it, the water fog stands in)
    bool haze_view()
    {
        return !(gCubeSnapshot || LLPipeline::sUnderWaterRender || LLPipeline::sReflectionRender || LLPipeline::sShadowRender ||
                 LLPipeline::sImpostorRender || LLPipeline::sRenderingHUDs || LLPipeline::isAvatarOnlyRender());
    }

    // The camera under a roof: one ray straight up (fs_weather_ray_hit, past the agent's own avatar), shared by the
    // haze and the lens drops, cast again once it is a quarter second old or when asked afresh
    bool camera_roof_hit(const LLVector3& cam, bool fresh)
    {
        static bool s_hit = false;
        static bool s_valid = false;
        static LLFrameTimer s_age;
        if (fresh || !s_valid || s_age.getElapsedTimeF32() >= 0.25f)
        {
            s_hit = fs_weather_ray_hit(cam, cam + LLVector3(0.f, 0.f, FS_WEATHER_RAY_LENGTH_M), nullptr, true);
            s_age.reset();
            s_valid = true;
        }
        return s_hit;
    }

    // How far the camera is under a roof 0..1, the same for the haze pass and the forward alpha: the roof ray
    // (camera_roof_hit), the value moving toward it at 2 per second so stepping under a roof edge fades the near haze
    // away instead of snapping it
    F32 camera_sheltered(const LLVector3& cam)
    {
        static F32 s_value = 0.f;
        static U32 s_frame = 0;
        const U32 frame = LLFrameTimer::getFrameCount();
        if (frame == s_frame)
        {
            return s_value;
        }
        const bool gap = s_frame == 0 || frame - s_frame > 30; // first use, or after a gap: no fading from a stale value
        s_frame = frame;
        const F32 target = camera_roof_hit(cam, gap) ? 1.f : 0.f;
        if (gap)
        {
            s_value = target;
        }
        else
        {
            const F32 step = 2.f * llclamp(gFrameIntervalSeconds.value(), 0.f, 0.25f); // NaN takes 0
            s_value = target > s_value ? llmin(s_value + step, target) : llmax(s_value - step, target);
        }
        return s_value;
    }

    // fs_fog_path in fsWeatherHazeF.glsl
    F32 fog_path(F32 t, F32 rz, F32 k)
    {
        const F32 x = llclamp(t * rz * k, -30.f, 80.f);
        return fabsf(x) < 1.0e-3f ? t * (1.f - 0.5f * x) : t * (1.f - std::exp(-x)) / x;
    }

    // How much light from dist metres out along a ray rising ray_z per metre comes through this frame's haze (1 with
    // none): fsWeatherHazeShares' formula, the fog's pattern taken at its mean
    F32 haze_transmittance(F32 dist, F32 ray_z)
    {
        if (sHaze.frame != LLFrameTimer::getFrameCount())
        {
            return 1.f;
        }
        const F32 clear = HAZE_ROOF_CLEAR_M * sHaze.sheltered;
        F32 t = std::exp(-llmax(dist - clear, 0.f) * sHaze.white_k);
        if (sHaze.fog.mV[VX] > 0.f)
        {
            const F32 k = sHaze.fog.mV[VY];
            const F32 at_cam = sHaze.fog.mV[VX] * std::exp(-llmax(sHaze.cam_agent.mV[VZ] - sHaze.fog.mV[VZ], -50.f) * k);
            const F32 path = fog_path(dist, ray_z, k) - fog_path(llmin(clear, dist), ray_z, k);
            t *= std::exp(-at_cam * llmax(path, 0.f));
        }
        return llclamp(t, 0.f, 1.f);
    }

    // The haze's uniforms (fsWeatherHazeF.glsl) as sHaze has them
    void upload_haze(LLGLSLShader& shader)
    {
        static LLStaticHashedString s_white_k("fs_white_k");
        static LLStaticHashedString s_cam_sheltered("fs_cam_sheltered");
        static LLStaticHashedString s_fog("fs_fog");
        static LLStaticHashedString s_fog_color("fs_fog_color");
        static LLStaticHashedString s_fog_lit("fs_fog_lit");
        static LLStaticHashedString s_fog_offset("fs_fog_offset");
        static LLStaticHashedString s_view_to_agent("fs_view_to_agent");
        static LLStaticHashedString s_cam_agent("fs_cam_agent");
        shader.uniform1f(s_white_k, sHaze.white_k);
        shader.uniform1f(s_cam_sheltered, sHaze.sheltered);
        shader.uniform4fv(s_fog, 1, sHaze.fog.mV);
        shader.uniform3fv(s_fog_color, 1, sHaze.fog_color.mV);
        shader.uniform1f(s_fog_lit, sHaze.fog_lit);
        shader.uniform2f(s_fog_offset, sHaze.fog_offset.mV[VX], sHaze.fog_offset.mV[VY]);
        shader.uniformMatrix4fv(s_view_to_agent, 1, GL_FALSE, glm::value_ptr(sHaze.view_to_agent));
        shader.uniform3fv(s_cam_agent, 1, sHaze.cam_agent.mV);
    }

    // Weather: lightning bolts, two camera facing ribbons per segment (core and halo), built each frame
    // a bolt is lit; nothing is made or drawn without one
    LLPointer<LLVertexBuffer> sBolts;

    struct BoltVert { LLVector3 pos; LLColor4U color; F32 across; };

    // a -> b relative to the camera; 1.08 x as long so neighbours meet
    void addRibbon(std::vector<BoltVert>& out, const LLVector3& a, const LLVector3& b, F32 width, const LLColor4U& color)
    {
        const LLVector3 mid = (a + b) * 0.5f;
        const LLVector3 half = (b - a) * 0.54f;
        LLVector3 side = half % mid; // across the segment, facing the camera
        const F32 len = side.length();
        if (len < 1e-6f)
        {
            return;
        }
        side *= 0.5f * width / len;
        const LLVector3 p0 = mid - half - side, p1 = mid - half + side, p2 = mid + half - side, p3 = mid + half + side;
        out.push_back({ p0, color, -1.f });
        out.push_back({ p1, color, 1.f });
        out.push_back({ p2, color, -1.f });
        out.push_back({ p2, color, -1.f });
        out.push_back({ p1, color, 1.f });
        out.push_back({ p3, color, 1.f });
    }

    LLColor4U boltColor(const LLColor3& near_c, const LLColor3& far_c, F32 air, F32 alpha)
    {
        const LLColor3 c = lerp(far_c, near_c, air);
        return LLColor4U((U8)ll_round(c.mV[0]), (U8)ll_round(c.mV[1]), (U8)ll_round(c.mV[2]),
                         (U8)ll_round(llclamp(alpha, 0.f, 1.f) * 255.f));
    }

    // Additive into the HDR scene and its glow (alpha), behind anything the scene drew. Call with the screen bound.
    void drawBolts(const LLVector3& cam_agent, const glm::mat4& view_rot, const glm::mat4& proj, const glm::mat4& inv_proj)
    {
        LLGLSLShader& shader = gFSLightningProgram;
        if (!FSThunder::instanceExists() || !shader.isComplete())
        {
            return;
        }
        static std::vector<BoltVert> verts;
        verts.clear();
        const F32 reach_far = 0.97f * LLViewerCamera::getInstance()->getFar();
        FSThunder::instance().forEachBolt(
            [&](const std::vector<fsweather::BoltSegment>& segments, const LLVector3& origin, const LLVector2& dir,
                F32 distance, F32 light_main, F32 light_fork, F32 leader_reach)
            {
                const F32 air = std::exp(-distance / 3500.f);
                const F32 dim = 0.35f + 0.65f * air;
                const LLVector3 across(-dir.mV[VY], dir.mV[VX], 0.f);
                const LLVector3 away(dir.mV[VX], dir.mV[VY], 0.f);
                // the segments are around the strike's own foot (y = 0 there): out along dir by the distance
                const LLVector3 base = origin - cam_agent + away * distance;
                auto place = [&](const LLVector3& p)
                { return base + across * p.mV[VX] + away * p.mV[VY] + LLVector3(0.f, 0.f, p.mV[VZ]); };
                F32 farthest = 0.f;
                for (const fsweather::BoltSegment& s : segments)
                {
                    farthest = llmax(farthest, place(s.a).length(), place(s.b).length());
                }
                // beyond the draw distance: toward the camera, the same size on screen, behind all the frame draws
                const F32 scale = farthest > reach_far ? reach_far / farthest : 1.f;
                const F32 top = segments[0].a.mV[VZ];
                const F32 base_width = (2.f + 0.0025f * distance) * scale;
                // through the fog and whiteout as the sky behind it is (the haze pass ran before): its middle, no
                // farther than the sky counts
                const LLVector3 mid = base + LLVector3(0.f, 0.f, 0.5f * top);
                const F32 mid_dist = llmax(mid.length(), 1.f);
                const F32 hazed = haze_transmittance(llmin(mid_dist, reach_far / 0.97f), mid.mV[VZ] / mid_dist);
                if (hazed < 0.01f)
                {
                    return; // hidden in the fog: only its flash lights the world
                }
                for (const fsweather::BoltSegment& s : segments)
                {
                    F32 lit;
                    if (leader_reach >= 0.f)
                    {
                        // the leader: the segments it has reached from the top, faint; no forks yet
                        lit = !s.fork && llmax(s.a.mV[VZ], s.b.mV[VZ]) >= top * (1.f - leader_reach) ? 0.25f * s.weight * dim : 0.f;
                    }
                    else
                    {
                        lit = (s.fork ? light_fork : light_main) * s.weight * dim;
                    }
                    lit *= hazed;
                    if (lit < 0.02f)
                    {
                        continue;
                    }
                    const LLVector3 a = place(s.a) * scale, b = place(s.b) * scale;
                    const F32 width = base_width * llmax(s.weight, 0.35f);
                    addRibbon(verts, a, b, 7.f * width,
                              boltColor(LLColor3(150.f, 160.f, 255.f), LLColor3(130.f, 138.f, 190.f), air, lit * 90.f / 255.f));
                    addRibbon(verts, a, b, width,
                              boltColor(LLColor3(240.f, 242.f, 255.f), LLColor3(185.f, 192.f, 225.f), air, lit));
                }
            });
        if (verts.empty())
        {
            return;
        }

        const U32 count = (U32)verts.size();
        if (sBolts.isNull() || sBolts->getNumVerts() < count)
        {
            LLPointer<LLVertexBuffer> vb = new LLVertexBuffer(LLVertexBuffer::MAP_VERTEX | LLVertexBuffer::MAP_COLOR |
                                                              LLVertexBuffer::MAP_TEXCOORD0);
            if (!vb->allocateBuffer(count + count / 2, 0)) // room to grow as the forks light
            {
                sBolts = nullptr;
                return;
            }
            sBolts = vb;
        }
        LLStrider<LLVector3> pos;
        LLStrider<LLColor4U> color;
        LLStrider<LLVector2> tc;
        if (!sBolts->getVertexStrider(pos) || !sBolts->getColorStrider(color) || !sBolts->getTexCoord0Strider(tc))
        {
            return;
        }
        for (const BoltVert& v : verts)
        {
            *(pos++) = v.pos;
            *(color++) = v.color;
            (tc++)->set(v.across, 0.f);
        }
        sBolts->unmapBuffer();

        static LLStaticHashedString s_view_rot("fs_view_rot");
        static LLStaticHashedString s_proj("fs_proj");
        static LLStaticHashedString s_inv_proj("fs_inv_proj");
        gPipeline.bindDeferredShader(shader); // scene depth, screen size
        shader.uniformMatrix4fv(s_view_rot, 1, GL_FALSE, glm::value_ptr(view_rot));
        shader.uniformMatrix4fv(s_proj, 1, GL_FALSE, glm::value_ptr(proj));
        shader.uniformMatrix4fv(s_inv_proj, 1, GL_FALSE, glm::value_ptr(inv_proj));
        gGL.setColorMask(true, true); // the light into the glow too
        gGL.setSceneBlendType(LLRender::BT_ADD);
        sBolts->setBuffer();
        sBolts->drawArrays(LLRender::TRIANGLES, 0, count);
        gGL.setSceneBlendType(LLRender::BT_ALPHA);
        gGL.setColorMask(true, false);
        gPipeline.unbindDeferredShader(shader);
    }

    // Weather: breath vapour. In the cold kinds the nearest few avatars near the camera breathe out a small soft puff
    // every few seconds at the mouth, which drifts off with the wind and fades. A short list on the CPU, stepped once
    // a frame; drawn as a few soft sprites each in the drops' pass (fsPrecipitationV.glsl puff()).
    struct Puff
    {
        LLVector3d pos; // global, so a region crossing does not move it
        LLVector3 vel;  // m/s
        F32 age;        // s
    };
    std::vector<Puff> sPuffs;
    std::unordered_map<LLUUID, F32> sNextBreath; // per avatar: sBreathTime of its next breath
    F32 sBreathTime = 0.f;
    U32 sPuffFrame = 0;
    constexpr size_t MAX_PUFFS = 24;          // fs_puffs[24] in fsPrecipitationV.glsl
    constexpr U32 PUFF_BLOBS = 3;             // soft sprites per puff, the 3u in puff()
    constexpr F32 PUFF_LIFE_S = 1.5f;         // PUFF_LIFE in fsPrecipitationV.glsl only through fs_puffs' w
    constexpr F32 BREATH_RANGE_M = 15.f;
    constexpr size_t BREATH_AVATARS = 8;

    void update_puffs(const FSWeather& weather)
    {
        const U32 frame = LLFrameTimer::getFrameCount();
        if (frame == sPuffFrame)
        {
            return; // once a frame: the scene and display parts and tiled snapshots share it
        }
        sPuffFrame = frame;
        const F32 dt = llclamp(gFrameIntervalSeconds.value(), 0.f, 0.25f); // NaN takes 0
        sBreathTime += dt;
        if (sBreathTime > 1.0e5f)
        {
            // keep the clock small in F32: every pending breath moves with it
            for (auto& entry : sNextBreath)
            {
                entry.second -= sBreathTime;
            }
            sBreathTime = 0.f;
        }
        const LLVector3 wind(weather.wind().velocity.mV[VX], weather.wind().velocity.mV[VY], 0.f);
        for (Puff& p : sPuffs)
        {
            p.age += dt;
            // the push out of the mouth slows; the wind takes it, rising a little as it is warm
            const LLVector3 drift = wind * 0.5f + LLVector3(0.f, 0.f, 0.12f);
            p.vel += (drift - p.vel) * llmin(dt * 2.5f, 1.f);
            p.pos += LLVector3d(p.vel * dt);
        }
        sPuffs.erase(std::remove_if(sPuffs.begin(), sPuffs.end(), [](const Puff& p) { return p.age >= PUFF_LIFE_S; }),
                     sPuffs.end());

        if (!weather.active() || !weather.breath() || !weather.cold())
        {
            sNextBreath.clear(); // the puffs out already fade as they would
            return;
        }
        // the nearest few within reach, from the frame's shared list
        static std::vector<std::pair<F32, LLVOAvatar*>> nearest; // main thread only, used within this call
        nearest.clear();
        for (const FSWeather::NearbyAvatar& nb : weather.nearbyAvatars())
        {
            if (nb.dist2 <= BREATH_RANGE_M * BREATH_RANGE_M && nb.avatar->mHeadp)
            {
                nearest.emplace_back(nb.dist2, nb.avatar);
            }
        }
        if (nearest.size() > BREATH_AVATARS)
        {
            std::nth_element(nearest.begin(), nearest.begin() + BREATH_AVATARS, nearest.end(),
                             [](const std::pair<F32, LLVOAvatar*>& a, const std::pair<F32, LLVOAvatar*>& b) { return a.first < b.first; });
            nearest.resize(BREATH_AVATARS);
        }
        for (const auto& entry : nearest)
        {
            LLVOAvatar* av = entry.second;
            const LLUUID& id = av->getID();
            const U32 crc = id.getCRC32();
            auto it = sNextBreath.find(id);
            if (it == sNextBreath.end())
            {
                // first seen: a phase of its own, so a crowd does not breathe as one
                sNextBreath.emplace(id, sBreathTime + (F32)(crc % 1000) * 0.0035f);
                continue;
            }
            if (sBreathTime < it->second)
            {
                continue;
            }
            // every 3 to 4.5 s, each breath a little different, without noise from frame to frame
            const F32 vary = std::fmod((F32)(crc % 997) * 0.0137f + sBreathTime * 0.31f, 1.f);
            it->second = sBreathTime + 3.f + 1.5f * vary;
            if (sPuffs.size() >= MAX_PUFFS)
            {
                continue;
            }
            const LLVector3 forward = LLVector3::x_axis * av->mHeadp->getWorldRotation();
            const LLVector3 mouth = av->mHeadp->getWorldPosition() + forward * 0.12f + LLVector3(0.f, 0.f, 0.05f);
            sPuffs.push_back({ gAgent.getPosGlobalFromAgent(mouth), forward * 0.5f, 0.f });
        }
        // forget avatars that have not breathed for a while (out of reach or gone)
        if (sNextBreath.size() > 2 * BREATH_AVATARS)
        {
            for (auto it = sNextBreath.begin(); it != sNextBreath.end();)
            {
                it = it->second < sBreathTime - 10.f ? sNextBreath.erase(it) : std::next(it);
            }
        }
    }

    // Weather: rainbow. How strong it shows now (fsweather::rainbowStrength): light rain or drizzle falling, or rain
    // that stopped a little while ago, with the sun up and low; 0 when another kind falls.
    F32 rainbow_strength(const FSWeather& weather)
    {
        if (!weather.rainbow() || !LLEnvironment::instance().getIsSunUp())
        {
            return 0.f;
        }
        const bool rain_kind = weather.kind() == FSWeather::Kind::Rain || weather.kind() == FSWeather::Kind::Drizzle;
        if (!rain_kind && weather.amount() > 0.f)
        {
            return 0.f;
        }
        const LLVector3 sun = LLEnvironment::instance().getSunDirection(); // z up
        const F32 elevation = std::asin(llclamp(sun.mV[VZ], -1.f, 1.f)) * RAD_TO_DEG;
        LLSettingsSky::ptr_t sky = LLEnvironment::instance().getCurrentSky();
        const F32 cloud = sky ? sky->getCloudShadow() : 0.f;
        return fsweather::rainbowStrength(elevation, rain_kind ? weather.amount() : 0.f, weather.secondsSinceRain(), cloud);
    }

    // Weather: lens effects (FSWeatherLensDrops). Stepped once a frame by their pass after the finishing effects;
    // drawn there in one cheap full screen pass (fsLensDropsF.glsl): the drops refract the image behind them, and the
    // film (a wet sheen with streaks, frost from the edges, a dusty film with specks) softens it.
    fsweather::LensDrops sLensDrops;
    fsweather::LensFilm sLensFilm;
    fsweather::ThunderRng sLensRng(0x1e45u);
    U32 sLensFrame = 0;

    // How hard the weather strikes the lens, each 0..1, 0 under cover (straight up from the camera every 0.5 s) or
    // under water: drops, rain landing as drops (liquid kinds, more looking up or into the wind); film_rain, the
    // wet sheen, which builds facing anywhere but more into the rain; snow, the frost (snow, less in sleet and hail);
    // dust, the dusty film (a sandstorm, more in a strong wind)
    struct LensExposure { F32 drops = 0.f, film_rain = 0.f, snow = 0.f, dust = 0.f; };
    LensExposure lens_exposure(const FSWeather& weather)
    {
        LensExposure e;
        LLViewerCamera* camera = LLViewerCamera::getInstance();
        const F32 wet = weather.rain() ? weather.wetAmount() : 0.f; // rain, drizzle, sleet; hail bounces off
        const F32 amount = llclamp(weather.amount(), 0.f, 1.f);
        F32 snow = 0.f;
        switch (weather.kind())
        {
        case FSWeather::Kind::Snow: snow = amount; break;
        case FSWeather::Kind::Sleet: snow = 0.5f * amount; break;
        case FSWeather::Kind::Hail: snow = 0.3f * amount; break;
        default: break;
        }
        const F32 wind = weather.wind().velocity.length();
        const F32 dust = weather.dust() ? amount * (0.6f + 0.4f * llclamp(wind / 10.f, 0.f, 1.f)) : 0.f;
        if ((wet <= 0.f && snow <= 0.f && dust <= 0.f) || camera->cameraUnderWater())
        {
            return e;
        }
        if (camera_roof_hit(camera->getOrigin(), false)) // the haze's ray, a quarter second old at most
        {
            return e;
        }
        // the rain's path, falling at about 6.5 m/s and carried by the wind
        const LLVector2& w = weather.wind().velocity;
        LLVector3 fall(w.mV[VX], w.mV[VY], -6.5f);
        fall.normVec();
        const F32 facing = llclamp(camera->getAtAxis() * (-fall) + 0.2f, 0.f, 1.f);
        e.drops = llmin(1.5f * wet * facing, 1.f);
        e.film_rain = llmin(1.2f * wet * (0.5f + 0.5f * facing), 1.f);
        e.snow = snow;
        e.dust = dust;
        return e;
    }

    LLTrace::BlockTimerStatHandle FTM_FS_LENS_DROPS("FS Weather Lens Drops");

    bool lens_drops_active()
    {
        // also once after it goes off, to forget its drops and film
        return FSWeather::instanceExists() &&
               ((FSWeather::instance().lensDrops() && FSWeather::instance().active()) || !sLensDrops.drops().empty() ||
                sLensFilm.any());
    }

    void lens_drops_run(FSFrameHookContext& ctx)
    {
        const FSWeather& weather = FSWeather::instance();
        if (!weather.lensDrops() || !weather.active())
        {
            sLensDrops.clear();
            sLensFilm.clear();
            return;
        }
        // A snapshot shows the lens as it stands (its drops step once a main frame, below), so the picture matches the
        // view; not without post effects, and not in a tiled one, where every tile would draw the whole lens
        const bool snapshot_skip = gSnapshot && (gSnapshotNoPost || LLViewerCamera::getInstance()->getZoomFactor() > 1.f);
        if (snapshot_skip || !ctx.mSource || !*ctx.mSource || !ctx.mTarget || !*ctx.mTarget)
        {
            return;
        }
        LLRenderTarget* src = *ctx.mSource;
        LLRenderTarget* dst = *ctx.mTarget;
        const U32 frame = LLFrameTimer::getFrameCount();
        if (frame != sLensFrame)
        {
            sLensFrame = frame;
            const F32 aspect = (F32)dst->getWidth() / (F32)llmax(dst->getHeight(), 1U);
            const F32 dt = gFrameIntervalSeconds.value();
            const LensExposure e = lens_exposure(weather);
            sLensDrops.step(dt, e.drops, aspect, sLensRng);
            sLensFilm.step(dt, e.film_rain, e.snow, e.dust);
        }
        const std::vector<fsweather::LensDrop>& drops = sLensDrops.drops();
        LLGLSLShader& shader = gFSLensDropsProgram;
        if ((drops.empty() && !sLensFilm.any()) || !shader.isComplete() || gPipeline.mScreenTriangleVB.isNull())
        {
            return; // nothing on the lens: no pass
        }
        static F32 data[fsweather::LensDrops::MAX * 4];
        static F32 shape[fsweather::LensDrops::MAX * 4];
        const U32 n = (U32)llmin(drops.size(), fsweather::LensDrops::MAX);
        for (U32 i = 0; i < n; ++i)
        {
            const fsweather::LensDrop& d = drops[i];
            data[i * 4 + 0] = d.x;
            data[i * 4 + 1] = d.y;
            data[i * 4 + 2] = d.r;
            data[i * 4 + 3] = llclamp(d.wet, 0.f, 1.f);
            shape[i * 4 + 0] = d.stretch();
            shape[i * 4 + 1] = d.trail;
            shape[i * 4 + 2] = d.seed;
            shape[i * 4 + 3] = d.lump;
        }
        static LLStaticHashedString s_drops("fs_lens_drops");
        static LLStaticHashedString s_shape("fs_lens_shape");
        static LLStaticHashedString s_count("fs_lens_drop_count");
        static LLStaticHashedString s_film("fs_lens_film");

        LLGLDepthTest depth(GL_FALSE, GL_FALSE);
        LLGLDisable blend(GL_BLEND);
        dst->bindTarget();
        shader.bind();
        const S32 channel = shader.enableTexture(LLShaderMgr::DEFERRED_DIFFUSE, src->getUsage());
        if (channel > -1)
        {
            src->bindTexture(0, channel, LLTexUnit::TFO_BILINEAR);
        }
        shader.uniform2f(LLShaderMgr::DEFERRED_SCREEN_RES, (F32)dst->getWidth(), (F32)dst->getHeight());
        if (n > 0)
        {
            shader.uniform4fv(s_drops, n, data);
            shader.uniform4fv(s_shape, n, shape);
        }
        shader.uniform1i(s_count, (S32)n);
        shader.uniform4f(s_film, sLensFilm.wet, sLensFilm.frost, sLensFilm.dust, 0.f);
        // the weather's tint, as display colour (this pass runs after tone mapping): red rain leaves red drops
        static LLStaticHashedString s_tint("fs_lens_tint");
        const fsweather::WeatherTint& tint = FSWeather::instance().tint();
        shader.uniform4f(s_tint, powf(llclamp(tint.tint.mV[VX], 0.f, 1.f), 1.f / 2.2f), powf(llclamp(tint.tint.mV[VY], 0.f, 1.f), 1.f / 2.2f),
                         powf(llclamp(tint.tint.mV[VZ], 0.f, 1.f), 1.f / 2.2f), llclamp(tint.tint_amount, 0.f, 1.f));
        gPipeline.mScreenTriangleVB->setBuffer();
        gPipeline.mScreenTriangleVB->drawArrays(LLRender::TRIANGLES, 0, 3);
        shader.disableTexture(LLShaderMgr::DEFERRED_DIFFUSE, src->getUsage());
        shader.unbind();
        dst->flush();
        ctx.swap();
    }

    // After the lens effects, vignette and snapshot frame: on the lens, in front of everything the scene shows
    FSFrameHooks::Registration sLensDropsHook(FSFramePoint::PostAfterFinishing, 100, "FS Weather Lens Drops", FTM_FS_LENS_DROPS,
                                              &lens_drops_run, &lens_drops_active,
                                              { FSFrameHooks::reads(FSFrameResource::SCENE, FSGPU::SAMPLED_READ),
                                                FSFrameHooks::writes(FSFrameResource::POST_TARGET, FSGPU::ATTACHMENT) });
}

void FSPrecipitation::release()
{
    sQuad = nullptr;
    sBolts = nullptr; // Weather: lightning bolts
}

namespace
{
    // The main G-buffer's camera for this display() (FSPrecipitation::captureSceneCamera)
    struct SceneCamera
    {
        glm::mat4 view{ 1.f };
        glm::mat4 proj{ 1.f };
        const void* rt = nullptr;   // gPipeline.mRT it was taken for
        U32 frame = U32_MAX;        // gFrameCount it was taken in: every display() call, so every snapshot tile
        U32 width = 0;              // the G-buffer's size
        U32 height = 0;
    };
    SceneCamera sCamera;

    bool scene_camera_valid()
    {
        return sCamera.frame == gFrameCount && gPipeline.mRT && sCamera.rt == gPipeline.mRT;
    }
}

void FSPrecipitation::captureSceneCamera()
{
    sCamera.view = get_current_modelview();
    sCamera.proj = get_current_projection();
    sCamera.rt = gPipeline.mRT;
    sCamera.frame = gFrameCount;
    sCamera.width = gPipeline.mRT ? gPipeline.mRT->deferredScreen.getWidth() : 0;
    sCamera.height = gPipeline.mRT ? gPipeline.mRT->deferredScreen.getHeight() : 0;
    if (gPipeline.mRT == &gPipeline.mMainRT && !gCubeSnapshot)
    {
        fsweathersnap::noteCamera(glm::value_ptr(sCamera.proj), sCamera.width, sCamera.height);
    }
}

FSPrecipitation::SceneCameraScope::SceneCameraScope(const char* pass)
{
    if (!scene_camera_valid())
    {
        return;
    }
    const glm::mat4 view = get_current_modelview();
    const glm::mat4 proj = get_current_projection();
    // the current matrices (the passes' own uniforms) and the GL stack (inv_proj and the like, at the draw) both
    const bool differs = memcmp(glm::value_ptr(view), glm::value_ptr(sCamera.view), sizeof(glm::mat4)) != 0 ||
                         memcmp(glm::value_ptr(proj), glm::value_ptr(sCamera.proj), sizeof(glm::mat4)) != 0 ||
                         memcmp(glm::value_ptr(gGL.getModelviewMatrix()), glm::value_ptr(sCamera.view), sizeof(glm::mat4)) != 0 ||
                         memcmp(glm::value_ptr(gGL.getProjectionMatrix()), glm::value_ptr(sCamera.proj), sizeof(glm::mat4)) != 0;
    if (gPipeline.mRT == &gPipeline.mMainRT)
    {
        fsweathersnap::noteStack(pass, differs, glm::value_ptr(proj));
    }
    if (!differs)
    {
        return; // the usual case: nothing changed since the G-buffer
    }
    memcpy(mView, glm::value_ptr(view), sizeof(mView));
    memcpy(mProj, glm::value_ptr(proj), sizeof(mProj));
    mSwapped = true;
    set_current_modelview(sCamera.view);
    set_current_projection(sCamera.proj);
    gGL.matrixMode(LLRender::MM_PROJECTION);
    gGL.pushMatrix();
    gGL.loadMatrix(glm::value_ptr(sCamera.proj));
    gGL.matrixMode(LLRender::MM_MODELVIEW);
    gGL.pushMatrix();
    gGL.loadMatrix(glm::value_ptr(sCamera.view));
}

FSPrecipitation::SceneCameraScope::~SceneCameraScope()
{
    if (!mSwapped)
    {
        return;
    }
    gGL.matrixMode(LLRender::MM_PROJECTION);
    gGL.popMatrix();
    gGL.matrixMode(LLRender::MM_MODELVIEW);
    gGL.popMatrix();
    set_current_modelview(glm::make_mat4(mView));
    set_current_projection(glm::make_mat4(mProj));
}

namespace
{
    enum class Part { All, Scene, Display };
    void render_part(Part part, LLRenderTarget* display_target);
    // The scene camera, as render_scene() found it: after the upscale the current matrices may no longer be the
    // camera's, and the drops' depth test against the walls and roofs then let them through indoors
    glm::mat4 sSceneView;
    glm::mat4 sSceneProj;
    U32 sSceneFrame = 0;
}

void FSPrecipitation::render()
{
    render_part(Part::All, nullptr);
}

void FSPrecipitation::render_scene()
{
    render_part(Part::Scene, nullptr);
}

void FSPrecipitation::render_display(LLRenderTarget& target)
{
    render_part(Part::Display, &target);
}

void FSPrecipitation::setHazeCompiled(bool compiled)
{
    sHazeCompiled = compiled;
    sHaze.frame = U32_MAX; // the programs are new: none until the next haze pass
}

void FSPrecipitation::uploadHazeUniforms(LLGLSLShader& shader)
{
    if (!sHazeCompiled)
    {
        return; // the programs have no haze: as before
    }
    if (sHaze.frame == LLFrameTimer::getFrameCount() && haze_view())
    {
        upload_haze(shader);
        return;
    }
    // none: the shader tests these two before anything else (fsWeatherHazeOn)
    static LLStaticHashedString s_white_k("fs_white_k");
    static LLStaticHashedString s_fog("fs_fog");
    shader.uniform1f(s_white_k, 0.f);
    shader.uniform4f(s_fog, 0.f, 0.f, 0.f, 0.f);
}

// The haze over the opaque scene: rain's and snow's whiteout, the scene fading toward a lit white with distance, the
// visibility falling with the amount squared; the layer of fog and dust, thick at the ground; and the rainbow. Before
// the blended alpha, which takes the same haze in its own shaders (fsWeatherHazeF.glsl): blended surfaces write no
// depth, so a pass after them hazed hair against the sky as if it were the sky, and glass as if it were what is
// behind it.
void FSPrecipitation::renderHaze(bool alpha_writes_after)
{
    if (!FSWeather::instanceExists())
    {
        return;
    }
    const FSWeather& weather = FSWeather::instance();
    LLGLSLShader& whiteout = gFSWhiteoutProgram;
    if (!weather.active() || !haze_view() || !whiteout.isComplete() || gPipeline.mScreenTriangleVB.isNull())
    {
        if (fsweathersnap::recording() && (!weather.active() || haze_view()))
        {
            fsweathersnap::note(fsweathersnap::HAZE, !weather.active() ? "weather not active" : "program not complete", false);
        }
        return;
    }
    const F32 amount = llclamp(weather.amount(), 0.f, 1.f);
    const bool dust = weather.dust();
    const bool snow = weather.snow();
    const FSWeather::Kind kind = weather.kind();
    const bool white = snow || kind == FSWeather::Kind::Sleet || kind == FSWeather::Kind::Hail; // Weather: a white haze
    const F32 wind_speed = weather.wind().velocity.length();
    const LLVector3 cam_agent = LLViewerCamera::getInstance()->getOrigin();

    // The whiteout, exactly none (k 0) with nothing falling and in dust, which has only its layer. Sleet hazes between
    // rain and snow, drizzle is misty for its weight, hail clears the air as rain does.
    const F32 a2 = amount * amount;
    const F32 visibility = snow ? lerp(1500.f, 45.f, a2)
                           : kind == FSWeather::Kind::Sleet ? lerp(2200.f, 120.f, a2)
                           : kind == FSWeather::Kind::Drizzle ? lerp(2000.f, 300.f, a2)
                           : lerp(3000.f, 250.f, a2);
    const F32 white_k = (dust || drop_count(weather) == 0) ? 0.f : 1.f / visibility;
    // Fog and dust as one layer, their extinctions added; each one's height scale, colour and pattern by its share of
    // it. Fog greys in rain and whitens in snow as they get heavier.
    const F32 fog_level = weather.fog();
    const F32 e_fog = fog_level > 0.f ? 1.f / fsweather::fogVisibility(fog_level) : 0.f;
    const F32 e_dust = dust ? 1.f / fsweather::dustVisibility(amount, wind_speed) : 0.f;
    const F32 e_sum = e_fog + e_dust;
    const F32 rainbow_base = rainbow_strength(weather);
    if (white_k <= 0.f && e_sum <= 1e-7f && rainbow_base <= 0.f)
    {
        fsweathersnap::note(fsweathersnap::HAZE, "nothing to show", false);
        return; // nothing would show: no pass, and none for the forward alpha (sHaze.frame stays old)
    }
    const F32 sheltered = camera_sheltered(cam_agent);
    const F32 rainbow = rainbow_base * (1.f - sheltered); // fades with the near haze as the camera goes under a roof
    if (white_k <= 0.f && e_sum <= 1e-7f && rainbow <= 0.f)
    {
        return;
    }

    LLVector4 fog_params(0.f, 1.f / fsweather::FOG_HEIGHT_M, 0.f, 0.f);
    LLColor3 fog_color(1.f, 1.f, 1.f);
    F32 fog_lit = 0.35f;
    if (e_sum > 1e-7f)
    {
        const F32 w_fog = e_fog / e_sum;
        const F32 w_dust = 1.f - w_fog;
        const LLColor3 grey_blue(0.80f, 0.84f, 0.90f);
        const LLColor3 kind_tint = white ? LLColor3(0.92f, 0.94f, 0.98f) : LLColor3(0.70f, 0.73f, 0.77f);
        const LLColor3 fog_tint = dust ? grey_blue : lerp(grey_blue, kind_tint, llmin(2.f * amount, 1.f));
        fog_color = fog_tint * w_fog + DUST_OCHRE * w_dust;
        // the script's fog tint, the colour's sRGB value taken as the haze's colour so a red stays a soft red
        // rather than going dark
        const F32 fog_tint_amount = weather.fogTintAmount();
        if (fog_tint_amount > 0.f)
        {
            fog_color = lerp(fog_color, weather.fogTintColour(), fog_tint_amount);
        }
        fog_lit = 0.35f * w_fog + 0.55f * w_dust;
        const F32 height = fsweather::FOG_HEIGHT_M * w_fog + fsweather::DUST_HEIGHT_M * w_dust;
        // the layer's base: the land or water under the camera, eased so a step off a ledge does not jump it
        static F32 s_base = 0.f;
        static U32 s_base_frame = 0;
        const U32 frame = LLFrameTimer::getFrameCount();
        LLViewerRegion* region = gAgent.getRegion();
        F32 ground = LLWorld::getInstance()->resolveLandHeightAgent(cam_agent);
        if (region)
        {
            ground = llmax(ground, region->getWaterHeight());
        }
        if (s_base_frame == 0 || frame - s_base_frame > 30)
        {
            s_base = ground; // first use, or after a gap: no easing from a stale base
        }
        else if (frame != s_base_frame)
        {
            s_base += (ground - s_base) * llclamp(gFrameIntervalSeconds.value() / 3.f, 0.f, 1.f);
        }
        s_base_frame = frame;
        fog_params.set(e_sum, 1.f / height, s_base, 0.5f * w_fog + 0.3f * w_dust);
    }

    LL_PROFILE_ZONE_SCOPED_CATEGORY_PIPELINE;
    LL_PROFILE_GPU_ZONE("weather haze");
    fsweathersnap::note(fsweathersnap::HAZE, "drawn", true);
    fsweathersnap::noteDepth(gPipeline.mRT->deferredScreen.getWidth(), gPipeline.mRT->deferredScreen.getHeight(),
                             gPipeline.mRT->screen.getWidth(), gPipeline.mRT->screen.getHeight());

    // as the scene was drawn: the G-buffer's camera (not whatever the passes since left in the GL matrices), with
    // the G-buffer's jitter under TAA or FSR and the depth's own projection
    const SceneCameraScope scene_camera("haze");
    const glm::mat4 view_rot = glm::mat4(glm::mat3(get_current_modelview()));
    const glm::mat4 proj = FSReverseZ::rasterProjection(get_current_projection());
    const glm::mat4 inv_proj = glm::inverse(proj);

    sHaze.frame = LLFrameTimer::getFrameCount();
    sHaze.white_k = white_k;
    sHaze.fog = fog_params;
    sHaze.fog_color = fog_color;
    sHaze.fog_lit = fog_lit;
    sHaze.fog_offset = weather.fogOffset();
    sHaze.sheltered = sheltered;
    sHaze.view_to_agent = glm::transpose(view_rot);
    sHaze.cam_agent = cam_agent;

    static LLStaticHashedString s_inv_proj("fs_inv_proj");
    static LLStaticHashedString s_sky_dist("fs_sky_dist");
    static LLStaticHashedString s_rainbow("fs_rainbow"); // Weather: rainbow, 0 for none

    LLGLDepthTest depth(GL_FALSE, GL_FALSE);
    LLGLDisable cull(GL_CULL_FACE);
    // The screen's alpha is glow: the haze dims it as it dims the colour (alpha times 1 - a), so fullbright glowing
    // surfaces in the haze stop blooming through it. Nothing is added to it.
    gGL.setColorMask(true, true);
    {
        LLGLEnable blend(GL_BLEND);
        gGL.blendFunc(LLRender::BF_SOURCE_ALPHA, LLRender::BF_ONE_MINUS_SOURCE_ALPHA,
                      LLRender::BF_ZERO, LLRender::BF_ONE_MINUS_SOURCE_ALPHA);
        gPipeline.bindDeferredShader(whiteout); // scene depth, screen size, sun and moon directions
        upload_haze(whiteout);
        whiteout.uniform1i(LLShaderMgr::SUN_UP_FACTOR, LLEnvironment::instance().getIsSunUp() ? 1 : 0);
        whiteout.uniformMatrix4fv(s_inv_proj, 1, GL_FALSE, glm::value_ptr(inv_proj));
        whiteout.uniform1f(s_sky_dist, LLViewerCamera::getInstance()->getFar());
        whiteout.uniform1f(s_rainbow, rainbow);
        gPipeline.mScreenTriangleVB->setBuffer();
        gPipeline.mScreenTriangleVB->drawArrays(LLRender::TRIANGLES, 0, 3);
        gPipeline.unbindDeferredShader(whiteout);
    }
    gGL.setSceneBlendType(LLRender::BT_ALPHA);
    gGL.setColorMask(true, alpha_writes_after);
}

// Weather: northern lights on the sky program (skyF.glsl, under FS_WEATHER): fs_nl x the strength (0 none), y the
// curtains' clock in [0, 1) of NL_CYCLE s. None in reflection probe captures and cube snapshots (FSWeather::active is
// false there) and for the environment map program, so the probes never hold a frozen copy of curtains that move; the
// water's reflection is drawn in the frame and takes them. Ideas from i-doll's weather work
// (https://github.com/i-doll/phoenix-firestorm, feat/weather), done our own way.
void FSPrecipitation::bindNorthernLights(LLGLSLShader& shader)
{
    static LLStaticHashedString s_nl("fs_nl");
    constexpr F64 NL_CYCLE = 1200.0; // NL_CYCLE in skyF.glsl: every drift there takes whole turns of it
    F32 strength = 0.f;
    if (FSWeather::instanceExists() && &shader != &gEnvironmentMapProgram && !LLPipeline::sShadowRender &&
        !LLPipeline::sImpostorRender && !LLPipeline::sRenderingHUDs)
    {
        const FSWeather& weather = FSWeather::instance();
        const U32 mode = weather.northernLightsMode();
        if (mode != 0 && weather.active())
        {
            LLEnvironment& environment = LLEnvironment::instance();
            const F32 elevation = std::asin(llclamp(environment.getSunDirection().mV[VZ], -1.f, 1.f)) * RAD_TO_DEG;
            LLSettingsSky::ptr_t sky = environment.getCurrentSky();
            const F32 cloud = sky ? sky->getCloudShadow() : 0.f;
            strength = fsweather::northernLightsStrength(mode, weather.northernLightsUserStrength(), elevation, cloud,
                                                         weather.amount(), weather.fog());
        }
    }
    const F32 clock = (F32)(std::fmod(LLFrameTimer::getElapsedSeconds(), NL_CYCLE) / NL_CYCLE);
    shader.uniform4f(s_nl, strength, clock, 0.f, 0.f);
}

namespace
{
void render_part(Part part, LLRenderTarget* display_target)
{
    if (!FSWeather::instanceExists())
    {
        return;
    }
    const FSWeather& weather = FSWeather::instance();
    const bool display = part == Part::Display;
    LLGLSLShader& shader = display ? gFSPrecipitationDisplayProgram : gFSPrecipitationProgram;
    if (!weather.active() || gCubeSnapshot || LLPipeline::sUnderWaterRender || LLPipeline::sReflectionRender ||
        LLPipeline::sShadowRender || LLPipeline::sImpostorRender || LLPipeline::sRenderingHUDs || !shader.isComplete() ||
        !gPipeline.mRT || !gPipeline.mRT->screen.isComplete())
    {
        if (fsweathersnap::recording())
        {
            fsweathersnap::note(fsweathersnap::DROPS, !weather.active() ? "weather not active"
                                : LLPipeline::sUnderWaterRender ? "camera under water"
                                : !shader.isComplete() ? "program not complete"
                                : (!gPipeline.mRT || !gPipeline.mRT->screen.isComplete()) ? "screen target not complete"
                                : "not the main view", false);
        }
        return;
    }
    const F32 amount = llclamp(weather.amount(), 0.f, 1.f);
    const bool dust = weather.dust();
    const FSWeather::Kind kind = weather.kind();
    const U32 count = drop_count(weather);
    // Weather: the haze, fog and the rainbow are drawn before the alpha (FSPrecipitation::renderHaze). With nothing
    // falling this pass still draws the lightning bolts in a storm (the scene part); the breath's puffs come with the
    // drops' pass (once a frame, whichever part comes first).
    update_puffs(weather);
    const U32 puffs = (U32)llmin(sPuffs.size(), MAX_PUFFS);
    F32 blow_strength = 0.f;
    const U32 blow = blow_count(weather, blow_strength); // Weather: blowing snow or sand
    // Weather: debris, leaves and tumbleweeds; none and nothing stepped while it is off
    U32 leaves = 0;
    U32 weeds = 0;
    const TumbleState* tumble = nullptr;
    if (weather.debris())
    {
        leaves = fsweather::debrisLeafCount(weather.debrisAmount(), weather.wind().velocity.length(),
                                            QUALITY_SHARE[llmin(weather.quality(), 2U)]);
        tumble = &step_tumble(weather);
        weeds = tumble->strength > 0.01f && weather.debrisAmount() > 0.f ? fsweather::DEBRIS_TUMBLEWEEDS : 0;
    }
    const bool debris = leaves > 0 || weeds > 0;
    // the scene part draws only the bolts: none lit (most frames of a storm), no pass, no FSR capture
    const bool bolts = !display && weather.thunder() && FSThunder::instanceExists() && FSThunder::instance().hasBolt();
    if (part == Part::Scene)
    {
        // The display part (the drops after FSR) draws with the scene's camera, taken here. Unjittered: the jitter is
        // only in the raster projection inside FSTAA::JitterScope, and the drops after FSR are at window size, where
        // a jitter would make them wobble. Taken every frame, bolts or not: taken only with a bolt lit, the drops
        // showed under FSR only during lightning.
        const FSPrecipitation::SceneCameraScope scene_camera("scene camera");
        sSceneView = get_current_modelview();
        sSceneProj = get_current_projection();
        sSceneFrame = LLFrameTimer::getFrameCount();
    }
    if (part == Part::Scene ? !bolts : (count == 0 && puffs == 0 && blow == 0 && !debris && !bolts))
    {
        if (part != Part::Scene)
        {
            fsweathersnap::note(fsweathersnap::DROPS, "nothing falling", false);
        }
        return;
    }

    LL_PROFILE_ZONE_SCOPED_CATEGORY_PIPELINE;
    LL_PROFILE_GPU_ZONE("precipitation");

    if (sQuad.isNull())
    {
        LLPointer<LLVertexBuffer> vb = new LLVertexBuffer(LLVertexBuffer::MAP_VERTEX);
        if (!vb->allocateBuffer(4, 0))
        {
            return;
        }
        LLStrider<LLVector3> vert;
        vb->getVertexStrider(vert);
        (vert++)->set(-1.f, -1.f, 0.f);
        (vert++)->set(1.f, -1.f, 0.f);
        (vert++)->set(-1.f, 1.f, 0.f);
        (vert++)->set(1.f, 1.f, 0.f);
        vb->unmapBuffer();
        sQuad = vb;
    }

    const bool slow = weather.slowFall(); // Weather: dust and drizzle drift as slowly as snow: their slant and lee are snow's
    const fsweather::WindState& wind = weather.wind();
    const F32 wind_speed = wind.velocity.length();
    const LLVector2 wind_dir = wind_speed > 1e-4f ? wind.velocity * (1.f / wind_speed) : LLVector2(0.f, 0.f);

    // The tile is fixed to global coordinates, which don't jump at region crossings as agent space
    // does. Its offset from the camera is wrapped here in double precision, so the shader only
    // ever sees numbers smaller than the box.
    const LLVector3 cam_agent = LLViewerCamera::getInstance()->getOrigin();
    const LLVector3d cam_global = gAgent.getPosGlobalFromAgent(cam_agent);
    const F32 origin[3] = {
        wrap((F64)wind.drift.mV[VX] - cam_global.mdV[VX] + 0.5 * BOX[0], BOX[0]),
        wrap((F64)wind.drift.mV[VY] - cam_global.mdV[VY] + 0.5 * BOX[1], BOX[1]),
        wrap(-cam_global.mdV[VZ] + 0.5 * BOX[2], BOX[2]) };
    const F32 time_frac = (F32)(std::fmod(wind.time, CYCLE) / CYCLE);

    // the G-buffer's camera in the GL matrices for the bolts, the drops and their depth test, whatever the post
    // passes before this left there
    const FSPrecipitation::SceneCameraScope scene_camera(display ? "drops (display)" : part == Part::Scene ? "bolts" : "drops");
    if (display && sSceneFrame != LLFrameTimer::getFrameCount())
    {
        fsweathersnap::note(fsweathersnap::DROPS, "no scene camera for the display part", false);
        return; // no scene camera this frame
    }
    const glm::mat4 view_rot = glm::mat4(glm::mat3(display ? sSceneView : get_current_modelview()));
    const glm::mat4 proj = FSReverseZ::rasterProjection(display ? sSceneProj : get_current_projection());
    const glm::mat4 inv_proj = glm::inverse(proj);
    LLRenderTarget& screen = display ? *display_target : gPipeline.mRT->screen;
    // A snapshot larger than the window draws at the image's size: the streaks keep the width they have on screen,
    // a pixel there being as many image pixels as the image is taller than the window's view (pipeline_effects.cpp
    // does the same for the post effects). A tiled snapshot zooms each tile's projection by its zoom factor: the
    // same again. 1 everywhere else.
    F32 screen_height = (F32)screen.getHeight();
    if (gSnapshot && gViewerWindow && gViewerWindow->getWorldViewHeightRaw() > 0)
    {
        screen_height *= gViewerWindow->getFSScreenEquivalentHeightRaw() / (F32)gViewerWindow->getWorldViewHeightRaw();
        screen_height /= llmax(LLViewerCamera::getInstance()->getZoomFactor(), 1.f);
    }
    const F32 pixel = 2.f / llmax(proj[1][1] * screen_height, 1e-3f);

    static LLStaticHashedString s_view_rot("fs_view_rot");
    static LLStaticHashedString s_proj("fs_proj");
    static LLStaticHashedString s_inv_proj("fs_inv_proj");
    static LLStaticHashedString s_cam_agent("fs_cam_agent");
    static LLStaticHashedString s_box("fs_box");
    static LLStaticHashedString s_origin("fs_origin");
    static LLStaticHashedString s_time_frac("fs_time_frac");
    static LLStaticHashedString s_wind_vel("fs_wind_vel");
    static LLStaticHashedString s_wind_dir("fs_wind_dir");
    static LLStaticHashedString s_slope("fs_slope");
    static LLStaticHashedString s_snow("fs_snow");
    static LLStaticHashedString s_pixel("fs_pixel");
    static LLStaticHashedString s_splash("fs_splash");
    static LLStaticHashedString s_splash_origin("fs_splash_origin");
    static LLStaticHashedString s_amount("fs_amount");
    static LLStaticHashedString s_flake_size("fs_flake_size"); // Weather

    LLGLDepthTest depth(GL_FALSE, GL_FALSE); // soft against the scene depth in the shader instead
    LLGLDisable cull(GL_CULL_FACE);

    screen.bindTarget();
    gGL.setColorMask(true, false); // the screen's alpha is glow
    LLGLEnable blend(GL_BLEND);
    gGL.setSceneBlendType(LLRender::BT_ALPHA);

    // Under FSR: the scene before the bolts and drops (the haze is in the scene already, left to the history), for
    // its reactive mask to count them at their own strength
    if (!display)
    {
        FSFSR::capturePreWeather(screen);
        drawBolts(cam_agent, view_rot, proj, inv_proj); // Weather: lightning, behind the drops
    }
    if (part == Part::Scene || (count == 0 && puffs == 0 && blow == 0 && !debris)) // Weather: a storm with nothing falling draws only its bolts
    {
        gGL.setColorMask(true, true);
        screen.flush();
        return;
    }

    gPipeline.bindDeferredShader(shader); // scene depth, screen size, sun and moon directions
    FSShelterMap::instance().bindUniforms(shader); // after the program's own samplers
    const S32 shelter_unit = shader.mActiveTextureChannels;
    // the slanted shelter baked per map texel, on the unit after the map's; without it the drops walk the map
    const S32 lee_unit = shelter_unit + 1;
    const bool lee_bound = FSShelterMap::instance().bindLee(shader, lee_unit, slow);
    fsweathersnap::note(fsweathersnap::LEE, lee_bound ? "bound for the drops" : "not bound (the drops walk the roof map)", false);
    fsweathersnap::note(fsweathersnap::DROPS, FSShelterMap::instance().target() ? "drawn" : "drawn without a roof map", true, (S32)count);
    if (display)
    {
        // as the tone mapping pass (pipeline_exposure.cpp), on the window sized image; the scene depth stays at
        // the render size, read by its share of the screen
        static LLStaticHashedString s_exposure("exposure");
        static LLStaticHashedString s_tonemap_mix("tonemap_mix");
        static LLStaticHashedString s_tonemap_type("tonemap_type");
        static LLCachedControl<F32> exposure(gSavedSettings, "RenderExposure", 1.f);
        static LLCachedControl<U32> tonemap_type(gSavedSettings, "RenderTonemapType", 0U);
        static LLCachedControl<bool> should_auto_adjust(gSavedSettings, "RenderSkyAutoAdjustLegacy", false);
        LLSettingsSky::ptr_t psky = LLEnvironment::instance().getCurrentSky();
        shader.bindTexture(LLShaderMgr::EXPOSURE_MAP, &gPipeline.mExposureMap);
        shader.uniform1f(s_exposure, llclamp((F32)exposure, 0.5f, 4.f));
        shader.uniform1i(s_tonemap_type, tonemap_type);
        shader.uniform1f(s_tonemap_mix, psky ? psky->getTonemapMix(should_auto_adjust) : 1.f);
        shader.uniform2f(LLShaderMgr::DEFERRED_SCREEN_RES, (F32)screen.getWidth(), (F32)screen.getHeight());
    }

    shader.uniform1i(LLShaderMgr::SUN_UP_FACTOR, LLEnvironment::instance().getIsSunUp() ? 1 : 0);
    shader.uniformMatrix4fv(s_view_rot, 1, GL_FALSE, glm::value_ptr(view_rot));
    shader.uniformMatrix4fv(s_proj, 1, GL_FALSE, glm::value_ptr(proj));
    shader.uniformMatrix4fv(s_inv_proj, 1, GL_FALSE, glm::value_ptr(inv_proj));
    shader.uniform3fv(s_cam_agent, 1, cam_agent.mV);
    shader.uniform3fv(s_box, 1, BOX);
    shader.uniform3fv(s_origin, 1, origin);
    shader.uniform1f(s_time_frac, time_frac);
    shader.uniform2f(s_wind_vel, wind.velocity.mV[VX], wind.velocity.mV[VY]);
    shader.uniform2f(s_wind_dir, wind_dir.mV[VX], wind_dir.mV[VY]);
    shader.uniform1f(s_slope, fsweather::windSlope(wind_speed, slow));
    shader.uniform1i(s_snow, (S32)kind); // Weather: 0 rain, 1 snow, 2 dust, 3 sleet, 4 hail, 5 drizzle (FSWeather::Kind)
    if (dust)
    {
        // the motes take the haze's ochre, lit as it is (fsPrecipitationF.glsl)
        static LLStaticHashedString s_dust_color("fs_dust_color");
        shader.uniform3fv(s_dust_color, 1, DUST_OCHRE.mV);
    }
    shader.uniform1f(s_pixel, pixel);
    shader.uniform1i(s_splash, 0);
    shader.uniform1f(s_amount, amount);
    shader.uniform1f(s_flake_size, weather.flakeSize()); // Weather
    static LLStaticHashedString s_streak_time("fs_streak_time");
    shader.uniform1f(s_streak_time, streak_time());
    // Weather: the tint (FSWeatherTint) over what falls, its splashes and blowing grains, and how it falls
    // (FSWeatherFallSpeed, FSWeatherFlutter): zeros change nothing, so the defaults are exactly as before. Ideas from
    // i-doll's weather work (https://github.com/i-doll/phoenix-firestorm, feat/weather), done our own way.
    {
        static LLStaticHashedString s_tint("fs_tint");
        static LLStaticHashedString s_fall("fs_fall");
        const fsweather::WeatherTint& tint = weather.tint();
        shader.uniform4f(s_tint, tint.tint.mV[VX], tint.tint.mV[VY], tint.tint.mV[VZ], tint.tint_amount);
        shader.uniform4f(s_fall, tint.opacity - 1.f, tint.fall - 1.f, tint.flutter, 0.f);
    }

    sQuad->setBuffer();
    if (count > 0)
    {
        glDrawArraysInstanced(GL_TRIANGLE_STRIP, 0, 4, (GLsizei)count);
    }

    // Weather: splashes, the same quad and program in splash mode, where rain lands; hail's pellets bounce instead
    // (fsPrecipitationV.glsl splash(): one per spot). Drizzle's drops are too fine to splash.
    if (count > 0 && weather.splashes())
    {
        const U32 spots = (U32)(llclamp(weather.splashAmount(), 0.f, 1.f) * SPLASH_FULL_SPOTS * QUALITY_SHARE[llmin(weather.quality(), 2U)] + 0.5f);
        if (spots > 0)
        {
            // world fixed (no drift), wrapped in double like the drops' origin
            shader.uniform1i(s_splash, 1);
            shader.uniform2f(s_splash_origin, wrap(-cam_global.mdV[VX] + 0.5 * SPLASH_BOX, SPLASH_BOX),
                             wrap(-cam_global.mdV[VY] + 0.5 * SPLASH_BOX, SPLASH_BOX));
            glDrawArraysInstanced(GL_TRIANGLE_STRIP, 0, 4, (GLsizei)(spots * SPLASH_DROPLETS));
        }
    }

    // Weather: breath vapour, a few soft sprites per puff in puff mode
    if (puffs > 0)
    {
        static F32 puff_data[MAX_PUFFS * 4];
        for (U32 i = 0; i < puffs; ++i)
        {
            const Puff& p = sPuffs[i];
            const LLVector3 rel = gAgent.getPosAgentFromGlobal(p.pos) - cam_agent;
            puff_data[i * 4 + 0] = rel.mV[VX];
            puff_data[i * 4 + 1] = rel.mV[VY];
            puff_data[i * 4 + 2] = rel.mV[VZ];
            puff_data[i * 4 + 3] = llclamp(p.age / PUFF_LIFE_S, 0.f, 1.f);
        }
        static LLStaticHashedString s_puffs("fs_puffs");
        shader.uniform1i(s_splash, 2);
        shader.uniform4fv(s_puffs, puffs, puff_data);
        glDrawArraysInstanced(GL_TRIANGLE_STRIP, 0, 4, (GLsizei)(puffs * PUFF_BLOBS));
    }

    // Weather: blowing snow or sand, low fast grains along the wind where the cover lies, in blow mode
    if (blow > 0)
    {
        static LLStaticHashedString s_blow("fs_blow");
        static LLStaticHashedString s_blow_origin("fs_blow_origin");
        static LLStaticHashedString s_blow_drift("fs_blow_drift");
        const bool sand = weather.sand() > 0.5f;
        if (sand && !dust)
        {
            static LLStaticHashedString s_dust_color("fs_dust_color");
            shader.uniform3fv(s_dust_color, 1, DUST_OCHRE.mV);
        }
        const LLVector2 drift = blow_drift(weather);
        shader.uniform1i(s_splash, 3);
        shader.uniform2f(s_blow, blow_strength, sand ? 1.f : 0.f);
        shader.uniform2f(s_blow_origin, wrap(-cam_global.mdV[VX] + 0.5 * BLOW_BOX, BLOW_BOX),
                         wrap(-cam_global.mdV[VY] + 0.5 * BLOW_BOX, BLOW_BOX));
        shader.uniform2f(s_blow_drift, drift.mV[VX], drift.mV[VY]);
        glDrawArraysInstanced(GL_TRIANGLE_STRIP, 0, 4, (GLsizei)blow);
    }

    // Weather: debris. Falling leaves in a world fixed box carried by the wind's drift (leaf mode), then the tumbleweeds
    // rolling along the ground (tumbleweed mode). Ideas from i-doll's weather work
    // (https://github.com/i-doll/phoenix-firestorm, feat/weather), done our own way.
    if (leaves > 0)
    {
        static LLStaticHashedString s_leaf_origin("fs_leaf_origin");
        const F32 leaf_origin[3] = {
            wrap((F64)wind.drift.mV[VX] - cam_global.mdV[VX] + 0.5 * LEAF_BOX[0], LEAF_BOX[0]),
            wrap((F64)wind.drift.mV[VY] - cam_global.mdV[VY] + 0.5 * LEAF_BOX[1], LEAF_BOX[1]),
            wrap(-cam_global.mdV[VZ] + 0.5 * LEAF_BOX[2], LEAF_BOX[2]) };
        shader.uniform1i(s_splash, 4);
        shader.uniform3fv(s_leaf_origin, 1, leaf_origin);
        glDrawArraysInstanced(GL_TRIANGLE_STRIP, 0, 4, (GLsizei)leaves);
    }
    if (weeds > 0 && tumble)
    {
        static LLStaticHashedString s_tumble("fs_tumble");
        static LLStaticHashedString s_tumble_origin("fs_tumble_origin");
        shader.uniform1i(s_splash, 5);
        shader.uniform4f(s_tumble, tumble->drift.mV[VX], tumble->drift.mV[VY], tumble->roll / TUMBLE_ROLL_PERIOD,
                         llclamp(tumble->strength, 0.f, 1.f));
        shader.uniform2f(s_tumble_origin, wrap(-cam_global.mdV[VX] + 0.5 * TUMBLE_BOX, TUMBLE_BOX),
                         wrap(-cam_global.mdV[VY] + 0.5 * TUMBLE_BOX, TUMBLE_BOX));
        glDrawArraysInstanced(GL_TRIANGLE_STRIP, 0, 4, (GLsizei)weeds);
    }

    if (shelter_unit < llmin(gGLManager.mNumTextureImageUnits, (S32)LL_NUM_TEXTURE_LAYERS))
    {
        gGL.getTexUnit(shelter_unit)->unbind(LLTexUnit::TT_TEXTURE);
        gGL.getTexUnit(0)->activate();
    }
    if (lee_unit < llmin(gGLManager.mNumTextureImageUnits, (S32)LL_NUM_TEXTURE_LAYERS))
    {
        gGL.getTexUnit(lee_unit)->unbind(LLTexUnit::TT_TEXTURE);
        gGL.getTexUnit(0)->activate();
    }
    gPipeline.unbindDeferredShader(shader);

    gGL.setColorMask(true, true);
    screen.flush();
}
} // namespace
