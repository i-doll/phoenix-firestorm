/**
 * @file pipeline.h
 * @brief Rendering pipeline definitions
 *
 * $LicenseInfo:firstyear=2001&license=viewerlgpl$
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
 * $/LicenseInfo$
 */

#ifndef LL_PIPELINE_H
#define LL_PIPELINE_H

#include "llcamera.h"
#include "llerror.h"
#include "lldrawpool.h"
#include "llspatialpartition.h"
#include "m4math.h"
#include "llpointer.h"
#include "lldrawpoolalpha.h"
#include "lldrawpoolmaterials.h"
#include "llgl.h"
#include "lldrawable.h"
#include "llrendertarget.h"
#include "llreflectionmapmanager.h"
#include "llheroprobemanager.h"

#include <stack>

class LLViewerTexture;
class LLFace;
class LLViewerObject;
class LLTextureEntry;
class LLCullResult;
class LLVOAvatar;
class LLVOPartGroup;
class LLGLSLShader;
class LLDrawPoolAlpha;
class LLSettingsSky;

typedef enum e_avatar_skinning_method
{
    SKIN_METHOD_SOFTWARE,
    SKIN_METHOD_VERTEX_PROGRAM
} EAvatarSkinningMethod;

bool compute_min_max(LLMatrix4& box, LLVector2& min, LLVector2& max); // Shouldn't be defined here!
bool LLRayAABB(const LLVector3 &center, const LLVector3 &size, const LLVector3& origin, const LLVector3& dir, LLVector3 &coord, F32 epsilon = 0);
bool setup_hud_matrices(); // use whole screen to render hud
bool setup_hud_matrices(const LLRect& screen_region); // specify portion of screen (in pixels) to render hud attachments from (for picking)


extern LLTrace::BlockTimerStatHandle FTM_RENDER_GEOMETRY;
extern LLTrace::BlockTimerStatHandle FTM_RENDER_GRASS;
extern LLTrace::BlockTimerStatHandle FTM_RENDER_INVISIBLE;
extern LLTrace::BlockTimerStatHandle FTM_RENDER_SHINY;
extern LLTrace::BlockTimerStatHandle FTM_RENDER_SIMPLE;
extern LLTrace::BlockTimerStatHandle FTM_RENDER_TERRAIN;
extern LLTrace::BlockTimerStatHandle FTM_RENDER_TREES;
extern LLTrace::BlockTimerStatHandle FTM_RENDER_UI;
extern LLTrace::BlockTimerStatHandle FTM_RENDER_WATER;
extern LLTrace::BlockTimerStatHandle FTM_RENDER_WL_SKY;
extern LLTrace::BlockTimerStatHandle FTM_RENDER_ALPHA;
extern LLTrace::BlockTimerStatHandle FTM_RENDER_CHARACTERS;
extern LLTrace::BlockTimerStatHandle FTM_RENDER_BUMP;
extern LLTrace::BlockTimerStatHandle FTM_RENDER_MATERIALS;
extern LLTrace::BlockTimerStatHandle FTM_RENDER_FULLBRIGHT;
extern LLTrace::BlockTimerStatHandle FTM_RENDER_GLOW;
extern LLTrace::BlockTimerStatHandle FTM_STATESORT;
extern LLTrace::BlockTimerStatHandle FTM_PIPELINE;
extern LLTrace::BlockTimerStatHandle FTM_CLIENT_COPY;

extern LLTrace::BlockTimerStatHandle FTM_RENDER_UI_HUD;
extern LLTrace::BlockTimerStatHandle FTM_RENDER_UI_3D;
extern LLTrace::BlockTimerStatHandle FTM_RENDER_UI_2D;

class LLViewerCamera; // <FS:Trish/> render-architecture: LLPipeline::FSLightingFrame

