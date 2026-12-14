/**
 * @file idweatherrender.h
 * @brief <ID> Weather rendering: the shelter map and its debug view, the falling rain and snow, and the wet ground's memory.
 *
 * Part of Five's custom Firestorm fork.
 */

#ifndef ID_WEATHERRENDER_H
#define ID_WEATHERRENDER_H

#include "llpointer.h"
#include "llrendertarget.h"
#include "llsingleton.h"
#include "llvertexbuffer.h"
#include "v2math.h"
#include "v3dmath.h"
#include "v3math.h"
#include "v4math.h"

#include "glm/mat4x4.hpp"

#include <memory>
#include <vector>

class LLGLSLShader;
class LLPipeline;
struct IDSnowTextureJob;

// What is under cover near the camera: a top-down render of the topmost surface over a square around
// the camera, world anchored and snapped to whole texels, kept in an R32F target. Drawn again when the
// camera leaves the drawn centre by SHELTER_MARGIN_M, the quality or region changes, or a check every
// few seconds finds the geometry changed. Never for probes, mirrors or snapshots, and no readbacks.
class IDWeatherRender : public LLSingleton<IDWeatherRender>
{
    LLSINGLETON_EMPTY_CTOR(IDWeatherRender);

public:
    static constexpr F32 SHELTER_HALF_M = 40.f;        // AV renderer.rs rain_shelter_matrix
    static constexpr F32 SHELTER_MARGIN_M = 8.f;       // drawn square is 2*(HALF+MARGIN) = 96 m
    static constexpr F32 SHELTER_DEPTH_M = 60.f;       // camera z ± 60

    bool shelterWanted() const;
    bool shelterActive() const;
    void updateShelter();
    bool bindShelter(LLGLSLShader& shader);
    // The shelter map and the eye-to-agent matrix for the lightning on lit surfaces, in programs that take them.
    void bindFlashShelter(LLGLSLShader& shader);
    void renderShelterDebug(LLRenderTarget& target);
    void release();

    // The drops and flakes near the camera, their splashes and the flakes that land, drawn over the lit
    // scene. rainWanted() decides whether they run; releaseRain() frees the scene copy when they stop.
    bool rainWanted() const;
    void renderRain(LLPipeline& pipe);
    void releaseRain();

    // The rain and snow beyond the drops, over the scene after the water and its haze. Nothing to release.
    bool rainFarWanted() const;
    void renderRainFar(LLPipeline& pipe);

    // The lightning bolts, added to the lit scene. lightningWanted() gathers this frame's segments and says whether there are any.
    bool lightningWanted();
    void renderLightning(LLPipeline& pipe);

    // Where the rain has wet the ground: a camera-following RGBA32F memory stepped each frame from the
    // shelter map, and the terrain heights around the camera. bindWet() binds both for the passes that read them.
    bool wetActive();
    void updateWet();
    bool bindWet(LLGLSLShader& shader);

    // The wet ground, its puddles and the lying snow, written into the G-buffer once it is drawn, so the lights, reflections and
    // probes see them. releaseWetSurfaces() frees its copies of the G-buffer when they stop.
    bool wetSurfacesWanted() const;
    void renderWetSurfaces(LLPipeline& pipe);
    void releaseWetSurfaces();

    // Raindrop rings and splash mist on open water, for the water and its screen-space reflection. Without rain
    // falling it still sets the liquid amount, to 0, which turns them off. True when it bound the shelter map.
    bool bindWaterRain(LLGLSLShader& shader);

    // The lying snow's detail textures: prepareSnowTextures() loads them in the background, bindSnowTextures() binds them once ready.
    static constexpr size_t SNOW_TEXTURES = 3;
    bool snowWanted() const;
    void prepareSnowTextures();
    bool bindSnowTextures(LLGLSLShader& shader);
    void unbindSnowTextures(LLGLSLShader& shader);

    // The northern lights' map of the upper sky, redrawn each frame while they show at night and kept 240
    // frames after. auroraMap() is null when there is none.
    bool auroraActive();
    void updateAurora();
    LLRenderTarget* auroraMap();

