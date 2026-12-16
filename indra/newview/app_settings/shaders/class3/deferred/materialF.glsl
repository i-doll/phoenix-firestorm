/**
* @file materialF.glsl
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

/*[EXTRA_CODE_HERE]*/

#ifdef FS_GDD_MATERIAL
#extension GL_ARB_bindless_texture : require
#endif

//class1/deferred/materialF.glsl

// This shader is used for both writing opaque/masked content to the gbuffer and writing blended content to the framebuffer during the alpha pass.

#define DIFFUSE_ALPHA_MODE_NONE     0
#define DIFFUSE_ALPHA_MODE_BLEND    1
#define DIFFUSE_ALPHA_MODE_MASK     2
#define DIFFUSE_ALPHA_MODE_EMISSIVE 3

#ifdef FS_GDD_MATERIAL
// FSPerfGPUDrivenMaterials (class1 materialV.glsl): the batch's material arrives as flat inputs holding what
// the stock path puts in these uniforms, its textures as bindless handles. The G-buffer modes, and with
// FSPerfGPUDrivenAlpha (fsgpudrivenalpha.cpp) the blend mode of the alpha pass, which reads no minimum_alpha.
flat in vec4 fs_gdd_specular_color;
flat in vec3 fs_gdd_params;
flat in uvec4 fs_gdd_tex01;
flat in uvec2 fs_gdd_tex2;
#define env_intensity fs_gdd_params.x
#define minimum_alpha fs_gdd_params.y
#define emissive_brightness fs_gdd_params.z
#define specular_color fs_gdd_specular_color
#define diffuseMap sampler2D(fs_gdd_tex01.xy)
#define bumpMap sampler2D(fs_gdd_tex01.zw)
#define specularMap sampler2D(fs_gdd_tex2)
#else
uniform float emissive_brightness;  // fullbright flag, 1.0 == fullbright, 0.0 otherwise
#endif
uniform int sun_up_factor;
uniform int classic_mode;

vec4 applySkyAndWaterFog(vec3 pos, vec3 additive, vec3 atten, vec4 color);
vec4 fsApplySkyAndWaterFog(vec3 pos, vec3 additive, vec3 atten, vec4 color); // <FS:Trish/> FSRenderAerialPerspectiveLUT (waterFogF.glsl)
// <FS:Trish> Weather: the haze of rain, snow, fog and dust on this surface at its own distance (fsWeatherHazeF.glsl,
// attached with waterFogF.glsl while the weather is loaded); the full screen haze pass before the alpha hazes only
// what is behind it
#ifdef FS_WEATHER
bool fsWeatherHazeAbove(vec3 pos);
void fsWeatherHazeLight(vec3 ray, out vec3 light_dir, out vec3 sunlit, out vec3 amblit);
void fsWeatherHazeLightFrom(vec3 ray, vec3 sky_sunlit, vec3 amb_srgb, out vec3 light_dir, out vec3 sunlit, out vec3 amblit);
void fsCalcAtmosphericVarsLinear(vec3 inPositionEye, vec3 norm, vec3 light_dir, out vec3 sunlit, out vec3 amblit,
                                 out vec3 additive, out vec3 atten, out vec3 amb_srgb); // atmosphericsFuncs.glsl
vec3 fsWeatherHazeOver(vec3 color, vec3 pos, vec3 light_dir, vec3 sunlit, vec3 amblit);
vec3 fsSampleProbeAmbientCheap(vec3 pos, vec3 norm, vec3 amblit); // reflectionProbeF.glsl
#endif
// </FS:Trish>
vec3 scaleSoftClipFragLinear(vec3 l);
// <FS:Trish> The out parameters named in the definition's order (atmosphericsFuncs.glsl): the calls
// pass them by position, and the swapped names would mislead the next caller
//void calcAtmosphericVarsLinear(vec3 inPositionEye, vec3 norm, vec3 light_dir, out vec3 sunlit, out vec3 amblit, out vec3 atten, out vec3 additive);
void calcAtmosphericVarsLinear(vec3 inPositionEye, vec3 norm, vec3 light_dir, out vec3 sunlit, out vec3 amblit, out vec3 additive, out vec3 atten);
// </FS:Trish>
void calcHalfVectors(vec3 lv, vec3 n, vec3 v, out vec3 h, out vec3 l, out float nh, out float nl, out float nv, out float vh, out float lightDist);
float blinnPhongLobe(float nh, float glossiness);

vec3 srgb_to_linear(vec3 cs);
vec3 linear_to_srgb(vec3 cs);

#ifdef FS_HAIR
// Two-pass rigged alpha (FSRenderHairTwoPass, see LLDrawPoolAlpha::renderRiggedAlphaTwoPass).
// Same block in class2 alphaF, class1 fullbrightF, class3 materialF and class2 pbralphaF.
// fs_hair_pass: 0 stock, 1 solid core only (coverage >= fs_hair_cut, writes depth),
// 2 soft fringe only (coverage < fs_hair_cut, depth tested only), 3 depth only.
uniform int fs_hair_pass;
uniform float fs_hair_cut;
// FSPerfAlphaCorePrepassAtCut: 1 while the hybrid's prepass (4) takes every core fragment, not only the fully opaque
uniform int fs_hair_opaque_at_cut;
#endif

uniform mat4 modelview_matrix;
uniform mat3 normal_matrix;

in vec3 vary_position;

