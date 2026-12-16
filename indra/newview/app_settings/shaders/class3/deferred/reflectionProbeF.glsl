/**
 * @file class3/deferred/reflectionProbeF.glsl
 *
 * $LicenseInfo:firstyear=2022&license=viewerlgpl$
 * Second Life Viewer Source Code
 * Copyright (C) 2022, Linden Research, Inc.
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

#define FLT_MAX 3.402823466e+38

#if defined(SSR)
// <FS:Trish> GCP: the care package's screen-space reflections
float tapScreenSpaceReflection(int totalSamples, vec2 tc, vec3 viewPos, vec3 n, inout vec4 collectedColor, sampler2D source, float glossiness);
// </FS:Trish>
#endif

uniform samplerCubeArray   reflectionProbes;

// Second-order SH irradiance, nine RGB coefficients per probe in a 9-wide strip, one row per
// cubemap layer. See class1/interface/shProjectF.glsl -- irradiance is band-limited to these
// nine numbers, so the cubemap this replaces was storing a nine-degree-of-freedom function in
// sixteen thousand texels.
uniform sampler2D          shCoeffs;

uniform sampler2D sceneMap;
uniform int cube_snapshot;
// <FS:Trish> 1 when this frame has no SSR buffer (it failed to allocate): sceneMap is then the plain scene, which
// opaque surfaces would decode as reflections (a bright wash where its alpha isn't 0). Transparent ones still trace.
uniform int fs_ssr_none;
// </FS:Trish>
uniform float max_probe_lod;

uniform bool transparent_surface;

// <FS:Trish> GCP: the SSR buffer's highest mip; sceneMap is the SSR buffer where it is read
uniform float ssrMipScale;
// </FS:Trish>

uniform int classic_mode;

#define MAX_REFMAP_COUNT 256

layout (std140) uniform ReflectionProbes
{
    mat4 refBox[MAX_REFMAP_COUNT];
    mat4 heroBox;
    vec4 refSphere[MAX_REFMAP_COUNT];
    vec4 refParams[MAX_REFMAP_COUNT];
    vec4 heroSphere;
    ivec4 refIndex[MAX_REFMAP_COUNT];
    ivec4 refNeighbor[1024];
    ivec4 refBucket[256];
    int refmapCount;
    int heroShape;
    int heroMipCount;
    int heroProbeCount;
};

// Inputs
uniform mat3 env_mat;

// list of probeIndexes shader will actually use after "getRefIndex" is called
// (stores refIndex/refSphere indices, NOT rerflectionProbes layer)
int probeIndex[REF_SAMPLE_COUNT];

// number of probes stored in probeIndex
int probeInfluences = 0;

vec3 getSpecularDominantDir(vec3 n, vec3 r, float perceptualRoughness);
float horizonOcclusion(vec3 r, vec3 geometricNormal);

bool isAbove(vec3 pos, vec4 plane)
{
    return (dot(plane.xyz, pos) + plane.w) > 0;
}

bool sample_automatic = true;

// return true if probe at index i influences position pos
bool shouldSampleProbe(int i, vec3 pos)
{
    if (refIndex[i].w < 0)
    {
        vec4 v = refBox[i] * vec4(pos, 1.0);
        if (abs(v.x) > 1 ||
            abs(v.y) > 1 ||
            abs(v.z) > 1)
        {
            return false;
        }

        // never allow automatic probes to encroach on box probes
        sample_automatic = false;
    }
    else
    {
        if (refIndex[i].w == 0 && !sample_automatic)
        {
            return false;
        }

        vec3 delta = pos.xyz - refSphere[i].xyz;
        float d = dot(delta, delta);
        float r2 = refSphere[i].w;
        r2 *= r2;

        if (d > r2)
        { // outside bounding sphere
            return false;
        }
    }

    return true;
}

int getStartIndex(vec3 pos)
{
#if 1
    int idx = clamp(int(floor(-pos.z)), 0, 255);
    return clamp(refBucket[idx].x, 1, refmapCount+1);
#else
    return 1;
#endif
}

int getEndIndex(vec3 pos)
{
    int idx = clamp(int(floor(-pos.z)), 0, 255);
    return min(refBucket[idx].y, refmapCount);
}
// call before sampleRef
// populate "probeIndex" with N probe indices that influence pos where N is REF_SAMPLE_COUNT
void preProbeSample(vec3 pos)
{
    // Start the populate from empty here rather than relying on probeInfluences'
    // global initializer. That initializer runs once per invocation, so this function
    // only produces a correct list because nothing currently calls it twice -- the
    // three entry points that do are all mutually exclusive. Resetting here makes the
    // populate self-contained instead of correct by coincidence; it is a no-op on
    // every existing call path.
    probeInfluences = 0;
    if (refmapCount == 0) return; // <FS:Trish/> no completed default probe

#if REFMAP_LEVEL > 0

    int start = getStartIndex(pos);
    int end = getEndIndex(pos);
    bool scan_all = false;

    // The depth bucket bounds the scan even when a truncated neighbor list needs a fallback.
    // A spatial structure could additionally reject probes at the same depth but far to the side.
    for (int i = start; i < end && probeInfluences < REF_SAMPLE_COUNT; ++i)
    {
        // found an influencing probe
        if (shouldSampleProbe(i, pos))
        {
            probeIndex[probeInfluences] = i;
            ++probeInfluences;
            if (probeInfluences == REF_SAMPLE_COUNT)
            {
                break;
            }

            int neighborIdx = refIndex[i].y;
            if (refIndex[i].z < 0)
            { // The CPU could not pack every neighbor. Keep scanning the depth-sorted list.
                scan_all = true;
            }
            if (!scan_all && neighborIdx != -1)
            {
                int neighborCount = refIndex[i].z;

                int count = 0;
                while (count < neighborCount)
                {
                    // check up to REF_SAMPLE_COUNT-1 neighbors (neighborIdx is ivec4 index)

                    // sample refNeighbor[neighborIdx].x
                    int idx = refNeighbor[neighborIdx].x;
                    if (shouldSampleProbe(idx, pos))
                    {
                        probeIndex[probeInfluences++] = idx;
                        if (probeInfluences == REF_SAMPLE_COUNT)
                        {
                            break;
                        }
                    }
                    count++;
                    if (count == neighborCount)
                    {
                        break;
                    }

                    // sample refNeighbor[neighborIdx].y
                    idx = refNeighbor[neighborIdx].y;
                    if (shouldSampleProbe(idx, pos))
                    {
                        probeIndex[probeInfluences++] = idx;
                        if (probeInfluences == REF_SAMPLE_COUNT)
                        {
                            break;
                        }
                    }
                    count++;
                    if (count == neighborCount)
                    {
                        break;
                    }

                    // sample refNeighbor[neighborIdx].z
                    idx = refNeighbor[neighborIdx].z;
                    if (shouldSampleProbe(idx, pos))
                    {
                        probeIndex[probeInfluences++] = idx;
                        if (probeInfluences == REF_SAMPLE_COUNT)
                        {
                            break;
                        }
                    }
                    count++;
                    if (count == neighborCount)
                    {
                        break;
                    }

                    // sample refNeighbor[neighborIdx].w
                    idx = refNeighbor[neighborIdx].w;
                    if (shouldSampleProbe(idx, pos))
                    {
                        probeIndex[probeInfluences++] = idx;
                        if (probeInfluences == REF_SAMPLE_COUNT)
                        {
                            break;
                        }
                    }
                    count++;

                    ++neighborIdx;
                }

                break;
            }
        }
    }

    if (sample_automatic && probeInfluences < REF_SAMPLE_COUNT)
    { // probe at index 0 is a special probe for smoothing out automatic probes
        probeIndex[probeInfluences++] = 0;
    }
#else
    probeIndex[probeInfluences++] = 0;
#endif
}

// from https://www.scratchapixel.com/lessons/3d-basic-rendering/minimal-ray-tracer-rendering-simple-shapes/ray-sphere-intersection

// original reference implementation:
/*
bool intersect(const Ray &ray) const
{
        float t0, t1; // solutions for t if the ray intersects
#if 0
        // geometric solution
        Vec3f L = center - orig;
        float tca = L.dotProduct(dir);
        // if (tca < 0) return false;
        float d2 = L.dotProduct(L) - tca * tca;
        if (d2 > radius2) return false;
        float thc = sqrt(radius2 - d2);
        t0 = tca - thc;
        t1 = tca + thc;
#else
        // analytic solution
        Vec3f L = orig - center;
        float a = dir.dotProduct(dir);
        float b = 2 * dir.dotProduct(L);
        float c = L.dotProduct(L) - radius2;
        if (!solveQuadratic(a, b, c, t0, t1)) return false;
#endif
        if (t0 > t1) std::swap(t0, t1);

        if (t0 < 0) {
            t0 = t1; // if t0 is negative, let's use t1 instead
            if (t0 < 0) return false; // both t0 and t1 are negative
        }

        t = t0;

        return true;
} */