    // The ground the weather fog lies on, while it is on: 1 km around the camera in 4 m cells, the terrain and the water
    // as they are and smoothed, on its own texture unit with the shelter map beside it. fogGroundAt() is the smoothed
    // level under an agent position, water off the map. fogRects() gives both maps' agent corners and sides (0 without).
    // The volume's noise is made once on the GPU when the fog first wants the volume, and kept while the fog is on.
    bool fogGroundActive();
    void updateFogGround();
    void updateFogNoise();
    bool fogNoiseReady() const { return mFogNoiseTex != 0; }
    F32 fogGroundAt(const LLVector3& agent, F32 water) const;
    void fogRects(LLVector4& ground, LLVector4& shelter) const;

    // How far the weather fog reaches from the open sky into rooms and under porches, while it wants the volume and the
    // shelter map is drawn: a grid of cells around the camera, walls drawn from the shelter map's faces, stepped a few
    // times each frame and kept on its own texture unit. fogFlowRect() gives its agent corner and cell side, and its cells.
    bool fogFlowActive();
    void updateFogFlow();
    bool fogFlowValid() const;
    void fogFlowRect(LLVector4& origin_cell, LLVector4& dims) const;

    // Leaves, sand, paper, embers or dust on the wind, while debris is on: a pool of particles in a shader storage buffer,
    // stepped once a frame on the GPU after the shelter map, which they land on and stop against, and drawn over the lit scene
    // before the rain. Emptied on a kind or region change. Kept but not stepped or drawn while the camera is under water:
    // debrisWanted() keeps the pool, debrisActive() says whether to step and draw it this frame. debrisBuffer() is 0 without a
    // pool; debrisLook() gives the kind, the step's frame number, the pool and the flags.
    bool debrisWanted() const;
    bool debrisActive() const;
    void updateDebris();
    void renderDebris(LLPipeline& pipe);
    void releaseDebris();
    GLuint debrisBuffer() const { return mDebrisBuffer; }
    U32 debrisPool() const { return mDebrisPool; }
    LLVector4 debrisLook() const;

    // The tumbleweeds (IDWeatherTumbleweeds): drawn into the G-buffer once it is drawn, with their own motion, and into the sun's
    // two nearest shadow cascades. Their three meshes are built on first use and freed by releaseTumbleweeds() when they stop.
    bool tumbleweedsWanted() const;
    void renderTumbleweeds(LLPipeline& pipe);
    void renderTumbleweedShadows(LLPipeline& pipe);
    void releaseTumbleweeds();

    // Deep snow round the avatar: a base map of what it lies on and a grid's points, shapes and triangles, worked out after the
    // shelter map; drawn into the G-buffer before the motion vectors. releaseDeepSnow() frees all of it.
    bool deepSnowWanted() const;
    void updateDeepSnow();
    void renderDeepSnow(LLPipeline& pipe);
    bool deepSnowReady() const { return mDeepReady; }
    void releaseDeepSnow();

private:
    void releaseSnowTextures();
    // The prints in the lying snow, drawn into a map around the avatar while footprints are on: redrawn from the
    // trail's ring when it changes, the map moves, or every half second while it holds prints.
    void updateTrail();
    void bindTrail(LLGLSLShader& shader, bool snow);
    void releaseTrail();
    bool groundSurfacesWanted() const;
    void bindAvatarSnow(LLGLSLShader& shader);
    void unbindAvatarSnow(LLGLSLShader& shader);
    void releaseAvatarSnow();
    bool wetWanted() const;
    bool groundWanted(F64 now) const;
    void updateGround(F64 now);
    void releaseShelter();
    // The debris canopy and floor maps, drawn with the shelter map while the debris is leaves
    bool canopyWanted() const;
    bool canopyFailedRecently(F64 now) const;
    bool allocateCanopy(F64 now);
    void releaseCanopy();
    void releaseWet();
    void releaseGround();
    void releaseLightning();
    bool auroraWanted() const;
    void releaseAurora();
    void releaseFogGround();
    bool fogFlowWanted() const;
    bool allocateFogFlow();
    void drawFogWalls(const LLVector3& corner);
    void releaseFogFlow();
    bool allocateDebrisProgram();
    bool allocateDebrisPool(U32 pool);
    U32 debrisFlags() const;
    bool allocateTumbleweeds();
    void setDeepSnowGrid(LLGLSLShader& shader) const;
    void bindDeepSnowBase(LLGLSLShader& shader);

