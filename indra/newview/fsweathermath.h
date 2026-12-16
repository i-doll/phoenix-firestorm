/**
 * @file fsweathermath.h
 * @brief Weather: wind, rain fall speed and shelter math (no viewer dependencies)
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

#ifndef FS_WEATHERMATH_H
#define FS_WEATHERMATH_H

#include "stdtypes.h"
#include "v2math.h"
#include "v3math.h"
#include "v3dmath.h"
#include "lluuid.h"

#include <deque>
#include <map>
#include <string>
#include <set>
#include <utility>
#include <vector>

// Region space: +x east, +y north, +z up.
namespace fsweather
{
    // Slow and fast sines mixed so the wind swells and drops without a visible pattern; 0..1.
    F32 gustiness(F64 t);

    // Compass degrees say where the wind comes FROM; the particles need where it goes TO.
    LLVector2 windDirFromCompass(F32 from_deg);

    struct WindParams { F32 lull; F32 gust; bool follow_region; };

    struct WindState
    {
        F32 heading_rad = 0;
        LLVector2 drift;
        F64 time = 0;
        LLVector2 velocity;
    };

    // The precipitation box is 44 m; drift is wrapped by a multiple of it so F32 keeps its precision and nothing jumps.
    constexpr F32 DRIFT_PERIOD_M = 4400.f;
    LLVector2 wrapDrift(const LLVector2& drift, F32 period_m);

    // Steps the wind; drift is integrated so changing speed never makes the particles jump.
    void advanceWind(WindState& s, const WindParams& p, F32 dt, F32 target_heading_rad);

    // Terminal speed of a raindrop (m/s) from its diameter.
    F32 rainFallSpeed(F32 diameter_mm);

    // The shelter map only re-centres after the camera moves a metre, and stays on the texel grid so it never shimmers.
    LLVector2 shelterCentre(const LLVector2& prev, const LLVector2& camera, F32 texel_m, F32 follow_m = 1.f);

    // The roof map is redrawn only when the camera moved move_m (any axis), it is max_age_s old, or its inputs changed.
    bool shelterNeedsRedraw(bool valid, const LLVector3& drawn_at, const LLVector3& camera, F32 seconds_since_draw, bool changed,
                            F32 move_m = 4.f, F32 max_age_s = 1.f);
    // A ridden linkset (an avatar seated on it) moves above this speed (m/s): a low one leaves the shelter map
    // (lldrawable.cpp), and the map is redrawn every frame while the agent rides one (fsshelter.cpp).
    constexpr F32 SHELTER_RIDDEN_MOVING_MPS = 0.05f;

    // Faint, fullbright and glowing surfaces do not keep rain off.
    constexpr F32 SHELTER_MIN_ALPHA = 0.3f; // the shelter pass's shaders test the faint part (fs_shelter_min_alpha)
    // fs_shelter_min_alpha for alpha masked surfaces: above 0 turns the stipple off, too small to change their cutoff
    constexpr F32 SHELTER_NO_STIPPLE = 1e-4f;
    bool shelterCountsBlended(F32 alpha, bool fullbright, F32 glow);

    // Topmost-surface height per texel, as the overhead depth map holds it.
    struct HeightGrid
    {
        LLVector2 origin;
        F32 texel = 1.f;
        S32 size = 0;
        std::vector<F32> top; // -1e9f where nothing is there
        F32 heightAt(const LLVector2& xy) const;
    };

    // CPU twin of the GLSL fs_sheltered_slanted: walks back up the slanted fall path looking for something in the way.
    bool shelteredSlanted(const HeightGrid& g, const LLVector3& pos, const LLVector2& wind_dir, F32 slope, bool snow);

    // Horizontal travel per metre of fall; 0 means straight down.
    F32 windSlope(F32 wind_speed, bool snow);

    // How soaked the ground is (wet) and how much water stands on it (puddle), both 0..1.
    // ice: how far the puddles have frozen over, 0..1 (FSWeatherPuddleIce). Ideas from i-doll's weather work
    // (https://github.com/i-doll/phoenix-firestorm, feat/weather).
    struct GroundState { F32 wet = 0.f; F32 puddle = 0.f; F32 ice = 0.f; };

    // Rain fills the levels toward its amount (puddles slower), dry weather empties them (slower still).
    // melt: the lying snow's level lost this step (>= 0; 0 for sand or no melt). Melting snow wets the ground and
    // fills puddles as a rain of SNOW_MELT_WET x its melt rate per second (at most 1) would, or the rain falling if
    // heavier; a level above that dries at the dry weather rate, so the ground dries as usual once the melt slows.
    // melt 0 is exactly the rule above. (A full cover melting dry, 1/300 a second, is a rain of about 0.67.)
    constexpr F32 SNOW_MELT_WET = 200.f;
    // cold: snow, sleet or hail falling or snow lying, with no rain or drizzle (and FSWeatherPuddleIce on). While cold
    // and puddles stand, they freeze over (ice toward 1 in about ICE_FREEZE_TAU seconds, from the edges in: see
    // puddleFrozenAt) and dry much slower; otherwise the ice thaws, quickly in rain, slowly once the cold is gone.
    // cold false is exactly the rule above with the ice going to 0.
    constexpr F32 ICE_FREEZE_TAU = 40.f;
    constexpr F32 ICE_THAW_RAIN_TAU = 12.f;
    constexpr F32 ICE_THAW_TAU = 60.f;
    void advanceGround(GroundState& g, F32 dt, bool raining, F32 amount, F32 melt = 0.f, bool cold = false);

    // Noise value above which a texel holds a puddle; a higher level lowers it (0.78 down to 0.53).
    F32 puddleThreshold(F32 puddle_level);
    // Weather: lying snow. The general level builds while it snows and melts after at melt_rate (snowMeltRate) a second,
    // so a full cover is gone in a few minutes. cap: the most it builds to (hail's and sleet's thin cover); above it while
    // snowing, it melts down to it at melt_rate. cap 1 is the plain rule.
    void advanceSnow(F32& level, F32 dt, bool snowing, F32 melt_rate, F32 amount, F32 cap = 1.f);
    void advanceSnow(F32& level, F32 dt, bool snowing, bool raining, F32 amount, F32 cap = 1.f) = delete; // the old form
    // How fast the lying cover goes once nothing falls, in level a second (a full cover is 1): snow melts in about
    // SNOW_MELT_DRY_S seconds in shade, twice as fast in full sun, in SNOW_MELT_RAIN_S in rain (and sleet's and hail's
    // slush); sand blows away by the wind, about SNOW_MELT_DRY_S at 6 m/s, faster in a gale, slowly in calm air, and
    // settles at the shade rate in rain. sun 0..1 (how high the sun is), sand 0 snow to 1 sand, wind_speed m/s.
    constexpr F32 SNOW_MELT_DRY_S = 300.f;
    constexpr F32 SNOW_MELT_SUN_S = 150.f;
    constexpr F32 SNOW_MELT_RAIN_S = 90.f;
    F32 snowMeltRate(bool raining, F32 sun, F32 sand, F32 wind_speed);
    // "Fill snow now" (FSWeatherFillSnow, testing): the general level at once full; the memory's cells start over from it.
    void fillSnow(F32& level);
    // Twins of the snow detail's hex lattice (softenLightF.glsl FS_SNOW_HEX_*, fsHexTileF.glsl fsHexFetch): the
    // skewed lattice coordinate of w (agent xy + fs_rain_offset, metres), and a cell id wrapped into one 768 m period
    LLVector2 snowHexSkewed(const LLVector2& w);
    LLVector2 snowHexId(const LLVector2& vtx);

    // Share of the general level a cell keeps: 1 in the open, falling to 0 a metre under cover (lee = roof top - surface).
    F32 snowShare(F32 lee);
    // A new cell's depth (one entering the memory's square, after a clear, or whose surface moved): the plain general
    // level, as soften shows beyond the square, so a camera move never uncovers a lee at once.
    F32 snowNewCell(F32 general);
    // A cell's surface moved (a prim came or went); its snow starts over as a new cell.
    bool snowSurfaceChanged(F32 stored, F32 now);
    // One step of a cell's depth: while it snows, up toward its share at the rate and down toward it at a quarter of the
    // rate (a lee thins over time); melts like the general level otherwise (melt_rate a second). cap: as advanceSnow's,
    // the share is scaled by it while snowing (fsSnowMemoryF.glsl fs_snow_cap).
    F32 snowCellStep(F32 depth, F32 share, F32 dt, F32 amount, bool snowing, F32 melt_rate, F32 cap = 1.f);
    F32 snowCellStep(F32 depth, F32 share, F32 dt, F32 amount, bool snowing, bool raining, F32 cap = 1.f) = delete; // the old form

    // CPU twin of the GLSL fs_reached_height (fsShelterF.glsl): the highest surface - d/slope over the upwind march, never below the cell's
    // own surface; -1e9 (no surface) when the cell has none.
    F32 reachedHeight(const HeightGrid& g, const LLVector2& xy, const LLVector2& wind_dir, F32 slope, bool snow);

    // Weather: snow trails. Prints are region-local metres.
    struct SnowPrint { F32 x, y; F32 heading; F32 half_len; F32 width_ratio; F32 underside; F32 allowance; F32 fallen_at; };
    constexpr F32 PRINT_ALLOW_FOOT = 0.1f;
    constexpr F32 PRINT_ALLOW_BODY = 0.15f;
    constexpr F32 PRINT_ALLOW_OBJECT = 0.3f;
    // A light's melt (FSWeatherSnowLightMelt): not a press but a round bowl under a light, its fields read differently
    // (heading: depth share, width ratio: reach above the snow, underside: the light's height; fsSnowTrailF.glsl)
    constexpr F32 PRINT_ALLOW_MELT = 0.5f;
    // A foot print's underside: the avatar's physical ground (its root less the pelvis-to-foot height) when the foot
    // volume's low point stands on or up to 0.35 m above it, so a skeleton whose feet float over the floor (a mesh body,
    // an animation, a shape) prints where the avatar stands; the volume's own low point otherwise (a foot below the
    // ground estimate, or one carried higher)
    F32 footPrintUnderside(F32 foot_low, F32 ground);
    // The height at x, y (region metres) of the plane the server reports an avatar standing on (LLVOAvatar::mFootPlane,
    // normal xyz and distance w, region coordinates: n . p = w). False with no plane (all zero: in the air, or never
    // sent) or one too steep to stand on (n.z under 0.3): the caller falls back to its own estimate.
    bool footPlaneHeight(const F32 plane[4], F32 x, F32 y, F32& z);

    // Foliage is porous (FSShelterMap, fsShelterCombineF.glsl, fsShelterF.glsl). Twins of the shaders' rules:
    // the tent's weight at an offset of -6..6 map texels (every second one), separable along x then y
    F32 foliageTentWeight(S32 offset);
    // the share of rain and snow a place under foliage cover 0..1 gets (fs_foliage_through)
    F32 foliageThrough(F32 cover);
    // how much of a surface is on top (fs_rain_on_top): the solid band's share thinned by the foliage over it, the
    // foliage's own top band in full
    F32 foliageOnTop(F32 solid_on_top, F32 cover, F32 leaves_on_top);
    // Whether a print's underside reaches a roof map texel's top: no higher than the top plus its allowance, no lower
    // than 0.3 m under it (a roof above someone walking under it stays clean). The trail map passes a print where any of
    // the four texels a bilinear read would take reaches (fsSnowTrailF.glsl), so a floor's or kerb's edge on 16 cm
    // texels does not lose the prints beside it.
    bool printReaches(F32 underside, F32 allowance, F32 texel_top);

    enum PrintEvent { NONE, PRESS };
    // Watches one foot: a press when it sets down, and one per 0.04 m it is dragged while down. Silent
    // until its history covers the 0.5 s window after a start or reset (it cannot tell down from up before);
    // a foot that is down when that window ends presses once, so the spot an avatar stands on prints.
    class FootTracker
    {
    public:
        PrintEvent advance(const LLVector3& foot, F32 now);
        void reset();
        bool down() const { return mDown; } // as of the last advance
    private:
        std::deque<std::pair<F32, F32>> mHistory; // (time, z)
        LLVector3 mLast;
        LLVector3 mAnchor; // where the last press happened
        F32 mStart = 0.f; // time of the first sample since the last reset
        bool mHasLast = false;
        bool mDown = false;
        bool mPressed = false; // pressed since the last reset
    };

    // Alternating +1/-1 for every 0.7 m of horizontal travel of the avatar root.
    class StrideTracker
    {
    public:
        int advance(const LLVector3& root, F32 now);
    private:
        LLVector3 mLast;
        F32 mTravel = 0.f;
        int mSide = 1;
        bool mHasLast = false;
    };

    bool bodyPartPresses(F32 underside, F32 lowest_volume_underside);
    // The lower legs press only at ground level (a kneeling knee); a standing shin is ~0.11 m up
    constexpr F32 LOWER_LEG_REACH = 0.05f;
    bool lowerLegPresses(F32 underside, F32 lowest_volume_underside);
    bool objectPresses(F32 speed, bool physical, bool ridden, F32 half_size_max);

    // A print fades as snow falls on it: 1 fresh, gone below 0.03 (about 842 of further fall).
    F32 printStrength(F32 fallen_now, F32 fallen_at);
    bool printGone(F32 strength);

    class PrintStore
    {
    public:
        static constexpr size_t MAX_PER_REGION = 16384;
        void add(U64 region, const SnowPrint& p);
        void keepRegions(const std::vector<U64>& keep_sorted); // drops every region not in keep_sorted (ascending)
        void clear();
        const std::deque<SnowPrint>* region(U64 r) const;
        void dropBuried(U64 region, F32 fallen_now);
        // Forgets a region's prints farther than radius (m, level distance) from cx, cy (the camera, in that region's
        // metres), so a long walk does not keep every print of the session
        void pruneFar(U64 region, F32 cx, F32 cy, F32 radius);
        // At most max_total prints in all regions: the oldest go first, from the region holding the most
        void capTotal(size_t max_total);
        size_t total() const;
    private:
        std::map<U64, std::deque<SnowPrint>> mRegions;
    };

    F32 snowThickness(F32 level);
    F32 printDepth(F32 pressed, F32 thickness);

    // The trail map's channels, twins of fsSnowTrailF.glsl (keep both in step). Ideas from i-doll's weather work
    // (https://github.com/i-doll/phoenix-firestorm, feat/weather), done our own way.
    // d: the signed distance (m) to a print's shape, negative inside.
    // The width (m) of a print's wall, from its shape's shorter half axis: 0.04 to 0.07 m, two trail map texels and more,
    // so the map never steps from one texel to the next along a diagonal edge
    F32 printWallWidth(F32 min_radius);
    // How pressed (r): 1 inside, 0.5 on the outline, 0 half a wall past it, a smooth S across the wall
    F32 printPressProfile(F32 d, F32 wall);
    // The width (m) of the rim of snow a print pushes aside, from its shape's shorter half axis: 0.06 to 0.16 m
    F32 printRimWidth(F32 min_radius);
    // The rim (g): 0 well inside the print, rising across the outline to 1 a third of the rim's width out (0.35), 0 at its
    // width. The shader then raises and lowers it by world-fixed lumps and a foot's toe-off (at most 1.4).
    F32 printRimProfile(F32 d, F32 rim_width);
    // The print shapes as signed distances (m, negative inside) at local point x (along the heading), y (across):
    // the union of two distances with a rounded join k wide
    F32 printSmoothMin(F32 a, F32 b, F32 k);
    // An oval of half axes rx, ry (the close approximation the shader takes, exact on its axes)
    F32 printOvalDistance(F32 x, F32 y, F32 rx, F32 ry);
    // A sole of half length rx and half width ry, its toe toward +x: a heel and the ball of the foot joined smoothly
    F32 printSoleDistance(F32 x, F32 y, F32 rx, F32 ry);
    // A capsule along x of half length rx and radius ry (ry <= rx): a moving prim's runner or wheel
    F32 printCapsuleDistance(F32 x, F32 y, F32 rx, F32 ry);
    // The surface level rule (b holds the sole's height): how much a print whose sole was at sole_z applies to a surface
    // at surface_z. 1 on the level it was made on, 0 on a floor above or below it (the ground under a walkway, a deck
    // over the snow), soft over PRINT_LEVEL_SOFT. The band matches what the trail map's draw lets through
    // (printReaches: the sole at most an allowance, 0.3 m, above the surface and 0.3 m below it), with a margin.
    // extra_below widens it for a surface that stands higher than the sole by more (the deep layer's top, by its
    // thickness). Twin of fs_trail_level (fsDeepSnowUtilF.glsl).
    constexpr F32 PRINT_LEVEL_ABOVE = 0.35f; // the sole above the surface
    constexpr F32 PRINT_LEVEL_BELOW = 0.35f; // the sole below the surface
    constexpr F32 PRINT_LEVEL_SOFT = 0.1f;
    F32 printOnLevel(F32 surface_z, F32 sole_z, F32 extra_below);
    // How many prints fill a gap of dist metres a source moved since its last print, one per step, at most max_steps:
    // 1 when it moved no more than a step (or dist is not a number)
    S32 printDragSteps(F32 dist, F32 step, S32 max_steps);
    // A seated avatar's foot presses only near the land under it (a sled's rider, legs hanging over the side), not
    // from a seat high above it; the trail map's surface test then decides whether it reaches the snow
    constexpr F32 SEATED_FOOT_REACH = 0.35f;
    bool seatedFootPresses(F32 foot_low, F32 land_z);

    // Deep snow (mirrored by GLSL twins): a grid of real depth around the avatar, fine at the centre
    struct DeepSnowGrid { S32 n; F32 reach; };
    // The deep snow range (FSWeatherDeepSnowRange): up to DEEP_SNOW_DETAIL_MAX it spreads the finest detail; past it the
    // finest detail stays as at DEEP_SNOW_DETAIL_MAX and the coarser extension rings carry the layer on out to the range
    constexpr F32 DEEP_SNOW_DETAIL_MAX = 35.f;
    constexpr F32 DEEP_SNOW_REACH_MAX = 200.f;
    DeepSnowGrid deepSnowGrid(U32 quality, F32 range); // N from quality, reach the range clamped to 5-200 m
    // The finest cell: a quarter of the mean cell over min(reach, DEEP_SNOW_DETAIL_MAX)
    F32 deepSnowFineCell(const DeepSnowGrid& g);
    LLVector3d deepSnowCentre(const LLVector3d& avatar_global, const DeepSnowGrid& g);
    // The grid's nodes along one axis on world-fixed lattices, so walking does not resample the ground under them: node m
    // (-N/2..N/2, from the centre) at this many fine cells from the centre. Rings of spacing 1, 2, 4, 8 and 16 fine cells,
    // 11, 8, 6, 4 and 3 32nds of N/2 nodes each, about the reach (the detail range) in all; past N/2 the extension rings
    // of 32, 64, 128 and 256 fine cells, N/32 nodes each (the last on past its end), out to the far reach
    // (deepSnowExtension). Ring k's nodes lie on the global multiples of its spacing (phase: the centre's global fine cell
    // index mod 256), each ring starting at the first after the ring inside it ends. Moving the centre one fine cell moves
    // the nodes of ring k over the same world points, by one node every 2^k cells, instead of sliding every node over the
    // ground. Mirrored by fs_deep_axis (fsDeepSnowUtilF.glsl).
    F32 deepSnowAxis(S32 m, S32 phase, S32 half);
    // The extension nodes each side past N/2 that reach outer (m, the far reach) from the centre on every phase: 0 when
    // the detail range reaches it already; at most DEEP_SNOW_MAX_EXTENSION
    constexpr S32 DEEP_SNOW_MAX_EXTENSION = 64;
    S32 deepSnowExtension(const DeepSnowGrid& g, F32 outer);
    // The cells' size about an offset p (fine cells) along an axis: continuous, at least the spacing of the node there
    // and at most twice it (mirrored by fs_deep_spacing, fsDeepSnowUtilF.glsl)
    F32 deepSnowSpacing(F32 p, S32 half);
    // The centre's phase along one axis: its global fine cell index (centre / fine cell, whole) mod 256
    S32 deepSnowPhase(F64 centre_global, const DeepSnowGrid& g);
    F32 deepSnowThickness(F32 level);
    F32 deepSnowHeight(F32 level, F32 pressed, F32 edge, F32 rim, F32 facing);
    // 1 inside, 0 before the grid's edge; u, v: the offset from the grid centre in reaches (metric, so the fade stays
    // put on the ground while the rings' spacing changes under it)
    F32 deepSnowRim(F32 u, F32 v);
    F32 deepSnowMapFade(F32 dist_to_map_edge);
    F32 deepSnowFade(F32 u, F32 v, F32 dist_to_map_edge);
    bool deepSnowJump(F32 dz, F32 slope_dz);
    // The edge field's mask: whether a roof map texel ends the layer: no surface, under water (below water_z + 0.05, as
    // deepSnowValid), cover not whole (eff_level: level x foliage x facing, as deepSnowCovers), or the upper side of a
    // jump to a neighbouring texel (a block's top edge, a kerb's top; the ground at a wall's foot is the lower side and
    // keeps its snow up to the wall)
    bool deepSnowEdgeEnd(F32 surface, F32 water_z, F32 eff_level, bool upper_of_jump);
    // Twin of fsDeepSnowNodeF.glsl's fs_deep_end_texel, the mask at texel (x, y) of a size x size roof map (top, row
    // major; outside it no surface) with level (level x foliage, the same layout) and water_z: deepSnowEdgeEnd of the
    // texel (its facing from the slopes one texel either side, the side with the smaller change so a kerb does not tilt
    // it), the upper side of a jump (a pair that jumps against the slopes on both its sides: a block's or kerb's top
    // edge), or above a neighbour lower by more than 5 cm and itself too steep (by its steeper side) or too low: a
    // crease's top, so the bank reaches about 0 before the crease, not on it
    bool deepSnowEndTexel(const std::vector<F32>& top, const std::vector<F32>& level, S32 size, S32 x, S32 y, F32 texel,
                          F32 water_z);
    // The edge field at texel (x, y) of a size x size end mask (row major, deepSnowEdgeEnd; outside it the nearest texel's):
    // the signed distance (m, texel: the roof map's texel) to where the layer must end, + where it may lie. The mask
    // blurred by a Gaussian of one texel (9 x 9 taps), its share inverted through the Gaussian's own profile: exact for a
    // straight end at any angle out to about 3.3 texels, and its 0 contour a smooth curve, not the texels' staircase.
    // World-fixed, as the roof map's texels are.
    F32 deepSnowEdgeField(const std::vector<U8>& end, S32 size, S32 x, S32 y, F32 texel);
    // The width (m) of the bank where the layer ends, the edge field's distance over which it rises to its full height
    constexpr F32 DEEP_SNOW_BANK = 0.45f;
    // The height's scale at an edge field distance: smoothstep(0, DEEP_SNOW_BANK, dist). Depends on the world point
    // only, not on the grid's lattice, so a ring's spacing changing under the bank does not move it.
    F32 deepSnowBank(F32 dist);
    // The height's scale before a lee: the distance (m) to where the effective level falls to 0.65, level over its
    // gradient (per m), 0 there and 1 from width m (deepSnowLeeWidth).
    // Continuous, so the bank follows the level field. lee_level is the blurred effective level, eff_level the node's own.
    // Capped by the blur's extra lowering of the thickness's band, smoothstep(0.65, 0.9, lee_level) over the same of
    // eff_level, at most 1 (the thickness applies the band itself): on a crest of the field (a narrow tongue of whole
    // cover between two lees) the gradient is about 0 and only the blurred level shows the lee
    F32 deepSnowLeeEdge(F32 lee_level, F32 grad_len, F32 width, F32 eff_level);
    bool deepSnowValid(F32 surface, F32 water_z, F32 level, bool in_maps);
    // A node's r in the node target: its height (>= 0) where the cover is whole, DEEP_SNOW_LOW where only the level is too
    // low (drawn at the lift, the layer's end cut per pixel by deepSnowCovers), DEEP_SNOW_HARD where nothing may lie
    // (no surface, water, outside the maps), DEEP_SNOW_ROUGH on a ragged surface (a canopy, a chair's seat: deepSnowRough)
    constexpr F32 DEEP_SNOW_HARD = -1.f;
    constexpr F32 DEEP_SNOW_LOW = -2.f;
    constexpr F32 DEEP_SNOW_ROUGH = -3.f;
    bool deepSnowHardInvalid(F32 r);
    bool deepSnowRoughNode(F32 r);
    // A rough corner drops its triangle unless lowered (deepSnowLowered: it stands across a jump above the triangle's
    // lowest corner that is not rough), so the layer goes on at the floor under a seat or a canopy's edge
    bool deepSnowRoughDrops(F32 r, bool lowered);
    // Drawn when no corner is hard invalid and at least one corner is valid (r >= 0)
    bool deepSnowTriangle(F32 r0, F32 r1, F32 r2);
    // What the slope may change the surface across a cell of ex by ey m: the steepest of the corners' slopes (sx, sy:
    // dz/dx, dz/dy), valid corners only (r >= 0), so a low node's steep slope never lets a triangle hang as a curtain.
    // Each axis's slope counts up to DEEP_SNOW_HOLD_SLOPE: a steeper bank is a jump, so the layer ends at it and the flat
    // cover shows on it, instead of a triangle spanning it as a sheet of stretched snow.
    constexpr F32 DEEP_SNOW_HOLD_SLOPE = 1.f; // 45 degrees
    F32 deepSnowSlopeAllow(const F32 r[3], const F32 sx[3], const F32 sy[3], F32 ex, F32 ey);
    // Whether a drawn triangle's corner of surface s stands across a jump above its lowest corner's surface s_min: it
    // then goes down to that corner (its surface and height), so the layer goes on under an overhang or to a kerb's foot
    bool deepSnowLowered(F32 s, F32 s_min, F32 slope_allow);
    // Whether a roof map texel's top h stands above the layer's top: higher by more than the flat cover's band above a
    // surface (0.05 m, widened on a slope by slope x texel x 1.5, at most 0.15 m, as the flat cover's on_top). The
    // layer's fragments end where the four nearest texels, weighted bilinearly, do past one half.
    bool deepSnowStands(F32 h, F32 top, F32 slope, F32 texel);
    // Per pixel: whether the layer covers a point of effective level eff_level (level x facing), so it ends on the
    // level field's own 0.65 isoline, not on the grid
    bool deepSnowCovers(F32 eff_level);
    // Rough surface (a tree canopy): the probe directions in which the roof map jumps within 0.30 m, a bit each
    // (1 +x, 2 -x, 4 +y, 8 -y). True (the node is invalid) from 3 directions, or 2 opposite ones (a strip too narrow to
    // hold the layer); a kerb or hedge top's edge jumps in one, a corner of a roof or step in two neighbouring ones.
    bool deepSnowRough(S32 jumping_mask);
    // The level deep snow goes by: the flat cover's own depth, level x facing (its slope band), so the layer is valid
    // and whole only where the flat cover is
    F32 deepSnowEffectiveLevel(F32 level, F32 facing);
    // The rough rule's probe 0..2 distance: 0.06, 0.15, 0.30 m whatever the cell (deepSnowRough), so a roof or block top
    // of a metre or two keeps its layer far from the avatar, where the cells are coarse
    F32 deepSnowRoughProbe(S32 probe);
    // The width (m) of the bank before a lee (deepSnowLeeEdge): at least the edge field's bank and two snow memory cells,
    // so the bank does not show the memory's cells. Not the grid's cells: the bank stays where it is on the ground while
    // the rings' spacing changes under it.
    F32 deepSnowLeeWidth(F32 mem_cell);
    // Whether a node (r) brings its eight neighbours down to the lift: hard invalid (a hole) or rough, ends the edge field
    // does not see (outside the maps, a canopy). A slope's or a lee's end is the edge field's: its bank is already 0 there.
    bool deepSnowLiftsNeighbour(F32 r);
    // A low node: DEEP_SNOW_LOW less how far under the lift the node pass puts it (up to 0.4 m, so the line from a raised
    // neighbour comes down to the lift where the layer's end is cut), -2.4 .. -2
    bool deepSnowLowNode(F32 r);
    // The height the grid draws a node at (r: the node's value): the lift less its depth under it for a low node, the
    // 8 mm lift where any of its eight neighbours lifts it (deepSnowLiftsNeighbour: a corner of a dropped triangle, so a
    // hole ends at the flat cover, not in a cliff), its own height otherwise
    F32 deepSnowGridHeight(F32 r, bool lifted);

    // Snow lying on an avatar (0..1), one step of dt s (a dt over 1 counts as 1, a negative one as 0, NaN leaves it): it
    // builds while snowing and not covered at (0.2 + snowing) / 180 per s; else it melts: -1/60 in rain, -1/120 under
    // cover, -1/600 in dry open air. snowing and raining are 0..1 (0 when that weather is not falling).
    F32 avatarSnowStep(F32 snow, F32 dt, F32 snowing, F32 raining, bool covered);
    // Wetness of an avatar (0..1): snow_melted (>= 0, the snow lost this step) adds first; then in rain and not covered it
    // grows (0.2 + raining) / 75 per s; else it dries (-1/300 under cover, -1/180 in the open), also in rain under
    // cover; a step that melted snow does not dry
    F32 avatarWetStep(F32 wet, F32 dt, F32 raining, F32 snow_melted, bool covered);

    // Avatars drawn with snow and wetness hold a slot 1..AVATAR_SLOTS (0: none). key: the avatar, dist: from the camera
    constexpr S32 AVATAR_SLOTS = 32;
    struct SlotCandidate { U64 key; F32 dist; S32 slot; };
    // Keeps every candidate's slot, gives the free ones to the nearest unslotted, then moves a slot from the farthest
    // slotted to an unslotted one only when that is at least margin nearer, so slots don't flip in a crowd. Candidates
    // missing from c (gone) free their slots; a slot out of range or held twice is dropped.
    void assignSlots(std::vector<SlotCandidate>& c, F32 margin);
    // Thunderstorm. rain: the amount on the scale before the maximum was tripled, clamp(3 x amount, 0, 1); 0 in snow
    F32 stormRain(F32 amount, bool snow);
    // Rain with thunder on is 20 % heavier (amount x 1.2, at most max); snow and thunder off are left alone
    F32 stormBoost(F32 amount, bool thunder_on, bool snow, F32 max);
    // Mean seconds between strikes: 70 x (10/70)^t x 4^(1 - 2f), t = (rain - 0.4) / 0.6 clamped, f the Strikes slider 0..1
    F32 thunderMeanInterval(F32 rain, F32 strikes);

    // xorshift64, so a seeded strike or bolt is the same every run
    struct ThunderRng
    {
        U64 s;
        explicit ThunderRng(U64 seed = 1) : s(seed | 1) {}
        F32 next();       // [0, 1)
        F32 signedNext(); // [-1, 1)
    };
    // Seconds until the next strike: exponential with mean thunderMeanInterval, clamped 2..480; the first of a storm
    // just begun (storm_begun) 3..8
    F32 thunderNextWait(ThunderRng& rng, F32 rain, F32 strikes, bool storm_begun);

    struct Stroke { F32 at; F32 amp; }; // s after the strike began; brightness
    struct Strike
    {
        F32 leader = 0;   // s of the stepped leader before the first stroke
        std::vector<Stroke> strokes;
        F32 distance = 0; // m
        LLVector2 dir;    // unit, toward the strike
        bool bolt = false;
        bool close = false; // now and then (1 in 15) a loud strike 80-250 m away
    };
    // distance < 0: random, 300 m to 6 km (log-uniform), or 1 in 15 close at 80-250 m
    Strike makeStrike(ThunderRng& rng, F32 distance);
    // The flash now (t: s since the strike began): the sum over strokes begun; 0 once the strike is forgotten (1.5 s)
    F32 flashAt(const Strike& s, F32 t);
    // The bolt's brightness relative to its first stroke; forks light with the first stroke only
    F32 boltLight(const Strike& s, F32 t, bool fork);

    F32 thunderDelay(F32 d); // s the clap comes after the flash
    F32 thunderGain(F32 d); // ordinary claps; a close strike's clap is 1.0 (Strike::close)
    enum ThunderClip { CLIP_CRACK1, CLIP_CRACK2, CLIP_DOUBLE, CLIP_ROLL, CLIP_FAR };
    ThunderClip thunderClip(F32 d, F32 r, bool close = false); // r: 0..1 random; close: always a crack

    // One segment of a bolt, in the strike's frame: x across the view, y away, z up from the strike's ground
    struct BoltSegment { LLVector3 a, b; F32 weight; bool fork; };
    // 64 joined segments of the main channel (weight 1) from the cloud base to the ground, then 2-5 thinner forks
    std::vector<BoltSegment> makeBolt(ThunderRng& rng);

    // Loop gains of the rain sound; the light and roof loops are recorded 6.2 dB louder than the heavy one, so they play at 0.49
    struct RainMix { F32 light, heavy, roof; };
    RainMix rainMix(F32 rain, F32 openness, F32 roof_cover, F32 roof_dist, F32 height_above, F32 underwater_depth);

    // Footsteps. rainHash, rainNoise, groundGradNoise and groundPattern mirror fs_rain_hash, fs_rain_noise,
    // fs_ground_gnoise and fs_ground_pattern in the shaders (app_settings/shaders/class1/environment/fsRainNoiseF.glsl);
    // keep them in step
    F32 rainHash(F32 x, F32 y);
    F32 rainNoise(F32 x, F32 y, F32 period);
    // Gradient noise (fs_ground_gnoise), about -0.7..0.7: x, y in lattice nodes, the lattice wrapped every period nodes,
    // salt keeping lattices apart
    F32 groundGradNoise(F32 x, F32 y, F32 period, F32 salt);
    // g: agent xy plus the region's fs_rain_offset. The puddles' and thin snow's patch field (fs_ground_pattern): round
    // gradient noise blobs on two turned lattices and a light warp, 0..1, repeating every 768 m
    F32 groundPattern(F32 gx, F32 gy);
    // The puddles' fine rim (fs_puddle_edge up close), about -0.04..0.04, added to the pattern for the puddles only
    F32 puddleEdge(F32 gx, F32 gy);
    // How much the slope lowers the puddle field (fs_puddle_slope_bias): -6 x (0.996 - normal z), nothing below about 5
    // degrees (a bump map's tilt), so puddles shrink on a gentle slope and none stand past about 25 degrees
    F32 puddleSlopeBias(F32 normal_z);
    // The puddle's share at puddle field value pattern (the ground pattern, plus its fine rim and the slope bias for a
    // surface): a soft rim from the threshold - 0.04 to + 0.08, half at + 0.02 (fs_puddle_share at its close width)
    F32 puddleAt(F32 pattern, F32 puddle_level);
    // How much of a puddle at this pattern value has frozen at ice level ice (0..1): the shallow edges first (the
    // pattern just above the threshold), all of it at ice 1. Twin of fsSnowPassF.glsl fs_puddle_frozen at its close
    // edge width; keep both in step.
    F32 puddleFrozenAt(F32 pattern, F32 puddle_level, F32 ice);
    F32 snowCoverAt(F32 pattern, F32 snow_level); // thin-snow cover with the detail term at its mean
    // Light bounced off the lying cover (softenLightF.glsl fs_snow_bounce): the share of the ground it covers around the
    // camera (all of it from level 0.6, as snowCoverAt) times its albedo (0.8 snow to 0.35 sand) times 0.6, so a lit
    // snowfield fills shadowed undersides softly; 0 with no cover
    F32 snowBounce(F32 snow_level, F32 sand);
    // Blowing snow or sand (fsPrecipitationV.glsl blow()): 0..1, from a wind of 5 m/s up to full at 12 m/s, times the
    // cover from level 0.2 up to full at 0.5; 0 calm or bare (NaN takes 0)
    F32 blowStrength(F32 wind_speed, F32 snow_level);

    enum StepSurface { STEP_NORMAL, STEP_SNOW, STEP_PUDDLE, STEP_WET };
    struct StepInputs
    {
        bool weather_on = false, lying_snow = false, puddles_on = false;
        F32 snow_level = 0.f, wet_level = 0.f, puddle_level = 0.f, pattern = 0.f, normal_z = 1.f;
        F32 ice_level = 0.f; // the puddles' ice (GroundState::ice, 0 with FSWeatherPuddleIce off): a frozen puddle steps as hard ground
        F32 puddle_edge = 0.f; // puddleEdge at the spot, added to the pattern for the puddles only (not the snow)
        bool outdoors = false;
        bool below_water = false; // ground under the water line + 0.05 m: the shaders draw no snow, puddle or wet there
    };
    // Outdoors and above water only; snow (level >= 0.15, normal z > 0.7, cover > 0.5), puddle (puddleAt > 0.5 on the
    // field pattern + puddle_edge + puddleSlopeBias(normal z), as fs_pass_rain; frozen over (puddleFrozenAt > 0.5) it
    // steps as normal ground), wet (> 0.3)
    StepSurface chooseStep(const StepInputs& in);

    // A take at random, never the one before (count >= 2)
    struct TakePicker
    {
        U32 last = ~0u;
        U32 pick(U32 count, F32 r);
    };

    F32 hushGain(F32 snow, F32 openness); // 0.25 x snow x (0.35 + 0.65 openness)

    // A foot landing, relative to the foot's own lowest elevation over the last 0.75-1.5 s (two 0.75 s buckets), so
    // heels, a hover height or an AO that keeps the ankle off the ground still step. A landing is the elevation falling
    // to baseline + 0.05 m after being above baseline + 0.08 m. A baseline at or below 0 is the old rule (step at
    // <= 0.05 m after being above it). A gap over 1.5 s (no footstep animation) starts afresh, raised = false.
    struct FootfallDetector
    {
        F32 min_now = 0.f;
        F32 min_before = 0.f;
        F64 bucket_start = -1.0;
        bool raised = false;
        bool update(F32 elev, F64 now); // true on a landing
        F32 baseline() const;
    };

    // Puddle trails: the ripple grid around the camera, the dip a foot makes, and when the maps are kept.
    constexpr S32 PUDDLE_GRID_CELLS = 512;
    constexpr F32 PUDDLE_CELL_M = 0.05f;
    struct GridShift { S32 x, y; bool restart; };
    GridShift gridShift(S64 old_x, S64 old_y, S64 new_x, S64 new_y, S32 cells); // restart when |shift| >= cells
    S64 gridCorner(F64 camera_global, F64 cell, S32 cells); // floor(camera / cell) - cells / 2
    F32 puddleDip(F32 foot_length, F32 speed); // metres, negative
    enum FootSource { FOOT_NONE, FOOT_DIP, FOOT_DRAG };
    FootSource footSourceKind(PrintEvent press, F32 moved_while_down);
    bool keepMaps(bool feature_on, F32 now, F32 last_source); // true up to 6 s after the last source
    // <FS:Trish> Weather: RLVa control (@setweather, rlvhandler.cpp)
    // "weather: rain|snow|dust|sleet|hail|drizzle|off [amount 0-100] [wind lull gust] [from deg] [thunder 1-3]
    // [fog 0-100] [tint <r> <g> <b> | tint #rrggbb] [tintstrength 0-100] [fallspeed 25-400] [flutter 0-100]
    // [look normal|blood|ash|acid|autumn] [northernlights 0-100] [snowdepth 0-100] [puddles 0-100]
    // [fogtint <r> <g> <b> | fogtint #rrggbb] [fogtintstrength 0-100]", first line only. A tint (or fog tint) without
    // its strength is at full strength. The tint colours what falls, the lying cover and the puddles; the fog tint
    // colours the fog and dust haze. "look <name>" is shorthand for a tint, strength, fall speed and flutter (tintPreset); a later
    // word overrides what it set. "snowdepth" and "puddles" hold the lying cover's level and the puddles' fill at that
    // percent while the weather is set, whatever falls.
    struct ScriptWeather
    {
        enum Kind { OFF, RAIN, SNOW, DUST, SLEET, HAIL, DRIZZLE };
        Kind kind = OFF;
        F32 amount = 0.5f;          // 0..1
        bool has_wind = false;
        F32 wind_min = 0.f, wind_max = 0.f; // 0..1, max >= min
        bool has_from = false;
        F32 from = 0.f;             // compass degrees, [0, 360)
        U32 thunder = 0;            // 0..3, only kept for RAIN, DUST and HAIL (0 otherwise)
        F32 fog = 0.f;              // 0..1, with any kind; "off fog 60" is fog alone
        S32 tint = -1;              // "tint": 0xRRGGBB (sRGB), -1 none (the user's own tint)
        S32 tint_strength = -1;     // "tintstrength": 0..100, -1 none
        S32 fall_speed = -1;        // "fallspeed": percent of the natural fall, 25..400, -1 none
        S32 flutter = -1;           // "flutter": 0..100, -1 none
        S32 northern_lights = -1;   // "northernlights <0-100>": 0..100, -1 none (the user's own setting)
        S32 snow_depth = -1;        // "snowdepth <0-100>": the lying cover held at 0..100, -1 none (the weather's own)
        S32 puddles = -1;           // "puddles <0-100>": the ground's wetness and puddles held at 0..100, -1 none
        S32 fog_tint = -1;          // "fogtint": 0xRRGGBB (sRGB), -1 none (the fog's own colour)
        S32 fog_tint_strength = -1; // "fogtintstrength": 0..100, -1 none
        bool operator==(const ScriptWeather&) const = default;
    };
    enum class CommandParse { NotController, Invalid, Valid };
    CommandParse parseWeatherCommand(const std::string& text, ScriptWeather& out); // out written only when Valid
    F32 thunderStrikes(U32 thunder); // 1->0, 2->0.5, 3->1 (0 unused)
    // The words parseWeatherCommand reads back to the same weather, without the "weather:" prefix (@getweather)
    std::string formatWeatherCommand(const ScriptWeather& w);
    // Ground actions (@setweather:clearsnow=force and the others): done at once, they do not change the weather.
    // words: the option, lower case, spaces trimmed (FSWeatherScript::force); NoAction for anything else.
    enum class WeatherAction { NoAction, ClearSnow, FillSnow, FillPuddles, ClearPuddles };
    WeatherAction parseWeatherAction(const std::string& words);
    // </FS:Trish>
    // <FS:Trish> Weather: gates
    struct WeatherGates { bool loaded; bool showing; };
    // loaded = user_on || keep_ready || script_hold; showing = script_hold ? !script_off : user_on (script_hold: RLVa
    // @setweather=n, script_off: the held weather says off).
    WeatherGates weatherGates(bool user_on, bool keep_ready, bool script_hold, bool script_off);
    // </FS:Trish>
    // <FS:Trish> Weather: fog and dust
    // The fog's e-folding distance (m) at the ground for a fog level 0..1: 1200 m at 0 down to 24 m at 1, so a thin
    // mist at 0.2 still shows hills hazy and a thick fog at 1 hides a building 70 m away. Above the ground the fog
    // thins by exp(-height / FOG_HEIGHT_M).
    F32 fogVisibility(F32 fog);
    constexpr F32 FOG_HEIGHT_M = 25.f;
    // Dust's own haze: the e-folding distance at the ground for a dust amount 0..1 and wind speed (m/s), thicker with
    // wind (2000 m at amount 0 with no wind, down to about 30 m at amount 1 in a gale); it thins with height by
    // DUST_HEIGHT_M. A very large distance when the amount is 0.
    F32 dustVisibility(F32 amount, F32 wind_speed);
    constexpr F32 DUST_HEIGHT_M = 60.f;
    // Two hazes as one: the extinctions add (1 / visibility), so the result is the shorter visibility, shortened more.
    F32 combineVisibility(F32 a, F32 b);
    // Two fog levels 0..1 as one, neither cancelling the other: 1 - (1 - a)(1 - b)
    F32 combineFog(F32 a, F32 b);
    // Mist after rain: one step toward its target, a share of the ground's wetness while it is not raining (0 while it
    // rains), over about 20 s, so a shower leaves mist that fades as the ground dries.
    constexpr F32 MIST_AFTER_RAIN_SHARE = 0.35f;
    F32 mistStep(F32 mist, F32 dt, bool raining, F32 wet);
    // Lying sand builds this much slower than snow at the same amount
    constexpr F32 DUST_BUILD_SHARE = 0.5f;
    // The lying cover's material, 0 snow to 1 sand, one step of dt s while snow (falling 0) or dust (falling 1) falls
    // at amount (the build rate's, as advanceSnow takes it): what falls mixes in by the share of the cover it adds
    // (from level_before to level_after), and at least by the share an empty cover would fill in the step, so a full
    // cover still turns over; snow falling on old sand whitens it as it buries it. With no cover it is what falls.
    // Call only while something falls: a cover that thins after keeps its material.
    F32 lyingMaterial(F32 material, F32 level_before, F32 level_after, F32 falling, F32 dt, F32 amount);
    // </FS:Trish>

    // Weather: the tint over what falls (FSWeatherTint, FSWeatherTintStrength) and how it falls (FSWeatherFallSpeed,
    // FSWeatherFlutter), like an environment's tint. Ideas from i-doll's weather work
    // (https://github.com/i-doll/phoenix-firestorm, feat/weather), done our own way.
    struct WeatherTint
    {
        LLVector3 tint{ 1.f, 1.f, 1.f }; // what falls is multiplied by mix(1, tint, tint_amount) (linear colour)
        F32 tint_amount = 0.f;           // 0 none
        F32 opacity = 1.f;               // times what falls' opacity (a coloured fall shows a little more)
        F32 fall = 1.f;                  // times its fall speed
        F32 flutter = 0.f;               // metres of side to side flutter added to every drop or flake
        LLVector3 cover{ 1.f, 1.f, 1.f };// the lying cover's colour times this (the tint, gentled) ...
        F32 cover_amount = 0.f;          // ... by this share, 0 none
        LLVector3 puddle{ 0.f, 0.f, 0.f };// the puddles take a faint film of this colour (linear) ...
        F32 puddle_amount = 0.f;         // ... at most this share of them, 0 none
    };
    constexpr F32 FALL_SPEED_MIN = 0.25f;
    constexpr F32 FALL_SPEED_MAX = 4.f;
    constexpr F32 FLUTTER_MAX_M = 0.5f; // metres of flutter at FSWeatherFlutter 1
    // colour: sRGB 0..1 each, as the colour swatch gives it; strength 0..1; fall_speed times the natural fall
    // (FALL_SPEED_MIN..MAX); flutter 0..1. White or strength 0 leaves the colours exactly as they are (amounts 0,
    // opacity 1); fall_speed 1 and flutter 0 leave the motion. Out of range values are clamped, NaN takes the neutral.
    WeatherTint weatherTint(const LLVector3& colour, F32 strength, F32 fall_speed, F32 flutter);
    // "look <name>" (RLVa @setweather): shorthand for a tint (sRGB 0..255), its strength (0..100), the fall speed
    // (percent) and the flutter (0..100). Names: normal, blood (or bloodrain), ash, acid (or acidrain), autumn.
    struct TintPreset
    {
        const char* name;
        U8 r, g, b;
        U8 strength;
        U16 fall_percent;
        U8 flutter;
    };
    const TintPreset* tintPreset(const std::string& word); // nullptr for an unknown word

    // Weather: northern lights (FSWeatherNorthernLights). How strong they show 0..2: mode 0 off; 1 at night while the
    // weather's sky is clear (fading out as the sky's cloud cover passes 0.3 to 0.7, the amount falling passes 0.05 to
    // 0.3 and the fog 0.2 to 0.6); 2 at night whatever the weather. Night: none with the sun above 6 degrees below the
    // horizon, full from 15 degrees below. strength: FSWeatherNorthernLightsStrength (0..2); NaN anywhere takes 0.
    // Ideas from i-doll's weather work (https://github.com/i-doll/phoenix-firestorm, feat/weather), done our own way.
    F32 northernLightsStrength(U32 mode, F32 strength, F32 sun_elevation_deg, F32 cloud, F32 amount, F32 fog);

    // Weather: debris (FSWeatherDebris). Ideas from i-doll's weather work (https://github.com/i-doll/phoenix-firestorm,
    // feat/weather), done our own way. Leaves fall in a world fixed box around the camera and blow along with the wind,
    // land on the topmost surface (the roof map's) and lie for LEAF_LIE_S, then fade over LEAF_FADE_S and fall again
    // (fsPrecipitationV.glsl leaf()). Tumbleweeds roll along the ground in a strong wind.
    constexpr U32 DEBRIS_MAX_LEAVES = 512;
    constexpr U32 DEBRIS_TUMBLEWEEDS = 4;
    constexpr F32 LEAF_LIE_S = 6.f;
    constexpr F32 LEAF_FADE_S = 3.f;
    // How many leaves fall: amount (FSWeatherDebrisAmount 0..1) times the most, a third of them in a calm and all of
    // them from 8 m/s of wind, times the quality's share (0..1); at most DEBRIS_MAX_LEAVES, 0 for NaN.
    U32 debrisLeafCount(F32 amount, F32 wind_speed, F32 quality_share);
    // A leaf's opacity by the seconds since it landed: 1 while falling (negative) and for LEAF_LIE_S after landing,
    // then a smooth fade to 0 over LEAF_FADE_S, and 0 after. Twin of fs_leaf_lie in fsPrecipitationV.glsl.
    F32 leafLieFade(F32 lie_s);
    // How strongly tumbleweeds show, 0..1: none below 6 m/s of wind, all from 11 m/s; half as many but rain or a calm
    // sky (dust storms bring them); none while snow or sand lies thicker than 0.2 (cover 0..1).
    F32 tumbleweedTarget(F32 wind_speed, bool dust, F32 cover);
    // One step of an even ease toward target, over about tau s (the tumbleweeds' strength, not following each gust)
    F32 easeToward(F32 value, F32 target, F32 dt, F32 tau);

    // Weather: rainbow. How strong it shows, 0..1: the sun up and low (none at or above 42 degrees, fading in from
    // the horizon and out from 32 degrees), light rain falling (rain 0..1, fading out from 0.35 to 0.7) or rain that
    // stopped since_rain s ago (fading out from 10 s to 75 s; negative: never rained), and the sky's cloud cover 0..1
    // dimming it.
    F32 rainbowStrength(F32 sun_elevation_deg, F32 rain, F32 since_rain, F32 cloud);

    // Weather: storms push flexible prims harder. The region's wind at a section plus the weather's wind (add,
    // its share already applied), the sum's speed capped at cap m/s; with add zero the region's wind as it is.
    LLVector3 stormFlexiWind(const LLVector3& region, const LLVector3& add, F32 cap);

    // Weather: drops on the camera lens. A few dozen drops in screen space: x, y the centre (0..1, y up), r the
    // radius in screen heights, wet their strength 1..0 (they fade as they dry), vy how fast one slides down
    // (screen heights per second, 0 for one that sits). The shape is fixed per drop: seed (0..1) picks its outline's
    // wobble and squash in the shader, lump (0..1.5) scales that wobble and grows when drops merge. trail is the
    // length of the thin wet trail a sliding drop leaves above it (screen heights); it shrinks from its far end once
    // the drop stops.
    struct LensDrop
    {
        F32 x, y, r, wet, vy;
        F32 seed = 0.f;
        F32 lump = 0.f;
        F32 trail = 0.f;
        // 0..1, how far a sliding drop is drawn out into a teardrop
        F32 stretch() const;
    };
    class LensDrops
    {
    public:
        static constexpr size_t MAX = 32;
        // A drop slides once it is this large (screen heights)
        static constexpr F32 SLIDE_R = 0.02f;
        // The longest wet trail (screen heights)
        static constexpr F32 TRAIL_MAX = 0.14f;
        // rain: how hard rain strikes the lens 0..1 (0 dry, sheltered or looking away); aspect: width / height.
        // In rain drops land at up to 6 a second, the larger ones slide and merge with what they meet; with none
        // they all dry within about 4 s. dt over 0.25 counts as 0.25, NaN or negative as 0.
        void step(F32 dt, F32 rain, F32 aspect, ThunderRng& rng);
        const std::vector<LensDrop>& drops() const { return mDrops; }
        void clear() { mDrops.clear(); mSpawn = 0.f; }
    private:
        std::vector<LensDrop> mDrops;
        F32 mSpawn = 0.f;
    };

    // Weather: what the weather leaves on the whole lens, each 0..1: wet a soft wet sheen with a few streaks (rain),
    // frost creeping in from the edges (snow), dust a dirty film with specks (a sandstorm). Each builds toward how
    // hard its weather strikes the lens and goes once that stops: the sheen builds over about 6 s and dries in at
    // most 10 s, the frost builds over about 20 s and thaws in at most 15 s, the dust builds over about 25 s and
    // clears in at most 45 s. Below 0.001 each is 0, so a clear lens costs nothing.
    struct LensFilm
    {
        F32 wet = 0.f;
        F32 frost = 0.f;
        F32 dust = 0.f;
        // rain, snow, dust_hit: how hard each strikes the lens 0..1 (0 sheltered or not falling). dt over 0.25
        // counts as 0.25, NaN or negative as 0.
        void step(F32 dt, F32 rain, F32 snow, F32 dust_hit);
        bool any() const { return wet > 0.f || frost > 0.f || dust > 0.f; }
        void clear() { wet = frost = dust = 0.f; }
    };
}

#endif // FS_WEATHERMATH_H