// adapted -- assume that origin is inside sphere, return intersection of ray with edge of sphere.
// guards `radius2 - d2` against negative values so callers that pass a position outside the sphere
// (or use the 4096*4096 automatic-probe hack) get a clamped intersection instead of NaN.
vec3 sphereIntersect(vec3 origin, vec3 dir, vec3 center, float radius2)
{
        float t0, t1; // solutions for t if the ray intersects

        vec3 L = center - origin;
        float tca = dot(L,dir);

        float d2 = dot(L,L) - tca * tca;

        float thc = sqrt(max(radius2 - d2, 0.0));
        t0 = tca - thc;
        t1 = tca + thc;

        vec3 v = origin + dir * t1;
        return v;
}

// debug implementation, make no assumptions about origin
void sphereIntersectDebug(vec3 origin, vec3 dir, vec3 center, float radius2, float depth, inout vec4 col)
{
    float t[2]; // solutions for t if the ray intersects

    // geometric solution
    vec3 L = center - origin;
    float tca = dot(L, dir);
    // if (tca < 0) return false;
    float d2 = dot(L, L) - tca * tca;
    if (d2 > radius2) return;
    float thc = sqrt(radius2 - d2);
    t[0] = tca - thc;
    t[1] = tca + thc;

    for (int i = 0; i < 2; ++i)
    {
        if (t[i] > 0)
        {
            if (t[i] > depth)
            {
                float w = 0.125/((t[i]-depth)*0.125 + 1.0);
                col += vec4(0, 0, w, w)*(1.0-min(col.a, 1.0));
            }
            else
            {
                float w = 0.25;
                col += vec4(w,w,0,w)*(1.0-min(col.a, 1.0));
            }
        }
    }

}

// from https://seblagarde.wordpress.com/2012/09/29/image-based-lighting-approaches-and-parallax-corrected-cubemap/
/*
vec3 DirectionWS = normalize(PositionWS - CameraWS);
vec3 ReflDirectionWS = reflect(DirectionWS, NormalWS);

// Intersection with OBB convertto unit box space
// Transform in local unit parallax cube space (scaled and rotated)
vec3 RayLS = MulMatrix( float(3x3)WorldToLocal, ReflDirectionWS);
vec3 PositionLS = MulMatrix( WorldToLocal, PositionWS);

vec3 Unitary = vec3(1.0f, 1.0f, 1.0f);
vec3 FirstPlaneIntersect  = (Unitary - PositionLS) / RayLS;
vec3 SecondPlaneIntersect = (-Unitary - PositionLS) / RayLS;
vec3 FurthestPlane = max(FirstPlaneIntersect, SecondPlaneIntersect);
float Distance = min(FurthestPlane.x, min(FurthestPlane.y, FurthestPlane.z));

// Use Distance in WS directly to recover intersection
vec3 IntersectPositionWS = PositionWS + ReflDirectionWS * Distance;
vec3 ReflDirectionWS = IntersectPositionWS - CubemapPositionWS;

return texCUBE(envMap, ReflDirectionWS);
*/

// get point of intersection with given probe's box influence volume
// origin - ray origin in clip space
// dir - ray direction in clip space
// i - probe index in refBox/refSphere
// d - distance to nearest wall in clip space
// scale - scale of box, default 1.0
vec3 boxIntersect(vec3 origin, vec3 dir, mat4 i, out float d, float scale)
{
    // Intersection with OBB convert to unit box space
    // Transform in local unit parallax cube space (scaled and rotated)
    mat4 clipToLocal = i;

    vec3 RayLS = mat3(clipToLocal) * dir;
    vec3 PositionLS = (clipToLocal * vec4(origin, 1.0)).xyz;

    d = 1.0-max(max(abs(PositionLS.x), abs(PositionLS.y)), abs(PositionLS.z));

    // Keep the denominator off zero, sign intact.
    //
    // A ray exactly parallel to one of the box's axes zeroes that component of RayLS. On its
    // own that is fine -- the division gives an infinity, and the max/min below discard it in
    // favour of the axis that actually bounds the ray. But if the position also sits exactly on
    // that face the numerator is zero too, and 0/0 is a NaN that min carries into Distance, into
    // the intersection point, and out as a cubemap fetch direction. An axis-parallel reflection
    // is not exotic on an axis-aligned box probe in an axis-aligned room; a reflection pointing
    // straight up zeroes two components at once.
    //
    // sign() would map a zero component to zero and leave the divide in place, so the sign is
    // taken by comparison instead, treating +0 as positive -- which is the direction the
    // infinity pointed before.
    vec3 raySign = vec3(RayLS.x < 0.0 ? -1.0 : 1.0,
                        RayLS.y < 0.0 ? -1.0 : 1.0,
                        RayLS.z < 0.0 ? -1.0 : 1.0);
    vec3 rayDenom = raySign * max(abs(RayLS), vec3(1e-6));

    vec3 Unitary = vec3(scale);
    vec3 FirstPlaneIntersect  = (Unitary - PositionLS) / rayDenom;
    vec3 SecondPlaneIntersect = (-Unitary - PositionLS) / rayDenom;
    vec3 FurthestPlane = max(FirstPlaneIntersect, SecondPlaneIntersect);
    float Distance = min(FurthestPlane.x, min(FurthestPlane.y, FurthestPlane.z));

    // Use Distance in CS directly to recover intersection
    vec3 IntersectPositionCS = origin + dir * Distance;

    return IntersectPositionCS;
}

vec3 boxIntersect(vec3 origin, vec3 dir, mat4 i, out float d)
{
    return boxIntersect(origin, dir, i, d, 1.0);
}

void debugBoxCol(vec3 ro, vec3 rd, float t, vec3 p, inout vec4 col)
{
    vec3 v = ro + rd * t;

    v -= ro;
    vec3 pos = p - ro;


    bool behind = dot(v,v) > dot(pos,pos);

    float w = 0.25;

    if (behind)
    {
        w *= 0.5;
        w /= (length(v)-length(pos))*0.5+1.0;
        col += vec4(0,0,w,w)*(1.0-min(col.a, 1.0));
    }
    else
    {
        col += vec4(w,w,0,w)*(1.0-min(col.a, 1.0));
    }
}

// cribbed from https://iquilezles.org/articles/intersectors/
// axis aligned box centered at the origin, with size boxSize
void boxIntersectionDebug( in vec3 ro, in vec3 p, vec3 boxSize, inout vec4 col)
{
    vec3 rd = normalize(p-ro);

    vec3 m = 1.0/rd; // can precompute if traversing a set of aligned boxes
    vec3 n = m*ro;   // can precompute if traversing a set of aligned boxes
    vec3 k = abs(m)*boxSize;
    vec3 t1 = -n - k;
    vec3 t2 = -n + k;
    float tN = max( max( t1.x, t1.y ), t1.z );
    float tF = min( min( t2.x, t2.y ), t2.z );
    if( tN>tF || tF<0.0) return ; // no intersection

    float t = tN < 0 ? tF : tN;

    debugBoxCol(ro, rd, t, p, col);

    if (tN > 0) // eye is outside box, check backside, too
    {
        debugBoxCol(ro, rd, tF, p, col);
    }
}


void boxIntersectDebug(vec3 origin, vec3 pos, mat4 i, inout vec4 col)
{
    mat4 clipToLocal = i;

    // transform into unit cube space
    origin = (clipToLocal * vec4(origin, 1.0)).xyz;
    pos = (clipToLocal * vec4(pos, 1.0)).xyz;

    boxIntersectionDebug(origin, pos, vec3(1), col);
}


// Shape of the fade at a probe's influence boundary. 0 keeps the linear ramp exactly; 1 is a
// smoothstep, whose zero slope at the edge lets overlapping probes hand over without a crease.
uniform float probe_blend_smooth;

float probeBlendCurve(float x)
{
    float c = clamp(x, 0.0, 1.0);
    return mix(x, c * c * (3.0 - 2.0 * c), probe_blend_smooth);
}

// The distance-only weight of a box probe.
//
// tapRefMap and tapIrradianceMap return this through an out parameter that the box branch
// used not to write at all. An out parameter is copy-out from an uninitialised local, so the
// caller was accumulating an undefined value into dwsum -- and dwsum is what decides how far
// a manual probe takes over from the automatic ones.
//
//  d  - boxIntersect's normalized depth inside the volume: 1 at the centre, 0 at the wall
//  fade - the probe's fade-in weight, as sphereWeight also folds in
float boxDistanceWeight(float d, float fade)
{
    return clamp(probeBlendCurve(d), 0.0, 1.0) * fade;
}

// get the weight of a sphere probe
//  pos - position to be weighted
//  dir - normal to be weighted
//  origin - center of sphere probe
//  r - radius of probe influence volume
// i - index of probe in refSphere
// dw - distance weight
float sphereWeight(vec3 pos, vec3 dir, vec3 origin, float r, vec4 i, out float dw)
{
    float r1 = r * 0.5; // 50% of radius (outer sphere to start interpolating down)
    vec3 delta = pos.xyz - origin;
    float d2 = max(length(delta), 0.001);

    float atten = probeBlendCurve(1.0 - max(d2 - r1, 0.0) / max((r - r1), 0.001));
    float w = 1.0 / d2;

    w *= i.z;

    dw = w * atten * max(r, 1.0)*4;

    w *= atten;

    return w;
}

