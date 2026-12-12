/**
 * @file class1/deferred/deferredUtil.glsl
 *
 * $LicenseInfo:firstyear=2007&license=viewerlgpl$
 * Second Life Viewer Source Code
 * Copyright (C) 2007, Linden Research, Inc.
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


/*  Parts of this file are taken from Sascha Willem's Vulkan GLTF refernce implementation
MIT License

Copyright (c) 2018 Sascha Willems

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
*/

uniform sampler2D normalMap;
uniform sampler2D depthMap;
uniform sampler2D projectionMap; // rgba
uniform sampler2D brdfLut;

// projected lighted params
uniform mat4 proj_mat; //screen space to light space projector
uniform vec3 proj_n; // projector normal
uniform vec3 proj_p; //plane projection is emitting from (in screen space)
uniform float proj_focus; // distance from plane to begin blurring
uniform float proj_lod  ; // (number of mips in proj map)
uniform float proj_range; // range between near clip and far clip plane of projection
uniform float proj_ambiance;

// Classic (legacy pre-PBR) sky lighting is a per-program compile-time variant, not a runtime
// uniform: the two paths differ by whole blocks of maths and a probe sample, and only one of
// them is ever live for a given sky. A macro rather than a const global -- these sources are
// separately compiled units linked into one program, and several of them declare this.
uniform int classic_mode;

// light params
uniform vec3 color; // light_color
uniform float size; // light_size

// Shared matrix stack + derived matrices, spliced from
// class1/deferred/matricesBlock.glsl and bound at UB_MATRICES.
//[ENGINE_BLOCK Matrices]
uniform mat4 inv_proj;
uniform vec2 screen_res;

const float M_PI = 3.14159265;
const float ONE_OVER_PI = 0.3183098861;

// A floor on perceptual roughness. This is what bounds the specular peak of a punctual light,
// which is otherwise unbounded -- a delta light has no solid angle, and D goes as
// 1/(pi*alpha^2), so at alpha -> 0 a single pixel takes an arbitrarily large value and flickers
// as the camera moves.
//
// It cannot be lowered on the strength of the specular antialiasing in globalF.glsl. That
// measures normal VARIANCE, so it widens roughness exactly where a minified normal map lost
// detail and not at all on a flat polished surface -- which is the case this floor exists for.
// The two cover different surfaces; neither substitutes for the other.
//
// The sun is the exception and does not need it: sunDiscRoughness widens by the solar disc's
// real angular size, which is a physical bound rather than an invented one.
const float MIN_PBR_ROUGHNESS = 0.045;

// PUNCTUAL_LIGHT_SCALE and MAX_PUNCTUAL_RADIANCE are injected by llshadermgr.cpp alongside the
// GBuffer flags. Both have to hold across separately compiled objects, which a global const
// cannot do.

vec3 srgb_to_linear(vec3 cs);
vec3 linear_to_srgb(vec3 cs);
vec3 atmosFragLightingLinear(vec3 light, vec3 additive, vec3 atten);

vec4 decodeNormal(vec4 norm);
vec3 unpackGeoNormal(float v);

vec3 clampHDRRange(vec3 color)
{
    // Why do this?
    // There are situations where the color range will go to something insane - potentially producing infs and NaNs even.
    // This is a safety measure to prevent that.
    // -Geenz 2025-03-05
    // Keep exceptional and extreme values from flooding bloom and tonemapping. Firestorm's
    // post-processing is tuned for this bounded HDR range; passing FP16-scale radiance through
    // here can wash the entire frame toward the colour of one bright probe or light.
    color = mix(color, vec3(1.0), isinf(color));
    color = mix(color, vec3(0.0), isnan(color));
    return clamp(color, vec3(0.0), vec3(11.2));
}

// <FS:Trish> NaN to 0 and infinity to the half float maximum, every finite value unchanged: for
// the forward passes, where max(c, 0) alone lets a NaN through on AMD and the sorted or WBOIT
// blend then spreads it over the pixel. clampHDRRange also caps the range, which would change
// what bright alpha looked like.
vec3 fsScrubNaN(vec3 c)
{
    c = mix(c, vec3(0.0), isnan(c));
    return min(c, vec3(65504.0));
}
// </FS:Trish>

// <FS:Trish> Physically based local lights (FSRenderPhysicalLights): an inverse-square falloff in
// place of the legacy curve below. The legacy curve is a squared ramp that reaches zero at the
// light's radius; a real lamp falls off with the square of the distance, so it is bright up close
// and leaves a long dim tail. The radius stays the cut-off (the light volumes and culling depend on
// it), so the inverse square is windowed to reach exactly zero there (Karis 2013, "Real Shading in
// Unreal Engine 4": (1 - x^4)^2). x is distance over radius, as for the legacy curve, so a light's
// shape does not depend on its size. The result is scaled to equal the legacy curve at half the
// radius, so scenes built for the legacy look keep roughly their mid-range brightness and the
// falloff slider still sets the overall level. Near the source x is floored at 0.1, so a surface
// touching a lamp gets 25 times the half-radius value rather than an unbounded one.
// The fog injection (fsVolumetricFogInjectF.glsl) and the dust motes (fsDustMotesV.glsl) do not
// link this file and carry their own copy: keep them in step.
#ifdef FS_PHYSICAL_LIGHTS
float fsPhysicalDistanceAttenuation(float distance, float falloff)
{
    const float X_MIN = 0.1;
    const float WINDOW_HALF = 0.87890625; // (1 - 0.5^4)^2
    // The legacy curve at x = 0.5: 2 (1 - (0.5 + f) / (1 + f))^2 = 0.5 / (1 + f)^2
    float legacy_half = 0.5 / ((1.0 + falloff) * (1.0 + falloff));
    float x2 = distance * distance;
    float window = clamp(1.0 - x2 * x2, 0.0, 1.0);
    window *= window;
    return legacy_half * (window / WINDOW_HALF) * 0.25 / max(x2, X_MIN * X_MIN);
}
#endif
// </FS:Trish>

float calcLegacyDistanceAttenuation(float distance, float falloff)
{
// <FS:Trish> FSRenderPhysicalLights, see fsPhysicalDistanceAttenuation; the legacy curve when off
#ifdef FS_PHYSICAL_LIGHTS
    return fsPhysicalDistanceAttenuation(distance, falloff);
#else
// </FS:Trish>
    float dist_atten = 1.0 - clamp((distance + falloff)/(1.0 + falloff), 0.0, 1.0);
    dist_atten *= dist_atten;

    // Tweak falloff slightly to match pre-EEP attenuation
    // NOTE: this magic number also shows up in a great many other places, search for dist_atten *= to audit
    dist_atten *= 2.0;
    return dist_atten;
// <FS:Trish>
#endif
// </FS:Trish>
}

// The normalized Blinn-Phong specular lobe for a legacy glossiness.
//
// specular_exponent is RenderSpecularExponent, uploaded by LLViewerShaderMgr::uploadValueUniforms
// (a uniform, so changing it does not rebuild the shaders). The
// square is this tree's mapping from an 8-bit material field to an exponent, and it is what
// makes the top of the glossiness range spend most of its resolution on very tight lobes.
//
// The normalization keeps the lobe's integral independent of the exponent, so polishing a
// surface concentrates its highlight rather than adding energy to it. Its 2^(-n/2) term only
// does anything as n approaches zero, where it holds the denominator off zero; by the exponents
// a glossy surface uses it is below 1e-6 and this is (n+2)(n+4) / 8*pi*n.
//
// Every caller takes nh from calcHalfVectors, which floors it above zero -- pow() is undefined
// at a zero base with a zero exponent, which is reachable here only through a glossiness of
// zero, and every call site already gates on that being positive.
uniform float specular_exponent;

float blinnPhongLobe(float nh, float glossiness)
{
    float n = glossiness * glossiness * specular_exponent;
    float norm = ((n + 2.0) * (n + 4.0)) / (8.0 * M_PI * (exp2(-n * 0.5) + n));

    return pow(nh, n) * norm;
}

// In:
//   lv  unnormalized surface to light vector
//   n   normal of the surface
//   pos unnormalized camera to surface vector
// Out:
//   l   normalized surace to light vector
//   nl  diffuse angle
//   nh  specular angle
void calcHalfVectors(vec3 lv, vec3 n, vec3 v,
    out vec3 h, out vec3 l, out float nh, out float nl, out float nv, out float vh, out float lightDist)
{
    l  = normalize(lv);
    h  = normalize(l + v);

    // lower bound to avoid divide by zero
    float eps = 0.000001;
    nh = clamp(dot(n, h), eps, 1.0);
    nl = clamp(dot(n, l), eps, 1.0);
    nv = clamp(dot(n, v), eps, 1.0);
    vh = clamp(dot(v, h), eps, 1.0);

    lightDist = length(lv);
}

// In:
//   light_center
//   pos
// Out:
//   dist
//   l_dist
//   lv
//   proj_tc  Projector Textue Coordinates
bool clipProjectedLightVars(vec3 light_center, vec3 pos, out float dist, out float l_dist, out vec3 lv, out vec4 proj_tc )
{
    lv = light_center - pos.xyz;
    dist = length(lv);
    bool clipped = (dist >= size);
    if ( !clipped )
    {
        dist /= size;

        l_dist = -dot(lv, proj_n);
        vec4 projected_point = (proj_mat * vec4(pos.xyz, 1.0));
        clipped = (projected_point.z < 0.0);
        projected_point.xyz /= projected_point.w;
        proj_tc = projected_point;
    }

    return clipped;
}

vec2 getScreenCoordinate(vec2 screenpos)
{
    vec2 sc = screenpos.xy * 2.0;
    return sc - vec2(1.0, 1.0);
}

vec4 getNorm(vec2 screenpos)
{
    vec4 norm = decodeNormal(texture(normalMap, screenpos.xy));
    return norm;
}

vec4 getNormRaw(vec2 screenpos)
{
    vec4 norm = texture(normalMap, screenpos.xy);
    return norm;
}

// The un-perturbed surface normal, out of the blue channel the normal attachment shares between
// environment intensity and a packed geometric normal. A legacy fragment stored the former and
// has no geometric normal to give, so it gets the shading normal back and any test against it
// degenerates to a no-op rather than needing a guard at every call site.
vec3 getGeoNorm(vec2 screenpos)
{
    vec4 raw = getNormRaw(screenpos);
    return GET_GBUFFER_FLAG(raw.w, GBUFFER_FLAG_HAS_PBR) ? unpackGeoNormal(raw.b)
                                                         : decodeNormal(raw).xyz;
}

// <FS:Trish> getNorm and getGeoNorm of the same pixel from one fetch of the normal attachment
vec4 getNormAndGeoNorm(vec2 screenpos, out vec3 geo)
{
    vec4 raw = getNormRaw(screenpos);
    vec4 norm = decodeNormal(raw);
    geo = GET_GBUFFER_FLAG(raw.w, GBUFFER_FLAG_HAS_PBR) ? unpackGeoNormal(raw.b) : norm.xyz;
    return norm;
}
// </FS:Trish>

// Convert a stored screen-depth sample to its NDC z under the active depth convention.
// Under reverse-Z the C++ side sets glClipControl(GL_ZERO_TO_ONE) and feeds reversed
// zero-to-one projections, so the buffer already holds ndc z; the legacy convention needs
// the [0,1]->[-1,1] remap. Callers that also attach aoUtil.glsl must not redefine this.
float ndcZFromScreenDepth(float d)
{
#ifdef REVERSE_Z
    return d;
#else
    return 2.0 * d - 1.0;
#endif
}

