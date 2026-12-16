/**
 * @file fsvertexbuffer.cpp
 * @brief Firestorm additions to LLVertexBuffer: the worker-thread frees of the VBO pool, the vertex memory
 * accounting, the arena death notices (FSGDDArenaReleaseFreed), the buffers' own vertex array objects
 * (FSPerfVertexArrayObjects), the geometry store (FSPerfGeometryStore), the parallel geometry map recording,
 * and the pre-skinned attribute pointers (FSRenderSkinOnce). Split from llvertexbuffer.cpp (2026-12-11), code
 * moved unchanged. The members are declared in llvertexbuffer.h.
 *
 * $LicenseInfo:firstyear=2026&license=viewerlgpl$
 * Phoenix Firestorm Viewer Source Code
 * Copyright (C) 2026, The Phoenix Firestorm Project, Inc.
 *
 * Second Life Viewer Source Code
 * Copyright (C) 2010, Linden Research, Inc.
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
 * Linden Research, Inc., 945 Battery Street, San Francisco, CA  94111  USA
 * The Phoenix Firestorm Project, Inc., 1831 Oakwood Drive, Fairmont, Minnesota 56031-3225 USA
 * http://www.firestormviewer.org
 * $/LicenseInfo$
 */

#include "linden_common.h"

#include "fsvertexbuffer.h"

#include "llfasttimer.h"
#include "llvertexbuffer.h"
#include "llformat.h"   // FSPerfGeometryStoreVerify
#include "llglheaders.h"
#include "llglslshader.h"
#include "llmath.h"
#include "llthread.h"   // on_main_thread
#include "workqueue.h"  // pool frees on a worker thread

#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

// FSPerfPooledAllocator: the CPU copies freed or allocated here are llvertexbuffer.cpp's, which come from the block
// pool (the same redirect as there): the pairs stay matched across both files.
#include "fsblockpool.h"
#define ll_aligned_malloc_16(size) FSBlockPool::allocate(size)
#define ll_aligned_free_16(ptr) FSBlockPool::release(ptr)

// CPU copies the pool lets go of are freed on a worker thread. A pool entry's copy can be megabytes:
// its free goes back to the OS through the process heap, whose lock the decode and mesh threads share, and
// with the viewer's memory paged out the free touched cold pages (a 390 ms stall in LLDefaultVBOPool::clean).
// Collected while the pool walks its lists, posted at the end of the walk; freed here when no worker can.
FSFreeLater::~FSFreeLater()
{
    if (mBlocks.empty())
    {
        return;
    }
    LL::WorkQueue::ptr_t queue = LL::WorkQueue::getInstance("General");
    if (queue)
    {
        auto owned = std::make_shared<std::vector<U8*>>(std::move(mBlocks));
        if (queue->post([owned]() { for (U8* block : *owned) { ll_aligned_free_16(block); } }))
        {
            return;
        }
        mBlocks = std::move(*owned);
    }
    for (U8* block : mBlocks)
    {
        ll_aligned_free_16(block);
    }
}

//static
// fsAddExternalBytes
std::atomic<S64> sFSExternalBytes{ 0 };

//static
void LLVertexBuffer::fsAddExternalBytes(S64 delta)
{
    sFSExternalBytes.fetch_add(delta, std::memory_order_relaxed);
}

//static
U64 LLVertexBuffer::fsGetExternalBytes()
{
    return (U64)llmax(sFSExternalBytes.load(std::memory_order_relaxed), (S64)0);
}

// FSGDDArenaReleaseFreed: buffers that had an arena copy, as they are destroyed (on any thread), for the arenas to
// let their copies go at their next frame. A ring: an arena that reads too late (or never, its feature off) just
// misses the oldest, and its sweep drops those copies as it always did.
namespace
{
    constexpr U32 FS_DEAD_RING = 1u << 16;
    std::mutex sFSDeadArenaMutex;
    std::vector<LLVertexBuffer::FSDeadBuffer> sFSDeadArenaRing;
    U64 sFSDeadArenaWritten = 0;
    std::atomic<bool> sFSDeadArenaOn{ false };
}

//static
void LLVertexBuffer::fsSetArenaDeathNotices(bool on)
{
    sFSDeadArenaOn.store(on, std::memory_order_relaxed);
}

void LLVertexBuffer::fsNoteArenaDeath()
{
    if (!sFSDeadArenaOn.load(std::memory_order_relaxed))
    {
        return;
    }
    bool copied = false;
    for (U32 slot = 0; slot < FS_ARENA_SLOTS; ++slot)
    {
        copied = copied || mFSArenaEntry[slot] != nullptr;
    }
    if (!copied)
    {
        return;
    }
    std::lock_guard<std::mutex> lock(sFSDeadArenaMutex);
    if (sFSDeadArenaRing.size() != FS_DEAD_RING)
    {
        sFSDeadArenaRing.resize(FS_DEAD_RING);
    }
    sFSDeadArenaRing[(size_t)(sFSDeadArenaWritten % FS_DEAD_RING)] = { this, mFSContentSerial };
    ++sFSDeadArenaWritten;
}

//static
void LLVertexBuffer::fsTakeArenaDeaths(U64& read, std::vector<FSDeadBuffer>& out)
{
    out.clear();
    std::lock_guard<std::mutex> lock(sFSDeadArenaMutex);
    if (read > sFSDeadArenaWritten || sFSDeadArenaWritten - read > FS_DEAD_RING)
    {   // fell behind (or the first read): only what the ring still holds
        read = sFSDeadArenaWritten > FS_DEAD_RING ? sFSDeadArenaWritten - FS_DEAD_RING : 0;
    }
    out.reserve((size_t)(sFSDeadArenaWritten - read));
    for (; read < sFSDeadArenaWritten; ++read)
    {
        out.push_back(sFSDeadArenaRing[(size_t)(read % FS_DEAD_RING)]);
    }
}

