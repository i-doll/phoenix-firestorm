/**
 * @file fsvertexbuffermembers.h
 * @brief The fork's LLVertexBuffer members, kept out of llvertexbuffer.h. That header includes this file once, as the last
 * thing in the LLVertexBuffer class body, just before its closing brace. No include guard: it is only ever
 * included there, inside the class, so it must not be included anywhere else.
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

// Included inside class LLVertexBuffer (llvertexbuffer.h), once, at the end of the class body: no include guard.

public:
    // Parallel geometry (FSPerfParallelGeometry, newview/fsparallelgeometry.cpp).
    // mapVertexBuffer/mapIndexBuffer touch the per-buffer region lists and the global mapped
    // buffer list, which only the main thread may do. A worker filling vertex data installs a
    // recorder for its thread: the map calls then only return the pointer and log the call,
    // and the main thread replays the log (fsReplayMap) before anything is flushed.
    struct FSMapRecord
    {
        LLVertexBuffer* mBuffer;
        S32 mType;      // AttributeType, or -1 for the index buffer
        U32 mIndex;
        S32 mCount;
    };
    struct FSMapRecorder
    {
        static constexpr U32 MAX_RECORDS = 16;
        FSMapRecord mRecords[MAX_RECORDS];
        U32 mCount = 0;
        bool mOverflow = false;
    };
    // main thread: true while any thread may have a recorder installed
    static void fsSetMapRecordingActive(bool active);
    // install (or with nullptr remove) the recorder for the calling thread
    static void fsSetThreadMapRecorder(FSMapRecorder* recorder);
    // main thread: perform a recorded map call for real
    static void fsReplayMap(const FSMapRecord& record);

    // FSPerfVertexArrayObjects: a buffer drawn more than once keeps vertex array
    // objects of its own, one per shader attribute mask (up to FS_VAOS_PER_BUFFER), holding its
    // attribute layout, enabled arrays and index buffer. setBuffer() then binds one object
    // instead of binding both buffers and setting every attribute pointer again; buffers drawn
    // in only one frame (immediate mode batches, often drawn several times within it) keep the
    // old path, or objects were made and thrown away every frame. Everything else, including code that
    // sets attributes itself, works on the global object LLRender::init creates: it calls
    // fsUseDefaultVAO() first, and so do unbind(), setupClientArrays() and every path that binds
    // an index buffer for an upload. Main thread only.
    static void fsSetVAOEnabled(bool enabled);
    // LLRender::init: the global object, bound; a new context invalidates every buffer's objects
    static void fsSetDefaultVAO(U32 vao);
    // binds the global object if a buffer's own is bound
    static void fsUseDefaultVAO()
    {
        if (sFSBoundVAO != sFSDefaultVAO)
        {
            fsBindDefaultVAO();
        }
    }
    // the global object's name, to bind it again after drawing with a vertex array object of one's own
    // (call fsUseDefaultVAO() before binding that, so the trackers agree)
    static U32 fsDefaultVAO() { return sFSDefaultVAO; }
    // a buffer name is about to be deleted: the binding trackers must not take it for bound
    static void fsForgetDeletedBuffer(U32 name);

    // Changes whenever vertex data is written (the GPU-driven draws' arena copies);
    // it is drawn from one counter for all buffers, so a new buffer at a freed buffer's address
    // never repeats the old value.
    U32 getFSContentSerial() const          { return mFSContentSerial; }
    // Single pass sun shadow cascades (FSPerfShadowSinglePass): while non-zero, drawRange()
    // draws this many instances, one per cascade the batch goes to. Zero everywhere else.
    static U32 sFSInstanceCount;
    // FSRenderSkinOnce (newview/fsskinonce.cpp): drawRange() calls the hook before each draw made with
    // an object skinning program. The hook may point the position, normal and tangent attributes at vertices
    // skinned earlier in the frame (fsBindPreskinned: one region of capacity vertices of 16 bytes each per
    // attribute in gl_buffer, the draw's vertex i at first + i) or put them back (fsEndPreskinned). Only ever
    // done in the global vertex array object, never in a buffer's own one; any setupVertexBuffer(), program
    // bind or layout invalidation puts the buffer's own attributes back. Null: nothing changes.
    typedef void (*fs_skin_once_hook_t)(const LLVertexBuffer* vb, U32 start, U32 end);
    static fs_skin_once_hook_t sFSSkinOnceHook;
    // Asked by setBuffer() (FSPerfVertexArrayObjects): the draws of this buffer with the bound program will read
    // its skinned copy, so it is set up in the global object they use instead of in its own one
    typedef bool (*fs_skin_once_serves_t)(const LLVertexBuffer* vb);
    static fs_skin_once_serves_t sFSSkinOnceServes;
    bool fsBindPreskinned(U32 gl_buffer, U32 first, U32 capacity) const; // true: pointers changed
    void fsEndPreskinned() const;
    // GPU-driven draws (FSPerfGPUDrivenDraws, newview/fsgpudrivendraws.cpp) copy the positions and
    // indices of this buffer into shared arenas on the GPU.
    U32 getFSGLBuffer() const               { return mGLBuffer; }
    U32 getFSGLIndices() const              { return mGLIndices; }
    // The GPU-driven arenas (newview/fsgddarena.cpp) remember this buffer's entry here, so
    // a lookup is a pointer read instead of a hash map search. The arena's epoch moves on whenever it
    // drops entries, which makes every remembered one stale.
    // the shadow, PBR, legacy (FSPerfGPUDrivenLegacy), material (FSPerfGPUDrivenMaterials), their three rigged ones
    // (FSPerfGPUDrivenRigged), alpha tested shadow (FSPerfGPUDrivenShadowAlpha) and alpha and rigged alpha
    // (FSPerfGPUDrivenAlpha) arenas: one slot each (FSGDDArena asserts it)
    static constexpr U32 FS_ARENA_SLOTS = 10;
    void* getFSArenaEntry(U32 slot, U32 epoch) const
    {
        return slot < FS_ARENA_SLOTS && mFSArenaEpoch[slot] == epoch ? mFSArenaEntry[slot] : nullptr;
    }
    void setFSArenaEntry(U32 slot, void* entry, U32 epoch) const
    {
        if (slot < FS_ARENA_SLOTS)
        {
            mFSArenaEntry[slot] = entry;
            mFSArenaEpoch[slot] = epoch;
        }
    }
    U32 getFSIndicesType() const            { return mIndicesType; }
    bool isFSMapped() const                 { return mMapped; }
    // FSPerfGeometryStore (fsgeometrystore.h). A buffer in the store has no GL buffers of its own: its
    // vertices and indices are a slice of a store chunk, one GL buffer per attribute and one for the indices,
    // shared with the other buffers of its format. getFSGLBuffer() is then the chunk's position buffer and
    // getFSGLIndices() its index buffer, and getOffset() is only where an attribute is in the CPU copy: code that
    // reads the GPU copy itself asks fsAttributeLocation and fsIndexLocation, which are right for both kinds.
    bool fsInStore() const                  { return mFSStore.mChunk != nullptr; }
    const FSGeomSlice& fsStoreSlice() const { return mFSStore; }
    // The GL buffer holding type's data and the byte offset of vertex 0's value in it
    void fsAttributeLocation(AttributeType type, U32& gl_buffer, U32& offset) const;
    // The GL buffer holding the indices and the byte offset of index 0 in it
    void fsIndexLocation(U32& gl_buffer, U32& offset) const
    {
        gl_buffer = mGLIndices;
        offset = mFSIndexByteBase;
    }
    // Once a frame, main thread (llappviewer.cpp): the settings, then the store's fences and retired slices
    static void fsStoreFrame(bool enabled, U32 chunk_mb, bool verify);
    // Starts loading the fields an arena lookup reads (spread over a few cache lines) into the
    // cache, a few draws ahead of the lookup, so walking a long draw list doesn't wait on each buffer
    void fsPrefetchArenaFields(U32 slot) const
    {
        _mm_prefetch((const char*)&mGLBuffer, _MM_HINT_T0);
        _mm_prefetch((const char*)&mTypeMask, _MM_HINT_T0);
        _mm_prefetch((const char*)&mFSArenaEntry[slot < FS_ARENA_SLOTS ? slot : 0], _MM_HINT_T0);
        _mm_prefetch((const char*)&mFSArenaEpoch[slot < FS_ARENA_SLOTS ? slot : 0], _MM_HINT_T0);
        _mm_prefetch((const char*)&mMapped, _MM_HINT_T0);
    }

protected:
    // FSPerfGeometryStore: the slice (no chunk: a stock buffer), and the byte offset of index 0 in the
    // index buffer the draws add (the slice's first index; 0 for a stock buffer)
    FSGeomSlice mFSStore;
    U32     mFSIndexByteBase = 0;
    S32     fsStoreAllocate(U32 nverts, U32 nindices);  // 1 done, 0 failed, -1 not for the store: the stock path
    void    fsStoreFree();
    void    fsStoreEvict(U32 reason);   // back to the pool with its contents (FSGeometryStore::EStock reason)
    void    fsStoreFlush(U32 target, U32 start, U32 end, const void* data, U8* dst);
    void    fsSetupStoreAttributes(U32 data_mask);
    void    fsStoreCheckDraw(U32 start, U32 end, U32 count, U32 indices_offset, bool elements) const;
    bool    fsAllocateBufferStore(U32 nverts, U32 nindices, bool& result); // allocateBuffer(): true when handled, result says how
    bool    fsFlushVBO(GLenum target, U32 start, U32 end, void* data, U8* dst); // flush_vbo(): true when nothing below applies
    bool    fsDrawRange(U32 mode, U32 start, U32 end, U32 count, U32 indices_offset) const; // drawRange(): true when drawn here

    mutable void* mFSArenaEntry[FS_ARENA_SLOTS] = {};   // see getFSArenaEntry()
    mutable U32   mFSArenaEpoch[FS_ARENA_SLOTS] = {}; // see getFSArenaEntry()

    // FSPerfVertexArrayObjects
    // six, replaced least recently used first: a buffer drawn with more attribute masks than it
    // has objects would build one on every draw
    static constexpr U32 FS_VAOS_PER_BUFFER = 6;
    struct FSVAO
    {
        U32 mMask = 0;
        U32 mVAO = 0;
        U32 mLastUse = 0;   // sFSVAOClock when last bound
    };
    FSVAO   mFSVAO[FS_VAOS_PER_BUFFER];
    U32     mFSVAOGeneration = 0;   // the context's generation the objects belong to
    U8      mFSUses = 0;            // frames the buffer was drawn in, counted to 2
    U32     mFSLastUseFrame = 0;    // sFSFrame of the last counted one
    void    fsReleaseVAOs();
    void    fsNoteArenaDeath(); // FSGDDArenaReleaseFreed, from the destructor
    static void fsBindDefaultVAO();
    static void fsDeleteDeadVAOs();     // setBuffer(): the objects of buffers destroyed off the main thread
    void    fsBindForUpload(GLenum target); // flush_vbo() without DSA: never upload into a buffer's own object
    bool    fsSetBufferVAO(U32 data_mask); // setBuffer(): true when the buffer's own object is bound
    static bool sFSVAOEnabled;
    static U32  sFSDefaultVAO;
    static U32  sFSBoundVAO;
    static U32  sFSDefaultIndices;  // the global object's index buffer while another is bound
    static U32  sFSVAOGenerationNow;
    static U32  sFSFrame;           // advanced by fsSetVAOEnabled, once a frame
    static U32  sFSVAOClock;        // advanced by every bind of a buffer's own object
    // FSRenderSkinOnce: the layout (mAttributeLayoutID, 0: none) whose position, normal and tangent
    // pointers in the global object read pre-skinned vertices, and from where (fsBindPreskinned)
    static U64  sFSPreskinLayout;
    static U32  sFSPreskinBuffer;
    static U32  sFSPreskinFirst;
    static U32  sFSPreskinCapacity;

private:
    U8* fsRecordMap(S32 type, U32 index, S32 count); // see FSMapRecorder

public:
    // Vertex memory held outside the pool (the GPU-driven draw arenas, fsgddarena.cpp):
    // counted in getBytesAllocated, so the texture budget sees it
    static void fsAddExternalBytes(S64 delta);
    // The vertex memory breakdown (FSVertexMemory, newview/fsgddarena.cpp): the bytes added above; the
    // pool's buffers as asked for, as held (rounded up to the pool's sizes) and freed ones kept for reuse
    static U64 fsGetExternalBytes();
    static void fsGetPoolStats(U64& asked, U64& held, U64& cached);
    // FSVBOPoolTightKeepSeconds: frees the freed buffers the pool kept for longer than keep_seconds (main thread)
    static U32 fsTrimPool(F32 keep_seconds, U64& freed_bytes);
    // FSGDDArenaReleaseFreed: a buffer that had an arena copy notes its address and content serial as it is
    // destroyed, and each arena reads the notes since its last read (read: its position) at its next frame
    struct FSDeadBuffer
    {
        const LLVertexBuffer* mBuffer;  // only compared, never followed
        U32 mSerial;
    };
    static void fsSetArenaDeathNotices(bool on);
    static void fsTakeArenaDeaths(U64& read, std::vector<FSDeadBuffer>& out);
