/**
 * @file class1\deferred\pbralphaF.glsl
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

// NOTE: base colour and emissive textures are sRGB-encoded and bound without hardware sRGB
// decode, so they are converted to linear here, as pbropaqueF does. Skipping the conversion
// treats the encoded values as linear and washes the colour out towards grey.

/*[EXTRA_CODE_HERE]*/

#ifndef IS_HUD

uniform sampler2D diffuseMap;  //always in sRGB space
uniform sampler2D bumpMap;
uniform sampler2D emissiveMap;
uniform sampler2D specularMap; // PBR: Packed: Occlusion, Metal, Roughness

uniform float metallicFactor;
uniform float roughnessFactor;
uniform vec3 emissiveColor;

#if defined(HAS_SUN_SHADOW) || defined(HAS_SSAO)
uniform sampler2D lightMap;
#endif

uniform int sun_up_factor;
uniform vec3 sun_dir;
uniform vec3 moon_dir;
// Classic (legacy pre-PBR) sky lighting is a per-program compile-time variant, not a runtime
// uniform: the two paths differ by whole blocks of maths and a probe sample, and only one of
// them is ever live for a given sky. A macro rather than a const global -- these sources are
// separately compiled units linked into one program, and several of them declare this.
uniform int classic_mode;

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

in vec3 vary_fragcoord;

// <FS:Trish> Also for the screen position below, with or without sun shadows
//#ifdef HAS_SUN_SHADOW
  uniform vec2 screen_res;
//#endif
// </FS:Trish>

in vec3 vary_position;

in vec2 base_color_texcoord;
in vec2 normal_texcoord;
in vec2 metallic_roughness_texcoord;
in vec2 emissive_texcoord;

in vec4 vertex_color;

in vec3 vary_normal;
in vec3 vary_tangent;
flat in float vary_sign;


#ifdef HAS_ALPHA_MASK
uniform float minimum_alpha; // PBR alphaMode: MASK, See: mAlphaCutoff, setAlphaCutoff()
#endif

// Lights
// See: LLRender::syncLightState()
uniform vec4 light_position[8];
uniform vec3 light_direction[8];
uniform vec4 light_attenuation[8];
uniform vec3 light_diffuse[8];
uniform vec2 light_deferred_attenuation[8];

vec3 srgb_to_linear(vec3 c);
vec3 linear_to_srgb(vec3 c);

// <FS:Trish> The out parameters named in the definition's order (atmosphericsFuncs.glsl): the calls
// pass them by position, and the swapped names would mislead the next caller
//void calcAtmosphericVarsLinear(vec3 inPositionEye, vec3 norm, vec3 light_dir, out vec3 sunlit, out vec3 amblit, out vec3 atten, out vec3 additive);
void calcAtmosphericVarsLinear(vec3 inPositionEye, vec3 norm, vec3 light_dir, out vec3 sunlit, out vec3 amblit, out vec3 additive, out vec3 atten);
// </FS:Trish>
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

void calcHalfVectors(vec3 lv, vec3 n, vec3 v, out vec3 h, out vec3 l, out float nh, out float nl, out float nv, out float vh, out float lightDist);
float calcLegacyDistanceAttenuation(float distance, float falloff);
float sampleDirectionalShadow(vec3 pos, vec3 norm, vec2 pos_screen);
void sampleReflectionProbes(inout vec3 ambenv, inout vec3 glossenv,
        vec2 tc, vec3 pos, vec3 norm, float glossiness, bool transparent, vec3 amblit_linear);

void mirrorClip(vec3 pos);
void waterClip(vec3 pos);

