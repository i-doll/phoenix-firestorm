/**
 * @file idweatherrender.h
 * @brief <ID> Weather rendering: the shelter map and its debug view.
 *
 * Part of Five's custom Firestorm fork.
 */

#ifndef ID_WEATHERRENDER_H
#define ID_WEATHERRENDER_H

#include "llrendertarget.h"
#include "llsingleton.h"
#include "v3dmath.h"

class LLGLSLShader;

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

private:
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
};

#endif // ID_WEATHERRENDER_H