// Tap a reflection probe
// pos - position of pixel
// dir - pixel normal
//  w - weight of sample (distance and angular attenuation)
//  dw - weight of sample (distance only)
// lod - which mip to sample (lower is higher res, sharper reflections)
// c - center of probe
// r2 - radius of probe squared
// i - index of probe
// <FS:Trish> FSRenderProbeParallaxRoughness: roughness parallax compensation (Patry, "Real-Time Samurai Cinema",
// SIGGRAPH 2021 Advances). A parallax corrected probe was blurred for the view from its capture point, d_c from
// the reflected point v; seen from pos, d_e from it, the same cone of reflected rays covers d_e / d_c as much of
// the cube's view, so the GGX alpha to sample with scales by that (tan of the cone angle goes with alpha). The
// lod here is linear in perceptual roughness, the square root of alpha. A shiny object near a wall then
// reflects it as sharply as it should, a surface far from it more blurred. Automatic probes have no parallax
// (their v lies 4096 m out, the ratio 1), so the callers skip them: refIndex[i].w is 0 for an automatic probe,
// negative for a box and 1 or more for a manual sphere. 0 off.
uniform float fs_probe_parallax_rough;
float fsParallaxLod(float lod, vec3 pos, vec3 v, vec3 c)
{
    if (fs_probe_parallax_rough <= 0.0)
    {
        return lod;
    }
    // sqrt(d_e / d_c) from the squared distances, two inverse square roots in place of three square roots
    // and a division: inversesqrt(inversesqrt(x)) = x^(1/4). Clamped as the ratio was, to 1/16 to 16.
    vec3 to_pos = v - pos;
    vec3 to_c = v - c;
    float ratio2 = clamp(dot(to_pos, to_pos) / max(dot(to_c, to_c), 1e-6), 1.0 / 256.0, 256.0);
    return lod * mix(1.0, inversesqrt(inversesqrt(ratio2)), min(fs_probe_parallax_rough, 1.0));
}
// </FS:Trish>

// <FS:Trish> FSRenderProbeInteriorMask (fsfoginterior.cpp): interior masks for the sky probe, after Patry, "Ghost of
// Tsushima" (SIGGRAPH 2021 Advances), where authored interior volumes keep the sky's light out of buildings. Where no
// local probe covers a point indoors, the sky probe (index 0, sky, terrain, water and clouds only) lights it, and
// rooms glow with sky light and reflect the sky. Second Life has no authored interiors, so they are guessed from a
// roof map: the height of the topmost opaque static surface (or the land) over each 1 m cell of a 128 m square
// around the camera, global heights, wrapping (texture repeat) in global coordinates. A few rays are marched
// through it from the point, moved fs_probe_interior.w off the surface so a wall's own cell does not count: one
// straight up and eight around, rising at about 30 degrees, each blocked where the map lies above it. A point
// under a roof with roofs all around it is an interior (1), under a porch or eaves partly, in the open 0. The
// filtered map and the soft tests make it fade over a metre or two at the edges of a roof, doorways included.
// There the sky probe's weight drops (local automatic probes take over) and its colour goes toward a dim fallback:
// its ambient scaled by fs_probe_interior.y and tinted toward the local automatic probes sampled there. Manual
// probes are untouched: creators place them inside buildings. Uniforms set with the probe uniforms; 0 strength off.
uniform vec4 fs_probe_interior;     // strength (0 off), fallback brightness, the map's side (m), offset off the surface (m)
uniform mat4 fs_probe_interior_mat; // view space to (map u, map v, global height), u and v in map repeats
uniform vec4 fs_probe_interior_win; // the main camera in map repeats, where the mask starts to fade and where it is gone
                                    // (largest of the x and y distances, map repeats)
#if __VERSION__ >= 420
layout(binding = 48) uniform sampler2D fs_probe_interior_map;
#else
uniform sampler2D fs_probe_interior_map;
#endif

// The mask times the strength at the point being shaded, set by the entry points (fsDoProbeSample,
// fsSampleReflectionProbesLegacy) before the probe walks; 0 leaves the sky probe as it was
float fs_interior_k = 0.0;

// How much the roof map lies above height z at uv, softly
float fsRoofBlocked(vec2 uv, float z)
{
    return smoothstep(0.0, 0.5, textureLod(fs_probe_interior_map, uv, 0.0).r - z);
}

// 0 in the open to 1 deep inside a building, at view space pos with normal norm
float fsProbeInteriorMask(vec3 pos, vec3 norm)
{
    if (fs_probe_interior.x <= 0.0)
    {
        return 0.0;
    }
    vec3 q = (fs_probe_interior_mat * vec4(pos + norm * fs_probe_interior.w, 1.0)).xyz;
    vec2 dc = abs(q.xy - fs_probe_interior_win.xy);
    float fade = 1.0 - smoothstep(fs_probe_interior_win.z, fs_probe_interior_win.w, max(dc.x, dc.y));
    if (fade <= 0.0)
    {
        return 0.0;
    }
    // A roof straight above
    float up = fsRoofBlocked(q.xy, q.z);
    if (up <= 0.0)
    {
        return 0.0;
    }
    // And all around: eight rays rising 0.6 m per metre, tested 1.5 and 4 m out
    const vec2 dirs[8] = vec2[8](vec2(1.0, 0.0), vec2(0.7071068, 0.7071068), vec2(0.0, 1.0), vec2(-0.7071068, 0.7071068),
                                 vec2(-1.0, 0.0), vec2(-0.7071068, -0.7071068), vec2(0.0, -1.0), vec2(0.7071068, -0.7071068));
    float step_scale = 1.0 / fs_probe_interior.z;
    float open_dirs = 0.0;
    for (int k = 0; k < 8; ++k)
    {
        vec2 d = dirs[k] * step_scale;
        float blocked = max(fsRoofBlocked(q.xy + d * 1.5, q.z + 0.9), fsRoofBlocked(q.xy + d * 4.0, q.z + 2.4));
        open_dirs += 1.0 - blocked;
    }
    return fade * up * (1.0 - open_dirs * 0.125);
}

// Sets fs_interior_k for a walk that includes the sky probe (preProbeSample adds it last, when at all)
void fsSetProbeInterior(vec3 pos, vec3 norm)
{
    fs_interior_k = 0.0;
    if (fs_probe_interior.x > 0.0 && probeInfluences > 0 && probeIndex[probeInfluences - 1] == 0)
    {
        fs_interior_k = clamp(fsProbeInteriorMask(pos, norm) * fs_probe_interior.x, 0.0, 1.0);
    }
}

// The sky probe's colour sky at a masked point: toward the fallback, the brightness of level (the sky probe's
// ambient there) scaled down and tinted halfway toward local_sum / local_w, the local automatic probes sampled
// at the point, if any (else toward level's own hue)
vec3 fsInteriorSkyColor(vec3 sky, vec3 level, vec3 local_sum, float local_w)
{
    const vec3 lum_weights = vec3(0.2126, 0.7152, 0.0722);
    vec3 tint = local_w > 0.0 ? local_sum / local_w : level;
    float tint_lum = dot(tint, lum_weights);
    tint = tint_lum > 1e-5 ? mix(vec3(1.0), tint / tint_lum, 0.5) : vec3(1.0);
    vec3 fallback = tint * (dot(level, lum_weights) * fs_probe_interior.y);
    return mix(sky, fallback, fs_interior_k);
}

// The sky probe's weight at a masked point: the local automatic probes there take over. Never quite 0, so a point
// no other probe reaches keeps the fallback rather than the plain ambient (the walks' no-weight case)
float fsInteriorSkyWeight(float w)
{
    return w * mix(1.0, 0.1, fs_interior_k);
}

// The sky probe's average ambient, for the walk that samples only reflections (sampleProbes)
vec3 fsSkyProbeLevel()
{
    return max(texelFetch(shCoeffs, ivec2(0, refIndex[0].x), 0).rgb * 0.282095, vec3(0.0)) * refParams[0].x;
}
// </FS:Trish>

vec3 tapRefMap(vec3 pos, vec3 dir, out float w, out float dw, float lod, vec3 c, int i)
{
    // parallax adjustment
    vec3 v;

    if (refIndex[i].w < 0)
    {  // box probe
        float d = 0;
        v = boxIntersect(pos, dir, refBox[i], d);

        w = max(probeBlendCurve(d), 0.001);
        dw = boxDistanceWeight(d, refParams[i].z);
    }
    else
    { // sphere probe
        float r = refSphere[i].w;

        float rr = r * r;

        v = sphereIntersect(pos, dir, c,
        refIndex[i].w < 1 ? 4096.0*4096.0 : // <== effectively disable parallax correction for automatically placed probes to keep from bombing the world with obvious spheres
                rr);

        w = sphereWeight(pos, dir, refSphere[i].xyz, r, refParams[i], dw);
    }

    // <FS:Trish> FSRenderProbeParallaxRoughness, manual probes only (see fsParallaxLod)
    if (refIndex[i].w != 0)
    {
        lod = fsParallaxLod(lod, pos, v, c);
    }
    // </FS:Trish>

    v -= c;
    v = env_mat * v;

    // Unnormalized on purpose: a cubemap fetch takes a direction of any length, and a normalize
    // here would cost an inverse square root per probe tap on a vector that may be zero.
    vec4 ret = textureLod(reflectionProbes, vec4(v.xyz, refIndex[i].x), lod) * refParams[i].y;

    return ret.rgb;
}