void calcDiffuseSpecular(vec3 baseColor, float metallic, inout vec3 diffuseColor, inout vec3 specularColor);
float filterSpecularRoughness(float perceptualRoughness, vec3 n);
#ifdef FS_SPECULAR_AA
float fsSpecularAARoughness(float perceptualRoughness, vec3 n, vec3 mapNormal);
#endif
vec3 pbrEnergyCompensation(vec3 specularColor, float perceptualRoughness, float nv);
vec3 clampRadiance(vec3 c);
vec3 clampHDRRange(vec3 color);
vec3 fsScrubNaN(vec3 c); // <FS:Trish/> deferredUtil.glsl
// <FS:Trish> Weather: snow and wetness on avatars (fsAvatarWeatherF.glsl)
#ifdef FS_AVATAR_WEATHER
uniform int fs_av_slot; // the avatar's slot, LLRenderPass::fsApplyAvatarWeather
in vec2 fs_av_uv;
bool fs_avatar_weather_skin();
void fs_avatar_weather(inout vec3 base, inout float rough, inout float metal, inout vec3 emissive, inout vec3 n, vec3 pos, vec2 uv, int slot, bool skin, out float cover);
void fs_avatar_weather_derivs(vec3 pos, vec2 uv);
#endif
// </FS:Trish>
float horizonOcclusion(vec3 r, vec3 geometricNormal);
float fsHorizonOcclusion(vec3 r, vec3 n_m, vec3 n_v, float perceptual_roughness); // <FS:Trish/> FSRenderHorizonCone (deferredUtil.glsl)
// <ID:VolumetricClouds>
#ifdef ID_VOLUMETRIC_CLOUDS
vec3 idApplyClouds(vec3 color, vec3 pos_eye, vec3 haze_add, float haze_atten);
vec3 atmosFragLightingLinear(vec3 light, vec3 additive, vec3 atten);
#endif
// </ID:VolumetricClouds>

vec3 pbrBaseLight(vec3 diffuseColor,
                  vec3 specularColor,
                  float metallic,
                  vec3 pos,
                  vec3 norm,
                  float perceptualRoughness,
                  vec3 light_dir,
                  vec3 sunlit,
                  float scol,
                  vec3 radiance,
                  vec3 irradiance,
                  vec3 colorEmissive,
                  float ao,
                  vec3 additive,
                  vec3 atten);

vec3 pbrCalcPointLightOrSpotLight(vec3 diffuseColor, vec3 specularColor,
                    float perceptualRoughness,
                    float metallic,
                    vec3 n, // normal
                    vec3 p, // pixel position
                    vec3 v, // view vector (negative normalized pixel position)
                    vec3 lp, // light position
                    vec3 ld, // light direction (for spotlights)
                    vec3 lightColor,
                    float lightSize, float falloff, float is_pointlight, float ambiance);
// <FS:Trish> The same with the pixel's multiple-scattering factor passed in (deferredUtil.glsl):
// taken once before the light slots instead of a LUT fetch per slot
vec3 pbrCalcPointLightOrSpotLight(vec3 diffuseColor, vec3 specularColor,
                    float perceptualRoughness,
                    float metallic,
                    vec3 n,
                    vec3 p,
                    vec3 v,
                    vec3 lp,
                    vec3 ld,
                    vec3 lightColor,
                    float lightSize, float falloff, float is_pointlight, float ambiance,
                    vec3 ms_comp);
vec3 fsPbrMultiscatterComp(vec3 specularColor, float perceptualRoughness, vec3 n, vec3 v);
// </FS:Trish>

#ifdef FS_FADE_IN
void fsFadeIn(); // fsFadeInF.glsl
#endif

