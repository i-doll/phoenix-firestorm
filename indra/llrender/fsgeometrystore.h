/**
 * @file fsgeometrystore.h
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

#ifndef FS_GEOMETRYSTORE_H
#define FS_GEOMETRYSTORE_H

#include "stdtypes.h"
#include "fsgddrangeallocator.h"

#include <string>

// FSPerfGeometryStore. Without it every LLVertexBuffer owns a GL buffer from the pool, and each GPU-driven
// pass (newview/fsgddarena.cpp) copies the buffers it draws into an arena of its own, so the same geometry
// sat in video memory up to four times. With it, the static buffers (see LLVertexBuffer::fsStoreAllocate for
// which) live in the store instead, and the arenas draw from the store where they are:
//  - A group per vertex format: an exact LLVertexBuffer type mask, 16 bit indices.
//  - A group owns chunks. A chunk is laid out like an arena: one GL buffer per attribute in the mask (a
//    vertex at the same index in each) and one 16 bit index buffer. Chunks are FSPerfGeometryStoreChunkMB
//    big and never resized or moved; a group grows by adding one. A buffer too big for a chunk gets a
//    chunk of its own, sized to fit.
//  - A buffer's slice: its chunk, first vertex and first index there. Its indices stay relative to its own
//    first vertex, so the stock path draws it with its attribute pointers at the slice's first vertex and
//    the index offset moved on by the slice's first index; a multi-draw uses them as base vertex and first
//    index.
//  - A freed slice is retired: it goes back to its chunk's allocator only once a fence recorded after
//    the frame it was freed in has signalled (in stream order with the render thread, never waited on). An
//    empty chunk is deleted the same way. Freed off the main thread, a slice is queued for the main thread.
// No compaction in this version: FSGeometryStore's log line says how fragmented the chunks are.

// LLVertexBuffer::TYPE_MAX (fsgeometrystore.cpp checks it)
constexpr U32 FS_GEOM_TYPES = 14;

struct FSGeomChunk
{
    U32 mId = 0;                    // never 0: the arenas' source key (FSGDDArenaEntry::mSource)
    U32 mMask = 0;                  // the group's type mask
    U32 mVB[FS_GEOM_TYPES] = {};    // per type in mMask; TYPE_TEXTURE_INDEX has none (the w of TYPE_VERTEX)
    U32 mIB = 0;                    // 16 bit indices
    U32 mVertCap = 0;               // vertices each attribute buffer holds
    U32 mIndexCap = 0;
    U64 mBytes = 0;                 // all its buffers
    FSGDDRangeAllocator mVerts;     // in vertices
    FSGDDRangeAllocator mIndices;   // in indices
    U32 mSlices = 0;                // slices allocated, retired ones until their fence signalled
    U32 mEmptySince = 0;            // store frame it became empty
    bool mDedicated = false;        // made for one buffer too big for a chunk
    bool mSealed = false;           // sealChunks: no new slices, deleted once empty
};

struct FSGeomSlice
{
    FSGeomChunk* mChunk = nullptr;
    U32 mVertex = 0;                // first vertex in the chunk
    U32 mVerts = 0;
    U32 mIndex = 0;                 // first index in the chunk
    U32 mIndices = 0;
};

namespace FSGeometryStore
{
    // Once a frame, main thread: FSPerfGeometryStore, FSPerfGeometryStoreChunkMB, FSPerfGeometryStoreVerify.
    // Turning the store off only stops new buffers going in: buffers in it stay there until freed, and its
    // chunks go once empty.
    void configure(bool enabled, U32 chunk_mb, bool verify);
    bool accepting();               // new buffers go to the store
    bool verify();                  // FSPerfGeometryStoreVerify

    // Main thread. A slice of verts vertices and indices indices in the group of mask; false when the GL
    // couldn't give a chunk (the buffer then stays stock).
    bool allocate(U32 mask, U32 verts, U32 indices, FSGeomSlice& out);
    // Any thread: retires the slice (see above)
    void release(const FSGeomSlice& slice);
    // Main thread: the chunk with this id, nullptr when it is gone
    const FSGeomChunk* chunk(U32 id);
    // A chunk's buffer for type (an attribute it lacks reads its positions instead: in range, never used)
    U32 attributeBuffer(const FSGeomChunk* chunk, U32 type);

    // Once a frame, main thread: fences, retired slices given back, empty chunks deleted
    void frame();
    // Main thread, FSVRAMPagingRecovery (newview/fsvrampaging.cpp): every chunk there is now takes no new slices
    // and is deleted once its slices are freed, so buffers made from now on go to new chunks. With the groups
    // rebuilt, their geometry moves out of chunks the OS paged out to system memory. The chunks sealed and their
    // bytes.
    U32 sealChunks(U64& bytes);
    // Main thread, once a frame: how many chunks the driver gave no storage (found by a check in stream order)
    // were sealed since the last call. Their buffers drew nothing: the caller rebuilds the groups, which puts
    // them in stock buffers or new chunks.
    U32 takeFailedChunks();
    // GL going away (LLVertexBuffer::cleanupClass): waits for the GPU in stream order and deletes every chunk
    void finish();

    // Why a buffer stayed in the stock pool (LLVertexBuffer::fsStoreAllocate), counted for the log
    enum EStock
    {
        STOCK_OFF = 0,          // the store doesn't take new buffers
        STOCK_DYNAMIC,          // no indices: immediate mode and stream buffers drawn with glDrawArrays
        STOCK_VERTS,            // more vertices than 16 bit indices reach
        STOCK_THREAD,           // allocated off the main thread
        STOCK_FORMAT,           // no positions, or a format the store doesn't take
        STOCK_INDEX32,          // left the store when it switched to 32 bit indices
        STOCK_HELD,             // already had pool storage
        STOCK_FAILED,           // no chunk could be made
        STOCK_COUNT
    };
    void noteStock(U32 reason);
    void noteStoreAllocation();

    // FSPerfGeometryStoreVerify: a draw out of its slice's range, the first few logged
    void noteViolation(const std::string& what);

    U64 bytesAllocated();           // counted as vertex memory too (LLVertexBuffer::fsAddExternalBytes)
    U64 bytesInUse();               // main thread: the slices' bytes, as summary counts them, without its side effects
    // Every 30 s (newview/fsgddarena.cpp, fsVertexMemoryTick): groups, chunks, bytes, slices, retired, fragmentation
    // and the stock reasons since the last call
    std::string summary(U64& allocated, U64& used);
}

#endif // FS_GEOMETRYSTORE_H
