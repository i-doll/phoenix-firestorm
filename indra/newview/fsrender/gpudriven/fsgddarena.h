/**
 * @file fsgddarena.h
 * @brief Vertex arenas for GPU-driven draws (FSPerfGPUDrivenDraws, FSPerfGPUDrivenPBR)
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

#ifndef FS_GDDARENA_H
#define FS_GDDARENA_H

#include "llvertexbuffer.h"
#include "fsgddrangeallocator.h" // FSGDDRangeAllocator, in llrender so the geometry store shares it

#include <map>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

struct FSGDDArenaEntry
{
    U32 mSerial = 0;        // LLVertexBuffer::getFSContentSerial() of the copy
    U32 mVertex = 0;        // first vertex of the copy in the vertex arena
    U32 mNumVerts = 0;
    U32 mIndex = 0;         // first index of the copy in the index arena
    U32 mNumIndices = 0;
    U32 mLastFrame = 0;
    U32 mTypeMask = 0;      // the held types this copy has (1 << LLVertexBuffer::AttributeType)
    bool mVerified = false; // a verify mode read it back already
    // FSPerfGeometryStore: where the entry's vertices and indices are. 0: the arena's own buffers (a copy).
    // Otherwise the id of the geometry store chunk (llrender/fsgeometrystore.h) the buffer lives in: the
    // entry is a view of the buffer's slice there, nothing was copied, and mVertex and mIndex are the slice's
    // first vertex and index in that chunk. Multi-draws can only take commands of one source at a time.
    U32 mSource = 0;
};

// A copy, on the GPU, of some attributes and the 16 bit indices of LLVertexBuffers: one GL buffer per
// attribute (laid out like the vertex buffer's own region of that attribute, so a vertex's attributes are at
// the same index in every one) and one index buffer. A vertex buffer is copied in with glCopyBufferSubData
// the first time a pass wants it, and again whenever its content serial (LLVertexBuffer::getFSContentSerial,
// bumped on every upload) changes; entries no pass used for a while are dropped. Keyed by buffer address,
// but only ever compared, never dereferenced: a buffer freed and another allocated at its address has a new
// content serial, so its entry is copied again.
class FSGDDArena
{
public:
    enum EFail
    {
        FAIL_NO_BUFFER = 0, // no GL buffer, no vertices or indices
        FAIL_INDEX32,       // 32 bit indices
        FAIL_MAPPED,        // mapped, an upload pending
        FAIL_ATTRIBUTES,    // lacks an attribute the arena holds
        FAIL_COPY_BUDGET,   // the per frame copy budget is used up
        FAIL_FULL,          // the arena is at its size limit
        FAIL_COUNT
    };
    static const char* failName(U32 reason);

    // types: the LLVertexBuffer::AttributeType values held. budget_setting: the S32 setting with the size
    // limit in MB; index_share: the part of it for indices is 1 / index_share until the arena holds enough
    // to split it as its copies do (limits). optional_mask: held types
    // (1 << type) a buffer may lack; they are copied when it has them (FSGDDArenaEntry::mTypeMask says which).
    // first_share: with FSAutoSizeResources and no peak remembered from an earlier session, the first
    // allocation is the usual first size divided by this (for arenas that usually hold little).
    FSGDDArena(const char* name, const std::vector<U32>& types, const char* budget_setting, S32 default_mb, U32 index_share,
               U32 optional_mask = 0, U32 first_share = 1);

    // The entry of vb, copied in now if needed and possible; nullptr (and why in reason) otherwise.
    FSGDDArenaEntry* find(LLVertexBuffer* vb, U32 frame, U32* reason = nullptr);
    // The entry of vb if it is there and current, without copying anything.
    FSGDDArenaEntry* peek(const LLVertexBuffer* vb);
    // FSPerfParallelGDDBuild: what find() would answer for vb when that answer is the entry the buffer remembers,
    // used as it is (nothing copied, dropped or looked up in the map); nullptr when find() would have to do more.
    // Changes nothing, so the GPU-driven builders' workers may call it at once while the main thread waits for
    // them and nothing else touches the arena or its buffers.
    const FSGDDArenaEntry* findRemembered(const LLVertexBuffer* vb) const;
    // Moves on whenever entries are dropped: an entry findRemembered gave is still there while it hasn't moved
    U32 epoch() const           { return mEpoch; }
    // FSPerfParallelGDDBuild, on the main thread: find() for a buffer findRemembered gave found for while the epoch
    // was epoch. While it still is, the entry is marked used as find() would mark it, without the lookup again;
    // otherwise (or for nullptr) this is find(). Called in the order find() would have been, it answers the same.
    FSGDDArenaEntry* findAgain(LLVertexBuffer* vb, const FSGDDArenaEntry* found, U32 epoch, U32 frame, U32* reason = nullptr);
    // For walking long draw lists: starts loading what find() will read for vb into the cache. Call
    // prefetchBuffer some draws ahead, then prefetchEntry for a nearer one (whose buffer is loaded by then).
    void prefetchBuffer(const LLVertexBuffer* vb) const { vb->fsPrefetchArenaFields(mSlot); }
    void prefetchEntry(const LLVertexBuffer* vb) const
    {
        if (const void* entry = vb->getFSArenaEntry(mSlot, mEpoch))
        {
            _mm_prefetch((const char*)entry, _MM_HINT_T0);
        }
    }
    // Both of the above for a walk over an array of draw info pointers (LLCullResult::drawinfo_iterator):
    // next is the one about to be handled, left how many remain from it. Draw infos, buffers and entries are
    // all over the heap, so each is started a few draws ahead, once the one it is read through is loaded.
    template <typename INFO>
    void prefetchAhead(INFO* const* next, ptrdiff_t left) const
    {
        if (left > 16 && next[16])
        {
            _mm_prefetch((const char*)next[16], _MM_HINT_T0);
        }
        if (left > 8 && next[8])
        {
            if (const LLVertexBuffer* vb = next[8]->mVertexBuffer.get())
            {
                prefetchBuffer(vb);
            }
        }
        if (left > 4 && next[4])
        {
            if (const LLVertexBuffer* vb = next[4]->mVertexBuffer.get())
            {
                prefetchEntry(vb);
            }
        }
    }
    void beginFrame(U32 frame);
    // Points the attribute locations of the held types (formats as LLVertexBuffer::setupVertexBuffer) at the
    // arena and binds the index buffer. Only the types in attrib_mask (LLVertexBuffer::MAP_*) are set up.
    // MAP_TEXTURE_INDEX reads the w of the held positions, as setupVertexBuffer does.
    // FSPerfGeometryStore: this binds the arena's own buffers (source 0), when it has any; useSource then
    // moves the same attributes to another source.
    void bindForDraw(U32 attrib_mask);
    // FSPerfGeometryStore: before each multi-draw, the source its commands read (FSGDDArenaEntry::mSource):
    // the arena's own buffers or a store chunk, bound with the mask of the last bindForDraw. Nothing is done
    // when that source is bound already. False when it can't be bound (a chunk gone, no buffers of its own):
    // the multi-draw must then be skipped.
    bool useSource(U32 source);
    // Reads back an entry and its source buffer and compares them. Stalls; verify modes only.
    bool verifyEntry(const LLVertexBuffer* vb, FSGDDArenaEntry& entry);
    void releaseGL();

    U32 vertexMB() const;
    U32 indexMB() const;
    // the video memory the arena's buffers hold, used or not; what the copies in it take
    U32 allocatedMB() const;
    U64 usedBytes() const;
    U32 entries() const         { return (U32)mEntries.size(); }
    U32 uploads() const         { return mUploads; }
    U32 fallbacks() const       { return mFallbacks; }
    void clearCounts();

    // FSVertexMemory: every arena's name, allocated and used MB, as one list; their totals in bytes (growing: the
    // buffers of growths still waiting for their check, held but not yet counted as vertex memory); and the copies
    // let go because their buffer was freed (FSGDDArenaReleaseFreed) since the last call, and their bytes
    static std::string memorySummary(U64& allocated, U64& used, U64& growing, U32& freed_copies, U64& freed_bytes);
    // FSPerfGeometryStore: each arena's lookups answered from the store and copies made, since the last call
    static std::string storeSummary();
    // FSPerfGeometryStore turned on or off: every arena drops its entries and buffers (releaseGL)
    static void releaseAll();

private:
    // FSPerfGeometryStore: the entry of vb, a buffer in the store: a view of its slice, never a copy
    FSGDDArenaEntry* findStore(LLVertexBuffer* vb, U32 frame);
    // Points the attributes of attrib_mask at chunk's buffers, or at the arena's own ones for nullptr, and binds
    // the matching index buffer
    void pointAttributes(const FSGeomChunk* chunk, U32 attrib_mask);
    void limits(U32 frame, U32& max_verts, U32& max_indices);
    bool allocate(U32 verts, U32 indices, U32 frame, U32& vertex_offset, U32& index_offset);
    void evict(U32 frame, U32 unused_frames);
    // A growth allocates the bigger buffers beside the old ones, which stay the ones drawn from until the
    // driver is known to have given the new ones storage (commitGrowth); one growth at a time
    bool startGrowth(bool verts, U32 want);
    GLuint allocBuffer(U32 new_bytes, bool& checked);
    bool resolveGrowth();           // true when no growth is waiting any more
    void commitGrowth();
    void dropGrowth();
    // FSPerfGDDArenaSmoothGrowth (fsgddarena.cpp): grows before the arena is full, at the start of a frame
    void growEarly(U32 frame);
    void setBufferBytes(U64& buffer_bytes, U64 bytes);
    void fail(U32 reason, U32* out);
    void noteFull(U32 frame);
    // FSAutoSizeResources (fsgddarena.cpp): the size of the first allocation, from the peak use remembered
    // from the last session; this session's peak, remembered for the next; and the shrink to fit while video
    // memory is tight
    void firstSize(U32& verts, U32& indices);
    void loadHistory();
    void notePeak(F64 now);
    void fitWhenTight(F64 now);
    // FSGDDArenaReleaseFreed (fsgddarena.cpp): lets go of the copies of buffers destroyed since the last frame
    void releaseFreed(U32 frame);
    // FSGDDArenaTrimAtCap (fsgddarena.cpp): the frames a copy may go undrawn before a growth drops it
    U32 staleEvictFrames() const;

    std::string mName;
    std::vector<U32> mTypes;
    std::vector<GLuint> mVBs;       // one per type
    // the size of each buffer, of the index buffer, and of all of them (counted as vertex memory)
    std::vector<U64> mVBBytes;
    U64 mIBBytes = 0;
    U64 mGLBytes = 0;
    F64 mLastShrink = -1.0e9;       // when it was last dropped to shrink (seconds, LLFrameTimer)
    U32 mRefillVerts = 0;           // after a drop, the size it grows back to in one step (allocate)
    U32 mRefillIndices = 0;
    // <FS:Trish> The most it used over the last few minutes (vertices, indices), as seen at the sweeps, and since when:
    // a drop to shrink goes by this, not by one sweep's use
    U32 mRecentPeakVerts = 0;
    U32 mRecentPeakIndices = 0;
    F64 mRecentPeakSince = -1.0e9;
    // </FS:Trish>
    F64 mGrowBlockedUntil = -1.0;   // after a growth the driver gave no storage: no growing before then (seconds)
    // The growth waiting for its check: the new vertex buffers (one per type) or index buffer, and the size
    // they are for (vertices or indices). Its checks count up the arena slot's counters (fsgddarena.cpp).
    std::vector<GLuint> mGrowBuffers;
    std::vector<U64> mGrowBytes;
    bool mGrowVerts = false;
    U32 mGrowWant = 0;
    U32 mGrowChecksAsked = 0;       // checks recorded for this arena's slot, ever
    U32 mGrowFailedBefore = 0;      // the slot's failed checks when the waiting growth started
    U32 mTypeMask = 0;              // the types a buffer must have
    U32 mStride = 0;                // sum of the types' sizes
    std::string mBudgetSetting;
    S32 mDefaultMB = 256;
    U32 mIndexShare = 4;
    // FSAutoSizeResources
    U32 mFirstShare = 1;            // the first size without history is divided by this
    bool mHistoryLoaded = false;
    U32 mHistoryVerts = 0;          // peak use of the last session (vertices, indices), 0 when none
    U32 mHistoryIndices = 0;
    U32 mPeakVerts = 0;             // this session's peak use, as seen at the sweeps
    U32 mPeakIndices = 0;
    U32 mSavedPeakVerts = 0;        // what was last written to FSGDDArenaPeaks
    U32 mSavedPeakIndices = 0;
    F64 mActiveSince = -1.0;        // first sweep that found it in use (seconds)
    U64 mStableRef = 0;             // use when mStableSince started (bytes)
    F64 mStableSince = 0.0;
    F64 mFitRefillUntil = -1.0;     // after a shrink to fit: until then the refill waits for room rather than giving up
    U32 mStaleEvictFrame = U32_MAX; // frame an allocation last dropped stale copies before growing, at most once per frame
    // FSGDDArenaReleaseFreed: how far this arena read the destroyed buffers' notes (LLVertexBuffer::fsTakeArenaDeaths);
    // the copies let go for them since memorySummary last read it, and their bytes
    U64 mDeadRead = ~0ull;          // past the end: the first read starts at what the notes still hold
    U32 mFreedCopies = 0;
    U64 mFreedBytes = 0;

    GLuint mIB = 0;
    FSGDDRangeAllocator mVerts;     // in vertices
    FSGDDRangeAllocator mIndices;   // in indices
    std::unordered_map<const LLVertexBuffer*, FSGDDArenaEntry> mEntries;
    // Ranges of entries dropped in the frame they were drawn (their buffer changed): vertex, vertices, index,
    // indices. Given back at the next frame: commands of this frame (FSRenderGPUOcclusionCulling's phase 2
    // replays) still read them.
    std::vector<U32> mHeld;
    std::vector<LLVertexBuffer::FSDeadBuffer> mDead; // FSGDDArenaReleaseFreed: scratch for releaseFreed
    U32 mFrame = 0;
    U32 mCopies = 0;                // this frame
    U32 mLastSweep = 0;
    U32 mFullFrame = U32_MAX;       // frame an allocation found the arena full
    U32 mEvictFrame = U32_MAX;      // frame an allocation last evicted, at most once per frame
    U32 mOldestUse = 0;             // no entry's mLastFrame is older (set by evict's walk; uses only make them newer)
    U32 mLimitsFrame = U32_MAX;     // frame mMaxVerts and mMaxIndices were read from the setting
    U32 mSlot = U32_MAX;            // this arena's slot in LLVertexBuffer's entry cache
    U32 mEpoch = 1;                 // moves on when entries are evicted or released (buffers' cached entries go stale)
    U32 mMaxVerts = 0;
    U32 mMaxIndices = 0;
    U32 mUploads = 0;               // since clearCounts
    U32 mFallbacks = 0;
    // FSPerfGeometryStore: the attributes and source the last bindForDraw / useSource set up (U32_MAX: none);
    // whether any entry was ever a store view; lookups answered from the store and copies made since storeSummary
    U32 mBoundMask = 0;
    U32 mBoundSource = U32_MAX;
    bool mStoreUsed = false;
    U32 mStoreHits = 0;
    U32 mStoreCopies = 0;
    U32 mFails[FAIL_COUNT] = {};
    // The arena-full warning (noteFull): full in a frame without a frame of room since, the last such frame,
    // the times it turned full since the last warning, and when that was (seconds)
    bool mInFull = false;
    U32 mLastFullFrame = 0;
    U32 mFullTimes = 0;
    F64 mFullWarnedAt = -1.0e9;
};

// FSVertexMemory, FSVBOPoolTightKeepSeconds: once a frame (LLViewerTexture::updateClass). While textures are being
// cut for video memory, trims the freed buffers the vertex buffer pool keeps for reuse; every 30 s logs what the
// vertex memory the texture budget counts is made of.
void fsVertexMemoryTick();

#endif // FS_GDDARENA_H