// True when a stored depth sample lies on the far plane (an unwritten sky pixel). The far
// plane is 0 under reverse-Z and 1 otherwise.
bool isFarDepth(float d)
{
#ifdef REVERSE_Z
    return d <= 0.0;
#else
    return d >= 1.0;
#endif
}

// get linear depth value given a depth buffer sample d and znear and zfar values
float linearDepth(float d, float znear, float zfar)
{
#ifdef REVERSE_Z
    // Reversed zero-to-one: d=1 -> znear, d=0 -> zfar. No cancellation (all-positive denom).
    return znear * zfar / (znear + d * (zfar - znear));
#else
    d = d * 2.0 - 1.0;
    return znear * 2.0 * zfar / (zfar + znear - d * (zfar - znear));
#endif
}

float linearDepth01(float d, float znear, float zfar)
{
    return linearDepth(d, znear, zfar) / zfar;
}

float getDepth(vec2 pos_screen)
{
    float depth = texture(depthMap, pos_screen).r;
    return depth;
}

vec4 getTexture2DLodAmbient(vec2 tc, float lod)
{
#ifndef FXAA_GLSL_120
    vec4 ret = textureLod(projectionMap, tc, lod);
#else
    vec4 ret = texture(projectionMap, tc);
#endif
    // projectionMap is an sRGB texture bound without hardware decode; convert it to linear.
    ret.rgb = srgb_to_linear(ret.rgb);

    vec2 dist = tc-vec2(0.5);
    float d = dot(dist,dist);
    ret *= min(clamp((0.25-d)/0.25, 0.0, 1.0), 1.0);

    return ret;
}

vec4 getTexture2DLodDiffuse(vec2 tc, float lod)
{
#ifndef FXAA_GLSL_120
    vec4 ret = textureLod(projectionMap, tc, lod);
#else
    vec4 ret = texture(projectionMap, tc);
#endif
    // projectionMap is an sRGB texture bound without hardware decode; convert it to linear.
    ret.rgb = srgb_to_linear(ret.rgb);

    vec2 dist = vec2(0.5) - abs(tc-vec2(0.5));
    float det = min(lod/(proj_lod*0.5), 1.0);
    float d = min(dist.x, dist.y);
    float edge = 0.25*det;
    ret *= clamp(d/edge, 0.0, 1.0);

    return ret;
}

// lit     This is set by the caller: if (nl > 0.0) { lit = attenuation * nl * noise; }
// Uses:
//   color   Projected spotlight color
vec3 getProjectedLightAmbiance(float amb_da, float attenuation, float lit, float nl, float noise, vec2 projected_uv)
{
    vec4 amb_plcol = getTexture2DLodAmbient(projected_uv, proj_lod);
    vec3 amb_rgb   = amb_plcol.rgb * amb_plcol.a;

    amb_da += proj_ambiance;
    amb_da += (nl*nl*0.5+0.5) * proj_ambiance;
    amb_da *= attenuation * noise;
    amb_da = min(amb_da, 1.0-lit);

    return (amb_da * color.rgb * amb_rgb);
}

// Returns projected light in Linear
// Uses global spotlight color:
//  color
// NOTE: projected.a will be pre-multiplied with projected.rgb
vec3 getProjectedLightDiffuseColor(float light_distance, vec2 projected_uv)
{
    float diff = clamp((light_distance - proj_focus)/proj_range, 0.0, 1.0);
    float lod = diff * proj_lod;
    vec4 plcol = getTexture2DLodDiffuse(projected_uv.xy, lod);

    return color.rgb * plcol.rgb * plcol.a;
}

vec4 texture2DLodSpecular(vec2 tc, float lod)
{
#ifndef FXAA_GLSL_120
    vec4 ret = textureLod(projectionMap, tc, lod);
#else
    vec4 ret = texture(projectionMap, tc);
#endif
    // projectionMap is an sRGB texture bound without hardware decode; convert it to linear.
    ret.rgb = srgb_to_linear(ret.rgb);

    vec2 dist = vec2(0.5) - abs(tc-vec2(0.5));
    float det = min(lod/(proj_lod*0.5), 1.0);
    float d = min(dist.x, dist.y);
    d *= min(1, d * (proj_lod - lod)); // BUG? extra factor compared to diffuse causes N repeats
    float edge = 0.25*det;
    ret *= clamp(d/edge, 0.0, 1.0);

    return ret;
}

// See: clipProjectedLightVars()
vec3 getProjectedLightSpecularColor(vec3 pos, vec3 n )
{
    vec3 slit = vec3(0);
    vec3 ref = reflect(normalize(pos), n);

    //project from point pos in direction ref to plane proj_p, proj_n
    vec3 pdelta = proj_p-pos;
    float l_dist = length(pdelta);
    float ds = dot(ref, proj_n);
    if (ds < 0.0)
    {
        vec3 pfinal = pos + ref * dot(pdelta, proj_n)/ds;
        vec4 stc = (proj_mat * vec4(pfinal.xyz, 1.0));
        if (stc.z > 0.0)
        {
            stc /= stc.w;
            slit = getProjectedLightDiffuseColor( l_dist, stc.xy ); // NOTE: Using diffuse due to texture2DLodSpecular() has extra: d *= min(1, d * (proj_lod - lod));
        }
    }
    return slit; // specular light
}

vec3 getProjectedLightSpecularColor(float light_distance, vec2 projected_uv)
{
    float diff = clamp((light_distance - proj_focus)/proj_range, 0.0, 1.0);
    float lod = diff * proj_lod;
    vec4 plcol = getTexture2DLodDiffuse(projected_uv.xy, lod); // NOTE: Using diffuse due to texture2DLodSpecular() has extra: d *= min(1, d * (proj_lod - lod));

    return color.rgb * plcol.rgb * plcol.a;
}

vec4 getPosition(vec2 pos_screen)
{
    float depth = getDepth(pos_screen);
    vec2 sc = getScreenCoordinate(pos_screen);
    vec4 ndc = vec4(sc.x, sc.y, ndcZFromScreenDepth(depth), 1.0);
    vec4 pos = inv_proj * ndc;
    pos /= pos.w;
    pos.w = 1.0;
    return pos;
}

// get position given a normalized device coordinate
vec3 getPositionWithNDC(vec3 ndc)
{
    vec4 pos = inv_proj * vec4(ndc, 1.0);
    return pos.xyz / pos.w;
}

// <FS:Trish> getPositionWithNDC(ndc).z alone: the z and w rows of the product, for a caller that
// wants only the depth (the water's shoreline fade)
float fsPositionZWithNDC(vec3 ndc)
{
    vec4 h = vec4(ndc, 1.0);
    float z = dot(vec4(inv_proj[0][2], inv_proj[1][2], inv_proj[2][2], inv_proj[3][2]), h);
    float w = dot(vec4(inv_proj[0][3], inv_proj[1][3], inv_proj[2][3], inv_proj[3][3]), h);
    return z / w;
}
// </FS:Trish>

vec4 getPositionWithDepth(vec2 pos_screen, float depth)
{
    vec2 sc = getScreenCoordinate(pos_screen);
    vec3 ndc = vec3(sc.x, sc.y, ndcZFromScreenDepth(depth));
    return vec4(getPositionWithNDC(ndc), 1.0);
}

// <FS:Trish> getPositionWithNDC for the camera's perspective projection, whose inverse has seven
// terms: with P = (a 0 e 0 / 0 b f 0 / 0 0 c d / 0 0 -1 0) (columns; e, f the off-centre terms of a
// jittered or tiled view, c and d those of reverse-Z and an infinite far plane alike), inverse(P)
// has 1/a, 1/b, e/a, f/b, -1, 1/d and c/d and nothing else, so x = ndc.x / a + e / a, y likewise,
// z = -1, w = ndc.z / d + c / d. The full product multiplied the other nine entries by their
// inputs and added them, as zeros. For the screen passes that unproject a neighbour per sample
// (GTAO, crease AO, SSGI, the light map blur's plane, the SSR hit normal); never for a shadow or
// an orthographic matrix.
vec3 fsUnprojectPersp(vec3 ndc)
{
    float w = inv_proj[2][3] * ndc.z + inv_proj[3][3];
    float iw = 1.0 / w;
    return vec3(inv_proj[0][0] * ndc.x + inv_proj[3][0], inv_proj[1][1] * ndc.y + inv_proj[3][1], inv_proj[3][2]) * iw;
}

// getPositionWithDepth(pos_screen, depth).xyz, as fsUnprojectPersp
vec3 fsPositionWithDepthPersp(vec2 pos_screen, float depth)
{
    vec2 sc = getScreenCoordinate(pos_screen);
    return fsUnprojectPersp(vec3(sc.x, sc.y, ndcZFromScreenDepth(depth)));
}
// </FS:Trish>

vec2 getScreenCoord(vec4 clip)
{
    vec4 ndc = clip;
         ndc.xyz /= clip.w;
    vec2 screen = vec2( ndc.xy * 0.5 );
         screen += 0.5;
    return screen;
}

vec2 getScreenXY(vec4 clip)
{
    vec4 ndc = clip;
         ndc.xyz /= clip.w;
    vec2 screen = vec2( ndc.xy * 0.5 );
         screen += 0.5;
         screen *= screen_res;
    return screen;
}

// Color utils

vec3 colorize_dot(float x)
{
    if (x > 0.0) return vec3( 0, x, 0 );
    if (x < 0.0) return vec3(-x, 0, 0 );
                 return vec3( 0, 0, 1 );
}

vec3 hue_to_rgb(float hue)
{
    if (hue > 1.0) return vec3(0.5);
    vec3 rgb = abs(hue * 6. - vec3(3, 2, 4)) * vec3(1, -1, -1) + vec3(-1, 2, 2);
    return clamp(rgb, 0.0, 1.0);
}

// PBR Utils

// <FS:Trish> The LUT is 512 x 1024 (genbrdflutF.glsl): rows 0-511 are the stock table, row k for (1 - roughness)
// = k / 511, and rows 512-1023 hold the cone-limited slices of FSRenderConeSpecularOcclusion (fsConeBRDF). The
// stock half is read at its texel centres, so nothing bleeds in from the slices below it.
//vec2 BRDF(float NoV, float roughness)
//{
//    return texture(brdfLut, vec2(NoV, roughness)).rg;
//}
vec2 BRDF(float NoV, float roughness)
{
    return texture(brdfLut, vec2(NoV, (0.5 + clamp(roughness, 0.0, 1.0) * 511.0) / 1024.0)).rg;
}

// FSRenderConeSpecularOcclusion (Chan 2018, "Material Advances in Call of Duty: WWII"): the split-sum scale and
// bias of BRDF() with every light direction outside a cone around the normal rejected while integrating. Eight
// slices of 64 rows each, for cos(cone half-angle) 0 (the whole hemisphere, the stock table) to 1 (nothing open,
// scale and bias 0), blended between the two nearest. gloss is 1 - perceptual roughness, as BRDF() takes it.
vec2 fsConeBRDF(float NoV, float gloss, float cone_cos)
{
    float z = clamp(cone_cos, 0.0, 1.0) * 7.0;
    float s0 = floor(z);
    float s1 = min(s0 + 1.0, 7.0);
    float row = 0.5 + clamp(gloss, 0.0, 1.0) * 63.0;
    vec2 a = texture(brdfLut, vec2(NoV, (512.0 + s0 * 64.0 + row) / 1024.0)).rg;
    vec2 b = texture(brdfLut, vec2(NoV, (512.0 + s1 * 64.0 + row) / 1024.0)).rg;
    return mix(a, b, z - s0);
}
// </FS:Trish>