void mirrorClip(vec3 pos);
vec4 encodeNormal(vec3 n, float env, float gbuffer_flag);
// <FS:Trish> Weather: snow and wetness on avatars (fsAvatarWeatherF.glsl)
#ifdef FS_AVATAR_WEATHER
#if defined(FS_GDD) || defined(FS_GDD_MATERIAL) || defined(FS_GDD_LEGACY)
flat in int fs_av_slot_v; // GPU-driven draws: the draw record's slot, passed on by the vertex shader
#define fs_av_slot fs_av_slot_v
#else
uniform int fs_av_slot; // the avatar's slot, LLRenderPass::fsApplyAvatarWeather
#endif
in vec2 fs_av_uv;
bool fs_avatar_weather_skin();
float fs_avatar_weather_flag(float flag, float cover);
void fs_avatar_weather_legacy(inout vec4 diffuse, inout vec4 spec, inout float env, inout vec3 n, vec3 pos, vec2 uv, int slot, bool skin, out float cover);
void fs_avatar_weather_derivs(vec3 pos, vec2 uv);
#endif
// </FS:Trish>
float filterSpecularRoughness(float perceptualRoughness, vec3 n);
#ifdef FS_SPECULAR_AA
float fsSpecularAARoughness(float perceptualRoughness, vec3 n, vec3 mapNormal);
#endif

#if (DIFFUSE_ALPHA_MODE == DIFFUSE_ALPHA_MODE_BLEND)

#ifdef FS_WBOIT
// Weighted blended order-independent transparency (FSRenderAlphaWBOIT, see fsWBOITCompositeF).
// Same block in class2 alphaF, class1 fullbrightF, class3 materialF and class2 pbralphaF.
layout(location = 0) out vec4 frag_color;
layout(location = 1) out vec4 fs_wboit_weight;
uniform int fs_wboit; // 1 while accumulating, 0 for the stock sorted output
// <FS:Trish> FSRenderAlphaVBOIT (fsvboit.cpp): fs_wboit 3 accumulates weighed by the transmittance in front of
// the fragment instead of its distance. The splat copies of these programs (FS_VBOIT_SPLAT, drawn only in the
// splat pass) add the extinction instead; only they hold the image atomics, which turn early depth testing off.
#ifdef FS_VBOIT
float fsVBOITTransmittance();       // fsVBOITF.glsl
float fsVBOITCheapBelow();          // fsVBOITF.glsl
#endif
#ifdef FS_VBOIT_SPLAT
void fsVBOITSplat(float alpha);     // fsVBOITF.glsl
#endif
// </FS:Trish>
// <FS:Trish> FSRenderAlphaGlassScattering (LLPipeline::fsCopyGlassScene, fsWBOITCompositeF.glsl): rgb the sum of
// -log of the layers' transmission, a the product of (1 - blur). Written by every program the accumulation draws
// with, zero where not glass-like (only class3 materialF and class2 pbralphaF have glass-like materials).
layout(location = 2) out vec4 fs_glass_out;
// </FS:Trish>
#else
out vec4 frag_color;
#endif

// <FS:Trish> FSRenderAlphaGlassScattering: coloured transmission, refraction and diffusion of glass-like surfaces in the
// order-independent transparency (McGuire and Mara 2016, "A Phenomenological Scattering Model for Order-Independent
// Transparency"). Same block in class3 materialF and class2 pbralphaF. Never rigged (hair, worn glass): HAS_SKIN.
// fs_glass bit 1: glass-like fragments belong to the hybrid OIT's fringe whatever their alpha, never to its core;
// bit 2: the accumulation writes the glass terms. LLDrawPoolAlpha::setGlassUniforms sets them.
#if defined(FS_WBOIT) && !defined(HAS_SKIN)
#define FS_GLASS_SCATTER 1
uniform int fs_glass;
uniform vec4 fs_glass_params;   // x: refraction, y: diffusion strength; z, w: projection [0][0] and [1][1] halved
uniform vec2 fs_glass_zproj;    // projection [2][2] and [3][2]: window depth to distance
// the scene behind the glass, on untracked unit 49 (LLDrawPoolAlpha::setGlassUniforms sets it below GLSL 4.20)
#if __VERSION__ >= 420
layout(binding = 49) uniform sampler2D fs_glass_scene_depth;
#else
uniform sampler2D fs_glass_scene_depth;
#endif

// distance from the camera of a window depth, as fsSoftParticlesF.glsl
float fsGlassDistance(float window_depth)
{
#ifdef REVERSE_Z
    return fs_glass_zproj.y / (window_depth + fs_glass_zproj.x);
#else
    return fs_glass_zproj.y / (window_depth * 2.0 - 1.0 + fs_glass_zproj.x);
#endif
}

