/**
 * @file fsviewertexturemembers.h
 * @brief The fork's LLViewerTexture member declarations, a fragment of the class body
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

// Not a normal header. llviewertexture.h includes it exactly once, inside class LLViewerTexture, as the
// last thing before the class's closing brace, so the fork's members (defined in fsrender/textures/**)
// stay out of the Linden file. It has no include guard on purpose (no #ifndef, no #pragma once): it
// must not be included anywhere else, and the class it belongs to is defined only once.
//
// Each group keeps the access it had in llviewertexture.h, under an explicit label. Since the include
// is the last thing in the class, these labels can't change the access of any Linden declaration.
// Groups are in their original order, comments as they were.

public:
    // FSPerfGPUDrivenLegacy: this texture's bindless handle in the pass being built (valid while
    // mFSGDDPass is that pass's number), so a texture in many batches is looked up once per pass
    mutable U32 mFSGDDPass = 0;
    mutable U64 mFSGDDHandle = 0;
    // FSPerfGPUDrivenPBRBindless: the handle the last lookup this frame found, for the GL name and sampler
    // state it was for, valid while the handle table's epoch is unchanged (fsgpudrivenpbr.cpp texture_handle)
    mutable U32 mFSGDDCacheFrame = 0;
    mutable U32 mFSGDDCacheEpoch = 0;
    mutable U32 mFSGDDCacheName = 0;
    mutable U32 mFSGDDCacheState[4] = {};
    mutable U64 mFSGDDCacheHandle = 0;
    // FSTextureReleaseFaceless: sCurrentTime since it has been on no face, -1 while on one
    F32 mFSFacelessSince = -1.f;

protected:
    // Scene demand with a 2 s peak hold (LLViewerFetchedTexture::updateSceneTextureStats)
    // Explicit demand (UI, projectors, etc.) is separate from measured faces.
    mutable F32 mAdditionalVirtualSize = 0.f;
    mutable F32 mAdditionalStatsTime = 0.f;
    F32 mSceneVirtualSize = 0.f;
    F32 mSceneStatsTime = 0.f;
    bool mHadSceneFaces = false;

public:
    // A texture a whole level or more finer than wanted is shrunk at once, as the Second
    // Life viewer does (so memory tracks the scene and the bias has less to do), keeping one drawn in
    // the last few seconds only while the bias is under 2. One finer than wanted is shrunk only under
    // real memory pressure: a bias just above 1 used to downscale every texture that left the screen,
    // which then came back full size and was uploaded again, continuously.
    static bool fsUnderDownscalePressure();
    static bool fsMayDownscale(const LLImageGL* gl);
    static bool fsShouldDownscale(S32 current_discard, S32 desired_discard, const LLImageGL* gl);
    // Memory is short now (soft zone, over target, low system memory or backgrounded), as
    // opposed to the bias only being held up after it was
    static bool sFSVRAMTight;
    // The bias is at its cap (FSTextureMaxDiscardBias): textures take any memory that frees up, so the
    // GPU driven draw arenas keep theirs (FSGDDArena::beginFrame)
    static bool sFSBiasAtCap;
    // While the GPU pages: a texture shrunk for memory doesn't sharpen again for a while
    // (LLViewerFetchedTexture::updateFetch), or it was shrunk and loaded back over and over
    static bool sFSHoldSharpening;
    static S32 sSnapshotDiscardBoost; // Discard levels sharper than the screen needs, while a larger snapshot waits for textures
    // The other inputs of that calculation, kept for the pipeline diagnostics log
    static F32 sVRAMUsedMegabytes;
    static F32 sVRAMTargetMegabytes;
    static bool sSystemMemoryLow;
    static S32 sVRAMLiveFreeMegabytes; // free on the GPU as the driver reports it, -1 when unused
    // FSTextureUseDXGIVRAM: where the live figure comes from, and the process figures DXGI gives
    enum EVRAMSource
    {
        VRAM_SOURCE_ESTIMATE = 0,   // the stock estimate (texture bytes counted twice)
        VRAM_SOURCE_DRIVER,         // free memory on the card as the driver reports it (NVX, ATI)
        VRAM_SOURCE_DXGI            // this process's use against the budget the OS grants it (DXGI)
    };
    static S32 sVRAMSource;
    static S32 sVRAMLiveUsedMegabytes;   // DXGI: what this process holds on the GPU, -1 otherwise
    static S32 sVRAMLiveBudgetMegabytes; // DXGI: what the OS grants it, -1 otherwise
    static const char* vramSourceName();
    // FSObjectRetentionFollowsTextureBudget: how hard textures press on video memory, 0 to 1: the share
    // over the target, or the bias above 1 as a share of the way to its cap, whichever is larger
    // (backgrounding not counted). LLVOCacheEntry::updateDebugSettings keeps fewer out-of-view objects by it.
    static F32 sFSTexturePressure;
    // For the texture console: the inflow scale (FSPerfTextureUploadFullRoomMB, 1 full speed, 0 paging)
    // and the seconds left of the bias hold after an overshoot (FSTextureBiasHoldSeconds), 0 when none
    static F32 sFSInflowScale;
    static F32 sFSBiasHoldSecondsLeft;
    static LLPointer<LLViewerTexture> sNeutralORMImagep; // LL #5701: PBR packed occlusion 1, roughness 1, metallic 0, for a metallic-roughness map still loading

private:
    // render-architecture: steps of updateClass, init, addTextureStats, resetTextureStats and addFace,
    // moved out of llviewertexture.cpp (fsrender/textures/fsviewertexture.cpp; fsNoteTextureRole in fstexturecompress.cpp)
    static void fsUpdateLiveVRAM(F32& used, F32& target, bool max_vram_budget_enabled); // FSTextureUseLiveVRAM: used and target from the GPU's own figures
    static void fsReleaseOffscreenOnPagingStart(); // FSTextureVRAMPagingFloorMB
    static void fsSettleFloor(F32 fs_bias_in, bool recent_teleport, bool is_low, F32 over_pct);
    static void fsUpdateTexturePressure(F32 over_pct); // FSObjectRetentionFollowsTextureBudget
    static void fsClampDiscardBias(F32& max_bias); // FSTextureMaxDiscardBias; max_bias is the cap
    static void fsApplyBiasStep(F32& s_bias_state, F32 max_bias, bool fs_hold_bias, bool was_backgrounded, bool fs_bias_held);
    static void fsLogViewSwitches();
    static void fsUpdateTextureInflow(); // FSPerfTextureUploadFullRoomMB
    void fsInitSceneStats();
    void fsAddExplicitTextureStats(F32 virtual_size) const;
    void fsResetSceneStats();
    void fsNoteTextureRole(U32 ch); // FSRenderTextureCompress
