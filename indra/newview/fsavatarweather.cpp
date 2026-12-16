/**
 * @file fsavatarweather.cpp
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

#include "llviewerprecompiledheaders.h"

#include "fsavatarweather.h"

#include "fsrender/geometry/fsskinpalettebuffer.h"
#include "fsweather.h"
#include "llcharacter.h"
#include "lldrawable.h"
#include "lldrawpool.h"
#include "llface.h"
#include "llglheaders.h"
#include "llglslshader.h"
#include "llgltfmaterial.h"
#include "llrender.h"
#include "llspatialpartition.h"
#include "llviewercamera.h"
#include "llviewercontrol.h"
#include "llviewerobject.h"
#include "llviewerregion.h"
#include "llviewershadermgr.h"
#include "llviewertexturelist.h"
#include "llvoavatar.h"
#include "llvoavatarself.h"
#include "llworld.h"
#include "pipeline.h"

#include <algorithm>
#include <cmath>
#include <cstring>

extern bool gCubeSnapshot; // llviewerdisplay.cpp

static_assert(FSAvatarWeather::MAX_SLOTS <= (S32)FS_GDD_WEATHER_SLOT_MASK, "the weather slots must fit the GPU-driven record bits");

namespace
{
    constexpr F32 REACH_M = 64.f;
    constexpr F32 SLOT_MARGIN_M = 5.f;
    constexpr F32 FORGET_S = 60.f;
    constexpr F32 RAY_EVERY_S = 0.5f;
    constexpr F32 RAY_ABOVE_HEAD_M = 0.35f;
    constexpr S32 RAY_MAX_HITS = 4; // surfaces that don't count (glass, glowing signs) the ray passes before giving up
    constexpr S32 RAY_MAX_SELF_HITS = 32; // faces of your own attachments passed with skip_self, a bound on the loop
    constexpr F32 RAY_REGION_MARGIN_M = 128.f; // how far past its square a region's objects may reach (fs_weather_ray_hit)
    constexpr size_t BLOCK_VEC4 = 3 * (fsweather::AVATAR_SLOTS + 1); // fs_av_up, fs_av_wet, fs_av_rest_up
    // Where the snow sits follows the body slowly, as real snow stuck to clothes does: the up it is measured against
    // turns toward the real up over these time constants. The pelvis's up (rigid attachments) loses a walk's bob and
    // lean; the up in the body's own frame (rigged and system meshes, by their rest pose) moves only if the avatar
    // stays tilted, lying down or upside down, so the snow shifts over about a minute, not the moment it moves.
    constexpr F32 UP_FOLLOW_S = 3.f;
    constexpr F32 REST_UP_FOLLOW_S = 45.f;

    // a unit direction turned toward a target unit direction by the share k (0..1), kept unit
    LLVector3 follow_dir(const LLVector3& current, const LLVector3& target, F32 k)
    {
        LLVector3 v = current + (target - current) * k;
        const F32 len = v.length();
        return len > 1e-4f && std::isfinite(len) ? v / len : target;
    }

    // The roof map's rule for a hit face: blended faces count unless faint, fullbright or glowing
    bool face_counts(LLDrawable* drawable, S32 face)
    {
        LLViewerObject* vobj = drawable->getVObj();
        LLFace* f = (face >= 0 && face < drawable->getNumFaces()) ? drawable->getFace(face) : nullptr;
        const LLTextureEntry* te = vobj ? vobj->getTE((U8)llmax(face, 0)) : nullptr;
        if (!f || !te || f->getPoolType() != LLDrawPool::POOL_ALPHA)
        {
            return true;
        }
        const LLGLTFMaterial* gltf = te->getGLTFRenderMaterial();
        const F32 alpha = gltf ? gltf->mBaseColor.mV[VALPHA] : te->getColor().mV[VALPHA];
        const bool glows = te->getGlow() > 0.f || (gltf && gltf->mEmissiveColor != LLColor3::black);
        return fsweather::shelterCountsBlended(alpha, te->getFullbright(), glows ? 1.f : 0.f);
    }

    // Straight up from `from` (agent space): fs_weather_ray_hit
    bool covered_at(const LLVector3& from)
    {
        return fs_weather_ray_hit(from, from + LLVector3(0.f, 0.f, FS_WEATHER_RAY_LENGTH_M));
    }
}

// Through the world's objects: attachments count, avatars' bodies don't (LLPipeline::lineSegmentIntersectInWorld picks
// those and the name tags above the heads, so not that).
// The partitions skip drawables no camera saw last frame unless LLPipeline::sFSPickUnseen: the roof above is often
// outside the view, and the roof map that used to mark it is no longer drawn every frame.
bool fs_weather_ray_hit(const LLVector3& from, const LLVector3& to, F32* hit_dist, bool skip_self)
{
    return fs_weather_ray_hit(from, to, hit_dist, skip_self && isAgentAvatarValid() ? gAgentAvatarp.get() : nullptr);
}

bool fs_weather_ray_hit(const LLVector3& from, const LLVector3& to, F32* hit_dist, const LLVOAvatar* skip_avatar)
{
    static const U32 partitions[] = { LLViewerRegion::PARTITION_VOLUME, LLViewerRegion::PARTITION_BRIDGE,
                                      LLViewerRegion::PARTITION_AVATAR, LLViewerRegion::PARTITION_CONTROL_AV,
                                      LLViewerRegion::PARTITION_TREE };
    LLVector4a start, end, step;
    start.load3(from.mV);
    end.load3(to.mV);
    LLVector3 dir = to - from;
    dir.normVec();
    step.load3((dir * 0.01f).mV); // past a surface

    const bool pick_avatar = LLPipeline::sPickAvatar;
    LLPipeline::sPickAvatar = false; // LLVOAvatar::lineSegmentIntersect: no body hits
    const bool pick_unseen = LLPipeline::sFSPickUnseen;
    LLPipeline::sFSPickUnseen = true; // the roof above, seen by a camera or not

    // Only the regions the ray can reach: each partition's walk visits its root's objects and allocates a listener
    // per node before any bounds test, for every region in the draw distance. A region's objects stay within
    // RAY_REGION_MARGIN_M of its square (their roots lie inside it; the largest prims and linksets reach out less).
    static std::vector<LLViewerRegion*> regions; // main thread only, used within this call
    regions.clear();
    const F32 min_x = llmin(from.mV[VX], to.mV[VX]), max_x = llmax(from.mV[VX], to.mV[VX]);
    const F32 min_y = llmin(from.mV[VY], to.mV[VY]), max_y = llmax(from.mV[VY], to.mV[VY]);
    for (LLViewerRegion* region : LLWorld::getInstance()->getRegionList())
    {
        const LLVector3 origin = region->getOriginAgent(); // its south west corner
        const F32 width = region->getWidth();
        if (max_x >= origin.mV[VX] - RAY_REGION_MARGIN_M && min_x <= origin.mV[VX] + width + RAY_REGION_MARGIN_M &&
            max_y >= origin.mV[VY] - RAY_REGION_MARGIN_M && min_y <= origin.mV[VY] + width + RAY_REGION_MARGIN_M)
        {
            regions.push_back(region);
        }
    }

    bool covered = false;
    S32 self_hits = 0;
    for (S32 i = 0; i < RAY_MAX_HITS && !covered; ++i)
    {
        LLDrawable* hit = nullptr;
        S32 hit_face = -1;
        LLVector4a nearest = end;
        for (LLViewerRegion* region : regions)
        {
            for (U32 p : partitions)
            {
                LLSpatialPartition* part = region->getSpatialPartition(p);
                if (!part || !gPipeline.hasRenderType(part->mDrawableType))
                {
                    continue;
                }
                S32 face = -1;
                LLVector4a at;
                // not transparent: fully clear faces and alpha masked holes let the ray through, as the roof map
                if (LLDrawable* d = part->lineSegmentIntersect(start, nearest, false, false, true, false, &face, &at))
                {
                    hit = d;
                    hit_face = face;
                    nearest = at;
                }
            }
        }
        if (!hit)
        {
            break;
        }
        // The skipped avatar's attachments (a hat, prim hair, wings) are stepped past without counting toward the limit
        const LLViewerObject* vobj = hit->getVObj();
        if (skip_avatar && vobj && (vobj == skip_avatar || vobj->getAvatar() == skip_avatar)
            && self_hits < RAY_MAX_SELF_HITS)
        {
            ++self_hits;
            --i;
            start = nearest;
            start.add(step);
            continue;
        }
        covered = face_counts(hit, hit_face);
        if (covered && hit_dist)
        {
            *hit_dist = dist_vec(from, LLVector3(nearest.getF32ptr()));
        }
        start = nearest;
        start.add(step);
    }
    LLPipeline::sPickAvatar = pick_avatar;
    LLPipeline::sFSPickUnseen = pick_unseen;
    return covered;
}

FSAvatarWeather* FSAvatarWeather::sFast = nullptr;

void FSAvatarWeather::update(F32 dt)
{
    LL_PROFILE_ZONE_SCOPED;
    if (gCubeSnapshot)
    {
        return;
    }
    const FSWeather& weather = FSWeather::instance();
    const bool enabled = weather.loaded(); // the avatar programs read the block (FS_AVATAR_WEATHER) while loaded
    if (!weather.onAvatars() && !mEntries.empty())
    {
        clear();
    }
    // Weather: dust gathers as snow does, slower (FSWeather::lyingAmount), as sand; it never wets. Sleet, drizzle and
    // hail only wet, each at its own share (FSWeather::wetAmount): hail's pellets bounce off, sleet's flakes melt.
    const F32 snowing = weather.avatarSnowAmount();
    const F32 raining = weather.wetAmount();
    const F32 falling_sand = weather.dust() ? 1.f : 0.f;

    if (mBlock.size() != BLOCK_VEC4)
    {
        mBlock.assign(BLOCK_VEC4, LLVector4(0.f, 0.f, 0.f, 0.f));
    }
    if (weather.onAvatars() && (snowing > 0.f || raining > 0.f || mAny))
    {
        // one clamped step for the clock and for every amount: a NaN or a long hitch neither stalls the clock nor
        // jumps the snow and wetness further than a second's worth
        const F32 step = std::isnan(dt) ? 0.f : llclamp(dt, 0.f, 1.f);
        mTime += step;

        // Who is within reach, by distance: from the frame's shared list (FSWeather::nearbyAvatars), into vectors kept
        // across frames (main thread only, used within this call)
        static std::vector<fsweather::SlotCandidate> candidates;
        static std::vector<LLVOAvatar*> avatars;
        static std::vector<Entry*> entries; // each avatar's entry: an unordered_map keeps its elements where they are
        candidates.clear();
        avatars.clear();
        entries.clear();
        for (auto& entry : mEntries)
        {
            entry.second.in_reach = false;
        }
        for (const FSWeather::NearbyAvatar& nb : weather.nearbyAvatars())
        {
            LLVOAvatar* av = nb.avatar;
            if (av->isDead() || !av->mPelvisp || !av->mHeadp)
            {
                continue;
            }
            const F32 d = sqrtf(nb.dist2);
            if (d > REACH_M)
            {
                continue;
            }
            Entry& e = mEntries[av->getID()];
            e.seen = mTime;
            e.in_reach = true;
            candidates.push_back({ (U64)avatars.size(), d, e.slot });
            avatars.push_back(av);
            entries.push_back(&e);
        }
        fsweather::assignSlots(candidates, SLOT_MARGIN_M);

        bool slots_changed = false;
        bool snowy = false;
        mAny = false;
        std::fill(mBlock.begin(), mBlock.end(), LLVector4(0.f, 0.f, 0.f, 0.f));
        for (const fsweather::SlotCandidate& c : candidates)
        {
            LLVOAvatar* av = avatars[(size_t)c.key];
            Entry& e = *entries[(size_t)c.key];
            if (e.slot != c.slot)
            {
                slots_changed = true;
                e.slot = c.slot;
                e.next_ray = mTime + RAY_EVERY_S * (F32)c.slot / (F32)MAX_SLOTS; // staggered, so they don't all look at once
            }
            if (e.slot > 0 && mTime >= e.next_ray)
            {
                e.next_ray = mTime + RAY_EVERY_S;
                e.covered = covered_at(av->mHeadp->getWorldPosition() + LLVector3(0.f, 0.f, RAY_ABOVE_HEAD_M));
            }
            // without a slot nothing shows on it: it only melts and dries
            const F32 snow = fsweather::avatarSnowStep(e.snow, step, e.slot ? snowing : 0.f, raining, e.covered);
            // melting snow wets, sand blowing off does not
            e.wet = fsweather::avatarWetStep(e.wet, step, e.slot ? raining : 0.f, std::max(e.snow - snow, 0.f) * (1.f - e.sand),
                                             e.covered);
            if (e.slot && snowing > 0.f)
            {
                e.sand = fsweather::lyingMaterial(e.sand, e.snow, snow, falling_sand, step, e.covered ? 0.f : snowing);
            }
            e.snow = snow;
            mAny = mAny || e.snow > 0.f || e.wet > 0.f;
            snowy = snowy || (e.slot > 0 && e.snow > 0.f);
            if (e.slot > 0)
            {
                // the pelvis's up in agent space, and the real up seen from the pelvis (its rest pose frame, the frame
                // a rigged or system mesh's rest normals are in: z up while standing), each followed slowly
                const LLQuaternion pelvis = av->mPelvisp->getWorldRotation();
                const LLVector3 up = LLVector3::z_axis * pelvis;
                const LLVector3 rest_up = LLVector3::z_axis * ~pelvis;
                if (!e.up_set)
                {
                    e.up = up;
                    e.rest_up = rest_up;
                    e.up_set = true;
                }
                else
                {
                    e.up = follow_dir(e.up, up, 1.f - expf(-step / UP_FOLLOW_S));
                    e.rest_up = follow_dir(e.rest_up, rest_up, 1.f - expf(-step / REST_UP_FOLLOW_S));
                }
                mBlock[e.slot] = LLVector4(e.up.mV[VX], e.up.mV[VY], e.up.mV[VZ], e.snow);
                mBlock[MAX_SLOTS + 1 + e.slot] = LLVector4(e.wet, e.sand, 0.f, 0.f);
                mBlock[2 * (MAX_SLOTS + 1) + e.slot] = LLVector4(e.rest_up.mV[VX], e.rest_up.mV[VY], e.rest_up.mV[VZ], 0.f);
                LL_DEBUGS("Weather") << "avatar " << av->getID() << " slot " << e.slot << " snow " << e.snow << " wet " << e.wet
                                     << " covered " << e.covered << LL_ENDL;
            }
        }

        // Out of reach: the amount kept a while, no slot
        for (auto it = mEntries.begin(); it != mEntries.end();)
        {
            if (!it->second.in_reach)
            {
                slots_changed = slots_changed || it->second.slot != 0;
                it->second.slot = 0;
                mAny = mAny || it->second.snow > 0.f || it->second.wet > 0.f;
                if (mTime - it->second.seen > FORGET_S)
                {
                    it = mEntries.erase(it);
                    continue;
                }
            }
            ++it;
        }
        if (slots_changed)
        {
            ++mSlotGeneration;
        }
        // The lying snow's detail textures (skins/default/textures/world), the same images the ground's snow loads
        if (snowy && !mSnowColor && !mSnowMissing)
        {
            mSnowColor = LLViewerTextureManager::getFetchedTextureFromFile("world/fs_snow_color_rough.png", FTT_LOCAL_FILE, MIPMAP_YES, LLViewerFetchedTexture::BOOST_UI);
            mSnowNormal = LLViewerTextureManager::getFetchedTextureFromFile("world/fs_snow_normal_height.png", FTT_LOCAL_FILE, MIPMAP_YES, LLViewerFetchedTexture::BOOST_UI);
            // a missing file comes back as the default image
            if (!mSnowColor || !mSnowNormal || mSnowColor->getID() == IMG_DEFAULT || mSnowNormal->getID() == IMG_DEFAULT)
            {
                LL_WARNS_ONCE("FSWeather") << "The snow's textures are missing (skins/default/textures/world/fs_snow_*.png): flat snow on avatars" << LL_ENDL;
                mSnowColor = nullptr;
                mSnowNormal = nullptr;
                mSnowMissing = true;
            }
        }
        else if (!snowy)
        {
            mSnowColor = nullptr; // no snow on anyone: loaded again when it comes
            mSnowNormal = nullptr;
        }
    }
    else
    {
        std::fill(mBlock.begin(), mBlock.end(), LLVector4(0.f, 0.f, 0.f, 0.f));
        mSnowColor = nullptr;
        mSnowNormal = nullptr;
    }

    if (enabled)
    {
        bindBlock();
    }
}

void FSAvatarWeather::clear()
{
    bool had_slots = false;
    for (const auto& entry : mEntries)
    {
        had_slots = had_slots || entry.second.slot != 0;
    }
    mEntries.clear();
    mAny = false;
    if (had_slots)
    {
        ++mSlotGeneration;
    }
}

void FSAvatarWeather::fillSnow()
{
    for (auto& entry : mEntries)
    {
        if (entry.second.slot > 0 && !entry.second.covered)
        {
            entry.second.snow = 1.f;
            if (FSWeather::instance().snow() || FSWeather::instance().dust())
            {
                entry.second.sand = FSWeather::instance().dust() ? 1.f : 0.f; // filled with what falls
            }
            mAny = true;
        }
    }
}

S32 FSAvatarWeather::slot(const LLVOAvatar* av) const
{
    if (!av || LLPipeline::sImpostorRender)
    {
        return 0;
    }
    if (av->isControlAvatar())
    {
        av = av->getAttachedAvatar();
    }
    if (!av || av->isDead())
    {
        return 0;
    }
    const auto it = mEntries.find(av->getID());
    return it == mEntries.end() ? 0 : it->second.slot;
}

void FSAvatarWeather::bindBlock()
{
    if (mBlock.size() != BLOCK_VEC4)
    {
        mBlock.assign(BLOCK_VEC4, LLVector4(0.f, 0.f, 0.f, 0.f));
    }
    if (!mUBO.isAllocated())
    {
        if (!mUBO.allocate(BLOCK_VEC4 * sizeof(LLVector4), FSGPU::BUFFER_UNIFORM | FSGPU::BUFFER_UPLOAD | FSGPU::BUFFER_COPY_DST,
                           mBlock.data(), GL_DYNAMIC_DRAW))
        {
            return;
        }
        mUploaded = mBlock;
    }
    else if (mUploaded.size() != mBlock.size() || std::memcmp(mUploaded.data(), mBlock.data(), BLOCK_VEC4 * sizeof(LLVector4)) != 0)
    {
        mUBO.upload(0, BLOCK_VEC4 * sizeof(LLVector4), mBlock.data());
        mUploaded = mBlock;
    }
    // The binding point is global GL state and the programs' block index is set at link (LLGLSLShader::mapUniforms),
    // so a shader reload needs nothing more; bound every frame all the same, as cheap as checking
    glBindBufferBase(GL_UNIFORM_BUFFER, UBO_BINDING, mUBO.name());
}

void FSAvatarWeather::bindSnow(LLGLSLShader& shader, bool with_slot) const
{
    static LLStaticHashedString s_tex("fs_av_snow_tex");
    static LLStaticHashedString s_color("fs_av_snow_color");
    static LLStaticHashedString s_normal("fs_av_snow_normal");
    if (shader.getUniformLocation(s_tex) < 0)
    {
        return; // weather compiled out, or a glow program (cover only)
    }
    const S32 unit = llmin(gGLManager.mNumTextureImageUnits, (S32)LL_NUM_TEXTURE_LAYERS) - 3; // the last: soft particles
    const bool fits = unit >= shader.mActiveTextureChannels;
    if (!fits)
    {
        LL_WARNS_ONCE("FSWeather") << shader.mName << " has no texture units left for the snow's material: flat snow on avatars there"
                                   << LL_ENDL;
    }
    // without the units both name the diffuse map's (a 2D sampler of every such program), never read: fs_av_snow_tex 0
    const S32 fallback = llmax(shader.getTextureChannel(LLShaderMgr::DIFFUSE_MAP), 0);
    shader.uniform1i(s_color, fits ? unit : fallback);
    shader.uniform1i(s_normal, fits ? unit + 1 : fallback);
    const bool on = with_slot && fits && mSnowColor && mSnowNormal && mSnowColor->hasGLTexture() && mSnowNormal->hasGLTexture();
    if (on)
    {
        gGL.getTexUnit(unit)->bind(mSnowColor.get()); // wrapped and mipmapped, the image's defaults
        gGL.getTexUnit(unit + 1)->bind(mSnowNormal.get());
        gGL.getTexUnit(0)->activate();
    }
    shader.uniform1f(s_tex, on ? 1.f : 0.f);
}

void FSAvatarWeather::release()
{
    mUBO.release();
    mUploaded.clear();
    // the snow's textures go too; update() fetches them again while an avatar has snow
    mSnowColor = nullptr;
    mSnowNormal = nullptr;
}
