/**
 * @file fspipelinemembers.h
 * @brief The fork's LLPipeline member declarations, a fragment of the class body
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

// Not a normal header. pipeline.h includes it exactly once, inside class LLPipeline, as the last
// thing before the class's closing brace, so the fork's members (defined in fsrender/**) stay out
// of the Linden file. It has no include guard on purpose (no #ifndef, no #pragma once): it must
// not be included anywhere else, and the class it belongs to is defined only once.
//
// Each group keeps the access it had in pipeline.h, under an explicit label. Since the include is
// the last thing in the class, these labels can't change the access of any Linden declaration.
// Groups are in their original order, comments as they were.

private:
    friend class FSPostChain; // render-architecture: renderFinalize's stages (fsrender/post/fspostchain.h)
    // render-architecture 1c: renderDeferredLighting's stages (fsrender/lighting/pipeline_deferredlighting.cpp).
    // What they share, under the names the code had as locals.
    struct FSLightingFrame
    {
        F32 light_scale = 1.f;
        LLRenderTarget* screen_target = nullptr;
        LLRenderTarget* deferred_light_target = nullptr;
        bool fs_tiles_classified = false;
        LLViewerCamera* camera = nullptr;
        glm::mat4 mat{ 1.f };
        bool fs_cl_collected = false;
        // FSRenderGTAOFromSSGI: the indirect walk already ran in the AO stage, and its blended result for the soften pass
        bool fs_indirect_done = false;
        LLRenderTarget* fs_indirect = nullptr;
    };
    void fsLightSunShadowAndAO(FSLightingFrame& f);
    void fsLightBlurLightMap(FSLightingFrame& f);
    void fsLightPhotoShadows(FSLightingFrame& f);
    void fsLightSoften(FSLightingFrame& f);
    void fsLightLocalLights(FSLightingFrame& f);
    // render-architecture 1c: the local lights stage's parts and what they share
    struct FSLocalLightsFrame
    {
        std::list<LLVector4> fullscreen_lights;             // point lights the camera is inside
        LLDrawable::drawable_list_t spot_lights;            // spotlights the camera is outside
        LLDrawable::drawable_list_t fullscreen_spot_lights; // and inside
        std::shared_ptr<LLSettingsSky> psky;
        std::list<LLVector4> light_colors;
        std::list<S32> fs_light_slots;                      // FSRenderLocalLightShadows: each full screen light's slot
        U64 fs_count = 0;                                   // FSRenderGPUTimings: 1 when this view's lights are counted
        bool fs_fast_lights = false;                        // FSPerfProbeFastLights
        bool fs_batch_spots = false;                        // FSPerfBatchedSpotLights
        S32 local_light_count = 0;                          // RenderLocalLightCount
    };
    void fsLocalLightVolumes(FSLightingFrame& f, FSLocalLightsFrame& l);
    void fsLocalQueueBatchedSpots(FSLightingFrame& f, FSLocalLightsFrame& l);
    void fsLocalSpotVolumes(FSLightingFrame& f, FSLocalLightsFrame& l);
    void fsLocalFullscreenLights(FSLightingFrame& f, FSLocalLightsFrame& l);
    void fsLocalFlushBatchedSpots(FSLightingFrame& f, FSLocalLightsFrame& l);
    void fsLightRlvSphereDepth(FSLightingFrame& f);
    void fsLightForwardPass(FSLightingFrame& f);
    // render-architecture 1c: generateSunShadow's stages (fsrender/shadows/pipeline_sunshadow.cpp).
    // What they share, under the names the code had as locals.
    struct FSSunShadowFrame
    {
        LLCamera* camera = nullptr;
        glm::mat4 saved_proj;
        glm::mat4 saved_view;
        glm::mat4 inv_view;
        glm::mat4 view[6];
        glm::mat4 proj[6];
        LLPlane shadow_near_clip;
        LLVector3 lightDir;
        LLVector3 at;
        LLVector3 up;
        bool texel_snap = false;
        LLCullResult* fs_main_cull = nullptr;
        F32 near_clip = 0.f;
        bool skip_cascade[4] = { false, false, false, false };
        F32 dist[5] = {};
        bool have_union_cull = false;           // RenderShadowCullMode 1: one cull for every cascade, in union_result
        LLCullResult* union_result = nullptr;
    };
    void fsShadowSunCascades(FSSunShadowFrame& f);
    void fsShadowCascade(FSSunShadowFrame& f, S32 j);
    void fsShadowProjectors(FSSunShadowFrame& f);

public:
    // GCP: screen-space reflections
    void buildHiZBuffer();
    void renderSSRTrace();
    void renderSSRAlpha();
    void renderSSRWater();
    void filterSSRBuffer();

    void getExposureRange(F32& exp_min, F32& exp_max);
    void setExposureAdaptation(LLGLSLShader* shader, F32& exp_min, F32& exp_max); // Eye adaptation controls

    // FSPerfShadowPointCloudFromCull: shadow receiver bounds taken once per sun shadow update from the camera cull
    void gatherShadowReceiverBounds();
    bool getCulledVisibleExtents(LLCamera& camera, LLVector3& min, LLVector3& max);
    std::vector<LLVector4a> mShadowReceiverBounds;  // per group: object bounds center, size, extents min, max
    bool mUseShadowReceiverBounds = false;
    // FSPerfShadowMergedBatches: the untextured opaque shadow batches of every pass type in one
    // list, sorted by model matrix and vertex buffer, contiguous index ranges drawn with one call
    bool fsRenderShadowOpaqueBatches(const U32* types, U32 type_count);
    bool fsRenderShadowGLTFOpaque();    // opaque GLTF casters the same way, false when that path is off
    U32  fsDrawShadowOpaqueList(std::vector<LLDrawInfo*>& batches, bool merged, bool gpu_driven);
    void fsCountShadowDraws(U32 batches, U32 draws);
    // FSPerfGPUDrivenShadowAlpha (fsgpudrivenshadowalpha.cpp): the non-rigged alpha tested casters of
    // a shadow pass type that the multi-draw path can take wait for fsGDDShadowAlphaFlush, the rest are drawn here
    void fsRenderShadowAlphaBatches(U32 kind, U32 type, F32 fixed_cutoff);
    void fsRenderShadowGLTFAlphaMask();
    // FSPerfShadowStaticCache: static casters of the far sun cascades kept in a depth target of
    // their own, copied into the cascade each update, with only the dynamic casters drawn on top
    enum EFSShadowCasterFilter { FS_SHADOW_ALL = 0, FS_SHADOW_STATIC, FS_SHADOW_DYNAMIC };
    struct FSShadowCache
    {
        LLRenderTarget  mTarget;
        glm::mat4       mClip = glm::mat4(1.f);     // projection * view the target was rendered with
        glm::mat4       mPendingClip = glm::mat4(1.f);
        U64             mHash = 0;                  // static draw list it holds
        U32             mTex = 0;                   // cascade depth texture it was rendered for
        bool            mValid = false;
        bool            mMatch = false;             // this update's projection matches the cached one
        glm::mat4       mPrevPendingClip = glm::mat4(1.f);  // the last update's
        bool            mStill = false;             // this update's projection matches the last update's
        LLVector3       mLight;                     // light direction the cascade is built with
        bool            mLightSet = false;
        F32             mDepthNear = 0.f;           // world anchored, snapped light space depth range
        F32             mDepthFar = 0.f;
        bool            mDepthSet = false;
        // FSPerfShadowStaticCacheStable: where the map window is on the world anchored texel grid, in texels
        F64             mWindowX = 0.0;
        F64             mWindowY = 0.0;
        F32             mWindowTexelX = 0.f;        // texel size it was placed with
        F32             mWindowTexelY = 0.f;
        bool            mWindowSet = false;
        // FSPerfShadowBatchStats: why the target can't be reused (miss reasons)
        U32             mChanges = 0;               // projection steps since the target was stored
        U32             mInvalidReason = 0;         // what dropped it, while not valid
        U64             mItems = 0;                 // index count of the static casters it holds
        // FSRenderMovingShadowCache
        F32             mMinCasterSize = 0.f;       // casters smaller than this were left out of it
        bool            mLODDeferred = false;       // detail changes inside it wait (fsShadowCacheBeginFrame)
        // FSPerfShadowCacheScroll: the window the target was stored with, and this update's shift from it in
        // whole texels when that is all that changed (mScroll)
        F64             mStoredWindowX = 0.0;
        F64             mStoredWindowY = 0.0;
        bool            mStoredWindowSet = false;
        bool            mScroll = false;
        S32             mScrollX = 0;
        S32             mScrollY = 0;
    };
    FSShadowCache           mFSShadowCache[2];      // sun cascades 2 and 3
    std::vector<LLVector4a> mFSShadowDirty;         // agent space extents (min, max) of changed static geometry
    std::vector<U8>         mFSShadowDirtyChurn;    // per extents pair: a rebuild that moved no vertex (colour, texture)
    std::vector<F32>        mFSShadowDirtySize;     // per extents pair: largest size of the group as a caster (FSRenderMovingShadowCache)
    std::vector<U8>         mFSShadowDirtyLOD;      // per extents pair: a detail change only (FSRenderMovingShadowCache)
    std::vector<const LLMatrix4*> mFSShadowStaticMatrices; // region render matrices: model matrix of static batches
    bool                    mFSShadowDirtyAll = false;
    bool                    mFSShadowCacheInUse = false;
    S32                     mFSShadowCacheCascade = -1; // sun cascade being rendered with the cache, or -1
    U32                     mFSShadowCasterFilter = FS_SHADOW_ALL;
    // FSPerfShadowCacheScroll: while the static casters of a scrolled cache are drawn into one strip, only
    // batches whose box reaches it (in the cascade's clip space, x0 y0 x1 y1 of the strip in NDC)
    bool                    mFSShadowStripActive = false;
    glm::mat4               mFSShadowStripClip = glm::mat4(1.f);
    glm::vec4               mFSShadowStripNDC = glm::vec4(0.f);
    bool fsShadowBatchInStrip(const LLDrawInfo* params) const;
    void fsShadowCacheBeginFrame(bool texel_snap);
    LLVector3 fsShadowCacheLightDir(S32 cascade, const LLVector3& light_dir);
    void fsShadowCacheSnapDepth(S32 cascade, F32 grid_z, F32& znear, F32& zfar);
    void fsShadowCacheSnapWindow(S32 cascade, const glm::vec3& center, F32 slice_radius, F32 texel_x, F32 texel_y,
                                 const glm::vec3& grid_origin, F32& left, F32& bottom);
    void fsShadowCacheBeginCascade(S32 cascade, const glm::mat4& proj, const glm::mat4& view);
    void fsShadowCacheEndCascade();
    void fsShadowCacheRenderStatic(LLCamera& shadow_cam, const U32* types, U32 type_count);
    bool fsIsStaticShadowBatch(const LLDrawInfo* params) const;
    bool fsShadowPoolAllowed(U32 pool_type) const;
    void fsNoteShadowStaticChange(const LLVector4a* extents, bool no_depth_change = false, F32 caster_size = FLT_MAX, bool lod_only = false);
    // FSRenderMovingShadowHold: whether a held far cascade map still covers this frame's view (FSMoving::EForce in why if not)
    bool fsFarCascadeStillFits(S32 cascade, const LLCamera& camera, F32 near_dist, F32 far_dist, const LLVector3& light_dir,
                               const glm::mat4& main_view, const glm::mat4& main_proj, U32& why);
    void fsReleaseShadowCache();
    // FSPerfShadowSinglePass (fsshadowsinglepass.cpp): the sun cascades record their opaque and
    // alpha masked casters instead of drawing them. After the last cascade each recorded batch is drawn
    // once, instanced into the atlas viewports of the cascades that recorded it, and each cascade's atlas
    // cell is merged into its shadow map.
    // FS_SHADOW_SP_GLTF records the opaque GLTF casters, those with double sided materials go to
    // FS_SHADOW_SP_GLTF_DOUBLE_SIDED (drawn without face culling).
    // With FSPerfShadowSinglePassAlpha the grass (FS_SHADOW_SP_GRASS) and the GLTF alpha masked casters
    // (FS_SHADOW_SP_GLTF_MASK) are recorded too.
    enum EFSShadowSPKind { FS_SHADOW_SP_OPAQUE = 0, FS_SHADOW_SP_GLTF, FS_SHADOW_SP_GLTF_DOUBLE_SIDED,
                           FS_SHADOW_SP_ALPHA_MASK, FS_SHADOW_SP_FULLBRIGHT_MASK,
                           FS_SHADOW_SP_MATERIAL_MASK, FS_SHADOW_SP_GRASS, FS_SHADOW_SP_GLTF_MASK,
                           FS_SHADOW_SP_KINDS };
    struct FSShadowSPEntry
    {
        LLPointer<LLDrawInfo>     mParams;
        LLPointer<LLVertexBuffer> mBuffer;          // the buffer at record time; a later cascade's cull can rebuild the group
        U32                       mMask;            // cascades that recorded it, one bit each
    };
    std::vector<FSShadowSPEntry> mFSShadowSPEntries[FS_SHADOW_SP_KINDS][2];  // [kind][rigged]
    LLRenderTarget          mFSShadowAtlas;
    S32                     mFSShadowSPCell[4][2] = {};     // texel offset of each cascade's cell in the atlas
    glm::mat4               mFSShadowSPView[4];
    glm::mat4               mFSShadowSPProj[4];
    LLCullResult*           mFSShadowSPCull[4] = {};
    LLCullResult*           mFSShadowSPLastCull = nullptr;
    U32                     mFSShadowSPRecorded = 0;        // cascades that recorded this update
    U32                     mFSShadowSPColored = 0;         // cascades whose coloured casters wait for the merge
    std::vector<FSShadowSPEntry> mFSShadowSPColoredCasters[4];  // their casters, held until the merge draws them
    S32                     mFSShadowSPCascade = -1;        // cascade renderShadow records for, -1 to draw as usual
    bool                    mFSShadowSPActive = false;
    void fsShadowSinglePassBegin();
    void fsShadowSinglePassBeginCascade(S32 cascade, const glm::mat4& proj, const glm::mat4& view, LLCullResult& result);
    void fsShadowSinglePassEndCascade();
    bool fsShadowSinglePassRecord(U32 kind, bool rigged, const U32* types = nullptr, U32 type_count = 0);
    bool fsShadowSinglePassDeferColored();
    void fsShadowSinglePassFinish();
    void fsReleaseShadowSinglePass();
    // FSPerfShadowSharedStateSort: with RenderShadowCullMode 1, the sun cascades' state sort runs
    // once over the union cull; each cascade then only takes its groups' draw infos and marks its drawables
    bool                    mFSShadowSharedSort = false;    // the sun cascade loop uses the shared sort
    void fsShadowSharedSortBegin(LLCamera& camera, LLCullResult& union_result);
    void fsShadowSharedSortCascade(LLCamera& camera, LLCullResult& result);
    void fsShadowSharedSortEnd();
    // FSPerfParallelShadowCull (fsparallelcull.cpp): the sun cascade loop sets every cascade up and
    // defers its draw, then the cascades' octree culls run on worker threads and the deferred draws follow
    bool                    mFSParallelCullActive = false;
    void fsParallelShadowCullBegin(bool have_union_cull);
    bool fsParallelShadowCullDefer(S32 cascade, LLCamera& shadow_cam, F32 min_texel_size);
    void fsParallelShadowCullFlush();
    // ...and a projector's shadow camera, in place of updateCull's region loop. False when the serial loop should run.
    bool fsParallelSpotShadowCull(LLCamera& camera, LLCullResult& result, bool avatars_only);
    // FSPerfSpotShadowSplit: whether a shadow pass leaves partition i out of its cull (mFSShadowParts)
    bool fsShadowPassSkipsPartition(U32 i) const;
    // FSPerfParallelMainCull (fsparallelcull.cpp): updateCull's region and partition walks on worker
    // threads, their side effects committed afterwards in the serial order. False when the serial loop should run.
    bool fsParallelMainCull(LLCamera& camera, LLCullResult& result, bool hud_attachments, bool avatars_only);

    bool postSortBuildRenderMapParallel(LLCamera& camera); // FSPerfParallelPostSort

    void bindShadowDepthFetch(LLGLSLShader& shader, bool bind); // Vulkanstorm aeb07d7666a: PCSS raw depth units

    bool mFSPassUniformsSet = false;    // bindReflectionProbes: skip the uniforms, bind the textures

    void fsRankSpotShadowCandidate(LLDrawable* drawablep);     // setupSpotLight's shadow slot ranking
    bool fsHasSpotShadowSlot(const LLDrawable* drawablep) const; // in mShadowSpotLight[0, fsSpotShadowCount())

    // Reflection probe faces share two sun cascades fitted around the probe instead of
    // culling and rendering their own pair for each of the 12 faces. Returns false to use the normal path.
    bool generateProbeSunShadow(LLCamera& camera, const LLVector3& light_dir, const LLPlane& shadow_near_clip,
                                const glm::mat4& inv_view, glm::mat4* view, glm::mat4* proj);
    struct ProbeShadowCache
    {
        bool mValid = false;
        LLVector3 mEye;
        LLVector3 mLightDir;
        U32 mShadowTex[2] = { 0, 0 };
        U32 mShadowWidth = 0;
        U32 mCasterTypes = 0; // caster render types enabled (dynamic probes add avatars, the default probe has no objects)
        F32 mTime = 0.f;
        LLVector4 mClipPlanes;
        glm::mat4 mView[2];
        glm::mat4 mProj[2];
    };
    ProbeShadowCache mProbeShadowCache;

    // FSRenderVolumetricFog: the drawables of the local lights near the camera (mNearbyLights), nearest first
    void fsGetNearbyLights(std::vector<LLDrawable*>& out) const;

    const LLDrawable::ordered_drawable_set_t& getLights() const { return mLights; } // probe light signatures

    static bool             sShelterRender; // Weather: renderShadow draws the overhead shelter map (FSShelterMap)
    // Smallest caster size, in meters, worth drawing into the shadow map being
    // culled (0 = no limit), see RenderShadowMinCasterTexels
    static F32              sShadowMinCasterSize;
    static bool             isShadowCasterTooSmall(LLSpatialGroup* group, F32 min_size);

    // The scene before the post-water alpha pass, colour and depth together, for the
    // screen-space reflections. copyScreenSpaceReflections swaps it with mSceneMap at the end of
    // the frame (copies it when they don't match), and only it: never the finished scene.
    LLRenderTarget          mFSSSRStage;
    U32                     mFSSSRStageFrame = 0;
    U32                     mFSSceneMapFrame = 0;   // frame whose scene mSceneMap holds, 0 when not known (SSGI's bounce)
    void fsStageScreenSpaceReflections();

    // GCP: screen-space reflections, traced before the lighting pass. Opaque surfaces,
    // then alpha and water over them, then blurred into its mips for rough surfaces; the lighting
    // pass and the water read it back by roughness.
    LLRenderTarget          mSSRBuffer;
    std::vector<LLRenderTarget> mSSRMipTemp;
    // The post-deferred pass of renderDeferredLighting: alpha shaders bound there trace their own
    // screen-space reflections
    bool                    mInForwardAlphaPass = false;

    // Sun rays, bloom, colour grading and lens effects
    LLRenderTarget          mSunRayMap;
    LLRenderTarget          mUnderwaterRayMap;  // Underwater light rays, as mSunRayMap
    LLRenderTarget          mSpotVolumeMap;     // volumetric projector light: rgb light, a distance marched to
    // FSRenderSpotVolumetricTemporal: this frame's resolved light and the last frame's, swapped each frame
    LLRenderTarget          mFSSpotVolumeHistory[2];
    U32                     mFSSpotVolumeHistoryIndex = 0;
    U32                     mFSSpotVolumeHistoryFrame = 0; // frame the history was last written, 0 none
    F32                     mFSSpotVolumeHistoryScale = 1.f; // the composite's multiplier the history was written for
    // FSRenderBentNormals, FSRenderSSGI: this frame's blended result and the last frame's, swapped each frame
    LLRenderTarget          mFSIndirectHistory[2];
    U32                     mFSIndirectHistoryIndex = 0;
    U32                     mFSIndirectHistoryFrame = 0; // frame the history was last written, 0 none
    static constexpr U32    FS_BLOOM_MAX_LEVELS = 8;
    LLRenderTarget          mBloomLevels[FS_BLOOM_MAX_LEVELS];
    U32                     mBloomLevelCount = 0;       // levels drawn this frame, 0 when bloom is off
    LLRenderTarget          mBloomStreak[2];            // anamorphic streaks, ping-pong at the second bloom level's size
    LLRenderTarget          mFSLensDirtMask;            // FSRenderBloomLensDirt: the mask times its strength, at the first bloom level's size
    F32                     mFSLensDirtMaskStrength = -1.f; // the strength mFSLensDirtMask was drawn with, -1 none
    bool                    mFSNoPost = false;          // tonemap runs the no-post programs this frame (set in renderFinalize)
    LLPointer<LLImageGL>    mColorGradeLUT;
    std::string             mColorGradeLUTName;
    S32                     mColorGradeLUTSize = 0;
    struct LensDoF          // this frame's depth of field, for chromatic aberration that follows it
    {
        bool mActive = false;
        F32 mFocalDistance = 0.f;
        F32 mBlurConstant = 0.f;
        F32 mTanPixelAngle = 0.f;
        F32 mMagnification = 0.f;
        F32 mMaxCoF = 0.f;
    } mLensDoF;

    void renderSunRays();
    void renderUnderwaterRays(); // Underwater light rays
    void renderSpotVolumetrics();
    // Dust motes in the sunbeams and projector cones (FSRenderDustMotes). The two
    // volumetric passes leave what they lit this frame here, renderDustMotes reads and clears it.
    struct FSDustSpot
    {
        glm::mat4 mProj;            // view space to the projector's texture space
        glm::mat4 mShadowMatrix;    // view space to its shadow map
        LLVector4 mCenter;          // view space position, range
        LLVector4 mOrigin;          // view space frustum apex, falloff
        LLVector4 mColor;           // linear colour, shadow fade (1 - fade) or -1 unshadowed
        S32 mSlot;                  // shadow slot, -1 for none
    };
    static constexpr U32    FS_DUST_MAX_SPOTS = 4;
    FSDustSpot              mFSDustSpots[FS_DUST_MAX_SPOTS];
    U32                     mFSDustSpotCount = 0;
    bool                    mFSDustSunValid = false;    // mSunRayMap holds this frame's sun rays
    LLColor3                mFSDustSunColor;            // their light colour, before the rays' strength
    void renderDustMotes();
    void renderBloom();
    bool renderLensEffects(LLRenderTarget* src, LLRenderTarget* dst);
    void bindColorGrading(LLGLSLShader* shader);
    void loadColorGradeLUT(const std::string& name);
    void releaseFSPostTargets();

    // Avatars only snapshot. A snapshot renders each tile four times: the full scene (exposure,
    // reflections, shadows and probes), the avatars over a black background, the avatars over a
    // white one, then the coverage mask through the same final pass as the colour.
    enum EAvatarOnlyPass : S32
    {
        AVATAR_ONLY_OFF = 0,
        AVATAR_ONLY_BLACK,  // keep the linear HDR frame for the white pass to compare with
        AVATAR_ONLY_WHITE,  // build the matte, then tone map the un-premultiplied colour
        AVATAR_ONLY_ALPHA,  // present the coverage mask instead of the scene
    };
    static S32              sAvatarOnlyPass;
    static bool             isAvatarOnlyRender();       // the main camera of an avatars only pass
    static bool             canRenderAvatarOnly();
    LLRenderTarget          mAvatarOnlyBlack;           // linear HDR, avatars over black
    LLRenderTarget          mAvatarOnlyColor;           // linear HDR, un-premultiplied avatar colour
    LLRenderTarget          mAvatarOnlyAlpha;           // coverage in rgb
    void renderAvatarOnlyBackground();
    bool renderAvatarOnlyMatte();
    void presentAvatarOnlyAlpha();
    void releaseAvatarOnlyTargets();

    // What an avatars only snapshot includes besides avatars and attachments, read from
    // the settings by beginAvatarOnlySnapshot(). Options inspired by secondlife/viewer#6074 (shadoskill).
    static bool             sAvatarOnlyAnimesh;         // FSSnapshotAvatarsOnlyAnimesh: animesh that is not worn
    static bool             sAvatarOnlySitObjects;      // FSSnapshotAvatarsOnlySitObjects: the linksets avatars sit on
    static bool             sAvatarOnlyParticles;       // FSSnapshotAvatarsOnlyParticles: particles scripts in attachments emit
    static bool             sAvatarOnlySelectedObjects; // FSSnapshotAvatarsOnlySelectedObjects: the linksets in the selection
    static std::set<const LLViewerObject*> sAvatarOnlySelectedRoots;
    static void             setAvatarOnlyPass(S32 pass);
    static bool             isAvatarOnlyPartition(U32 partition);           // culled by the avatars only passes
    static bool             isAvatarOnlyObject(const LLViewerObject* root); // kept by the avatars only passes
    void beginAvatarOnlySnapshot();
    void endAvatarOnlySnapshot();
    void dirtyAvatarOnlyParticles();
    std::vector<LLPointer<LLDrawable> > mAvatarOnlyActivated; // static selected roots given a bridge for the snapshot

    // Weighted blended order-independent transparency (FSRenderAlphaWBOIT). One target,
    // two colour attachments: RGBA16F rgb = sum(colour * alpha * weight), a = product(1 - alpha),
    // and R16F sum(alpha * weight). Shares the main camera's depth buffer, never written.
    LLRenderTarget          mWBOITTarget;
    bool                    canUseWBOIT();              // this alpha pass may accumulate (main camera, setting on)
    // clear and bind mWBOITTarget, false if it can't be had. glass_draws: FSRenderAlphaGlassScattering's scene copy and
    // glass composite are needed (the pool has glass-like draws, LLDrawPoolAlpha::fsPoolHasGlass)
    bool                    beginWBOIT(bool glass_draws = true);
    void                    endWBOIT();                 // unbind, composite over mRT->screen
    void                    releaseWBOITTarget();

    // FSRenderAlphaGlassScattering (McGuire and Mara 2016): with it, mWBOITTarget's second attachment is
    // RGBA16F (g, b: the sum of the glass layers' screen offsets) and a third RGBA16F one holds rgb = the sum of
    // -log of their per channel transmission, a = product(1 - blur). beginWBOIT copies the opaque screen, colour
    // with mips and depth, into mFSGlassScene before the accumulation; the glass composite reads it refracted,
    // blurred and tinted. The alpha shaders read the copy's depth on untracked texture unit 49.
    LLRenderTarget          mFSGlassScene;
    bool                    mFSGlassLayout = false;     // mWBOITTarget was allocated with the glass attachments
    bool                    mFSGlassActive = false;     // this accumulation writes the glass terms (beginWBOIT to endWBOIT)
    bool                    fsGlassScatterWanted();     // setting on and its composite built (canUseWBOIT decides the rest)
    bool                    fsCopyGlassScene();         // the copy, its depth bound on unit 49, the uniforms below
    F32                     mFSGlassParams[4] = { 0.f, 0.f, 0.f, 0.f }; // fs_glass_params: refraction, diffusion, proj [0][0] / 2, [1][1] / 2
    F32                     mFSGlassZProj[2] = { 0.f, 0.f };            // fs_glass_zproj: proj [2][2], [3][2] (window depth to distance)
    static constexpr U32    FS_GLASS_DEPTH_UNIT = 49;   // untracked texture unit, the alpha shaders' layout binding

    // Coloured shadows (FSRenderColoredShadows). Sun cascades 0-1 each get an RGBA8
    // colour map that shares the cascade's shadow depth: alpha-blended casters multiply their
    // transmittance into it, depth tested against the opaque casters, never writing depth.
    // Allocated only while the setting is on, main camera only.
    static const U32        FS_COLORED_SHADOW_CASCADES = 2;
    LLRenderTarget          mColoredShadowTarget[FS_COLORED_SHADOW_CASCADES];
    U32                     mColoredShadowDepth[FS_COLORED_SHADOW_CASCADES] = {};   // shadow depth texture shared into it
    U32                     mColoredShadowFrame[FS_COLORED_SHADOW_CASCADES] = {};   // frame its map was last drawn
    S32                     mColoredShadowCascade = -1;     // cascade whose casters renderShadow draws, -1 for none
    S32                     mFSSunShadowCascade = -1;       // sun cascade renderShadow is drawing, -1 for any other shadow (FSRenderShadowAlphaCascades)
    bool                    prepareColoredShadowCascade(U32 cascade);   // generateSunShadow: target ready for this cascade
    void                    renderColoredShadowCasters();               // renderShadow: draw the translucent casters
    void                    bindColoredShadowMaps(LLGLSLShader& shader);
    void                    releaseColoredShadowTarget(U32 cascade);

    // Shadow performance
    static bool             isBeyondAvatarShadowDistance(const LLVOAvatar* avatar);
    static bool             fsShadowSkipsAvatar(const LLVOAvatar* avatar); // FSRenderAvatarShadowCascades
    U32                     mShadowFrame = 0;               // main view shadow updates so far
    bool                    mFarCascadeValid[4] = {};       // the map holds a render the throttle can reuse
    U32                     mFarCascadeTex[4] = {};         // ...in this depth texture
    F32                     mFarCascadeClip[4] = {};        // split distances the far maps were rendered for
    LLVector3               mFarCascadeEye;                 // camera and sun at the last forced update
    LLVector3               mFarCascadeAt;
    LLVector3               mFarCascadeLight;
    F32                     mFarCascadeFov = 0.f;           // projection at the last forced update
    F32                     mFarCascadeAspect = 0.f;
    void                    fsInvalidateShadowReuse(bool spots = true); // shadow maps were cleared or reallocated; spots: also the projector maps
    static LLVector3        sShadowDistanceOrigin;          // main camera origin, cached once per frame
    struct SpotShadowState
    {
        const LLDrawable*   mLight = nullptr;               // identity only, never dereferenced
        LLVector3           mCenter;
        LLQuaternion        mRotation;
        LLVector3           mScale;
        LLVector3           mParams;
        F32                 mRadius = 0.f;
        U32                 mTex = 0;
        U32                 mFrame = 0;
        bool                mValid = false;
        // FSPerfSpotShadowCache: what the last render of this slot saw
        bool                mStaticOnly = false;            // only static casters (fsSpotShadowRecord)
        bool                mDirty = false;                 // static geometry in its frustum changed since
        bool                mStaticDirty = false;           // ...not counting moving objects (FSPerfSpotShadowSplit)
        F32                 mRenderTime = 0.f;
        glm::mat4           mClip;                          // proj * view it was rendered with
        glm::vec3           mClipMin = glm::vec3(0.f);      // agent space box around that frustum
        glm::vec3           mClipMax = glm::vec3(0.f);
        glm::vec3           mClipCenter = glm::vec3(0.f);   // ...and the sphere around that box
        F32                 mClipRadius = 0.f;
        std::vector<std::pair<LLPointer<LLViewerTexture>, S32>> mMaskTextures; // alpha tested textures, discard
        // FSPerfSpotShadowSplit: the static casters' depth kept in mFSSpotStatic
        bool                mStaticCached = false;          // mFSSpotStatic holds this slot's static depth
        U32                 mStaticTex = 0;                 // the slot's depth texture it was copied from
        bool                mHasDynamic = false;            // the slot's map holds dynamic casters drawn over it
        F32                 mSplitRetryTime = 0.f;          // static part wasn't cacheable: render whole until then
        U32                 mDynamicFrame = 0;              // mShadowFrame its casters were last drawn (FSRenderProjectorShadowAvatarInterval)
    } mSpotShadowState[FS_MAX_SPOT_SHADOWS];
    // FSPerfSpotShadowCache (pipeline.cpp): a projector's shadow is kept, not re-rendered, while nothing it
    // could show changed: the light, static geometry in its frustum, its alpha masks, and no avatar or
    // moving object inside it
    bool                    mFSSpotCacheInUse = false;
    struct FSDynamicShadowBounds
    {
        LLVector4a mCenter;
        LLVector4a mHalfSize;
        F32 mRadius;
    };
    std::vector<FSDynamicShadowBounds> mFSDynamicBounds;     // avatars and moving objects
    U32                     mFSDynamicBoundsFrame = 0;
    std::vector<LLVector4a> mFSMovedBounds;                 // agent space extents (min, max) moved since the last fsSpotCacheBeginFrame
    bool                    mFSMovedAll = false;            // ...too many to keep
    std::vector<LLVector4a> mFSMovedStaticBounds;           // of those, drawables outside spatial bridges
    bool                    mFSMovedStaticAll = false;      // ...too many of those to keep
    std::vector<LLViewerTexture*> mFSSpotRecordTextures;    // scratch of fsSpotShadowRecord
    void                    fsSpotCacheBeginFrame();
    void                    fsSpotCacheNoteMoved(LLDrawable* drawable); // updateMovedList, before and after its move
    void                    fsSpotCacheForget(U32 slot);    // the slot's light is gone: drop what its last render kept
    void                    fsSpotCacheForgetAll();
    bool                    fsSpotShadowStill(U32 slot, LLCamera& shadow_cam);
    void                    fsSpotShadowRecord(U32 slot, LLCullResult& result, const glm::mat4& clip);
    bool                    fsSpotMasksUnchanged(const SpotShadowState& state) const;
    // Shared with the local light shadow maps (fspointlightshadows.cpp), whose cube faces keep a
    // SpotShadowState each
    void                    fsShadowStateRecord(SpotShadowState& state, LLCullResult& result, const glm::mat4& clip, bool cacheable);
    bool                    fsShadowStateNoteChanges(SpotShadowState& state);  // true when now dirty
    const std::vector<FSDynamicShadowBounds>& fsShadowDynamicBounds();           // collected once a frame
    static bool             fsBoxInClip(const glm::mat4& clip, const LLVector4a& lo, const LLVector4a& hi);
    bool                    mFSPointShadowCacheInUse = false;                   // the local light shadow maps take the change notes
    // FSPerfSpotShadowSplit (pipeline.cpp): a projector with avatars or moving objects in view keeps its
    // static casters' depth and only culls and draws the dynamic ones over a copy of it each frame
    enum EFSShadowPartitions { FS_SHADOW_PARTS_ALL = 0, FS_SHADOW_PARTS_STATIC, FS_SHADOW_PARTS_DYNAMIC };
    U32                     mFSShadowParts = FS_SHADOW_PARTS_ALL; // which partitions a shadow cull walks
    LLRenderTarget          mFSSpotStatic[FS_MAX_SPOT_SHADOWS];
    bool                    fsRenderSpotShadowSplit(U32 slot, LLDrawable* light, const glm::mat4& view, const glm::mat4& proj,
                                                    LLCamera& shadow_cam, LLCullResult& result, bool light_unchanged);
    void                    fsReleaseSpotStatic(U32 slot);
    void                    fsUpdateShadowStaticMatrices();
    // FSPerfProjectorShadowAvatarCull (pipeline.cpp): while a projector's casters are drawn, other avatars too small
    // in its map to show, or whose shadow can't fall on anything in view, are left out (fsShadowSkipsAvatar)
    struct FSSpotAvatarPass
    {
        const LLDrawable*   mLight = nullptr;               // the projector being drawn, nullptr outside its passes
        LLVector3           mEye;                           // its shadow camera's eye
        F32                 mFar = 0.f;                     // ...and far clip
        F32                 mTexelScale = 0.f;              // map texels across per metre at one metre from the eye, halved
        bool                mViewTest = false;              // the reach into the view is tested (no mirror in use)
        LLCamera            mView;                          // the main view, without a user clip plane
        std::vector<std::pair<const LLVOAvatar*, bool>> mDecided; // avatars decided this pass, true: left out
    };
    FSSpotAvatarPass        mFSSpotAvatarPass;
    void                    fsBeginSpotAvatarPass(LLDrawable* light, LLCamera& shadow_cam, const glm::mat4& proj, U32 height);
    void                    fsEndSpotAvatarPass();
    bool                    fsSpotPassSkipsAvatar(const LLVOAvatar* avatar); // in a pass begun above
    // FSRenderProjectorShadowAvatarInterval: a projector whose static part is kept redraws its moving casters only
    // every N frames, staggered between projectors, unless an avatar near the camera is large in its map
    bool                    fsSpotDynamicHeld(U32 slot, LLCamera& shadow_cam, const glm::mat4& proj);

    // Projector shadow slots past the first two. Slots 0 and 1 keep the stock path
    // (shadow maps 4 and 5, sampled in the sun light pass); the others live here and are sampled
    // by each projector's own draw (fsSpotShadowExtraF.glsl).
    glm::mat4               mFSSpotShadowMatrix[FS_MAX_SPOT_SHADOWS];       // camera view space to the map, slots 2+
    glm::mat4               mFSSpotShadowModelview[FS_MAX_SPOT_SHADOWS];
    glm::mat4               mFSSpotShadowProjection[FS_MAX_SPOT_SHADOWS];
    U32                     fsSpotShadowCount() const;                      // shadowed projectors wanted, 2 to FS_MAX_SPOT_SHADOWS
    void                    fsUpdateSpotShadowSlots(F32 fade_amt, U32 count);
    void                    fsRenderExtraSpotShadows(LLCamera& camera, const glm::mat4& saved_view, const glm::mat4& saved_proj, const glm::mat4& inv_view);
    bool                    fsEnsureExtraSpotShadowTarget(U32 slot);
    void                    fsBeginExtraSpotShadows(LLGLSLShader& shader);  // after binding a projector program
    bool                    fsExtraSpotShadowUnitsFree() const;             // a projector program can sample slots 2+
    bool                    fsBindExtraSpotShadow(LLGLSLShader& shader, U32 slot);
    void                    fsEndExtraSpotShadows();
    S32                     mFSSpotShadowUnit = -1;                         // texture unit of fs_spot_shadow_map, -1 when unused
    S32                     mFSSpotDepthUnit = -1;                          // ...of fs_spot_shadow_depth (PCSS), -1 when unused

    // Coloured projector shadows (FSRenderColoredShadows and
    // FSRenderColoredShadowsProjectors). Every shadow slot gets an RGBA8 colour map sharing the
    // slot's shadow depth, drawn during its shadow pass like the sun cascades' maps, and sampled
    // by the projector's own draw through one extra texture unit. Allocated only while on.
    LLRenderTarget          mFSSpotColoredTarget[FS_MAX_SPOT_SHADOWS];
    U32                     mFSSpotColoredDepth[FS_MAX_SPOT_SHADOWS] = {};      // shadow depth texture shared into it
    const LLDrawable*       mFSSpotColoredLight[FS_MAX_SPOT_SHADOWS] = {};      // light it was drawn for, identity only
    bool                    mFSSpotColoredDrawn[FS_MAX_SPOT_SHADOWS] = {};      // holds translucent casters of that light's last shadow
    S32                     mFSSpotColoredSlot = -1;                            // slot whose casters renderShadow draws, -1 for none
    S32                     mFSSpotColoredUnit = -1;                            // texture unit of fs_spot_colored_map, -1 when unused
    bool                    fsSpotColoredShadowsOn() const;
    void                    fsBeginSpotColoredShadow(U32 slot, const LLDrawable* light);   // before binding the slot's shadow target
    void                    fsEndSpotColoredShadow();
    void                    fsBindSpotColoredShadow(LLGLSLShader& shader, S32 slot);    // setupSpotLight, -1 for an unshadowed light
    void                    fsReleaseSpotColoredTargets();
    bool                    drawColoredShadowCasters(LLRenderTarget& target, LLDrawInfo** casters_begin = nullptr, LLDrawInfo** casters_end = nullptr);          // shared by sun cascades and projectors

    // Water scratch targets for the pack being rendered (see RenderTargetPack::waterDis)
    LLRenderTarget& getWaterDisTarget() { return mRT == &mAuxillaryRT ? mRT->waterDis : mWaterDis; }
    LLRenderTarget& getWaterExclusionTarget() { return mRT == &mAuxillaryRT ? mRT->waterExclusion : mWaterExclusionMask; }
    // Optional pre-alpha depth snapshot for RLVa sphere post effect.
    LLRenderTarget              mRlvSphereDepth;
    // FSNameTagIgnoreAlpha: the main view's depth before alpha, given to the window for the UI
    // (name tags, floating text) so in-world alpha doesn't cut into them
    LLRenderTarget              mFSTagDepth;
    U32                         mFSTagDepthFrame = 0;

    static bool RenderShadowPCSS;          // Vulkanstorm ec84e25cfb9: PCSS soft shadows
    static F32 RenderShadowPCSSLightSize;  // Vulkanstorm ec84e25cfb9: PCSS light size multiplier

private:
    // pipeline.cpp's fork steps in allocating and releasing the screen and shadow targets
    // (fsrender/core/fspipeline.cpp). The allocations return false where the caller returns false.
    bool fsAllocateLightMap(U32 resX, U32 resY, S32 shadow_detail, bool ssao);   // allocateScreenBufferInternal
    void fsAllocateShadowBufferFullRes(U32 full_res_x, U32 full_res_y);          // allocateScreenBufferInternal
    bool fsAllocateRlvSphereDepth(U32 resX, U32 resY);                          // allocateScreenBufferInternal
    void fsAllocateSceneMap(U32 resX, U32 resY, GLuint screenFormat);           // allocateScreenBufferInternal, with SSR on
    void fsReleaseGLStages();                                                   // releaseGLBuffers
    void fsReleaseScreenBuffers();                                              // releaseScreenBuffers
    void fsReleaseSpotShadowState();                                            // releaseSpotShadowTargets