// Tap an irradiance map
// pos - position of pixel
// dir - pixel normal
// w - weight of sample (distance and angular attenuation)
// dw - weight of sample (distance only)
// i - index of probe
// Reconstruct irradiance for a normal direction from a probe's nine coefficients.
//
// The band scaling is the clamped-cosine convolution (Ramamoorthi and Hanrahan): pi, 2pi/3 and
// pi/4 for bands 0, 1 and 2. They are divided through by pi here so the result is the
// cosine-weighted AVERAGE radiance rather than irradiance proper -- that is the quantity the
// cubemap held and the quantity pbrIbl multiplies by diffuseColor, so the units downstream are
// unchanged.
// <FS:Trish> FSRenderProbeSHDering: windowed bands for the local probes, see evalSHIrradiance
uniform float fs_probe_sh_dering; // 0 to 1, set with the probe uniforms
// </FS:Trish>
vec3 evalSHIrradiance(vec3 n, int layer)
{
    vec3 L0 = texelFetch(shCoeffs, ivec2(0, layer), 0).rgb;
    vec3 L1 = texelFetch(shCoeffs, ivec2(1, layer), 0).rgb;
    vec3 L2 = texelFetch(shCoeffs, ivec2(2, layer), 0).rgb;
    vec3 L3 = texelFetch(shCoeffs, ivec2(3, layer), 0).rgb;
    vec3 L4 = texelFetch(shCoeffs, ivec2(4, layer), 0).rgb;
    vec3 L5 = texelFetch(shCoeffs, ivec2(5, layer), 0).rgb;
    vec3 L6 = texelFetch(shCoeffs, ivec2(6, layer), 0).rgb;
    vec3 L7 = texelFetch(shCoeffs, ivec2(7, layer), 0).rgb;
    vec3 L8 = texelFetch(shCoeffs, ivec2(8, layer), 0).rgb;

    const float A0 = 1.0;        // pi   / pi
    // <FS:Trish> FSRenderProbeSHDering. Truncated at band 2, the clamped-cosine kernel rings: its
    // response 0.375 + 2c + 1.875c^2 (c the cosine to the source) dips to -0.16 of the source near
    // c = -0.53. A small bright source in a local probe's capture (an opening, a lit patch) then
    // drove the far side of that probe below zero, and the clamp below turned whole surfaces black.
    // Bands 1 and 2 scaled by 0.85 and 0.7 give 0.5625 + 1.7c + 1.3125c^2, whose minimum is +0.012:
    // never negative, band 0 (the average) untouched, about the gentlest window that does it.
    // Slot 0, the default sky probe, keeps the full kernel. Values between 0 and 1 blend the two.
    //const float A1 = 0.6666667;  // 2pi/3 / pi
    //const float A2 = 0.25;       // pi/4  / pi
    float window = layer == 0 ? 0.0 : clamp(fs_probe_sh_dering, 0.0, 1.0);
    float A1 = 0.6666667 * mix(1.0, 0.85, window);  // 2pi/3 / pi, windowed
    float A2 = 0.25 * mix(1.0, 0.7, window);        // pi/4  / pi, windowed
    // </FS:Trish>

    vec3 e = A0 * 0.282095 * L0
           + A1 * 0.488603 * (n.y * L1 + n.z * L2 + n.x * L3)
           + A2 * (1.092548 * (n.x * n.y * L4 + n.y * n.z * L5 + n.x * n.z * L7)
                 + 0.315392 * (3.0 * n.z * n.z - 1.0) * L6
                 + 0.546274 * (n.x * n.x - n.y * n.y) * L8);

    // Still needed: the sky probe and partial windows can ring, and the coefficients are 16 bit.
    return max(e, vec3(0.0));
}

vec3 tapIrradianceMap(vec3 pos, vec3 dir, out float w, out float dw, vec3 c, int i, vec3 amblit)
{
    // parallax adjustment
    vec3 v;
    if (refIndex[i].w < 0)
    {
        float d = 0.0;
        v = boxIntersect(pos, dir, refBox[i], d, 3.0);
        w = max(probeBlendCurve(d), 0.001);
        dw = boxDistanceWeight(d, refParams[i].z);
    }
    else
    {
        float r = refSphere[i].w; // radius of sphere volume

        // pad sphere for manual probe extending into automatic probe space
        float rr = r * r;

        v = sphereIntersect(pos, dir, c,
        refIndex[i].w < 1 ? 4096.0*4096.0 : // <== effectively disable parallax correction for automatically placed probes to keep from bombing the world with obvious spheres
                rr);

        w = sphereWeight(pos, dir, refSphere[i].xyz, r, refParams[i], dw);
    }

    v -= c;
    v = env_mat * v;

    // The parallax correction can land on the probe's own origin, and normalize(0) is a NaN
    // going straight into the SH evaluation and out into the frame. The sample direction is what
    // the intersection is a correction of, so it is the right thing to fall back to.
    float len2 = dot(v, v);
    vec3 sampleDir = len2 > 1e-12 ? v * inversesqrt(len2) : env_mat * dir;

    vec3 col = evalSHIrradiance(sampleDir, refIndex[i].x);

    // Preserve Firestorm's established probe ambiance response. Besides controlling the blend
    // with the sky ambient below, this value attenuates the probe irradiance itself. Omitting
    // that attenuation makes low-ambiance probes much brighter than they were before the SH
    // representation was introduced and can wash the scene toward the probe's average colour.
    col *= refParams[i].x;

    col = mix(amblit, col, min(refParams[i].x, 1.0));

    return col;
}

// <FS:Trish> Cheap particles (FSRenderCheapParticles, alphaF.glsl): the ambient of the sky probe (index 0,
// the default probe around the camera, which preProbeSample adds to every walk) alone, without the
// walk over the local probes. In classic mode the full path takes the sky ambient as it is too.
vec3 fsSampleProbeAmbientCheap(vec3 pos, vec3 norm, vec3 amblit)
{
    if (classic_mode != 0 || refmapCount == 0) // <FS:Trish/> no completed default probe
    {
        return amblit;
    }
    float w = 0.0;
    float dw = 0.0;
    return tapIrradianceMap(pos, norm, w, dw, refSphere[0].xyz, 0, amblit);
}

// Cheap avatar alpha (FSRenderCheapAvatarAlpha, pbralphaF.glsl and materialF.glsl): as above, and the
// reflection from the sky probe alone too, without the walk over the local probes, the screen-space
// reflection and the mirror probe. Same lobe directions and mips as the full paths.
vec3 fsTapSkyProbeCheap(vec3 pos, vec3 dir, float lod)
{
    if (refmapCount < 1)
    {
        return vec3(0.0);
    }
    float w = 0.0;
    float dw = 0.0;
    return tapRefMap(pos, dir, w, dw, lod, refSphere[0].xyz, 0);
}

// for sampleReflectionProbes (PBR)
void fsSampleReflectionProbesCheap(inout vec3 ambenv, inout vec3 glossenv, vec3 pos, vec3 norm, float glossiness, vec3 amblit)
{
    float perceptualRoughness = 1.0 - glossiness;
    vec3 refnormpersp = getSpecularDominantDir(norm.xyz, normalize(reflect(pos.xyz, norm.xyz)), perceptualRoughness);
    ambenv = fsSampleProbeAmbientCheap(pos, norm, amblit);
    glossenv = fsTapSkyProbeCheap(pos, refnormpersp, perceptualRoughness * max_probe_lod);
}

// for sampleReflectionProbesLegacy
void fsSampleReflectionProbesLegacyCheap(inout vec3 ambenv, inout vec3 glossenv, inout vec3 legacyenv,
        vec3 pos, vec3 norm, float glossiness, float envIntensity, vec3 amblit)
{
    vec3 refnormpersp = reflect(pos.xyz, norm.xyz);
    ambenv = fsSampleProbeAmbientCheap(pos, norm, amblit);
    if (glossiness > 0.0)
    {
        float perceptualRoughness = 1.0 - glossiness;
        vec3 dominantDir = getSpecularDominantDir(norm.xyz, normalize(refnormpersp), perceptualRoughness);
        glossenv = fsTapSkyProbeCheap(pos, dominantDir, perceptualRoughness * max_probe_lod);
    }
    if (envIntensity > 0.0)
    {
        legacyenv = fsTapSkyProbeCheap(pos, normalize(refnormpersp), 0.0);
    }
}
// </FS:Trish>