// <FS:Trish> Cheap avatar alpha (fsavataralpha.cpp, FSRenderCheapAvatarAlpha): the per draw flag of the
// legacy alpha program (class2 alphaF.glsl, named for its first use there, particles), 0 for every other
// draw. Bit 2: cheap lighting, as alphaF takes it: one sun shadow tap, the sky probe alone and the four
// nearest local lights; fog as before. Uniform per draw: the branches are coherent.
uniform int fs_particle;
float fsSampleDirectionalShadowCheap(vec3 pos, vec3 norm); // shadowUtil.glsl
void fsSampleReflectionProbesCheap(inout vec3 ambenv, inout vec3 glossenv, vec3 pos, vec3 norm, float glossiness, vec3 amblit); // reflectionProbeF.glsl
// </FS:Trish>
// <FS:Trish> FSRenderAlphaFroxelLighting: the cheap tier's sun shadow and local lights from the froxel grid
#if defined(FS_VOLUMETRIC_FOG) && defined(FS_HEIGHT_FOG)
bool fsFroxelSurfaceLight(vec3 pos, out vec4 light); // fsHeightFogF.glsl
#endif
// The punctual lights' Lambert term for the grid's lights, which come without a direction: their scale, the
// diffuse BRDF's 1 / pi and about the average N.L over the side of a surface that faces them (0.5)
const float FS_FROXEL_LOCAL_PBR = PUNCTUAL_LIGHT_SCALE * 0.5 / 3.14159265;
// </FS:Trish>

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

    vec3 color = vec3(0,0,0);

    vec3  light_dir   = (sun_up_factor == 1) ? sun_dir : moon_dir;
    vec3  pos         = vary_position;


    vec4 basecolor = texture(diffuseMap, base_color_texcoord.xy).rgba;
    basecolor.rgb = srgb_to_linear(basecolor.rgb);

    vec3 col = vertex_color.rgb * basecolor.rgb;
    // <FS:Trish> FSRenderAlphaGlassScattering: how glass-like the fragment is (0: not), its roughness and its normal
    // map's tilt, for the hybrid OIT's split and the glass terms
#ifdef FS_GLASS_SCATTER
    float fs_glass_g = 0.0;
    float fs_glass_rough = 0.0;
    vec3 fs_glass_bend = vec3(0.0);
#endif
    // </FS:Trish>

#ifdef FOR_IMPOSTOR
    // Flat, unlit base colour -- the impostor bake wants ALBEDO, not a shaded result.
    //
    // An impostor is a G-buffer capture that gets replayed into the scene G-buffer and lit
    // once at composite time. Shading here and then handing that result over as albedo lights
    // it twice: sun, shadow, probe irradiance and fog all applied at bake, then applied again
    // to the billboard. deferred/alphaF has had a FOR_IMPOSTOR branch for exactly this
    // reason; the PBR and legacy-material alpha paths never got one, so they were the two
    // still double-lighting. Matches that branch: base colour times vertex colour, nothing
    // else, with coverage in alpha for the bake's premultiplied compositing.
    //
    // The material response is genuinely lost for blended surfaces in an impostor. It cannot
    // be kept: a G-buffer has one normal and one ORM per texel and blended layers have no
    // single value for either, which is why the flat path is the convention here.
    mirrorClip(vary_position);
    waterClip(pos);
#ifdef HAS_ALPHA_MASK
    if (basecolor.a < minimum_alpha)
    {
        discard;
    }
#endif
    frag_color = max(vec4(col, basecolor.a * vertex_color.a), vec4(0));
#else

#ifdef FS_HAIR
    // <FS:Trish> Hybrid OIT pass 3 writes depth only and keeps every fragment the alpha test keeps,
    // so it returns before the normal, ORM and emissive fetches. A uniform branch: derivatives
    // for the other passes are unaffected.
    if (fs_hair_pass == 3)
    {
        mirrorClip(vary_position);
        waterClip(pos);
#ifdef HAS_ALPHA_MASK
        if (basecolor.a < minimum_alpha)
        {
            discard;
        }
#endif
        frag_color = vec4(0.0);
        return;
    }
    // </FS:Trish>
#endif

    // <FS:Trish> FSRenderTextureCompress: a BC5 normal map holds x and y only, blue reads 0: z rebuilt there
    //vec3 vNt = texture(bumpMap, normal_texcoord.xy).xyz*2.0-1.0;
    vec3 fs_nt = texture(bumpMap, normal_texcoord.xy).xyz;
    vec3 vNt = fs_nt*2.0-1.0;
    if (fs_nt.z == 0.0)
    {
        vNt.z = sqrt(max(1.0 - dot(vNt.xy, vNt.xy), 0.0));
    }
    // </FS:Trish>
    float sign = vary_sign;
    vec3 vN = vary_normal;
    vec3 vT = vary_tangent.xyz;

    vec3 vB = sign * cross(vN, vT);
    vec3 norm = normalize( vNt.x * vT + vNt.y * vB + vNt.z * vN );

    // Held in a variable because the geometric normal below has to turn with it. Flipping only
    // the shading normal leaves the two pointing into opposite hemispheres on a back face, and
    // the horizon test reads that as a reflection fully underground.
    //
    // The tangent basis above is built from the raw vary_normal on purpose: mikktspace flips the
    // result, not the inputs.
    float facing = gl_FrontFacing ? 1.0 : -1.0;
    norm *= facing;

    vec3 orm = texture(specularMap, metallic_roughness_texcoord.xy).rgb; //orm is packed into "emissiveRect" to keep the data in linear color space

    float perceptualRoughness = orm.g * roughnessFactor;
    float metallic = orm.b * metallicFactor;
    float ao = orm.r;

    // The deferred path filters roughness once into the GBuffer; this one shades in place, so
    // it does the same correction against its own normal here.