// Lagarde and de Rousiers 2014, "Moving Frostbite to PBR"
float computeSpecularAO(float NoV, float ao, float roughness)
{
    return clamp(pow(NoV + ao, exp2(-16.0 * roughness - 1.0)) - 1.0 + ao, 0.0, 1.0);
}

// Ambient occlusion as a colour rather than a scalar (Jimenez et al. 2016, "Practical Real-Time
// Strategies for Accurate Indirect Occlusion"; this is the polynomial fit Filament ships).
//
// Multiplying irradiance by a single occlusion figure models light that entered the cavity and
// never came back out. Real light entering a cavity bounces, and every bounce is a multiply by
// the surface's own albedo, so what leaves is tinted and there is more of it than one multiply
// allows. The scalar form therefore drives a saturated surface toward neutral black in its own
// creases -- red cloth goes grey in the folds instead of a deeper red -- and the error is worst
// where the occlusion is strongest, which is where the eye is looking.
//
// Per channel, so a dark channel stays dark and a bright one recovers. Never darker than the
// scalar it replaces.
vec3 gtaoMultiBounce(float visibility, vec3 albedo)
{
    vec3 a =  2.0404 * albedo - 0.3324;
    vec3 b = -4.7951 * albedo + 0.6417;
    vec3 c =  2.7552 * albedo + 0.6903;

    return max(vec3(visibility), ((visibility * a + b) * visibility + c) * visibility);
}

// Clamp radiance to a ceiling without turning it a different colour on the way.
//
// A per-channel clamp lets one channel saturate while the others keep climbing, so a highlight
// pushed past the ceiling drifts toward whichever primary saturated first -- a bright warm
// specular goes orange, then red. Scaling by the largest channel holds the ratios, so the
// colour is preserved exactly and only the magnitude gives.
vec3 clampRadiance(vec3 c)
{
    c = max(c, vec3(0));
    float peak = max(max(c.r, c.g), c.b);
    return peak > MAX_PUNCTUAL_RADIANCE ? c * (MAX_PUNCTUAL_RADIANCE / peak) : c;
}

// Multiple-scattering compensation for the punctual specular lobe (Turquin 2019, "Practical
// multiple scattering compensation for microfacet models").
//
// Single-scatter GGX returns only the light that leaves the microsurface after one bounce, and
// the rest is dropped rather than redistributed. The loss grows with roughness and with F0, so
// it is worst on rough metal -- the same deficit pbrIbl compensates for, and it has to be
// compensated on this side too or a rough metal brightens correctly under a probe and stays
// dark under a lamp.
//
// brdf.x + brdf.y is the LUT's directional albedo at F0 = 1, which is exactly the single-
// scatter energy the lobe did return. It reaches 1 at roughness 0, so a mirror gets a
// compensation of 1 and nothing changes there.
//
// Constant across the lights hitting a fragment, so callers evaluate it once and apply it to
// the accumulated specular rather than paying a LUT fetch per light.
vec3 pbrEnergyCompensation(vec3 specularColor, float perceptualRoughness, float nv)
{
    perceptualRoughness = max(perceptualRoughness, MIN_PBR_ROUGHNESS);
    vec2 brdf = BRDF(clamp(nv, 0.0, 1.0), 1.0 - perceptualRoughness);
    float Ess = max(brdf.x + brdf.y, 1e-4);
    return 1.0 + specularColor * (1.0 / Ess - 1.0);
}

// Bend a reflection lookup from the mirror direction toward the normal as the surface
// roughens (Lagarde and de Rousiers 2014, "Moving Frostbite to PBR", listing 21).
//
// The mirror direction is where a perfectly smooth surface reflects from, but a GGX lobe on a
// rough surface is not centred there -- it leans toward the normal, and increasingly so with
// roughness. Sampling the prefiltered probe along the mirror direction therefore fetches from
// slightly the wrong place on exactly the surfaces whose lobe is widest, which reads as
// reflections sliding across curvature.
vec3 getSpecularDominantDir(vec3 n, vec3 r, float perceptualRoughness)
{
    float smoothness = 1.0 - perceptualRoughness;
    float lerpFactor = smoothness * (sqrt(smoothness) + perceptualRoughness);
    // <FS:Trish> r = -n (a flipped two-sided normal) at lerpFactor 0.5 cancels to zero, and
    // normalize(0) is NaN in the probe lookup
    vec3 d = mix(n, r, lerpFactor);
    return dot(d, d) > 1e-8 ? normalize(d) : n;
    // </FS:Trish>
}

// Attenuate a reflection that a normal map has aimed into the surface it sits on.
//
// Perturbing the shading normal can point the reflection vector below the geometric horizon,
// where the probe still returns whatever radiance lies that way -- light arriving through the
// ground the surface is resting on. Filament's form: fade quadratically as the reflection
// approaches the geometric plane, and cut it entirely once past.
float horizonOcclusion(vec3 r, vec3 geometricNormal)
{
    // Both normalized here rather than trusted from the caller. The term is a dot product read
    // as a cosine, so an unnormalized reflection vector scales it by that vector's length -- and
    // the natural thing to hand this is an eye-space reflect(), whose length is the distance to
    // the camera. That turns a fixed geometric relationship into a distance-dependent one.
    vec3 rn = normalize(r);
    vec3 gn = normalize(geometricNormal);

    // Clamped low as well as high, before the square. Squaring is only a falloff shape while the
    // value is in [0,1]; below zero it turns the sign around and grows, so a reflection further
    // under the horizon would brighten rather than darken -- the failure is silent, and it is
    // worst exactly where the term was supposed to bite hardest.
    float horizon = clamp(1.0 + dot(rn, gn), 0.0, 1.0);
    return horizon * horizon;
}

// <FS:Trish> acos to about 7e-5 radians (Abramowitz and Stegun 4.4.45, the form of Lagarde's acosFast4):
// one square root and a cubic in place of the library acos, for fsHorizonOcclusion and fsSmoothTerminator.
float fsFastAcos(float x)
{
    float ax = min(abs(x), 1.0);
    float s = ((-0.0187293 * ax + 0.0742610) * ax - 0.2121144) * ax + 1.5707288;
    s *= sqrt(1.0 - ax);
    return x >= 0.0 ? s : 3.14159265 - s;
}
// </FS:Trish>

// <FS:Trish> FSRenderHorizonCone: indirect specular horizon occlusion of Patry, "Real-Time Samurai Cinema"
// (SIGGRAPH 2021 Advances, Ghost of Tsushima). The term above only acts once the reflection points below the
// surface and ignores roughness; the back sides of normal map bumps keep reflecting light from inside the
// surface they sit on. Here the reflected rays are a cone holding 95 % of the GGX lobe's energy,
//   tan(theta_c) = alpha sqrt(0.95 / 0.05)
// the normal mapped normal n_m is projected into the plane of r and the geometric normal n_v (n_p, at
// theta_p from n_v; r at theta_r), and the cone dips theta_o below the surface:
//   theta_o = min(theta_r + theta_c - pi/2, 2 theta_p)
// clamped to 2 theta_p since the BRDF already accounts for a flat surface and r turns twice as far as the
// normal. The occluded fraction is 0.95 smoothstep(0, 2 theta_c, theta_o). Returns the visible fraction, the
// smaller of this and the term above, so neither counts twice. fs_horizon_cone: its strength, 0 off.
// theta_p is signed: positive when n_p leans the way r heads along the surface, which turns r down toward the
// horizon (the back side of a bump); negative when it leans toward the viewer and lifts r away from it, which
// can only open the cone compared with the flat surface the BRDF already accounts for, so it occludes nothing.
// Unsigned, a bump facing the viewer was occluded as if it faced away, on rough surfaces at grazing angles.
uniform float fs_horizon_cone;
float fsHorizonOcclusion(vec3 r, vec3 n_m, vec3 n_v, float perceptual_roughness)
{
    if (fs_horizon_cone <= 0.0)
    {
        return horizonOcclusion(r, n_v);
    }
    vec3 rn = normalize(r);
    vec3 vn = normalize(n_v);
    // horizonOcclusion(r, n_v), from the vectors already normalized here
    float rv = dot(rn, vn);
    float stock = clamp(1.0 + rv, 0.0, 1.0);
    stock *= stock;
    vec3 plane = cross(rn, vn);
    float plane_len2 = dot(plane, plane);
    if (plane_len2 < 1e-8)
    {
        return stock;   // r along the geometric normal: nothing dips
    }
    plane *= inversesqrt(plane_len2);
    vec3 np = n_m - plane * dot(n_m, plane);
    float np_len2 = dot(np, np);
    if (np_len2 < 1e-8)
    {
        return stock;
    }
    np *= inversesqrt(np_len2);
    const float HALF_PI = 1.5707963;
    //float theta_p = acos(clamp(dot(np, vn), -1.0, 1.0));
    //float theta_r = acos(clamp(dot(rn, vn), -1.0, 1.0));
    //float alpha = perceptual_roughness * perceptual_roughness;
    //float theta_c = atan(alpha * 4.3588989);
    // signed, see above: rn - vn rv is the way r heads along the surface
    float theta_p = fsFastAcos(clamp(dot(np, vn), -1.0, 1.0));
    theta_p = dot(np, rn - vn * rv) >= 0.0 ? theta_p : -theta_p;
    float theta_r = fsFastAcos(clamp(rv, -1.0, 1.0));
    float x = perceptual_roughness * perceptual_roughness * 4.3588989;
    float theta_c = fsFastAcos(inversesqrt(1.0 + x * x)); // atan(x), x >= 0
    float theta_o = min(theta_r + theta_c - HALF_PI, 2.0 * theta_p);
    float occluded = 0.95 * smoothstep(0.0, max(2.0 * theta_c, 1e-4), theta_o);
    return min(stock, 1.0 - occluded * min(fs_horizon_cone, 1.0));
}
// </FS:Trish>

// Widen a specular lobe to account for the sun being a disc rather than a point (Karis 2013,
// "Real Shading in Unreal Engine 4" -- the sphere-light normalization).
//
// A delta light gives a smooth surface an infinitely small highlight, which is why one has to
// be floored into existence by MIN_PBR_ROUGHNESS. The sun subtends about half a degree, so its
// highlight has a real angular size; giving it one lets the roughness floor stay low without
// the sun's own reflection aliasing.
float sunDiscRoughness(float perceptualRoughness)
{
    // Angular radius of the solar disc in radians -- about 0.27 degrees.
    const float SUN_ANGULAR_RADIUS = 0.00465;
    float alpha = perceptualRoughness * perceptualRoughness;
    return sqrt(clamp(alpha + SUN_ANGULAR_RADIUS, 0.0, 1.0));
}