vec3 sampleProbes(vec3 pos, vec3 dir, float lod)
{
    if (refmapCount == 0) return vec3(0.0); // <FS:Trish/> no completed default probe
    float wsum[2];
    wsum[0] = 0;
    wsum[1] = 0;

    float dwsum[2];
    dwsum[0] = 0;
    dwsum[1] = 0;

    vec3 col[2];
    col[0] = vec3(0);
    col[1] = vec3(0);

    // <FS:Trish> FSRenderProbeInteriorMask: the sky probe, added after the walk
    float fs_sky_w = 0.0;
    vec3 fs_sky_col = vec3(0.0);
    // </FS:Trish>

    for (int idx = 0; idx < probeInfluences; ++idx)
    {
        int i = probeIndex[idx];
        int p = clamp(abs(refIndex[i].w), 0, 1);

        if (p == 0 && !sample_automatic)
        {
            continue;
        }

        float w = 0;
        float dw = 0;
        vec3 refcol;

        {
            refcol = tapRefMap(pos, dir, w, dw, lod, refSphere[i].xyz, i);

            // <FS:Trish> FSRenderProbeInteriorMask
            if (i == 0 && fs_interior_k > 0.0)
            {
                fs_sky_w = w;
                fs_sky_col = refcol.rgb;
                continue;
            }
            // </FS:Trish>

            col[p] += refcol.rgb*w;
            wsum[p] += w;
            dwsum[p] += dw;
        }
    }

    // <FS:Trish> FSRenderProbeInteriorMask: the sky probe masked (fs_interior_k is above 0 here)
    if (fs_sky_w > 0.0)
    {
        float w0 = fsInteriorSkyWeight(fs_sky_w);
        col[0] += fsInteriorSkyColor(fs_sky_col, fsSkyProbeLevel(), col[0], wsum[0]) * w0;
        wsum[0] += w0;
    }
    // </FS:Trish>

    // mix automatic and manual probes
    if (sample_automatic && wsum[0] > 0.0)
    { // some automatic probes were sampled
        col[0] *= 1.0/wsum[0];
        if (wsum[1] > 0.0)
        { //some manual probes were sampled, mix between the two
            col[1] *= 1.0/wsum[1];
            col[1] = mix(col[0], col[1], min(dwsum[1], 1.0));
            col[0] = vec3(0);
        }
    }
    else if (wsum[1] > 0.0)
    {
        // manual probes were sampled but no automatic probes were
        col[1] *= 1.0/wsum[1];
        col[0] = vec3(0);
    }

    return col[1]+col[0];
}

vec3 sampleProbeAmbient(vec3 pos, vec3 dir, vec3 amblit)
{
    if (refmapCount == 0) return amblit; // <FS:Trish/> no completed default probe
    // modified copy/paste of sampleProbes follows, will likely diverge from sampleProbes further
    // as irradiance map mixing is tuned independently of radiance map mixing
    float wsum[2];
    wsum[0] = 0;
    wsum[1] = 0;

    float dwsum[2];
    dwsum[0] = 0;
    dwsum[1] = 0;

    vec3 col[2];
    col[0] = vec3(0);
    col[1] = vec3(0);

    // <FS:Trish> FSRenderProbeInteriorMask: the sky probe, added after the walk
    float fs_sky_w = 0.0;
    vec3 fs_sky_col = vec3(0.0);
    // </FS:Trish>

    for (int idx = 0; idx < probeInfluences; ++idx)
    {
        int i = probeIndex[idx];
        int p = clamp(abs(refIndex[i].w), 0, 1);

        if (p == 0 && !sample_automatic)
        {
            continue;
        }

        {
            float w = 0;
            float dw = 0;

            vec3 refcol = tapIrradianceMap(pos, dir, w, dw, refSphere[i].xyz, i, amblit);

            // <FS:Trish> FSRenderProbeInteriorMask
            if (i == 0 && fs_interior_k > 0.0)
            {
                fs_sky_w = w;
                fs_sky_col = refcol;
                continue;
            }
            // </FS:Trish>

            col[p] += refcol*w;
            wsum[p] += w;
            dwsum[p] += dw;
        }
    }

    // <FS:Trish> FSRenderProbeInteriorMask: the sky probe masked (fs_interior_k is above 0 here)
    if (fs_sky_w > 0.0)
    {
        float w0 = fsInteriorSkyWeight(fs_sky_w);
        col[0] += fsInteriorSkyColor(fs_sky_col, fs_sky_col, col[0], wsum[0]) * w0;
        wsum[0] += w0;
    }
    // </FS:Trish>

    // mix automatic and manual probes
    if (sample_automatic && wsum[0] > 0.0)
    { // some automatic probes were sampled
        col[0] *= 1.0/wsum[0];
        if (wsum[1] > 0.0)
        { //some manual probes were sampled, mix between the two
            col[1] *= 1.0/wsum[1];
            col[1] = mix(col[0], col[1], min(dwsum[1], 1.0));
            col[0] = vec3(0);
        }
    }
    else if (wsum[1] > 0.0)
    {
        // manual probes were sampled but no automatic probes were
        col[1] *= 1.0/wsum[1];
        col[0] = vec3(0);
    }

    // <FS:Trish> No contributing weight can occur while probes fade in or the influence list
    // is saturated. Preserve the scene's ambient light rather than making those pixels black.
    //return col[1]+col[0];
    return (wsum[0] > 0.0 || wsum[1] > 0.0) ? col[1]+col[0] : amblit;
    // </FS:Trish>
}

// sampleProbeAmbient and sampleProbes in one walk of the probe list.
//
// The two loops visit the same probes and derive the same weights: sphereWeight never reads its
// direction argument, and boxIntersect's depth term depends only on the position, not on the box
// scale the irradiance tap pads by. So each probe's weight, distance weight and uniform loads are
// shared here, and only the two parallax intersections and fetches remain per lobe. The result is
// identical to calling both functions.
//
//  norm    - surface normal, for the irradiance (SH) lobe
//  refDir  - reflection lookup direction, for the radiance lobe
// <FS:Trish> With fs_want_legacy, a third lobe in the same walk: the sharp environment reflection of
// legacy materials (fs_legacyenv), as sampleProbes(pos, fs_legacy_dir, 0.0) gives it. Its weights are
// the same (see above), so only its own parallax intersection and fetch are added, at mip 0
// (fsParallaxLod scales a lod of 0 to 0). fs_legacyenv is only written with fs_want_legacy; a call
// that passes a constant false compiles without the lobe.
//void sampleProbesAmbientAndGloss(vec3 pos, vec3 norm, vec3 refDir, float lod, vec3 amblit,
//                                 out vec3 ambenv, out vec3 glossenv)
void sampleProbesAmbientAndGloss(vec3 pos, vec3 norm, vec3 refDir, float lod, vec3 amblit,
                                 out vec3 ambenv, out vec3 glossenv,
                                 bool fs_want_legacy, vec3 fs_legacy_dir, inout vec3 fs_legacyenv)