#ifdef FS_SPECULAR_AA
    perceptualRoughness = fsSpecularAARoughness(perceptualRoughness, norm, vNt);
#else
    perceptualRoughness = filterSpecularRoughness(perceptualRoughness, norm);
#endif

    // <FS:Trish> FSRenderAlphaGlassScattering: PBR glass is smooth and non-metallic. Fully glass-like up to a
    // perceptual roughness of 0.6, not at all from 0.85 or from a metallic of 0.5 on; never the cheap avatar alpha.
#ifdef FS_GLASS_SCATTER
    if (fs_glass != 0 && fs_particle == 0)
    {
        fs_glass_g = (1.0 - smoothstep(0.6, 0.85, perceptualRoughness)) * (1.0 - smoothstep(0.3, 0.5, metallic));
        fs_glass_rough = perceptualRoughness;
        fs_glass_bend = norm - normalize(vary_normal) * facing;
    }
#endif
    // </FS:Trish>

    // emissiveColor is the emissive color factor from GLTF and is already in linear space
    // <FS:Trish> No emissive factor (the glTF default, 0, which most materials keep): the map's
    // fetch would be multiplied by 0, so it is skipped. The test is on a uniform, so every
    // fragment of the draw takes the same branch and the fetch's derivatives are intact.
    //vec3 colorEmissive = emissiveColor;
    //// emissiveMap here is a vanilla RGB texture encoded as sRGB, manually convert to linear
    //colorEmissive *= srgb_to_linear(texture(emissiveMap, emissive_texcoord.xy).rgb);
    vec3 colorEmissive = vec3(0.0);
    if (any(greaterThan(emissiveColor, vec3(0.0))))
    {
        // emissiveMap here is a vanilla RGB texture encoded as sRGB, manually convert to linear
        colorEmissive = emissiveColor * srgb_to_linear(texture(emissiveMap, emissive_texcoord.xy).rgb);
    }
    // </FS:Trish>

    // Clip and alpha-test once every mipmapped fetch is done (as pbropaqueF does) but before
    // the atmospherics and the shadow PCF, so rejected fragments -- masked foliage, the far
    // side of a mirror or the water plane -- stop paying for lighting they never output.
    mirrorClip(vary_position);
    waterClip(pos);
#ifdef HAS_ALPHA_MASK
    if (basecolor.a < minimum_alpha)
    {
        discard;
    }
#endif

#ifdef FS_HAIR
    // <FS:Trish> FSRenderAlphaGlassScattering: a glass-like fragment is fringe, whatever its alpha
    //if ((fs_hair_pass == 1 && basecolor.a * vertex_color.a < fs_hair_cut) || (fs_hair_pass == 2 && basecolor.a * vertex_color.a >= fs_hair_cut))
    bool fs_hair_core = basecolor.a * vertex_color.a >= fs_hair_cut;
#ifdef FS_GLASS_SCATTER
    fs_hair_core = fs_hair_core && !((fs_glass & 1) != 0 && fs_glass_g > 0.0);
