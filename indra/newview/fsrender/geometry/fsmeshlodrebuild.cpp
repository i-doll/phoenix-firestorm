/**
 * @file fsmeshlodrebuild.cpp
 * @brief Rebuilds broken low levels of detail of static meshes locally from a better one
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

#include "llviewerprecompiledheaders.h"
#include "fsrender/geometry/fsmeshlodrebuild.h"

#include "fsyspath.h"
#include "lldir.h"
#include "llfile.h"
#include "llfilesystem.h"
#include "llframetimer.h"
#include "llmeshoptimizer.h"
#include "llmeshrepository.h"
#include "llprimitive.h"
#include "llviewercontrol.h"
#include "llviewerobject.h"
#include "llviewerobjectlist.h"
#include "llvolume.h"
#include "llvolumemgr.h"
#include "llvovolume.h"
#include "workqueue.h"

// LLMeshOptimizer::simplify passes no options; the border lock and attribute weights need the library itself
#include "meshoptimizer.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace
{
    typedef LLVolume::face_list_t faces_t;

    // Bump when the simplification or the file layout changes: older cache entries are then ignored and replaced
    // 2: the source's shape in the header, and entries without faces for LODs judged fine
    constexpr U32 ALGO_VERSION = 2;
    constexpr U32 FILE_MAGIC = 0x4C4D5346; // "FSML"

    // Jobs posted at once, on the "FSMeshLOD" thread. The cache files are read and written without a lock of
    // their own (two keys can share a file name), which holds only while there is never more than one job.
    constexpr size_t MAX_IN_FLIGHT = 1;
    constexpr size_t MAX_CANDIDATES = 1024;     // LODs waiting to be judged; the smallest on screen drop first
    constexpr S32 MAX_EVALS_PER_FRAME = 8;      // candidates judged per frame (each may copy a source LOD)
    constexpr size_t MAX_STATES = 20000;        // remembered verdicts before the plain ones are forgotten
    constexpr S32 SWEEP_PER_FRAME = 128;        // states checked per frame for a mesh nobody uses any more
    constexpr F64 REBUILD_INTERVAL = 0.15;      // objects showing swapped faces are rebuilt in batches this far apart
    constexpr U32 MIN_TRIANGLES = 64;           // whole mesh floor, so silhouettes survive on small meshes
    constexpr U32 MIN_FACE_TRIANGLES = 4;       // per face floor
    constexpr F64 STATS_INTERVAL = 10.0;
    constexpr U32 MAX_FILE_PAYLOAD = 64 * 1024 * 1024;
    constexpr U64 MIN_ENTRY_COST = 4096;        // what a cache file counts against the cap at least, so small
                                                // "fine" entries can't pile up by the hundred thousand
    static_assert(MAX_IN_FLIGHT == 1, "cache files are not locked per file");

    // How far from the source shape the simplifier may stray, relative to the mesh size, by LOD steps down
    constexpr F32 ERROR_LIMITS[3] = { 0.02f, 0.06f, 0.15f };
    // Normals (x, y, z) and texture coordinates (u, v), against position error. Low: distant LODs mostly
    // need the outline, and seams are kept anyway since split vertices count as seams.
    constexpr F32 ATTRIBUTE_WEIGHTS[5] = { 0.25f, 0.25f, 0.25f, 0.1f, 0.1f };

    struct Key
    {
        LLVolumeParams mParams;
        S32 mLOD;

        bool operator<(const Key& rhs) const
        {
            if (mLOD != rhs.mLOD)
            {
                return mLOD < rhs.mLOD;
            }
            return mParams < rhs.mParams;
        }
    };

    struct Shape
    {
        U32 mTris = 0;
        F32 mExtent[3] = { 0.f, 0.f, 0.f };

        F32 largest() const { return llmax(mExtent[0], llmax(mExtent[1], mExtent[2])); }
        F32 smallest() const { return llmin(mExtent[0], llmin(mExtent[1], mExtent[2])); }
    };

    Shape measure(const faces_t& faces)
    {
        Shape shape;
        bool any = false;
        LLVector4a lo, hi;
        for (const LLVolumeFace& face : faces)
        {
            shape.mTris += (U32)llmax(face.mNumIndices, 0) / 3;
            // Faces under 3 vertices carry a dummy 1 cm box
            if (face.mNumVertices < 3 || !face.mExtents)
            {
                continue;
            }
            if (!any)
            {
                lo = face.mExtents[0];
                hi = face.mExtents[1];
                any = true;
            }
            else
            {
                lo.setMin(lo, face.mExtents[0]);
                hi.setMax(hi, face.mExtents[1]);
            }
        }
        if (any)
        {
            for (S32 i = 0; i < 3; ++i)
            {
                shape.mExtent[i] = llmax(0.f, hi[i] - lo[i]);
            }
        }
        return shape;
    }

    // Whether target looks like a LOD made to cut land impact rather than to be seen. min_ratio applies to
    // the next LOD down; each further step allows 4 times fewer triangles, as the uploader's own LODs have.
    bool isBroken(const Shape& target, const Shape& source, S32 steps, F32 min_ratio)
    {
        if (source.mTris == 0)
        {
            return false;
        }
        if (target.mTris == 0)
        {
            return true;
        }
        const F32 ratio_limit = min_ratio * powf(0.25f, (F32)llmax(steps - 1, 0));
        if ((F32)target.mTris < ratio_limit * (F32)source.mTris)
        {
            return true;
        }

        const F32 source_size = source.largest();
        if (source_size <= 0.f)
        {
            return false;
        }
        // Shrunk to a fraction of the shape: a spike or a dot from afar
        if (target.largest() < 0.25f * source_size)
        {
            return true;
        }
        // Flattened to a plane or line where the source has depth
        if (source.smallest() > 0.02f * source_size && target.smallest() < 0.002f * source_size)
        {
            return true;
        }
        return false;
    }

    void computeExtents(LLVolumeFace& face)
    {
        LLVector4a& lo = face.mExtents[0];
        LLVector4a& hi = face.mExtents[1];
        if (face.mNumVertices < 3)
        {
            // as LLVolume::unpackVolumeFaces does for empty faces
            lo.splat(-0.005f);
            hi.splat(0.005f);
        }
        else
        {
            lo = hi = face.mPositions[0];
            for (S32 i = 1; i < face.mNumVertices; ++i)
            {
                lo.setMin(lo, face.mPositions[i]);
                hi.setMax(hi, face.mPositions[i]);
            }
        }
        face.mCenter->setAdd(lo, hi);
        face.mCenter->mul(0.5f);

        if (face.mNumVertices > 0 && face.mTexCoords)
        {
            LLVector2& lo_tc = face.mTexCoordExtents[0];
            LLVector2& hi_tc = face.mTexCoordExtents[1];
            lo_tc = hi_tc = face.mTexCoords[0];
            for (S32 i = 1; i < face.mNumVertices; ++i)
            {
                update_min_max(lo_tc, hi_tc, face.mTexCoords[i]);
            }
        }
        else
        {
            face.mTexCoordExtents[0].set(0.f, 0.f);
            face.mTexCoordExtents[1].set(1.f, 1.f);
        }
    }

    // Simplifies one face to about target_indices, keeping its open edges (where it meets the other faces)
    // in place so no cracks open between faces. dst gets compact, not yet cache optimized data.
    bool simplifyFace(const LLVolumeFace& src, U32 target_indices, F32 error_limit, LLVolumeFace& dst)
    {
        const U32 num_verts = (U32)src.mNumVertices;
        const U32 num_indices = (U32)src.mNumIndices;

        std::vector<F32> attributes(num_verts * 5);
        for (U32 v = 0; v < num_verts; ++v)
        {
            const F32* n = src.mNormals[v].getF32ptr();
            F32* a = &attributes[v * 5];
            a[0] = n[0];
            a[1] = n[1];
            a[2] = n[2];
            a[3] = src.mTexCoords[v].mV[0];
            a[4] = src.mTexCoords[v].mV[1];
        }

        std::vector<U16> indices(num_indices);
        size_t count = num_indices;
        if (target_indices < num_indices)
        {
            F32 result_error = 0.f;
            count = meshopt_simplifyWithAttributes(indices.data(), src.mIndices, num_indices,
                (const float*)src.mPositions, num_verts, sizeof(LLVector4a),
                attributes.data(), 5 * sizeof(F32), ATTRIBUTE_WEIGHTS, 5, nullptr,
                target_indices, error_limit, meshopt_SimplifyLockBorder, &result_error);
            // Far off target: the error limit stopped it, allow a looser shape rather than keep the cost
            if (count > (size_t)target_indices * 2 && error_limit < 0.5f)
            {
                count = meshopt_simplifyWithAttributes(indices.data(), src.mIndices, num_indices,
                    (const float*)src.mPositions, num_verts, sizeof(LLVector4a),
                    attributes.data(), 5 * sizeof(F32), ATTRIBUTE_WEIGHTS, 5, nullptr,
                    target_indices, 0.5f, meshopt_SimplifyLockBorder, &result_error);
            }
        }
        if (count < 3 || count >= num_indices)
        {
            // Nothing gained or everything lost: keep the source triangles
            std::copy(src.mIndices, src.mIndices + num_indices, indices.begin());
            count = num_indices;
        }

        // Drop the vertices no triangle uses any more (and weld the ones tangent generation split)
        std::vector<unsigned int> remap(num_verts);
        const size_t unique = LLMeshOptimizer::generateRemapMultiU16(remap.data(), indices.data(), count,
            src.mPositions, src.mNormals, src.mTexCoords, num_verts);
        if (unique == 0 || unique > num_verts)
        {
            return false;
        }

        dst.resizeVertices((S32)unique);
        dst.resizeIndices((S32)count);
        if (dst.mNumVertices != (S32)unique || dst.mNumIndices != (S32)count)
        {
            return false; // out of memory
        }
        LLMeshOptimizer::remapPositionsBuffer(dst.mPositions, src.mPositions, num_verts, remap.data());
        LLMeshOptimizer::remapNormalsBuffer(dst.mNormals, src.mNormals, num_verts, remap.data());
        LLMeshOptimizer::remapUVBuffer(dst.mTexCoords, src.mTexCoords, num_verts, remap.data());
        LLMeshOptimizer::remapIndexBufferU16(dst.mIndices, indices.data(), count, remap.data());

        dst.mID = src.mID;
        dst.mTypeMask = src.mTypeMask;
        dst.mNormalizedScale = src.mNormalizedScale;
        dst.mOptimized = false;
        computeExtents(dst);
        return true;
    }

    // Each face (one per texture entry, same count and order as the source) gets about a quarter of the
    // source's triangles per LOD step down, never more than it had, never under the floors.
    bool simplifyFaces(const faces_t& source, U32 source_tris, S32 steps, faces_t& out)
    {
        F32 keep = powf(0.25f, (F32)steps);
        if (source_tris > 0)
        {
            keep = llmax(keep, (F32)MIN_TRIANGLES / (F32)source_tris);
        }
        keep = llmin(keep, 1.f);
        const F32 error_limit = ERROR_LIMITS[llclamp(steps - 1, 0, 2)];

        out.clear();
        out.resize(source.size());
        for (size_t i = 0; i < source.size(); ++i)
        {
            const LLVolumeFace& src = source[i];
            if (src.mNumIndices < 3 || src.mNumVertices < 3 || !src.mIndices)
            {
                out[i] = src;
                continue;
            }
            const U32 face_tris = (U32)src.mNumIndices / 3;
            const U32 target_tris = llclamp((U32)ceilf((F32)face_tris * keep), llmin(face_tris, MIN_FACE_TRIANGLES), face_tris);
            if (!simplifyFace(src, target_tris * 3, error_limit, out[i]))
            {
                out.clear();
                return false;
            }
        }
        return true;
    }

    // What simplifyFaces and measure read of a resident LOD (positions, normals, texture coordinates, indices,
    // bounds), without its tangents and weights. Main thread. False when out of memory.
    bool copyForSimplify(const faces_t& src, faces_t& dst)
    {
        dst.clear();
        dst.resize(src.size());
        for (size_t i = 0; i < src.size(); ++i)
        {
            const LLVolumeFace& s = src[i];
            LLVolumeFace& d = dst[i];
            d.mID = s.mID;
            d.mTypeMask = s.mTypeMask;
            d.mNormalizedScale = s.mNormalizedScale;
            d.mExtents[0] = s.mExtents[0];
            d.mExtents[1] = s.mExtents[1];
            *d.mCenter = *s.mCenter;
            d.mTexCoordExtents[0] = s.mTexCoordExtents[0];
            d.mTexCoordExtents[1] = s.mTexCoordExtents[1];

            const S32 num_verts = (s.mNumVertices > 0 && s.mPositions) ? s.mNumVertices : 0;
            const S32 num_indices = (s.mNumIndices > 0 && s.mIndices) ? s.mNumIndices : 0;
            d.resizeVertices(num_verts);
            d.resizeIndices(num_indices);
            if (d.mNumVertices != num_verts || d.mNumIndices != num_indices)
            {
                dst.clear();
                return false;
            }
            if (num_verts)
            {
                memcpy(d.mPositions, s.mPositions, sizeof(LLVector4a) * num_verts);
                if (s.mNormals)
                {
                    memcpy(d.mNormals, s.mNormals, sizeof(LLVector4a) * num_verts);
                }
                else
                {
                    memset(d.mNormals, 0, sizeof(LLVector4a) * num_verts);
                }
                if (s.mTexCoords)
                {
                    memcpy(d.mTexCoords, s.mTexCoords, sizeof(LLVector2) * num_verts);
                }
                else
                {
                    std::fill_n(d.mTexCoords, num_verts, LLVector2::zero);
                }
            }
            if (num_indices)
            {
                memcpy(d.mIndices, s.mIndices, sizeof(U16) * num_indices);
            }
        }
        return true;
    }

    // Vertex cache order and MikkTSpace tangents, as LLVolume::unpackVolumeFaces does for every mesh LOD
    bool finishFaces(faces_t& faces)
    {
        for (LLVolumeFace& face : faces)
        {
            if (!face.mOptimized && face.mNumIndices >= 3 && face.mNumVertices >= 3)
            {
                if (!face.cacheOptimize(true))
                {
                    return false;
                }
            }
        }
        return true;
    }

    //------------------------------------------------------------------------
    // Disk cache: one file per mesh, sculpt flags, LOD and source LOD, holding the simplified faces before
    // cache optimization (which is redone on load, it also makes the tangents), or no faces when the LOD
    // was judged fine. Both keep the source's shape, so the LOD is judged again on every load with the
    // FSMeshLODRebuildMinRatio of the day, without decoding the source.

    struct FileHeader
    {
        U32 mMagic;
        U32 mVersion;
        U8 mMeshID[16];
        U32 mLODs;          // lod | source << 8 | faces << 16; no faces: judged fine against the source
        U32 mPayloadBytes;
        U32 mChecksum;      // FNV-1a of the payload
        U32 mSourceTris;
        F32 mSourceExtent[3];
    };
    static_assert(sizeof(FileHeader) == 52, "FileHeader must have no padding");

    // The cache's shared bookkeeping, never held across a file operation. The files themselves are only
    // touched by the one job at a time (MAX_IN_FLIGHT), each path by the job for that key.
    std::mutex sCacheMutex;
    std::atomic<bool> sCacheScanned{ false };   // set once sCacheBytes and sCachedNames are filled
    std::mutex sCacheScanMutex;                 // one scan at a time (scanCache)
    U64 sCacheBytes = 0;                        // sCacheMutex
    std::unordered_set<std::string> sCachedNames; // sCacheMutex: the entries holding faces

    U64 entryCost(U64 bytes)
    {
        return llmax(bytes, MIN_ENTRY_COST);
    }

    // The main thread: whether the job will find faces in the cache, so it needs no copy of the source.
    // False until the folder is indexed.
    bool hasCachedFaces(const std::string& name)
    {
        if (!sCacheScanned.load(std::memory_order_acquire))
        {
            return false;
        }
        std::lock_guard<std::mutex> lock(sCacheMutex);
        return sCachedNames.count(name) != 0;
    }

    // An entry that turned out missing or damaged
    void forgetEntry(const std::string& name, U64 bytes)
    {
        std::lock_guard<std::mutex> lock(sCacheMutex);
        sCachedNames.erase(name);
        const U64 cost = bytes ? entryCost(bytes) : 0;
        sCacheBytes = cost <= sCacheBytes ? sCacheBytes - cost : 0;
    }

    U32 checksum(const U8* data, size_t size)
    {
        U32 hash = 2166136261u;
        for (size_t i = 0; i < size; ++i)
        {
            hash = (hash ^ data[i]) * 16777619u;
        }
        return hash;
    }

    void serialize(const faces_t& faces, std::vector<U8>& out)
    {
        auto put = [&out](const void* data, size_t size)
        {
            const U8* bytes = (const U8*)data;
            out.insert(out.end(), bytes, bytes + size);
        };
        for (const LLVolumeFace& face : faces)
        {
            const S32 id = face.mID;
            const U32 type = face.mTypeMask;
            const U32 num_verts = (U32)llmax(face.mNumVertices, 0);
            const U32 num_indices = (U32)llmax(face.mNumIndices, 0);
            put(&id, sizeof(id));
            put(&type, sizeof(type));
            put(face.mNormalizedScale.mV, sizeof(F32) * 3);
            put(&num_verts, sizeof(num_verts));
            put(&num_indices, sizeof(num_indices));
            for (U32 v = 0; v < num_verts; ++v)
            {
                put(face.mPositions[v].getF32ptr(), sizeof(F32) * 3);
            }
            for (U32 v = 0; v < num_verts; ++v)
            {
                put(face.mNormals[v].getF32ptr(), sizeof(F32) * 3);
            }
            if (num_verts)
            {
                put(face.mTexCoords, sizeof(LLVector2) * num_verts);
            }
            if (num_indices)
            {
                put(face.mIndices, sizeof(U16) * num_indices);
            }
            if (num_indices & 1)
            {
                const U16 pad = 0;
                put(&pad, sizeof(pad));
            }
        }
    }

    bool deserialize(const U8* data, size_t size, U32 num_faces, faces_t& out)
    {
        size_t pos = 0;
        auto get = [&](void* dest, size_t bytes) -> bool
        {
            if (bytes > size - pos)
            {
                return false;
            }
            memcpy(dest, data + pos, bytes);
            pos += bytes;
            return true;
        };

        out.clear();
        out.resize(num_faces);
        for (U32 f = 0; f < num_faces; ++f)
        {
            LLVolumeFace& face = out[f];
            S32 id = 0;
            U32 type = 0, num_verts = 0, num_indices = 0;
            F32 scale[3];
            if (!get(&id, sizeof(id)) || !get(&type, sizeof(type)) || !get(scale, sizeof(scale)) ||
                !get(&num_verts, sizeof(num_verts)) || !get(&num_indices, sizeof(num_indices)) ||
                num_verts > 65536 || num_indices % 3 != 0 || num_indices > MAX_FILE_PAYLOAD / sizeof(U16))
            {
                return false;
            }
            face.resizeVertices((S32)num_verts);
            face.resizeIndices((S32)num_indices);
            if (face.mNumVertices != (S32)num_verts || face.mNumIndices != (S32)num_indices)
            {
                return false;
            }
            for (U32 v = 0; v < num_verts; ++v)
            {
                F32 p[3];
                if (!get(p, sizeof(p)))
                {
                    return false;
                }
                face.mPositions[v].set(p[0], p[1], p[2]);
            }
            for (U32 v = 0; v < num_verts; ++v)
            {
                F32 n[3];
                if (!get(n, sizeof(n)))
                {
                    return false;
                }
                face.mNormals[v].set(n[0], n[1], n[2]);
            }
            if ((num_verts && !get(face.mTexCoords, sizeof(LLVector2) * num_verts)) ||
                (num_indices && !get(face.mIndices, sizeof(U16) * num_indices)))
            {
                return false;
            }
            if (num_indices & 1)
            {
                U16 pad;
                if (!get(&pad, sizeof(pad)))
                {
                    return false;
                }
            }
            for (U32 i = 0; i < num_indices; ++i)
            {
                if (face.mIndices[i] >= num_verts)
                {
                    return false;
                }
            }
            face.mID = id;
            face.mTypeMask = type;
            face.mNormalizedScale.set(scale[0], scale[1], scale[2]);
            face.mOptimized = false;
            computeExtents(face);
        }
        return pos == size;
    }

    bool isEntryName(const std::string& name)
    {
        return name.size() > 4 && name.compare(name.size() - 4, 4, ".fml") == 0;
    }

    // The job's thread. Indexes the folder once per session, removing leftovers of interrupted writes.
    void scanCache(const std::string& dir)
    {
        if (sCacheScanned.load(std::memory_order_acquire))
        {
            return;
        }
        // Two jobs on different workers both scanned: the later one deleted the .tmp the earlier job's write was
        // still filling, and its swap dropped the names and bytes written since the first scan
        std::lock_guard<std::mutex> scan_lock(sCacheScanMutex);
        if (sCacheScanned.load(std::memory_order_acquire))
        {
            return;
        }
        LLFile::mkdir(dir);

        U64 total = 0;
        std::unordered_set<std::string> names;
        std::vector<std::filesystem::path> stale;
        std::error_code ec;
        for (std::filesystem::directory_iterator iter(fsyspath(dir), ec), end; !ec && iter != end; iter.increment(ec))
        {
            std::error_code entry_ec;
            if (!iter->is_regular_file(entry_ec) || entry_ec)
            {
                continue;
            }
            const std::string name = fsyspath(iter->path().filename()).string();
            if (isEntryName(name) && std::count(name.begin(), name.end(), '_') != 3)
            {
                // Named as version 1 did (without the sculpt flags): never looked up again
                stale.push_back(iter->path());
            }
            else if (isEntryName(name))
            {
                const U64 bytes = iter->file_size(entry_ec);
                if (!entry_ec)
                {
                    total += entryCost(bytes);
                    if (bytes > sizeof(FileHeader))
                    {
                        names.insert(name);
                    }
                }
            }
            else if (name.size() > 4 && name.compare(name.size() - 4, 4, ".tmp") == 0)
            {
                stale.push_back(iter->path());
            }
        }
        for (const auto& path : stale)
        {
            std::filesystem::remove(path, ec);
        }

        {
            std::lock_guard<std::mutex> lock(sCacheMutex);
            sCacheBytes = total;
            sCachedNames.swap(names);
        }
        sCacheScanned.store(true, std::memory_order_release);
    }

    // The job's thread, without the lock. Removes the least recently used entries down to 80% of the cap.
    void pruneCache(const std::string& dir, U64 cap)
    {
        struct Entry
        {
            std::filesystem::path mPath;
            U64 mCost;
            std::filesystem::file_time_type mTime;
        };
        std::vector<Entry> entries;
        U64 total = 0;
        std::error_code ec;
        for (std::filesystem::directory_iterator iter(fsyspath(dir), ec), end; !ec && iter != end; iter.increment(ec))
        {
            std::error_code entry_ec;
            if (!iter->is_regular_file(entry_ec) || entry_ec || !isEntryName(fsyspath(iter->path().filename()).string()))
            {
                continue;
            }
            Entry entry{ iter->path(), entryCost(iter->file_size(entry_ec)), iter->last_write_time(entry_ec) };
            if (!entry_ec)
            {
                total += entry.mCost;
                entries.push_back(std::move(entry));
            }
        }
        std::sort(entries.begin(), entries.end(), [](const Entry& a, const Entry& b) { return a.mTime < b.mTime; });

        const U64 goal = cap / 10 * 8;
        std::vector<std::string> removed;
        for (const Entry& entry : entries)
        {
            if (total <= goal)
            {
                break;
            }
            if (std::filesystem::remove(entry.mPath, ec))
            {
                total -= entry.mCost;
                removed.push_back(fsyspath(entry.mPath.filename()).string());
            }
        }

        std::lock_guard<std::mutex> lock(sCacheMutex);
        sCacheBytes = total;
        for (const std::string& name : removed)
        {
            sCachedNames.erase(name);
        }
    }

    //------------------------------------------------------------------------
    // Jobs

    enum EResult : S32
    {
        RESULT_FAILED,
        RESULT_FINE,        // judged deliberate against the source
        RESULT_REBUILT,
        RESULT_CACHED,
        RESULT_NEED_SOURCE  // the cache entry it was sent for without a source is gone: to be sent again with one
    };

    enum ECacheLoad
    {
        LOAD_MISS,          // no usable entry
        LOAD_FINE,          // judged fine from the entry's source shape
        LOAD_FACES,         // the faces are in job.mFaces
        LOAD_STALE          // judged fine earlier but not any more: to be rebuilt
    };

    struct Job
    {
        Job(const Key& key) : mKey(key) {}

        // Set on the main thread before posting, read only by the worker until mDone
        const Key mKey;
        LLUUID mMeshID;
        S32 mSource = -1;
        bool mForce = false;    // the original is known broken (what is shown is an older rebuild)
        F32 mMinRatio = 0.03f;
        Shape mTarget;
        faces_t mSourceFaces;   // a copy of the resident source LOD, or empty to read it from the mesh cache
        bool mCopySkipped = false; // the source is resident but its faces are expected in the cache entry
        F32 mArea = 0.f;        // its candidate's screen area, to queue it again
        S32 mDiskOffset = 0;
        S32 mDiskSize = 0;
        std::string mCacheDir;  // empty: no disk cache
        std::string mCacheName;
        std::string mCachePath;
        U64 mCacheCap = 0;

        // Written by the worker, read by the main thread once mDone is set
        faces_t mFaces;
        S32 mResult = RESULT_FAILED;
        bool mCacheMiss = false;
        F32 mMs = 0.f;
        std::atomic<bool> mDone{ false };
    };
    typedef std::shared_ptr<Job> job_ptr_t;

    std::atomic<bool> sShuttingDown{ false };

    // The job's thread, without the lock (see sCacheMutex). The LOD is judged again from the entry's source
    // shape, so a changed FSMeshLODRebuildMinRatio applies to what was cached before; the faces are only
    // read when they are going to be shown.
    ECacheLoad loadCached(Job& job)
    {
        LLFILE* fp = LLFile::fopen(job.mCachePath, LLFILE_MODE("rb"));
        if (!fp)
        {
            return LOAD_MISS;
        }

        FileHeader header{};
        std::vector<U8> payload;
        U32 num_faces = 0;
        Shape source;
        bool fine = false;
        bool ok = fread(&header, sizeof(header), 1, fp) == 1 &&
                  header.mMagic == FILE_MAGIC && header.mVersion == ALGO_VERSION &&
                  memcmp(header.mMeshID, job.mMeshID.mData, sizeof(header.mMeshID)) == 0 &&
                  (header.mLODs & 0xFFFF) == (U32)(job.mKey.mLOD | (job.mSource << 8)) &&
                  header.mPayloadBytes <= MAX_FILE_PAYLOAD;
        if (ok)
        {
            num_faces = header.mLODs >> 16;
            source.mTris = header.mSourceTris;
            for (S32 i = 0; i < 3; ++i)
            {
                source.mExtent[i] = header.mSourceExtent[i];
                ok = ok && llfinite(source.mExtent[i]) && source.mExtent[i] >= 0.f;
            }
            ok = ok && num_faces <= LL_SCULPT_MESH_MAX_FACES && (num_faces > 0 || header.mPayloadBytes == 0);
        }
        if (ok)
        {
            fine = !job.mForce && !isBroken(job.mTarget, source, job.mSource - job.mKey.mLOD, job.mMinRatio);
            if (num_faces > 0 && !fine)
            {
                payload.resize(header.mPayloadBytes);
                ok = (payload.empty() || fread(payload.data(), 1, payload.size(), fp) == payload.size()) && fgetc(fp) == EOF;
            }
        }
        LLFile::close(fp);

        if (ok && num_faces > 0 && !fine)
        {
            ok = checksum(payload.data(), payload.size()) == header.mChecksum &&
                 deserialize(payload.data(), payload.size(), num_faces, job.mFaces);
        }
        else if (ok && num_faces == 0)
        {
            ok = header.mChecksum == checksum(nullptr, 0);
        }
        if (!ok)
        {
            // Damaged or from an older version: rebuilt and replaced below
            job.mFaces.clear();
            std::error_code ec;
            const U64 bytes = std::filesystem::file_size(fsyspath(job.mCachePath), ec);
            LLFile::remove(job.mCachePath, ENOENT);
            forgetEntry(job.mCacheName, ec ? 0 : bytes);
            return LOAD_MISS;
        }

        // Most recently used survives pruning
        std::error_code ec;
        std::filesystem::last_write_time(fsyspath(job.mCachePath), std::filesystem::file_time_type::clock::now(), ec);
        if (fine)
        {
            return LOAD_FINE;
        }
        return num_faces > 0 ? LOAD_FACES : LOAD_STALE;
    }

    // The job's thread, without the lock but for the bookkeeping. No faces: the LOD was judged fine.
    void storeCached(const Job& job, const faces_t& faces, const Shape& source)
    {
        std::vector<U8> payload;
        serialize(faces, payload);
        if (payload.size() > MAX_FILE_PAYLOAD)
        {
            return;
        }

        FileHeader header{};
        header.mMagic = FILE_MAGIC;
        header.mVersion = ALGO_VERSION;
        memcpy(header.mMeshID, job.mMeshID.mData, sizeof(header.mMeshID));
        header.mLODs = (U32)job.mKey.mLOD | ((U32)job.mSource << 8) | ((U32)faces.size() << 16);
        header.mPayloadBytes = (U32)payload.size();
        header.mChecksum = checksum(payload.data(), payload.size());
        header.mSourceTris = source.mTris;
        for (S32 i = 0; i < 3; ++i)
        {
            header.mSourceExtent[i] = source.mExtent[i];
        }

        std::error_code ec;
        const U64 old_bytes = std::filesystem::file_size(fsyspath(job.mCachePath), ec);
        const bool had_old = !ec;
        const std::string temp_path = job.mCachePath + ".tmp";
        bool ok = false;
        if (LLFILE* fp = LLFile::fopen(temp_path, LLFILE_MODE("wb")))
        {
            ok = fwrite(&header, sizeof(header), 1, fp) == 1 &&
                 (payload.empty() || fwrite(payload.data(), 1, payload.size(), fp) == payload.size());
            LLFile::close(fp);
        }
        if (ok)
        {
            LLFile::remove(job.mCachePath, ENOENT);
            ok = LLFile::rename(temp_path, job.mCachePath) == 0;
        }
        if (!ok)
        {
            LLFile::remove(temp_path, ENOENT);
            if (had_old)
            {
                forgetEntry(job.mCacheName, 0); // the old file may be gone
            }
            return;
        }

        bool prune = false;
        {
            std::lock_guard<std::mutex> lock(sCacheMutex);
            if (had_old)
            {
                const U64 old_cost = entryCost(old_bytes);
                sCacheBytes = old_cost <= sCacheBytes ? sCacheBytes - old_cost : 0;
            }
            sCacheBytes += entryCost(sizeof(header) + payload.size());
            if (faces.empty())
            {
                sCachedNames.erase(job.mCacheName);
            }
            else
            {
                sCachedNames.insert(job.mCacheName);
            }
            prune = sCacheBytes > job.mCacheCap;
        }
        if (prune)
        {
            pruneCache(job.mCacheDir, job.mCacheCap);
        }
    }

    // The source LOD as LLMeshRepoThread::fetchMeshLOD reads it from the mesh cache, unpacked into a
    // volume nobody else knows
    bool loadSourceFromDisk(Job& job)
    {
        if (job.mDiskSize <= 0)
        {
            return false;
        }
        LLFileSystem file(job.mMeshID, LLAssetType::AT_MESH);
        if (file.getSize() < job.mDiskOffset + job.mDiskSize)
        {
            return false;
        }
        std::vector<U8> buffer(job.mDiskSize);
        file.seek(job.mDiskOffset);
        if (!file.read(buffer.data(), job.mDiskSize))
        {
            return false;
        }
        // A reserved block that was never written reads as zeros
        bool zero = true;
        for (S32 i = 0; i < llmin(job.mDiskSize, 1024) && zero; ++i)
        {
            zero = buffer[i] == 0;
        }
        if (zero)
        {
            return false;
        }

        LLPointer<LLVolume> volume = new LLVolume(job.mKey.mParams, LLVolumeLODGroup::getVolumeScaleFromDetail(job.mSource));
        // Without the tangents and the vertex cache order: only the shape is read, then thrown away
        //if (!volume->unpackVolumeFaces(buffer.data(), job.mDiskSize))
        if (!volume->unpackVolumeFaces(buffer.data(), job.mDiskSize, false))
        {
            return false;
        }
        job.mSourceFaces.swap(volume->getVolumeFaces());
        return !job.mSourceFaces.empty();
    }

    void work(Job& job)
    {
        if (!job.mCachePath.empty())
        {
            scanCache(job.mCacheDir);
            switch (loadCached(job))
            {
            case LOAD_FINE:
                job.mResult = RESULT_FINE;
                return;
            case LOAD_FACES:
                if (finishFaces(job.mFaces))
                {
                    job.mResult = RESULT_CACHED;
                    return;
                }
                break;
            default:
                break;
            }
            job.mFaces.clear();
            job.mCacheMiss = true;
        }

        if (job.mSourceFaces.empty() && !loadSourceFromDisk(job))
        {
            job.mResult = job.mCopySkipped ? RESULT_NEED_SOURCE : RESULT_FAILED;
            return;
        }

        const Shape source = measure(job.mSourceFaces);
        const S32 steps = job.mSource - job.mKey.mLOD;
        if (!job.mForce && !isBroken(job.mTarget, source, steps, job.mMinRatio))
        {
            if (!job.mCachePath.empty())
            {
                storeCached(job, faces_t(), source); // the next session judges it from the header alone
            }
            job.mResult = RESULT_FINE;
            return;
        }

        if (!simplifyFaces(job.mSourceFaces, source.mTris, steps, job.mFaces))
        {
            return;
        }
        if (!job.mCachePath.empty())
        {
            storeCached(job, job.mFaces, source);
        }
        if (!finishFaces(job.mFaces))
        {
            job.mFaces.clear();
            return;
        }
        job.mResult = RESULT_REBUILT;
    }

    // Worker thread. Touches only the job's own data and the cache files.
    void runJob(Job& job)
    {
        const auto start = std::chrono::steady_clock::now();
        if (!sShuttingDown.load(std::memory_order_acquire))
        {
            LL_PROFILE_ZONE_NAMED_CATEGORY_VOLUME("fs mesh lod rebuild");
            try
            {
                work(job);
            }
            catch (...)
            {
                // Out of memory: the original LOD stays
                job.mFaces.clear();
                job.mResult = RESULT_FAILED;
            }
        }
        job.mSourceFaces.clear();
        job.mMs = std::chrono::duration<F32, std::milli>(std::chrono::steady_clock::now() - start).count();
        job.mDone.store(true, std::memory_order_release);
    }

    //------------------------------------------------------------------------
    // Main thread state

    struct LODState
    {
        S32 mAppliedSource = -1;            // source of the faces swapped in, -1 when the original is shown
        const LLVolume* mAppliedTo = nullptr; // the volume they went into, only compared, never dereferenced
        faces_t mOriginal;                  // what it had, put back when the setting is turned off
        S32 mFineSource = -1;               // best source the original was judged deliberate against
        S32 mFailedSource = -1;
        bool mInFlight = false;
        bool mRecheck = false;              // a better source may have come while the job ran
        F32 mRecheckArea = 0.f;
    };

    // Candidates by screen area, smallest first, ties by key
    struct CandidateOrder
    {
        bool operator()(const std::pair<F32, Key>& a, const std::pair<F32, Key>& b) const
        {
            if (a.first != b.first)
            {
                return a.first < b.first;
            }
            return a.second < b.second;
        }
    };

    std::map<Key, LODState> sStates;
    std::optional<Key> sSweepNext;          // where pruneStates goes on next frame
    std::map<Key, F32> sCandidates;         // by largest screen area of the objects that asked
    std::set<std::pair<F32, Key>, CandidateOrder> sCandidateOrder; // the same, ordered by area
    std::vector<job_ptr_t> sJobs;           // in flight
    bool sActive = false;                   // was on last frame
    std::string sCacheDir;

    // Since the last stats line
    U32 sChecked = 0;
    U32 sBroken = 0;
    U32 sRebuilt = 0;
    U32 sRestored = 0;
    U32 sCacheHits = 0;
    U32 sCacheMisses = 0;
    U32 sJobsDone = 0;
    F64 sJobMs = 0.0;
    F64 sLastStats = 0.0;

    // Volumes whose faces changed, with the LOD and source for the debug text (source -1: restored)
    typedef std::unordered_map<const LLVolume*, std::pair<S32, S32>> changed_map_t;
    changed_map_t sPendingRebuilds;         // the objects showing these are rebuilt at the next batch
    F64 sLastRebuild = 0.0;

    LLVolume* residentLOD(LLVolumeLODGroup* group, S32 lod)
    {
        LLVolume* volume = group->fsGetLOD(lod);
        return (volume && volume->isMeshAssetLoaded() && volume->getNumVolumeFaces() > 0) ? volume : nullptr;
    }

    bool isOurs(const Key& key, const LLVolume* volume)
    {
        auto it = sStates.find(key);
        return it != sStates.end() && it->second.mAppliedSource >= 0 && it->second.mAppliedTo == volume;
    }

    void addCandidate(const Key& key, F32 area)
    {
        if (!llfinite(area))
        {
            area = 0.f;
        }
        auto it = sCandidates.find(key);
        if (it != sCandidates.end())
        {
            if (area > it->second)
            {
                sCandidateOrder.erase(std::make_pair(it->second, key));
                it->second = area;
                sCandidateOrder.emplace(area, key);
            }
            return;
        }
        if (sCandidates.size() >= MAX_CANDIDATES && !sCandidateOrder.empty())
        {
            auto smallest = sCandidateOrder.begin();
            if (smallest->first >= area)
            {
                return;
            }
            sCandidates.erase(smallest->second);
            sCandidateOrder.erase(smallest);
        }
        sCandidates.emplace(key, area);
        sCandidateOrder.emplace(area, key);
    }

    // The largest on screen, false when there is none
    bool popCandidate(Key& key, F32& area)
    {
        if (sCandidateOrder.empty())
        {
            return false;
        }
        auto best = std::prev(sCandidateOrder.end());
        key = best->second;
        area = best->first;
        sCandidates.erase(key);
        sCandidateOrder.erase(best);
        return true;
    }

    void clearCandidates()
    {
        sCandidates.clear();
        sCandidateOrder.clear();
    }

    void evaluate(const Key& key, F32 area)
    {
        LLVolumeLODGroup* group = LLPrimitive::getVolumeManager()->getGroup(key.mParams);
        if (!group)
        {
            return; // nothing uses this mesh any more
        }
        LLVolume* target = residentLOD(group, key.mLOD);
        if (!target)
        {
            return;
        }

        LODState& state = sStates[key];
        if (state.mInFlight)
        {
            state.mRecheck = true;
            return;
        }
        const bool ours = state.mAppliedSource >= 0 && state.mAppliedTo == target;

        // The best LOD there is locally: resident (and not one of ours), else in the mesh cache
        const LLUUID& mesh_id = key.mParams.getSculptID();
        S32 source = -1;
        LLVolume* source_volume = nullptr;
        // The mesh header, read once and only when a LOD isn't resident
        bool header_read = false;
        bool has_skin = false;
        S32 disk_offsets[LLModel::NUM_LODS] = {};
        S32 disk_sizes[LLModel::NUM_LODS] = {};
        for (S32 lod = LLVolumeLODGroup::NUM_LODS - 1; lod > key.mLOD && source < 0; --lod)
        {
            LLVolume* volume = residentLOD(group, lod);
            if (volume && !isOurs(Key{ key.mParams, lod }, volume))
            {
                source = lod;
                source_volume = volume;
                continue;
            }
            if (!header_read)
            {
                header_read = true;
                gMeshRepo.fsGetHeaderInfo(mesh_id, has_skin, disk_offsets, disk_sizes);
            }
            if (lod < LLModel::NUM_LODS && disk_sizes[lod] > 0)
            {
                source = lod;
            }
        }
        if (source < 0)
        {
            return;
        }
        if (ours ? state.mAppliedSource >= source : (state.mFineSource >= source || state.mFailedSource >= source))
        {
            return; // judged against this source or a better one already
        }

        ++sChecked;
        static LLCachedControl<F32> min_ratio_setting(gSavedSettings, "FSMeshLODRebuildMinRatio", 0.03f);
        const F32 min_ratio = llclamp((F32)min_ratio_setting, 0.f, 1.f);
        const Shape target_shape = measure(target->getVolumeFaces());
        if (source_volume && !ours &&
            !isBroken(target_shape, measure(source_volume->getVolumeFaces()), source - key.mLOD, min_ratio))
        {
            state.mFineSource = source;
            return;
        }

        // A thread of its own (LLAppViewer::initGeneralThread): on FSWorker its jobs kept that pool's own work on
        // the main thread
        LL::WorkQueue::ptr_t queue = LL::WorkQueue::getInstance("FSMeshLOD");
        if (!queue)
        {
            queue = LL::WorkQueue::getInstance("General");
        }
        if (!queue)
        {
            return;
        }

        job_ptr_t job = std::make_shared<Job>(key);
        job->mMeshID = mesh_id;
        job->mSource = source;
        job->mForce = ours;
        job->mMinRatio = min_ratio;
        job->mTarget = target_shape;
        job->mArea = area;

        static LLCachedControl<S32> cache_mb(gSavedSettings, "FSMeshLODRebuildCacheMB", 256);
        if (cache_mb > 0)
        {
            if (sCacheDir.empty())
            {
                sCacheDir = gDirUtilp->getExpandedFilename(LL_PATH_CACHE, "fsmeshlod");
            }
            job->mCacheDir = sCacheDir;
            // The sculpt flags (mirror, invert) change the faces of the same mesh
            job->mCacheName = mesh_id.asString() +
                              llformat("_%d_%d_%u.fml", key.mLOD, source, (U32)key.mParams.getSculptType());
            job->mCachePath = sCacheDir + gDirUtilp->getDirDelimiter() + job->mCacheName;
            job->mCacheCap = (U64)(S32)cache_mb * 1024 * 1024;
        }

        if (source_volume)
        {
            if (!job->mCacheName.empty() && hasCachedFaces(job->mCacheName))
            {
                // The job finds the faces in the cache; should the entry be gone by then, it comes back for a copy
                job->mCopySkipped = true;
            }
            // A copy of what the simplification reads: the live faces may be swapped by a LOD arriving while
            // the worker runs
            else if (!copyForSimplify(source_volume->getVolumeFaces(), job->mSourceFaces))
            {
                return; // out of memory, judged again when a LOD of it arrives
            }
        }
        else
        {
            job->mDiskOffset = disk_offsets[source];
            job->mDiskSize = disk_sizes[source];
        }

        if (!queue->post([job]() { runJob(*job); }))
        {
            return; // pool closed (logging out)
        }
        state.mInFlight = true;
        sJobs.push_back(job);
    }

    void applyJob(Job& job, changed_map_t& changed)
    {
        LODState& state = sStates[job.mKey];
        state.mInFlight = false;

        ++sJobsDone;
        sJobMs += job.mMs;
        sCacheMisses += job.mCacheMiss ? 1 : 0;

        switch (job.mResult)
        {
        case RESULT_NEED_SOURCE:
            // The cache entry went (pruned or damaged): again, this time with a copy of the source
            forgetEntry(job.mCacheName, 0);
            addCandidate(job.mKey, job.mArea);
            break;
        case RESULT_FINE:
            state.mFineSource = llmax(state.mFineSource, job.mSource);
            break;
        case RESULT_FAILED:
            state.mFailedSource = llmax(state.mFailedSource, job.mSource);
            break;
        case RESULT_CACHED:
        case RESULT_REBUILT:
        {
            sCacheHits += job.mResult == RESULT_CACHED ? 1 : 0;
            sBroken += job.mForce ? 0 : 1;

            // Looked up afresh: the objects may have let go of this mesh, or switched LOD, meanwhile
            LLVolumeLODGroup* group = LLPrimitive::getVolumeManager()->getGroup(job.mKey.mParams);
            LLVolume* target = group ? residentLOD(group, job.mKey.mLOD) : nullptr;
            if (!target || job.mFaces.empty())
            {
                break;
            }
            const bool ours = state.mAppliedSource >= 0 && state.mAppliedTo == target;
            if (ours && state.mAppliedSource >= job.mSource)
            {
                break;
            }
            target->getVolumeFaces().swap(job.mFaces);
            if (!ours)
            {
                state.mOriginal.swap(job.mFaces);
            }
            state.mAppliedSource = job.mSource;
            state.mAppliedTo = target;
            changed[target] = std::make_pair(job.mKey.mLOD, job.mSource);
            ++sRebuilt;
            break;
        }
        }

        if (state.mRecheck)
        {
            state.mRecheck = false;
            addCandidate(job.mKey, state.mRecheckArea);
        }
    }

    // Puts the original faces back into the volumes still showing ours
    void restoreAll(changed_map_t& changed)
    {
        for (auto& [key, state] : sStates)
        {
            if (state.mAppliedSource < 0 || state.mOriginal.empty())
            {
                continue;
            }
            LLVolumeLODGroup* group = LLPrimitive::getVolumeManager()->getGroup(key.mParams);
            LLVolume* target = group ? residentLOD(group, key.mLOD) : nullptr;
            if (target && target == state.mAppliedTo)
            {
                target->getVolumeFaces().swap(state.mOriginal);
                changed[target] = std::make_pair(key.mLOD, -1);
                ++sRestored;
            }
        }
        sStates.clear();
        sSweepNext.reset();
        clearCandidates();
    }

    // The objects showing a changed volume rebuild their geometry, as when their mesh LOD arrives. Batched:
    // one pass over the object list every REBUILD_INTERVAL, or at once with now set. The volumes are only
    // compared, never dereferenced; one freed meanwhile at worst rebuilds an object that didn't need it.
    void rebuildObjects(const changed_map_t& changed, bool now)
    {
        for (const auto& [volume, lods] : changed)
        {
            sPendingRebuilds[volume] = lods;
        }
        if (sPendingRebuilds.empty())
        {
            return;
        }
        const F64 time = LLFrameTimer::getElapsedSeconds();
        if (!now && time - sLastRebuild < REBUILD_INTERVAL)
        {
            return;
        }
        sLastRebuild = time;

        LL_PROFILE_ZONE_NAMED_CATEGORY_VOLUME("fs mesh lod rebuild objects");
        static LLCachedControl<bool> debug(gSavedSettings, "FSMeshLODRebuildDebug", false);
        for (S32 i = 0, count = gObjectList.getNumObjects(); i < count; ++i)
        {
            LLViewerObject* object = gObjectList.getObject(i);
            if (!object || object->getPCode() != LL_PCODE_VOLUME)
            {
                continue;
            }
            auto it = sPendingRebuilds.find(object->getVolume());
            if (it == sPendingRebuilds.end())
            {
                continue;
            }
            LLVOVolume* volobj = static_cast<LLVOVolume*>(object);
            // Static meshes only: none of notifyMeshLoaded's skin and attachment bookkeeping applies
            volobj->fsNotifyFacesReplaced();
            if (debug)
            {
                if (it->second.second >= 0)
                {
                    volobj->setDebugText(llformat("LOD %d rebuilt from LOD %d", it->second.first, it->second.second), LLColor4::cyan);
                }
                else
                {
                    volobj->setDebugText("");
                }
            }
        }
        sPendingRebuilds.clear();
    }

    void logStats()
    {
        static LLCachedControl<bool> debug(gSavedSettings, "FSMeshLODRebuildDebug", false);
        if (!debug)
        {
            return;
        }
        const F64 now = LLFrameTimer::getElapsedSeconds();
        if (now - sLastStats < STATS_INTERVAL)
        {
            return;
        }
        sLastStats = now;

        U64 cache_bytes = 0;
        {
            std::lock_guard<std::mutex> lock(sCacheMutex);
            cache_bytes = sCacheBytes;
        }
        LL_INFOS("FSMeshLOD") << "Last " << (S32)STATS_INTERVAL << " s: checked " << sChecked
                              << ", judged bad " << sBroken
                              << ", rebuilt " << sRebuilt
                              << ", restored " << sRestored
                              << ", cache hits " << sCacheHits
                              << ", cache misses " << sCacheMisses
                              << ", average job " << (sJobsDone ? sJobMs / sJobsDone : 0.0) << " ms"
                              << ", queued " << sCandidates.size()
                              << ", running " << sJobs.size()
                              << ", tracked LODs " << sStates.size()
                              << ", cache " << (cache_bytes >> 20) << " MB" << LL_ENDL;
        sChecked = sBroken = sRebuilt = sRestored = sCacheHits = sCacheMisses = sJobsDone = 0;
        sJobMs = 0.0;
    }

    // A few states a frame, going round: those of a mesh nobody uses any more go (with the original faces
    // an applied one kept), an applied one whose volume was replaced forgets it, and past MAX_STATES the
    // plain verdicts go too. Never one with a job in flight.
    void pruneStates()
    {
        if (sStates.empty())
        {
            sSweepNext.reset();
            return;
        }
        const bool over = sStates.size() > MAX_STATES;
        auto it = sSweepNext ? sStates.lower_bound(*sSweepNext) : sStates.begin();
        LLVolumeMgr* volume_mgr = LLPrimitive::getVolumeManager();
        for (S32 checked = 0; checked < SWEEP_PER_FRAME && it != sStates.end(); ++checked)
        {
            LODState& state = it->second;
            if (state.mInFlight)
            {
                ++it;
                continue;
            }
            LLVolumeLODGroup* group = volume_mgr ? volume_mgr->getGroup(it->first.mParams) : nullptr;
            if (!group)
            {
                it = sStates.erase(it);
                continue;
            }
            if (state.mAppliedSource >= 0 && group->fsGetLOD(it->first.mLOD) != state.mAppliedTo)
            {
                state.mAppliedSource = -1;
                state.mAppliedTo = nullptr;
                faces_t().swap(state.mOriginal);
            }
            if (over && state.mAppliedSource < 0)
            {
                it = sStates.erase(it);
                continue;
            }
            ++it;
        }
        if (it == sStates.end())
        {
            sSweepNext.reset();
        }
        else
        {
            sSweepNext = it->first;
        }
    }
}

//static
bool FSMeshLODRebuild::isEnabled()
{
    static LLCachedControl<bool> enabled(gSavedSettings, "FSMeshLODRebuild", false);
    return enabled;
}

//static
void FSMeshLODRebuild::onLODLoaded(const LLVolumeParams& mesh_params, S32 lod, F32 pixel_area)
{
    if (!isEnabled() || lod < 0 || lod >= LLVolumeLODGroup::NUM_LODS || !gMeshRepo.mThread)
    {
        return;
    }

    // Static meshes only: a rigged mesh's shape comes from its skin and joints, not the LOD alone
    const LLUUID& mesh_id = mesh_params.getSculptID();
    bool has_skin = false;
    S32 disk_offsets[LLModel::NUM_LODS];
    S32 disk_sizes[LLModel::NUM_LODS];
    if (mesh_id.isNull() || !gMeshRepo.fsGetHeaderInfo(mesh_id, has_skin, disk_offsets, disk_sizes) || has_skin)
    {
        return;
    }

    LL_PROFILE_ZONE_SCOPED_CATEGORY_VOLUME;
    const Key key{ mesh_params, lod };
    auto it = sStates.find(key);
    if (it != sStates.end())
    {
        // Its volume holds the original faces again
        it->second.mAppliedSource = -1;
        it->second.mAppliedTo = nullptr;
        it->second.mOriginal.clear();
    }
    addCandidate(key, pixel_area);

    // This LOD may be a better source for lower ones that arrived before it
    if (LLVolumeLODGroup* group = LLPrimitive::getVolumeManager()->getGroup(mesh_params))
    {
        for (S32 lower = 0; lower < lod; ++lower)
        {
            if (residentLOD(group, lower))
            {
                addCandidate(Key{ mesh_params, lower }, pixel_area);
            }
        }
    }
}

//static
void FSMeshLODRebuild::onFrame()
{
    const bool enabled = isEnabled();
    if (!enabled && !sActive && sJobs.empty())
    {
        return; // off: no work at all
    }

    LL_PROFILE_ZONE_SCOPED_CATEGORY_VOLUME;
    changed_map_t changed;

    for (auto it = sJobs.begin(); it != sJobs.end();)
    {
        if ((*it)->mDone.load(std::memory_order_acquire))
        {
            if (enabled)
            {
                applyJob(**it, changed);
            }
            it = sJobs.erase(it);
        }
        else
        {
            ++it;
        }
    }

    if (!enabled)
    {
        if (sActive)
        {
            sActive = false;
            restoreAll(changed);
        }
        rebuildObjects(changed, true);
        return;
    }
    sActive = true;

    // Biggest on screen first, a few per frame, as long as the worker is free
    Key key{ LLVolumeParams(), 0 };
    F32 area = 0.f;
    for (S32 evals = 0; evals < MAX_EVALS_PER_FRAME && sJobs.size() < MAX_IN_FLIGHT && popCandidate(key, area); ++evals)
    {
        evaluate(key, area);
        auto state = sStates.find(key);
        if (state != sStates.end() && state->second.mRecheck)
        {
            state->second.mRecheckArea = llmax(state->second.mRecheckArea, area);
        }
    }

    rebuildObjects(changed, false);
    pruneStates();
    logStats();
}

//static
void FSMeshLODRebuild::cleanup()
{
    sShuttingDown.store(true, std::memory_order_release);
    // Running jobs keep themselves alive through their lambda and free their own faces
    sJobs.clear();
    sStates.clear();
    sSweepNext.reset();
    clearCandidates();
    sPendingRebuilds.clear();
    sActive = false;
}