    // The view's camera as the screen passes read it: the inverse projection for the depth buffer's convention
    // (jittered: the depth is read before TAA's resolve), eye to agent space, the camera, and the corner of the
    // world-fixed lattice the rain and the ground's patterns are laid from. False without a camera this frame.
    struct ViewTerms
    {
        glm::mat4 mInvProj;
        glm::mat4 mViewToAgent;
        LLVector3 mCamAgent;
        LLVector3d mCamGlobal;
        LLVector3d mAnchorGlobal;
        LLVector3 mAnchorAgent;
    };
    static bool viewTerms(ViewTerms& terms, bool jittered);

    // The uniforms and textures the near and the far rain share. jittered: the depth is read before TAA's resolve.
    void bindRainCommon(LLGLSLShader& shader, LLPipeline& pipe, bool jittered);
    void unbindRainCommon(LLGLSLShader& shader);

    LLRenderTarget mMap;
    bool mValid = false;
    S32 mRes = 0;
    F64 mTexel = 0.0;           // metres
    S64 mOriginX = 0;           // texel (0, 0), whole texels of global coordinates
    S64 mOriginY = 0;
    LLVector3d mCentre;         // global, where the map was drawn around
    U64 mHash = 0;
    U64 mRegionHandle = 0;
    F64 mLastCheck = -1.0;
    F64 mSettleUntil = -1.0;
    F64 mFailedAt = -1.0;
    LLRenderTarget mCanopy;     // RG32F: x 1 where foliage, y its top (agent z)
    LLRenderTarget mFloor;      // R32F: the top of all that is not foliage (agent z)
    bool mCanopyValid = false;  // drawn with the shelter map as it is
    F64 mCanopyFailedAt = -1.0;

    LLRenderTarget mRainScene;  // the lit scene, for the drops to bend
    LLPointer<LLVertexBuffer> mRainVB;

    LLPointer<LLVertexBuffer> mLightningVB;
    U32 mLightningTex = 0;      // RGBA32F, the bolts' segments, five texels each
    U32 mAvatarSnowTex = 0;     // RGBA32F, one row per snowy avatar
    U32 mAvatarSnowFrame = 0;

    LLRenderTarget mWet[2];     // stepped from one into the other
    S32 mWetLatest = 0;
    bool mWetDrawn = false;
    LLVector3d mWetOrigin;      // global corner the latest memory was drawn at
    F32 mWetExtent = 0.f;
    U32 mWetStart = 0;          // IDRainWet::mStart the latest memory was drawn with
    F64 mWetFailedAt = -1.0;

    std::shared_ptr<IDSnowTextureJob> mSnowJob;
    U32 mSnowTex[SNOW_TEXTURES] = {};  // detail, colour and roughness, rough detail
    bool mSnowMipped[SNOW_TEXTURES] = {};
    bool mSnowTexReady = false;

    LLRenderTarget mTrail;          // RGBA16F: r how deep the snow is pressed, g the snow pushed aside, b the sole over mTrailBase
    LLPointer<LLVertexBuffer> mTrailVB;
    U32 mPrintsTex = 0;             // RGBA32F, the trail's ring of prints, two texels each
    bool mPrintsUploaded = false;
    U32 mPrintsEpoch = 0;
    U32 mPrintsTotal = 0;           // the trail's total() at the last upload
    bool mTrailDrawn = false;
    U32 mTrailEpoch = 0;
    U32 mTrailTotal = 0;
    U32 mTrailHeld = 0;
    LLVector2 mTrailCorner;         // agent
    F32 mTrailExtent = 0.f;
    F32 mTrailFallen = 0.f;         // the trail's fallen() when the map was drawn
    F32 mTrailBase = 0.f;           // agent z the map's soles are kept from
    F64 mTrailDrawnAt = -1.0;
    F64 mTrailFailedAt = -1.0;

    LLRenderTarget mWetGBuffer[3];  // attachments 0-2 of the G-buffer, read while it is written
    F64 mWetGBufferFailedAt = -1.0;

    LLRenderTarget mGround;
    bool mGroundValid = false;
    LLVector3d mGroundOrigin;   // global corner
    U32 mGroundGeneration = 0;
    F64 mGroundBuiltAt = -1.0;
    F64 mGroundFailedAt = -1.0;

    LLRenderTarget mAuroraField;    // across, slope, slow
    LLRenderTarget mAuroraLight;
    LLRenderTarget mAuroraSky;
    LLVector4 mAuroraLook;
    F64 mAuroraTime = 0.0;
    U32 mAuroraFrame = 0;
    bool mAuroraDrawn = false;
    U32 mAuroraIdle = 0;
    F64 mAuroraFailedAt = -1.0;