// FSPerfVertexArrayObjects
bool LLVertexBuffer::sFSVAOEnabled = false;
U32 LLVertexBuffer::sFSDefaultVAO = 0;
U32 LLVertexBuffer::sFSBoundVAO = 0;
U32 LLVertexBuffer::sFSDefaultIndices = 0;
U32 LLVertexBuffer::sFSVAOGenerationNow = 1;
U32 LLVertexBuffer::sFSFrame = 1;
U32 LLVertexBuffer::sFSVAOClock = 0;

namespace
{
    // Objects of buffers destroyed off the main thread, deleted on it at the next setBuffer()
    std::mutex sFSDeadVAOMutex;
    std::vector<U32> sFSDeadVAOs;
    std::atomic<bool> sFSHaveDeadVAOs{ false };
}

//static
void LLVertexBuffer::fsSetVAOEnabled(bool enabled)
{
    ++sFSFrame;
    // not on Apple, where unmapping a buffer replaces its GL names
    sFSVAOEnabled = enabled && sFSDefaultVAO != 0 && !gGLManager.mIsApple;
    if (!sFSVAOEnabled)
    {
        fsUseDefaultVAO();
    }
}

//static
void LLVertexBuffer::fsSetDefaultVAO(U32 vao)
{
    sFSDefaultVAO = vao;
    sFSBoundVAO = vao;
    sFSDefaultIndices = 0;
    ++sFSVAOGenerationNow; // objects made in an earlier context are gone with it
    std::lock_guard<std::mutex> lock(sFSDeadVAOMutex);
    sFSDeadVAOs.clear();
    sFSHaveDeadVAOs = false;
}

//static
void LLVertexBuffer::fsBindDefaultVAO()
{
    glBindVertexArray(sFSDefaultVAO);
    sFSBoundVAO = sFSDefaultVAO;
    sGLRenderIndices = sFSDefaultIndices; // the index binding is the object's own
    // The global object's attribute pointers may belong to another buffer than the one bound
    // last (building an object binds its buffer): force the next setBuffer to set them up
    sGLRenderBuffer = 0;
    invalidateAttributeSetup(); // setupVertexBuffer() also ran inside the buffer's own object
}

//static
void LLVertexBuffer::fsForgetDeletedBuffer(U32 name)
{
    if (!name)
    {
        return;
    }
    // GL unbinds a deleted buffer from GL_ARRAY_BUFFER and from the bound vertex array object
    if (sGLRenderBuffer == name)
    {
        sGLRenderBuffer = 0;
    }
    if (sGLRenderIndices == name)
    {
        sGLRenderIndices = 0;
    }
    // Other vertex array objects keep the orphan attached, under a name glGenBuffers may hand out
    // again: what the global one holds is unknown, so the next setBuffer() binds its indices
    // whatever they are. (Not done by binding the global object first: code between a
    // setBuffer() and its draw may free a buffer, and that draw needs the object it set up.)
    if (sFSBoundVAO != sFSDefaultVAO && sFSDefaultIndices == name)
    {
        sFSDefaultIndices = U32_MAX;
    }
}

void LLVertexBuffer::fsReleaseVAOs()
{
    const bool live = mFSVAOGeneration == sFSVAOGenerationNow;
    for (FSVAO& v : mFSVAO)
    {
        if (v.mVAO && live)
        {
            if (on_main_thread())
            {
                if (sFSBoundVAO == v.mVAO)
                {
                    fsBindDefaultVAO();
                }
                glDeleteVertexArrays(1, &v.mVAO);
            }
            else
            {
                std::lock_guard<std::mutex> lock(sFSDeadVAOMutex);
                sFSDeadVAOs.push_back(v.mVAO);
                sFSHaveDeadVAOs = true;
            }
        }
        v = FSVAO();
    }
    mFSUses = 0;
}

// static
void LLVertexBuffer::fsDeleteDeadVAOs()
{
    if (sFSHaveDeadVAOs)
    {
        std::vector<U32> dead;
        {
            std::lock_guard<std::mutex> lock(sFSDeadVAOMutex);
            dead.swap(sFSDeadVAOs);
            sFSHaveDeadVAOs = false;
        }
        for (U32 vao : dead)
        {
            if (sFSBoundVAO == vao)
            {
                fsBindDefaultVAO();
            }
            glDeleteVertexArrays(1, &vao);
        }
    }
}
// see getFSContentSerial(). Atomic: buffers are made and filled on worker threads too
// (FSPerfThreadedGeometry, FSPerfParallelGeometry), and a plain ++ there could hand two buffers one serial.
std::atomic<U32> sFSNextContentSerial{ 0 };
U32 LLVertexBuffer::sFSInstanceCount = 0; // FSPerfShadowSinglePass
// FSRenderSkinOnce
LLVertexBuffer::fs_skin_once_hook_t LLVertexBuffer::sFSSkinOnceHook = nullptr;
LLVertexBuffer::fs_skin_once_serves_t LLVertexBuffer::sFSSkinOnceServes = nullptr;
U64 LLVertexBuffer::sFSPreskinLayout = 0;
U32 LLVertexBuffer::sFSPreskinBuffer = 0;
U32 LLVertexBuffer::sFSPreskinFirst = 0;
U32 LLVertexBuffer::sFSPreskinCapacity = 0;