#endif
    // FSRenderAlphaCorePrepass: 4, depth only, the core's fully opaque fragments
    //if ((fs_hair_pass == 1 && !fs_hair_core) || (fs_hair_pass == 2 && fs_hair_core))
    if ((fs_hair_pass == 1 && !fs_hair_core) || (fs_hair_pass == 2 && fs_hair_core) ||
        (fs_hair_pass == 4 && (!fs_hair_core || (fs_hair_opaque_at_cut == 0 && basecolor.a * vertex_color.a < 0.998))))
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
    fsVBOITSplat(basecolor.a * vertex_color.a);
    frag_color = vec4(0.0);
    fs_wboit_weight = vec4(0.0);
    return;
    // </FS:Trish>
#endif

    // <FS:Trish> Weather: snow and wetness on avatars, the alpha kept (a veil stays a veil, just whiter)
#ifdef FS_AVATAR_WEATHER
    float fs_av_cover;
    fs_avatar_weather(col, perceptualRoughness, metallic, colorEmissive, norm, vary_position, fs_av_uv, fs_av_slot, fs_avatar_weather_skin(), fs_av_cover);
#endif
    // </FS:Trish>

    bool fs_cheap = (fs_particle & 2) != 0; // <FS:Trish/> cheap avatar alpha
    // <FS:Trish>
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
    // </FS:Trish>
    // <FS:Trish> FSRenderAlphaFroxelLighting: the cheap tier within the froxel grid's range takes the sun's
    // visibility (a) and the local lights' irradiance (rgb) from it
    vec4 fs_froxel = vec4(0.0, 0.0, 0.0, 1.0);
    bool fs_froxel_lit = false;
#if defined(FS_VOLUMETRIC_FOG) && defined(FS_HEIGHT_FOG)
    if (fs_cheap)
    {
        fs_froxel_lit = fsFroxelSurfaceLight(pos.xyz, fs_froxel);
    }
#endif
    // </FS:Trish>

    float scol = 1.0;
    vec3 sunlit;
    vec3 amblit;
    vec3 additive;
    vec3 atten;
    // <FS:Trish> Weather: the sky's sunlight and its ambient before the normal's part kept for the haze below, which
    // lights itself from them instead of working the sky's light out a second time (fsWeatherHazeLightFrom)
#ifdef FS_WEATHER
    vec3 fs_amb_srgb;
    fsCalcAtmosphericVarsLinear(pos.xyz, norm, light_dir, sunlit, amblit, additive, atten, fs_amb_srgb);
    vec3 fs_sky_sunlit = sunlit;
#else
    calcAtmosphericVarsLinear(pos.xyz, norm, light_dir, sunlit, amblit, additive, atten);
#endif
    // </FS:Trish>
    if (classic_mode > 0)
        sunlit *= 1.35;
    vec3 sunlit_linear = sunlit;

    // <FS:Trish> The screen position from the window position: vary_fragcoord is clip space with z
    // in place of w, about twice too far out at 1 m. It feeds the sun shadow's jitter and the
    // screen-space reflection's edge fade and start. materialF already does this.
    //vec2 frag = vary_fragcoord.xy/vary_fragcoord.z*0.5+0.5;
    vec2 frag = gl_FragCoord.xy / screen_res;
    // </FS:Trish>

#ifdef HAS_SUN_SHADOW
    // <FS:Trish> pbrBaseLight multiplies scol by N.L (clamped to 0), so it doesn't matter facing away from the light
    //scol = sampleDirectionalShadow(pos.xyz, norm.xyz, frag);
    if (fs_froxel_lit)
    {
        scol = fs_froxel.a;     // the grid's sun visibility (FSRenderAlphaFroxelLighting)
    }
    else if (dot(norm.xyz, light_dir) > 0.0)
    {
        //scol = sampleDirectionalShadow(pos.xyz, norm.xyz, frag);
        scol = fs_cheap ? fsSampleDirectionalShadowCheap(pos.xyz, norm.xyz) : sampleDirectionalShadow(pos.xyz, norm.xyz, frag); // cheap avatar alpha: one tap
    }
    // </FS:Trish>
