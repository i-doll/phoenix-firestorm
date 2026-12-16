/**
 * @file fsimageglmembers.h
 * @brief The fork's LLImageGL members, kept out of llimagegl.h. That header includes this file once, as the last
 * thing in the LLImageGL class body, just before its closing brace. No include guard: it is only ever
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

// Included inside class LLImageGL (llimagegl.h), once, at the end of the class body: no include guard.

public:
    // Bindless textures (FSPerfGPUDrivenPBRBindless, newview/fsgpudrivenpbr.cpp). Once a texture has
    // had a bindless handle it is immutable for good (drivers don't make it mutable again when the handle goes):
    // no glTexImage, no glTexParameter. Such a texture is "locked" from the moment its handle is asked for, and
    // before LLImageGL or LLTexUnit would change it, the image moves to a fresh GL texture instead (copying its
    // levels when the change keeps them), and the locked one goes to the delete queue, which drops its handles
    // about a frame later; they and then the texture are released once the GPU has finished the frames that
    // may sample them (FSGLRetire). A texture that moved gets no handle for a while (see getFSNoBindless).
    // sFSTextureUnlock is called with a GL name when it leaves the delete queue, to retire its handles.
    typedef void (*fs_texture_unlock_t)(U32 tex_name);
    static fs_texture_unlock_t sFSTextureUnlock;
    static void fsUnlockTexture(U32 tex_name)   { if (sFSTextureUnlock && tex_name) sFSTextureUnlock(tex_name); }
    bool getFSHasMipMaps() const                { return mHasMipMaps; }
    bool getFSTexOptionsDirty() const           { return mTexOptionsDirty; }
    // Main thread. The bindless code locks a texture before it asks for its handle.
    static void fsLockTexture(U32 tex_name, LLImageGL* owner);
    static bool fsIsTextureLocked(U32 tex_name);
    // Main thread. For a texture locked for a handle that never came (the driver gave none, or the request was
    // dropped): it has no handle, so it can change in place again instead of moving at its next change.
    static void fsReleaseLock(U32 tex_name);
    // Before changing this image's texture in place: if it is locked, move to a fresh texture (a copy of the
    // current levels when copy_contents), bound on unit 0 and then on bind_unit. True when it moved.
    bool fsMakeWritable(bool copy_contents, S32 bind_unit = 0);
    // Main thread, FSVRAMPagingRecovery (newview/fsvrampaging.cpp): moves this texture to fresh storage with its levels
    // copied on the GPU (no decode, no CPU copy), locked or not, so it is allocated where the OS has room now: back
    // in video memory after the OS paged it out to system memory. Only what fsMakeWritable can copy (a GPU-compressed
    // texture, or an uncompressed 2D one). False when it didn't move.
    bool fsRelocate();

private:
    bool fsMoveStorage(bool copy_contents, S32 bind_unit, bool for_lock); // fsMakeWritable's and fsRelocate's move

public:
    // Whether a change in place could go ahead now without waiting for the render thread: false when this
    // texture is locked and no fresh texture is ready for it to move to (one is requested; try a frame later)
    bool fsCanMoveNow() const;
    // Whether fsCommitPreparedUpload() could make its new texture now without waiting for the render
    // thread: false when the stream's pool of texture objects is empty (a refill is requested; try a frame later)
    bool fsCanCommitNow() const;
    // FSRenderThread: texture creation without the texture thread's GL context. On the texture thread,
    // fsPrepareUpload() does the CPU side of createGLTexture() (size, format, alpha analysis, pick mask) and
    // stages the pixels in the upload ring; false when this texture can't go that way (the caller then does
    // the usual createGLTexture()). On the main thread, fsCommitPreparedUpload() records the GL side, which
    // the render thread runs: the only context that touches the driver. False when nothing usable was
    // prepared (the caller then does the usual createGLTexture() there).
    // What was prepared lives in the caller's FSPreparedUpload, one per texture thread job, never in the image:
    // a later job for the same texture can run on the texture thread while the main thread commits an earlier
    // one, and with a shared copy it overwrote the staged pixels' offset and size mid-commit (the texture then
    // got bytes from somewhere else in the ring: pieces of other textures).
    struct FSPreparedUpload
    {
        FSTextureUpload::Staged mStaged;        // the pixels waiting in the upload ring
        S32 mDiscard = -1;                      // and the discard level they are for
        // The pick mask for them, made on the texture thread and put in place on the main thread at the
        // commit: the main thread may be picking with the current one meanwhile
        enum EPick : U8 { PICK_KEEP, PICK_FREE, PICK_SET };
        EPick mPick = PICK_KEEP;
        std::vector<U8> mPickMask;
        U16 mPickMaskWidth = 0;
        U16 mPickMaskHeight = 0;
        FSPreparedUpload() = default;
        FSPreparedUpload(const FSPreparedUpload&) = delete;
        FSPreparedUpload& operator=(const FSPreparedUpload&) = delete;
        ~FSPreparedUpload()                     { FSTextureUpload::release(mStaged); } // never committed: free its ring space
    };
    bool fsPrepareUpload(S32 discard_level, const LLImageRaw* imageraw, S32 category, FSPreparedUpload& out);
    bool fsCommitPreparedUpload(FSPreparedUpload& prepared);
    static void fsDropPreparedUpload(FSPreparedUpload& prepared);
    void fsBuildPickMask(S32 width, S32 height, const U8* data_in, FSPreparedUpload& out) const; // as updatePickMask, into out
    // As fsMakeWritable for the image that owns tex_name (parameter changes through LLTexUnit only know the name),
    // before setting address_mode or filter_option (-1 for the one not set). A locked texture that already has
    // that value doesn't move: true then, and the caller skips setting it (the locked texture can't take it).
    static bool fsMakeNameWritable(U32 tex_name, S32 bind_unit, S32 address_mode, S32 filter_option, bool has_mips);
    // A texture that moved with its levels copied (a partial update) gets no handle for a while, longer each time
    // it moves again (one that keeps changing is copied rarely), and again right away once it gets a fresh
    // texture the usual way or is respecified whole (a move without a copy costs nothing to repeat)
    bool getFSNoBindless() const                { return sLastFrameTime < mFSNoBindlessUntil; }
    bool fsIsCompressed()                       { return isCompressed(); }
    F32 mFSNoBindlessUntil = 0.f;               // sLastFrameTime until which it gets no handle
    U8 mFSMoves = 0;                            // times it moved off a locked texture
    // Texture thread uploads (createGLTexture off the main thread) between their change of size and discard level
    // and the main thread's syncTexName: mTexName is still the old texture then, so fsRelocate leaves it alone
    std::atomic<U16> mFSThreadUploads{ 0 };
    // FSRenderTextureCompress (newview/fsrender/textures/fstexturecompress.cpp): after a texture gets new
    // pixels it may be encoded on the GPU into a BC texture of its own, which then replaces its GL texture. The image's
    // formats stay the uncompressed ones, so every upload and respecification works as before (and makes it
    // uncompressed again); only the GL texture differs. Roles: what the viewer uses the texture as (colour: diffuse,
    // base colour, emissive; data: normal, specular, metallic-roughness), set where materials and faces take it.
    // NORMAL: a PBR (GLTF) tangent space normal map, BC5 can hold (legacy normal maps keep a value in their alpha:
    // DATA, like specular maps). ORM: a PBR occlusion-roughness-metallic map, linear data BC1 can hold (no alpha).
    enum : U8 { FS_ROLE_COLOR = 1, FS_ROLE_DATA = 2, FS_ROLE_NORMAL = 4, FS_ROLE_ORM = 8 };
    U8 mFSRoles = 0;
    U8 mFSCompressedRole = 0;                   // the role its BC texture was encoded for (with mFSCompressedFormat)
    U32 mFSCompressedFormat = 0;                // the BC format of its GL texture now; 0: mFormatInternal
    S32 mFSCompressedLevels = 0;                // and its level count (levels below 4x4 left out)
    typedef void (*fs_new_texture_t)(LLImageGL* image);
    static fs_new_texture_t sFSNewTexture;      // main thread: called whenever the GL texture got new pixels
    void fsNoteNewTexture()                     { mFSCompressedFormat = 0; mFSCompressedLevels = 0; if (sFSNewTexture) sFSNewTexture(this); }
    // A face or material takes it as role: a data role on a texture compressed as colour decompresses it
    void fsAddRole(U8 role)
    {
        mFSRoles |= role;
        // compressed for one use and now taken for another too (a BC5 normal map also as colour, a BC1 colour
        // texture also as a normal map or a metallic-roughness map): back to the uncompressed texture
        if (mFSCompressedFormat && mFSRoles != mFSCompressedRole)
        {
            fsDecompress();
        }
    }
    // Main thread: fresh holds this image's current levels encoded in bc_format (levels of them, bound nowhere);
    // it becomes the image's texture and the old one goes to the delete queue
    void fsAdoptCompressed(U32 fresh, U32 bc_format, S32 levels);
    // Main thread: back to an uncompressed texture of mFormatInternal, decoded on the GPU (each level read through a
    // pixel buffer into the fresh texture). For a texture compressed as colour that turned out to be read as data too.
    void fsDecompress();
    // A readback of a BC5 normal map decodes blue as 0: z rebuilt from x and y, as the source had it
    void fsRestoreNormalZ(LLImageRaw* imageraw) const;
    LLGLint fsFormatInternal() const            { return mFormatInternal; }
    bool fsAllowCompression() const             { return mAllowCompression; }

    // readBackRaw (uncompressed) without the main thread waiting for the render thread: with
    // FSRenderThread on, the level is copied into a pixel pack buffer in stream order and read by the render
    // thread once a fence says the GPU is done. FS_READBACK_PENDING: ask again later, imageraw is untouched.
    // Without the render thread (or for formats it doesn't handle) this is readBackRaw. Main thread.
    enum EFSReadback { FS_READBACK_FAILED = 0, FS_READBACK_DONE, FS_READBACK_PENDING };
    EFSReadback fsReadBackRawAsync(S32 discard_level, LLImageRaw* imageraw);
    // a readback was asked for and its result not taken yet
    bool fsHasReadback() const { return (bool)mFSReadback; }

private:
    // Alpha analysis/pick mask precomputed by the decoder for the image being uploaded,
    // only set for the duration of createGLTexture(LLImageRaw*)
    const LLImageBase::AlphaInfo* mUploadAlphaInfo = nullptr;
    const LLImageBase::AlphaInfo* getUploadAlphaInfo(const void* data_in, S32 w, S32 h) const;

    // fsReadBackRawAsync: the request in flight or not taken yet, and the last one that failed
    std::shared_ptr<FSImageReadback> mFSReadback;
    U32 mFSReadbackFailedName = 0;
    S32 mFSReadbackFailedDiscard = -1;