// FSPerfGeometryStore (fsgeometrystore.h)
//
// Which buffers go in the store. LLVertexBuffer has no usage hint any more (LL dropped it), so this goes by
// what the buffer is:
//  - only while the store takes new buffers, and only on the main thread (the store's allocator and its
//    chunks are the main thread's; buffers are made there, worker threads only fill them);
//  - with indices: a buffer without them is drawn with glDrawArrays and is an immediate mode or stream
//    buffer (LLRender's), rebuilt all the time;
//  - with positions, at most 65536 vertices and 16 bit indices: what a 16 bit index can reach. A buffer that
//    switches to 32 bit indices later (setIndexData with U32, the GLTF and terrain paint map code) leaves the
//    store for the pool then, its contents copied along (fsStoreEvict);
//  - a buffer that has pool storage already stays in the pool (nothing moves between them live);
//  - a buffer in the store reallocated as one the store wouldn't take goes back to the pool with its contents,
//    which the stock path then resizes.
// Buffers rebuilt often (flexible objects, particles) do go in: a reallocation retires the old slice (given back
// once its fence has signalled) and takes a new one, which costs about what the pool's reuse delay did.
//
// What a store buffer keeps: its CPU copy (mMappedData, mMappedIndexData) laid out exactly as the stock one, so
// mapping, the strider accessors and the parallel geometry fill work unchanged. Uploads write each attribute's
// part of a flushed range into that attribute's chunk buffer (fsStoreFlush). As the stock path keeps the GL
// buffer whose size doesn't change, a reallocation keeps the vertices or indices whose size doesn't change (uploaded
// again into the new slice from the CPU copy, which fsStoreFlush keeps whole for that).
S32 LLVertexBuffer::fsStoreAllocate(U32 nverts, U32 nindices)
{
    U32 reason = FSGeometryStore::STOCK_COUNT;
    if (!FSGeometryStore::accepting())
    {
        reason = FSGeometryStore::STOCK_OFF;
    }
    else if (!on_main_thread())
    {
        reason = FSGeometryStore::STOCK_THREAD;
    }
    else if (!nindices || !nverts)
    {
        reason = FSGeometryStore::STOCK_DYNAMIC;
    }
    else if (nverts > 65536)
    {
        reason = FSGeometryStore::STOCK_VERTS;
    }
    else if (!(mTypeMask & MAP_VERTEX) || mIndicesType != GL_UNSIGNED_SHORT)
    {
        reason = FSGeometryStore::STOCK_FORMAT;
    }
    else if (!mFSStore.mChunk && (mGLBuffer || mGLIndices || mMappedData || mMappedIndexData))
    {
        reason = FSGeometryStore::STOCK_HELD;
    }
    if (reason != FSGeometryStore::STOCK_COUNT)
    {
        if (mFSStore.mChunk)
        {
            fsStoreEvict(reason);
        }
        else
        {
            FSGeometryStore::noteStock(reason);
        }
        return -1;
    }

    const bool in_store = mFSStore.mChunk != nullptr;
    U32 offsets[TYPE_MAX] = {};
    const U32 size = calcOffsets(mTypeMask, offsets, nverts);
    const U32 index_size = nindices * (U32)sizeof(U16);
    if (in_store && nverts == mFSStore.mVerts && nindices == mFSStore.mIndices && !mFSStore.mChunk->mSealed)
    {   // the same shape: the slice and the contents stay (not in a chunk FSVRAMPagingRecovery sealed: it moves out)
        mNumVerts = nverts;
        mNumIndices = nindices;
        return 1;
    }

    FSGeomSlice slice;
    if (!FSGeometryStore::allocate(mTypeMask, nverts, nindices, slice))
    {
        if (in_store)
        {
            fsStoreEvict(FSGeometryStore::STOCK_FAILED);
        }
        else
        {
            FSGeometryStore::noteStock(FSGeometryStore::STOCK_FAILED);
        }
        return -1;
    }
    // as the stock path keeps the GL buffer whose size doesn't change, with its contents
    const bool keep_verts = in_store && size == mSize;
    const bool keep_indices = in_store && index_size == mIndicesSize;
    if (in_store)
    {
        FSGeometryStore::release(mFSStore);
    }
    else
    {
        FSGeometryStore::noteStoreAllocation();
    }
    if (!keep_verts)
    {
        if (mMappedData)
        {
            ll_aligned_free_16(mMappedData);
        }
        mMappedData = (U8*)ll_aligned_malloc_16(size);
    }
    if (!keep_indices)
    {
        if (mMappedIndexData)
        {
            ll_aligned_free_16(mMappedIndexData);
        }
        mMappedIndexData = (U8*)ll_aligned_malloc_16(index_size);
    }
    fsReleaseVAOs(); // new storage, new layout
    if (fsConfiguredAttributeLayoutID() == mAttributeLayoutID)
    {
        invalidateAttributeSetup();
    }
    mFSStore = slice;
    mSize = size;
    mIndicesSize = index_size;
    memcpy(mOffsets, offsets, sizeof(mOffsets));
    mNumVerts = nverts;
    mNumIndices = nindices;
    mGLBuffer = slice.mChunk->mVB[TYPE_VERTEX];
    mGLIndices = slice.mChunk->mIB;
    mFSIndexByteBase = slice.mIndex * (U32)sizeof(U16);
    mAttributeLayoutID = fsNextAttributeLayoutID(); // unique per slice: the attribute setup cache keys on it
    mFSContentSerial = ++sFSNextContentSerial;    // a new slice: the arenas' entries of this buffer are stale
    if (keep_verts)
    {
        fsStoreFlush(GL_ARRAY_BUFFER, 0, mSize - 1, mMappedData, mMappedData);
    }
    if (keep_indices)
    {
        fsStoreFlush(GL_ELEMENT_ARRAY_BUFFER, 0, mIndicesSize - 1, mMappedIndexData, mMappedIndexData);
    }
    if (!mMappedData || !mMappedIndexData)
    {
        return 0;
    }
    return 1;
}