// One layer's glass terms. a: its coverage, g: how glass-like it is (0 to 1), tint: its linear albedo, bend: the
// eye space normal map's deviation from the vertex normal, rough: its roughness (0 to 1). Fills glass_out (rgb
// -log of the transmission it adds over plain coverage, a the blur) and glass_offset (the screen offset it adds); returns
// the coverage left to its own colour, which takes the place of the alpha in the WBOIT weight and the revealage.
float fsGlassTerms(float a, float g, vec3 tint, vec3 bend, float rough, out vec4 glass_out, out vec2 glass_offset)
{
    glass_out = vec4(0.0);
    glass_offset = vec2(0.0);
    a = clamp(a, 0.0, 1.0);
    g = clamp(g, 0.0, 1.0);
    if (g <= 0.0 || a <= 0.0)
    {
        return a;
    }

    // a) coloured transmission: a share of the coverage, as large as the tint is saturated, passes the light
    // behind filtered by the tint's hue at full brightness instead of hiding it. Grey and white glass keep the
    // stock look. Per channel: beta = (1 - a) + a * share * hue, written as its ratio to the colour's (1 - a_r).
    float tmax = max(max(tint.r, tint.g), tint.b);
    vec3 hue = tmax > 1e-4 ? clamp(tint / tmax, vec3(0.0), vec3(1.0)) : vec3(1.0);
    float share = 0.75 * g * (1.0 - min(min(hue.r, hue.g), hue.b));
    float a_r = a * (1.0 - share);
    vec3 beta = vec3(1.0 - a) + (a * share) * hue;
    vec3 m = clamp(beta / max(1.0 - a_r, 1e-4), vec3(1e-4), vec3(1.0));
    glass_out.rgb = -log(m);

    // how far the scene lies behind the glass, from the copy taken before the accumulation
    float d_glass = 1.0 / gl_FragCoord.w;
    float d_scene = fsGlassDistance(texelFetch(fs_glass_scene_depth, ivec2(gl_FragCoord.xy), 0).r);
    float gap = d_scene - d_glass;
    gap = (isnan(gap) || gap < 0.0) ? 0.0 : min(gap, 64.0); // the sky's infinite distance included
    float d_back = max(d_glass + gap, 0.05);
    // a faint film refracts and blurs less, any visible pane fully
    float k = g * smoothstep(0.0, 0.15, a);

    // c) refraction: the ray bent by the normal map's tilt with an index of refraction of 1.5, displaced over the
    // gap (at most 4 m), seen from the camera. Flat and smoothly curved glass without a normal map stays put.
    vec2 bend_uv = -bend.xy * (1.0 - 1.0 / 1.5) * min(gap, 4.0) / d_back * fs_glass_params.zw;
    glass_offset = bend_uv * (fs_glass_params.x * k);

    // b) diffusion: a blur radius of half the roughness times the gap (at most 8 m), seen from the camera, as a
    // share of an eighth of the screen height; layers combine as 1 - product(1 - blur)
    float radius_uv = 0.5 * rough * min(gap, 8.0) / d_back * fs_glass_params.w;
    glass_out.a = clamp(radius_uv * 8.0 * fs_glass_params.y * k, 0.0, 0.95);
    return a_r;
}
#endif
// </FS:Trish>

#ifdef HAS_SUN_SHADOW
float sampleDirectionalShadow(vec3 pos, vec3 norm, vec2 pos_screen);
float fsSampleDirectionalShadowCheap(vec3 pos, vec3 norm); // <FS:Trish/> shadowUtil.glsl, cheap avatar alpha
#endif

// <FS:Trish> Cheap avatar alpha (fsavataralpha.cpp, FSRenderCheapAvatarAlpha): the per draw flag of the
// legacy alpha program (class2 alphaF.glsl, named for its first use there, particles), 0 for every other
// draw. Bit 2: cheap lighting, as alphaF takes it: one sun shadow tap, the sky probe alone and the four
// nearest local lights; fog as before. Uniform per draw: the branches are coherent.
uniform int fs_particle;
void fsSampleReflectionProbesLegacyCheap(inout vec3 ambenv, inout vec3 glossenv, inout vec3 legacyenv,
        vec3 pos, vec3 norm, float glossiness, float envIntensity, vec3 amblit); // reflectionProbeF.glsl
// </FS:Trish>
// <FS:Trish> FSRenderAlphaFroxelLighting: the cheap tier's sun shadow and local lights from the froxel grid
#if defined(FS_VOLUMETRIC_FOG) && defined(FS_HEIGHT_FOG)
bool fsFroxelSurfaceLight(vec3 pos, out vec4 light); // fsHeightFogF.glsl
#endif
// The legacy lights' N.L for the grid's lights, which come without a direction: about the average over the side
// of a surface that faces them
const float FS_FROXEL_LOCAL_NL = 0.5;
// </FS:Trish>

void sampleReflectionProbesLegacy(inout vec3 ambenv, inout vec3 glossenv, inout vec3 legacyenv,
        vec2 tc, vec3 pos, vec3 norm, float glossiness, float envIntensity, bool transparent, vec3 amblit_linear);
void applyGlossEnv(inout vec3 color, vec3 glossenv, vec4 spec, vec3 pos, vec3 norm);
void applyLegacyEnv(inout vec3 color, vec3 legacyenv, vec4 spec, vec3 pos, vec3 norm, float envIntensity);
// <ID:VolumetricClouds>
#ifdef ID_VOLUMETRIC_CLOUDS
vec3 idApplyClouds(vec3 color, vec3 pos_eye, vec3 haze_add, float haze_atten);
vec3 atmosFragLightingLinear(vec3 light, vec3 additive, vec3 atten);
#endif
// </ID:VolumetricClouds>

uniform samplerCube environmentMap;

// Inputs
uniform vec4 morphFactor;
uniform vec3 camPosLocal;
uniform mat3 env_mat;

uniform float is_mirror;

uniform vec3 sun_dir;
uniform vec3 moon_dir;

uniform mat4 proj_mat;
uniform mat4 inv_proj;
uniform vec2 screen_res;

uniform vec4 light_position[8];
uniform vec3 light_direction[8];
uniform vec4 light_attenuation[8];
uniform vec3 light_diffuse[8];

float getAmbientClamp();
void waterClip(vec3 pos);

// <FS:Trish> The shared legacy punctual model (deferredUtil.glsl), as alphaF already uses: this copy
// had drifted from the deferred one (radius recovered from the linear attenuation, doubled
// distance falloff, lit capped at 1, a dead ambiance block) and divided by vh and by a spot
// weighted N.L that can be 0 inside the nh > 0 branch. One NaN fragment there blackens the pixel
// on AMD, for good under WBOIT's sums. Alpha blended legacy materials now take the light the
// opaque surface behind them takes.
vec3 calcLegacyPointLightOrSpotLight(vec3 diffuse, vec4 spec,
                    vec3 n, vec3 p, vec3 v,
                    vec3 lp, vec3 ld, vec3 lightColor,
                    float lightSize, float falloff, float is_pointlight,
                    inout float glare);
