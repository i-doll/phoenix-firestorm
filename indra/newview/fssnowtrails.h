/**
 * @file fssnowtrails.h
 * @brief Weather: snow trails, the footprints and tracks pressed into the lying snow
 *
 * $LicenseInfo:firstyear=2026:license=fsviewerlgpl$
 * Phoenix Firestorm Viewer Source Code
 * Copyright (C) 2026, Trish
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

#ifndef FS_SNOWTRAILS_H
#define FS_SNOWTRAILS_H

#include "fsweathermath.h"
#include "llrendertarget.h"
#include "llsingleton.h"
#include "lluuid.h"
#include "llvertexbuffer.h"

#include <map>
#include <vector>

class LLGLSLShader;
class LLVOAvatar;
class LLVector3;

// Weather: the height (agent z) of the ground an avatar stands on at an agent space point near it: the plane the
// server reports it standing on (LLVOAvatar::mFootPlane) while it is on it (not sitting, not in the air), else its
// position less its pelvis height. Prints, strides and wading ripples take it.
F32 fs_avatar_ground(LLVOAvatar* avatar, const LLVector3& at_agent);

// Collects the prints that avatars and moving objects press into the lying snow, per region, in
// region-local metres (fsweather::PrintStore). Updated once a frame right after FSSnowMemory::update,
// in display(): the avatars' poses are final there (the idle update, the parallel pose workers
// included, has finished). Runs while weather, lying snow and FSWeatherSnowTrails are on and snow
// lies or falls; prints are recorded only while it lies. A teleport clears them.
//
// Sources: the feet of standing and walking avatars (a press when a foot sets down, a drag fill while it slides), root
// strides when no pose is drawn, the body of an avatar sitting, kneeling or lying in the snow (its collision volumes
// near its lowest one), the feet of a seated avatar near the land under it (a sled's rider), and the prims at the
// bottom of moving objects and vehicles, filled along their path. Ideas from i-doll's weather work
// (https://github.com/i-doll/phoenix-firestorm, feat/weather), done our own way.
//
// The trail map (render): an RGBA16F square of 1536 x 1536 texels (18 MB), 0.02 m each (30.72 m), centred on the
// camera with its corner on whole texels in global coordinates, so it doesn't swim. Redrawn right after update
// when a print it shows changed, from the prints within 15 m of the camera (fading out from 13 m), blended with max
// (fsSnowTrailF.glsl): r how pressed, g the rim of snow pushed aside, b the height of the surface the print was made
// on, relative to a reference height near the camera's. Each print is a smooth signed-distance shape (a sole, an oval, a
// capsule) with a soft wall and a lumpy rim, so the map holds smooth slopes; readers take r and g as a cubic B-spline
// (fs_trail_bspline, fsDeepSnowUtilF.glsl) where they turn them into relief. Allocated while the trails run and the snow memory holds a
// state; released with the snow memory. Without a roof map or snow memory it is not drawn and there is no map
// (target() null, fs_trail_rect.w 0).
//
// The far level (FSWeatherSnowTrailRange past the near map's 15 m): a second square of FAR_RES texels, centred on the
// camera to within a few metres (its corner snaps every FAR_SNAP texels, so it is drawn again only now and then), as
// wide as twice the range, so its texels grow with it (about 10 cm at 100 m). It holds every print within the range,
// unfaded; the near map then holds its prints unfaded too and the readers hand over from near to far by distance
// (fs_trail_weights). Both levels sit side by side in the one texture (near on the left), so the readers still take
// one sampler and one texture unit. Redrawn when its corner snaps, the regions change, or, at most four times a second,
// when the prints changed. Past the near roof map (about 40 m) its prints skip the roof test (fsSnowTrailF.glsl).
// Off (the range at 15 m or less), the texture is the near map alone, as before.
//
// In a shader (after bindUniforms), read through fsDeepSnowUtilF.glsl (fs_trail_sample, fs_trail_smooth, the
// fs_trail_*_level functions), never sampled directly:
//   uniform sampler2D fs_trail_map;  // r: how pressed (0..1), g: rim (0..1.4), b: the print's surface height less
//                                    // fs_trail_ref (m, -60000 for none); bilinear, clamped
//   uniform vec4 fs_trail_rect;      // the near level: xy the corner (agent space), z the side (m),
//                                    // w the radius around the camera holding prints (15 m), 0 without a map
//   uniform vec4 fs_trail_far;       // the far level, the same; w its radius (FSWeatherSnowTrailRange), 0 without it
//   uniform vec4 fs_trail_near_box;  // each level's part of the texture: xy its corner's uv, zw its uv size
//   uniform vec4 fs_trail_far_box;
//   uniform float fs_trail_ref;      // agent z the b channel is relative to
//   A print applies to a surface at height z by fs_trail_level(z, b + fs_trail_ref, extra) (fsDeepSnowUtilF.glsl).
class FSSnowTrails : public LLSingleton<FSSnowTrails>
{
    LLSINGLETON_EMPTY_CTOR(FSSnowTrails);

public:
    void update(F32 dt);
    void clear();
    const fsweather::PrintStore& store() const { return mStore; }
    // The region's snowfall counter (amount x seconds while snowing): a print's strength is
    // fsweather::printStrength(fallen(region), print.fallen_at).
    F32 fallen(U64 region) const;

    // The trail map, once a frame right after update, for the main view (not in cube snapshots)
    void render();
    // The latest trail map, nullptr until drawn
    LLRenderTarget* target();
    // Counts the trail map's draws (near or far): a consumer that bakes from it (the deep snow nodes) bakes again when it changes
    U32 drawSerial() const { return mDrawSerial; }
    // fs_trail_map on unit (its own), fs_trail_rect. Without a map, or with no unit left (logged once), w is 0.
    void bindUniforms(LLGLSLShader& shader, S32 unit);
    // The GL buffers (trails off, context loss, shader reload: FSSnowMemory::release); allocated when next drawn.
    void release();
    // FSWeatherSnowTrailRange, clamped: how far from the camera the prints show (m); FSDeepSnow carves out to it
    static F32 range();

private:
    struct Foot
    {
        fsweather::FootTracker mTracker;
        LLVector3 mLastPrint;
        U32 mLastPrintFrame = 0; // LLFrameTimer frame of the last print, 0 for none
    };
    struct AvatarTrack
    {
        Foot mFeet[2]; // left, right
        fsweather::StrideTracker mStride;
        std::map<S32, LLVector3> mBodyLast; // collision volume index -> where it last pressed
        F32 mLastPosed = -1e9f;   // time of the last fully posed frame
        U32 mLastPosedFrame = 0;  // and its LLFrameTimer frame
        U32 mSeen = 0;
        // the collision volumes the prints take, by index, looked up again only when the volume array changes
        const void* mVolumes = nullptr;
        S32 mNumVolumes = -1;
        S32 mFootIndex[2] = { -1, -1 };           // left, right; -1 none
        std::vector<std::pair<S32, bool>> mBody;  // the BODY_VOLUMES: volume index, a lower leg
        // <ID> seated feet: the ground under them (agent z, -F32_MAX none) and when it was cast
        bool mWasSitting = false;
        F32 mSeatGround = -F32_MAX;
        F32 mSeatGroundAt = -1e9f;
        // </ID>
    };
    struct ObjectTrack
    {
        LLVector3 mLast; // agent space, where the prim last pressed
        F32 mLastUnderside = 0.f; // its underside there (agent z)
        U32 mSeen = 0;
    };

    // FSWeatherSnowLightMelt: a light's melt is a print (fsweather::PRINT_ALLOW_MELT) stamped once for a still light
    // near the camera, and again only when new snow has filled it partway, the light moved and came to rest, or its
    // brightness changed. Scanned twice a second.
    struct LightMelt
    {
        LLVector3 mPos;          // agent space, at the last scan
        U64 mRegion = 0;         // of the last stamp
        F32 mFallenAt = 0.f;     // the region's snowfall counter at the last stamp
        F32 mPower = 0.f;        // the brightness it was stamped with
        U32 mSeen = 0;           // mLightScanSerial of the last scan that found it
        U8 mStill = 0;           // scans in a row it has not moved
        bool mStamped = false;
    };
    void updateLightMelts(F32 dt);
    std::map<LLUUID, LightMelt> mLightMelts;
    F32 mLightScanTimer = 0.f;
    U32 mLightScanSerial = 0;

    void resetTrackers();
    // One level's prints into its part of the texture (x0: its left texel column, res: its texels across)
    void drawLevel(const std::vector<LLVector4>& instances, S32 x0, S32 res, const LLVector3& corner, F32 side, S64 corner_x,
                   S64 corner_y, F64 texel);

    fsweather::PrintStore mStore;
    std::map<U64, F32> mFallen;
    std::map<LLUUID, AvatarTrack> mAvatars;
    std::map<LLUUID, ObjectTrack> mObjects;
    F32 mLastNow = -1.f;
    U32 mLastFrame = 0;
    // Counts every change to the prints or the snow fallen on them (mStore, mFallen). render() builds its instances
    // again only when this, the camera or the regions changed since it last built them.
    U32 mStoreSerial = 0;
    U32 mBuiltSerial = 0;
    U32 mDrawSerial = 0; // see drawSerial()
    F32 mBuiltCamX = 0.f;
    F32 mBuiltCamY = 0.f;
    size_t mBuiltRegions = 0;
    bool mBuilt = false;    // mInstances is what the four above give
    F32 mUpkeepTimer = 0.f;
    F32 mFillTimer = 0.f;   // since the snow filling the prints last counted as a change (FILL_REDRAW_S)

    // The trail map
    LLRenderTarget mTarget;
    LLPointer<LLVertexBuffer> mQuad;
    U32 mPrintBuffer = 0;  // GL buffer of the prints drawn, two RGBA32F texels each (fsSnowTrailV.glsl)
    U32 mPrintTexture = 0; // its buffer texture
    size_t mPrintBufferBytes = 0; // mPrintBuffer's size: uploads that fit reuse it (glBufferSubData)
    std::vector<LLVector4> mInstances;
    std::vector<LLVector4> mDrawn; // the instances mTarget was last drawn with: unchanged, it is not drawn again
    U32 mDrawnShelter = 0;         // FSShelterMap::drawSerial as of that draw (the prints' surface test reads it)
    U32 mDrawnDebug = 0;           // FSWeatherTrailDebug as of that draw
    F32 mRefZ = 0.f;               // the b channel's reference height (agent z): the camera's, in whole 4 m steps, at the draw
    bool mValid = false;   // mTarget holds the prints for the corner below
    bool mFailed = false;  // allocation failed: not tried again until released
    S64 mCornerX = 0;      // corner, in whole texels of global coordinates
    S64 mCornerY = 0;

    // The far level (see above)
    bool mFarLayout = false;       // mTarget was allocated with room for it
    bool mFarValid = false;        // its part of mTarget holds the prints for the corner below
    F64 mFarTexel = 0.0;           // metres, from the range
    F32 mFarRange = 0.f;           // the range it was drawn for
    S64 mFarCornerX = 0;           // corner, in whole far texels of global coordinates
    S64 mFarCornerY = 0;
    std::vector<LLVector4> mFarInstances;
    U32 mFarBuiltSerial = 0;       // mStoreSerial as of its last build
    U32 mFarDrawnShelter = 0;
    U32 mFarDrawnDebug = 0;
    size_t mFarBuiltRegions = 0;
    F32 mFarRefZ = 0.f;            // mRefZ as of its last draw
    F64 mFarBuiltTime = -1.0;      // LLFrameTimer seconds of its last build
};

#endif // FS_SNOWTRAILS_H