// The slice retired, the CPU copy freed: the buffer has no storage (destructor)
void LLVertexBuffer::fsStoreFree()
{
    if (!mFSStore.mChunk)
    {
        return;
    }
    FSGeometryStore::release(mFSStore); // queued for the main thread when this isn't it
    mFSStore = FSGeomSlice();
    mFSIndexByteBase = 0;
    if (fsConfiguredAttributeLayoutID() == mAttributeLayoutID)
    {
        invalidateAttributeSetup();
    }
    if (mMappedData)
    {
        ll_aligned_free_16(mMappedData);
    }
    if (mMappedIndexData)
    {
        ll_aligned_free_16(mMappedIndexData);
    }
    mMappedData = nullptr;
    mMappedIndexData = nullptr;
    mGLBuffer = 0;
    mGLIndices = 0;
    mSize = 0;
    mIndicesSize = 0;
}

// Leaves the store for the pool with what it holds: pool storage of the same sizes, filled from the CPU copy
// (fsStoreFlush keeps it whole). Then the stock path can resize it or switch it to 32 bit indices.
void LLVertexBuffer::fsStoreEvict(U32 reason)
{
    if (!mFSStore.mChunk)
    {
        return;
    }
    FSGeometryStore::noteStock(reason);
    U8* vertex_data = mMappedData;
    U8* index_data = mMappedIndexData;
    const U32 vertex_size = mSize;
    const U32 index_size = mIndicesSize;
    FSGeometryStore::release(mFSStore);
    mFSStore = FSGeomSlice();
    mFSIndexByteBase = 0;
    if (fsConfiguredAttributeLayoutID() == mAttributeLayoutID)
    {
        invalidateAttributeSetup();
    }
    mMappedData = nullptr;
    mMappedIndexData = nullptr;
    mGLBuffer = 0;
    mGLIndices = 0;
    mSize = 0;
    mIndicesSize = 0;
    if (vertex_size)
    {
        genBuffer(vertex_size);
        if (mMappedData && vertex_data)
        {
            memcpy(mMappedData, vertex_data, vertex_size);
            flush_vbo(GL_ARRAY_BUFFER, 0, vertex_size - 1, mMappedData, mMappedData);
        }
    }
    if (index_size)
    {
        genIndices(index_size);
        if (mMappedIndexData && index_data)
        {
            memcpy(mMappedIndexData, index_data, index_size);
            flush_vbo(GL_ELEMENT_ARRAY_BUFFER, 0, index_size - 1, mMappedIndexData, mMappedIndexData);
        }
    }
    if (vertex_data)
    {
        ll_aligned_free_16(vertex_data);
    }
    if (index_data)
    {
        ll_aligned_free_16(index_data);
    }
}

// Uploads bytes [start, end] of the CPU layout (dst: mMappedData or mMappedIndexData; data: what to send, which
// may be the caller's own array) into the slice. A vertex range can span several attributes' regions and the
// padding between them: each attribute's part goes to its own chunk buffer, at the slice's first vertex.
void LLVertexBuffer::fsStoreFlush(U32 target, U32 start, U32 end, const void* data, U8* dst)
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_VERTEX;
    mFSContentSerial = ++sFSNextContentSerial; // as flush_vbo: the arenas compare it
    if (end == 0 || end < start || !data)
    {   // as flush_vbo: the (0, 0) range is the merge loop's empty start
        return;
    }
    const U8* src = (const U8*)data;
    const U32 bytes = end - start + 1;
    // The CPU copy stays whole: set*Data pass their own arrays, which the stock path doesn't copy (its CPU
    // copy then goes stale). The store's evictions and kept contents are uploaded from it.
    const U32 dst_size = target == GL_ELEMENT_ARRAY_BUFFER ? mIndicesSize : mSize;
    if (dst && src != dst + start && end < dst_size)
    {
        memcpy(dst + start, src, bytes);
    }
    const FSGeomChunk* chunk = mFSStore.mChunk;
    auto upload = [](U32 buffer, U32 offset, U32 size, const U8* from)
    {
        constexpr U32 block_size = 65536; // as flush_vbo
        for (U32 i = 0; i < size; i += block_size)
        {
            const U32 part = llmin(block_size, size - i);
            if (gGLManager.mHasDSA)
            {
                glNamedBufferSubData(buffer, offset + i, part, from + i);
            }
            else
            {
                glBufferSubData(GL_COPY_WRITE_BUFFER, offset + i, part, from + i);
            }
        }
    };
    if (target == GL_ELEMENT_ARRAY_BUFFER)
    {
        // Clamped to the slice: past it is the next buffer's indices in the shared chunk (a stock
        // buffer's overrun stayed in its own GL buffer)
        if (start >= mIndicesSize)
        {
            return;
        }
        const U32 index_bytes = llmin(bytes, mIndicesSize - start);
        if (!gGLManager.mHasDSA)
        {
            glBindBuffer(GL_COPY_WRITE_BUFFER, chunk->mIB);
        }
        //upload(chunk->mIB, mFSIndexByteBase + start, bytes, src);
        upload(chunk->mIB, mFSIndexByteBase + start, index_bytes, src);
    }
    else
    {
        for (U32 type = 0; type < TYPE_TEXTURE_INDEX; ++type)
        {
            if (!(mTypeMask & (1 << type)))
            {
                continue;
            }
            const U32 region = mOffsets[type];
            const U32 region_end = region + sTypeSize[type] * mNumVerts; // one past
            const U32 lo = llmax(start, region);
            const U32 hi = llmin(end + 1, region_end);
            if (lo >= hi)
            {
                continue;
            }
            if (!gGLManager.mHasDSA)
            {
                glBindBuffer(GL_COPY_WRITE_BUFFER, chunk->mVB[type]);
            }
            upload(chunk->mVB[type], mFSStore.mVertex * sTypeSize[type] + (lo - region), hi - lo, src + (lo - start));
        }
    }
    if (!gGLManager.mHasDSA)
    {
        glBindBuffer(GL_COPY_WRITE_BUFFER, 0);
    }
}

