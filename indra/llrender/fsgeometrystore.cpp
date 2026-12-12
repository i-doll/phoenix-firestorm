/**
 * @file fsgeometrystore.cpp
 * @brief One geometry store for static vertex buffers (FSPerfGeometryStore)
 *
 * $LicenseInfo:firstyear=2026&license=fsviewerlgpl$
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

#include "linden_common.h"

#include "fsgeometrystore.h"
#include "fsglstream.h"

#include "llformat.h"
#include "llgl.h"
#include "llglheaders.h"
#include "llthread.h" // on_main_thread
#include "llvertexbuffer.h"

#include <algorithm>
#include <atomic>
#include <deque>
#include <mutex>
#include <unordered_map>
#include <vector>

static_assert(FS_GEOM_TYPES == LLVertexBuffer::TYPE_MAX, "FS_GEOM_TYPES must match LLVertexBuffer::TYPE_MAX");

//-----------------------------------------------------------------------------
// FSGDDRangeAllocator (fsgddrangeallocator.h)

void FSGDDRangeAllocator::reset()
{
    mFree.clear();
    mFreeBySize.clear();
    mCapacity = 0;
    mUsed = 0;
}

void FSGDDRangeAllocator::grow(U32 capacity)
{
    if (capacity > mCapacity)
    {
        insertFree(mCapacity, capacity - mCapacity);
        mCapacity = capacity;
    }
}

// Best fit: the smallest free range that holds the request, lowest offset among equal sizes.
// A first fit scan of mFree cost a few percent of the main thread once the arenas had
// fragmented into thousands of small holes.
bool FSGDDRangeAllocator::allocate(U32 size, U32& offset)
{
    auto fit = mFreeBySize.lower_bound(std::make_pair(size, 0u));
    if (fit == mFreeBySize.end())
    {
        return false;
    }
    offset = fit->second;
    const U32 rest = fit->first - size;
    removeFree(mFree.find(offset));
    if (rest)
    {
        addFree(offset + size, rest);
    }
    mUsed += size;
    return true;
}

void FSGDDRangeAllocator::addFree(U32 offset, U32 size)
{
    mFree.emplace(offset, size);
    mFreeBySize.emplace(size, offset);
}

void FSGDDRangeAllocator::removeFree(std::map<U32, U32>::iterator it)
{
    mFreeBySize.erase(std::make_pair(it->second, it->first));
    mFree.erase(it);
}

void FSGDDRangeAllocator::release(U32 offset, U32 size)
{
    if (size)
    {
        mUsed -= size;
        insertFree(offset, size);
    }
}

void FSGDDRangeAllocator::insertFree(U32 offset, U32 size)
{
    auto next = mFree.lower_bound(offset);
    if (next != mFree.begin())
    {
        auto prev = std::prev(next);
        if (prev->first + prev->second == offset)
        {
            offset = prev->first;
            size += prev->second;
            removeFree(prev);
        }
    }
    if (next != mFree.end() && offset + size == next->first)
    {
        size += next->second;
        removeFree(next);
    }
    addFree(offset, size);
}

//-----------------------------------------------------------------------------
// FSGeometryStore

namespace
{
    // A chunk's index buffer holds this many indices per vertex its attribute buffers hold. Volume faces have
    // between about 1.5 (flat sides) and 6 (closed meshes); a chunk whose indices run out first leaves vertex
    // room unused, which the log line shows as free but not usable.
    constexpr U32 FS_GEOM_INDICES_PER_VERTEX = 4;
    // An empty chunk (not a dedicated one, which goes at once) is kept this many store frames for the next
    // buffers of its format before it is deleted. With the store off, empty chunks go at once.
    constexpr U32 FS_GEOM_EMPTY_FRAMES = 1800;
    // A fence that never comes back keeps what it covers this many frames, then that is given back anyway
    // (counted as given back early). The GPU is never that far behind.
    constexpr U32 FS_GEOM_MAX_WAIT_FRAMES = 1000;
    // FSPerfGeometryStoreVerify: violations logged in full, the rest only counted
    constexpr U32 FS_GEOM_LOGGED_VIOLATIONS = 20;
    // FSPerfGeometryStoreVerify: what a given back slice is filled with. Positions of 100000 m make any stale
    // draw a long spike across the screen; indices of 0 make stale index reads degenerate triangles, never an
    // index past the chunk.
    constexpr U32 FS_GEOM_GARBAGE = 0x47c35000; // 100000.0f

    bool sAccepting = false;
    bool sVerify = false;
    U32 sChunkMB = 128;
    U32 sFrame = 0;
    U32 sNextId = 1;

    std::unordered_map<U32, std::vector<FSGeomChunk*>> sGroups;    // by type mask
    std::unordered_map<U32, FSGeomChunk*> sChunks;                  // by id
    U64 sBytes = 0;

    struct Retired
    {
        FSGeomSlice mSlice;
        U32 mSerial = 0;    // the fence that covers it
        U32 mFrame = 0;     // sFrame when retired
    };
    std::deque<Retired> sRetired;           // in retire order, so serials never go down
    U32 sNextSerial = 1;                    // the fence that will cover what is retired now
    U32 sLastFence = 0;                     // the last fence recorded
    U32 sKnownDone = 0;                     // the highest fence known to have signalled
    bool sNeedFence = false;

    // slices freed off the main thread, retired at the next frame()
    std::mutex sForeignMutex;

    // A new chunk's buffers are checked in stream order (as the arenas' growth is, fsgddarena.cpp verify_grown):
    // a driver short of video memory can refuse glBufferData, and every buffer placed in that chunk then drew
    // nothing, for the session. A failed chunk is sealed (FSGeometryStore::takeFailedChunks has its buffers
    // rebuilt elsewhere) and no new chunk is made for FS_GEOM_FAIL_BLOCK_FRAMES, so buffers stay stock meanwhile.
    constexpr U32 FS_GEOM_FAIL_BLOCK_FRAMES = 3600;
    std::mutex sFailedMutex;
    std::vector<U32> sFailedIds;            // GL thread to main: chunks with a buffer the driver gave no storage
    U32 sBlockChunksUntil = 0;              // main: store frame before which no chunk is made
    U32 sFailedSealed = 0;                  // main: failed chunks sealed since takeFailedChunks
    U32 sChunksFailed = 0;                  // main: for the log

    // GL thread. value: buffer name << 32 | chunk id
    void verify_chunk_buffer(U64 value)
    {
        const GLuint buffer = (GLuint)(value >> 32);
        const U32 id = (U32)value;
        if (!buffer || !glIsBuffer(buffer))
        {
            return; // deleted meanwhile: its chunk is gone
        }
        GLint size = 0;
        if (glGetNamedBufferParameteriv)
        {
            glGetNamedBufferParameteriv(buffer, GL_BUFFER_SIZE, &size);
        }
        else
        {
            GLint prev = 0;
            glGetIntegerv(GL_COPY_READ_BUFFER_BINDING, &prev);
            glBindBuffer(GL_COPY_READ_BUFFER, buffer);
            glGetBufferParameteriv(GL_COPY_READ_BUFFER, GL_BUFFER_SIZE, &size);
            glBindBuffer(GL_COPY_READ_BUFFER, (GLuint)prev);
        }
        if (size <= 0)
        {
            std::lock_guard<std::mutex> lock(sFailedMutex);
            sFailedIds.push_back(id);
        }
    }

    // Main thread: seals the chunks whose check failed
    void take_failed()
    {
        std::vector<U32> ids;
        {
            std::lock_guard<std::mutex> lock(sFailedMutex);
            if (sFailedIds.empty())
            {
                return;
            }
            ids.swap(sFailedIds);
        }
        std::sort(ids.begin(), ids.end());
        ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
        for (U32 id : ids)
        {
            auto it = sChunks.find(id);
            if (it == sChunks.end() || it->second->mSealed)
            {
                continue;
            }
            it->second->mSealed = true;
            ++sFailedSealed;
            ++sChunksFailed;
            sBlockChunksUntil = sFrame + FS_GEOM_FAIL_BLOCK_FRAMES;
            LL_WARNS("FSGeometryStore") << llformat("A %.0f MB geometry store chunk got no storage from the driver (video memory short): "
                                                    "sealed, its buffers rebuilt, no new chunks for %u frames (%u so far)",
                                                    (F64)it->second->mBytes / (1024.0 * 1024.0), FS_GEOM_FAIL_BLOCK_FRAMES, sChunksFailed)
                                        << LL_ENDL;
        }
    }
    std::vector<FSGeomSlice> sForeign;
    std::atomic<bool> sHaveForeign{ false };

    // the GL thread (the render thread, or the main thread without it) stores the highest fence that has
    // signalled; the main thread reads it a frame later
    std::atomic<U32> sDone{ 0 };
    // GL thread: fences recorded and not yet seen signalled, oldest first
    std::deque<std::pair<U32, GLsync>> sFences;

    // stats since the last summary
    std::atomic<U32> sStock[FSGeometryStore::STOCK_COUNT] = {};
    U32 sStoreAllocations = 0;
    U32 sChunksMade = 0;
    U32 sChunksDeleted = 0;
    U32 sGivenBack = 0;
    U32 sGivenBackEarly = 0;
    U32 sViolations = 0;
    U32 sViolationsLogged = 0;

    bool reached(U32 done, U32 serial)
    {
        return (S32)(done - serial) >= 0;
    }

    void store_done(U32 serial)
    {
        U32 current = sDone.load(std::memory_order_relaxed);
        while (!reached(current, serial) &&
               !sDone.compare_exchange_weak(current, serial, std::memory_order_release, std::memory_order_relaxed))
        {
        }
    }

    // GL thread, in stream order after everything recorded before it
    void gl_fence(U64 serial)
    {
        GLsync fence = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
        if (fence)
        {
            sFences.emplace_back((U32)serial, fence);
        }
    }

    // GL thread: tests the fences oldest first, never waits
    void gl_poll(U64)
    {
        while (!sFences.empty())
        {
            const GLenum status = glClientWaitSync(sFences.front().second, 0, 0);
            if (status == GL_TIMEOUT_EXPIRED)
            {
                return;
            }
            if (status == GL_ALREADY_SIGNALED || status == GL_CONDITION_SATISFIED)
            {
                store_done(sFences.front().first);
            }
            glDeleteSync(sFences.front().second);
            sFences.pop_front();
        }
    }

    // GL thread: waits for the GPU; everything up to serial is done
    void gl_finish(U64 serial)
    {
        glFinish();
        for (auto& fence : sFences)
        {
            glDeleteSync(fence.second);
        }
        sFences.clear();
        store_done((U32)serial);
    }

    U32 vertex_size(U32 mask)
    {
        U32 size = 0;
        for (U32 type = 0; type < LLVertexBuffer::TYPE_TEXTURE_INDEX; ++type)
        {
            if (mask & (1u << type))
            {
                size += LLVertexBuffer::sTypeSize[type];
            }
        }
        return size;
    }

    // A chunk of the group of mask for vert_cap vertices and index_cap indices, or nullptr when the GL gave no
    // names. Its buffers are made with glBufferData (written with glBufferSubData by LLVertexBuffer's uploads),
    // bound to the copy-write target so no vertex array object or tracked binding changes.
    FSGeomChunk* make_chunk(U32 mask, U32 vert_cap, U32 index_cap, bool dedicated)
    {
        U32 types[FS_GEOM_TYPES];
        U32 count = 0;
        for (U32 type = 0; type < LLVertexBuffer::TYPE_TEXTURE_INDEX; ++type)
        {
            if (mask & (1u << type))
            {
                types[count++] = type;
            }
        }
        GLuint names[FS_GEOM_TYPES + 1] = {};
        glGenBuffers((GLsizei)(count + 1), names);
        for (U32 i = 0; i <= count; ++i)
        {
            if (!names[i])
            {
                glDeleteBuffers((GLsizei)(count + 1), names); // the names it did give (0 is ignored)
                return nullptr;
            }
        }
        FSGeomChunk* chunk = new FSGeomChunk();
        chunk->mId = sNextId++;
        if (!chunk->mId)
        {
            chunk->mId = sNextId++; // 0 is the arenas' own buffers
        }
        chunk->mMask = mask;
        chunk->mVertCap = vert_cap;
        chunk->mIndexCap = index_cap;
        chunk->mDedicated = dedicated;
        chunk->mEmptySince = sFrame;
        for (U32 i = 0; i < count; ++i)
        {
            const U64 bytes = (U64)vert_cap * LLVertexBuffer::sTypeSize[types[i]];
            chunk->mVB[types[i]] = names[i];
            glBindBuffer(GL_COPY_WRITE_BUFFER, names[i]);
            glBufferData(GL_COPY_WRITE_BUFFER, (GLsizeiptr)bytes, nullptr, GL_DYNAMIC_DRAW);
            chunk->mBytes += bytes;
        }
        const U64 index_bytes = (U64)index_cap * sizeof(U16);
        chunk->mIB = names[count];
        glBindBuffer(GL_COPY_WRITE_BUFFER, chunk->mIB);
        glBufferData(GL_COPY_WRITE_BUFFER, (GLsizeiptr)index_bytes, nullptr, GL_DYNAMIC_DRAW);
        glBindBuffer(GL_COPY_WRITE_BUFFER, 0);
        chunk->mBytes += index_bytes;
        for (U32 i = 0; i <= count; ++i)
        {
            FSGLStream::recordCall(&verify_chunk_buffer, ((U64)names[i] << 32) | (U64)chunk->mId);
        }
        chunk->mVerts.grow(vert_cap);
        chunk->mIndices.grow(index_cap);

        sBytes += chunk->mBytes;
        LLVertexBuffer::fsAddExternalBytes((S64)chunk->mBytes); // the texture budget sees it, as the pool's buffers
        sChunks[chunk->mId] = chunk;
        sGroups[mask].push_back(chunk);
        ++sChunksMade;
        return chunk;
    }

    void destroy_chunk(FSGeomChunk* chunk)
    {
        GLuint names[FS_GEOM_TYPES + 1];
        GLsizei count = 0;
        for (U32 type = 0; type < FS_GEOM_TYPES; ++type)
        {
            if (chunk->mVB[type])
            {
                names[count++] = chunk->mVB[type];
            }
        }
        if (chunk->mIB)
        {
            names[count++] = chunk->mIB;
        }
        for (GLsizei i = 0; i < count; ++i)
        {   // the binding trackers must not take a deleted name for bound
            LLVertexBuffer::fsForgetDeletedBuffer(names[i]);
        }
        if (count)
        {
            glDeleteBuffers(count, names);
        }
        sBytes -= chunk->mBytes;
        LLVertexBuffer::fsAddExternalBytes(-(S64)chunk->mBytes);
        sChunks.erase(chunk->mId);
        auto group = sGroups.find(chunk->mMask);
        if (group != sGroups.end())
        {
            auto& chunks = group->second;
            chunks.erase(std::remove(chunks.begin(), chunks.end(), chunk), chunks.end());
            if (chunks.empty())
            {
                sGroups.erase(group);
            }
        }
        ++sChunksDeleted;
        delete chunk;
    }

    bool take_slice(FSGeomChunk* chunk, U32 verts, U32 indices, FSGeomSlice& out)
    {
        // Both allocators' largest free range first: a chunk with room for the vertices but not the indices
        // allocated and released the vertex range for nothing, in each such chunk the search passed
        if (chunk->mVerts.largestFree() < verts || chunk->mIndices.largestFree() < indices)
        {
            return false;
        }
        U32 vertex = 0;
        U32 index = 0;
        if (!chunk->mVerts.allocate(verts, vertex))
        {
            return false;
        }
        if (!chunk->mIndices.allocate(indices, index))
        {
            chunk->mVerts.release(vertex, verts);
            return false;
        }
        out.mChunk = chunk;
        out.mVertex = vertex;
        out.mVerts = verts;
        out.mIndex = index;
        out.mIndices = indices;
        ++chunk->mSlices;
        return true;
    }

    // FSPerfGeometryStoreVerify: a given back slice filled with the pattern, in stream order
    void fill_garbage(const FSGeomSlice& slice)
    {
        if (!glClearBufferSubData)
        {
            return;
        }
        const FSGeomChunk* chunk = slice.mChunk;
        const U32 garbage = FS_GEOM_GARBAGE;
        for (U32 type = 0; type < FS_GEOM_TYPES; ++type)
        {
            if (chunk->mVB[type])
            {   // every attribute size is a multiple of 4 bytes
                const U32 size = LLVertexBuffer::sTypeSize[type];
                glBindBuffer(GL_COPY_WRITE_BUFFER, chunk->mVB[type]);
                glClearBufferSubData(GL_COPY_WRITE_BUFFER, GL_R32UI, (GLintptr)slice.mVertex * size, (GLsizeiptr)slice.mVerts * size,
                                     GL_RED_INTEGER, GL_UNSIGNED_INT, &garbage);
            }
        }
        const U16 zero = 0;
        glBindBuffer(GL_COPY_WRITE_BUFFER, chunk->mIB);
        glClearBufferSubData(GL_COPY_WRITE_BUFFER, GL_R16UI, (GLintptr)slice.mIndex * sizeof(U16),
                             (GLsizeiptr)slice.mIndices * sizeof(U16), GL_RED_INTEGER, GL_UNSIGNED_SHORT, &zero);
        glBindBuffer(GL_COPY_WRITE_BUFFER, 0);
    }

    // A retired slice whose fence has signalled goes back to its chunk
    void give_back(const FSGeomSlice& slice)
    {
        FSGeomChunk* chunk = slice.mChunk;
        if (sVerify)
        {
            fill_garbage(slice);
        }
        chunk->mVerts.release(slice.mVertex, slice.mVerts);
        chunk->mIndices.release(slice.mIndex, slice.mIndices);
        if (chunk->mSlices && --chunk->mSlices == 0)
        {
            chunk->mEmptySince = sFrame;
        }
        ++sGivenBack;
    }

    void retire(const FSGeomSlice& slice)
    {
        Retired item;
        item.mSlice = slice;
        item.mSerial = sNextSerial;
        item.mFrame = sFrame;
        sRetired.push_back(item);
        sNeedFence = true;
    }

    void take_foreign()
    {
        if (!sHaveForeign.load(std::memory_order_acquire))
        {
            return;
        }
        std::vector<FSGeomSlice> foreign;
        {
            std::lock_guard<std::mutex> lock(sForeignMutex);
            foreign.swap(sForeign);
            sHaveForeign = false;
        }
        for (const FSGeomSlice& slice : foreign)
        {
            retire(slice);
        }
    }
}

void FSGeometryStore::configure(bool enabled, U32 chunk_mb, bool verify)
{
    // Not on Apple, where the pool doesn't keep GL buffers (unmapping replaces them); nor before the GL is up
    sAccepting = enabled && gGLManager.mInited && !gGLManager.mIsApple && glFenceSync && glClientWaitSync;
    sChunkMB = llclamp(chunk_mb, 16u, 1024u);
    sVerify = verify;
}

bool FSGeometryStore::accepting()
{
    return sAccepting;
}

bool FSGeometryStore::verify()
{
    return sVerify;
}

bool FSGeometryStore::allocate(U32 mask, U32 verts, U32 indices, FSGeomSlice& out)
{
    llassert(on_main_thread());
    out = FSGeomSlice();
    if (!verts || !indices)
    {
        return false;
    }
    auto group = sGroups.find(mask);
    if (group != sGroups.end())
    {
        for (FSGeomChunk* chunk : group->second)
        {
            if (!chunk->mDedicated && !chunk->mSealed && take_slice(chunk, verts, indices, out))
            {
                return true;
            }
        }
    }
    // A group's chunks grow with it: the first is FS_GEOM_FIRST_CHUNK_MB, each next one as big as the group's
    // chunks so far (its room doubles), up to FSPerfGeometryStoreChunkMB. Every group's first chunk at the full
    // size held 7.9 GB of video memory for 1 GB of geometry with 29 vertex formats at 256 MB, most formats using
    // a few MB of theirs, and the texture bias went to its cap for the room.
    constexpr U64 FS_GEOM_FIRST_CHUNK_MB = 8;
    U64 group_bytes = 0;
    if (group != sGroups.end())
    {
        for (const FSGeomChunk* existing : group->second)
        {
            if (!existing->mDedicated)
            {
                group_bytes += existing->mBytes;
            }
        }
    }
    const U32 vsize = llmax(vertex_size(mask), 1u);
    const U64 max_bytes = (U64)sChunkMB << 20;
    const U64 bytes_per_vertex = (U64)vsize + (U64)FS_GEOM_INDICES_PER_VERTEX * sizeof(U16);
    const auto caps = [bytes_per_vertex](U64 bytes, U32& vert_cap, U32& index_cap)
    {
        vert_cap = (U32)llmax(bytes / bytes_per_vertex, (U64)1);
        index_cap = vert_cap * FS_GEOM_INDICES_PER_VERTEX;
    };
    U32 vert_cap = 0;
    U32 index_cap = 0;
    caps(llclamp(group_bytes, llmin(FS_GEOM_FIRST_CHUNK_MB << 20, max_bytes), max_bytes), vert_cap, index_cap);
    if (verts > vert_cap || indices > index_cap)
    {   // bigger than this step: a full size chunk if it fits one
        caps(max_bytes, vert_cap, index_cap);
    }
    if ((S32)(sBlockChunksUntil - sFrame) > 0)
    {   // a chunk got no storage lately: the buffer stays stock
        return false;
    }
    FSGeomChunk* chunk = nullptr;
    if (verts > vert_cap || indices > index_cap)
    {   // too big for a chunk: one of its own, sized to fit
        chunk = make_chunk(mask, verts, indices, true);
    }
    else
    {
        chunk = make_chunk(mask, vert_cap, index_cap, false);
    }
    return chunk && take_slice(chunk, verts, indices, out);
}

void FSGeometryStore::release(const FSGeomSlice& slice)
{
    if (!slice.mChunk)
    {
        return;
    }
    if (!on_main_thread())
    {
        std::lock_guard<std::mutex> lock(sForeignMutex);
        sForeign.push_back(slice);
        sHaveForeign = true;
        return;
    }
    retire(slice);
}

const FSGeomChunk* FSGeometryStore::chunk(U32 id)
{
    auto it = sChunks.find(id);
    return it != sChunks.end() ? it->second : nullptr;
}

U32 FSGeometryStore::attributeBuffer(const FSGeomChunk* chunk, U32 type)
{
    if (type == LLVertexBuffer::TYPE_TEXTURE_INDEX)
    {
        return chunk->mVB[LLVertexBuffer::TYPE_VERTEX];
    }
    if (type < FS_GEOM_TYPES && chunk->mVB[type])
    {
        return chunk->mVB[type];
    }
    return chunk->mVB[LLVertexBuffer::TYPE_VERTEX];
}

void FSGeometryStore::frame()
{
    ++sFrame;
    take_foreign();
    take_failed();
    if (!sRetired.empty() || sNeedFence || !reached(sKnownDone, sLastFence))
    {
        if (sNeedFence)
        {
            sLastFence = sNextSerial++;
            sNeedFence = false;
            FSGLStream::recordCall(&gl_fence, sLastFence);
        }
        const U32 done = sDone.load(std::memory_order_acquire);
        if (reached(done, sKnownDone))
        {
            sKnownDone = done;
        }
        if (!reached(sKnownDone, sLastFence))
        {   // the result is seen at a later frame
            FSGLStream::recordCall(&gl_poll, 0);
        }
        while (!sRetired.empty())
        {
            const Retired& front = sRetired.front();
            if (!reached(sKnownDone, front.mSerial))
            {
                if (sFrame - front.mFrame < FS_GEOM_MAX_WAIT_FRAMES)
                {
                    break;
                }
                ++sGivenBackEarly;
            }
            give_back(front.mSlice);
            sRetired.pop_front();
        }
    }

    // empty chunks: every slice they had was given back, so its fence has signalled and nothing reads them
    if (sChunks.empty() || (sFrame & 31))
    {
        return;
    }
    std::vector<FSGeomChunk*> dead;
    for (auto& entry : sChunks)
    {
        FSGeomChunk* chunk = entry.second;
        if (!chunk->mSlices && (chunk->mDedicated || chunk->mSealed || !sAccepting || sFrame - chunk->mEmptySince >= FS_GEOM_EMPTY_FRAMES))
        {
            dead.push_back(chunk);
        }
    }
    for (FSGeomChunk* chunk : dead)
    {
        destroy_chunk(chunk);
    }
}

U64 FSGeometryStore::bytesInUse()
{
    U64 used = 0;
    for (auto& group : sGroups)
    {
        const U32 vsize = vertex_size(group.first);
        for (const FSGeomChunk* chunk : group.second)
        {
            used += (U64)chunk->mVerts.used() * vsize + (U64)chunk->mIndices.used() * sizeof(U16);
        }
    }
    return used;
}

U32 FSGeometryStore::takeFailedChunks()
{
    const U32 sealed = sFailedSealed;
    sFailedSealed = 0;
    return sealed;
}

U32 FSGeometryStore::sealChunks(U64& bytes)
{
    llassert(on_main_thread());
    U32 sealed = 0;
    bytes = 0;
    for (auto& entry : sChunks)
    {
        FSGeomChunk* chunk = entry.second;
        if (!chunk->mSealed)
        {
            chunk->mSealed = true;
            ++sealed;
            bytes += chunk->mBytes;
        }
    }
    return sealed;
}

void FSGeometryStore::finish()
{
    take_foreign();
    if (!sRetired.empty() || !reached(sKnownDone, sLastFence))
    {
        sLastFence = sNextSerial++;
        sNeedFence = false;
        FSGLStream::recordCall(&gl_finish, sLastFence);
        sKnownDone = sLastFence;
        while (!sRetired.empty())
        {
            give_back(sRetired.front().mSlice);
            sRetired.pop_front();
        }
    }
    std::vector<FSGeomChunk*> all;
    for (auto& entry : sChunks)
    {
        all.push_back(entry.second);
    }
    U32 leaked = 0;
    for (FSGeomChunk* chunk : all)
    {
        if (chunk->mSlices)
        {   // a vertex buffer still holds a slice: it keeps its chunk (pointer) until it goes
            ++leaked;
            continue;
        }
        destroy_chunk(chunk);
    }
    if (leaked)
    {
        LL_WARNS("FSGeometryStore") << leaked << " chunks still hold slices of live vertex buffers at GL shutdown" << LL_ENDL;
    }
}

void FSGeometryStore::noteStock(U32 reason)
{
    if (reason < STOCK_COUNT)
    {
        sStock[reason].fetch_add(1, std::memory_order_relaxed);
    }
}

void FSGeometryStore::noteStoreAllocation()
{
    ++sStoreAllocations;
}

void FSGeometryStore::noteViolation(const std::string& what)
{
    ++sViolations;
    if (sViolationsLogged < FS_GEOM_LOGGED_VIOLATIONS)
    {
        ++sViolationsLogged;
        LL_WARNS("FSGeometryStore") << "FSPerfGeometryStoreVerify: " << what
                                    << (sViolationsLogged == FS_GEOM_LOGGED_VIOLATIONS ? " (no more are logged, only counted)" : "")
                                    << LL_ENDL;
    }
}

U64 FSGeometryStore::bytesAllocated()
{
    return sBytes;
}

std::string FSGeometryStore::summary(U64& allocated, U64& used)
{
    allocated = sBytes;
    used = 0;
    U32 chunks = 0;
    U32 dedicated = 0;
    U32 slices = 0;
    std::string groups;
    for (auto& group : sGroups)
    {
        const U32 vsize = vertex_size(group.first);
        U64 g_alloc = 0;
        U64 g_used = 0;
        U64 v_cap = 0;
        U64 v_used = 0;
        U64 i_cap = 0;
        U64 i_used = 0;
        U32 largest_v = 0;
        U32 holes = 0;
        U32 g_dedicated = 0;
        for (const FSGeomChunk* chunk : group.second)
        {
            ++chunks;
            slices += chunk->mSlices;
            g_alloc += chunk->mBytes;
            g_used += (U64)chunk->mVerts.used() * vsize + (U64)chunk->mIndices.used() * sizeof(U16);
            if (chunk->mDedicated)
            {
                ++dedicated;
                ++g_dedicated;
                continue;
            }
            v_cap += chunk->mVerts.capacity();
            v_used += chunk->mVerts.used();
            i_cap += chunk->mIndices.capacity();
            i_used += chunk->mIndices.used();
            largest_v = llmax(largest_v, chunk->mVerts.largestFree());
            holes += chunk->mVerts.freeRanges();
        }
        used += g_used;
        // per format: chunks, MB allocated/used, vertex and index occupancy of the shared chunks, and how
        // fragmented their free vertex room is (largest free range against all of it, and in how many ranges)
        groups += llformat("%s0x%x: %u chunks (%u own), %u/%u MB, verts %u%% indices %u%% used, largest free %u of %u free verts in %u ranges",
                           groups.empty() ? "" : "; ", group.first, (U32)group.second.size(), g_dedicated, (U32)(g_alloc >> 20),
                           (U32)(g_used >> 20), (U32)(v_used * 100 / llmax(v_cap, (U64)1)), (U32)(i_used * 100 / llmax(i_cap, (U64)1)),
                           largest_v, (U32)(v_cap - v_used), holes);
    }
    U32 stock[STOCK_COUNT];
    for (U32 i = 0; i < STOCK_COUNT; ++i)
    {
        stock[i] = sStock[i].exchange(0, std::memory_order_relaxed);
    }
    std::string line = llformat("%s, %u groups, %u chunks (%u for one buffer each), %u MB allocated, %u MB in use, %u slices, "
                                "%u retired waiting for their fence; last 30 s: %u buffers into the store, %u slices given back "
                                "(%u without their fence after %u frames), %u chunks made, %u deleted; kept stock: %u store off, "
                                "%u dynamic (no indices), %u too many vertices, %u off the main thread, %u format, %u left for 32 bit "
                                "indices, %u had pool storage, %u no chunk; %u verify violations; groups: %s",
                                sAccepting ? "on" : "off (draining)", (U32)sGroups.size(), chunks, dedicated, (U32)(sBytes >> 20),
                                (U32)(used >> 20), slices, (U32)sRetired.size(), sStoreAllocations, sGivenBack, sGivenBackEarly,
                                FS_GEOM_MAX_WAIT_FRAMES, sChunksMade, sChunksDeleted, stock[STOCK_OFF], stock[STOCK_DYNAMIC],
                                stock[STOCK_VERTS], stock[STOCK_THREAD], stock[STOCK_FORMAT], stock[STOCK_INDEX32], stock[STOCK_HELD],
                                stock[STOCK_FAILED], sViolations, groups.empty() ? "none" : groups.c_str());
    sStoreAllocations = 0;
    sGivenBack = 0;
    sGivenBackEarly = 0;
    sChunksMade = 0;
    sChunksDeleted = 0;
    return line;
}