// Firestorm shading occlusion terms. Both strengths are uniforms (LLViewerShaderMgr::
// uploadValueUniforms), 0 when their setting is off -- and a program nobody uploads them to
// reads 0 too. At 0 each helper returns its "off" value exactly, so the image is unchanged.
uniform float fs_specular_occlusion; // FSRenderSpecularOcclusion ? FSRenderSpecularOcclusionStrength : 0
uniform float fs_micro_shadow;       // FSRenderMicroShadows ? FSRenderMicroShadowsStrength : 0
uniform float fs_ms_diffuse;         // <FS:Trish/> FSRenderMultiscatterDiffuse ? its strength : 0 (fsDiffuseContrib)
uniform float fs_cone_spec_occ;      // <FS:Trish/> FSRenderConeSpecularOcclusion ? its strength : 0 (pbrIbl)
uniform vec2 fs_smooth_terminator;   // <FS:Trish/> FSRenderSmoothTerminator ? (strength, length) : (0, 0.5) (fsSmoothTerminator)
uniform float fs_diffuse_aa;         // <FS:Trish/> FSRenderDiffuseAA ? its strength : 0 (fsDiffuseContrib)
uniform float fs_eon_diffuse;        // <FS:Trish/> FSRenderEONDiffuse ? its strength : 0 (fsDiffuseBase, pbrIbl)

// Specular occlusion from ambient visibility (Lagarde and de Rousiers 2014, "Moving Frostbite to
// PBR", listing 26).
//
// The ambient visibility is a cosine-weighted average over the whole hemisphere, which is the
// right weight for the diffuse lobe but not for a specular one. A glossy lobe looking straight
// out of a crease sees the open sky the crease faces and is barely occluded; the same lobe at a
// grazing view skims along the surface into the walls and is occluded more than the average
// says. A rough lobe is wide enough that the plain visibility is right, and the expression
// collapses to it. ao = 1 gives 1 for every view and roughness.
//
// Returns the visibility to multiply the environment specular by: ao itself when off.
float fsSpecularOcclusion(float ao, float nv, float perceptualRoughness)
{
    if (fs_specular_occlusion <= 0.0)
    {
        return ao;
    }

    float alpha = perceptualRoughness * perceptualRoughness;
    float so = clamp(pow(clamp(nv, 0.0, 1.0) + ao, exp2(-16.0 * alpha - 1.0)) - 1.0 + ao, 0.0, 1.0);
    return mix(ao, so, min(fs_specular_occlusion, 1.0));
}

// Normal-map micro-shadowing (Chan 2018, "Material Advances in Call of Duty: WWII").
//
// The occlusion of a normal-mapped surface describes a cone of directions the detail leaves open,
// with its axis along the shading normal. A light low enough to fall outside that cone is blocked
// by the very bumps the normal map draws, which no shadow map is fine enough to see. The cone's
// half-angle follows from the visibility (cos^2 = 1 - ao for a cosine-weighted cone), and
// |N.L| + 2 ao^2 - 1 is the smooth form of "is L inside it".
//
// nl is against the perturbed normal: the G-buffer keeps only that one for the lighting passes,
// and the formula needs nothing else -- the grazing test is relative to the shading normal, and
// the geometry is carried by the occlusion. Returns 1 when off.
float fsMicroShadow(float nl, float ao)
{
    if (fs_micro_shadow <= 0.0)
    {
        return 1.0;
    }

    float micro = clamp(abs(nl) + 2.0 * ao * ao - 1.0, 0.0, 1.0);
    return mix(1.0, micro, min(fs_micro_shadow, 1.0));
}

// <FS:Trish> FSRenderMultiscatter (off by default): multiple-scattering energy compensation.
//
// Single-scatter GGX returns only the light that leaves the microsurface after one bounce; the
// rest is lost, up to about 40 % on rough metal, which therefore reads too dark under probes and
// lamps. Fdez-Aguera 2019 ("A Multiple-Scattering Microfacet Model for Real-Time Image-based
// Lighting") for the probes, from the same split-sum LUT (A = brdf.x, B = brdf.y):
//   Ess = A + B (directional albedo at F0 = 1), Ems = 1 - Ess
//   FssEss = F0 A + B, Favg = F0 + (1 - F0) / 21, Fms = FssEss Favg / (1 - Ems Favg)
//   specular = FssEss radiance + Fms Ems irradiance
// The multiple-scatter lobe is near diffuse, so it takes the irradiance. The diffuse layer keeps
// what the dielectric (F0 = 0.04) single and multiple scattering leave, relative to the 0.96
// calcDiffuseSpecular already took off, so it is unchanged at normal incidence on a smooth surface.
//
// White furnace: a metal with F0 = 1 under uniform white light (radiance = irradiance = 1) gets
// FssEss = Ess, Favg = 1, Fms = Ess / (1 - Ems) = 1, so specular = Ess + Ems = 1 at every
// roughness, where single scattering alone gives Ess (about 0.6 at roughness 1).
//
// What made an earlier attempt look self-lit, avoided here: Ess is A + B, not F0 A + B (whose
// reciprocal explodes on dielectrics); the single-scatter term is not boosted by 1 / Ess on top of
// the Fms term, and the diffuse gives up what the specular gains; under a legacy sky the classic
// branch decodes the irradiance as sRGB, so the multiple-scatter term does the same; and nothing is
// added while a probe is captured (cube_snapshot), or each capture would brighten the next.
#ifdef FS_MULTISCATTER
uniform int cube_snapshot;

void fsMultiscatterIbl(vec3 specularColor, vec2 brdf, vec3 irradiance, out vec3 ms, out float kd)
{
    ms = vec3(0.0);
    kd = 1.0;
    if (cube_snapshot != 0)
    {
        return;
    }
    float Ess = clamp(brdf.x + brdf.y, 0.0, 1.0);
    float Ems = 1.0 - Ess;

    vec3 FssEss = specularColor * brdf.x + brdf.y;
    vec3 Favg = specularColor + (1.0 - specularColor) / 21.0;
    vec3 Fms = FssEss * Favg / (1.0 - Ems * Favg);
    vec3 irr = classic_mode > 0 ? srgb_to_linear(irradiance * 0.9) : irradiance;
    ms = Fms * Ems * irr;

    const float F0d = 0.04;
    float FssEss_d = F0d * brdf.x + brdf.y;
    float Favg_d = F0d + (1.0 - F0d) / 21.0;
    float Fms_d = FssEss_d * Favg_d / (1.0 - Ems * Favg_d);
    kd = clamp((1.0 - FssEss_d - Fms_d * Ems) / (1.0 - F0d), 0.0, 1.0);
}
#endif
// </FS:Trish>

// <FS:Trish> EON ambient scale, defined further down with the rest of the EON lobe
vec3 fsEONAmbientScale(vec3 rho, float r, float NdotV);
// </FS:Trish>

// set colorDiffuse and colorSpec to the results of GLTF PBR style IBL
void pbrIbl(vec3 diffuseColor,
            vec3 specularColor,
            vec3 radiance, // radiance map sample
            vec3 irradiance, // irradiance map sample
            float ao,       // ambient visibility: the material's own occlusion combined with
                            // whatever screen-space term the caller has, already on that
                            // caller's strength curve. One number, spent once per lobe.
            // <FS:Trish> The reflection's own visibility
            float specAo,   // the material's own occlusion alone: screen-space occlusion is
                            // what the camera sees around the surface, not what its reflection
                            // sees, and darkened the reflection in shapes that moved with the
                            // camera (a shadow in the reflection, with or without SSR)
            // </FS:Trish>
            float nv,       // normal dot view vector
            float perceptualRough,
            out vec3 diffuseOut,
            out vec3 specularOut)
{
    // Keep Firestorm's established single-scatter response. The added multiple-scattering
    // compensation raised rough reflective materials enough to look self-lit under probes.
    vec2 brdf = BRDF(clamp(nv, 0.0, 1.0), 1.0-perceptualRough);
    // <FS:Trish> FSRenderMultiscatter: the energy single scattering loses, added back
    vec3 FssEss = specularColor * brdf.x + brdf.y;
    vec3 ms = vec3(0.0);
    float kd = 1.0;
#ifdef FS_MULTISCATTER
    fsMultiscatterIbl(specularColor, brdf, irradiance, ms, kd);
#endif
    // Multi-bounce (see gtaoMultiBounce), as the classic branch of pbrBaseLight applies it
    diffuseOut = irradiance * diffuseColor * (gtaoMultiBounce(ao, diffuseColor) * kd);
    // <FS:Trish> FSRenderEONDiffuse: the rough surface's own directional albedo under the probes
    if (fs_eon_diffuse > 0.0)
    {
        diffuseOut *= mix(vec3(1.0), fsEONAmbientScale(diffuseColor, perceptualRough, nv), min(fs_eon_diffuse, 1.0));
    }
    // </FS:Trish>
    // <FS:Trish> The reflection's own visibility
    //specularOut = (radiance * FssEss + ms) * fsSpecularOcclusion(ao, nv, perceptualRough);
    // (not evaluated when FSRenderConeSpecularOcclusion at full strength replaces it entirely, below)
    specularOut = vec3(0.0);
    if (fs_cone_spec_occ < 1.0)
    {
        specularOut = (radiance * FssEss + ms) * fsSpecularOcclusion(specAo, nv, perceptualRough);
    }
    // </FS:Trish>
    // <FS:Trish> FSRenderConeSpecularOcclusion (Chan 2018): the reflection's visibility as a cone around the normal
    // (cos^2 of its half-angle = 1 - visibility, Nusselt), and the split-sum integral taken only over light
    // directions inside it (fsConeBRDF), in place of the visibility approximation above. The cone opens up for
    // glossy surfaces seen at grazing angles, where a sharp lobe misses a cone that only roughly fits the real
    // occluders and the reflection was lost to halos: cos' = cos (1 - gloss^2) (1 - (1 - N.V)^4).
    if (fs_cone_spec_occ > 0.0)
    {
        float gloss = 1.0 - perceptualRough;
        float nvc = clamp(nv, 0.0, 1.0);
        float graze = 1.0 - nvc;
        graze *= graze;
        float cone_cos = sqrt(clamp(1.0 - specAo, 0.0, 1.0)) * (1.0 - gloss * gloss) * (1.0 - graze * graze);
        vec2 cone = fsConeBRDF(nvc, gloss, cone_cos);
        vec3 FssEssCone = specularColor * cone.x + cone.y;
        // the multiple-scattering lobe loses as much as the single one does
        float kept = clamp((cone.x + cone.y) / max(brdf.x + brdf.y, 1e-4), 0.0, 1.0);
        vec3 cone_spec = radiance * FssEssCone + ms * kept;
        specularOut = fs_cone_spec_occ >= 1.0 ? cone_spec : mix(specularOut, cone_spec, fs_cone_spec_occ);
    }
    // </FS:Trish>
    // </FS:Trish>
}

// <FS:Trish> One visibility for both lobes, as before
void pbrIbl(vec3 diffuseColor, vec3 specularColor, vec3 radiance, vec3 irradiance, float ao, float nv,
            float perceptualRough, out vec3 diffuseOut, out vec3 specularOut)
{
    pbrIbl(diffuseColor, specularColor, radiance, irradiance, ao, ao, nv, perceptualRough, diffuseOut, specularOut);
}
// </FS:Trish>