void LLVertexBuffer::fsAttributeLocation(AttributeType type, U32& gl_buffer, U32& offset) const
{
    if (mFSStore.mChunk)
    {
        const AttributeType held = type == TYPE_TEXTURE_INDEX ? TYPE_VERTEX : type; // the w of the position
        gl_buffer = mFSStore.mChunk->mVB[held];
        offset = mFSStore.mVertex * sTypeSize[held] + (type == TYPE_TEXTURE_INDEX ? 12 : 0);
        return;
    }
    gl_buffer = mGLBuffer;
    offset = mOffsets[type];
}

// FSPerfGeometryStoreVerify: a stock draw of a store buffer must stay in its slice. Reads the CPU copy, which the
// store keeps whole.
void LLVertexBuffer::fsStoreCheckDraw(U32 start, U32 end, U32 count, U32 indices_offset, bool elements) const
{
    const FSGeomSlice& slice = mFSStore;
    std::string bad;
    if (slice.mVerts != mNumVerts || slice.mIndices != mNumIndices)
    {
        bad = llformat("slice of %u vertices and %u indices for a buffer of %u and %u", slice.mVerts, slice.mIndices, mNumVerts,
                       mNumIndices);
    }
    else if (!elements)
    {
        if (start + count > mNumVerts)
        {
            bad = llformat("glDrawArrays of vertices %u to %u past its %u", start, start + count, mNumVerts);
        }
    }
    else if (indices_offset + count > mNumIndices || end >= mNumVerts || start > end)
    {
        bad = llformat("indices %u to %u (of %u), vertex range %u to %u (of %u)", indices_offset, indices_offset + count, mNumIndices,
                       start, end, mNumVerts);
    }
    else if (mMappedIndexData)
    {
        const U16* indices = (const U16*)mMappedIndexData + indices_offset;
        for (U32 i = 0; i < count; ++i)
        {
            if (indices[i] >= mNumVerts)
            {
                bad = llformat("index %u at %u is past its %u vertices", indices[i], indices_offset + i, mNumVerts);
                break;
            }
        }
    }
    if (!bad.empty())
    {
        FSGeometryStore::noteViolation(llformat("stock draw of buffer %p (format 0x%x, chunk %u, first vertex %u, first index %u): ",
                                                this, mTypeMask, slice.mChunk ? slice.mChunk->mId : 0, slice.mVertex, slice.mIndex) +
                                       bad);
    }
}

// static
void LLVertexBuffer::fsStoreFrame(bool enabled, U32 chunk_mb, bool verify)
{
    FSGeometryStore::configure(enabled, chunk_mb, verify);
    FSGeometryStore::frame();
}

// Parallel geometry: see FSMapRecorder in llvertexbuffer.h
std::atomic<bool> sFSMapRecordingActive{ false };
static thread_local LLVertexBuffer::FSMapRecorder* tFSMapRecorder = nullptr;

//static
void LLVertexBuffer::fsSetMapRecordingActive(bool active)
{
    sFSMapRecordingActive.store(active);
}

//static
void LLVertexBuffer::fsSetThreadMapRecorder(FSMapRecorder* recorder)
{
    tFSMapRecorder = recorder;
}

//static
void LLVertexBuffer::fsReplayMap(const FSMapRecord& record)
{
    if (record.mType < 0)
    {
        record.mBuffer->mapIndexBuffer(record.mIndex, record.mCount);
    }
    else
    {
        record.mBuffer->mapVertexBuffer((AttributeType)record.mType, record.mIndex, record.mCount);
    }
}

// Returns nullptr when the calling thread is not recording (normal path).
U8* LLVertexBuffer::fsRecordMap(S32 type, U32 index, S32 count)
{
    FSMapRecorder* rec = tFSMapRecorder;
    if (!rec)
    {
        return nullptr;
    }
    if (rec->mCount < FSMapRecorder::MAX_RECORDS)
    {
        rec->mRecords[rec->mCount++] = { this, type, index, count };
    }
    else
    {
        rec->mOverflow = true;
    }
    if (type < 0)
    {
        return mMappedIndexData + sizeof(U16) * index;
    }
    return mMappedData + mOffsets[type] + sTypeSize[type] * index;
}

// Never upload into a buffer's own object. Without DSA the upload targets the
// bound buffer, which setBuffer() no longer binds for a buffer drawn through its own object:
// bind it here, and leave the array tracker unset so setBuffer sets the pointers up again.
// With DSA nothing is bound, so whichever object is bound stays.
void LLVertexBuffer::fsBindForUpload(GLenum target)
{
    if (!gGLManager.mHasDSA)
    {
        fsUseDefaultVAO();
        if (target == GL_ARRAY_BUFFER && sGLRenderBuffer != mGLBuffer)
        {
            glBindBuffer(GL_ARRAY_BUFFER, mGLBuffer);
            sGLRenderBuffer = 0;
        }
        else if (target == GL_ELEMENT_ARRAY_BUFFER && sGLRenderIndices != mGLIndices)
        {
            glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, mGLIndices);
            sGLRenderIndices = mGLIndices;
            sFSDefaultIndices = mGLIndices;
        }
    }
}