vec3 fsScrubNaN(vec3 c);
uniform vec2 light_deferred_attenuation[8];
//vec3 calcPointLightOrSpotLight(vec3 light_col, vec3 npos, vec3 diffuse, vec4 spec, vec3 v, vec3 n, vec4 lp, vec3 ln, float la, float fa, float is_pointlight, inout float glare, float ambiance)
//{
//    // SL-14895 inverted attenuation work-around
//    // This routine is tweaked to match deferred lighting, but previously used an inverted la value. To reconstruct
//    // that previous value now that the inversion is corrected, we reverse the calculations in LLPipeline::setupHWLights()
//    // to recover the `adjusted_radius` value previously being sent as la.
//    float falloff_factor = (12.0 * fa) - 9.0;
//    float inverted_la = falloff_factor / la;
//    // Yes, it makes me want to cry as well. DJH
//
//    vec3 col = vec3(0);
//
//    //get light vector
//    vec3 lv = lp.xyz - v;
//
//    //get distance
//    float dist = length(lv);
//    float da = 1.0;
//
//    dist /= inverted_la;
//
//    if (dist > 0.0 && inverted_la > 0.0)
//    {
//        //normalize light vector
//        lv = normalize(lv);
//
//        //distance attenuation
//        float dist_atten = clamp(1.0 - (dist - 1.0*(1.0 - fa)) / fa, 0.0, 1.0);
//        dist_atten *= dist_atten;
//        dist_atten *= 2.0f;
//
//        if (dist_atten <= 0.0)
//        {
//            return col;
//        }
//
//        // spotlight coefficient.
//        float spot = max(dot(-ln, lv), is_pointlight);
//        da *= spot*spot; // GL_SPOT_EXPONENT=2
//
//        //angular attenuation
//        da *= dot(n, lv);
//
//        float lit = 0.0f;
//
//        float amb_da = ambiance;
//        if (da >= 0)
//        {
//            lit = clamp(da * dist_atten, 0.0, 1.0);
//            col = lit * light_col * diffuse;
//            amb_da += (da*0.5 + 0.5) * ambiance;
//        }
//        amb_da += (da*da*0.5 + 0.5) * ambiance;
//        amb_da *= dist_atten;
//        amb_da = min(amb_da, 1.0f - lit);
//
//        // SL-10969 need to see why these are blown out
//        //col.rgb += amb_da * light_col * diffuse;
//
//        if (spec.a > 0.0)
//        {
//            //vec3 ref = dot(pos+lv, norm);
//            vec3 h = normalize(lv + npos);
//            float nh = dot(n, h);
//            float nv = dot(n, npos);
//            float vh = dot(npos, h);
//            float sa = nh;
//            float f = 1 - dot(h, npos);
//            float f2 = f * f;
//            float fres = (f2 * f2 * f) * 0.4 + 0.5;
//
//            float gtdenom = 2 * nh;
//            float gt = max(0, min(gtdenom * nv / vh, gtdenom * da / vh));
//
//            if (nh > 0.0)
//            {
//                float scol = fres*blinnPhongLobe(nh, spec.a)*gt / (nh*max(da, 1e-6));
//                vec3 speccol = lit*scol*light_col.rgb*spec.rgb;
//                speccol = clamp(speccol, vec3(0), vec3(1));
//                col += speccol;
//
//                float cur_glare = max(speccol.r, speccol.g);
//                cur_glare = max(cur_glare, speccol.b);
//                glare = max(glare, speccol.r);
//                glare += max(cur_glare, 0.0);
//            }
//        }
//    }
//    float final_scale = 1.0;
//    if (classic_mode > 0)
//        final_scale = 0.9;
//    return max(col * final_scale, vec3(0.0, 0.0, 0.0));
//}
// </FS:Trish>

#else
out vec4 frag_data[4];
#endif

#ifndef FS_GDD_MATERIAL
uniform sampler2D diffuseMap;  //always in sRGB space
#endif

#if defined(HAS_NORMAL_MAP) && !defined(FS_GDD_MATERIAL)
uniform sampler2D bumpMap;
#endif

#ifdef HAS_SPECULAR_MAP
#ifndef FS_GDD_MATERIAL
uniform sampler2D specularMap;
#endif

in vec2 vary_texcoord2;
#endif

#ifndef FS_GDD_MATERIAL
uniform float env_intensity;
uniform vec4 specular_color;  // specular color RGB and specular exponent (glossiness) in alpha

#if (DIFFUSE_ALPHA_MODE == DIFFUSE_ALPHA_MODE_MASK)
uniform float minimum_alpha;
#endif
#endif

#ifdef HAS_NORMAL_MAP
in vec3 vary_normal;
in vec3 vary_tangent;
flat in float vary_sign;
in vec2 vary_texcoord1;
#else
in vec3 vary_normal;
#endif

in vec4 vertex_color;
in vec2 vary_texcoord0;

// get the transformed normal and apply glossiness component from normal map
vec3 getNormal(inout float glossiness)
{
#ifdef HAS_NORMAL_MAP
    vec4 vNt = texture(bumpMap, vary_texcoord1.xy);
    glossiness *= vNt.a;
    // <FS:Trish> FSRenderTextureCompress: a PBR normal map also used here was BC5 (blue 0, even once decompressed): z rebuilt
    bool fs_no_z = vNt.z == 0.0;
    // </FS:Trish>
    vNt.xyz = vNt.xyz * 2 - 1;
    // <FS:Trish>
    if (fs_no_z)
    {
        vNt.z = sqrt(max(1.0 - dot(vNt.xy, vNt.xy), 0.0));
    }
    // </FS:Trish>
    float sign = vary_sign;
    vec3 vN = vary_normal;
    vec3 vT = vary_tangent.xyz;

    vec3 vB = sign * cross(vN, vT);
    vec3 tnorm = normalize( vNt.x * vT + vNt.y * vB + vNt.z * vN );

    return tnorm;
#else
    return normalize(vary_normal);
#endif
}

