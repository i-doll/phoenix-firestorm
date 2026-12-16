/**
 * @file fsviewertexturelistmembers.h
 * @brief The fork's LLViewerTextureList member declarations, a fragment of the class body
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
 * The Phoenix Firestorm Project, Inc., 1831 Oakwood Drive, Fairmont, Minnesota 56031-3225 USA
 * http://www.firestormviewer.org
 * $/LicenseInfo$
 */

// Not a normal header. llviewertexturelist.h includes it exactly once, inside class LLViewerTextureList,
// as the last thing before the class's closing brace, so the fork's members (defined in
// fsrender/textures/fsviewertexturelist.cpp) stay out of the Linden file. It has no include guard on
// purpose (no #ifndef, no #pragma once): it must not be included anywhere else, and the class it
// belongs to is defined only once.
//
// Each group keeps the access it had in llviewertexturelist.h, under an explicit label. Since the
// include is the last thing in the class, these labels can't change the access of any Linden
// declaration. Groups are in their original order, comments as they were.

public:
    // convertToUploadFile runs on worker threads (parallel material map encodes, the mesh
    // upload thread), where reading gSavedSettings races the main thread on the values' reference counts.
    // Its settings are copied here instead: once on the main thread at startup, then on every change.
    static void fsInitUploadEncodeSettings();

public:
    // FSTextureNewlyVisibleFirst: the textures of a drawable the main camera has just started to
    // see, updated first thing next frame instead of when the round-robin sweep comes round to them
    void fsNoteNewlyVisible(LLDrawable* drawablep);

public:
    // Textures waiting for the main thread: uploads and ready fetch results carried over
    size_t getMainThreadBacklog() const { return mCreateTextureList.size() + mReadyRequestBacklog.size(); }

private:
    // Hashed index of mUUIDMap for findImage: every geometry rebuild looks up the textures
    // of each face, and a lookup in an ordered map of tens of thousands chases cold pointers. The
    // ordered map stays for the sweeps that resume at a key. Kept in sync wherever mUUIDMap changes.
    struct FSTextureKeyHash
    {
        size_t operator()(const LLTextureKey& key) const
        {
            return std::hash<LLUUID>()(key.textureId) ^ ((size_t)key.textureType * 0x9E3779B97F4A7C15ULL);
        }
    };
    struct FSTextureKeyEqual
    {
        bool operator()(const LLTextureKey& a, const LLTextureKey& b) const
        {
            return a.textureId == b.textureId && a.textureType == b.textureType;
        }
    };
    std::unordered_map<LLTextureKey, LLViewerFetchedTexture*, FSTextureKeyHash, FSTextureKeyEqual> mFSUUIDIndex;
    // Round-robin position of the urgent lane's scan for visible textures
    LLTextureKey mLastUrgentUpdateKey;
    // FSTextureVisibleFirstMax: textures last seen on screen, re-evaluated every frame ahead of
    // the round-robin (the urgent lane walks this instead of scanning the map for visible ones)
    std::vector<LLPointer<LLViewerFetchedTexture> > mFSVisibleFirstList;
    size_t mFSVisibleFirstIndex = 0;
    // FSTextureNewlyVisibleFirst: textures of drawables that just came into view (fsNoteNewlyVisible)
    std::vector<LLPointer<LLViewerFetchedTexture> > mFSFreshVisible;
    // The fetch priority refresh lane walks the fetching set instead of the whole map,
    // and the urgent-lane set is reused instead of allocated every frame
    //LLTextureKey mLastFetchRefreshKey; // round-robin position of the fetch priority refresh
    std::set<LLViewerFetchedTexture*> mFetchingTextures;
    LLViewerFetchedTexture* mLastFetchRefreshTex = nullptr; // round-robin position of the fetch priority refresh (compared, never dereferenced)
    std::unordered_set<LLViewerFetchedTexture*> mUrgentUpdates;
    static bool sTrackFetching; // false after shutdown(), when textures may outlive the list
public:
    void onTextureFetchingChanged(LLViewerFetchedTexture* imagep, bool fetching);
private:
    // Ready-request lane (updateImagesFetchTextures)
    // Ready requests left over from the last frame: carried for time, or seen before the fetcher
    // had published the result (the notification can land just ahead of it).
    std::vector<LLUUID> mReadyRequestBacklog;
    std::vector<LLUUID> mReadyRequestRecheck;

private:
    // Parts of the Linden functions, in fsviewertexturelist.cpp
    void fsShutdownLists(); // shutdown()
    void fsLogPipelineDiagnostics(F32 max_time); // updateImages(): TextureFetchPipelineDiagnostics
    void fsNoteVisibleFirst(LLViewerFetchedTexture* imagep, bool on_screen); // updateImageDecodePriority(): FSTextureVisibleFirstMax
    // updateImagesCreateTextures(): FSPerfTextureUploadPBO / FSPerfTextureUploadBudgetMB around the creation loop,
    // the downscale queue's filter and FSTextureDownscalesPerFrame
    void fsPrepareCreateTextures(S64& fs_budget_bytes, bool& fs_track_uploads);
    void fsFinishCreateTextures(bool fs_track_uploads, S64 fs_upload_bytes, LLTimer& create_timer, S64 fs_budget_bytes);
    void fsDownscaleCounts(S32& min_count, S32& fs_left);
    // updateImagesFetchTextures(): the lanes ahead of the sweep, FSPerfTextureSweepSeconds and
    // FSPerfParallelTexturePriority
    void fsServiceReadyRequests(LLTimer& timer, F32 max_time);
    F32 fsUpdateUrgentLanes(LLTimer& timer, F32 max_time);
    void fsLimitSweepCount(U32& update_count, const S32 MIN_UPDATE_COUNT);
    void fsUpdateSweptPriority(const LLPointer<LLViewerFetchedTexture>& imagep, const FSTexturePriorityFaces* fs_pre);