// FSPerfGeometryStore: setupVertexBuffer for a buffer in the store. The same formats, but each attribute
// reads its chunk buffer from the slice's first vertex on, so the draws' vertex numbers stay the buffer's own. Done
// with glVertexAttribPointer and a bind per buffer, not ARB_vertex_attrib_binding: everything else that points
// attributes (setupVertexBuffer, the skin-once hook, the arenas, the buffers' own vertex array objects capturing
// this) uses glVertexAttribPointer, which resets an attribute's binding, so a format set once per mask would need
// putting back after each of them; a redundant bind costs nothing (the render thread's recorder drops it).
// Leaves the chunk's position buffer bound, which is mGLBuffer, as the draws' checks expect.
void LLVertexBuffer::fsSetupStoreAttributes(U32 data_mask)
{
    const FSGeomChunk* chunk = mFSStore.mChunk;
    const size_t first = mFSStore.mVertex;
    U32 bound = sGLRenderBuffer;
    auto at = [&](AttributeType type) -> void*
    {
        // An attribute the chunk lacks (a shader wanting more than the buffer's mask; only asserted in setBuffer) reads
        // the positions instead: buffer 0 made the offset a client pointer to a small address in a compatibility context
        //const U32 buffer = chunk->mVB[type];
        const U32 buffer = FSGeometryStore::attributeBuffer(chunk, type);
        if (buffer != bound)
        {
            glBindBuffer(GL_ARRAY_BUFFER, buffer);
            bound = buffer;
        }
        return (void*)(first * sTypeSize[type]);
    };

    if (data_mask & MAP_NORMAL)
    {
        glVertexAttribPointer(TYPE_NORMAL, 3, GL_FLOAT, GL_FALSE, sTypeSize[TYPE_NORMAL], at(TYPE_NORMAL));
    }
    if (data_mask & MAP_TEXCOORD3)
    {
        glVertexAttribPointer(TYPE_TEXCOORD3, 2, GL_FLOAT, GL_FALSE, sTypeSize[TYPE_TEXCOORD3], at(TYPE_TEXCOORD3));
    }
    if (data_mask & MAP_TEXCOORD2)
    {
        glVertexAttribPointer(TYPE_TEXCOORD2, 2, GL_FLOAT, GL_FALSE, sTypeSize[TYPE_TEXCOORD2], at(TYPE_TEXCOORD2));
    }
    if (data_mask & MAP_TEXCOORD1)
    {
        glVertexAttribPointer(TYPE_TEXCOORD1, 2, GL_FLOAT, GL_FALSE, sTypeSize[TYPE_TEXCOORD1], at(TYPE_TEXCOORD1));
    }
    if (data_mask & MAP_TANGENT)
    {
        glVertexAttribPointer(TYPE_TANGENT, 4, GL_FLOAT, GL_FALSE, sTypeSize[TYPE_TANGENT], at(TYPE_TANGENT));
    }
    if (data_mask & MAP_TEXCOORD0)
    {
        glVertexAttribPointer(TYPE_TEXCOORD0, 2, GL_FLOAT, GL_FALSE, sTypeSize[TYPE_TEXCOORD0], at(TYPE_TEXCOORD0));
    }
    if (data_mask & MAP_COLOR)
    {   // emissive instead of color when both are wanted, as setupVertexBuffer
        void* ptr = (data_mask & MAP_EMISSIVE) ? at(TYPE_EMISSIVE) : at(TYPE_COLOR);
        glVertexAttribPointer(TYPE_COLOR, 4, GL_UNSIGNED_BYTE, GL_TRUE, sTypeSize[TYPE_COLOR], ptr);
    }
    if (data_mask & MAP_EMISSIVE)
    {
        void* ptr = at(TYPE_EMISSIVE);
        glVertexAttribPointer(TYPE_EMISSIVE, 4, GL_UNSIGNED_BYTE, GL_TRUE, sTypeSize[TYPE_EMISSIVE], ptr);
        if (!(data_mask & MAP_COLOR))
        {
            glVertexAttribPointer(TYPE_COLOR, 4, GL_UNSIGNED_BYTE, GL_TRUE, sTypeSize[TYPE_EMISSIVE], ptr);
        }
    }
    if (data_mask & MAP_WEIGHT)
    {
        glVertexAttribPointer(TYPE_WEIGHT, 1, GL_FLOAT, GL_FALSE, sTypeSize[TYPE_WEIGHT], at(TYPE_WEIGHT));
    }
    if (data_mask & MAP_WEIGHT4)
    {
        glVertexAttribPointer(TYPE_WEIGHT4, 4, GL_FLOAT, GL_FALSE, sTypeSize[TYPE_WEIGHT4], at(TYPE_WEIGHT4));
    }
    if (data_mask & MAP_JOINT)
    {
        glVertexAttribIPointer(TYPE_JOINT, 4, GL_UNSIGNED_SHORT, sTypeSize[TYPE_JOINT], at(TYPE_JOINT));
    }
    if (data_mask & MAP_CLOTHWEIGHT)
    {
        glVertexAttribPointer(TYPE_CLOTHWEIGHT, 4, GL_FLOAT, GL_TRUE, sTypeSize[TYPE_CLOTHWEIGHT], at(TYPE_CLOTHWEIGHT));
    }
    if (data_mask & MAP_TEXTURE_INDEX)
    {   // the w of the position
        void* ptr = (void*)((size_t)at(TYPE_VERTEX) + 12);
        glVertexAttribIPointer(TYPE_TEXTURE_INDEX, 1, GL_UNSIGNED_INT, sTypeSize[TYPE_VERTEX], ptr);
    }
    if (data_mask & MAP_VERTEX)
    {
        glVertexAttribPointer(TYPE_VERTEX, 3, GL_FLOAT, GL_FALSE, sTypeSize[TYPE_VERTEX], at(TYPE_VERTEX));
    }
    if (bound != mGLBuffer)
    {
        glBindBuffer(GL_ARRAY_BUFFER, mGLBuffer);
    }
    sGLRenderBuffer = mGLBuffer;
    fsConfiguredAttributeLayoutID() = mAttributeLayoutID;
    fsConfiguredAttributeBuffer() = mGLBuffer;
    fsConfiguredAttributeMask() = data_mask;
    sFSPreskinLayout = 0; // FSRenderSkinOnce: every pointer is this buffer's own again
    STOP_GLERROR;
}