vec4 getSpecular()
{
#ifdef HAS_SPECULAR_MAP
    vec4 spec = texture(specularMap, vary_texcoord2.xy);
    spec.rgb *= specular_color.rgb;
#else
    vec4 spec = vec4(specular_color.rgb, 1.0);
#endif
    return spec;
}

void alphaMask(float alpha)
{
#if (DIFFUSE_ALPHA_MODE == DIFFUSE_ALPHA_MODE_MASK)
    // Comparing floats cast from 8-bit values, produces acne right at the 8-bit transition points
    float bias = 0.001953125; // 1/512, or half an 8-bit quantization
    if (alpha < minimum_alpha-bias)
    {
        discard;
    }
#endif
}

void applyWaterClip()
{
#if (DIFFUSE_ALPHA_MODE == DIFFUSE_ALPHA_MODE_BLEND)
    waterClip(vary_position.xyz);
#endif
}

float getEmissive(vec4 diffcol)
{
#if (DIFFUSE_ALPHA_MODE != DIFFUSE_ALPHA_MODE_EMISSIVE)
    return emissive_brightness;
#else
    return max(diffcol.a, emissive_brightness);
#endif
}

float getShadow(vec3 pos, vec3 norm)
{
#ifdef HAS_SUN_SHADOW
    #if (DIFFUSE_ALPHA_MODE == DIFFUSE_ALPHA_MODE_BLEND)
        // A screen coordinate, as every other caller passes: it seeds the PCF jitter, and the
        // diffuse uv that used to go here made the jitter follow the texture's tiling instead.
        return sampleDirectionalShadow(pos, norm, gl_FragCoord.xy / screen_res);
    #else
        return 1.0;
    #endif
#else
    return 1.0;
#endif
}

#ifdef FS_FADE_IN
void fsFadeIn(); // fsFadeInF.glsl
#endif