    U32 mFogGroundTex = 0;      // RG32F, raw and smoothed heights
    std::vector<F32> mFogGroundSmooth;
    bool mFogGroundValid = false;
    LLVector3d mFogGroundOrigin; // global corner
    F64 mFogGroundBuiltAt = -1.0;
    U32 mFogGroundGeneration = 0;
    U32 mFogNoiseTex = 0;       // R8 3D, mipmapped
    bool mFogNoiseFailed = false;

    U32 mFogFlowTex[2] = {};    // R16F 3D, stepped from one into the other, the latest in [0]
    U32 mFogSolidTex = 0;       // R32UI 3D, the walls' stamps
    U32 mFogFlowProgram = 0;
    S32 mFogFlowUniforms[5] = {};
    LLRenderTarget mFogWallsTarget;
    bool mFogFlowFailed = false;
    bool mFogFlowPlaced = false;
    bool mFogFlowFresh = false;
    bool mFogFlowStepped = false;
    bool mFogWallsDue = false;
    LLVector3d mFogFlowOrigin;  // global corner
    S32 mFogFlowShift[3] = {};  // cells the grid moved since its last step
    U32 mFogWallsStamp = 0;
    U64 mFogWallsHash = 0;      // the shelter map's hash the walls were drawn at
    U64 mFogFlowRegion = 0;

    U32 mDebrisBuffer = 0;      // the pool, four vec4 a particle (idWeatherDebrisC.glsl)
    U32 mDebrisPool = 0;
    U32 mDebrisProgram = 0;
    U32 mDebrisTex = 0;         // the pool as an RGBA32UI buffer texture, for the draw
    LLPointer<LLVertexBuffer> mDebrisVB;
    S32 mDebrisUniforms[6] = {};
    U32 mDebrisKind = 0;        // the kind the pool holds
    U32 mDebrisFrame = 0;
    U32 mDebrisStepFrame = 0;   // the viewer frame of the last step
    bool mDebrisStepped = false;
    bool mDebrisFailed = false;
    U64 mDebrisRegion = 0;
    F64 mDebrisSteppedAt = -1.0;
    F64 mDebrisFailedAt = -1.0;

    static constexpr U32 TUMBLEWEED_VARIANTS = 3;
    struct TumbleweedSeen
    {
        U32 mId = 0;
        LLVector3d mPos;            // global
        glm::mat4 mTurn{ 1.f };     // its rotation and size
    };
    LLPointer<LLVertexBuffer> mTumbleweedVB[TUMBLEWEED_VARIANTS];
    std::vector<TumbleweedSeen> mTumbleweedSeen;   // as the main view drew them in mTumbleweedSeenFrame
    U32 mTumbleweedSeenFrame = 0;
    U32 mTumbleweedShadowFrame = 0; // LLPipeline::mShadowFrame they were last drawn into
    F64 mTumbleweedFailedAt = -1.0;

    LLRenderTarget mDeepBase;       // RGBA32F 1024²: x upper surface, y lower (-1e9 none), z inset from the upper's edge (m), w 1 own / 0.5 carried / 0 none
    LLRenderTarget mDeepPoints;     // RGBA32F, (n+1) x (n+1)*levels: 0 the base map at each point, 1 the ground under it
    LLRenderTarget mDeepShape;      // RGBA32F, the same size: 0 pillows, 1 banks
    LLRenderTarget mDeepCellMap;    // RGBA32F, 2n x n*levels: x how bent, y 1 where it cannot lie
    LLPointer<LLVertexBuffer> mDeepVB;
    U32 mShelterDrawn = 0;          // counts shelter map redraws
    LLVector3d mDeepCentre;         // global, the avatar the grid is built round
    U32 mDeepCells = 0;
    U32 mDeepLevels = 0;
    F32 mDeepReach = 0.f;
    S64 mDeepBaseX = 0;             // the base map's corner, in 2.56 m steps of global coordinates
    S64 mDeepBaseY = 0;
    U32 mDeepBaseShelter = 0;
    F64 mDeepBaseAt = -1.0;
    bool mDeepBaseDrawn = false;
    bool mDeepReady = false;        // this frame's passes all ran
    bool mDeepDrawnView = false;    // the draw ran in the current view
    F64 mDeepFailedAt = -1.0;
};

#endif // ID_WEATHERRENDER_H