// FSRenderSkinOnce (see the header). Main thread, with a skinning program bound and this buffer set.
bool LLVertexBuffer::fsBindPreskinned(U32 gl_buffer, U32 first, U32 capacity) const
{
    LLGLSLShader* shader = LLGLSLShader::sCurBoundShaderPtr;
    if (!shader || !gl_buffer || !mGLBuffer)
    {
        return false;
    }
    const U32 data_mask = shader->mAttributeMask;
    if (sFSPreskinLayout == mAttributeLayoutID && sFSPreskinBuffer == gl_buffer && sFSPreskinFirst == first &&
        sFSPreskinCapacity == capacity && sFSBoundVAO == sFSDefaultVAO && fsConfiguredAttributeMask() == data_mask &&
        sGLRenderBuffer == mGLBuffer && sGLRenderIndices == mGLIndices)
    {   // already so
        return false;
    }
    // The global object with this program's arrays enabled: a buffer's own object must keep its own pointers.
    // Every attribute from this buffer first, as setBuffer() would, then the three skinned ones moved over. When
    // the global object is bound and its pointers are this buffer's for this program already (setBuffer() just
    // set them up, or they read an earlier copy of it), only the three are moved.
    const bool own_pointers = sFSBoundVAO == sFSDefaultVAO && fsConfiguredAttributeLayoutID() == mAttributeLayoutID &&
                              fsConfiguredAttributeBuffer() == mGLBuffer && fsConfiguredAttributeMask() == data_mask;
    setupClientArrays(data_mask);
    if (sGLRenderBuffer != mGLBuffer)
    {
        glBindBuffer(GL_ARRAY_BUFFER, mGLBuffer);
        sGLRenderBuffer = mGLBuffer;
    }
    if (!own_pointers)
    {
        const_cast<LLVertexBuffer*>(this)->setupVertexBuffer();
    }
    if (mGLIndices != sGLRenderIndices)
    {
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, mGLIndices);
        sGLRenderIndices = mGLIndices;
    }

    const size_t stride = sizeof(LLVector4);
    const size_t base = (size_t)first * stride;
    const size_t region = (size_t)capacity * stride;
    glBindBuffer(GL_ARRAY_BUFFER, gl_buffer);
    if (data_mask & MAP_VERTEX)
    {
        glVertexAttribPointer(TYPE_VERTEX, 3, GL_FLOAT, GL_FALSE, (GLsizei)stride, (void*)base);
    }
    if (data_mask & MAP_NORMAL)
    {
        glVertexAttribPointer(TYPE_NORMAL, 3, GL_FLOAT, GL_FALSE, (GLsizei)stride, (void*)(region + base));
    }
    if (data_mask & MAP_TANGENT)
    {
        glVertexAttribPointer(TYPE_TANGENT, 4, GL_FLOAT, GL_FALSE, (GLsizei)stride, (void*)(2 * region + base));
    }
    glBindBuffer(GL_ARRAY_BUFFER, mGLBuffer);   // the texture index and the rest stay this buffer's

    sFSPreskinLayout = mAttributeLayoutID;
    sFSPreskinBuffer = gl_buffer;
    sFSPreskinFirst = first;
    sFSPreskinCapacity = capacity;
    STOP_GLERROR;
    return true;
}

void LLVertexBuffer::fsEndPreskinned() const
{
    if (sFSPreskinLayout == 0 || sFSPreskinLayout != mAttributeLayoutID || !mGLBuffer)
    {
        return;
    }
    if (sFSBoundVAO != sFSDefaultVAO)
    {   // the pointers that read pre-skinned vertices are in the global object, not the one bound
        return;
    }
    if (sGLRenderBuffer != mGLBuffer)
    {
        glBindBuffer(GL_ARRAY_BUFFER, mGLBuffer);
        sGLRenderBuffer = mGLBuffer;
    }
    const_cast<LLVertexBuffer*>(this)->setupVertexBuffer();
    STOP_GLERROR;
}