// Encapsulate the various inputs used by the various functions in the shading equation
// We store values in this struct to simplify the integration of alternative implementations
// of the shading terms, outlined in the Readme.MD Appendix.
struct PBRInfo
{
    float NdotL;                  // cos angle between normal and light direction
    float NdotV;                  // cos angle between normal and view direction
    float NdotH;                  // cos angle between normal and half vector
    float LdotH;                  // cos angle between light direction and half vector
    float VdotH;                  // cos angle between view direction and half vector
    float perceptualRoughness;    // roughness value, as authored by the model creator (input to shader)
    float metalness;              // metallic value at the surface
    vec3 reflectance0;            // full reflectance color (normal incidence angle)
    vec3 reflectance90;           // reflectance color at grazing angle
    float alphaRoughness;         // roughness mapped to a more linear change in the roughness (proposed by [2])
    vec3 diffuseColor;            // color contribution from diffuse lighting
    vec3 specularColor;           // color contribution from specular lighting
};

// Basic Lambertian diffuse
// Implementation from Lambert's Photometria https://archive.org/details/lambertsphotome00lambgoog
// See also [1], Equation 1
vec3 diffuse(PBRInfo pbrInputs)
{
    return pbrInputs.diffuseColor / M_PI;
}

// <FS:Trish> FSRenderEONDiffuse: the Energy-preserving Oren-Nayar model of Portsmouth, Kutz and Hill 2025 ("EON:
// A practical energy-preserving rough diffuse BRDF", SIGGRAPH 2025 Physically Based Shading course; the OpenPBR
// diffuse). The single-scattering lobe is Fujii's Oren-Nayar, which brightens rough surfaces towards back-lit
// grazing light; the energy it loses to inter-reflection between the facets comes back as a multiple-scattering
// lobe built so a white surface reflects exactly all of it. r is the material's perceptual roughness.
//   s   = V.L - N.L N.V,  s/t = s / max(N.L, N.V) when s > 0, else s
//   A   = 1 / (1 + c1 r)
//   fss = albedo / pi  A (1 + r s/t)
//   E(mu) = (1 + r G(mu) / pi) A, G a quartic fit in 1 - mu;  Eavg = A (1 + c2 r)
//   rho_ms = albedo^2 Eavg / (1 - albedo (1 - Eavg))
//   fms = rho_ms / pi (1 - E(N.L)) (1 - E(N.V)) / (1 - Eavg)
const float FS_EON_C1 = 0.5 - 2.0 / (3.0 * M_PI);
const float FS_EON_C2 = 2.0 / 3.0 - 28.0 / (15.0 * M_PI);

// E_FON(mu, r): the directional albedo of the single-scattering lobe for a white surface
float fsEONAlbedoSS(float mu, float r)
{
    float m = 1.0 - mu;
    float g_over_pi = m * (0.0571085289 + m * (0.491881867 + m * (-0.332181442 + m * 0.0714429953)));
    return (1.0 + r * g_over_pi) / (1.0 + FS_EON_C1 * r);
}

// The multiple-scattering albedo of the facets, per channel
vec3 fsEONRhoMS(vec3 rho, float avg_ef)
{
    return rho * rho * avg_ef / max(vec3(1.0) - rho * (1.0 - avg_ef), vec3(1e-4));
}

vec3 fsEONDiffuse(vec3 rho, float r, float NdotL, float NdotV, float VdotL)
{
    float s = VdotL - NdotL * NdotV;
    float s_over_t = s > 0.0 ? s / max(max(NdotL, NdotV), 1e-4) : s;
    float af = 1.0 / (1.0 + FS_EON_C1 * r);
    vec3 f_ss = rho * (1.0 / M_PI) * (af * (1.0 + r * s_over_t));
    float avg_ef = af * (1.0 + FS_EON_C2 * r);
    float ef_o = fsEONAlbedoSS(NdotV, r);
    float ef_i = fsEONAlbedoSS(NdotL, r);
    vec3 f_ms = fsEONRhoMS(rho, avg_ef) * (1.0 / M_PI) *
                (max(1.0 - ef_o, 1e-7) * max(1.0 - ef_i, 1e-7) / max(1.0 - avg_ef, 1e-7));
    return max(f_ss, vec3(0.0)) + f_ms;
}

// For image-based light: the surface's directional albedo over the albedo Lambert would give (the facets'
// inter-reflection integrates to rho_ms (1 - E(N.V)), so the whole is rho E(N.V) + rho_ms (1 - E(N.V)))
vec3 fsEONAmbientScale(vec3 rho, float r, float NdotV)
{
    float af = 1.0 / (1.0 + FS_EON_C1 * r);
    float avg_ef = af * (1.0 + FS_EON_C2 * r);
    float ef_o = fsEONAlbedoSS(clamp(NdotV, 0.0, 1.0), r);
    vec3 ms_over_rho = rho * avg_ef / max(vec3(1.0) - rho * (1.0 - avg_ef), vec3(1e-4));
    return vec3(ef_o) + ms_over_rho * (1.0 - ef_o);
}
// </FS:Trish>

// <FS:Trish> FSRenderMultiscatterDiffuse: the multiple-scattering diffuse BRDF of Chan 2018 ("Material Advances in
// Call of Duty: WWII"), their hand fit of a simulated BRDF of Lambertian microfacets on the GGX distribution, in
// place of (1 - F) Lambert. Rough surfaces flatten and brighten towards grazing (a retroreflective bump), smooth
// ones darken at the silhouette from the energy their reflection takes (Burley's diffuse), so materials of
// different roughness read apart. Energy going to the specular is built into the fit, so no (1 - F) on top.
// g is their gloss, from GGX alpha by their parameterization alpha^2 = 2 / (1 + 2^(18 g)).
//   f0 = L.H + (1 - L.H)^5                                       (rough)
//   f1 = (1 - 0.75 (1 - N.L)^5) (1 - 0.75 (1 - N.V)^5)           (smooth)
//   fd = mix(f0, f1, clamp(2.2 g - 0.5, 0, 1))
//   fb = (34.5 g^2 - 59 g + 24.5) L.H 2^(-max(73.2 g - 21.2, 8.9) sqrt(N.H))
//   f  = albedo / pi (fd + fb)
// Returns the diffuse BRDF times what reaches the diffuse layer; (1 - F) Lambert when off, as before.
// <FS:Trish> FSRenderDiffuseAA: the Proxima BRDF of Jimenez and Petersen 2023 ("The Rendering of The Callisto
// Protocol"), their fit of a diffuse BRDF over the same GGX microsurface the specular uses, in place of Lambert.
// A surface whose normal map detail is lost to distance (FSRenderSpecularAA turns that loss into roughness, which
// this reads through alpha) keeps lighting as the detail did: flatter, darker head-on and brighter towards the
// terminator with the light behind the viewer. At alpha 0 it is Lambert.
//   f = albedo / pi (alpha (-0.55 + 0.19 / N.L) sqrt(1 - cos_k) + 1), cos_k = -V.L (V, L away from the surface)
// N.L is floored before the division, as the caller multiplies by it again.
// FSRenderEONDiffuse, when on, takes the place of the Proxima diffuse: both are a rough surface's answer to the
// same question, and EON's also returns the energy the facets lose.
vec3 fsDiffuseBase(PBRInfo pbrInputs, float VdotL)
{
    vec3 lambert = diffuse(pbrInputs);
    if (fs_eon_diffuse > 0.0)
    {
        vec3 eon = fsEONDiffuse(pbrInputs.diffuseColor, pbrInputs.perceptualRoughness,
                                pbrInputs.NdotL, pbrInputs.NdotV, VdotL);
        return mix(lambert, eon, min(fs_eon_diffuse, 1.0));
    }
    if (fs_diffuse_aa <= 0.0)
    {
        return lambert;
    }
    float k = pbrInputs.alphaRoughness * (-0.55 + 0.19 / max(pbrInputs.NdotL, 0.05)) * sqrt(max(1.0 + VdotL, 0.0));
    vec3 proxima = lambert * max(k + 1.0, 0.0);
    return mix(lambert, proxima, min(fs_diffuse_aa, 1.0));
}

// FSRenderSmoothTerminator: the smooth terminator of the same talk. Lambert's terminator (where N.L reaches 0) is
// harsher than many real materials show, and on low-polygon content it draws a hard line across the shape. Near
// it the light is eased in by a smoothstep over [0, length] of N.L; the mask leaves the retroreflection (light near
// the view) and the specular peak alone. Strength above 0 softens, below 0 lifts. 1 when off.
//   c2 = lerp(1, smoothstep(0, length, N.L), mask strength)
//   mask = (1 - (1 - th_d)^3) (1 - (1 - th_h)^3), th_d and th_h the L.H and N.H angles over 90 degrees
float fsSmoothTerminator(float NdotL, float LdotH, float NdotH)
{
    if (fs_smooth_terminator.x == 0.0)
    {
        return 1.0;
    }
    const float INV_HALF_PI = 0.636619772;
    float td = 1.0 - fsFastAcos(clamp(LdotH, 0.0, 1.0)) * INV_HALF_PI;
    float th = 1.0 - fsFastAcos(clamp(NdotH, 0.0, 1.0)) * INV_HALF_PI;
    float mask = (1.0 - td * td * td) * (1.0 - th * th * th);
    float s = smoothstep(0.0, max(fs_smooth_terminator.y, 0.01), NdotL);
    return mix(1.0, s, mask * clamp(fs_smooth_terminator.x, -1.0, 1.0));
}
// </FS:Trish>

vec3 fsDiffuseContrib(PBRInfo pbrInputs, vec3 F, float VdotL)
{
    if (fs_ms_diffuse <= 0.0)
    {
        //vec3 lambert = (1.0 - F) * diffuse(pbrInputs);
        return (1.0 - F) * fsDiffuseBase(pbrInputs, VdotL); // <FS:Trish/> FSRenderDiffuseAA
    }
    float a2 = max(pbrInputs.alphaRoughness * pbrInputs.alphaRoughness, 1e-6);
    float g = clamp(log2(max(2.0 / a2 - 1.0, 1.0)) / 18.0, 0.0, 1.0);

    float LdotH = pbrInputs.LdotH;
    float fl = 1.0 - LdotH;
    float fl2 = fl * fl;
    float f0 = LdotH + fl2 * fl2 * fl;

    float nl = 1.0 - pbrInputs.NdotL;
    float nv = 1.0 - pbrInputs.NdotV;
    float nl2 = nl * nl;
    float nv2 = nv * nv;
    float f1 = (1.0 - 0.75 * nl2 * nl2 * nl) * (1.0 - 0.75 * nv2 * nv2 * nv);

    float fd = mix(f0, f1, clamp(2.2 * g - 0.5, 0.0, 1.0));
    float fb = ((34.5 * g - 59.0) * g + 24.5) * LdotH * exp2(-max(73.2 * g - 21.2, 8.9) * sqrt(pbrInputs.NdotH));

    vec3 chan = pbrInputs.diffuseColor / M_PI * (fd + fb);
    // at full strength the base below would be mixed away entirely: not evaluated (with FSRenderDiffuseAA, Proxima)
    if (fs_ms_diffuse >= 1.0)
    {
        return chan;
    }
    vec3 lambert = (1.0 - F) * fsDiffuseBase(pbrInputs, VdotL);
    return mix(lambert, chan, fs_ms_diffuse);
}
// </FS:Trish>

