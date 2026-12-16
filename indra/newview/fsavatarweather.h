/**
 * @file fsavatarweather.h
 * @brief Weather: snow and wetness on the avatars nearby (FSWeatherOnAvatars)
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

#ifndef FS_AVATARWEATHER_H
#define FS_AVATARWEATHER_H

#include "llpointer.h"
#include "llsingleton.h"
#include "lluuid.h"
#include "v4math.h"
#include "fsweathermath.h"
#include "fsrender/core/fsgpu.h" // FSGPUBuffer

#include <unordered_map>
#include <vector>

class LLGLSLShader;
class LLViewerFetchedTexture;
class LLVOAvatar;

// Every avatar within 64 m of the camera gathers snow and gets wet (fsweather::avatarSnowStep, avatarWetStep), kept by
// its id; the nearest 32 hold a slot 1..32 (fsweather::assignSlots) and look straight up for cover every 0.5 s. Updated
// once a frame in display(), after FSWeather::update. A teleport, and FSWeatherOnAvatars or the weather going off,
// clear it all.
//
// The shaders read a std140 uniform block at UBO_BINDING:
//   FSAvatarWeather { vec4 fs_av_up[33]; vec4 fs_av_wet[33]; vec4 fs_av_rest_up[33]; }
// indexed by slot; fs_av_up xyz: the pelvis's up axis in agent space (world aligned; the shaders turn it to eye space
// if they need), followed over a few seconds, w: snow 0..1; fs_av_wet x: wetness 0..1, y: what the snow is, 0 snow to
// 1 sand (a sandstorm's dust), zw spare; fs_av_rest_up xyz: the real up in the pelvis's own frame (the rest pose frame
// of a rigged or system mesh), followed over about a minute, w spare. Rigged and system meshes place their snow by
// their rest pose normal against fs_av_rest_up, so it stays on the same cloth as the avatar moves; rigid attachments
// by their normal against fs_av_up. Entry 0 (no slot) stays all zero. Uploaded when
// an entry changed and bound once a frame while FSWeather::loaded() (FS_AVATAR_WEATHER) is on.
class FSAvatarWeather : public LLSingleton<FSAvatarWeather>
{
    LLSINGLETON_EMPTY_CTOR(FSAvatarWeather);

public:
    // The batched spot and point lights hold 14 and 15, the avatar capsules 13
    static constexpr U32 UBO_BINDING = 16;
    static constexpr S32 MAX_SLOTS = fsweather::AVATAR_SLOTS;

    void update(F32 dt);
    void clear();
    // "Fill snow now" (testing): every slotted avatar not under cover full of snow at once
    void fillSnow();
    // The avatar's slot, 0 for none: null, dead, unslotted, a control avatar not worn (a worn one takes its wearer's),
    // and while drawing impostors
    S32 slot(const LLVOAvatar* av) const;
    // Some avatar still has snow or is wet
    bool anyWeather() const { return mAny; }
    // Bumped whenever any avatar's slot changes
    U32 slotGeneration() const { return mSlotGeneration; }
    // Creates the block's buffer if needed, uploads it when changed and binds it at UBO_BINDING
    void bindBlock();
    // Release the GL objects (LLPipeline::cleanup)
    void release();
    // The snow's material (fsAvatarWeatherF.glsl fs_av_snow_*): the lying snow's detail textures, on the last units but
    // the soft particles' depth (FSSoftParticles::apply), past every program's own samplers. with_slot: the draw belongs
    // to an avatar (or a GPU-driven pass, whose records carry slots), so the textures are bound; otherwise only the
    // samplers' units are set, so they never share a unit with a sampler of another type. A program without the units
    // keeps the flat snow colour (logged once).
    void bindSnow(LLGLSLShader& shader, bool with_slot) const;

    // The instance without the singleton's lock, for callers on every draw (fs_bind_avatar_weather): made on first
    // use, and never a reference left over from an instance deleted at shutdown
    static const FSAvatarWeather& fast() { return sFast ? *sFast : instance(); }

private:
    void initSingleton() override { sFast = this; }
    ~FSAvatarWeather() { sFast = nullptr; }
    static FSAvatarWeather* sFast;

    struct Entry
    {
        F32 snow = 0.f;
        F32 wet = 0.f;
        F32 sand = 0.f; // what lies on it: 0 snow, 1 sand (fsweather::lyingMaterial)
        S32 slot = 0;
        bool covered = false;
        F64 next_ray = 0.0; // mTime of the next cover check
        F64 seen = 0.0;     // mTime it was last within reach
        bool in_reach = false;
        // the ups the snow is placed by, followed slowly (fsavatarweather.cpp UP_FOLLOW_S, REST_UP_FOLLOW_S): the
        // pelvis's up in agent space, and the real up in the pelvis's own frame; set when first slotted
        LLVector3 up;
        LLVector3 rest_up;
        bool up_set = false;
    };
    std::unordered_map<LLUUID, Entry> mEntries;
    std::vector<LLVector4> mBlock;    // fs_av_up (xyz, w the snow), fs_av_wet (x wet, y sand), fs_av_rest_up: 3 x (MAX_SLOTS + 1)
    std::vector<LLVector4> mUploaded; // as the buffer holds it
    FSGPUBuffer mUBO;
    LLPointer<LLViewerFetchedTexture> mSnowColor;  // loaded while an avatar has snow
    LLPointer<LLViewerFetchedTexture> mSnowNormal;
    bool mSnowMissing = false;                     // a texture file is missing: not looked for again
    F64 mTime = 0.0; // seconds stepped while the weather touched avatars: double, so it never loses precision
    U32 mSlotGeneration = 0;
    bool mAny = false;
};

// Whether a ray from `from` to `to` (agent space) through the world's objects meets a surface that counts as cover by
// the roof map's rule (blended faces count unless faint, fullbright or glowing; at most 4 that don't are passed);
// hit_dist: the distance from `from` to it. Attachments count, avatars' bodies don't; skip_self: not your own
// attachments either (a ray from your ear or a mouselook camera inside your hat).
bool fs_weather_ray_hit(const LLVector3& from, const LLVector3& to, F32* hit_dist = nullptr, bool skip_self = false);
// The same, stepping past skip_avatar's attachments instead (another avatar's foot under its own hat)
bool fs_weather_ray_hit(const LLVector3& from, const LLVector3& to, F32* hit_dist, const LLVOAvatar* skip_avatar);
// Up from a head or a foot: a roof within this is cover (an avatar's rain and snow, a footstep)
constexpr F32 FS_WEATHER_RAY_LENGTH_M = 60.f;

#endif // FS_AVATARWEATHER_H