class LLPipeline
// <FS:Trish>
{
// </FS:Trish>
    friend class FSPostChain; // <FS:Trish/> render-architecture: renderFinalize's stages (fsrender/post/fspostchain.h)
    // <FS:Trish> render-architecture 1c: renderDeferredLighting's stages (fsrender/lighting/pipeline_deferredlighting.cpp).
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
    // </FS:Trish>
    // <FS:Trish> render-architecture 1c: generateSunShadow's stages (fsrender/shadows/pipeline_sunshadow.cpp).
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
    // </FS:Trish>
public:
    LLPipeline();
    ~LLPipeline();

    void destroyGL();
    void restoreGL();
    void requestResizeScreenTexture(); // set flag only, no work, safer for callbacks...
    void requestResizeShadowTexture(); // set flag only, no work, safer for callbacks...

    void resizeScreenTexture();
    void resizeShadowTexture();

    void releaseGLBuffers();
    void releaseLUTBuffers();
    void releaseScreenBuffers();
    void releaseShadowBuffers();

    void createGLBuffers();
    void createLUTBuffers();

    //allocate the largest screen buffer possible up to resX, resY
    //returns true if full size buffer allocated, false if some other size is allocated
    bool allocateScreenBuffer(U32 resX, U32 resY);

    typedef enum {
        FBO_SUCCESS_FULLRES = 0,
        FBO_SUCCESS_LOWRES,
        FBO_FAILURE
    } eFBOStatus;

private:
    //implementation of above, wrapped for easy error handling
    eFBOStatus doAllocateScreenBuffer(U32 resX, U32 resY);
public:

    //attempt to allocate screen buffers at resX, resY
    //returns true if allocation successful, false otherwise
    bool allocateScreenBufferInternal(U32 resX, U32 resY);
    bool allocateShadowBuffer(U32 resX, U32 resY);

    // rebuild all LLVOVolume render batches
    void rebuildDrawInfo();
    // Rebuild all terrain
    void rebuildTerrain();

    // Clear LLFace mVertexBuffer pointers
    void resetVertexBuffers(LLDrawable* drawable);

    // perform a profile of the given avatar
    // if profile_attachments is true, run a profile for each attachment
    void profileAvatar(LLVOAvatar* avatar, bool profile_attachments = false);

    // generate an impostor for the given avatar
    //  preview_avatar - if true, a preview window render is being performed
    //  for_profile - if true, a profile is being performed, do not update actual impostor
    //  specific_attachment - specific attachment to profile, or nullptr to profile entire avatar
    void generateImpostor(LLVOAvatar* avatar, bool preview_avatar = false, bool for_profile = false, LLViewerObject* specific_attachment = nullptr);

    void bindScreenToTexture();
    void renderFinalize();
    void copyScreenSpaceReflections(LLRenderTarget* src, LLRenderTarget* dst);
    // <FS:Trish> GCP: screen-space reflections
    void buildHiZBuffer();
    void renderSSRTrace();
    void renderSSRAlpha();
    void renderSSRWater();
    void filterSSRBuffer();
    // </FS:Trish>
    void generateLuminance(LLRenderTarget* src, LLRenderTarget* dst);
    void generateExposure(LLRenderTarget* src, LLRenderTarget* dst, bool use_history = true);
    void getExposureRange(F32& exp_min, F32& exp_max); // <FS:Trish/>
    void setExposureAdaptation(LLGLSLShader* shader, F32& exp_min, F32& exp_max); // <FS:Trish/> Eye adaptation controls
    void tonemap(LLRenderTarget* src, LLRenderTarget* dst, bool gamma_correct);
    void gammaCorrect(LLRenderTarget* src, LLRenderTarget* dst);
    void generateGlow(LLRenderTarget* src);
    void applyCAS(LLRenderTarget* src, LLRenderTarget* dst);
    void applyFXAA(LLRenderTarget* src, LLRenderTarget* dst);
    void generateSMAABuffers(LLRenderTarget* src);
    void applySMAA(LLRenderTarget* src, LLRenderTarget* dst);
    void renderDoF(LLRenderTarget* src, LLRenderTarget* dst);
    void copyRenderTarget(LLRenderTarget* src, LLRenderTarget* dst);
    void combineGlow(LLRenderTarget* src, LLRenderTarget* dst);
    void visualizeBuffers(LLRenderTarget* src, LLRenderTarget* dst, U32 bufferIndex);

    void init();
    void cleanup();
    bool isInit() { return mInitialized; };

    /// @brief Get a draw pool from pool type (POOL_SIMPLE, POOL_MEDIA) and texture.
    /// @return Draw pool, or NULL if not found.
    LLDrawPool *findPool(const U32 pool_type, LLViewerTexture *tex0 = NULL);

    /// @brief Get a draw pool for faces of the appropriate type and texture.  Create if necessary.
    /// @return Always returns a draw pool.
    LLDrawPool *getPool(const U32 pool_type, LLViewerTexture *tex0 = NULL);

    /// @brief Figures out draw pool type from texture entry. Creates pool if necessary.
    static LLDrawPool* getPoolFromTE(const LLTextureEntry* te, LLViewerTexture* te_image);
    // <FS:Trish> fs_tint_opaque: FSRenderAvatarTintOpaqueAlpha, the face colour alpha counts as 1 (FSAvatarAlpha::tintOpaque)
    //static U32 getPoolTypeFromTE(const LLTextureEntry* te, LLViewerTexture* imagep);
    static U32 getPoolTypeFromTE(const LLTextureEntry* te, LLViewerTexture* imagep, bool fs_tint_opaque = false);
    // </FS:Trish>

    void         addPool(LLDrawPool *poolp);    // Only to be used by LLDrawPool classes for splitting pools!
    void         removePool( LLDrawPool* poolp );

    void         allocDrawable(LLViewerObject *obj);

    void         unlinkDrawable(LLDrawable*);

    static void removeMutedAVsLights(LLVOAvatar*);

    // Object related methods
    void        markVisible(LLDrawable *drawablep, LLCamera& camera);
    void        markOccluder(LLSpatialGroup* group);

    void        doOcclusion(LLCamera& camera);
    void        markNotCulled(LLSpatialGroup* group, LLCamera &camera);
    void        markMoved(LLDrawable *drawablep, bool damped_motion = false);
    void        markShift(LLDrawable *drawablep);
    void        markTextured(LLDrawable *drawablep);
    void        markGLRebuild(LLGLUpdate* glu);
    void        markRebuild(LLSpatialGroup* group);
    void        markRebuild(LLDrawable *drawablep, LLDrawable::EDrawableFlags flag = LLDrawable::REBUILD_ALL);
    void        markPartitionMove(LLDrawable* drawablep);
    void        markMeshDirty(LLSpatialGroup* group);

    //get the object between start and end that's closest to start.
    LLViewerObject* lineSegmentIntersectInWorld(const LLVector4a& start, const LLVector4a& end,
                                                bool pick_transparent,
                                                bool pick_rigged,
                                                bool pick_unselectable,
                                                bool pick_reflection_probe,
                                                S32* face_hit,                          // return the face hit
                                                S32* gltf_node_hit = nullptr,           // return the gltf node hit
                                                S32* gltf_primitive_hit = nullptr,      // return the gltf primitive hit
                                                LLVector4a* intersection = NULL,         // return the intersection point
                                                LLVector2* tex_coord = NULL,            // return the texture coordinates of the intersection point
                                                LLVector4a* normal = NULL,               // return the surface normal at the intersection point
                                                LLVector4a* tangent = NULL             // return the surface tangent at the intersection point
        );

    //get the closest particle to start between start and end, returns the LLVOPartGroup and particle index
    LLVOPartGroup* lineSegmentIntersectParticle(const LLVector4a& start, const LLVector4a& end, LLVector4a* intersection,
                                                        S32* face_hit);


    LLViewerObject* lineSegmentIntersectInHUD(const LLVector4a& start, const LLVector4a& end,
                                              bool pick_transparent,
                                              S32* face_hit,                          // return the face hit
                                              LLVector4a* intersection = NULL,         // return the intersection point
                                              LLVector2* tex_coord = NULL,            // return the texture coordinates of the intersection point
                                              LLVector4a* normal = NULL,               // return the surface normal at the intersection point
                                              LLVector4a* tangent = NULL             // return the surface tangent at the intersection point
        );

    // Something about these textures has changed.  Dirty them.
    void        dirtyPoolObjectTextures(const std::set<LLViewerFetchedTexture*>& textures);

    void        resetDrawOrders();

    U32         addObject(LLViewerObject *obj);

    void        enableShadows(const bool enable_shadows);
    void        releaseSpotShadowTargets();
    void        releaseSunShadowTargets();
    void        releaseSunShadowTarget(U32 index);

    bool        shadersLoaded();
    bool        canUseWindLightShaders() const;
    bool        canUseAntiAliasing() const;

    // phases
    void resetFrameStats();

    void updateMoveDampedAsync(LLDrawable* drawablep);
    void updateMoveNormalAsync(LLDrawable* drawablep);
    void updateMovedList(LLDrawable::drawable_vector_t& move_list);
    void updateMove();
    bool visibleObjectsInFrustum(LLCamera& camera);
    bool getVisibleExtents(LLCamera& camera, LLVector3 &min, LLVector3& max);
    bool getVisiblePointCloud(LLCamera& camera, LLVector3 &min, LLVector3& max, std::vector<LLVector3>& fp, LLVector3 light_dir = LLVector3(0,0,0));
    // <FS:Trish> FSPerfShadowPointCloudFromCull: shadow receiver bounds taken once per sun shadow update from the camera cull
    void gatherShadowReceiverBounds();
    bool getCulledVisibleExtents(LLCamera& camera, LLVector3& min, LLVector3& max);
    std::vector<LLVector4a> mShadowReceiverBounds;  // per group: object bounds center, size, extents min, max
    bool mUseShadowReceiverBounds = false;
    // </FS:Trish>
    // <FS:Trish> FSPerfShadowMergedBatches: the untextured opaque shadow batches of every pass type in one
    // list, sorted by model matrix and vertex buffer, contiguous index ranges drawn with one call
    bool fsRenderShadowOpaqueBatches(const U32* types, U32 type_count);
    bool fsRenderShadowGLTFOpaque();    // opaque GLTF casters the same way, false when that path is off
    U32  fsDrawShadowOpaqueList(std::vector<LLDrawInfo*>& batches, bool merged, bool gpu_driven);
    void fsCountShadowDraws(U32 batches, U32 draws);
    // </FS:Trish>
    // <FS:Trish> FSPerfGPUDrivenShadowAlpha (fsgpudrivenshadowalpha.cpp): the non-rigged alpha tested casters of
    // a shadow pass type that the multi-draw path can take wait for fsGDDShadowAlphaFlush, the rest are drawn here
    void fsRenderShadowAlphaBatches(U32 kind, U32 type, F32 fixed_cutoff);
    void fsRenderShadowGLTFAlphaMask();
    // </FS:Trish>
    // <FS:Trish> FSPerfShadowStaticCache: static casters of the far sun cascades kept in a depth target of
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
    // </FS:Trish>
    // <FS:Trish> FSPerfShadowSinglePass (fsshadowsinglepass.cpp): the sun cascades record their opaque and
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
    // </FS:Trish>
    // <FS:Trish> FSPerfShadowSharedStateSort: with RenderShadowCullMode 1, the sun cascades' state sort runs
    // once over the union cull; each cascade then only takes its groups' draw infos and marks its drawables
    bool                    mFSShadowSharedSort = false;    // the sun cascade loop uses the shared sort
    void fsShadowSharedSortBegin(LLCamera& camera, LLCullResult& union_result);
    void fsShadowSharedSortCascade(LLCamera& camera, LLCullResult& result);
    void fsShadowSharedSortEnd();
    // </FS:Trish>
    // <FS:Trish> FSPerfParallelShadowCull (fsparallelcull.cpp): the sun cascade loop sets every cascade up and
    // defers its draw, then the cascades' octree culls run on worker threads and the deferred draws follow
    bool                    mFSParallelCullActive = false;
    void fsParallelShadowCullBegin(bool have_union_cull);
    bool fsParallelShadowCullDefer(S32 cascade, LLCamera& shadow_cam, F32 min_texel_size);
    void fsParallelShadowCullFlush();
    // ...and a projector's shadow camera, in place of updateCull's region loop. False when the serial loop should run.
    bool fsParallelSpotShadowCull(LLCamera& camera, LLCullResult& result, bool avatars_only);
    // FSPerfSpotShadowSplit: whether a shadow pass leaves partition i out of its cull (mFSShadowParts)
    bool fsShadowPassSkipsPartition(U32 i) const;
    // </FS:Trish>
    // <FS:Trish> FSPerfParallelMainCull (fsparallelcull.cpp): updateCull's region and partition walks on worker
    // threads, their side effects committed afterwards in the serial order. False when the serial loop should run.
    bool fsParallelMainCull(LLCamera& camera, LLCullResult& result, bool hud_attachments, bool avatars_only);
    // </FS:Trish>

    // Populate given LLCullResult with results of a frustum cull of the entire scene against the given LLCamera
    void updateCull(LLCamera& camera, LLCullResult& result, bool hud_attachments = false);
    void createObjects(F32 max_dtime);
    void createObject(LLViewerObject* vobj);
    void processPartitionQ();
    void updateGeom(F32 max_dtime);
    void updateGL();
    void rebuildPriorityGroups();
    void rebuildGroups();
    void clearRebuildGroups();
    void clearRebuildDrawables();

    //calculate pixel area of given box from vantage point of given camera
    static F32 calcPixelArea(LLVector3 center, LLVector3 size, LLCamera& camera);
    static F32 calcPixelArea(const LLVector4a& center, const LLVector4a& size, LLCamera &camera);

    void stateSort(LLCamera& camera, LLCullResult& result);
    void stateSort(LLSpatialGroup* group, LLCamera& camera);
    void stateSort(LLSpatialBridge* bridge, LLCamera& camera, bool fov_changed = false);
    void stateSort(LLDrawable* drawablep, LLCamera& camera);
    void postSort(LLCamera& camera);
    bool postSortBuildRenderMapParallel(LLCamera& camera); // <FS:Trish/> FSPerfParallelPostSort

    void forAllVisibleDrawables(void (*func)(LLDrawable*));

    void renderObjects(U32 type, bool texture = true, bool batch_texture = false, bool rigged = false);
    void renderGLTFObjects(U32 type, bool texture = true, bool rigged = false);

    void renderAlphaObjects(bool rigged = false);
    void renderFocusPoint(); // <FS:Beq/> FIRE-32023 Add focus point rendering
    void renderMaskedObjects(U32 type, bool texture = true, bool batch_texture = false, bool rigged = false);
    void renderFullbrightMaskedObjects(U32 type, bool texture = true, bool batch_texture = false, bool rigged = false);

    void renderGroups(LLRenderPass* pass, U32 type, bool texture);
    void renderRiggedGroups(LLRenderPass* pass, U32 type, bool texture);

    void grabReferences(LLCullResult& result);
    void clearReferences();

    //check references will assert that there are no references in sCullResult to the provided data
    void checkReferences(LLFace* face);
    void checkReferences(LLDrawable* drawable);
    void checkReferences(LLDrawInfo* draw_info);
    void checkReferences(LLSpatialGroup* group);

    void renderGeomDeferred(LLCamera& camera, bool do_occlusion = false);
    void renderGeomPostDeferred(LLCamera& camera);
    void renderGeomShadow(LLCamera& camera);
    // <FS:Trish>
    // void bindLightFunc(LLGLSLShader& shader);
    void bindBrdfLut(LLGLSLShader& shader);
    // </FS:Trish>

    // bind shadow maps
    // if setup is true, wil lset texture compare mode function and filtering options
    void bindShadowMaps(LLGLSLShader& shader);
    void bindShadowDepthFetch(LLGLSLShader& shader, bool bind); // <FS:Trish/> Vulkanstorm aeb07d7666a: PCSS raw depth units
    // <FS:Trish> fs_uniforms_set: this program already got the pass's probe and SSR uniforms
    // (they don't change within a pass); only its textures are bound again, other programs having
    // put theirs on the same units meanwhile
    //void bindDeferredShaderFast(LLGLSLShader& shader);
    void bindDeferredShaderFast(LLGLSLShader& shader, bool fs_uniforms_set = false);
    bool mFSPassUniformsSet = false;    // bindReflectionProbes: skip the uniforms, bind the textures
    // </FS:Trish>
    void bindDeferredShader(LLGLSLShader& shader, LLRenderTarget* light_target = nullptr, LLRenderTarget* depth_target = nullptr);
    // <FS:Trish> fs_rank false: the light was ranked for the shadow slots already (FSPerfBatchedSpotLights)
    //void setupSpotLight(LLGLSLShader& shader, LLDrawable* drawablep);
    void setupSpotLight(LLGLSLShader& shader, LLDrawable* drawablep, bool fs_rank = true);
    void fsRankSpotShadowCandidate(LLDrawable* drawablep);     // setupSpotLight's shadow slot ranking
    bool fsHasSpotShadowSlot(const LLDrawable* drawablep) const; // in mShadowSpotLight[0, fsSpotShadowCount())
    // </FS:Trish>

    void unbindDeferredShader(LLGLSLShader& shader);

    // set env_mat parameter in given shader
    void setEnvMat(LLGLSLShader& shader);

    void bindReflectionProbes(LLGLSLShader& shader);
    void unbindReflectionProbes(LLGLSLShader& shader);

    void renderDeferredLighting();

    // apply atmospheric haze based on contents of color and depth buffer
    // should be called just before rendering water when camera is under water
    // and just before rendering alpha when camera is above water
    void doAtmospherics();

    // apply water haze based on contents of color and depth buffer
    // should be called just before rendering pre-water alpha objects
    void doWaterHaze();

    // Generate the water exclusion surface mask.
    void doWaterExclusionMask();

    void postDeferredGammaCorrect(LLRenderTarget* screen_target);

    void generateSunShadow(LLCamera& camera);
    // <FS:Trish> Reflection probe faces share two sun cascades fitted around the probe instead of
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
    // </FS:Trish>
    LLRenderTarget* getSunShadowTarget(U32 i);
    LLRenderTarget* getSpotShadowTarget(U32 i);
    // <FS:Trish> FSRenderVolumetricFog: the drawables of the local lights near the camera (mNearbyLights), nearest first
    void fsGetNearbyLights(std::vector<LLDrawable*>& out) const;
    // </FS:Trish>

    void renderHighlight(const LLViewerObject* obj, F32 fade);

    // <FS:Trish>
    // void renderShadow(const glm::mat4& view, const glm::mat4& proj, LLCamera& camera, LLCullResult& result, bool depth_clamp);
    void renderShadow(const glm::mat4& view, const glm::mat4& proj, LLCamera& camera, LLCullResult& result, bool depth_clamp, bool do_cull = true);
    // </FS:Trish>
    void renderSelectedFaces(const LLColor4& color);
    void renderHighlights();
    bool renderVignette(LLRenderTarget* src, LLRenderTarget* dst);
    bool renderSnapshotFrame(LLRenderTarget* src, LLRenderTarget* dst); // <FS:Beq/> Add snapshot frame rendering
    void renderSnapshotGuidesOverlay(); // <FS:Beq/> Add snapshot composition guide rendering
    void renderDebug();
    void renderPhysicsDisplay();

    void rebuildPools(); // Rebuild pools

    void findReferences(LLDrawable *drawablep); // Find the lists which have references to this object
    bool verify();                      // Verify that all data in the pipeline is "correct"

    S32  getLightCount() const { return static_cast<S32>(mLights.size()); }
    const LLDrawable::ordered_drawable_set_t& getLights() const { return mLights; } // <FS:Trish/> probe light signatures

    void calcNearbyLights(LLCamera& camera);
    void setupHWLights();
    void setupAvatarLights(bool for_edit = false);
    void enableLights(U32 mask);
    void enableLightsDynamic();
    void enableLightsAvatar();
    void enableLightsPreview();
    void enableLightsAvatarEdit(const LLColor4& color);
    void enableLightsFullbright();
    void disableLights();

    void shiftObjects(const LLVector3 &offset);

    void setLight(LLDrawable *drawablep, bool is_light);

    bool hasRenderBatches(const U32 type) const;
    LLCullResult::drawinfo_iterator beginRenderMap(U32 type);
    LLCullResult::drawinfo_iterator endRenderMap(U32 type);
    LLCullResult::sg_iterator beginAlphaGroups();
    LLCullResult::sg_iterator endAlphaGroups();
    LLCullResult::sg_iterator beginRiggedAlphaGroups();
    LLCullResult::sg_iterator endRiggedAlphaGroups();

    void addTrianglesDrawn(S32 index_count);
    void recordTrianglesDrawn();

    bool hasRenderDebugFeatureMask(const U32 mask) const    { return bool(mRenderDebugFeatureMask & mask); }
    bool hasRenderDebugMask(const U64 mask) const           { return bool(mRenderDebugMask & mask); }
    void setAllRenderDebugFeatures() { mRenderDebugFeatureMask = 0xffffffff; }
    void clearAllRenderDebugFeatures() { mRenderDebugFeatureMask = 0x0; }
    void setAllRenderDebugDisplays() { mRenderDebugMask = 0xffffffffffffffff; }
    void clearAllRenderDebugDisplays() { mRenderDebugMask = 0x0; }

    bool hasRenderType(const U32 type) const;
    bool hasAnyRenderType(const U32 type, ...) const;

    static bool isWaterClip();

    void setRenderTypeMask(U32 type, ...);
    // This is equivalent to 'setRenderTypeMask'
    //void orRenderTypeMask(U32 type, ...);
    void andRenderTypeMask(U32 type, ...);
    void clearRenderTypeMask(U32 type, ...);
    void setAllRenderTypes();
    void clearAllRenderTypes();

    void pushRenderTypeMask();
    void popRenderTypeMask();

    void pushRenderDebugFeatureMask();
    void popRenderDebugFeatureMask();

    static void toggleRenderType(U32 type);

    // For UI control of render features
    static bool hasRenderTypeControl(U32 data);
    static void toggleRenderDebug(U64 data);
    static void toggleRenderDebugFeature(U32 data);
    static void toggleRenderTypeControl(U32 data);
    static bool toggleRenderTypeControlNegated(S32 data);
    static bool toggleRenderDebugControl(U64 data);
    static bool toggleRenderDebugFeatureControl(U32 data);
    static void setRenderDebugFeatureControl(U32 bit, bool value);

    static void setRenderParticleBeacons(bool val);
    static void toggleRenderParticleBeacons();
    static bool getRenderParticleBeacons();

    static void setRenderSoundBeacons(bool val);
    static void toggleRenderSoundBeacons();
    static bool getRenderSoundBeacons();

    // <FS:PP> FIRE-33085 Region corner markers
    static void setRenderRegionCornerBeacons(bool val);
    static void toggleRenderRegionCornerBeacons();
    static bool getRenderRegionCornerBeacons();
    // </FS:PP>

    static void setRenderMOAPBeacons(bool val);
    static void toggleRenderMOAPBeacons();
    static bool getRenderMOAPBeacons();

    static void setRenderPhysicalBeacons(bool val);
    static void toggleRenderPhysicalBeacons();
    static bool getRenderPhysicalBeacons();

    static void setRenderScriptedBeacons(bool val);
    static void toggleRenderScriptedBeacons();
    static bool getRenderScriptedBeacons();

    static void setRenderScriptedTouchBeacons(bool val);
    static void toggleRenderScriptedTouchBeacons();
    static bool getRenderScriptedTouchBeacons();

    static void setRenderBeacons(bool val);
    static void toggleRenderBeacons();
    static bool getRenderBeacons();

    static void setRenderHighlights(bool val);
    static void toggleRenderHighlights();
    static bool getRenderHighlights();
    static void setRenderHighlightTextureChannel(LLRender::eTexIndex channel); // sets which UV setup to display in highlight overlay

    static void updateRenderTransparentWater();
    static void refreshCachedSettings();

    void addDebugBlip(const LLVector3& position, const LLColor4& color);

    void hidePermanentObjects( std::vector<U32>& restoreList );
    void restorePermanentObjects( const std::vector<U32>& restoreList );
    void skipRenderingOfTerrain( bool flag );
    void hideObject( const LLUUID& id );
    void restoreHiddenObject( const LLUUID& id );
    void handleShadowDetailChanged();

    LLReflectionMapManager mReflectionMapManager;
    LLHeroProbeManager mHeroProbeManager;

private:
    void unloadShaders();
    void addToQuickLookup( LLDrawPool* new_poolp );
    void removeFromQuickLookup( LLDrawPool* poolp );
    bool updateDrawableGeom(LLDrawable* drawable);
    void assertInitializedDoError();
    bool assertInitialized() { const bool is_init = isInit(); if (!is_init) assertInitializedDoError(); return is_init; };
    void connectRefreshCachedSettingsSafe(const std::string name);
    void hideDrawable( LLDrawable *pDrawable );
    void unhideDrawable( LLDrawable *pDrawable );
    void skipRenderingShadows();

    // <FS:Ansariel> Reset VB during TP
    void initDeferredVB();

public:
    enum {GPU_CLASS_MAX = 3 };

    enum LLRenderTypeMask
    {
        // Following are pool types (some are also object types)
        RENDER_TYPE_SKY                         = LLDrawPool::POOL_SKY,
        RENDER_TYPE_WL_SKY                      = LLDrawPool::POOL_WL_SKY,
        RENDER_TYPE_TERRAIN                     = LLDrawPool::POOL_TERRAIN,
        RENDER_TYPE_SIMPLE                      = LLDrawPool::POOL_SIMPLE,
        RENDER_TYPE_GRASS                       = LLDrawPool::POOL_GRASS,
        RENDER_TYPE_ALPHA_MASK                  = LLDrawPool::POOL_ALPHA_MASK,
        RENDER_TYPE_FULLBRIGHT_ALPHA_MASK       = LLDrawPool::POOL_FULLBRIGHT_ALPHA_MASK,
        RENDER_TYPE_FULLBRIGHT                  = LLDrawPool::POOL_FULLBRIGHT,
        RENDER_TYPE_BUMP                        = LLDrawPool::POOL_BUMP,
        RENDER_TYPE_MATERIALS                   = LLDrawPool::POOL_MATERIALS,
        RENDER_TYPE_AVATAR                      = LLDrawPool::POOL_AVATAR,
        RENDER_TYPE_CONTROL_AV                  = LLDrawPool::POOL_CONTROL_AV, // Animesh
        RENDER_TYPE_TREE                        = LLDrawPool::POOL_TREE,
        RENDER_TYPE_WATEREXCLUSION              = LLDrawPool::POOL_WATEREXCLUSION,
        RENDER_TYPE_VOIDWATER                   = LLDrawPool::POOL_VOIDWATER,
        RENDER_TYPE_WATER                       = LLDrawPool::POOL_WATER,
        RENDER_TYPE_GLTF_PBR                    = LLDrawPool::POOL_GLTF_PBR,
        RENDER_TYPE_GLTF_PBR_ALPHA_MASK         = LLDrawPool::POOL_GLTF_PBR_ALPHA_MASK,
        RENDER_TYPE_ALPHA                       = LLDrawPool::POOL_ALPHA,
        RENDER_TYPE_ALPHA_PRE_WATER             = LLDrawPool::POOL_ALPHA_PRE_WATER,
        RENDER_TYPE_ALPHA_POST_WATER            = LLDrawPool::POOL_ALPHA_POST_WATER,
        RENDER_TYPE_GLOW                        = LLDrawPool::POOL_GLOW,
        RENDER_TYPE_PASS_SIMPLE                 = LLRenderPass::PASS_SIMPLE,
        RENDER_TYPE_PASS_SIMPLE_RIGGED = LLRenderPass::PASS_SIMPLE_RIGGED,
        RENDER_TYPE_PASS_GRASS                  = LLRenderPass::PASS_GRASS,
        RENDER_TYPE_PASS_FULLBRIGHT             = LLRenderPass::PASS_FULLBRIGHT,
        RENDER_TYPE_PASS_FULLBRIGHT_RIGGED = LLRenderPass::PASS_FULLBRIGHT_RIGGED,
        RENDER_TYPE_PASS_INVISIBLE              = LLRenderPass::PASS_INVISIBLE,
        RENDER_TYPE_PASS_INVISIBLE_RIGGED = LLRenderPass::PASS_INVISIBLE_RIGGED,
        RENDER_TYPE_PASS_INVISI_SHINY           = LLRenderPass::PASS_INVISI_SHINY,
        RENDER_TYPE_PASS_INVISI_SHINY_RIGGED = LLRenderPass::PASS_INVISI_SHINY_RIGGED,
        RENDER_TYPE_PASS_FULLBRIGHT_SHINY       = LLRenderPass::PASS_FULLBRIGHT_SHINY,
        RENDER_TYPE_PASS_FULLBRIGHT_SHINY_RIGGED = LLRenderPass::PASS_FULLBRIGHT_SHINY_RIGGED,
        RENDER_TYPE_PASS_SHINY                  = LLRenderPass::PASS_SHINY,
        RENDER_TYPE_PASS_SHINY_RIGGED = LLRenderPass::PASS_SHINY_RIGGED,
        RENDER_TYPE_PASS_BUMP                   = LLRenderPass::PASS_BUMP,
        RENDER_TYPE_PASS_BUMP_RIGGED = LLRenderPass::PASS_BUMP_RIGGED,
        RENDER_TYPE_PASS_POST_BUMP              = LLRenderPass::PASS_POST_BUMP,
        RENDER_TYPE_PASS_POST_BUMP_RIGGED = LLRenderPass::PASS_POST_BUMP_RIGGED,
        RENDER_TYPE_PASS_GLOW                   = LLRenderPass::PASS_GLOW,
        RENDER_TYPE_PASS_GLOW_RIGGED = LLRenderPass::PASS_GLOW_RIGGED,
        RENDER_TYPE_PASS_GLTF_GLOW = LLRenderPass::PASS_GLTF_GLOW,
        RENDER_TYPE_PASS_GLTF_GLOW_RIGGED = LLRenderPass::PASS_GLTF_GLOW_RIGGED,
        RENDER_TYPE_PASS_ALPHA                  = LLRenderPass::PASS_ALPHA,
        RENDER_TYPE_PASS_ALPHA_MASK             = LLRenderPass::PASS_ALPHA_MASK,
        RENDER_TYPE_PASS_ALPHA_MASK_RIGGED = LLRenderPass::PASS_ALPHA_MASK_RIGGED,
        RENDER_TYPE_PASS_FULLBRIGHT_ALPHA_MASK  = LLRenderPass::PASS_FULLBRIGHT_ALPHA_MASK,
        RENDER_TYPE_PASS_FULLBRIGHT_ALPHA_MASK_RIGGED = LLRenderPass::PASS_FULLBRIGHT_ALPHA_MASK_RIGGED,
        RENDER_TYPE_PASS_MATERIAL               = LLRenderPass::PASS_MATERIAL,
        RENDER_TYPE_PASS_MATERIAL_RIGGED = LLRenderPass::PASS_MATERIAL_RIGGED,
        RENDER_TYPE_PASS_MATERIAL_ALPHA         = LLRenderPass::PASS_MATERIAL_ALPHA,
        RENDER_TYPE_PASS_MATERIAL_ALPHA_RIGGED = LLRenderPass::PASS_MATERIAL_ALPHA_RIGGED,
        RENDER_TYPE_PASS_MATERIAL_ALPHA_MASK    = LLRenderPass::PASS_MATERIAL_ALPHA_MASK,
        RENDER_TYPE_PASS_MATERIAL_ALPHA_MASK_RIGGED = LLRenderPass::PASS_MATERIAL_ALPHA_MASK_RIGGED,
        RENDER_TYPE_PASS_MATERIAL_ALPHA_EMISSIVE= LLRenderPass::PASS_MATERIAL_ALPHA_EMISSIVE,
        RENDER_TYPE_PASS_MATERIAL_ALPHA_EMISSIVE_RIGGED = LLRenderPass::PASS_MATERIAL_ALPHA_EMISSIVE_RIGGED,
        RENDER_TYPE_PASS_SPECMAP                = LLRenderPass::PASS_SPECMAP,
        RENDER_TYPE_PASS_SPECMAP_RIGGED = LLRenderPass::PASS_SPECMAP_RIGGED,
        RENDER_TYPE_PASS_SPECMAP_BLEND          = LLRenderPass::PASS_SPECMAP_BLEND,
        RENDER_TYPE_PASS_SPECMAP_BLEND_RIGGED = LLRenderPass::PASS_SPECMAP_BLEND_RIGGED,
        RENDER_TYPE_PASS_SPECMAP_MASK           = LLRenderPass::PASS_SPECMAP_MASK,
        RENDER_TYPE_PASS_SPECMAP_MASK_RIGGED = LLRenderPass::PASS_SPECMAP_MASK_RIGGED,
        RENDER_TYPE_PASS_SPECMAP_EMISSIVE       = LLRenderPass::PASS_SPECMAP_EMISSIVE,
        RENDER_TYPE_PASS_SPECMAP_EMISSIVE_RIGGED = LLRenderPass::PASS_SPECMAP_EMISSIVE_RIGGED,
        RENDER_TYPE_PASS_NORMMAP                = LLRenderPass::PASS_NORMMAP,
        RENDER_TYPE_PASS_NORMMAP_RIGGED = LLRenderPass::PASS_NORMMAP_RIGGED,
        RENDER_TYPE_PASS_NORMMAP_BLEND          = LLRenderPass::PASS_NORMMAP_BLEND,
        RENDER_TYPE_PASS_NORMMAP_BLEND_RIGGED = LLRenderPass::PASS_NORMMAP_BLEND_RIGGED,
        RENDER_TYPE_PASS_NORMMAP_MASK           = LLRenderPass::PASS_NORMMAP_MASK,
        RENDER_TYPE_PASS_NORMMAP_MASK_RIGGED = LLRenderPass::PASS_NORMMAP_MASK_RIGGED,
        RENDER_TYPE_PASS_NORMMAP_EMISSIVE       = LLRenderPass::PASS_NORMMAP_EMISSIVE,
        RENDER_TYPE_PASS_NORMMAP_EMISSIVE_RIGGED = LLRenderPass::PASS_NORMMAP_EMISSIVE_RIGGED,
        RENDER_TYPE_PASS_NORMSPEC               = LLRenderPass::PASS_NORMSPEC,
        RENDER_TYPE_PASS_NORMSPEC_RIGGED = LLRenderPass::PASS_NORMSPEC_RIGGED,
        RENDER_TYPE_PASS_NORMSPEC_BLEND         = LLRenderPass::PASS_NORMSPEC_BLEND,
        RENDER_TYPE_PASS_NORMSPEC_BLEND_RIGGED = LLRenderPass::PASS_NORMSPEC_BLEND_RIGGED,
        RENDER_TYPE_PASS_NORMSPEC_MASK          = LLRenderPass::PASS_NORMSPEC_MASK,
        RENDER_TYPE_PASS_NORMSPEC_MASK_RIGGED = LLRenderPass::PASS_NORMSPEC_MASK_RIGGED,
        RENDER_TYPE_PASS_NORMSPEC_EMISSIVE      = LLRenderPass::PASS_NORMSPEC_EMISSIVE,
        RENDER_TYPE_PASS_NORMSPEC_EMISSIVE_RIGGED = LLRenderPass::PASS_NORMSPEC_EMISSIVE_RIGGED,
        RENDER_TYPE_PASS_GLTF_PBR                 = LLRenderPass::PASS_GLTF_PBR,
        RENDER_TYPE_PASS_GLTF_PBR_RIGGED         = LLRenderPass::PASS_GLTF_PBR_RIGGED,
        RENDER_TYPE_PASS_GLTF_PBR_ALPHA_MASK        = LLRenderPass::PASS_GLTF_PBR_ALPHA_MASK,
        RENDER_TYPE_PASS_GLTF_PBR_ALPHA_MASK_RIGGED = LLRenderPass::PASS_GLTF_PBR_ALPHA_MASK_RIGGED,
        // Following are object types (only used in drawable mRenderType)
        RENDER_TYPE_HUD = LLRenderPass::NUM_RENDER_TYPES,
        RENDER_TYPE_VOLUME,
        RENDER_TYPE_PARTICLES,
        RENDER_TYPE_CLOUDS,
        RENDER_TYPE_HUD_PARTICLES,
        NUM_RENDER_TYPES,
        END_RENDER_TYPES = NUM_RENDER_TYPES
    };

    enum LLRenderDebugFeatureMask
    {
        RENDER_DEBUG_FEATURE_UI                 = 0x0001,
        RENDER_DEBUG_FEATURE_SELECTED           = 0x0002,
        RENDER_DEBUG_FEATURE_HIGHLIGHTED        = 0x0004,
        RENDER_DEBUG_FEATURE_DYNAMIC_TEXTURES   = 0x0008,
//      RENDER_DEBUG_FEATURE_HW_LIGHTING        = 0x0010,
        RENDER_DEBUG_FEATURE_FLEXIBLE           = 0x0010,
        RENDER_DEBUG_FEATURE_FOG                = 0x0020,
        RENDER_DEBUG_FEATURE_FR_INFO            = 0x0080,
        RENDER_DEBUG_FEATURE_FOOT_SHADOWS       = 0x0100,
    };

    enum LLRenderDebugMask: U64
    {
        RENDER_DEBUG_COMPOSITION        =  0x00000001,
        RENDER_DEBUG_VERIFY             =  0x00000002,
        RENDER_DEBUG_BBOXES             =  0x00000004,
        RENDER_DEBUG_OCTREE             =  0x00000008,
        RENDER_DEBUG_WIND_VECTORS       =  0x00000010,
        RENDER_DEBUG_OCCLUSION          =  0x00000020,
        RENDER_DEBUG_POINTS             =  0x00000040,
        RENDER_DEBUG_TEXTURE_PRIORITY   =  0x00000080,
        RENDER_DEBUG_TEXTURE_AREA       =  0x00000100,
        RENDER_DEBUG_FACE_AREA          =  0x00000200,
        RENDER_DEBUG_PARTICLES          =  0x00000400,
        RENDER_DEBUG_GLOW               =  0x00000800, // not used
        RENDER_DEBUG_TEXTURE_ANIM       =  0x00001000,
        RENDER_DEBUG_LIGHTS             =  0x00002000,
        RENDER_DEBUG_BATCH_SIZE         =  0x00004000,
        RENDER_DEBUG_ALPHA_BINS         =  0x00008000, // not used
        RENDER_DEBUG_RAYCAST            =  0x00010000,
        RENDER_DEBUG_AVATAR_DRAW_INFO   =  0x00020000,
        RENDER_DEBUG_SHADOW_FRUSTA      =  0x00040000,
        RENDER_DEBUG_SCULPTED           =  0x00080000,
        RENDER_DEBUG_AVATAR_VOLUME      =  0x00100000,
        RENDER_DEBUG_AVATAR_JOINTS      =  0x00200000,
        RENDER_DEBUG_AGENT_TARGET       =  0x00800000,
        RENDER_DEBUG_UPDATE_TYPE        =  0x01000000,
        RENDER_DEBUG_PHYSICS_SHAPES     =  0x02000000,
        RENDER_DEBUG_NORMALS            =  0x04000000,
        RENDER_DEBUG_LOD_INFO           =  0x08000000,
        RENDER_DEBUG_NODES              =  0x20000000,
        RENDER_DEBUG_TEXEL_DENSITY      =  0x40000000,
        RENDER_DEBUG_TRIANGLE_COUNT     =  0x80000000,
        RENDER_DEBUG_IMPOSTORS          = 0x100000000,
        RENDER_DEBUG_REFLECTION_PROBES  = 0x200000000,
        RENDER_DEBUG_PROBE_UPDATES      = 0x400000000,
        RENDER_DEBUG_TEXTURE_SIZE       = 0x800000000
    };

public:

    LLSpatialPartition* getSpatialPartition(LLViewerObject* vobj);

    void updateCamera(bool reset = false);

    LLVector3               mFlyCamPosition;
    LLQuaternion            mFlyCamRotation;

    bool                     mBackfaceCull;
    S32                      mMatrixOpCount;
    S32                      mTextureMatrixOps;
    S32                      mNumVisibleNodes;

    S32                      mDebugTextureUploadCost;
    S32                      mDebugSculptUploadCost;
    S32                      mDebugMeshUploadCost;

    S32                      mNumVisibleFaces;

    S32                     mPoissonOffset;

    static S32              sCompiles;

    static bool             sShowHUDAttachments;
    static bool             sForceOldBakedUpload; // If true will not use capabilities to upload baked textures.
    static S32              sUseOcclusion;  // 0 = no occlusion, 1 = read only, 2 = read/write
    static bool             sAutoMaskAlphaDeferred;
    static bool             sAutoMaskAlphaNonDeferred;
    static bool             sRenderTransparentWater;
    static bool             sBakeSunlight;
    static bool             sNoAlpha;
    static bool             sUseFarClip;
    static bool             sShadowRender;
    // <FS:Trish> Smallest caster size, in meters, worth drawing into the shadow map being
    // culled (0 = no limit), see RenderShadowMinCasterTexels
    static F32              sShadowMinCasterSize;
    static bool             isShadowCasterTooSmall(LLSpatialGroup* group, F32 min_size);
    // </FS:Trish>
    static bool             sDynamicLOD;
    static bool             sPickAvatar;
    static bool             sReflectionRender;
    static bool             sDistortionRender;
    static bool             sImpostorRender;
    static bool             sImpostorRenderAlphaDepthPass;
    static bool             sShowJellyDollAsImpostor;
    static bool             sUnderWaterRender;
    static bool             sRenderGlow;
    static bool             sTextureBindTest;
    static bool             sRenderAttachedLights;
    static bool             sRenderAttachedParticles;
    static bool             sRenderDeferred;
    static bool             sReflectionProbesEnabled;
    // <FS:Beq> [FIRE-35070] Address gradual slowdown issue
    static S32              sReflectionProbeLevel;
    // </FS:Beq>
    static S32              sVisibleLightCount;
    static bool             sRenderingHUDs;
    static F32              sDistortionWaterClipPlaneMargin;
    static F32              sVolumeSAFrame;

    static bool             sRenderParticles; // <FS:LO> flag to hold correct, user selected, status of particles
// [SL:KB] - Patch: Render-TextureToggle (Catznip-4.0)
    static bool             sRenderTextures;
// [/SL:KB]
    static LLVector3        sLastFocusPoint;// <FS:Beq/> FIRE-16728 focus point lock & free focus DoF 
    static bool             sDoFEnabled;// <FS:Beq/> FIRE-32023 focus point render 
    static LLTrace::EventStatHandle<S64> sStatBatchSize;

    class RenderTargetPack
    {
    public:
        U32                     width = 0;
        U32                     height = 0;

        //screen texture
        LLRenderTarget          screen;
        LLRenderTarget          deferredScreen;
        LLRenderTarget          deferredLight;
        // <FS:Trish> Shadow/SSAO light map, four [0,1] terms so 8 bit is plenty. deferredLight stays
        // HDR for the tonemap -> CAS intermediate and DoF.
        LLRenderTarget          lightMap;
        // Water scratch targets sized to the pack, only allocated for mAuxillaryRT (reflection probes),
        // probe faces were stretch blitted into the full screen mWaterDis three times per face
        LLRenderTarget          waterDis;
        LLRenderTarget          waterExclusion;
        // </FS:Trish>
        LLRenderTarget          fsGTAOHalf; // <FS:Trish/> Half-resolution GTAO, allocated on use (main pack only)
        LLRenderTarget          fsIndirectHalf; // <FS:Trish/> Bent normals and indirect light before the temporal blend, two attachments

        //sun shadow map
        LLRenderTarget          shadow[4];
    };

    // main full resoltuion render target
    RenderTargetPack mMainRT;

    // auxillary 512x512 render target pack
    // used by reflection probes and dynamic texture bakes
    RenderTargetPack mAuxillaryRT;
    // <FS:Beq> Fix the build floater preview window
    // dedicated 2048x2048 render target for preview
    // used by preview window dynamic textures
    LLRenderTarget mPreviewScreen; 
    // </FS:Beq>

    // Auxillary render target pack scaled to the hero probe's per-face size.
    RenderTargetPack mHeroProbeRT;

    // currently used render target pack
    RenderTargetPack* mRT;

    // <FS:Trish> Up to six projector shadows (FSRenderSpotShadowCount, 2 is stock)
    //LLRenderTarget          mSpotShadow[2];
    static constexpr U32    FS_MAX_SPOT_SHADOWS = 16;   // render-architecture: was 6, raised to measure how far shadowed projectors scale
    LLRenderTarget          mSpotShadow[FS_MAX_SPOT_SHADOWS];
    // </FS:Trish>

    LLRenderTarget          mPbrBrdfLut;
    LLRenderTarget          mWaterExclusionMask;

    // Tony McMapface tone mapping LUT: a 48^3 GL_RGB9_E5 volume loaded from
    // app_settings. Loaded lazily on first use; mTonyLutFailed latches so a
    // missing or malformed file is not retried every frame.
    U32                     mTonyLutTexName = 0;
    bool                    mTonyLutFailed = false;
    void                    createTonyMcMapfaceLut();
    void                    releaseTonyMcMapfaceLut();

    // copy of the color/depth buffer just before gamma correction
    // for use by SSR
    LLRenderTarget          mSceneMap;
    // <FS:Trish> The scene before the post-water alpha pass, colour and depth together, for the
    // screen-space reflections. copyScreenSpaceReflections swaps it with mSceneMap at the end of
    // the frame (copies it when they don't match), and only it: never the finished scene.
    LLRenderTarget          mFSSSRStage;
    U32                     mFSSSRStageFrame = 0;
    void fsStageScreenSpaceReflections();
    // </FS:Trish>

    // <FS:Trish> GCP: screen-space reflections, traced before the lighting pass. Opaque surfaces,
    // then alpha and water over them, then blurred into its mips for rough surfaces; the lighting
    // pass and the water read it back by roughness.
    LLRenderTarget          mSSRBuffer;
    std::vector<LLRenderTarget> mSSRMipTemp;
    // The post-deferred pass of renderDeferredLighting: alpha shaders bound there trace their own
    // screen-space reflections
    bool                    mInForwardAlphaPass = false;
    // </FS:Trish>

    // <FS:Trish> Sun rays, bloom, colour grading and lens effects
    LLRenderTarget          mSunRayMap;
    LLRenderTarget          mUnderwaterRayMap;  // <FS:Trish/> Underwater light rays, as mSunRayMap
    LLRenderTarget          mSpotVolumeMap;     // volumetric projector light: rgb light, a distance marched to
    // <FS:Trish> FSRenderSpotVolumetricTemporal: this frame's resolved light and the last frame's, swapped each frame
    LLRenderTarget          mFSSpotVolumeHistory[2];
    U32                     mFSSpotVolumeHistoryIndex = 0;
    U32                     mFSSpotVolumeHistoryFrame = 0; // frame the history was last written, 0 none
    // </FS:Trish>
    // <FS:Trish> FSRenderBentNormals, FSRenderSSGI: this frame's blended result and the last frame's, swapped each frame
    LLRenderTarget          mFSIndirectHistory[2];
    U32                     mFSIndirectHistoryIndex = 0;
    U32                     mFSIndirectHistoryFrame = 0; // frame the history was last written, 0 none
    // </FS:Trish>
    static constexpr U32    FS_BLOOM_MAX_LEVELS = 8;
    LLRenderTarget          mBloomLevels[FS_BLOOM_MAX_LEVELS];
    U32                     mBloomLevelCount = 0;       // levels drawn this frame, 0 when bloom is off
    LLRenderTarget          mBloomStreak[2];            // anamorphic streaks, ping-pong at the second bloom level's size
    LLRenderTarget          mFSLensDirtMask;            // <FS:Trish/> FSRenderBloomLensDirt: the mask times its strength, at the first bloom level's size
    F32                     mFSLensDirtMaskStrength = -1.f; // <FS:Trish/> the strength mFSLensDirtMask was drawn with, -1 none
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
    void renderUnderwaterRays(); // <FS:Trish/> Underwater light rays
    void renderSpotVolumetrics();
    // <FS:Trish> Dust motes in the sunbeams and projector cones (FSRenderDustMotes). The two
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
    // </FS:Trish>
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

    // <FS:Trish> What an avatars only snapshot includes besides avatars and attachments, read from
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
    // </FS:Trish>

    // <FS:Trish> Weighted blended order-independent transparency (FSRenderAlphaWBOIT). One target,
    // two colour attachments: RGBA16F rgb = sum(colour * alpha * weight), a = product(1 - alpha),
    // and R16F sum(alpha * weight). Shares the main camera's depth buffer, never written.
    LLRenderTarget          mWBOITTarget;
    bool                    canUseWBOIT();              // this alpha pass may accumulate (main camera, setting on)
    // clear and bind mWBOITTarget, false if it can't be had. glass_draws: FSRenderAlphaGlassScattering's scene copy and
    // glass composite are needed (the pool has glass-like draws, LLDrawPoolAlpha::fsPoolHasGlass)
    bool                    beginWBOIT(bool glass_draws = true);
    void                    endWBOIT();                 // unbind, composite over mRT->screen
    void                    releaseWBOITTarget();
    // </FS:Trish>

    // <FS:Trish> FSRenderAlphaGlassScattering (McGuire and Mara 2016): with it, mWBOITTarget's second attachment is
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
    // </FS:Trish>

    // <FS:Trish> Coloured shadows (FSRenderColoredShadows). Sun cascades 0-1 each get an RGBA8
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
    // </FS:Trish>

    // Shadow performance
    static bool             isBeyondAvatarShadowDistance(const LLVOAvatar* avatar);
    static bool             fsShadowSkipsAvatar(const LLVOAvatar* avatar); // <FS:Trish/> FSRenderAvatarShadowCascades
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
        bool                mStaticDirty = false;           // <FS:Trish/> ...not counting moving objects (FSPerfSpotShadowSplit)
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
        U32                 mDynamicFrame = 0;              // <FS:Trish/> mShadowFrame its casters were last drawn (FSRenderProjectorShadowAvatarInterval)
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
    std::vector<LLVector4a> mFSMovedStaticBounds;           // <FS:Trish/> of those, drawables outside spatial bridges
    bool                    mFSMovedStaticAll = false;      // <FS:Trish/> ...too many of those to keep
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
    // </FS:Trish>

    // <FS:Trish> Projector shadow slots past the first two. Slots 0 and 1 keep the stock path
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
    // </FS:Trish>

    // <FS:Trish> Coloured projector shadows (FSRenderColoredShadows and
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
    // </FS:Trish>

    // exposure map for getting average color in scene
    LLRenderTarget          mLuminanceMap;
    LLRenderTarget          mExposureMap;
    LLRenderTarget          mLastExposure;

    // tonemapped and gamma corrected render ready for post
    LLRenderTarget          mPostPingMap;
    LLRenderTarget          mPostPongMap;

    // FXAA helper target
    LLRenderTarget          mFXAAMap;
    LLRenderTarget          mSMAABlendBuffer;

    // render ui to buffer target
    LLRenderTarget          mUIScreen;

    // downres scratch space for GPU downscaling of textures
    LLRenderTarget          mDownResMap;

    // 2k bom scratch target
    LLRenderTarget          mBakeMap;

    LLCullResult            mSky;
    LLCullResult            mReflectedObjects;
    LLCullResult            mRefractedObjects;

    //utility buffers for rendering post effects
    LLPointer<LLVertexBuffer> mDeferredVB;

    // a single triangle that covers the whole screen
    LLPointer<LLVertexBuffer> mScreenTriangleVB;

    //utility buffer for rendering cubes, 8 vertices are corners of a cube [-1, 1]
    LLPointer<LLVertexBuffer> mCubeVB;

    //list of currently bound reflection maps
    std::vector<LLReflectionMap*> mReflectionMaps;

    std::vector<LLVector3>  mShadowFrustPoints[4];
    LLVector4               mShadowError;
    LLVector4               mShadowFOV;
    LLVector3               mShadowFrustOrigin[4];
    LLCamera                mShadowCamera[8];
    LLVector3               mShadowExtents[4][2];
    // TODO : separate Sun Shadow and Spot Shadow matrices
    glm::mat4               mSunShadowMatrix[6];
    glm::mat4               mShadowModelview[6];
    glm::mat4               mShadowProjection[6];
    glm::mat4               mReflectionModelView;

    // <FS:Trish> Up to six projector shadows
    //LLPointer<LLDrawable>   mShadowSpotLight[2];
    //F32                     mSpotLightFade[2];
    //LLPointer<LLDrawable>   mTargetShadowSpotLight[2];
    LLPointer<LLDrawable>   mShadowSpotLight[FS_MAX_SPOT_SHADOWS];
    F32                     mSpotLightFade[FS_MAX_SPOT_SHADOWS];
    LLPointer<LLDrawable>   mTargetShadowSpotLight[FS_MAX_SPOT_SHADOWS];
    // </FS:Trish>

    LLVector4               mSunClipPlanes;
    LLVector4               mSunOrthoClipPlanes;
    LLVector2               mScreenScale;

    //water distortion texture (refraction)
    LLRenderTarget              mWaterDis;
    // <FS:Trish> Water scratch targets for the pack being rendered (see RenderTargetPack::waterDis)
    LLRenderTarget& getWaterDisTarget() { return mRT == &mAuxillaryRT ? mRT->waterDis : mWaterDis; }
    LLRenderTarget& getWaterExclusionTarget() { return mRT == &mAuxillaryRT ? mRT->waterExclusion : mWaterExclusionMask; }
    // </FS:Trish>
    // <FS:Trish>
    // Optional pre-alpha depth snapshot for RLVa sphere post effect.
    LLRenderTarget              mRlvSphereDepth;
    // </FS:Trish>
    // <FS:Trish> FSNameTagIgnoreAlpha: the main view's depth before alpha, given to the window for the UI
    // (name tags, floating text) so in-world alpha doesn't cut into them
    LLRenderTarget              mFSTagDepth;
    U32                         mFSTagDepthFrame = 0;
    // </FS:Trish>

    static const U32 MAX_PREVIEW_WIDTH;
    static const U32 MAX_PREVIEW_HEIGHT; // <FS:Beq/> dedicated render target for previews

    //texture for making the glow
    LLRenderTarget              mGlow[3];

    // texture for SH indirect sky contribution
    LLRenderTarget              mSkySH;

    //noise map
    U32                 mNoiseMap;
    U32                 mTrueNoiseMap;
    // <FS:Trish>
    // U32                 mLightFunc;
    // </FS:Trish>

    //smaa
    U32                 mSMAAAreaMap = 0;
    U32                 mSMAASearchMap = 0;
    U32                 mSMAASampleMap = 0;

    LLColor4            mSunDiffuse;
    LLColor4            mMoonDiffuse;
    LLVector4           mSunDir;
    LLVector4           mMoonDir;
    bool                mNeedsShadowTargetClear;

    LLVector4           mTransformedSunDir;
    LLVector4           mTransformedMoonDir;

    bool                    mInitialized;
    bool                    mShadersLoaded;

    U32                     mTransformFeedbackPrimitives; //number of primitives expected to be generated by transform feedback
protected:
    bool                    mRenderTypeEnabled[NUM_RENDER_TYPES];
    std::stack<std::string> mRenderTypeEnableStack;

    U32                     mRenderDebugFeatureMask;
    U64                     mRenderDebugMask;
    U64                     mOldRenderDebugMask;
    std::stack<U32>         mRenderDebugFeatureStack;

    /////////////////////////////////////////////
    //
    //
    LLDrawable::drawable_vector_t   mMovedList;
    LLDrawable::drawable_vector_t mMovedBridge;
    LLDrawable::drawable_vector_t   mShiftList;

    /////////////////////////////////////////////
    //
    //
    struct Light
    {
        Light(LLDrawable* ptr, F32 d, F32 f = 0.0f)
            : drawable(ptr),
              dist(d),
              fade(f)
        {}
        LLPointer<LLDrawable> drawable;
        F32 dist;
        F32 fade;
        struct compare
        {
            bool operator()(const Light& a, const Light& b) const
            {
                if ( a.dist < b.dist )
                    return true;
                else if ( a.dist > b.dist )
                    return false;
                else
                    return a.drawable < b.drawable;
            }
        };
    };
    typedef std::set< Light, Light::compare > light_set_t;

    LLDrawable::ordered_drawable_set_t  mLights;
    light_set_t                     mNearbyLights; // lights near camera
    LLColor4                        mHWLightColors[8];

    /////////////////////////////////////////////
    //
    // Different queues of drawables being processed.
    //
    // <FS:Trish> Vector, every markRebuild allocated a list node
    //LLDrawable::drawable_list_t     mBuildQ1; // priority
    LLDrawable::drawable_vector_t   mBuildQ1; // priority
    // </FS:Trish>
    LLSpatialGroup::sg_vector_t     mGroupQ1; //priority

    LLSpatialGroup::sg_vector_t     mGroupSaveQ1; // a place to save mGroupQ1 until it is safe to unref

    LLSpatialGroup::sg_vector_t     mMeshDirtyGroup; //groups that need rebuildMesh called
    U32 mMeshDirtyQueryObject;

    // <FS:ND> A vector is much better suited for the use case of mPartitionQ
    // LLDrawable::drawable_list_t      mPartitionQ; //drawables that need to update their spatial partition radius
    LLDrawable::drawable_vector_t   mPartitionQ; //drawables that need to update their spatial partition radius
    // </FS:ND>

    bool mGroupQ1Locked;

    bool mResetVertexBuffers; //if true, clear vertex buffers on next update

    LLViewerObject::vobj_list_t     mCreateQ;

    LLDrawable::drawable_set_t      mRetexturedList;

    class HighlightItem
    {
    public:
        const LLPointer<LLDrawable> mItem;
        mutable F32 mFade;

        HighlightItem(LLDrawable* item)
        : mItem(item), mFade(0)
        {
        }

        bool operator<(const HighlightItem& rhs) const
        {
            return mItem < rhs.mItem;
        }

        bool operator==(const HighlightItem& rhs) const
        {
            return mItem == rhs.mItem;
        }

        void incrFade(F32 val) const
        {
            mFade = llclamp(mFade+val, 0.f, 1.f);
        }
    };

    //////////////////////////////////////////////////
    //
    // Draw pools are responsible for storing all rendered data,
    // and performing the actual rendering of objects.
    //
    struct compare_pools
    {
        bool operator()(const LLDrawPool* a, const LLDrawPool* b) const
        {
            if (!a)
                return true;
            else if (!b)
                return false;
            else
            {
                S32 atype = a->getType();
                S32 btype = b->getType();
                if (atype < btype)
                    return true;
                else if (atype > btype)
                    return false;
                else
                    return a->getId() < b->getId();
            }
        }
    };
    typedef std::set<LLDrawPool*, compare_pools > pool_set_t;
    pool_set_t mPools;
    LLDrawPool* mLastRebuildPool;

    // For quick-lookups into mPools (mapped by texture pointer)
    std::map<uintptr_t, LLDrawPool*>    mTerrainPools;
    std::map<uintptr_t, LLDrawPool*>    mTreePools;
    LLDrawPoolAlpha*            mAlphaPoolPreWater = nullptr;
    LLDrawPoolAlpha*            mAlphaPoolPostWater = nullptr;
    LLDrawPool*                 mSkyPool = nullptr;
    LLDrawPool*                 mTerrainPool = nullptr;
    LLDrawPool*                 mWaterPool = nullptr;
    LLRenderPass*               mSimplePool = nullptr;
    LLRenderPass*               mGrassPool = nullptr;
    LLRenderPass*               mAlphaMaskPool = nullptr;
    LLRenderPass*               mFullbrightAlphaMaskPool = nullptr;
    LLRenderPass*               mFullbrightPool = nullptr;
    LLDrawPool*                 mGlowPool = nullptr;
    LLDrawPool*                 mBumpPool = nullptr;
    LLDrawPool*                 mMaterialsPool = nullptr;
    LLDrawPool*                 mWLSkyPool = nullptr;
    LLDrawPool*                 mPBROpaquePool = nullptr;
    LLDrawPool*                 mPBRAlphaMaskPool = nullptr;
    LLDrawPool*                 mWaterExclusionPool      = nullptr;

    // Note: no need to keep an quick-lookup to avatar pools, since there's only one per avatar

public:
    std::vector<LLFace*>        mHighlightFaces;    // highlight faces on physical objects
protected:
    std::vector<LLFace*>        mSelectedFaces;

    class DebugBlip
    {
    public:
        LLColor4 mColor;
        LLVector3 mPosition;
        F32 mAge;

        DebugBlip(const LLVector3& position, const LLColor4& color)
            : mColor(color), mPosition(position), mAge(0.f)
        { }
    };

    std::list<DebugBlip> mDebugBlips;

    LLPointer<LLViewerFetchedTexture>   mFaceSelectImagep;

    U32                     mLightMask;
    U32                     mLightMovingMask;

    // <FS:Beq> Add snapshot guides as part of UI rendering to avoid issues in compositor
    struct SnapshotGuideState
    {
        enum class Style : U8
        {
            RuleOfThirds,
            GoldenRatio,
            Diagonal
        };

        enum class GoldenOrientation : U8
        {
            TopLeft,
            TopRight,
            BottomLeft,
            BottomRight
        };

        bool        active = false;
        bool        show_guides = false;
        F32         left = 0.f;
        F32         right = 1.f;
        F32         bottom = 0.f;
        F32         top = 1.f;
        LLColor3    color = LLColor3(1.f, 1.f, 1.f);
        F32         thickness = 0.f;
        F32         visibility = 0.f;
        Style       style = Style::RuleOfThirds;
        GoldenOrientation golden_orientation = GoldenOrientation::TopLeft;
    };

    SnapshotGuideState      mSnapshotGuideState;
    // </FS:Beq>
    static bool             sRenderPhysicalBeacons;
    static bool             sRenderMOAPBeacons;
    static bool             sRenderScriptedTouchBeacons;
    static bool             sRenderScriptedBeacons;
    static bool             sRenderParticleBeacons;
    static bool             sRenderSoundBeacons;
    static bool             sRenderRegionCornerBeacons; // <FS:PP> FIRE-33085 Region corner markers
public:
    static bool             sRenderBeacons;
    static bool             sRenderHighlight;

    // Determines which set of UVs to use in highlight display
    //
    static LLRender::eTexIndex sRenderHighlightTextureChannel;

    //debug use
    static U32              sCurRenderPoolType ;

    //cached settings
    static bool WindLightUseAtmosShaders;
    static bool RenderDeferred;
    static F32 RenderDeferredSunWash;
    static U32 RenderFSAAType;
    static U32 RenderResolutionDivisor;
// [SL:KB] - Patch: Settings-RenderResolutionMultiplier | Checked: Catznip-5.4
    static F32 RenderResolutionMultiplier;
// [/SL:KB]
    static bool RenderUIBuffer;
    static S32 RenderShadowDetail;
    static S32 RenderShadowSplits;
    static bool RenderDeferredSSAO;
    static F32 RenderShadowResolutionScale;
    static bool RenderDelayCreation;
//  static bool RenderAnimateRes; <FS:Beq> FIRE-23122 BUG-225920 Remove broken RenderAnimateRes functionality.
    static bool FreezeTime;
    static S32 DebugBeaconLineWidth;
    static F32 RenderHighlightBrightness;
    static LLColor4 RenderHighlightColor;
    static F32 RenderHighlightThickness;
    static bool RenderSpotLightsInNondeferred;
    static LLColor4 PreviewAmbientColor;
    static LLColor4 PreviewDiffuse0;
    static LLColor4 PreviewSpecular0;
    static LLColor4 PreviewDiffuse1;
    static LLColor4 PreviewSpecular1;
    static LLColor4 PreviewDiffuse2;
    static LLColor4 PreviewSpecular2;
    static LLVector3 PreviewDirection0;
    static LLVector3 PreviewDirection1;
    static LLVector3 PreviewDirection2;
    static F32 RenderGlowMinLuminance;
    static F32 RenderGlowMaxExtractAlpha;
    static F32 RenderGlowWarmthAmount;
    static LLVector3 RenderGlowLumWeights;
    static LLVector3 RenderGlowWarmthWeights;
    static S32 RenderGlowResolutionPow;
    static S32 RenderGlowIterations;
    static F32 RenderGlowWidth;
    static F32 RenderGlowStrength;
    static bool RenderGlowNoise;
    static bool RenderDepthOfField;
    static bool RenderDepthOfFieldInEditMode;
    // <FS:Beq> FIRE-16728
    static bool FSFocusPointLocked;
    static bool FSFocusPointFollowsPointer;
    // </FS:Beq>
    static F32 CameraFocusTransitionTime;
    static F32 CameraFNumber;
    static F32 CameraFocalLength;
    static F32 CameraFieldOfView;
    static F32 RenderShadowNoise;
    static F32 RenderShadowBlurSize;
    static bool RenderShadowPCSS;          // <FS:Trish/> Vulkanstorm ec84e25cfb9: PCSS soft shadows
    static F32 RenderShadowPCSSLightSize;  // <FS:Trish/> Vulkanstorm ec84e25cfb9: PCSS light size multiplier
    static F32 RenderSSAOScale;
    static U32 RenderSSAOMaxScale;
    static F32 RenderSSAOFactor;
    static LLVector3 RenderSSAOEffect;
    static F32 RenderShadowOffsetError;
    static F32 RenderShadowBiasError;
    static F32 RenderShadowOffset;
    static F32 RenderShadowBias;
    static F32 RenderSpotShadowOffset;
    static F32 RenderSpotShadowBias;
    static LLDrawable* RenderSpotLight;
    static F32 RenderEdgeDepthCutoff;
    static F32 RenderEdgeNormCutoff;
    static LLVector3 RenderShadowGaussian;
    static F32 RenderShadowBlurDistFactor;
    static bool RenderDeferredAtmospheric;
    static F32 RenderHighlightFadeTime;
    static F32 RenderFarClip;
    static LLVector3 RenderShadowSplitExponent;
    static F32 RenderShadowErrorCutoff;
    static F32 RenderShadowFOVCutoff;
    static bool CameraOffset;
    static F32 CameraMaxCoF;
    static F32 CameraDoFResScale;
    static LLVector3 RenderVignette; // <FS:Beq/> refresh of vignette support
    static F32 RenderAutoHideSurfaceAreaLimit;
    static bool RenderScreenSpaceReflections;
    static S32 RenderScreenSpaceReflectionIterations;
    // <FS:Trish> GCP
    //static F32 RenderScreenSpaceReflectionRayStep;
    //static F32 RenderScreenSpaceReflectionDistanceBias;
    //static F32 RenderScreenSpaceReflectionDepthRejectBias;
    //static F32 RenderScreenSpaceReflectionAdaptiveStepMultiplier;
    // </FS:Trish>
    static S32 RenderScreenSpaceReflectionGlossySamples;
    static S32 RenderBufferVisualization;
    static bool RenderMirrors;
    static S32 RenderHeroProbeUpdateRate;
    static S32 RenderHeroProbeConservativeUpdateMultiplier;
    static bool RenderAvatarCloth;
};

void render_bbox(const LLVector3 &min, const LLVector3 &max);
void render_hud_elements();

extern LLPipeline gPipeline;
extern bool gDebugPipeline;
extern const LLMatrix4* gGLLastMatrix;

#endif