// The following equation models the Fresnel reflectance term of the spec equation (aka F())
// Implementation of fresnel from [4], Equation 15
vec3 specularReflection(PBRInfo pbrInputs)
{
    // Schlick's fixed fifth power needs only three multiplies.
    float f = clamp(1.0 - pbrInputs.VdotH, 0.0, 1.0);
    float f2 = f * f;
    return pbrInputs.reflectance0 + (pbrInputs.reflectance90 - pbrInputs.reflectance0) * (f2 * f2 * f);
}

// Specular visibility (aka Vis), the geometric attenuation G with the microfacet BRDF's
// 1/(4 NdotL NdotV) denominator folded in. Height-correlated Smith, per Heitz 2014
// "Understanding the Masking-Shadowing Function in Microfacet-Based BRDFs"; this is the form
// glTF 2.0 Appendix B specifies.
//
// Correlating the two directions matters: a separable Smith treats masking and shadowing as
// independent events, which double-counts occlusion and over-darkens grazing angles on rough
// surfaces. Folding the denominator in also removes a division by a NdotL*NdotV product that
// approaches zero at exactly those angles.
float visibilityOcclusion(PBRInfo pbrInputs)
{
    float NdotL = pbrInputs.NdotL;
    float NdotV = pbrInputs.NdotV;
    float a2 = pbrInputs.alphaRoughness * pbrInputs.alphaRoughness;

    float lambdaV = NdotL * sqrt(NdotV * NdotV * (1.0 - a2) + a2);
    float lambdaL = NdotV * sqrt(NdotL * NdotL * (1.0 - a2) + a2);

    float v = lambdaV + lambdaL;
    return v > 0.0 ? 0.5 / v : 0.0;
}

// The following equation(s) model the distribution of microfacet normals across the area being drawn (aka D())
// Implementation from "Average Irregularity Representation of a Roughened Surface for Ray Reflection" by T. S. Trowbridge, and K. P. Reitz
// Follows the distribution function recommended in the SIGGRAPH 2013 course notes from EPIC Games [1], Equation 3.
float microfacetDistribution(PBRInfo pbrInputs)
{
    float roughnessSq = pbrInputs.alphaRoughness * pbrInputs.alphaRoughness;
    float f = (pbrInputs.NdotH * roughnessSq - pbrInputs.NdotH) * pbrInputs.NdotH + 1.0;
    return roughnessSq / (M_PI * f * f);
}

// <FS:Trish> ms_comp: the pixel's multiple-scattering factor (fsPbrMultiscatterComp below), which is
// the same for every light of a pixel; the light loops take it once instead of a LUT fetch per light
//void pbrPunctual(vec3 diffuseColor, vec3 specularColor,
//                    float perceptualRoughness,
//                    float metallic,
//                    vec3 n, // normal
//                    vec3 v, // surface point to camera
//                    vec3 l,
//                    out float nl,
//                    out vec3 diff,
//                    out vec3 spec) //surface point to light
void pbrPunctual(vec3 diffuseColor, vec3 specularColor,
                    float perceptualRoughness,
                    float metallic,
                    vec3 n, // normal
                    vec3 v, // surface point to camera
                    vec3 l,
                    out float nl,
                    out vec3 diff,
                    out vec3 spec, //surface point to light
                    vec3 ms_comp)
// </FS:Trish>
{
    // make sure specular highlights from punctual lights don't fall off of polished surfaces
    perceptualRoughness = max(perceptualRoughness, MIN_PBR_ROUGHNESS);

    float alphaRoughness = perceptualRoughness * perceptualRoughness;

    // Grazing reflectance is 1 for every material, per glTF 2.0 Appendix B: at 90 degrees a
    // smooth surface reflects all of it regardless of what F0 says about normal incidence.
    // Deriving f90 from F0 instead only diverges where F0 is below 4%, which for a
    // metallic-roughness material means a metal with a near-black base colour -- and dimming
    // its rim is the opposite of what the physics gives.
    vec3 specularEnvironmentR0 = specularColor.rgb;
    vec3 specularEnvironmentR90 = vec3(1.0);

    vec3 h = normalize(l+v);                        // Half vector between both l and v

    // Zero, not an epsilon: a surface turned away from the light receives nothing. The floor
    // this replaces existed to keep NdotL out of a denominator, and visibilityOcclusion no
    // longer has one -- with NdotL at zero its own denominator is carried by the NdotV term,
    // which the guard there covers.
    float NdotL = clamp(dot(n, l), 0.0, 1.0);
    float NdotV = clamp(abs(dot(n, v)), 0.001, 1.0);
    float NdotH = clamp(dot(n, h), 0.0, 1.0);
    float LdotH = clamp(dot(l, h), 0.0, 1.0);
    float VdotH = clamp(dot(v, h), 0.0, 1.0);

    PBRInfo pbrInputs = PBRInfo(
        NdotL,
        NdotV,
        NdotH,
        LdotH,
        VdotH,
        perceptualRoughness,
        metallic,
        specularEnvironmentR0,
        specularEnvironmentR90,
        alphaRoughness,
        diffuseColor,
        specularColor
    );

    // Calculate the shading terms for the microfacet specular shading model
    vec3 F = specularReflection(pbrInputs);
    float Vis = visibilityOcclusion(pbrInputs);
    float D = microfacetDistribution(pbrInputs);

    // Calculation of analytical lighting contribution
    // <FS:Trish> FSRenderMultiscatterDiffuse and FSRenderDiffuseAA, (1 - F) Lambert when off
    //vec3 diffuseContrib = (1.0 - F) * diffuse(pbrInputs);
    vec3 diffuseContrib = fsDiffuseContrib(pbrInputs, F, dot(v, l));
    // </FS:Trish>
    vec3 specContrib = F * Vis * D;
    // <FS:Trish> FSRenderSmoothTerminator: on both lobes, as the talk applies it
    float fs_terminator = fsSmoothTerminator(NdotL, LdotH, NdotH);
    diffuseContrib *= fs_terminator;
    specContrib *= fs_terminator;
    // </FS:Trish>

    nl = NdotL;

    diff = diffuseContrib;
    spec = specContrib;
    // <FS:Trish> FSRenderMultiscatter: Turquin 2019 for the punctual lobe, F0 (1 / Ess - 1) more,
    // see fsMultiscatterIbl. Per light, as each light pass sums its own; the factor is the same for
    // every light of a pixel, so this equals applying it once to the summed specular. Not while a
    // probe is captured, as for the probes.
#ifdef FS_MULTISCATTER
    // The factor is a parameter now (fsPbrMultiscatterComp): the loops compute it once per pixel
    // and pass it in. An earlier version cached it in global variables written from inside the
    // light loops; an AMD driver hung with this option on, and mutable globals in loops are the
    // one unusual construct it added, so the shader stays stateless: a value in, no globals
    spec *= ms_comp;
#endif
    // </FS:Trish>
}

// <FS:Trish> The multiple-scattering factor of a pixel for pbrPunctual (FSRenderMultiscatter): what
// the per call form computed inside, from the same floored roughness and clamped N.V, so a light
// loop evaluates the LUT once per pixel rather than once per light. 1 when the option is off and
// while a probe is captured (cube_snapshot), as before.
vec3 fsPbrMultiscatterComp(vec3 specularColor, float perceptualRoughness, vec3 n, vec3 v)
{
#ifdef FS_MULTISCATTER
    if (cube_snapshot == 0)
    {
        return pbrEnergyCompensation(specularColor, max(perceptualRoughness, MIN_PBR_ROUGHNESS), clamp(abs(dot(n, v)), 0.001, 1.0));
    }
#endif
    return vec3(1.0);
}

// As before: one light, the factor computed in the call
void pbrPunctual(vec3 diffuseColor, vec3 specularColor,
                    float perceptualRoughness,
                    float metallic,
                    vec3 n, // normal
                    vec3 v, // surface point to camera
                    vec3 l, // surface point to light
                    out float nl,
                    out vec3 diff,
                    out vec3 spec)
{
    pbrPunctual(diffuseColor, specularColor, perceptualRoughness, metallic, n, v, l, nl, diff, spec,
                fsPbrMultiscatterComp(specularColor, perceptualRoughness, n, v));
}

// Physically based local lights (FSRenderPhysicalLights): sphere-light highlights, Karis 2013
// ("Real Shading in Unreal Engine 4", the representative point method). A point light has no size,
// so on a polished surface its highlight is a pinpoint far brighter than any real bulb gives, and
// it sparkles from pixel to pixel. A real lamp has a size: its reflection is a small bright disc.
// The light data carries no source size, so it is taken from the light's radius: 5% of it, kept
// between 2 cm and 25 cm (a candle to a large fitting).
#ifdef FS_PHYSICAL_LIGHTS
// The representative point: the point of the sphere closest to the mirror ray, which is where the
// highlight peaks. Its direction stands in for the light's in the specular term. The lobe is
// widened by the angle the sphere subtends and its peak scaled by (alpha / alpha')^2, so the larger
// highlight carries no more energy than the point light's did.
//   lv: surface to light centre, not normalised (its length is the distance)
//   l_spec: direction to use for the specular; rough_spec: the widened perceptual roughness;
//   spec_norm: the factor for the specular
void fsSphereLight(vec3 n, vec3 v, vec3 lv, float light_radius, float perceptualRoughness,
                   out vec3 l_spec, out float rough_spec, out float spec_norm)
{
    float src_radius = clamp(0.05 * light_radius, 0.02, 0.25);
    float dist = max(length(lv), 1e-4);

    vec3 r = reflect(-v, n);
    vec3 center_to_ray = dot(lv, r) * r - lv;
    vec3 closest = lv + center_to_ray * clamp(src_radius / max(length(center_to_ray), 1e-6), 0.0, 1.0);
    l_spec = normalize(closest);

    // The same floor pbrPunctual applies, so a mirror still gets a lobe to widen
    float alpha = max(perceptualRoughness, MIN_PBR_ROUGHNESS);
    alpha *= alpha;
    float alpha_w = clamp(alpha + src_radius / (2.0 * dist), 0.0, 1.0);
    float keep = alpha / alpha_w;
    spec_norm = keep * keep;
    rough_spec = sqrt(alpha_w);
}

