/**
 * @file fsshadowcasterculling.cpp
 * @brief Sun shadow caster culling with a receiver mask (FSPerfShadowCasterCulling)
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

// The light space used here is the cascade's view matrix (look() in pipeline.cpp): x and y across the
// light, z pointing back toward the light, so depth along the light grows as z falls. The sun is
// directional, so its rays are parallel to z in this space whatever projection (orthographic or the
// perspective warp) the cascade's map then uses.
//
// Receiver mask: for each cell, the smallest z (the point furthest along the light) of any receiver
// whose widened rectangle covers the cell; FLT_MAX where there is none.
// Caster test: a group is kept when some cell under its rectangle has a receiver below the group's top
// (largest z, the side nearest the light), with a depth margin. A caster can only darken points further
// along the light than itself, in the same column, so a group with no such cell shadows nothing in view.
// Footprints over FS_SCC_FINE_MAX cells are tested on a 16x16 grid of 4x4 cell minima instead, which
// can only keep more.
//
// The receivers are widened, never the casters: 32 texels of the cascade (what the shadow filters,
// the PCSS blocker search and the photo shadow jitter reach, as the near cascade cull footprint in
// generateSunShadow assumes), a quarter metre, and one cell either side for the rounding.

#include "llviewerprecompiledheaders.h"

#include "fsrender/shadows/fsshadowcasterculling.h"

#include "gltfscenemanager.h"
#include "idweatherfog.h" // <ID:Weather/>
#include "llspatialpartition.h"
#include "llformat.h"
#include "llframetimer.h"
#include "llviewercontrol.h"
#include "llviewerregion.h"
#include "v3math.h"

#include <glm/vec3.hpp>
#include <glm/vec4.hpp>

#include <algorithm>
#include <cfloat>
#include <atomic>
#include <iterator>

extern bool gCubeSnapshot;
extern bool gSnapshot;

namespace
{
    constexpr S32 FS_SCC_GRID = 64;                         // cells per side
    constexpr S32 FS_SCC_BLOCK = 4;                         // cells per side of a coarse cell
    constexpr S32 FS_SCC_COARSE = FS_SCC_GRID / FS_SCC_BLOCK;
    constexpr S32 FS_SCC_FINE_MAX = 64;                     // larger footprints use the coarse grid
    constexpr F32 FS_SCC_FILTER_TEXELS = 32.f;              // how far the shadow filters reach, in texels
    constexpr F32 FS_SCC_PAD_METRES = 0.25f;
    constexpr F32 FS_SCC_AVATAR_PAD = 4.f;                  // rigged meshes reach past avatar and bridge bounds
    constexpr F32 FS_SCC_DEPTH_EPS = 0.5f;                  // metres, at least
    constexpr F32 FS_SCC_STATS_SECONDS = 10.f;

    enum : U32 { FS_SCC_SKIP_VOLUMETRIC = 0, FS_SCC_SKIP_GLTF, FS_SCC_SKIP_VIEW, FS_SCC_SKIP_COUNT };

    struct FSReceiver
    {
        LLVector4a mMin;
        LLVector4a mMax;
    };

    struct FSCasterMask
    {
        bool        mValid = false;
        glm::vec4   mRow[3];        // light view matrix rows: x, y, z of a point
        glm::vec3   mAbsRow[3];     // their absolute values: the half size of a box
        F32         mGridX = 0.f;   // light space corner of the grid
        F32         mGridY = 0.f;
        F32         mInvCellX = 0.f;
        F32         mInvCellY = 0.f;
        F32         mDepthEps = FS_SCC_DEPTH_EPS;
        F32         mFine[FS_SCC_GRID * FS_SCC_GRID];
        F32         mCoarse[FS_SCC_COARSE * FS_SCC_COARSE];
        std::atomic<U32> mTested{ 0 };
        std::atomic<U32> mCulled{ 0 };
    };

    FSCasterMask             sMasks[4];
    std::vector<FSReceiver>  sReceivers;
    bool                     sActive = false;
    bool                     sFarCascades = false;
    S32                      sSerialCascade = -1;

    // stats, logged every FS_SCC_STATS_SECONDS
    U64         sStatTested[4] = { 0, 0, 0, 0 };
    U64         sStatCulled[4] = { 0, 0, 0, 0 };
    U32         sStatMasks[4] = { 0, 0, 0, 0 };
    U32         sStatUpdates = 0;
    U64         sStatReceivers = 0;
    U32         sStatSkipped[FS_SCC_SKIP_COUNT] = { 0, 0, 0 };

    inline void fs_light_box(const FSCasterMask& mask, const LLVector4a& lo, const LLVector4a& hi, glm::vec3& center, glm::vec3& half)
    {
        const glm::vec3 c((lo[0] + hi[0]) * 0.5f, (lo[1] + hi[1]) * 0.5f, (lo[2] + hi[2]) * 0.5f);
        const glm::vec3 h((hi[0] - lo[0]) * 0.5f, (hi[1] - lo[1]) * 0.5f, (hi[2] - lo[2]) * 0.5f);
        for (S32 r = 0; r < 3; ++r)
        {
            center[r] = mask.mRow[r].x * c.x + mask.mRow[r].y * c.y + mask.mRow[r].z * c.z + mask.mRow[r].w;
            half[r] = mask.mAbsRow[r].x * h.x + mask.mAbsRow[r].y * h.y + mask.mAbsRow[r].z * h.z;
        }
    }

    inline S32 fs_cell(F32 f)
    {
        return (S32)llclamp(floorf(f), -1.f, (F32)FS_SCC_GRID);
    }

    bool fs_volumetrics_on()
    {
        // these march the sun shadow maps through the air in view, not only on the surfaces
        static LLCachedControl<bool> sun_rays(gSavedSettings, "FSRenderSunRays", false);
        static LLCachedControl<bool> underwater_rays(gSavedSettings, "FSRenderUnderwaterRays", false);
        static LLCachedControl<bool> volumetric_fog(gSavedSettings, "FSRenderVolumetricFog", false);
        // <ID:Weather>
        if (idWeatherFogWanted())
        {
            return sun_rays || underwater_rays || idWeatherFogWantsVolume();
        }
        // </ID:Weather>
        return sun_rays || underwater_rays || volumetric_fog;
    }
}

bool FSShadowCasterCulling::beginUpdate(LLCullResult* main_cull, bool far_cascades)
{
    for (FSCasterMask& mask : sMasks)
    {
        mask.mValid = false;
    }
    sActive = false;
    sSerialCascade = -1;

    static LLCachedControl<bool> enabled(gSavedSettings, "FSPerfShadowCasterCulling", false);
    if (!enabled)
    {
        if (!sReceivers.empty() || sReceivers.capacity())
        {
            std::vector<FSReceiver>().swap(sReceivers);
        }
        return false;
    }
    if (!main_cull || gCubeSnapshot || gSnapshot)
    {
        ++sStatSkipped[FS_SCC_SKIP_VIEW];
        return false;
    }
    if (fs_volumetrics_on())
    {
        ++sStatSkipped[FS_SCC_SKIP_VOLUMETRIC];
        return false;
    }
    if (LL::GLTFSceneManager::instanceExists() && !LL::GLTFSceneManager::instance().mObjects.empty())
    {
        ++sStatSkipped[FS_SCC_SKIP_GLTF];
        return false;
    }
    LL_PROFILE_ZONE_SCOPED_CATEGORY_PIPELINE;

    sReceivers.clear();
    const LLVector4a avatar_pad(FS_SCC_AVATAR_PAD, FS_SCC_AVATAR_PAD, FS_SCC_AVATAR_PAD, 0.f);
    bool bad_bounds = false;    // a receiver that can't be placed: no masks this update
    auto add_groups = [&avatar_pad, &bad_bounds](LLCullResult::sg_iterator begin, LLCullResult::sg_iterator end)
    {
        for (LLCullResult::sg_iterator i = begin; i != end; ++i)
        {
            LLSpatialGroup* group = *i;
            if (!group || group->isDead() || group->isEmpty())
            {
                continue;
            }
            LLSpatialPartition* part = group->getSpatialPartition();
            // bridge inner groups are in bridge space; the bridge itself is in the region's bridge
            // partition with agent space bounds
            if (!part || part->isBridge())
            {
                continue;
            }
            const U32 type = part->mPartitionType;
            if (type == LLViewerRegion::PARTITION_HUD || type == LLViewerRegion::PARTITION_HUD_PARTICLE)
            {
                continue;
            }
            const LLVector4a* ext = group->getObjectExtents();
            FSReceiver rec;
            rec.mMin = ext[0];
            rec.mMax = ext[1];
            if (!(rec.mMin[0] <= rec.mMax[0] && rec.mMin[1] <= rec.mMax[1] && rec.mMin[2] <= rec.mMax[2]) ||
                !llfinite(rec.mMin[0] + rec.mMin[1] + rec.mMin[2] + rec.mMax[0] + rec.mMax[1] + rec.mMax[2]))
            {
                bad_bounds = true;
                continue;
            }
            if (type == LLViewerRegion::PARTITION_AVATAR || type == LLViewerRegion::PARTITION_CONTROL_AV ||
                type == LLViewerRegion::PARTITION_BRIDGE)
            {
                rec.mMin.sub(avatar_pad);
                rec.mMax.add(avatar_pad);
            }
            sReceivers.push_back(rec);
        }
    };
    add_groups(main_cull->beginVisibleGroups(), main_cull->endVisibleGroups());
    add_groups(main_cull->beginDrawableGroups(), main_cull->endDrawableGroups());
    if (bad_bounds)
    {
        ++sStatSkipped[FS_SCC_SKIP_VIEW];
        return false;
    }

    sActive = true;
    sFarCascades = far_cascades;
    ++sStatUpdates;
    sStatReceivers += sReceivers.size();
    return true;
}

void FSShadowCasterCulling::buildCascade(S32 cascade, const glm::mat4& view, const LLVector3* slice, const LLVector3& eye,
                                         F32 texel_size, U32 map_size, bool ortho_snapped)
{
    if (!sActive || cascade < 0 || cascade > 3 || !slice)
    {
        return;
    }
    FSCasterMask& mask = sMasks[cascade];
    mask.mValid = false;
    if (cascade >= 2 && !sFarCascades)
    {
        return;
    }
    LL_PROFILE_ZONE_SCOPED_CATEGORY_PIPELINE;

    for (S32 r = 0; r < 3; ++r)
    {
        mask.mRow[r] = glm::vec4(view[0][r], view[1][r], view[2][r], view[3][r]);
        mask.mAbsRow[r] = glm::vec3(fabsf(view[0][r]), fabsf(view[1][r]), fabsf(view[2][r]));
    }

    // the slice: agent space box, and light space rectangle and furthest depth. Cascade 0 also takes in
    // what is nearer than its slice (the shader gives it everything in front of its far split).
    LLVector4a slice_min;
    LLVector4a slice_max;
    slice_min.load3(slice[0].mV);
    slice_max = slice_min;
    F32 lx0 = FLT_MAX, lx1 = -FLT_MAX, ly0 = FLT_MAX, ly1 = -FLT_MAX, lz0 = FLT_MAX;
    const U32 points = cascade == 0 ? 9 : 8;
    for (U32 i = 0; i < points; ++i)
    {
        const LLVector3& p = i < 8 ? slice[i] : eye;
        LLVector4a pa;
        pa.load3(p.mV);
        slice_min.setMin(slice_min, pa);
        slice_max.setMax(slice_max, pa);
        const F32 x = mask.mRow[0].x * p.mV[0] + mask.mRow[0].y * p.mV[1] + mask.mRow[0].z * p.mV[2] + mask.mRow[0].w;
        const F32 y = mask.mRow[1].x * p.mV[0] + mask.mRow[1].y * p.mV[1] + mask.mRow[1].z * p.mV[2] + mask.mRow[1].w;
        const F32 z = mask.mRow[2].x * p.mV[0] + mask.mRow[2].y * p.mV[1] + mask.mRow[2].z * p.mV[2] + mask.mRow[2].w;
        lx0 = llmin(lx0, x);
        lx1 = llmax(lx1, x);
        ly0 = llmin(ly0, y);
        ly1 = llmax(ly1, y);
        lz0 = llmin(lz0, z);
    }
    if (!llfinite(lx0) || !llfinite(lx1) || !llfinite(ly0) || !llfinite(ly1) || !llfinite(lz0) ||
        lx1 - lx0 < 0.f || ly1 - ly0 < 0.f)
    {
        return;
    }

    // the cascade's texels: a snapped map has the same everywhere; otherwise the perspective warp makes
    // them bigger away from its origin, so take several times the average over the slice
    const F32 extent = llmax(lx1 - lx0, ly1 - ly0);
    F32 texel = extent / (F32)llmax(map_size, 1U) * (ortho_snapped ? 1.f : 4.f);
    if (llfinite(texel_size) && texel_size > texel)
    {
        texel = texel_size;
    }
    const F32 pad = FS_SCC_FILTER_TEXELS * texel + FS_SCC_PAD_METRES;
    mask.mDepthEps = llmax(FS_SCC_DEPTH_EPS, 4.f * texel);

    mask.mGridX = lx0 - pad;
    mask.mGridY = ly0 - pad;
    const F32 cell_x = (lx1 - lx0 + 2.f * pad) / (F32)FS_SCC_GRID;
    const F32 cell_y = (ly1 - ly0 + 2.f * pad) / (F32)FS_SCC_GRID;
    if (!(cell_x > 0.f) || !(cell_y > 0.f) || !llfinite(cell_x) || !llfinite(cell_y))
    {
        return;
    }
    mask.mInvCellX = 1.f / cell_x;
    mask.mInvCellY = 1.f / cell_y;

    std::fill(std::begin(mask.mFine), std::end(mask.mFine), FLT_MAX);

    for (const FSReceiver& rec : sReceivers)
    {
        // the part of it in the slice
        LLVector4a lo;
        LLVector4a hi;
        lo.setMax(rec.mMin, slice_min);
        hi.setMin(rec.mMax, slice_max);
        if (lo[0] > hi[0] || lo[1] > hi[1] || lo[2] > hi[2])
        {
            continue;
        }
        glm::vec3 c;
        glm::vec3 h;
        fs_light_box(mask, lo, hi, c, h);
        const F32 x0 = llmax(c.x - h.x, lx0);
        const F32 x1 = llmin(c.x + h.x, lx1);
        const F32 y0 = llmax(c.y - h.y, ly0);
        const F32 y1 = llmin(c.y + h.y, ly1);
        if (!(x0 <= x1) || !(y0 <= y1))
        {
            continue;
        }
        const F32 zmin = llmax(c.z - h.z, lz0);

        const S32 ix0 = llmax(fs_cell((x0 - pad - mask.mGridX) * mask.mInvCellX) - 1, 0);
        const S32 ix1 = llmin(fs_cell((x1 + pad - mask.mGridX) * mask.mInvCellX) + 1, FS_SCC_GRID - 1);
        const S32 iy0 = llmax(fs_cell((y0 - pad - mask.mGridY) * mask.mInvCellY) - 1, 0);
        const S32 iy1 = llmin(fs_cell((y1 + pad - mask.mGridY) * mask.mInvCellY) + 1, FS_SCC_GRID - 1);
        for (S32 y = iy0; y <= iy1; ++y)
        {
            F32* row = mask.mFine + y * FS_SCC_GRID;
            for (S32 x = ix0; x <= ix1; ++x)
            {
                row[x] = llmin(row[x], zmin);
            }
        }
    }

    for (S32 cy = 0; cy < FS_SCC_COARSE; ++cy)
    {
        for (S32 cx = 0; cx < FS_SCC_COARSE; ++cx)
        {
            F32 m = FLT_MAX;
            for (S32 y = cy * FS_SCC_BLOCK; y < (cy + 1) * FS_SCC_BLOCK; ++y)
            {
                for (S32 x = cx * FS_SCC_BLOCK; x < (cx + 1) * FS_SCC_BLOCK; ++x)
                {
                    m = llmin(m, mask.mFine[y * FS_SCC_GRID + x]);
                }
            }
            mask.mCoarse[cy * FS_SCC_COARSE + cx] = m;
        }
    }

    mask.mValid = true;
    ++sStatMasks[cascade];
}

void FSShadowCasterCulling::setSerialCascade(S32 cascade)
{
    sSerialCascade = cascade;
}

bool FSShadowCasterCulling::culls(S32 cascade, LLSpatialGroup* group)
{
    if (cascade < 0 || cascade > 3 || !group)
    {
        return false;
    }
    FSCasterMask& mask = sMasks[cascade];
    if (!mask.mValid)
    {
        return false;
    }

    // static objects only, in the region octrees (agent space)
    LLSpatialPartition* part = group->getSpatialPartition();
    if (!part || part->isBridge())
    {
        return false;
    }
    const U32 type = part->mPartitionType;
    if (type != LLViewerRegion::PARTITION_VOLUME && type != LLViewerRegion::PARTITION_TREE &&
        type != LLViewerRegion::PARTITION_GRASS)
    {
        return false;
    }

    const LLVector4a* ext = group->getObjectExtents();
    glm::vec3 c;
    glm::vec3 h;
    fs_light_box(mask, ext[0], ext[1], c, h);
    mask.mTested.fetch_add(1, std::memory_order_relaxed);

    const F32 fx0 = (c.x - h.x - mask.mGridX) * mask.mInvCellX;
    const F32 fx1 = (c.x + h.x - mask.mGridX) * mask.mInvCellX;
    const F32 fy0 = (c.y - h.y - mask.mGridY) * mask.mInvCellY;
    const F32 fy1 = (c.y + h.y - mask.mGridY) * mask.mInvCellY;
    const F32 top = c.z + h.z + mask.mDepthEps;
    if (!(fx0 <= fx1) || !(fy0 <= fy1) || !llfinite(top))
    {
        return false;   // not a number somewhere: keep it
    }

    bool keep = false;
    if (fx1 >= 0.f && fx0 < (F32)FS_SCC_GRID && fy1 >= 0.f && fy0 < (F32)FS_SCC_GRID)
    {
        // outside the grid there is no receiver at all
        const S32 ix0 = llmax(fs_cell(fx0), 0);
        const S32 ix1 = llmin(fs_cell(fx1), FS_SCC_GRID - 1);
        const S32 iy0 = llmax(fs_cell(fy0), 0);
        const S32 iy1 = llmin(fs_cell(fy1), FS_SCC_GRID - 1);
        if ((ix1 - ix0 + 1) * (iy1 - iy0 + 1) > FS_SCC_FINE_MAX)
        {
            for (S32 y = iy0 / FS_SCC_BLOCK; !keep && y <= iy1 / FS_SCC_BLOCK; ++y)
            {
                const F32* row = mask.mCoarse + y * FS_SCC_COARSE;
                for (S32 x = ix0 / FS_SCC_BLOCK; x <= ix1 / FS_SCC_BLOCK; ++x)
                {
                    if (row[x] < top)
                    {
                        keep = true;
                        break;
                    }
                }
            }
        }
        else
        {
            for (S32 y = iy0; !keep && y <= iy1; ++y)
            {
                const F32* row = mask.mFine + y * FS_SCC_GRID;
                for (S32 x = ix0; x <= ix1; ++x)
                {
                    if (row[x] < top)
                    {
                        keep = true;
                        break;
                    }
                }
            }
        }
    }
    if (keep)
    {
        return false;
    }
    mask.mCulled.fetch_add(1, std::memory_order_relaxed);
    return true;
}

bool FSShadowCasterCulling::cullsSerial(LLSpatialGroup* group)
{
    return sSerialCascade >= 0 && culls(sSerialCascade, group);
}

void FSShadowCasterCulling::endUpdate()
{
    for (S32 c = 0; c < 4; ++c)
    {
        FSCasterMask& mask = sMasks[c];
        mask.mValid = false;
        sStatTested[c] += mask.mTested.exchange(0, std::memory_order_relaxed);
        sStatCulled[c] += mask.mCulled.exchange(0, std::memory_order_relaxed);
    }
    sActive = false;
    sSerialCascade = -1;

    static LLCachedControl<bool> enabled(gSavedSettings, "FSPerfShadowCasterCulling", false);
    static LLFrameTimer sStatTimer;
    if (sStatTimer.getElapsedTimeF32() < FS_SCC_STATS_SECONDS)
    {
        return;
    }
    if (enabled && (sStatUpdates || sStatSkipped[FS_SCC_SKIP_VOLUMETRIC] || sStatSkipped[FS_SCC_SKIP_GLTF]))
    {
        std::string cascades;
        for (S32 c = 0; c < 4; ++c)
        {
            cascades += llformat("%scascade %d: %llu of %llu groups culled over %u masks", c ? "; " : "", c,
                                 (unsigned long long)sStatCulled[c], (unsigned long long)sStatTested[c], sStatMasks[c]);
        }
        LL_INFOS("FSShadowCasterCulling") << "Shadow caster culling: " << sStatUpdates << " sun shadow updates, "
            << (sStatUpdates ? sStatReceivers / sStatUpdates : 0) << " receivers each; " << cascades
            << "; not used in " << sStatSkipped[FS_SCC_SKIP_VOLUMETRIC] << " updates for sun rays, underwater rays or volumetric fog, "
            << sStatSkipped[FS_SCC_SKIP_GLTF] << " for GLTF scenes" << LL_ENDL;
    }
    for (S32 c = 0; c < 4; ++c)
    {
        sStatTested[c] = 0;
        sStatCulled[c] = 0;
        sStatMasks[c] = 0;
    }
    sStatUpdates = 0;
    sStatReceivers = 0;
    for (U32& skipped : sStatSkipped)
    {
        skipped = 0;
    }
    sStatTimer.reset();
}