#endif

    // PBR IBL
    float gloss      = 1.0 - perceptualRoughness;
    vec3  irradiance = amblit;
    vec3  radiance  = vec3(0);
    // frag, not a rescaled vary_position: the tc argument is a screen UV. It reaches
    // tapScreenSpaceReflection, where it drives the screen-edge vignette and the per-pixel
    // ray jitter, and vary_position is an eye-space metre offset -- outside [0,1] for all but
    // a sliver of the frame, so the vignette never fades and the jitter stops decorrelating.
    // <FS:Trish> Cheap avatar alpha: the sky probe alone, no walk over the probes, no screen-space reflection
    //sampleReflectionProbes(irradiance, radiance, frag, pos.xyz, norm.xyz, gloss, true, amblit);
    if (fs_cheap)
    {
        fsSampleReflectionProbesCheap(irradiance, radiance, pos.xyz, norm.xyz, gloss, amblit);
    }
    else
    {
        sampleReflectionProbes(irradiance, radiance, frag, pos.xyz, norm.xyz, gloss, true, amblit);
    }
    // </FS:Trish>

    // A normal map can aim the reflection below the surface it sits on, where the probe happily
    // returns radiance arriving through the geometry. vary_normal is the untouched interpolated
    // vertex normal, so it is the geometric horizon to test against -- the deferred path has no
    // equivalent, because the GBuffer only ever stored the perturbed normal.
    // <FS:Trish> FSRenderHorizonCone: the reflection's whole lobe, not only its axis
    //radiance *= horizonOcclusion(reflect(normalize(pos.xyz), norm.xyz), vary_normal * facing);
    radiance *= fsHorizonOcclusion(reflect(normalize(pos.xyz), norm.xyz), norm.xyz, vary_normal * facing, perceptualRoughness);
    // </FS:Trish>

    vec3 diffuseColor = vec3(0.0);
    vec3 specularColor = vec3(0.0);
    calcDiffuseSpecular(col.rgb, metallic, diffuseColor, specularColor);

    vec3 v = -normalize(pos.xyz);

    // The material's occlusion alone: the SSAO buffer is built from the opaque depth pass, so it
    // describes the surface behind this one, not this one.
    color = pbrBaseLight(diffuseColor, specularColor, metallic, v, norm.xyz, perceptualRoughness, light_dir, sunlit_linear, scol, radiance, irradiance, colorEmissive, ao, additive, atten);

    vec3 light = vec3(0);

    // Punctual lights
// <FS:Trish> A slot without a light (black, see LLPipeline::setupHWLights) adds exactly nothing:
// skip it. The test is on a uniform, so every fragment takes the same branch.
//#define LIGHT_LOOP(i) light += pbrCalcPointLightOrSpotLight(diffuseColor, specularColor, perceptualRoughness, metallic, norm.xyz, pos.xyz, v, light_position[i].xyz, light_direction[i].xyz, light_diffuse[i].rgb, light_deferred_attenuation[i].x, light_deferred_attenuation[i].y, light_attenuation[i].z, light_attenuation[i].w);
// The pixel's multiple-scattering factor (FSRenderMultiscatter) once, not a LUT fetch per slot
//#define LIGHT_LOOP(i) if (any(notEqual(light_diffuse[i], vec3(0.0)))) { light += pbrCalcPointLightOrSpotLight(diffuseColor, specularColor, perceptualRoughness, metallic, norm.xyz, pos.xyz, v, light_position[i].xyz, light_direction[i].xyz, light_diffuse[i].rgb, light_deferred_attenuation[i].x, light_deferred_attenuation[i].y, light_attenuation[i].z, light_attenuation[i].w); }
    vec3 fs_ms_comp = fsPbrMultiscatterComp(specularColor, perceptualRoughness, norm.xyz, v);