// </FS:Trish>
{
    // <FS:Trish> Use ambient light until the default probe is ready.
    if (refmapCount == 0)
    {
        ambenv = amblit;
        glossenv = vec3(0.0);
        if (fs_want_legacy)
        {
            fs_legacyenv = vec3(0.0); // as sampleProbes returns
        }
        return;
    }
    // </FS:Trish>
    float wsum[2];
    wsum[0] = 0;
    wsum[1] = 0;

    float dwsum[2];
    dwsum[0] = 0;
    dwsum[1] = 0;

    vec3 amb[2];
    amb[0] = vec3(0);
    amb[1] = vec3(0);

    vec3 gloss[2];
    gloss[0] = vec3(0);
    gloss[1] = vec3(0);

    // <FS:Trish> FSRenderProbeInteriorMask: the sky probe, added after the walk
    float fs_sky_w = 0.0;
    vec3 fs_sky_amb = vec3(0.0);
    vec3 fs_sky_gloss = vec3(0.0);
    // </FS:Trish>
    // <FS:Trish> The legacy environment lobe (fs_want_legacy): its sums, and the sky probe's sample
    vec3 fs_leg[2];
    fs_leg[0] = vec3(0.0);
    fs_leg[1] = vec3(0.0);
    vec3 fs_sky_leg = vec3(0.0);
    // </FS:Trish>

    for (int idx = 0; idx < probeInfluences; ++idx)
    {
        int i = probeIndex[idx];
        int p = clamp(abs(refIndex[i].w), 0, 1);

        if (p == 0 && !sample_automatic)
        {
            continue;
        }

        vec3 c = refSphere[i].xyz;
        float w = 0;
        float dw = 0;
        vec3 vr; // radiance parallax point
        vec3 vi; // irradiance parallax point
        vec3 fs_vl = vec3(0.0); // <FS:Trish/> legacy environment parallax point

        if (refIndex[i].w < 0)
        {  // box probe -- tapRefMap pads by 1, tapIrradianceMap by 3
            float d = 0;
            vr = boxIntersect(pos, refDir, refBox[i], d, 1.0);
            vi = boxIntersect(pos, norm, refBox[i], d, 3.0);
            // <FS:Trish> As tapRefMap, padded by 1. Its depth term is the same d (position only).
            if (fs_want_legacy)
            {
                float fs_d = 0.0;
                fs_vl = boxIntersect(pos, fs_legacy_dir, refBox[i], fs_d, 1.0);
            }
            // </FS:Trish>

            w = max(probeBlendCurve(d), 0.001);
            dw = boxDistanceWeight(d, refParams[i].z);
        }
        else
        { // sphere probe
            float r = refSphere[i].w;
            float rr = refIndex[i].w < 1 ? 4096.0*4096.0 : r * r; // see tapRefMap on automatic probes

            vr = sphereIntersect(pos, refDir, c, rr);
            // <FS:Trish> An automatic probe's 4096 m sphere puts the irradiance direction within a degree of the
            // normal: the normal itself, without the intersection (the irradiance is low frequency SH)
            //vi = sphereIntersect(pos, norm, c, rr);
            vi = refIndex[i].w < 1 ? c + norm : sphereIntersect(pos, norm, c, rr);
            // </FS:Trish>
            // <FS:Trish> As tapRefMap
            if (fs_want_legacy)
            {
                fs_vl = sphereIntersect(pos, fs_legacy_dir, c, rr);
            }
            // </FS:Trish>

            w = sphereWeight(pos, refDir, c, r, refParams[i], dw);
        }

        // <FS:Trish> The legacy environment lobe, as tapRefMap fetches it at lod 0
        vec3 fs_legcol = vec3(0.0);
        if (fs_want_legacy)
        {
            fs_vl = env_mat * (fs_vl - c);
            fs_legcol = textureLod(reflectionProbes, vec4(fs_vl, refIndex[i].x), 0.0).rgb * refParams[i].y;
        }
        // </FS:Trish>

        // Radiance, as tapRefMap.
        float fs_lod = p != 0 ? fsParallaxLod(lod, pos, vr, c) : lod; // <FS:Trish/> FSRenderProbeParallaxRoughness, manual probes only
        vr = env_mat * (vr - c);
        //vec3 refcol = textureLod(reflectionProbes, vec4(vr, refIndex[i].x), lod).rgb * refParams[i].y;
        vec3 refcol = textureLod(reflectionProbes, vec4(vr, refIndex[i].x), fs_lod).rgb * refParams[i].y; // <FS:Trish/>

        // Irradiance, as tapIrradianceMap.
        vi = env_mat * (vi - c);
        float len2 = dot(vi, vi);
        vec3 sampleDir = len2 > 1e-12 ? vi * inversesqrt(len2) : env_mat * norm;
        vec3 irrcol = evalSHIrradiance(sampleDir, refIndex[i].x) * refParams[i].x;
        irrcol = mix(amblit, irrcol, min(refParams[i].x, 1.0));

        // <FS:Trish> FSRenderProbeInteriorMask: the sky probe is added after the walk
        if (i == 0 && fs_interior_k > 0.0)
        {
            fs_sky_w = w;
            fs_sky_amb = irrcol;
            fs_sky_gloss = refcol;
            fs_sky_leg = fs_legcol; // <FS:Trish/> the legacy environment lobe
            continue;
        }
        // </FS:Trish>

        gloss[p] += refcol * w;
        amb[p] += irrcol * w;
        fs_leg[p] += fs_legcol * w; // <FS:Trish/> the legacy environment lobe
        wsum[p] += w;
        dwsum[p] += dw;
    }

    // <FS:Trish> FSRenderProbeInteriorMask: the sky probe masked (fs_interior_k is above 0 here). Its reflection
    // goes toward the same dim, directionless fallback, tinted by the local probes' reflections.
    if (fs_sky_w > 0.0)
    {
        float w0 = fsInteriorSkyWeight(fs_sky_w);
        vec3 fs_amb_masked = fsInteriorSkyColor(fs_sky_amb, fs_sky_amb, amb[0], wsum[0]);
        vec3 fs_gloss_masked = fsInteriorSkyColor(fs_sky_gloss, fs_sky_amb, gloss[0], wsum[0]);
        // the legacy environment lobe as sampleProbes masks it, toward the sky probe's average ambient
        vec3 fs_leg_masked = fs_want_legacy ? fsInteriorSkyColor(fs_sky_leg, fsSkyProbeLevel(), fs_leg[0], wsum[0]) : vec3(0.0);
        amb[0] += fs_amb_masked * w0;
        gloss[0] += fs_gloss_masked * w0;
        fs_leg[0] += fs_leg_masked * w0;
        wsum[0] += w0;
    }
    // </FS:Trish>

    // mix automatic and manual probes -- the same weights apply to both lobes
    if (sample_automatic && wsum[0] > 0.0)
    { // some automatic probes were sampled
        float inv0 = 1.0/wsum[0];
        gloss[0] *= inv0;
        amb[0] *= inv0;
        fs_leg[0] *= inv0; // <FS:Trish/>
        if (wsum[1] > 0.0)
        { //some manual probes were sampled, mix between the two
            float inv1 = 1.0/wsum[1];
            float m = min(dwsum[1], 1.0);
            gloss[1] = mix(gloss[0], gloss[1] * inv1, m);
            amb[1] = mix(amb[0], amb[1] * inv1, m);
            fs_leg[1] = mix(fs_leg[0], fs_leg[1] * inv1, m); // <FS:Trish/>
            gloss[0] = vec3(0);
            amb[0] = vec3(0);
            fs_leg[0] = vec3(0.0); // <FS:Trish/>
        }
    }
    else if (wsum[1] > 0.0)
    {
        // manual probes were sampled but no automatic probes were
        float inv1 = 1.0/wsum[1];
        gloss[1] *= inv1;
        amb[1] *= inv1;
        fs_leg[1] *= inv1; // <FS:Trish/>
        gloss[0] = vec3(0);
        amb[0] = vec3(0);
        fs_leg[0] = vec3(0.0); // <FS:Trish/>
    }

    // <FS:Trish> The legacy environment lobe, as sampleProbes returns it
    if (fs_want_legacy)
    {
        fs_legacyenv = fs_leg[1] + fs_leg[0];
    }
    // </FS:Trish>
    glossenv = gloss[1] + gloss[0];
    // <FS:Trish> Match sampleProbeAmbient's fallback when no sampled probe contributes.
    //ambenv = amb[1] + amb[0];
    ambenv = (wsum[0] > 0.0 || wsum[1] > 0.0) ? amb[1] + amb[0] : amblit;
    // </FS:Trish>
}

#if defined(HERO_PROBES)

uniform vec4 clipPlane;
uniform samplerCubeArray   heroProbes;

// <FS:Trish> FSRenderMirrorPlanar (fsmirrorplanar.cpp): a flat mirror rendered as one view from the
// reflected eye. fs_hero_planar_mat takes a world space direction to that view's x, y and w;
// fs_hero_planar_params: x the mode (1 to 2 the planar view, with x - 1 its weight, which is below 1
// for a mirror tiny on screen; 0 the cube; -1 neither), y the cube's mip
// count - 1, z the cube's texel angle over the planar view's, w the width of the edge fade.
#if defined(FS_HERO_PLANAR)
uniform sampler2D fs_hero_planar;
uniform mat4 fs_hero_planar_mat;
uniform vec4 fs_hero_planar_params;
#endif
// </FS:Trish>

void tapHeroProbe(inout vec3 glossenv, vec3 pos, vec3 norm, float glossiness)
{
    // No mirror in range (see LLHeroProbeManager::updateUniforms), or a surface too rough for
    // the hero probe to receive any weight below -- either way the result is glossenv itself.
    if (heroProbeCount < 1 || glossiness <= 0.75)
    {
        return;
    }

    float clipDist = dot(pos.xyz, clipPlane.xyz) + clipPlane.w;
    float w = 0;
    float dw = 0;
    float falloffMult = 10;
    vec3 refnormpersp = reflect(pos.xyz, norm.xyz);
    if (heroShape < 1)
    {
        float d = 0;
        boxIntersect(pos, norm, heroBox, d, 1.0);

        w = max(d, 0);
    }
    else
    {
        float r = heroSphere.w;

        w = sphereWeight(pos, refnormpersp, heroSphere.xyz, r, vec4(1), dw);
    }

    clipDist = clipDist * 0.95 + 0.05;
    clipDist = clamp(clipDist * falloffMult, 0, 1);
    w = clamp(w * falloffMult * clipDist, 0, 1);
    w = mix(0, w, clamp(glossiness - 0.75, 0, 1) * 4); // We only generate a quarter of the mips for the hero probes.  Linearly interpolate between normal probes and hero probes based upon glossiness.
    // <FS:Trish> FSRenderMirrorPlanar: the same world space direction the cube is read along, in the
    // planar view. Directions outside it (normal maps, the very edge) fade to the ordinary reflection.
#if defined(FS_HERO_PLANAR)
    if (fs_hero_planar_params.x > 0.5)
    {
        vec4 fs_clip = fs_hero_planar_mat * vec4(env_mat * refnormpersp, 0.0);
        if (fs_clip.w <= 1e-6)
        {
            return;
        }
        vec2 fs_uv = fs_clip.xy / fs_clip.w * 0.5 + 0.5;
        vec2 fs_edge = min(fs_uv, vec2(1.0) - fs_uv);
        float fs_fade = clamp(min(fs_edge.x, fs_edge.y) / max(fs_hero_planar_params.w, 1e-4), 0.0, 1.0);
        // The cube's blur for this roughness, as an angle, in the planar view's texels: sharp when
        // glossy instead of the cube's pre-blurred texels, as soft as the cube when rough
        float fs_rough = clamp(1.0 - glossiness, 0.0, 1.0);
        float fs_lod = log2(1.0 + fs_hero_planar_params.z * (exp2(fs_rough * fs_hero_planar_params.y) - 1.0));
        fs_fade *= clamp(fs_hero_planar_params.x - 1.0, 0.0, 1.0);
        glossenv = mix(glossenv, textureLod(fs_hero_planar, clamp(fs_uv, vec2(0.0), vec2(1.0)), max(fs_lod, 0.0)).rgb, w * fs_fade);
        return;
    }
    else if (fs_hero_planar_params.x < -0.5)
    {
        return;
    }
#endif
    // </FS:Trish>
    // <FS:Trish> heroMipCount is the mip chain's length, log2(res); mip i was filtered for roughness
    // i / (heroMipCount - 1) (LLHeroProbeManager::generateRadiance), so that is the scale. Every mip
    // down to heroMipCount - 1 is written (the first quarter GGX filtered, the rest box filtered) and
    // GL_TEXTURE_MAX_LEVEL stops the sampler there, before the never written 1x1 (uninitialised
    // memory, NaN on some AMD drivers). (A clamp to the first quarter read mip 0 only at a
    // resolution of 128, and made glossy surfaces in mirrors sharper than before.)
    //glossenv = mix(glossenv, textureLod(heroProbes, vec4(env_mat * refnormpersp, 0), (1.0-glossiness)*heroMipCount).xyz, w);
    float fs_hero_lod = clamp(1.0 - glossiness, 0.0, 1.0) * float(max(heroMipCount - 1, 0));
    glossenv = mix(glossenv, textureLod(heroProbes, vec4(env_mat * refnormpersp, 0), fs_hero_lod).xyz, w);
    // </FS:Trish>
}

