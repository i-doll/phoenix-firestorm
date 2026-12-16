/**
 * @file fsvoavatarmembers.h
 * @brief The fork's LLVOAvatar member declarations, a fragment of the class body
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

// Not a normal header. llvoavatar.h includes it exactly once, inside class LLVOAvatar, as the last
// thing before the class's closing brace, so the fork's members (defined in fsvoavatar.cpp and other
// fsrender/** files) stay out of the Linden file. It has no include guard on purpose (no #ifndef, no
// #pragma once): it must not be included anywhere else, and the class it belongs to is defined only once.
//
// Each group keeps the access it had in llvoavatar.h, under an explicit label. Since the include is
// the last thing in the class, these labels can't change the access of any Linden declaration.
// Groups are in their original order, comments as they were. None of these data members is in the
// constructor's mem-initializer list. Kept in llvoavatar.h: mTimeLast (replaces a Linden member) and
// the MatrixPaletteCache entry fields (members of the nested struct, not of LLVOAvatar).

public:
    friend class FSParallelAvatar; // FSPerfParallelAvatarUpdate

private:
    // Cloud recovery, see FSAvatarCloudFastRetry and FSAvatarRetryEmptyAppearance
    U32             mCloudRetryCount{ 0 };
    F64             mLastEmptyAppearanceRetry{ -1000.0 };

public:
    bool                mNameTagPosSkipped = false; // idleUpdate() skipped idleCalcNameTagPosition()
    // FSPerfParallelAvatarUpdate: pose queued for evaluation on a worker, see fsparallelavatar.cpp
    bool                mFSPosePending = false;
    bool                mFSPoseWasSitGround = false;
    // idleUpdateMisc() left the attachment moves to FSParallelAvatar::endIdle(), after the pose
    bool                mFSAttachMovesPending = false;
    bool                mFSAttachMovesVisible = false;
    bool                mFSAttachMovesOnly = false;
    bool                fsDeferAttachmentMoves(bool& visible);
    void                fsMoveDeferredAttachments();
    // FSPerfAnimationLOD: animation detail by on-screen size, see fsanimationlod.cpp
    U8                  mFSAnimLODPeriod = 1;       // frames between pose evaluations, 1 to 4
    U8                  mFSAnimLODWarmup = 0;       // poses evaluated since the avatar appeared or its sitting changed
    bool                mFSAnimLODSitting = false;  // isSitting() when last asked
    bool                mFSAnimLODSkip = false;     // set during the root update of a frame whose pose is skipped
    bool                mFSAnimLODStill = false;    // this frame's pose was skipped and no joint moved: attachments stay put
    F64                 mFSAnimLODLastPose = 0.0;   // LLFrameTimer::getElapsedSeconds() of the last evaluated pose
    void                fsAnimLODSkippedFrame();
    friend class FSAnimationLOD;
    // Weather: LLFrameTimer::getFrameCount() of the last fully evaluated pose (snow trails read the feet)
    U32                 mFSPosedFrame = 0;

private:
    // Weather: footfalls relative to each foot's own lowest recent elevation (fsweathermath.h, included by llvoavatar.h)
    fsweather::FootfallDetector mFootfallLeft;
    fsweather::FootfallDetector mFootfallRight;

private:
    S32         mHiddenUpdatePeriod = 1; // character update period while out of view, separate because mUpdatePeriod > 1 means impostor

private:
    // Rank side of the full/impostor decision, with hysteresis (see shouldImpostor)
    bool        mFSRankImpostor = false;
    F64         mFSRankImpostorChanged = 0.0;
    bool        mFSRankOutOfView = true; // the last rank sort found it out of view (its rank is only a placeholder)

public:
    // Culling runs these checks once per attachment and render pass; the results only
    // change in idle updates, so cache them per drawable frame (LLDrawable::getCurrentFrame())
    bool        isImpostorThisFrame();
    AvatarOverallAppearance getOverallAppearanceThisFrame() const;
    // FSRenderFadeLOD: for a moment after the rank cut turned this avatar from impostor to fully
    // drawn, the part of its impostor still shown over it (1 to 0); 0 otherwise
    F32         fsImpostorFadeOut() const;
private:
    S32         mImpostorCacheFrame = S32_MIN;
    bool        mImpostorCache = false;
    mutable S32 mAppearanceCacheFrame = S32_MIN;
    mutable AvatarOverallAppearance mAppearanceCache = AOA_NORMAL;

public:
    // The 4 second impostor refresh only redraws an impostor whose pose changed since it was drawn
    U64         fsPoseSignature();
    U64         mFSImpostorPoseSig = 0;         // fsPoseSignature() when the impostor was last drawn
    F32         mFSImpostorAgeCheckTime = 0.f;  // gFrameTimeSeconds of the next unchanged pose check

public:
    // FSRenderImpostorDepth: how the impostor's depth buffer maps back to eye space (the depth row of the
    // projection it was drawn with: z = -B / (ndc + A)) and the distance of its centre then; 0: no capture yet
    LLVector2   mFSImpostorDepthAB;
    F32         mFSImpostorDistance = 0.f;
    // The render position when the extents last moved: an impostor's extents follow it between its (throttled)
    // skeleton updates, as the pelvis they otherwise follow only moves on those
    LLVector3   mFSExtentRenderPos;
    // FSRenderMotionVectorsObjects: the impostor card renderImpostor() draws this frame, in agent space: its centre and
    // half its width and height along the camera-facing axes (texcoord (u, v) is at centre + left (1 - 2u) + up (2v - 1))
    void        fsImpostorCard(LLVector3& centre, LLVector3& left, LLVector3& up) const;

public:
    // FSRenderKeepSelfLoaded: objp is your own avatar, or a prim of one of its world (not HUD)
    // attachments, animesh included
    static bool fsIsSelfPart(const LLViewerObject* objp);

protected:
    LLFrameTimer mLoadedTextureCountTimer; // throttles the recount in checkTextureLoading()

public:
    // FSPerfParallelSkinPalettes: on this avatar's pose worker, after its joints are posed,
    // build the palettes it used last frame. Touches only this avatar and reads the skins.
    void fsPrebuildMatrixPalettes();

public:
    // Frame of the last sweep for entries unused for a while: each holds its skin, which the mesh
    // repository only frees once nothing else does, and the pose workers walk every entry
    U32 mFSPaletteCacheSweepFrame = 0;

private:
    // FSExperimentalRepairAnimations
    void            repairAnimations();
    LLFrameTimer    mAnimRepairTimer;
    std::map<LLUUID, U32> mAnimRepairAttempts;

private:
    // Follow-cam sources belonging to the current seat, retained for missing-parent recovery.
    std::vector<LLUUID> mSitFollowCamSources;

private:
    LLFrameTimer    mNameTagStateTimer; // Throttles name tag state/color evaluation

private:
    // Fork code split out of LLVOAvatar's Linden functions, defined in fsvoavatar.cpp. Each is
    // called from the function named in its definition's comment.
    void        fsDeleteGPUTimerQuery();
    void        fsReRankAfterMarkDead();
    LLVector3   fsParentedRenderPosition() const;
    void        fsExtentsFollowRenderPos();
    void        fsKeepSelfDetailedUpdate(bool& detailed_update);
    void        fsCalcNameTagPosition(bool voice_enabled, LLVector3& hud_name_pos);
    void        fsIdleUpdateTimedParts(bool detailed_update, bool voice_enabled, const LLVector3& hud_name_pos);
    void        fsKeepSelfAttachmentsVisible(bool& visible);
    bool        fsNameTagStateThrottled(bool new_name);
    void        fsUpdateNameTagPill(F32 chat_range_whisper_squared, F32 chat_range_say_squared, F32 chat_range_shout_squared);
    void        fsComputeHiddenUpdatePeriod();
    void        fsSkipUnchangedImpostorRefresh(bool& needs_update_by_max_time, const F32 MAX_IMPOSTOR_INTERVAL);
    void        fsStartSignaledAnimations();
    void        fsRememberSitFollowCamSources(LLViewerObject* sit_object);
    void        fsStopSitFollowCams();
    void        fsCloudFastRetryTimeout(F32& timeout);
    bool        fsDropStaleAppearance(S32 appearance_version, S32 thisAppearanceVersion, F32 seconds_since_last_appearance);
    void        fsSweepMatrixPaletteCache();
    bool        fsTakePrebuiltPalette(MatrixPaletteCache& entry, const LLMeshSkinInfo* skin, const bool use_local_origin);
    bool        fsReuseUnchangedPalette(MatrixPaletteCache& entry, const LLMeshSkinInfo* skin, const bool use_local_origin, const bool reuse_palette);
    void        fsRecordPaletteJointSerials(MatrixPaletteCache& entry, const LLMeshSkinInfo* skin, U32 count, const bool reuse_palette);
    static void fsUpdateImpostors();
    bool        fsShouldImpostorByRank(const F32 rank_factor);