// pbrPunctual for a sphere light, in one evaluation: the diffuse from the true light direction
// with the surface's roughness, the specular from the representative point with the widened
// roughness. The outputs keep pbrPunctual's form -- the callers multiply both by nl -- so spec is
// returned already scaled by its own N.L over the diffuse one, and by spec_norm. That keeps every
// light site a drop-in swap of the call, the skin and shadow code after it untouched. The ratio's
// denominator is floored: where the true N.L is near zero the product nl * spec stays bounded by
// the specular's own value.
void fsPbrPunctualSphere(vec3 diffuseColor, vec3 specularColor,
                    float perceptualRoughness,
                    float metallic,
                    vec3 n, // normal
                    vec3 v, // surface point to camera
                    vec3 lv, // surface point to light centre, NOT normalised
                    float light_radius,
                    out float nl,
                    out vec3 diff,
                    out vec3 spec,
                    vec3 ms_comp)
{
    vec3 l_spec;
    float rough_spec;
    float spec_norm;
    fsSphereLight(n, v, lv, light_radius, perceptualRoughness, l_spec, rough_spec, spec_norm);

    perceptualRoughness = max(perceptualRoughness, MIN_PBR_ROUGHNESS);
    vec3 l = lv / max(length(lv), 1e-8);
    float NdotV = clamp(abs(dot(n, v)), 0.001, 1.0);

    // Diffuse: as pbrPunctual
    vec3 h = normalize(l + v);
    float NdotL = clamp(dot(n, l), 0.0, 1.0);
    float NdotH = clamp(dot(n, h), 0.0, 1.0);
    float LdotH = clamp(dot(l, h), 0.0, 1.0);
    float VdotH = clamp(dot(v, h), 0.0, 1.0);
    PBRInfo pd = PBRInfo(NdotL, NdotV, NdotH, LdotH, VdotH, perceptualRoughness, metallic,
                         specularColor.rgb, vec3(1.0), perceptualRoughness * perceptualRoughness,
                         diffuseColor, specularColor);
    vec3 Fd = specularReflection(pd);
    diff = fsDiffuseContrib(pd, Fd, dot(v, l)) * fsSmoothTerminator(NdotL, LdotH, NdotH);

    // Specular: the representative direction and the widened roughness
    vec3 hs = normalize(l_spec + v);
    float NdotLs = clamp(dot(n, l_spec), 0.0, 1.0);
    float NdotHs = clamp(dot(n, hs), 0.0, 1.0);
    float LdotHs = clamp(dot(l_spec, hs), 0.0, 1.0);
    float VdotHs = clamp(dot(v, hs), 0.0, 1.0);
    PBRInfo ps = PBRInfo(NdotLs, NdotV, NdotHs, LdotHs, VdotHs, rough_spec, metallic,
                         specularColor.rgb, vec3(1.0), rough_spec * rough_spec,
                         diffuseColor, specularColor);
    spec = specularReflection(ps) * visibilityOcclusion(ps) * microfacetDistribution(ps) *
           fsSmoothTerminator(NdotLs, LdotHs, NdotHs);
#ifdef FS_MULTISCATTER
    spec *= ms_comp;
#endif
    spec *= spec_norm * (NdotLs / max(NdotL, 1e-4));

    nl = NdotL;
}

void fsPbrPunctualSphere(vec3 diffuseColor, vec3 specularColor, float perceptualRoughness, float metallic,
                    vec3 n, vec3 v, vec3 lv, float light_radius, out float nl, out vec3 diff, out vec3 spec)
{
    fsPbrPunctualSphere(diffuseColor, specularColor, perceptualRoughness, metallic, n, v, lv, light_radius, nl, diff, spec,
                        fsPbrMultiscatterComp(specularColor, perceptualRoughness, n, v));
}
#endif

// pbrCalcPointLightOrSpotLight with the pixel's multiple-scattering factor passed in (see
// pbrPunctual): the forward passes evaluate up to seven light slots per fragment
vec3 pbrCalcPointLightOrSpotLight(vec3 diffuseColor, vec3 specularColor,
                    float perceptualRoughness,
                    float metallic,
                    vec3 n, // normal
                    vec3 p, // pixel position
                    vec3 v, // view vector (negative normalized pixel position)
                    vec3 lp, // light position
                    vec3 ld, // light direction (for spotlights)
                    vec3 lightColor,
                    float lightSize, float falloff, float is_pointlight, float ambiance,
                    vec3 ms_comp)
{
    vec3 color = vec3(0,0,0);

    vec3 lv = lp.xyz - p;

    float lightDist = length(lv);

    float dist = lightDist / lightSize;
    if (dist <= 1.0 && dot(n, lv) > 0.0)
    {
        lv /= max(lightDist, 1e-8);

        float dist_atten = calcLegacyDistanceAttenuation(dist, falloff);

        float spot = max(dot(-ld, lv), is_pointlight);
        float spot_atten = spot*spot;

        vec3 intensity = spot_atten * dist_atten * lightColor * PUNCTUAL_LIGHT_SCALE;

        float nl = 0;
        vec3 diffPunc = vec3(0);
        vec3 specPunc = vec3(0);

#ifdef FS_PHYSICAL_LIGHTS
        // A sphere light's highlight (FSRenderPhysicalLights), see fsPbrPunctualSphere
        fsPbrPunctualSphere(diffuseColor, specularColor, perceptualRoughness, metallic, n.xyz, v, lp.xyz - p, lightSize, nl, diffPunc, specPunc, ms_comp);
#else
        pbrPunctual(diffuseColor, specularColor, perceptualRoughness, metallic, n.xyz, v, lv, nl, diffPunc, specPunc, ms_comp);
#endif
        color = intensity * clampRadiance(nl * (diffPunc + specPunc));
    }
    float final_scale = 1.0;
    if (classic_mode > 0)
        final_scale = 0.9;
    return color * final_scale;
}
// </FS:Trish>

vec3 pbrCalcPointLightOrSpotLight(vec3 diffuseColor, vec3 specularColor,
                    float perceptualRoughness,
                    float metallic,
                    vec3 n, // normal
                    vec3 p, // pixel position
                    vec3 v, // view vector (negative normalized pixel position)
                    vec3 lp, // light position
                    vec3 ld, // light direction (for spotlights)
                    vec3 lightColor,
                    float lightSize, float falloff, float is_pointlight, float ambiance)
{
    vec3 color = vec3(0,0,0);

    vec3 lv = lp.xyz - p;

    float lightDist = length(lv);

    float dist = lightDist / lightSize;
    // Back-facing: pbrPunctual's NdotL is zero, so the light contributes exactly nothing.
    // Forward passes evaluate every light slot per fragment, so skip the BRDF entirely.
    if (dist <= 1.0 && dot(n, lv) > 0.0)
    {
        lv /= max(lightDist, 1e-8);

        float dist_atten = calcLegacyDistanceAttenuation(dist, falloff);

        // spotlight coefficient.
        float spot = max(dot(-ld, lv), is_pointlight);
        // spot*spot => GL_SPOT_EXPONENT=2
        float spot_atten = spot*spot;

        vec3 intensity = spot_atten * dist_atten * lightColor * PUNCTUAL_LIGHT_SCALE;

        float nl = 0;
        vec3 diffPunc = vec3(0);
        vec3 specPunc = vec3(0);

        // <FS:Trish> A sphere light's highlight (FSRenderPhysicalLights), see fsPbrPunctualSphere
#ifdef FS_PHYSICAL_LIGHTS
        fsPbrPunctualSphere(diffuseColor, specularColor, perceptualRoughness, metallic, n.xyz, v, lp.xyz - p, lightSize, nl, diffPunc, specPunc);
#else
        // </FS:Trish>
        pbrPunctual(diffuseColor, specularColor, perceptualRoughness, metallic, n.xyz, v, lv, nl, diffPunc, specPunc);
        // <FS:Trish>
#endif
        // </FS:Trish>
        color = intensity * clampRadiance(nl * (diffPunc + specPunc));
    }
    float final_scale = 1.0;
    if (classic_mode > 0)
        final_scale = 0.9;
    return color * final_scale;
}

// The legacy (Blinn-Phong) twin of pbrCalcPointLightOrSpotLight: one punctual light against a
// legacy surface, in the form the forward passes need to light alpha in place. Two entry points
// over one model -- a diffuse-only one for the surfaces that carry no specular data, and the
// full one.
//
// Term for term the deferred model -- see the legacy branch of class3/deferred/pointLightF.glsl.
// The forward passes each carried a copy of it, and both copies had drifted: they recovered the
// light's radius by inverting the linear attenuation, ran an inlined distance falloff, fed the
// geometry term and its own denominator the attenuated angular value rather than NdotL, took the
// dot products without the epsilon floors those denominators need, and capped the lit factor at
// 1 where the deferred path lets it reach 2. A blended surface was lit differently from the
// opaque one behind it, and most differently where a local light was closest.
//
// lightSize and falloff are the deferred pair (light_deferred_attenuation), which LLRender fills
// from the same mSize/mFalloff the deferred pass reads. The reconstruction they replace was
// algebraically exact, so the distance term is unchanged by routing through it.
//
// The spot cone is the one term with no deferred counterpart: deferred spot lights are their own
// pass with a projector texture that a forward pass cannot reach. Applied to the result, the way
// pbrCalcPointLightOrSpotLight applies it, rather than folded into the angular term -- there it
// would also land in the specular geometry term and its denominator, and partly cancel itself.
//
// glare is the forward paths' glow accumulator. It drives an alpha channel rather than a colour,
// so it keeps the [0,1] scale it has always been on while the colour takes the deferred path's
// radiance bound.

// The geometry and attenuations both entry points work from, so the model lives in one place
// while only one of them takes the specular LUT. A sampler passed to a shader that never reads
// it still costs that program a texture channel and renumbers the ones after it, and whether it
// did would come down to the driver folding away a branch on a constant argument -- which makes
// the channel layout, and anything downstream that reads a unit by number, driver-dependent.
struct LegacyPunctualInfo
{
    float nh;
    float nl;
    float nv;
    float vh;
    float dist_atten;
    float spot_atten;
};

bool calcLegacyPunctual(vec3 n, vec3 p, vec3 v, vec3 lp, vec3 ld,
                    float lightSize, float falloff, float is_pointlight,
                    out LegacyPunctualInfo lt)
{
    lt = LegacyPunctualInfo(0.0, 0.0, 0.0, 0.0, 0.0, 0.0);

    vec3 lv = lp - p;
    float dist = length(lv) / lightSize;

    // The facing test is against the raw dot product, before calcHalfVectors floors it. That
    // floor exists so the Blinn-Phong terms can divide by it, which would leave a test made
    // after the call constant and let back faces through the whole light.
    if (dist > 1.0 || dot(n, lv) <= 0.0)
    {
        return false;
    }

    vec3 h, l;
    float lightDist;
    calcHalfVectors(lv, n, v, h, l, lt.nh, lt.nl, lt.nv, lt.vh, lightDist);

    lt.dist_atten = calcLegacyDistanceAttenuation(dist, falloff);

    // spot*spot => GL_SPOT_EXPONENT=2
    float spot = max(dot(-ld, l), is_pointlight);
    lt.spot_atten = spot * spot;

    return true;
}

// The cone weight over both lobes once they are summed, then the deferred path's bound.
vec3 finishLegacyPunctual(vec3 col, float spot_atten)
{
    float final_scale = 1.0;
    if (classic_mode > 0)
        final_scale = 0.9;

    return max(clampRadiance(col * spot_atten) * final_scale, vec3(0));
}

// Diffuse only, for the legacy surfaces that carry no specular data at all.
vec3 calcLegacyPointLightDiffuse(vec3 diffuse,
                    vec3 n,  // normal
                    vec3 p,  // pixel position
                    vec3 v,  // view vector (negative normalized pixel position)
                    vec3 lp, // light position
                    vec3 ld, // light direction (for spotlights)
                    vec3 lightColor,
                    float lightSize, float falloff, float is_pointlight)
{
    LegacyPunctualInfo lt;
    if (!calcLegacyPunctual(n, p, v, lp, ld, lightSize, falloff, is_pointlight, lt))
    {
        return vec3(0);
    }

    return finishLegacyPunctual(lightColor * (lt.nl * lt.dist_atten) * diffuse, lt.spot_atten);
}