#else

void tapHeroProbe(inout vec3 glossenv, vec3 pos, vec3 norm, float glossiness)
{
}

#endif



// fs_amb_norm: the direction the irradiance lobe looks up, the normal itself unless the bent
// normal (FSRenderBentNormals) leans it toward where the surface sees open sky
void fsDoProbeSample(inout vec3 ambenv, inout vec3 glossenv,
        vec2 tc, vec3 pos, vec3 norm, vec3 fs_amb_norm, float glossiness, bool transparent, vec3 amblit)
{
    // TODO - don't hard code lods
    float reflection_lods = max_probe_lod;

    vec3 refnormpersp = normalize(reflect(pos.xyz, norm.xyz));

    // A GGX lobe is not centred on the mirror direction -- it leans toward the normal as the
    // surface roughens. Sampling a prefiltered probe along the mirror direction therefore reads
    // from the wrong place on exactly the surfaces whose lobe is widest.
    float perceptualRoughness = 1.0 - glossiness;
    refnormpersp = getSpecularDominantDir(norm.xyz, refnormpersp, perceptualRoughness);

    ambenv = amblit;

    fsSetProbeInterior(pos, norm); // <FS:Trish/> FSRenderProbeInteriorMask

    float lod = perceptualRoughness*reflection_lods;

    if (classic_mode == 0)
    {
        // <FS:Trish> No legacy environment lobe here
        //sampleProbesAmbientAndGloss(pos, fs_amb_norm, refnormpersp, lod, amblit, ambenv, glossenv);
        vec3 fs_no_legacy = vec3(0.0);
        sampleProbesAmbientAndGloss(pos, fs_amb_norm, refnormpersp, lod, amblit, ambenv, glossenv, false, refnormpersp, fs_no_legacy);
        // </FS:Trish>
    }
    else
    {
        glossenv = sampleProbes(pos, refnormpersp, lod);
    }

#if defined(SSR)
    // <FS:Trish> GCP: opaque surfaces read the SSR buffer, traced before the lighting pass and
    // blurred into mips by roughness; transparent ones trace here
    //if (cube_snapshot != 1 && glossiness >= 0.9)
    //{
    //    vec4 ssr = vec4(0);
    //    if (transparent)
    //    {
    //        tapScreenSpaceReflection(1, tc, pos, norm, ssr, sceneMap, 1);
    //        ssr.a *= glossiness;
    //    }
    //    else
    //    {
    //        tapScreenSpaceReflection(1, tc, pos, norm, ssr, sceneMap, glossiness);
    //    }
    //
    //
    //    glossenv = mix(glossenv, ssr.rgb, ssr.a);
    //}
    if (cube_snapshot != 1 && (transparent || fs_ssr_none == 0)) // fs_ssr_none: no SSR buffer this frame
    {
        float roughness = 1.0 - glossiness;
        if (roughness < 0.7)
        {
            vec4 ssr = vec4(0.0);

            if (transparent)
            {
                tapScreenSpaceReflection(1, tc, pos.xyz, norm, ssr, sceneMap, glossiness);
            }
            else
            {
                ssr = textureLod(sceneMap, tc, roughness * ssrMipScale);
            }

            if (ssr.a > 0.001)
            {
                ssr.rgb /= ssr.a;

                float l = dot(ssr.rgb, vec3(0.2126, 0.7152, 0.0722));
                ssr.rgb /= max(1.0 - l, 0.001);

                ssr.a *= 1.0 - smoothstep(0.6, 0.7, roughness);

                if (transparent)
                    ssr.a *= glossiness;

                glossenv = mix(glossenv, ssr.rgb, ssr.a);
            }
        }
    }
    // </FS:Trish>
#endif

    tapHeroProbe(glossenv, pos, norm, glossiness);
}

void doProbeSample(inout vec3 ambenv, inout vec3 glossenv,
        vec2 tc, vec3 pos, vec3 norm, float glossiness, bool transparent, vec3 amblit)
{
    fsDoProbeSample(ambenv, glossenv, tc, pos, norm, norm, glossiness, transparent, amblit);
}

// sampleReflectionProbes for an opaque surface in the soften pass with the Firestorm input:
// the irradiance lobe along amb_norm (the bent normal, FSRenderBentNormals)
void sampleReflectionProbesFS(inout vec3 ambenv, inout vec3 glossenv,
        vec2 tc, vec3 pos, vec3 norm, vec3 amb_norm, float glossiness, vec3 amblit)
{
    preProbeSample(pos);
    fsDoProbeSample(ambenv, glossenv, tc, pos, norm, amb_norm, glossiness, false, amblit);
}

void sampleReflectionProbes(inout vec3 ambenv, inout vec3 glossenv,
        vec2 tc, vec3 pos, vec3 norm, float glossiness, bool transparent, vec3 amblit)
{
    preProbeSample(pos);
    doProbeSample(ambenv, glossenv, tc, pos, norm, glossiness, transparent, amblit);
}

void sampleReflectionProbesWater(inout vec3 ambenv, inout vec3 glossenv,
        vec2 tc, vec3 pos, vec3 norm, float glossiness, vec3 amblit)
{
    // don't sample automatic probes for water
    sample_automatic = false;
    preProbeSample(pos);
    sample_automatic = true;
    // always include void probe on water
    if (refmapCount > 0 && probeInfluences < REF_SAMPLE_COUNT) // <FS:Trish/> no default while recapturing
    {
        probeIndex[probeInfluences++] = 0;
    }

    doProbeSample(ambenv, glossenv, tc, pos, norm, glossiness, false, amblit);
}

void debugTapRefMap(vec3 pos, vec3 dir, float depth, int i, inout vec4 col)
{
    vec3 origin = vec3(0,0,0);

    bool manual_probe = abs(refIndex[i].w) > 0;

    if (manual_probe)
    {
        if (refIndex[i].w < 0)
        {
            boxIntersectDebug(origin, pos, refBox[i], col);
        }
        else
        {
            float r = refSphere[i].w; // radius of sphere volume
            float rr = r * r; // radius squared

            float t = 0.0;

            sphereIntersectDebug(origin, dir, refSphere[i].xyz, rr, depth, col);
        }
    }
}

vec4 sampleReflectionProbesDebug(vec3 pos)
{
    vec4 col = vec4(0,0,0,0);

    vec3 dir = normalize(pos);

    float d = length(pos);

    for (int i = 1; i < refmapCount; ++i)
    {
        debugTapRefMap(pos, dir, d, i, col);
    }

#if 0 //debug getStartIndex
    col.g = float(getStartIndex(pos));

    col.g /= 255.0;
    col.rb = vec2(0);
    col.a = 1.0;
#endif

    return col;
}