void main()
{
    // <FS:Trish> Weather: the avatar snow's derivatives, before any clip, fade-in or alpha discard
#ifdef FS_AVATAR_WEATHER
    if (fs_av_slot > 0)
    {
        fs_avatar_weather_derivs(vary_position, fs_av_uv);
    }
#endif
    // </FS:Trish>
#ifdef FS_FADE_IN
    fsFadeIn();
#endif
    // diffcol == diffuse map combined with vertex color
    vec4 diffcol = texture(diffuseMap, vary_texcoord0.xy);
    diffcol.rgb *= vertex_color.rgb;

    // spec == specular map combined with specular color
    vec4 spec = getSpecular();
    float env = env_intensity * spec.a;
    float glossiness = specular_color.a;
    vec3 norm = getNormal(glossiness);
#ifdef FS_SPECULAR_AA
#ifdef HAS_NORMAL_MAP
    vec3 fs_map_normal = texture(bumpMap, vary_texcoord1.xy).xyz * 2.0 - 1.0; // same fetch as getNormal
    if (fs_map_normal.z == -1.0)
    {
        fs_map_normal.z = sqrt(max(1.0 - dot(fs_map_normal.xy, fs_map_normal.xy), 0.0)); // BC5: as getNormal
    }
#else
    vec3 fs_map_normal = vec3(0.0, 0.0, 1.0);
#endif
    glossiness = 1.0 - fsSpecularAARoughness(1.0 - glossiness, norm, fs_map_normal);
#else
    glossiness = 1.0 - filterSpecularRoughness(1.0 - glossiness, norm);
#endif

    // Evaluate normal derivatives before any potentially non-uniform discard.
    mirrorClip(vary_position);
    applyWaterClip();
    // <FS:Trish> FSRenderAlphaCoverage: distant leaves keep their coverage (FS_ALPHA_SCALE, LLShaderMgr::loadShaderFile)
#if defined(FS_ALPHA_COVERAGE) && (DIFFUSE_ALPHA_MODE == DIFFUSE_ALPHA_MODE_MASK)
    alphaMask(diffcol.a * FS_ALPHA_HASH * FS_ALPHA_SCALE(FS_ALPHA_LOD(diffuseMap, vary_texcoord0.xy)));
#else
    alphaMask(diffcol.a);
#endif
    // </FS:Trish>

    float emissive = getEmissive(diffcol);

#if (DIFFUSE_ALPHA_MODE == DIFFUSE_ALPHA_MODE_BLEND)
    // <FS:Trish> FSRenderAlphaGlassScattering: legacy glass is shiny (environment intensity) or has a glossy specular.
    // Fully glass-like from an environment intensity of 0.15 or a glossiness of 0.6; its roughness for the blur from
    // the glossiness when that makes it glass-like, otherwise clear; the normal map's tilt for the refraction. Never
    // the cheap avatar alpha.
#ifdef FS_GLASS_SCATTER
    float fs_glass_g = 0.0;
    float fs_glass_rough = 0.0;
    vec3 fs_glass_bend = vec3(0.0);
    if (fs_glass != 0 && fs_particle == 0)
    {
        float fs_glass_gloss = smoothstep(0.35, 0.6, glossiness);
        fs_glass_g = max(smoothstep(0.02, 0.15, env), fs_glass_gloss);
        fs_glass_rough = fs_glass_gloss > 0.0 ? clamp(1.0 - glossiness, 0.0, 1.0) : 0.1;
        fs_glass_bend = norm - normalize(vary_normal);
    }
#endif
    // </FS:Trish>
#ifdef FS_HAIR
    // <FS:Trish> FSRenderAlphaGlassScattering: a glass-like fragment is fringe, whatever its alpha
    //if ((fs_hair_pass == 1 && diffcol.a * vertex_color.a < fs_hair_cut) || (fs_hair_pass == 2 && diffcol.a * vertex_color.a >= fs_hair_cut))
    bool fs_hair_core = diffcol.a * vertex_color.a >= fs_hair_cut;
#ifdef FS_GLASS_SCATTER
    fs_hair_core = fs_hair_core && !((fs_glass & 1) != 0 && fs_glass_g > 0.0);
#endif
    // FSRenderAlphaCorePrepass: 4, depth only, the core's fully opaque fragments
    //if ((fs_hair_pass == 1 && !fs_hair_core) || (fs_hair_pass == 2 && fs_hair_core))
    if ((fs_hair_pass == 1 && !fs_hair_core) || (fs_hair_pass == 2 && fs_hair_core) ||
        (fs_hair_pass == 4 && (!fs_hair_core || (fs_hair_opaque_at_cut == 0 && diffcol.a * vertex_color.a < 0.998))))
    // </FS:Trish>
    {
        discard;
    }
    //if (fs_hair_pass == 3)
    if (fs_hair_pass >= 3) // <FS:Trish/> FSRenderAlphaCorePrepass
    { // depth only: the colour mask is off, skip the lighting
        frag_color = vec4(0.0);
        return;
    }
#endif

#ifdef FS_VBOIT_SPLAT
    // <FS:Trish> FSRenderAlphaVBOIT splat (fsVBOITF.glsl): a splat program, at the grid's resolution with the
    // colour masked off. The alpha is known, nothing past here counts, so none of it is compiled in.
    fsVBOITSplat(diffcol.a * vertex_color.a);
    frag_color = vec4(0.0);
    fs_wboit_weight = vec4(0.0);
    return;
    // </FS:Trish>
#endif

    // <FS:Trish> Weather: snow and wetness on avatars, the alpha kept (a veil stays a veil, just whiter)
#ifdef FS_AVATAR_WEATHER
    if (fs_av_slot > 0)
    {
        vec4 fs_av_diffuse = vec4(diffcol.rgb, emissive);
        vec4 fs_av_spec = vec4(spec.rgb, glossiness);
        float fs_av_cover;
        fs_avatar_weather_legacy(fs_av_diffuse, fs_av_spec, env, norm, vary_position, fs_av_uv, fs_av_slot, fs_avatar_weather_skin(), fs_av_cover);
        diffcol.rgb = fs_av_diffuse.rgb;
        emissive = fs_av_diffuse.a;
        spec.rgb = fs_av_spec.rgb;
        glossiness = fs_av_spec.a;
    }
#endif
    // </FS:Trish>

    //forward rendering, output lit linear color
    diffcol.rgb = srgb_to_linear(diffcol.rgb);
    spec.rgb = srgb_to_linear(spec.rgb);
    spec.a = glossiness; // pack glossiness into spec alpha for lighting functions

    vec3 pos = vary_position;

    // <FS:Trish> Cheap avatar alpha: one sun shadow tap
    //float shadow = getShadow(pos, norm);
    bool fs_cheap = (fs_particle & 2) != 0;
#ifdef FS_VBOIT
    // FSPerfAlphaVBOITCheapHidden: a layer the ones in front of it nearly hide takes the cheap tier's lighting,
    // as it shows too faintly for its shadows to matter; the accumulation weight below reuses this read
    float fs_vboit_t = 1.0;
    if (fs_wboit == 3)
    {
        fs_vboit_t = fsVBOITTransmittance();
        fs_cheap = fs_cheap || fs_vboit_t < fsVBOITCheapBelow();
    }
#endif
    // FSRenderAlphaFroxelLighting: within the froxel grid's range the cheap tier takes the sun's visibility (a)
    // and the local lights' irradiance (rgb) from it
    vec4 fs_froxel = vec4(0.0, 0.0, 0.0, 1.0);
    bool fs_froxel_lit = false;
#if defined(FS_VOLUMETRIC_FOG) && defined(FS_HEIGHT_FOG)
    if (fs_cheap)
    {
        fs_froxel_lit = fsFroxelSurfaceLight(pos, fs_froxel);
    }
#endif
#ifdef HAS_SUN_SHADOW
    //float shadow = fs_cheap ? fsSampleDirectionalShadowCheap(pos, norm) : getShadow(pos, norm);
    float shadow = fs_froxel_lit ? fs_froxel.a : fs_cheap ? fsSampleDirectionalShadowCheap(pos, norm) : getShadow(pos, norm);
#else
    float shadow = getShadow(pos, norm);
#endif
    // </FS:Trish>

    vec4 diffuse = diffcol;

    vec3 color = vec3(0,0,0);

    vec3 light_dir = (sun_up_factor == 1) ? sun_dir : moon_dir;

    float bloom = 0.0;
    vec3 sunlit;
    vec3 amblit;
    vec3 additive;
    vec3 atten;
    // <FS:Trish> Weather: the sky's sunlight and its ambient before the normal's part kept for the haze below, which
    // lights itself from them instead of working the sky's light out a second time (fsWeatherHazeLightFrom)
#ifdef FS_WEATHER
    vec3 fs_amb_srgb;
    fsCalcAtmosphericVarsLinear(pos.xyz, norm.xyz, light_dir, sunlit, amblit, additive, atten, fs_amb_srgb);
    vec3 fs_sky_sunlit = sunlit;
#else
    calcAtmosphericVarsLinear(pos.xyz, norm.xyz, light_dir, sunlit, amblit, additive, atten);
#endif
    // </FS:Trish>
    if (classic_mode > 0)
        sunlit *= 1.35;
    vec3 sunlit_linear = sunlit;
    vec3 amblit_linear = amblit;

    vec3 ambenv = amblit;
    vec3 glossenv = vec3(0.0);
    vec3 legacyenv = vec3(0.0);
    // <FS:Trish> Cheap avatar alpha: the sky probe alone, no walk over the probes, no screen-space reflection
    //sampleReflectionProbesLegacy(ambenv, glossenv, legacyenv, gl_FragCoord.xy / screen_res, pos.xyz, norm.xyz, glossiness, env, true, amblit_linear);
    if (fs_cheap)
    {
        fsSampleReflectionProbesLegacyCheap(ambenv, glossenv, legacyenv, pos.xyz, norm.xyz, glossiness, env, amblit_linear);
    }
    else
    {
        sampleReflectionProbesLegacy(ambenv, glossenv, legacyenv, gl_FragCoord.xy / screen_res, pos.xyz, norm.xyz, glossiness, env, true, amblit_linear);
    }
    // </FS:Trish>

    color = ambenv;

    float da          = clamp(dot(norm.xyz, light_dir.xyz), 0.0, 1.0);
    if (classic_mode > 0)
    {
        da = pow(da,1.2);
        vec3 sun_contrib = vec3(min(da, shadow));

        color.rgb = srgb_to_linear(color.rgb * 0.9 + linear_to_srgb(sun_contrib) * sunlit_linear * 0.7);
        sunlit_linear = srgb_to_linear(sunlit_linear);
    }
    else
    {
        vec3 sun_contrib = min(da, shadow) * sunlit_linear;
        color.rgb += sun_contrib;
    }

    color *= diffcol.rgb;

    vec3 refnormpersp = reflect(pos.xyz, norm.xyz);

    float glare = 0.0;

    if (glossiness > 0.0)
    {
        vec3  lv = light_dir.xyz;
        vec3  h, l, v = -normalize(pos.xyz);
        float nh, nl, nv, vh, lightDist;
        vec3 n = norm.xyz;
        calcHalfVectors(lv, n, v, h, l, nh, nl, nv, vh, lightDist);

        if (nl > 0.0 && nh > 0.0)
        {
            float lit = min(nl*6.0, 1.0);

            float sa = nh;
            float f = 1 - vh;
            float f2 = f * f;
            float fres = (f2 * f2 * f) * 0.4 + 0.5;
            float gtdenom = 2 * nh;
            float gt = max(0,(min(gtdenom * nv / vh, gtdenom * nl / vh)));

            float scol = shadow*fres*blinnPhongLobe(nh, glossiness)*gt/(nh*max(nl, 1e-6));
            color.rgb += lit*scol*sunlit_linear.rgb*spec.rgb;
        }

        // add radiance map
        applyGlossEnv(color, glossenv, spec, pos.xyz, norm.xyz);
    }

    color = mix(color.rgb, diffcol.rgb, emissive);

    if (env > 0.0)
    {  // add environmentmap
        applyLegacyEnv(color, legacyenv, spec, pos.xyz, norm.xyz, env);

        float cur_glare = max(max(legacyenv.r, legacyenv.g), legacyenv.b);
        cur_glare = clamp(cur_glare, 0, 1);
        cur_glare *= env;
        glare += cur_glare;
    }

    vec3 npos = normalize(-pos.xyz);
    vec3 light = vec3(0, 0, 0);

// <FS:Trish> The shared model (see above), and a slot without a light (black, see
// LLPipeline::setupHWLights) is skipped: it adds exactly nothing. The test is on a uniform.
//#define LIGHT_LOOP(i) light.rgb += calcPointLightOrSpotLight(light_diffuse[i].rgb, npos, diffuse.rgb, spec, pos.xyz, norm.xyz, light_position[i], light_direction[i].xyz, light_attenuation[i].x, light_attenuation[i].y, light_attenuation[i].z, glare, light_attenuation[i].w );
#define LIGHT_LOOP(i) if (any(notEqual(light_diffuse[i], vec3(0.0)))) { light.rgb += calcLegacyPointLightOrSpotLight(diffuse.rgb, spec, norm.xyz, pos.xyz, npos, light_position[i].xyz, light_direction[i].xyz, light_diffuse[i].rgb, light_deferred_attenuation[i].x, light_deferred_attenuation[i].y, light_attenuation[i].z, glare); }
// </FS:Trish>

    // <FS:Trish> FSRenderAlphaFroxelLighting: the grid's local light (diffuse only) in place of the loop
    //LIGHT_LOOP(1)
    //    LIGHT_LOOP(2)
    //    LIGHT_LOOP(3)
    //    LIGHT_LOOP(4)
    if (fs_froxel_lit)
    {
        light.rgb = diffuse.rgb * fs_froxel.rgb * FS_FROXEL_LOCAL_NL;
    }
    else
    {
    LIGHT_LOOP(1)
        LIGHT_LOOP(2)
        LIGHT_LOOP(3)
        LIGHT_LOOP(4)
    }
    // </FS:Trish>
        // <FS:Trish> Cheap avatar alpha: the four lights nearest the camera (the list is sorted by distance)
        if (!fs_cheap)
        {
        // </FS:Trish>
        LIGHT_LOOP(5)
        LIGHT_LOOP(6)
        LIGHT_LOOP(7)
        } // <FS:Trish/>

    color += light;

    // <FS:Trish> FSRenderAerialPerspectiveLUT: the haze from the main view's table where it applies
    //color.rgb = applySkyAndWaterFog(pos.xyz, additive, atten, vec4(color, 1.0)).rgb;
    color.rgb = fsApplySkyAndWaterFog(pos.xyz, additive, atten, vec4(color, 1.0)).rgb;
    // </FS:Trish>
    // <FS:Trish> Weather: the haze at this surface's distance, lit as the haze pass lights it
#ifdef FS_WEATHER
    if (fsWeatherHazeAbove(pos.xyz))
    {
        vec3 fs_haze_ray = normalize(pos.xyz);
        vec3 fs_haze_light_dir;
        vec3 fs_haze_sunlit;
        vec3 fs_haze_amblit;
        fsWeatherHazeLightFrom(fs_haze_ray, fs_sky_sunlit, fs_amb_srgb, fs_haze_light_dir, fs_haze_sunlit, fs_haze_amblit);
        fs_haze_amblit = fsSampleProbeAmbientCheap(fs_haze_ray * 20.0, -fs_haze_ray, fs_haze_amblit);
        color.rgb = fsWeatherHazeOver(color.rgb, pos.xyz, fs_haze_light_dir, fs_haze_sunlit, fs_haze_amblit);
    }
#endif
    // </FS:Trish>

    glare *= 1.0-emissive;
    glare = min(glare, 1.0);
    float al = max(diffcol.a, glare) * vertex_color.a;
    float final_scale = 1;
    if (classic_mode > 0)
        final_scale = 1.1;
    // <FS:Trish> NaN and infinity scrubbed: max() lets a NaN through on AMD
    //frag_color = max(vec4(color * final_scale, al), vec4(0));
    frag_color = max(vec4(fsScrubNaN(color * final_scale), al), vec4(0));
    // </FS:Trish>
    // <ID:VolumetricClouds>
#if defined(ID_VOLUMETRIC_CLOUDS)
    frag_color.rgb = idApplyClouds(frag_color.rgb, pos.xyz, atmosFragLightingLinear(vec3(0.0), additive, atten), atten.r);
#endif
    // </ID:VolumetricClouds>
#ifdef FS_WBOIT
    fs_wboit_weight = vec4(0.0);
    fs_glass_out = vec4(0.0); // <FS:Trish/> FSRenderAlphaGlassScattering
    if (fs_wboit != 0)
    { // weight falls with the square of the view distance in metres (McGuire and Bavoil eq. 7)
        float wboit_a = clamp(frag_color.a, 0.0, 1.0);
        // <FS:Trish> FSRenderAlphaGlassScattering: the glass terms; the colour keeps the coverage that isn't transmission
#ifdef FS_GLASS_SCATTER
        vec2 fs_glass_offset = vec2(0.0);
        if ((fs_glass & 2) != 0 && fs_glass_g > 0.0)
        {
            wboit_a = fsGlassTerms(wboit_a, fs_glass_g, diffcol.rgb, fs_glass_bend, fs_glass_rough, fs_glass_out, fs_glass_offset);
        }
#endif
        // </FS:Trish>
        float wboit_z = 1.0 / gl_FragCoord.w;
        float wboit_w = wboit_a * clamp(1.0 / (1e-5 + pow(wboit_z / 5.0, 2.0) + pow(wboit_z / 200.0, 6.0)), 1e-3, 300.0);
#ifdef FS_VBOIT
        // <FS:Trish> FSRenderAlphaVBOIT: the transmittance in front of it; the floor keeps a pixel whose every
        // layer reads as hidden (the grid is coarser than the screen) an even blend instead of black
        if (fs_wboit == 3)
        {
            wboit_w = fs_vboit_t + 1e-4; // read once, where the lighting picks its tier
        }
        // </FS:Trish>
#endif
        frag_color = vec4(min(frag_color.rgb, vec3(64.0)) * wboit_a * wboit_w, wboit_a);
        // <FS:Trish> FSRenderAlphaGlassScattering: green and blue add up the glass layers' screen offsets
#ifdef FS_GLASS_SCATTER
        fs_wboit_weight = vec4(wboit_a * wboit_w, fs_glass_offset, 0.0);
#else
        fs_wboit_weight = vec4(wboit_a * wboit_w, 0.0, 0.0, 0.0);
#endif
        // </FS:Trish>
    }
#endif

#else // mode is not DIFFUSE_ALPHA_MODE_BLEND, encode to gbuffer
    // deferred path               // See: C++: addDeferredAttachment(), shader: softenLightF.glsl

    float flag = GBUFFER_FLAG_HAS_ATMOS;
#if (DIFFUSE_ALPHA_MODE == DIFFUSE_ALPHA_MODE_MASK)
    flag = FS_MASK_FLAG(flag, minimum_alpha > 0.0); // backlit foliage, see softenLightF.glsl
#endif

    frag_data[0] = max(vec4(diffcol.rgb, emissive), vec4(0));        // gbuffer is sRGB for legacy materials
    frag_data[1] = max(vec4(spec.rgb, glossiness), vec4(0));           // XYZ = Specular color. W = Specular exponent.
    // <FS:Trish> Weather: snow and wetness on avatars, onto the legacy G-buffer values
#ifdef FS_AVATAR_WEATHER
    float fs_av_cover;
    fs_avatar_weather_legacy(frag_data[0], frag_data[1], env, norm, vary_position, fs_av_uv, fs_av_slot, fs_avatar_weather_skin(), fs_av_cover);
    flag = fs_avatar_weather_flag(flag, fs_av_cover);
#endif
    // </FS:Trish>
    frag_data[2] = encodeNormal(norm, env, flag);   // XY = Normal.  Z = Env. intensity. W = 1 skip atmos (mask off fog)

#if defined(HAS_EMISSIVE)
    frag_data[3] = vec4(0, 0, 0, 0);
#endif

#endif
}
