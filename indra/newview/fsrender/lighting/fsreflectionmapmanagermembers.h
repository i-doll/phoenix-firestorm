/**
 * @file fsreflectionmapmanagermembers.h
 * @brief The fork's LLReflectionMapManager members, kept out of llreflectionmapmanager.h. That header includes this file once, as the last
 * thing in the LLReflectionMapManager class body, just before its closing brace. No include guard: it is only ever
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

// Included inside class LLReflectionMapManager (llreflectionmapmanager.h), once, at the end of the class body: no include guard.

public:
    void invalidate();

    static bool cullLogEnabled();
    static void logCull(const char* reason, const LLReflectionMap* probe);

private:
    friend class FSProbeBlend; // FSRenderProbeRefreshBlend

    void assignCubeIndex(LLReflectionMap* probe);
    void releaseCubeIndex(LLReflectionMap* probe, const char* reason);
    bool evictCubeIndex(U32 budget);
    void clearSlotOwners();

    std::vector<LLReflectionMap*> mSlotOwner;

    bool mInvalidate = false;

    // Parts of update() and updateProbeFace(), defined in fsrender/lighting/fsreflectionmapmanager.cpp
    void updateInvalidationAndCullLog();
    void updateProbeVisibility(const LLVector4a& camera_pos);
    void projectIrradianceSH(LLReflectionMap* probe, S32 sourceIdx);
    void fsRunProbeFaces();
    void fsContinueProbeUpdate();
    void fsUpdateMissingInView();
    void fsRefreshStaleNeighbors(LLReflectionMap* probe);
    void fsPickSkyProbe(LLReflectionMap*& oldestProbe, bool fs_slow_sky, bool fs_probe_hold);
    void fsFinalizeOldestProbe(LLReflectionMap*& oldestProbe, bool did_update, bool fs_probe_hold);
    void fsBeginProbeCapture(LLReflectionMap* probe, bool fs_reuse_irradiance);
    void fsForgetSlotOwner(LLReflectionMap* probe);
    void fsForgetRealtimeProbe(LLReflectionMap* probe);
    void fsRecordIrradianceCapture();
    void fsUpdateLocalProbeFace(LLReflectionMap* probe, U32 face);
    void fsSyncProbesToViewerObjects();
    void fsOnHardReset();
    void fsCleanup();
    // update(): the scheduling options for this frame, the environment version and the irradiance log brought up to date
    struct FSProbeScheduling
    {
        bool skip_unchanged;        // FSPerfProbeSkipUnchanged
        F32 fs_max_stale;           // FSPerfProbeMaxStaleSeconds
        bool fs_reuse_irradiance;   // FSPerfProbeReuseIrradiance
        bool fs_slow_sky;           // FSPerfProbeSlowSky
    };
    FSProbeScheduling fsSchedulingOptions();
    // update(): true while an unreferenced automatic probe whose octree group was just torn waits for its rebuild
    bool fsOrphanGrace(LLReflectionMap* probe);
    // getReflectionMaps(): true (no maps handed out) while the default probe has no new maps
    bool fsDefaultProbePending(std::vector<LLReflectionMap*>& maps);
    // registerSpatialGroup(): an orphaned probe of a group rebuilt over the same octree node, adopted; nullptr if none
    LLReflectionMap* fsAdoptOrphan(LLSpatialGroup* group, const LLVector4a& center);

    // Realtime probe faces spread over frames (FSPerfProbeRealtimeFacesPerFrame)
    void updateRealtimeProbeSpread(LLReflectionMap* probe, U32 faces_per_frame);
    LLReflectionMap* mRealtimeProbe = nullptr; // probe whose faces sit in the realtime scratch cube
    S32 mRealtimeCubeIndex = -1;
    U32 mRealtimeFace = 0;
    bool mRealtimeUpdating = false;            // updateProbeFace is rendering the realtime probe

    // Unchanged-probe skipping (FSPerfProbeSkipUnchanged)
    void updateEnvironmentVersion(F32 angle_threshold_deg);
    bool isProbeUnchanged(LLReflectionMap* probe, F32 max_stale);
    U32 mEnvVersion = 1;                       // bumped when sun, moon or sky light drift past a threshold
    bool mEnvValid = false;
    LLVector3 mEnvSunDir;
    LLVector3 mEnvMoonDir;
    LLVector3 mEnvSunColor;
    LLVector3 mEnvAmbient;
    bool mTexturesPending = false;
    U32 mSceneChecksThisFrame = 0;

    // Irradiance kept across refreshes (FSPerfProbeReuseIrradiance)
    bool reuseIrradiance(LLReflectionMap* probe);
    void logIrradianceReuse();
    U32 mFSIrradianceMade = 0;                 // since the last log line
    U32 mFSIrradianceReused = 0;

    // Probe-sampling uniforms that are not in the UBO (FSRenderProbeBlendSmooth)
    void applyProbeShaderUniforms();
    bool mBlendUniformTouched = false;

    bool mFSUrgentProbeUpdate = false; // refresh invalidated lighting without the normal throttle

    // Port Alchemy PBR BRDF and occlusion corrections
    // resolution of irradiance maps
    // Face edge length the SH projection integrates over. Irradiance is band-limited to nine
    // coefficients, so this only has to be fine enough not to alias the source before the
    // integral -- it is not an output resolution and does not bound reconstruction quality.
    // 16: the mip the projection reads is already a box-filtered average of the finer ones, and
    // nine coefficients hold nothing a 16x16 face cannot; a quarter of the texels for the same integral
    //U32 mSHProjectionRes = 32;
    U32 mSHProjectionRes = 16;