// LLVertexBuffer::setBuffer(): the buffer's own vertex array object for this attribute mask. True: bound, setBuffer()
// is done.
bool LLVertexBuffer::fsSetBufferVAO(U32 data_mask)
{
    // FSPerfVertexArrayObjects: the buffer's own object for this attribute mask
    fsDeleteDeadVAOs();
    // FSRenderSkinOnce: while the global object's pointers read this buffer's pre-skinned vertices, stay in it
    // (the checks below find its layout set up), so the draws of a run don't each rebuild it; the skinning hook
    // puts the buffer's own pointers back where a draw doesn't want them
    // ...and a buffer whose draws are about to read its skinned copy is set up there in the first place: its own
    // object would be left at the draw, after building or binding it for nothing
    const bool fs_preskinned = sFSPreskinLayout != 0 && sFSPreskinLayout == mAttributeLayoutID && sFSBoundVAO == sFSDefaultVAO;
    if (sFSVAOEnabled && mGLBuffer && !fs_preskinned && !(sFSSkinOnceServes && sFSSkinOnceServes(this)))
    {
        if (mFSVAOGeneration != sFSVAOGenerationNow)
        {   // made in an earlier context: the names are gone with it
            for (FSVAO& v : mFSVAO)
            {
                v = FSVAO();
            }
            mFSVAOGeneration = sFSVAOGenerationNow;
            mFSUses = 0;
        }
        if (mFSUses < 2 && mFSLastUseFrame != sFSFrame)
        {   // drawn in another frame than before
            ++mFSUses;
            mFSLastUseFrame = sFSFrame;
        }
        if (mFSUses >= 2)
        {
            FSVAO* slot = nullptr;
            FSVAO* oldest = &mFSVAO[0];   // an empty slot, or the least recently used one
            for (FSVAO& v : mFSVAO)
            {
                if (v.mVAO && v.mMask == data_mask)
                {
                    slot = &v;
                    break;
                }
                if (oldest->mVAO && (!v.mVAO || v.mLastUse < oldest->mLastUse))
                {
                    oldest = &v;
                }
            }
            if (!slot)
            {   // build it: the same calls as below, captured once
                slot = oldest;
                if (slot->mVAO)
                {
                    if (sFSBoundVAO == slot->mVAO)
                    {
                        fsBindDefaultVAO();
                    }
                    glDeleteVertexArrays(1, &slot->mVAO);
                    slot->mVAO = 0;
                }
                if (sFSBoundVAO == sFSDefaultVAO)
                {
                    sFSDefaultIndices = sGLRenderIndices;
                }
                U32 vao = 0;
                glGenVertexArrays(1, &vao);
                glBindVertexArray(vao);
                sFSBoundVAO = vao;
                glBindBuffer(GL_ARRAY_BUFFER, mGLBuffer);
                sGLRenderBuffer = mGLBuffer;
                setupVertexBuffer();
                for (U32 i = 0; i < TYPE_MAX; ++i)
                {
                    if (data_mask & (1 << i))
                    {
                        glEnableVertexAttribArray(i);
                    }
                }
                if (mGLIndices)
                {
                    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, mGLIndices);
                }
                slot->mVAO = vao;
                slot->mMask = data_mask;
            }
            else if (sFSBoundVAO != slot->mVAO)
            {
                if (sFSBoundVAO == sFSDefaultVAO)
                {
                    sFSDefaultIndices = sGLRenderIndices;
                }
                glBindVertexArray(slot->mVAO);
                sFSBoundVAO = slot->mVAO;
            }
            slot->mLastUse = ++sFSVAOClock;
            sGLRenderIndices = mGLIndices;  // this object's index buffer
            sGLRenderBuffer = mGLBuffer;    // as the draw checks expect; the layout is captured
            STOP_GLERROR;
            return true;
        }
    }
    fsUseDefaultVAO();
    return false;
}

// gen_buffer() in llvertexbuffer.cpp: true when the name is made here, in ret.
bool fsGenBufferRecording(U32& ret)
{
    // FSRenderThread: the stream serves names from its own pools, refilled ahead without waiting, in
    // batches of up to 256. A batch of 4096 here could never come from them: every refill of this pool waited
    // for the render thread to replay everything queued (and the AMD path below drained its pool about 8 times).
    if (FSGLStream::isRecording())
    {
        if (gGLManager.mHasDSA)
        {
            glCreateBuffers(1, &ret);
        }
        else
        {
            glGenBuffers(1, &ret);
        }
        return true;
    }
    return false;
}

// LLVertexBuffer::allocateBuffer(): true when the store took the buffer, or failed it; result says which.
bool LLVertexBuffer::fsAllocateBufferStore(U32 nverts, U32 nindices, bool& result)
{
    // FSPerfGeometryStore: static buffers live in the store (fsStoreAllocate says which)
    if (mFSStore.mChunk || FSGeometryStore::accepting())
    {
        const S32 stored = fsStoreAllocate(nverts, nindices);
        if (stored >= 0)
        {
            result = stored > 0;
            return true;
        }
    }
    return false;
}

// LLVertexBuffer::flush_vbo(): true when nothing below applies (an empty range, or a buffer in the store).
bool LLVertexBuffer::fsFlushVBO(GLenum target, U32 start, U32 end, void* data, U8* dst)
{
    // Vulkanstorm 9cceecd222: an empty range (end == start - 1, which wraps to 0xFFFFFFFF for start 0) made the block loop
    // below never end; the geometry store path is guarded too
    if (end == start - 1)
    {
        return true;
    }
    // FSPerfGeometryStore: into the slice, attribute by attribute; nothing below applies to it
    if (mFSStore.mChunk)
    {
        fsStoreFlush(target, start, end, data, dst);
        return true;
    }
    fsBindForUpload(target); // never upload into a buffer's own object (fsvertexbuffer.cpp)
    return false;
}

// LLVertexBuffer::drawRange(): true when the draw is made here (FSPerfShadowSinglePass).
bool LLVertexBuffer::fsDrawRange(U32 mode, U32 start, U32 end, U32 count, U32 indices_offset) const
{
    // FSRenderSkinOnce: vertices skinned once this frame, or the shader skins them as before
    if (sFSSkinOnceHook && LLGLSLShader::sCurBoundShaderPtr && LLGLSLShader::sCurBoundShaderPtr->mFeatures.hasObjectSkinning)
    {
        sFSSkinOnceHook(this, start, end);
        STOP_GLERROR;
    }
    // FSPerfShadowSinglePass: one instance per sun cascade
    if (sFSInstanceCount)
    {
        glDrawElementsInstanced(sGLMode[mode], count, mIndicesType,
            (GLvoid*) (indices_offset * (size_t) mIndicesStride + mFSIndexByteBase), sFSInstanceCount); // FSPerfGeometryStore: the slice's first index
        STOP_GLERROR;
        return true;
    }
    return false;
}