#define LIGHT_LOOP(i) if (any(notEqual(light_diffuse[i], vec3(0.0)))) { light += pbrCalcPointLightOrSpotLight(diffuseColor, specularColor, perceptualRoughness, metallic, norm.xyz, pos.xyz, v, light_position[i].xyz, light_direction[i].xyz, light_diffuse[i].rgb, light_deferred_attenuation[i].x, light_deferred_attenuation[i].y, light_attenuation[i].z, light_attenuation[i].w, fs_ms_comp); }
// </FS:Trish>

    // <FS:Trish> FSRenderAlphaFroxelLighting: the grid's local light (diffuse only) in place of the loop
    //LIGHT_LOOP(1)
    //LIGHT_LOOP(2)
    //LIGHT_LOOP(3)
    //LIGHT_LOOP(4)
    if (fs_froxel_lit)
    {
        light = diffuseColor * fs_froxel.rgb * FS_FROXEL_LOCAL_PBR;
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

    color.rgb += light.rgb;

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

    float a = basecolor.a*vertex_color.a;
    float final_scale = 1;
    if (classic_mode > 0)
        final_scale = 1.1;
    // Scrubbed the same way softenLightF scrubs the opaque result. max() alone does not do it:
    // it passes an infinity through unchanged, and its answer for a NaN is undefined. This path
    // runs the same unbounded punctual lobe the opaque one does, so it can produce the same
    // values -- and whatever it writes goes on to the bloom pyramid.
    // <FS:Trish> clamp() of a NaN is as undefined as max(): scrubbed first (finite values unchanged),
    // and a NaN alpha counts as clear, so neither reaches the sorted blend or the WBOIT sums
    //frag_color = max(vec4(clampHDRRange(color.rgb * final_scale), a), vec4(0));
    frag_color = max(vec4(clampHDRRange(fsScrubNaN(color.rgb * final_scale)), isnan(a) ? 0.0 : a), vec4(0));
    // </FS:Trish>
    // <ID:VolumetricClouds>
#if defined(ID_VOLUMETRIC_CLOUDS)
    frag_color.rgb = idApplyClouds(frag_color.rgb, pos.xyz, atmosFragLightingLinear(vec3(0.0), additive, atten), atten.r);
#endif
    // </ID:VolumetricClouds>
#endif // FOR_IMPOSTOR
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
            wboit_a = fsGlassTerms(wboit_a, fs_glass_g, col, fs_glass_bend, fs_glass_rough, fs_glass_out, fs_glass_offset);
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
}

#else

uniform sampler2D diffuseMap;  //always in sRGB space
uniform sampler2D emissiveMap;

uniform vec3 emissiveColor;

out vec4 frag_color;

in vec3 vary_position;

in vec2 base_color_texcoord;
in vec2 emissive_texcoord;

in vec4 vertex_color;

#ifdef HAS_ALPHA_MASK
uniform float minimum_alpha; // PBR alphaMode: MASK, See: mAlphaCutoff, setAlphaCutoff()
#endif

vec3 srgb_to_linear(vec3 c);
vec3 linear_to_srgb(vec3 c);


void main()
{
    vec3 color = vec3(0,0,0);

    vec3  pos         = vary_position;

    vec4 basecolor = texture(diffuseMap, base_color_texcoord.xy).rgba;
    basecolor.rgb = srgb_to_linear(basecolor.rgb);
#ifdef HAS_ALPHA_MASK
    if (basecolor.a < minimum_alpha)
    {
        discard;
    }
#endif

    color = vertex_color.rgb * basecolor.rgb;

    // emissiveColor is the emissive color factor from GLTF and is already in linear space
    // <FS:Trish> No emissive factor: no fetch, as in the deferred path above
    //vec3 colorEmissive = emissiveColor;
    //// emissiveMap here is a vanilla RGB texture encoded as sRGB, manually convert to linear
    //colorEmissive *= srgb_to_linear(texture(emissiveMap, emissive_texcoord.xy).rgb);
    vec3 colorEmissive = vec3(0.0);
    if (any(greaterThan(emissiveColor, vec3(0.0))))
    {
        // emissiveMap here is a vanilla RGB texture encoded as sRGB, manually convert to linear
        colorEmissive = emissiveColor * srgb_to_linear(texture(emissiveMap, emissive_texcoord.xy).rgb);
    }
    // </FS:Trish>


    float a = basecolor.a*vertex_color.a;
    color += colorEmissive;

    color = linear_to_srgb(color);
    frag_color = max(vec4(color.rgb,a), vec4(0));
}

#endif