vec3 calcLegacyPointLightOrSpotLight(vec3 diffuse, vec4 spec,
                    vec3 n,  // normal
                    vec3 p,  // pixel position
                    vec3 v,  // view vector (negative normalized pixel position)
                    vec3 lp, // light position
                    vec3 ld, // light direction (for spotlights)
                    vec3 lightColor,
                    float lightSize, float falloff, float is_pointlight,
                    inout float glare)
{
    LegacyPunctualInfo lt;
    if (!calcLegacyPunctual(n, p, v, lp, ld, lightSize, falloff, is_pointlight, lt))
    {
        return vec3(0);
    }

    vec3 col = lightColor * (lt.nl * lt.dist_atten) * diffuse;

    if (spec.a > 0.0)
    {
        float lit = min(lt.nl * 6.0, 1.0) * lt.dist_atten;

        float f = 1.0 - lt.vh;
        float f2 = f * f;
        float fres = (f2 * f2 * f) * 0.4 + 0.5;
        float gtdenom = 2.0 * lt.nh;
        float gt = max(0.0, min(gtdenom * lt.nv / lt.vh, gtdenom * lt.nl / lt.vh));

        float scol = fres * blinnPhongLobe(lt.nh, spec.a) * gt / (lt.nh * lt.nl);
        vec3 speccol = lit * scol * lightColor * spec.rgb;

        col += speccol;

        vec3 glareSrc = clamp(speccol * lt.spot_atten, vec3(0), vec3(1));
        float cur_glare = max(max(glareSrc.r, glareSrc.g), glareSrc.b);
        glare = max(glare, glareSrc.r);
        glare += cur_glare;
    }

    return finishLegacyPunctual(col, lt.spot_atten);
}

// Split a glTF metallic-roughness base colour into the two lobes' albedos.
//
// c_diff = lerp(baseColor, black, metallic), per glTF 2.0 Appendix B. Only the metallic
// factor takes from the diffuse lobe here. The dielectric share the specular lobe reflects is
// not a constant 4%: it depends on the view angle, and both consumers already account for it
// where the angle is known -- pbrPunctual weights the diffuse term by (1 - F), and pbrIbl
// derives k_D from the surface's directional albedo. Scaling by (1 - f0) as well would charge
// dielectrics for that reflection twice and leave every one of them ~4% dark.
void calcDiffuseSpecular(vec3 baseColor, float metallic, inout vec3 diffuseColor, inout vec3 specularColor)
{
    vec3 f0 = vec3(0.04);
    diffuseColor = baseColor * (vec3(1.0) - f0);
    diffuseColor *= 1.0 - metallic;
    specularColor = mix(f0, baseColor, metallic);
}

// <FS:Trish> FSRenderSunDiscSpecular: the sun's specular lobe from its disc rather than its centre
// (Karis 2013, "Real Shading in Unreal Engine 4", the representative point of a sphere light).
//
// sunDiscRoughness above widens the lobe instead, which gives a smooth surface a soft blob with a
// long tail rather than the sun's own sharp edged disc. Here the lobe is lit from the point of
// the disc closest to the mirror direction: wherever the mirror direction falls inside the disc
// the highlight is at its peak, so a polished floor shows a disc of the sun's size with a crisp
// edge. The peak is scaled by (alpha / alpha')^2, alpha' = alpha + half the disc's angular radius,
// the width the disc adds in half vector space, so the highlight carries the energy of the sun
// and no more: no blown out pixel for TAA to smear into a flickering blob. Diffuse and N.L stay
// those of the sun's centre. 1 when on (LLViewerShaderMgr::uploadValueUniforms), 0 leaves
// pbrBaseLight exactly as it was.
uniform float fs_sun_disc_spec;

void fsSunDiscPunctual(vec3 diffuseColor, vec3 specularColor, float perceptualRoughness, float metallic,
                       vec3 n, vec3 v, vec3 l, out float nl, out vec3 diff, out vec3 spec)
{
    // The real sun, 0.27 degrees in radius, as sunDiscRoughness
    const float SIN_R = 0.00465;
    const float COS_R = 0.9999892;

    vec3 unused_spec;
    pbrPunctual(diffuseColor, specularColor, sunDiscRoughness(perceptualRoughness), metallic, n, v, l, nl, diff, unused_spec);

    vec3 r = reflect(-v, n);
    float lr = dot(l, r);
    vec3 off = r - lr * l;
    float off_len = length(off);
    vec3 ld = (lr < COS_R && off_len > 1e-6) ? normalize(COS_R * l + off * (SIN_R / off_len)) : r;

    float unused_nl;
    vec3 unused_diff;
    pbrPunctual(diffuseColor, specularColor, perceptualRoughness, metallic, n, v, ld, unused_nl, unused_diff, spec);

    float alpha = max(perceptualRoughness, MIN_PBR_ROUGHNESS);
    alpha *= alpha;
    float keep = alpha / (alpha + 0.5 * SIN_R);
    spec *= keep * keep;
}
// </FS:Trish>

// micro: normal-map micro-shadow factor for the sun (fsMicroShadow), kept apart from scol
// because the classic branch spends scol twice and the micro-shadow must apply once.
// <FS:Trish> specAo: the reflection's own visibility (see pbrIbl)
//vec3 pbrBaseLight(vec3 diffuseColor, vec3 specularColor, float metallic, vec3 v, vec3 norm, float perceptualRoughness, vec3 light_dir, vec3 sunlit, float scol, vec3 radiance, vec3 irradiance, vec3 colorEmissive, float ao, vec3 additive, vec3 atten, float micro)
vec3 pbrBaseLight(vec3 diffuseColor, vec3 specularColor, float metallic, vec3 v, vec3 norm, float perceptualRoughness, vec3 light_dir, vec3 sunlit, float scol, vec3 radiance, vec3 irradiance, vec3 colorEmissive, float ao, vec3 additive, vec3 atten, float micro, float specAo)
// </FS:Trish>
{
    perceptualRoughness = max(perceptualRoughness, MIN_PBR_ROUGHNESS);
    vec3 color = vec3(0);

    float NdotV = clamp(abs(dot(norm, v)), 0.001, 1.0);
    vec3 iblDiff = vec3(0);
    vec3 iblSpec = vec3(0);
    // <FS:Trish> The reflection's own visibility
    //pbrIbl(diffuseColor, specularColor, radiance, irradiance, ao, NdotV, perceptualRoughness, iblDiff, iblSpec);
    pbrIbl(diffuseColor, specularColor, radiance, irradiance, ao, specAo, NdotV, perceptualRoughness, iblDiff, iblSpec);
    // </FS:Trish>

    color += iblDiff;

    // For classic mode, we use a special version of pbrPunctual that basically gives us a deconstructed form of the lighting.
    float nl = 0;
    vec3 diffPunc = vec3(0);
    vec3 specPunc = vec3(0);
    // The sun is a disc, not a delta light. Widening its lobe by the disc's own angular size
    // is what gives a polished surface a sun highlight with a real edge, and is why
    // MIN_PBR_ROUGHNESS no longer has to invent one for every light at once.
    // <FS:Trish> FSRenderSunDiscSpecular
    //pbrPunctual(diffuseColor, specularColor, sunDiscRoughness(perceptualRoughness), metallic, norm, v, normalize(light_dir), nl, diffPunc, specPunc);
    if (fs_sun_disc_spec > 0.0)
    {
        fsSunDiscPunctual(diffuseColor, specularColor, perceptualRoughness, metallic, norm, v, normalize(light_dir), nl, diffPunc, specPunc);
    }
    else
    {
        pbrPunctual(diffuseColor, specularColor, sunDiscRoughness(perceptualRoughness), metallic, norm, v, normalize(light_dir), nl, diffPunc, specPunc);
    }
    // </FS:Trish>

    // Depending on the sky, we combine these differently.
    if (classic_mode > 0)
    {
        irradiance.rgb = srgb_to_linear(irradiance * 0.9); // BINGO

        // Reconstruct the diffuse lighting that we do for blinn-phong materials here.
        // A special note about why we do some really janky stuff for classic mode.
        // Since adding classic mode, we've moved the lambertian diffuse multiply out from pbrPunctual and instead handle it in the different light type calcs.
        // This will never be 100% correct, but at the very least we can make it look mostly correct with legacy skies and classic mode.

        float da = pow(nl, 1.2);

        vec3 sun_contrib = vec3(min(da, scol));

        // Multiply by PI to account for lambertian diffuse colors.  Otherwise things will be too dark when lit by the sun on legacy skies.
        sun_contrib = srgb_to_linear(linear_to_srgb(sun_contrib) * sunlit * 0.7) * M_PI;

        // Manually recombine everything here.  We have to separate the shading to ensure that lighting is able to more closely match blinn-phong.
        //
        // Occlusion has to be applied by hand on this path: it discards iblDiff and rebuilds the
        // ambient term from raw irradiance, so it sees neither the material's occlusion nor the
        // caller's screen-space one. It used to receive the latter anyway, because the caller
        // multiplied it into irradiance before handing it over -- moving that out is what makes
        // this explicit rather than accidental, and it picks up the material occlusion that this
        // branch has never applied.
        vec3 finalAmbient = irradiance.rgb * diffuseColor.rgb * gtaoMultiBounce(ao, diffuseColor); // BINGO
        vec3 finalSun = clampRadiance(sun_contrib * ((diffPunc.rgb + specPunc.rgb) * scol)) * micro; // QUESTIONABLE BINGO?
        color.rgb = srgb_to_linear(linear_to_srgb(finalAmbient) + (linear_to_srgb(finalSun) * 1.1));
        //color.rgb = sun_contrib * diffuseColor.rgb;
    }
    else
    {
        color += clampRadiance(nl * (diffPunc + specPunc)) * sunlit * PUNCTUAL_LIGHT_SCALE * (scol * micro);
    }

    color.rgb += iblSpec.rgb;

    color += colorEmissive;

    return color;
}

// <FS:Trish> One visibility for both lobes, as before
vec3 pbrBaseLight(vec3 diffuseColor, vec3 specularColor, float metallic, vec3 v, vec3 norm, float perceptualRoughness, vec3 light_dir, vec3 sunlit, float scol, vec3 radiance, vec3 irradiance, vec3 colorEmissive, float ao, vec3 additive, vec3 atten, float micro)
{
    return pbrBaseLight(diffuseColor, specularColor, metallic, v, norm, perceptualRoughness, light_dir, sunlit, scol, radiance, irradiance, colorEmissive, ao, additive, atten, micro, ao);
}
// </FS:Trish>

// Without micro-shadows: the forward PBR passes
vec3 pbrBaseLight(vec3 diffuseColor, vec3 specularColor, float metallic, vec3 v, vec3 norm, float perceptualRoughness, vec3 light_dir, vec3 sunlit, float scol, vec3 radiance, vec3 irradiance, vec3 colorEmissive, float ao, vec3 additive, vec3 atten)
{
    return pbrBaseLight(diffuseColor, specularColor, metallic, v, norm, perceptualRoughness, light_dir, sunlit, scol, radiance, irradiance, colorEmissive, ao, additive, atten, 1.0);
}

uniform vec4 waterPlane;
uniform float waterSign;

// discard if given position in eye space is on the wrong side of the waterPlane according to waterSign
void waterClip(vec3 pos)
{
    // TODO: make this less branchy
    if (waterSign > 0)
    {
        if ((dot(pos.xyz, waterPlane.xyz) + waterPlane.w) < 0.0)
        {
            discard;
        }
    }
    else
    {
        if ((dot(pos.xyz, waterPlane.xyz) + waterPlane.w) > 0.0)
        {
            discard;
        }
    }

}
