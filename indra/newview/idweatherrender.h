/**
 * @file idweatherrender.h
 * @brief <ID> Weather rendering: the shelter map and its debug view, and the falling rain and snow.
 *
 * Part of Five's custom Firestorm fork.
 */

#ifndef ID_WEATHERRENDER_H
#define ID_WEATHERRENDER_H

#include "llpointer.h"
#include "llrendertarget.h"
#include "llsingleton.h"
#include "llvertexbuffer.h"
#include "v3dmath.h"

class LLGLSLShader;
class LLPipeline;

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

private:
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

    LLRenderTarget mRainScene;  // the lit scene, for the drops to bend
    LLPointer<LLVertexBuffer> mRainVB;
};

#endif // ID_WEATHERRENDER_H