void fsSampleReflectionProbesLegacy(inout vec3 ambenv, inout vec3 glossenv, inout vec3 legacyenv,
        vec2 tc, vec3 pos, vec3 norm, vec3 fs_amb_norm, float glossiness, float envIntensity, bool transparent, vec3 amblit)
{
    float reflection_lods = max_probe_lod;
    preProbeSample(pos);
    fsSetProbeInterior(pos, norm); // <FS:Trish/> FSRenderProbeInteriorMask

    vec3 refnormpersp = reflect(pos.xyz, norm.xyz);

    ambenv = amblit;

    // Both lobes in one probe walk when both are wanted; see sampleProbesAmbientAndGloss.
    bool fused = classic_mode == 0 && glossiness > 0.0;
    // <FS:Trish> And the sharp environment lobe in that same walk, when it is wanted too
    bool fs_fold_legacy = fused && envIntensity > 0.0;
    // </FS:Trish>

    if (classic_mode == 0 && !fused)
        ambenv = sampleProbeAmbient(pos, fs_amb_norm, amblit);

    if (glossiness > 0.0)
    {
        // (1.0 - glossiness) is this path's perceptual roughness -- it is already what selects
        // the prefiltered mip, so the lobe correction reads it the same way.
        float perceptualRoughness = 1.0 - glossiness;

        // Bend toward the normal with roughness, as doProbeSample does for PBR. A prefiltered
        // probe sampled along the mirror direction fetches from slightly the wrong place on
        // exactly the surfaces whose lobe is widest, which reads as reflections sliding across
        // curvature. The two lookups below keep the mirror direction on purpose: legacyenv is
        // the roughness-zero case, where the bend is the identity anyway, and the screen-space
        // march wants the true reflection ray.
        vec3 dominantDir = getSpecularDominantDir(norm.xyz, normalize(refnormpersp), perceptualRoughness);

        float lod = perceptualRoughness*reflection_lods;
        if (fused)
        {
            // <FS:Trish> With the legacy environment lobe when it is wanted (fs_fold_legacy)
            //sampleProbesAmbientAndGloss(pos, fs_amb_norm, dominantDir, lod, amblit, ambenv, glossenv);
            sampleProbesAmbientAndGloss(pos, fs_amb_norm, dominantDir, lod, amblit, ambenv, glossenv,
                                        fs_fold_legacy, normalize(refnormpersp), legacyenv);
            // </FS:Trish>
        }
        else
        {
            glossenv = sampleProbes(pos, dominantDir, lod);
        }
    }

    // <FS:Trish> Its own walk only when the walk above did not take it
    //if (envIntensity > 0.0)
    if (envIntensity > 0.0 && !fs_fold_legacy)
    // </FS:Trish>
    {
        legacyenv = sampleProbes(pos, normalize(refnormpersp), 0.0);
    }

#if defined(SSR)
    // <FS:Trish> GCP: as in fsDoProbeSample
    //if (cube_snapshot != 1)
    //{
    //    vec4 ssr = vec4(0);
    //
    //    if (transparent)
    //    {
    //        tapScreenSpaceReflection(1, tc, pos, norm, ssr, sceneMap, 1);
    //        ssr.a *= glossiness;
    //    }
    //    else
    //    {
    //        tapScreenSpaceReflection(1, tc, pos, norm, ssr, sceneMap, glossiness);
    //    }
    //
    //    glossenv = mix(glossenv, ssr.rgb, ssr.a);
    //    legacyenv = mix(legacyenv, ssr.rgb, ssr.a);
    //}
    if (cube_snapshot != 1 && (transparent || fs_ssr_none == 0)) // fs_ssr_none: no SSR buffer this frame
    {
        float roughness = 1.0 - glossiness;
        // GCP: the env reflection (legacyenv) is Blinn-Phong and ignores roughness: it takes the sharp SSR, and
        // an env-shiny surface gets SSR however rough its specular is (the trace runs it as a mirror,
        // screenSpaceReflTraceF). It used to take the roughness-blurred one, or none past roughness 0.7.
        // A transparent surface traces once here, as a mirror when it is env-shiny: the trace is a single
        // ray along the mirror direction whatever the roughness, so both reflections can share it.
        bool env_shiny = envIntensity > 0.0;
        vec4 ssr_traced = vec4(0.0);
        if (transparent && (roughness < 0.7 || env_shiny))
        {
            tapScreenSpaceReflection(1, tc, pos.xyz, norm, ssr_traced, sceneMap, env_shiny ? 1.0 : glossiness);
        }

        if (roughness < 0.7)
        {
            vec4 ssr = vec4(0.0);

            if (transparent)
            {
                //tapScreenSpaceReflection(1, tc, pos.xyz, norm, ssr, sceneMap, glossiness);
                ssr = ssr_traced;
            }
            else
            {
                float ssrLod = clamp(log2(1.0 + roughness * roughness * ssrMipScale * 4.0), 0.0, ssrMipScale);
                ssr = textureLod(sceneMap, tc, ssrLod);
            }

            if (ssr.a > 0.001)
            {
                ssr.rgb /= ssr.a;
                float l = dot(ssr.rgb, vec3(0.2126, 0.7152, 0.0722));
                ssr.rgb /= max(1.0 - l, 0.001);

                ssr.a *= 1.0 - smoothstep(0.6, 0.7, roughness);

                if (transparent)
                    ssr.a *= glossiness;

                glossenv = mix(glossenv, ssr.rgb, ssr.a);
                //legacyenv = mix(legacyenv, ssr.rgb, ssr.a);
            }
        }

        if (env_shiny)
        {
            vec4 ssr_sharp = transparent ? ssr_traced : textureLod(sceneMap, tc, 0.0);

            if (ssr_sharp.a > 0.001)
            {
                ssr_sharp.rgb /= ssr_sharp.a;
                float l = dot(ssr_sharp.rgb, vec3(0.2126, 0.7152, 0.0722));
                ssr_sharp.rgb /= max(1.0 - l, 0.02); // capped recovery: emissive hits blow out otherwise

                legacyenv = mix(legacyenv, ssr_sharp.rgb, ssr_sharp.a);
            }
        }
    }
    // </FS:Trish>
#endif

    tapHeroProbe(glossenv, pos, norm, glossiness);
    tapHeroProbe(legacyenv, pos, norm, 1.0);
}

void sampleReflectionProbesLegacy(inout vec3 ambenv, inout vec3 glossenv, inout vec3 legacyenv,
        vec2 tc, vec3 pos, vec3 norm, float glossiness, float envIntensity, bool transparent, vec3 amblit)
{
    fsSampleReflectionProbesLegacy(ambenv, glossenv, legacyenv, tc, pos, norm, norm, glossiness, envIntensity, transparent, amblit);
}

// sampleReflectionProbesLegacy for an opaque surface in the soften pass with the Firestorm
// inputs; see sampleReflectionProbesFS
void sampleReflectionProbesLegacyFS(inout vec3 ambenv, inout vec3 glossenv, inout vec3 legacyenv,
        vec2 tc, vec3 pos, vec3 norm, vec3 amb_norm, float glossiness, float envIntensity, vec3 amblit)
{
    fsSampleReflectionProbesLegacy(ambenv, glossenv, legacyenv, tc, pos, norm, amb_norm, glossiness, envIntensity, false, amblit);
}

// <FS:Trish> The sharp environment reflection alone, for a fully fullbright legacy surface in the
// soften pass (softenLightF.glsl), whose ambient and glossy lobes would be thrown away: legacyenv
// exactly as sampleReflectionProbesLegacy gives it for an opaque surface (transparent false),
// without the other walks. Call with envIntensity > 0.
void fsSampleReflectionProbesLegacyEnv(inout vec3 legacyenv, vec2 tc, vec3 pos, vec3 norm, float envIntensity)
{
    preProbeSample(pos);
    fsSetProbeInterior(pos, norm); // FSRenderProbeInteriorMask

    vec3 refnormpersp = reflect(pos.xyz, norm.xyz);

    if (envIntensity > 0.0)
    {
        legacyenv = sampleProbes(pos, normalize(refnormpersp), 0.0);
    }

#if defined(SSR)
    // GCP: the sharp SSR, as fsSampleReflectionProbesLegacy takes it for an opaque surface
    if (cube_snapshot != 1 && envIntensity > 0.0 && fs_ssr_none == 0) // fs_ssr_none: no SSR buffer this frame
    {
        vec4 ssr_sharp = textureLod(sceneMap, tc, 0.0);

        if (ssr_sharp.a > 0.001)
        {
            ssr_sharp.rgb /= ssr_sharp.a;
            float l = dot(ssr_sharp.rgb, vec3(0.2126, 0.7152, 0.0722));
            ssr_sharp.rgb /= max(1.0 - l, 0.02); // capped recovery: emissive hits blow out otherwise

            legacyenv = mix(legacyenv, ssr_sharp.rgb, ssr_sharp.a);
        }
    }
#endif

    tapHeroProbe(legacyenv, pos, norm, 1.0);
}
// </FS:Trish>

void applyGlossEnv(inout vec3 color, vec3 glossenv, vec4 spec, vec3 pos, vec3 norm)
{
    glossenv *= 0.5; // fudge darker
    float fresnel = clamp(1.0+dot(normalize(pos.xyz), norm.xyz), 0.3, 1.0);
    fresnel *= fresnel;
    fresnel *= spec.a;
    glossenv *= spec.rgb*fresnel;
    glossenv *= vec3(1.0) - color; // fake energy conservation
    color.rgb += glossenv*0.5;
}

 void applyLegacyEnv(inout vec3 color, vec3 legacyenv, vec4 spec, vec3 pos, vec3 norm, float envIntensity)
 {
    vec3 reflected_color = legacyenv;
    vec3 lookAt = normalize(pos);
    float fresnel = 1.0+dot(lookAt, norm.xyz);
    fresnel *= fresnel;
    fresnel = min(fresnel+envIntensity, 1.0);
    reflected_color *= (envIntensity*fresnel);
    color = mix(color.rgb, reflected_color*0.5, envIntensity);
 }
