/**
 * @file fsfetchedtexturemembers.h
 * @brief The fork's LLViewerFetchedTexture member declarations, a fragment of the class body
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

// Not a normal header. llviewertexture.h includes it exactly once, inside class LLViewerFetchedTexture, as the
// last thing before the class's closing brace, so the fork's members (defined in fsrender/textures/**)
// stay out of the Linden file. It has no include guard on purpose (no #ifndef, no #pragma once): it
// must not be included anywhere else, and the class it belongs to is defined only once.
//
// Each group keeps the access it had in llviewertexture.h, under an explicit label. Since the include
// is the last thing in the class, these labels can't change the access of any Linden declaration.
// Groups are in their original order, comments as they were.

public:
    bool fsCreateNotNeeded(); // as LLViewerTextureList::updateImagesCreateTextures skips loads
    // Uploads handed to the texture thread and loads skipped there, main thread, for the
    // "Texture uploads" log line (taken and reset by LLViewerTextureList)
    static S64 sFSThreadUploadBytes;
    static U32 sFSThreadUploads;
    static U32 sFSThreadSkipped;
    // Texture thread uploads whose main thread half waits for a texture object the stream can hand out
    // without a synchronous call. Main thread, once a frame; force runs them all (shutdown).
    static void fsRunDeferredCommits(bool force);
    // Scene demand measured from faces, see the members above
    void updateSceneTextureStats(F32 virtual_size);
    // A visible nametag portrait needs the original texture, even
    // when the shared texture was previously loaded for a smaller use.
    void fsRequestNameTagFullResolution();
    bool fsNameTagNeedsFullResolution() const;
    // idle callback: takes the readbacks that landed
    static void fsPollReadbacks(void*);
    static void fsClearReadbacks(); // shutdown: the textures still waiting are let go while GL and the texture list exist
    void        setIsFetching(bool fetching); // keeps gTextureList's fetching set current
    // FSTextureReleaseFaceless: queued to shrink because it has been on no face for a while,
    // not for memory pressure, so the queue keeps it when the pressure ends
    mutable bool mFSFacelessRelease = false;
    bool fsFacelessReleaseDue();
    F32 mFSDownscaleTime = -1000.f; // sCurrentTime when it was last queued to shrink (sFSHoldSharpening)
    // FSTextureVisibleFirstMax: on screen at the last priority update, and listed for the visible-first pass
    bool mFSOnScreen = false;
    bool mFSInVisibleFirstList = false;
    bool mFSFreshQueued = false; // FSTextureNewlyVisibleFirst: queued for the next frame's update

private:
    F64 mFSNameTagFullResolutionUntil = 0.0; // short lease renewed by visible nametags
    // FSPerfDiskThread: the fast cache read runs on the disk thread; mInFastCacheList stays
    // set until its result is applied, so nothing fetches meanwhile
    bool  mFSFastCachePending = false;
    void  fsApplyFastCacheRaw(LLPointer<LLImageRaw> raw, S32 discard, F32 read_seconds);

protected:
    // The desired discard last sent with a request, so a lower demand reaches the worker
    S32 mLastRequestedDesiredDiscard = -1;
    FSTextureFetchRetry mFSFetchRetry; // Vulkanstorm 95c781b500: fetches in a row that finished without data, and when to ask again
    // Back-off for map tiles whose HTTP fetch keeps failing (e.g. no DNS)
    F64 mMapTileRetryTime = 0.0;    // Frame time before which no new request is made
    F32 mMapTileRetryDelay = 0.f;   // Current back-off in seconds, 0 after a successful fetch
    F32 mFSSentPriority = -1.f;         // the priority the fetcher has for the request, -1 when unknown

private:
    // render-architecture: steps of loadFromFastCache, scheduleCreateTexture, processTextureStats,
    // processFetchResults, updateFetch and readbackRawImage, moved out of llviewertexture.cpp
    // (fsrender/textures/fsviewertexture.cpp)
    bool fsLoadFromFastCacheOnDiskThread(); // FSPerfDiskThread: true when the read went to the disk thread
    void fsNoteThreadUpload(const std::shared_ptr<LL::WorkQueue>& mainq); // FSPerfTextureThreadUploadRate and the upload counters
    bool fsProcessNameTagTextureStats(); // true when a nametag portrait settled it
    void fsOnTransientFetchFailure();
    void fsDecideFetchGiveUp(bool& fs_give_up); // Vulkanstorm 95c781b500, 507dfde3de
    void fsUpdateRequestPriority(F32 decode_priority);
    void fsApplyDiscardLevelOverride(S32& desired_discard); // TextureDiscardLevel
    void fsQueueReadback();
