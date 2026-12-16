/**
 * @file class3/deferred/softenLightF.glsl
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

// <FS:Trish> FSPerfTiledSoftenLight (fstiledsoften.cpp): the builds for one class of screen tile leave out the
// code no pixel of their tiles reaches, decided per tile from the g-buffer flag main() branches on
// (fsTiledSoftenClassifyC.glsl). Every pixel still takes its own branch, with the same code.
//  FS_TILE_SKY:       every pixel is HDRI or WindLight sky, which copies its stored colour
//  FS_TILE_NO_PBR:    no pixel is PBR
//  FS_TILE_NO_LEGACY: no pixel takes the legacy branch
//  FS_TILE_NO_SKIN:   no pixel is an avatar surface, so the skin weight is 0 everywhere
#ifdef FS_TILE_SKY
// the sky branches read none of these: they only add 0 or change values those branches don't read
#undef FS_FOLIAGE
#undef FS_WATER_CAUSTICS
#undef FS_LIGHT_CAUSTICS
#undef FS_WET_SHORE
#undef FS_INDIRECT
#undef FS_AVATAR_OCCLUSION
#undef FS_COLORED_SHADOW
#define FS_TILE_NO_PBR 1
#define FS_TILE_NO_LEGACY 1
#define FS_TILE_NO_SKIN 1
#endif
#ifdef FS_TILE_NO_SKIN
#undef FS_SKIN_LIGHTING
#undef FS_SKIN_SHEEN
#undef FS_SKIN_WARM_SHADOWS
#undef FS_SKIN_DUAL_SPEC
#endif
// </FS:Trish>

#define FLT_MAX 3.402823466e+38

out vec4 frag_color;

const float M_PI = 3.14159265;

#if defined(HAS_SUN_SHADOW) || defined(HAS_SSAO)
uniform sampler2D lightMap;
#endif

uniform float blur_size;
uniform float blur_fidelity;

#if defined(HAS_SSAO)
uniform float ssao_irradiance_scale;
uniform float ssao_irradiance_max;
#endif

// Inputs
uniform vec4 clipPlane;
uniform mat3 env_mat;
uniform mat3  ssao_effect_mat;
uniform vec3 sun_dir;
uniform vec3 moon_dir;
uniform int  sun_up_factor;
uniform int classic_mode;

in vec2 vary_fragcoord;

uniform mat4 inv_proj;
uniform vec2 screen_res;

vec4 getNorm(vec2 pos_screen);
vec4 getPositionWithDepth(vec2 pos_screen, float depth);

// <FS:Trish> The out parameters named in the definition's order (atmosphericsFuncs.glsl): the calls
// pass them by position, and the swapped names would mislead the next caller
//void calcAtmosphericVarsLinear(vec3 inPositionEye, vec3 norm, vec3 light_dir, out vec3 sunlit, out vec3 amblit, out vec3 atten, out vec3 additive);
void calcAtmosphericVarsLinear(vec3 inPositionEye, vec3 norm, vec3 light_dir, out vec3 sunlit, out vec3 amblit, out vec3 additive, out vec3 atten);
// </FS:Trish>
// <FS:Trish> Weather: the lying snow's ambient for its own normal (atmosphericsFuncs.glsl)
void fsCalcAtmosphericVarsLinear(vec3 inPositionEye, vec3 norm, vec3 light_dir, out vec3 sunlit, out vec3 amblit, out vec3 additive, out vec3 atten, out vec3 amb_srgb);
vec3 fsAmblitLinear(vec3 amb_srgb, vec3 norm, vec3 light_dir);
// </FS:Trish>
vec3  atmosFragLightingLinear(vec3 l, vec3 additive, vec3 atten);
vec3  scaleSoftClipFragLinear(vec3 l);

// reflection probe interface
void sampleReflectionProbes(inout vec3 ambenv, inout vec3 glossenv,
    vec2 tc, vec3 pos, vec3 norm, float glossiness, bool transparent, vec3 amblit_linear);
void sampleReflectionProbesLegacy(inout vec3 ambenv, inout vec3 glossenv, inout vec3 legacyenv,
        vec2 tc, vec3 pos, vec3 norm, float glossiness, float envIntensity, bool transparent, vec3 amblit_linear);
void applyGlossEnv(inout vec3 color, vec3 glossenv, vec4 spec, vec3 pos, vec3 norm);
void applyLegacyEnv(inout vec3 color, vec3 legacyenv, vec4 spec, vec3 pos, vec3 norm, float envIntensity);
// <FS:Trish> The environment reflection alone, for fully fullbright legacy pixels (reflectionProbeF.glsl)
void fsSampleReflectionProbesLegacyEnv(inout vec3 legacyenv, vec2 tc, vec3 pos, vec3 norm, float envIntensity);
// </FS:Trish>
float getDepth(vec2 pos_screen);

#if defined(FS_COLORED_SHADOW)
vec3 fsColoredShadowTransmittance(vec3 pos); // fsColoredShadowF.glsl: sunlight through translucent casters
#endif

vec3 linear_to_srgb(vec3 c);
float unpackRoughness(vec2 p);
vec3 srgb_to_linear(vec3 c);

uniform vec4 waterPlane;

#ifdef FS_WATER_CAUSTICS
float fsWaterCaustics(vec3 pos, vec3 norm, vec3 light_dir, vec4 water_plane);
#endif
// <FS:Trish> FSRenderLightCaustics: sunlight reflected onto surfaces by smooth ones near them, as irradiance in units
// of the sun's (fslightcaustics.cpp), half size
#ifdef FS_LIGHT_CAUSTICS
uniform sampler2D fs_light_caustics;
uniform float fs_lc_strength;           // 0: nothing this frame
#endif
// </FS:Trish>
#ifdef FS_FOLIAGE
uniform float fs_foliage; // strength of the sunlight seen through backlit leaves, 0 off
#endif
#ifdef FS_WET_SHORE
float fsWetShore(vec3 pos, vec3 norm, vec4 water_plane);
#endif
// <FS:Trish> Weather: the rain on the ground and the lying snow or sand. The weather pass (fsSnowPassF.glsl,
// fssnowpass.cpp) works the material change out once per pixel before the lighting, for this pass and every local light
// pass alike; this pass applies it from the pass's layer (fsWeatherLayerF.glsl: fs_wx_on 0 reads nothing), the rain
// under the shore's wetness as before and the cover over both. Only while the weather is loaded (FS_WEATHER, set while
// FSWeather::loaded(): on, kept ready or held by RLV); without it none of this is compiled and the pass costs what it
// did before. fs_snow_surface, the surface under the pixel, stays here for the lightning flash's roof test.
uniform mat4 fs_rain_inv_view;  // eye space to agent space
#ifdef FS_WEATHER
// the same struct as in fsWeatherLayerF.glsl, member for member (shader files share no headers): change them together
struct FSWeatherTexel { float cover; float puddle; float wet; float crest; vec3 n; vec3 color; float rough; };
bool fs_wx_fetch(vec2 tc, out FSWeatherTexel t);
void fs_wx_rain(FSWeatherTexel t, inout vec3 base, inout float rough, inout float metal);
void fs_wx_cover(FSWeatherTexel t, inout vec3 base, inout float rough, inout float metal);
float fs_wx_normal_weight(FSWeatherTexel t);
void fs_wx_normal(FSWeatherTexel t, inout vec3 n);
// Light bounced off lying snow (fs_bind_rain_ground): a fill from below on surfaces facing sideways and down, the snow's
// share around the camera times its albedo times how much sun and sky reach it; 0 with no snow (nothing read)
uniform float fs_snow_bounce;   // the snow cover around the camera times its albedo, 0..1
uniform vec3 fs_wx_up;          // agent space up, in eye space
#endif
void fs_snow_derivs(vec3 pos);
void fs_snow_surface(vec3 pos, GBufferInfo gb, out vec3 pos_agent, out vec3 rain_geo_n, out vec3 snow_geo_n, out bool foliage, out bool deep);
// </FS:Trish>
// <FS:Trish> Weather: thunder, the lightning flash (pipeline.cpp fs_bind_flash). A runtime branch on w: 0 reads nothing.
#ifdef FS_WEATHER
uniform vec4 fs_flash;        // xyz toward the strike's glow (eye space, unit), w strength, 0 none
#else
#define fs_flash vec4(0.0)
#endif
uniform vec3 fs_flash_color;
float fs_sheltered(vec3 pos_agent); // fsShelterF.glsl, the roof map fs_bind_rain_ground binds
// </FS:Trish>
// <FS:Trish> Weather: dust. The share of the sunlight a sandstorm takes away, per colour (more blue than red, so what
// is left is warmer); 0 unless dust blows (fs_bind_rain_ground), so unbound it leaves the light as it was.
#ifdef FS_WEATHER
uniform vec3 fs_weather_sun_dim;
#endif
// </FS:Trish>
// <FS:Trish> Weather: light bounced off lying snow, as irradiance on a surface of normal n at pos (both eye space): the
// share of its view the ground fills, (1 - n.up) / 2 (none facing up, all facing straight down), times the light on the
// snow (the sun on it at its height, sun_scale as this pass's model scales the sun, and the sky's ambient), times the
// cover around the camera and its albedo (fs_snow_bounce, 0 with no snow: nothing is read). Under a roof (the roof map, a
// point half a metre out from the surface) none. No extra pass: one roof map test on the pixels it reaches.
#ifdef FS_WEATHER
vec3 fs_snow_bounce_light(vec3 pos, vec3 n, vec3 light_dir, vec3 sunlit, float sun_scale, vec3 amblit)
{
    if (fs_snow_bounce <= 0.0)
    {
        return vec3(0.0);
    }
    float down = 0.5 * (1.0 - dot(n, fs_wx_up));
    if (down <= 0.02)
    {
        return vec3(0.0);
    }
    vec3 pos_agent = (fs_rain_inv_view * vec4(pos, 1.0)).xyz + mat3(fs_rain_inv_view) * n * 0.5;
    float open = 1.0 - fs_sheltered(pos_agent);
    vec3 on_snow = sunlit * (sun_scale * max(dot(light_dir, fs_wx_up), 0.0)) + amblit;
    return on_snow * (fs_snow_bounce * down * open);
}
#endif
// </FS:Trish>
// <FS:Trish> FSPerfTiledClusteredLights: the tile class builds that also light the clustered point lights
// (fsClusteredLightUtilF.glsl, fstiledsoften.cpp) in place of their separate pass
#ifdef FS_TILED_CLUSTERED
uniform int fs_cl_classic; // the light passes' classic mode, set apart from this program's own classic_mode
vec3 fsClusteredLightPixel(vec2 tc, float depth, vec3 pos, GBufferInfo gb, int classic);
#endif
// </FS:Trish>
// <FS:Trish> Avatar skin lighting (fsSkinUtil.glsl)
#ifdef FS_SKIN_LIGHTING
float fsSkinWeightGB(GBufferInfo gb, vec2 tc);

// The sun's light per unit of specular BRDF on this pixel, N.L and shadow included, the way
// pbrBaseLight applies it in the mode the sky is in
vec3 fsSkinSunScale(float nl, float scol, vec3 sunlit, float micro)
{
    nl = clamp(nl, 0.0, 1.0);
    if (classic_mode > 0)
    {
        return srgb_to_linear(linear_to_srgb(vec3(min(pow(nl, 1.2), scol))) * sunlit * 0.7) * (M_PI * scol * micro);
    }
    return sunlit * (PUNCTUAL_LIGHT_SCALE * nl * scol * micro);
}
#endif
#ifdef FS_SKIN_SHEEN
vec3 fsSkinSheenColor(vec3 albedo);
float fsSkinSheenBRDF(vec3 n, vec3 v, vec3 l);
float fsSkinSheenRim(float nv);
#endif
#ifdef FS_SKIN_WARM_SHADOWS
vec3 fsSkinWarmVisibility(vec3 v, float w);
vec3 gtaoMultiBounce(float visibility, vec3 albedo);
#endif
#ifdef FS_SKIN_DUAL_SPEC
vec3 fsSkinGGX(vec3 n, vec3 v, vec3 l, float perceptualRoughness, vec3 f0);
vec3 fsSkinDualLobe(vec3 n, vec3 v, vec3 l, float perceptualRoughness);
float fsSkinLegacyRoughness(vec4 spec);
float sunDiscRoughness(float perceptualRoughness);
#endif
// </FS:Trish>

// <FS:Trish> Soft occlusion around avatars (fsAvatarOcclusionF.glsl, FSRenderAvatarOcclusion)
#ifdef FS_AVATAR_OCCLUSION
float fsAvatarOcclusion(vec3 pos, vec3 n);
#endif
// </FS:Trish>

uniform int cube_snapshot;

uniform float sky_hdr_scale;

#ifdef FS_INDIRECT
void sampleReflectionProbesFS(inout vec3 ambenv, inout vec3 glossenv,
        vec2 tc, vec3 pos, vec3 norm, vec3 amb_norm, float glossiness, vec3 amblit);
void sampleReflectionProbesLegacyFS(inout vec3 ambenv, inout vec3 glossenv, inout vec3 legacyenv,
        vec2 tc, vec3 pos, vec3 norm, vec3 amb_norm, float glossiness, float envIntensity, vec3 amblit);
#endif

#ifdef FS_INDIRECT
// Bent normals and one bounce of screen-space indirect light (FSRenderBentNormals,
// FSRenderSSGI), found at half resolution beforehand (fsIndirectHalfF.glsl) and blended with the
// last frames (fsIndirectTemporalF.glsl). Texel t holds full-resolution pixel 2t:
//  fs_indirect_gi:   rgb the light bouncing in from nearby surfaces, a the view depth
//  fs_indirect_bent: xyz how far the open directions lean away from the normal (view space),
//                    a the view depth
// Each pixel blends the 2x2 texels around it by distance and by how close their depth is to its
// own, so neither bleeds across a silhouette.
uniform sampler2D fs_indirect_gi;
uniform sampler2D fs_indirect_bent;
uniform vec4 fs_indirect_params;    // x: indirect light strength (0: off), y: bent normal strength (0: off)

void fsIndirectUpsample(vec3 pos, out vec3 gi, out vec3 bend)
{
    gi = vec3(0);
    bend = vec3(0);
    if (cube_snapshot != 0)
    {
        return; // probe captures: the pass does not run for them
    }
    ivec2 hi_max = textureSize(fs_indirect_gi, 0) - 1;
    vec2 c = (gl_FragCoord.xy - 0.5) * 0.5;
    vec2 base_f = floor(c);
    vec2 f = c - base_f;
    ivec2 base = ivec2(base_f);

    float z = max(-pos.z, 1e-4);
    float inv_tol = 1.0 / (0.01 + 0.02 * z);

    vec3 sum_gi = vec3(0);
    vec3 sum_bend = vec3(0);
    float sum_w = 0.0;
    float best_rel = 1e30;
    for (int i = 0; i < 4; ++i)
    {
        ivec2 o = ivec2(i & 1, i >> 1);
        ivec2 t = clamp(base + o, ivec2(0), hi_max);
        vec4 g = texelFetch(fs_indirect_gi, t, 0);
        if (g.a <= 0.0)
        {
            continue; // sky under that texel
        }
        vec4 b = texelFetch(fs_indirect_bent, t, 0);
        float rel = abs(g.a - z) * inv_tol;
        vec2 tent = mix(vec2(1.0) - f, f, vec2(o));
        float w = tent.x * tent.y / (1.0 + rel * rel * 4.0);
        sum_gi += w * g.rgb;
        sum_bend += w * b.xyz;
        sum_w += w;
        if (rel < best_rel)
        {
            best_rel = rel;
            gi = g.rgb;
            bend = b.xyz;
        }
    }
    if (sum_w > 1e-4)
    {
        gi = sum_gi / sum_w;
        bend = sum_bend / sum_w;
    }
    gi *= fs_indirect_params.x;
    bend *= fs_indirect_params.y;
}
#endif

void calcHalfVectors(vec3 lv, vec3 n, vec3 v, out vec3 h, out vec3 l, out float nh, out float nl, out float nv, out float vh, out float lightDist);
float blinnPhongLobe(float nh, float glossiness);
void calcDiffuseSpecular(vec3 baseColor, float metallic, inout vec3 diffuseColor, inout vec3 specularColor);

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
                  vec3 atten,
                  // <FS:Trish> The reflection's own visibility (deferredUtil.glsl pbrIbl)
                  //float micro);
                  float micro,
                  float specAo);
                  // </FS:Trish>

GBufferInfo getGBuffer(vec2 screenpos);
float horizonOcclusion(vec3 r, vec3 geometricNormal);
float fsHorizonOcclusion(vec3 r, vec3 n_m, vec3 n_v, float perceptual_roughness); // <FS:Trish/> FSRenderHorizonCone (deferredUtil.glsl)
float fsSpecularOcclusion(float ao, float nv, float perceptualRoughness); // deferredUtil.glsl
float fsMicroShadow(float nl, float ao);
vec3 clampHDRRange(vec3 color);

void adjustIrradiance(inout vec3 irradiance, float ambocc)
{
    // use sky settings ambient or irradiance map sample, whichever is brighter
    //irradiance = max(amblit_linear, irradiance);

#if defined(HAS_SSAO)
    irradiance = mix(ssao_effect_mat * min(irradiance.rgb*ssao_irradiance_scale, vec3(ssao_irradiance_max)), irradiance.rgb, ambocc);
#endif
}

// The screen-space occlusion as a scalar visibility, on the response curve adjustIrradiance
// gives the diffuse lobe.
//
// The diffuse path spends this buffer through ssao_irradiance_scale and the value factor of
// ssao_effect_mat, which is what "SSAO strength" means to anyone turning those knobs. Handing
// the specular lobe the raw buffer instead left reflections at full occlusion however far down
// the strength was dialled -- one buffer, two different curves, and only one of them responding
// to the settings.
//
// The value factor is the matrix's row sum: it takes grey to grey scaled by exactly that, which
// is the whole of what it does to magnitude. Its other factor is saturation, which is chroma and
// has no place in a visibility scalar.
//
// ssao_irradiance_max is deliberately not folded in either. It bounds a radiometric quantity in
// the diffuse expression -- there is nothing for it to bound here, and the value it would have
// to be compared against is radiance rather than irradiance.
// <FS:Trish> FSRenderAOFullRange (0 to 1, 0 when off): how much of the light left at full
// occlusion the occlusion may take as well. The response above keeps about half of the ambient
// light and reflections however occluded a pixel is (ssao_irradiance_scale times the value
// factor), so the inside of a corner or a crease could never get darker than that.
uniform float fs_ao_full_range;

float fsAOFloor()
{
#if defined(HAS_SSAO)
    float value_factor = dot(ssao_effect_mat * vec3(1.0), vec3(1.0 / 3.0));
    return clamp(ssao_irradiance_scale * value_factor, 0.0, 1.0);
#else
    return 1.0;
#endif
}

// The full range visibility over the standard one, for the legacy diffuse ambient, which
// adjustIrradiance darkens on its own curve: 1 when off
float fsAORangeScale(float ambocc)
{
    float range = clamp(fs_ao_full_range, 0.0, 1.0);
    if (range <= 0.0)
    {
        return 1.0;
    }
    float occluded = fsAOFloor();
    return mix(occluded * (1.0 - range), 1.0, ambocc) / max(mix(occluded, 1.0, ambocc), 1e-3);
}
// </FS:Trish>

float ssaoVisibility(float ambocc)
{
#if defined(HAS_SSAO)
    // <FS:Trish> FSRenderAOFullRange
    //float value_factor = dot(ssao_effect_mat * vec3(1.0), vec3(1.0 / 3.0));
    //float occluded = clamp(ssao_irradiance_scale * value_factor, 0.0, 1.0);
    float occluded = fsAOFloor() * (1.0 - clamp(fs_ao_full_range, 0.0, 1.0));
    // </FS:Trish>
    return clamp(mix(occluded, 1.0, ambocc), 0.0, 1.0);
#else
    return 1.0;
#endif
}

void main()
{
    vec2  tc           = vary_fragcoord.xy;
    float depth        = getDepth(tc.xy);
    vec4  pos          = getPositionWithDepth(tc, depth);

    GBufferInfo gb = getGBuffer(tc);
    // <FS:Trish> How much of this pixel is avatar skin (fsSkinUtil.glsl), 0 elsewhere
#ifdef FS_SKIN_LIGHTING
    float fs_skin = fsSkinWeightGB(gb, tc);
#endif
    // </FS:Trish>

    vec3 colorEmissive = gb.emissive.rgb;
    float envIntensity = gb.envIntensity;
    vec3  light_dir   = (sun_up_factor == 1) ? sun_dir : moon_dir;

    vec4 baseColor     = gb.albedo;
    vec4 spec        = gb.specular; // NOTE: PBR linear Emissive

#if defined(HAS_SUN_SHADOW) || defined(HAS_SSAO)
    vec2 scol_ambocc = texture(lightMap, vary_fragcoord.xy).rg;
#endif

#if defined(HAS_SUN_SHADOW)
    float scol       = max(scol_ambocc.r, baseColor.a);
#else
    float scol = 1.0;
#endif
#if defined(HAS_SSAO)
    float ambocc     = scol_ambocc.g;
#else
    float ambocc = 1.0;
#endif

    vec3  color = vec3(0);
    float bloom = 0.0;

    vec3 sunlit = vec3(0);
    vec3 amblit = vec3(0);
    vec3 additive = vec3(0);
    vec3 atten = vec3(1);
    vec3 fs_amb_srgb = vec3(0); // <FS:Trish/> Weather: the ambient before the normal, for the lying snow's own

    // The HDRI and WindLight sky branches below copy a stored colour and read none of the
    // atmospheric terms, so skip the per-fragment sky model for them. Sky is routinely a large
    // share of the screen, and the precedence here matches the branch order below.
    bool is_pbr = GET_GBUFFER_FLAG(gb.gbufferFlag, GBUFFER_FLAG_HAS_PBR);
    // <FS:Trish> FSPerfTiledSoftenLight: what the flag gives on every pixel of this build's tiles
#ifdef FS_TILE_NO_PBR
    is_pbr = false;
#endif
    // </FS:Trish>
    bool needs_atmos = is_pbr ||
        !(GET_GBUFFER_FLAG(gb.gbufferFlag, GBUFFER_FLAG_HAS_HDRI) || GET_GBUFFER_FLAG(gb.gbufferFlag, GBUFFER_FLAG_SKIP_ATMOS));
#ifdef FS_TILE_SKY
    needs_atmos = false; // <FS:Trish/> FSPerfTiledSoftenLight: every pixel of these tiles is sky
#endif

    if (needs_atmos)
    {
        // <FS:Trish> Weather: and the ambient before the normal, for the lying snow's own
        //calcAtmosphericVarsLinear(pos.xyz, gb.normal, light_dir, sunlit, amblit, additive, atten);
        fsCalcAtmosphericVarsLinear(pos.xyz, gb.normal, light_dir, sunlit, amblit, additive, atten, fs_amb_srgb);
        // </FS:Trish>

        if (classic_mode > 0)
            sunlit *= 1.35;
    }

    vec3 sunlit_linear = sunlit;
#if defined(FS_COLORED_SHADOW)
    sunlit_linear *= fsColoredShadowTransmittance(pos.xyz);
#endif
    // <FS:Trish> Weather: a sandstorm's dust dims the sunlight and warms it (0 otherwise)
#ifdef FS_WEATHER
    sunlit_linear *= vec3(1.0) - fs_weather_sun_dim;
#endif
    // </FS:Trish>
    vec3 amblit_linear = amblit;

    // Backlit foliage: alpha masked surfaces (leaves, grass, flagged through FS_MASK_FLAG) are thin,
    // so with the sun behind them they glow with the light coming through. That is the case when
    // the sun and the eye are on opposite sides of the surface; the normal's sign does not matter,
    // as single sided leaves seen from behind keep their front normal. Strongest looking toward
    // the sun, under the leaf's own sun shadow so a leaf deep in the canopy stays dark.
    vec3 fs_leaf_light = vec3(0);
#ifdef FS_FOLIAGE
    if (fs_foliage > 0.0 &&
        (abs(gb.gbufferFlag - (GBUFFER_FLAG_HAS_ATMOS - 0.05)) < 0.02 || abs(gb.gbufferFlag - (GBUFFER_FLAG_HAS_PBR - 0.05)) < 0.02))
    {
        vec3 to_eye = -normalize(pos.xyz);
        float nl = dot(gb.normal, light_dir);
        float nv = dot(gb.normal, to_eye);
        float through = nl * nv < 0.0 ? abs(nl) : 0.0;
        // <FS:Trish> The fourth power as two squarings, not a pow
        //float toward_sun = pow(max(dot(-to_eye, light_dir), 0.0), 4.0);
        float toward_sun = max(dot(-to_eye, light_dir), 0.0);
        toward_sun *= toward_sun;
        toward_sun *= toward_sun;
        // </FS:Trish>
        fs_leaf_light = sunlit_linear * (scol * through * mix(0.35, 1.0, toward_sun) * fs_foliage);
    }
#endif

#ifdef FS_LIGHT_CAUSTICS
    // <FS:Trish> Sunlight reflected onto this surface by smooth surfaces near it, on its diffuse albedo. Not under its
    // own sun shadow: the light comes from the reflector, whose shadow the splat already took.
    vec3 fs_light_caustic = vec3(0);
    if (needs_atmos && fs_lc_strength > 0.0)
    {
        vec3 fs_lc = texture(fs_light_caustics, tc).rgb;
        if (fs_lc.r + fs_lc.g + fs_lc.b > 0.0)
        {
            vec3 fs_albedo = is_pbr ? baseColor.rgb * (1.0 - spec.b) : srgb_to_linear(baseColor.rgb) * (1.0 - baseColor.a);
            fs_light_caustic = fs_lc * fs_lc_strength * sunlit_linear * fs_albedo;
        }
    }
    // </FS:Trish>
#endif

#ifdef FS_WATER_CAUSTICS
    // Sunlight focused by the waves onto surfaces under the water, on the diffuse albedo and
    // under the same sun shadow (fsCausticsF.glsl). Taken before the branches below modify scol.
    vec3 fs_caustics = vec3(0);
    // <FS:Trish> Not under a full sun shadow, where the pattern would be multiplied by 0
    //if (needs_atmos)
    if (needs_atmos && scol > 0.0)
    // </FS:Trish>
    {
        // <FS:Trish> The albedo only where the pattern is not 0, which is everywhere above the
        // water: the legacy albedo's sRGB decode was taken on every lit pixel to be multiplied by 0
        //vec3 fs_albedo = is_pbr ? baseColor.rgb * (1.0 - spec.b) : srgb_to_linear(baseColor.rgb) * (1.0 - baseColor.a);
        //fs_caustics = fsWaterCaustics(pos.xyz, gb.normal, light_dir, waterPlane) * scol * sunlit_linear * fs_albedo;
        float fs_caustic = fsWaterCaustics(pos.xyz, gb.normal, light_dir, waterPlane);
        if (fs_caustic != 0.0)
        {
            vec3 fs_albedo = is_pbr ? baseColor.rgb * (1.0 - spec.b) : srgb_to_linear(baseColor.rgb) * (1.0 - baseColor.a);
            fs_caustics = fs_caustic * scol * sunlit_linear * fs_albedo;
        }
        // </FS:Trish>
    }
#endif

    // Wet shoreline band (fsWetShoreF.glsl): how wet the surface is, applied to the material in
    // the branches below before any lighting, so every term sees the wet surface
    float fs_wet = 0.0;
#ifdef FS_WET_SHORE
    if (needs_atmos)
    {
        fs_wet = fsWetShore(pos.xyz, gb.normal, waterPlane);
    }
#endif

    // <FS:Trish> Weather: the weather pass's layer at this pixel (the rain and the lying cover, applied in the branches
    // below), and for the lightning flash's roof test where the surface is and which way it faces in agent space (the
    // geometric normal from the neighbouring pixels' depth, fs_snow_derivs, turned toward the camera). Taken here.
    bool fs_rain_on = false; // the flash's surface below was taken
    vec3 fs_rain_pos = vec3(0);
    vec3 fs_rain_geo_n = vec3(0, 0, 1);
#ifdef FS_WEATHER
    FSWeatherTexel fs_wx;
    bool fs_wx_any = false;
#endif
#ifndef FS_TILE_SKY
#ifdef FS_WEATHER
    fs_wx_any = fs_wx_fetch(tc, fs_wx);
#endif
    if (fs_flash.w > 0.0)
    {
        fs_rain_on = true;
        fs_snow_derivs(pos.xyz); // fsSnowCoverF.glsl: from the neighbouring depths, no screen derivatives
        vec3 fs_snow_geo_n; // the snow's surface (unused here)
        bool fs_snow_foliage;
        bool fs_snow_deep;
        fs_snow_surface(pos.xyz, gb, fs_rain_pos, fs_rain_geo_n, fs_snow_geo_n, fs_snow_foliage, fs_snow_deep);
    }
#endif
#ifdef FS_TILED_CLUSTERED
    GBufferInfo fs_cl_gb = gb; // the clustered lights' copy, before the weather changes it; the weather's material below
#endif
    // </FS:Trish>

    vec3  radiance  = vec3(0);

    // Firestorm inputs to the ambient and reflection terms below: the bent normal the
    // irradiance lobe looks along, and the bounced light
    vec3 fs_amb_norm = gb.normal;
    vec3 fs_gi = vec3(0);
    if (needs_atmos)
    {
#ifdef FS_INDIRECT
        vec3 fs_bend;
        fsIndirectUpsample(pos.xyz, fs_gi, fs_bend);
        // The bend was measured on the depth buffer's surface; added to the shading normal, it
        // keeps the normal map's detail and leans it the way the open sky is
        fs_amb_norm = normalize(gb.normal + fs_bend);
#endif
    }

    // <FS:Trish> Weather: thunder, what the flash lights (left at 0 for the sky and fullbright pixels)
    vec3 fs_flash_diffuse = vec3(0);
    vec3 fs_flash_f0 = vec3(0);
    float fs_flash_rough = 1.0;
    // </FS:Trish>

    if (is_pbr)
    {
        vec3 orm = spec.rgb;
        float perceptualRoughness = unpackRoughness(spec.ga);
        float metallic = orm.b;
        float ao = orm.r;

        // <FS:Trish> Weather: rain on the ground, on copies of the dry material (the weather pass's wetness and puddles)
        vec3 fs_rain_base = baseColor.rgb;
        float fs_rain_rough = perceptualRoughness;
        float fs_rain_metal = metallic;
#ifdef FS_WEATHER
        if (fs_wx_any)
        {
            fs_wx_rain(fs_wx, fs_rain_base, fs_rain_rough, fs_rain_metal);
        }
#endif
        // </FS:Trish>

        // Wet: water fills the pores, so porous (non-metal) surfaces darken, and the film on top
        // makes every surface smoother
        baseColor.rgb *= mix(1.0, 0.55, fs_wet * (1.0 - metallic));
        perceptualRoughness = mix(perceptualRoughness, min(perceptualRoughness, 0.15), fs_wet);

        // <FS:Trish> Weather: the wetter of the rain and the shore, never both darkenings
        baseColor.rgb = min(baseColor.rgb, fs_rain_base);
        perceptualRoughness = min(perceptualRoughness, fs_rain_rough);
        metallic = fs_rain_metal;
        // </FS:Trish>
        // <FS:Trish> Weather: the lying cover over the wet material, hiding wetness and puddles by its cover. The cover's
        // detail and the puddles turn gb.normal; the ambient lobe follows it, and under the cover the ambient light too.
#ifdef FS_WEATHER
        if (fs_wx_any)
        {
            float fs_snow = fs_wx.cover;
            fs_wx_cover(fs_wx, baseColor.rgb, perceptualRoughness, metallic);
            fs_wx_normal(fs_wx, gb.normal);
            fs_amb_norm = normalize(mix(fs_amb_norm, gb.normal, fs_wx_normal_weight(fs_wx)));
            if (fs_snow > 0.0)
            {
                amblit_linear = mix(amblit_linear, fsAmblitLinear(fs_amb_srgb, gb.normal, light_dir), fs_snow);
                ao = mix(ao, 1.0, fs_snow); // the snow fills the material's crevices: their occlusion goes under it
                // its emissive goes under the snow too: an emissive map (often the base colour, glow or not) drew the
                // floor's own pattern over the cover; the layer writes none (fsDeepSnowF.glsl)
                colorEmissive *= 1.0 - fs_snow;
            }
#ifdef FS_TILED_CLUSTERED
            // the merged clustered lights light this wet or covered material, not the bare G-buffer
            fs_cl_gb.albedo.rgb = baseColor.rgb;
            fs_cl_gb.specular = vec4(ao, perceptualRoughness, metallic, 0.0); // ORM, roughness whole in green
            fs_cl_gb.normal = gb.normal;
#endif
        }
#endif
        // </FS:Trish>

        vec3  irradiance = amblit_linear;

        // PBR IBL
        float gloss      = 1.0 - perceptualRoughness;

#ifdef FS_INDIRECT
        sampleReflectionProbesFS(irradiance, radiance, tc, pos.xyz, gb.normal, fs_amb_norm, gloss, amblit_linear);
#else
        sampleReflectionProbes(irradiance, radiance, tc, pos.xyz, gb.normal, gloss, false, amblit_linear);
#endif

        // A normal map can aim the reflection below the surface it sits on, where the probe
        // returns radiance arriving through the geometry. The forward path tests against
        // vary_normal; here the geometric normal comes out of the GBuffer channel that used to
        // hold environment intensity.
        // <FS:Trish> FSRenderHorizonCone: the reflection's whole lobe, not only its axis
        //radiance *= horizonOcclusion(reflect(normalize(pos.xyz), gb.normal), gb.geoNormal);
        radiance *= fsHorizonOcclusion(reflect(normalize(pos.xyz), gb.normal), gb.normal, gb.geoNormal, perceptualRoughness);
        // </FS:Trish>
#ifdef FS_WEATHER
        irradiance += fs_snow_bounce_light(pos.xyz, gb.normal, light_dir, sunlit_linear, PUNCTUAL_LIGHT_SCALE, amblit_linear); // <FS:Trish/> Weather: light bounced off snow
#endif

        // One ambient visibility for the whole shading model, rather than adjustIrradiance
        // multiplying the screen-space half into irradiance before the fact. The two terms
        // measure the same thing -- how much of the ambient hemisphere this fragment can see --
        // at two different scales, so they combine by taking the stronger rather than by
        // multiplying, which would count the overlap they share twice.
        //
        // adjustIrradiance stays on the legacy branch below, where its saturation matrix and
        // absolute clamp are part of the intended look rather than an obstacle to a physical one.
        float visibility = min(ao, ssaoVisibility(ambocc));
        // <FS:Trish> Soft occlusion around avatars: one more measure of the same visibility, so
        // the darker of it and the rest, as above
#ifdef FS_AVATAR_OCCLUSION
        visibility = min(visibility, fsAvatarOcclusion(pos.xyz, gb.normal));
#endif
        // </FS:Trish>

        vec3 diffuseColor = vec3(0.0);
        vec3 specularColor = vec3(0.0);
        calcDiffuseSpecular(baseColor.rgb, metallic, diffuseColor, specularColor);

        vec3 v = -normalize(pos.xyz);
        // Normal-map micro-shadows, 1 when off. The cone comes from the normal map's own
        // occlusion; SSAO measures larger scale geometry, not the bumps the normal map draws.
        float micro = fsMicroShadow(dot(gb.normal, light_dir), ao);
        // <FS:Trish> The reflection takes the material's own occlusion alone: the screen-space and
        // avatar terms are what the camera sees around this point, not what its reflection sees,
        // and drew a shadow into reflections that moved with the camera
        //color = pbrBaseLight(diffuseColor, specularColor, metallic, v, gb.normal, perceptualRoughness, light_dir, sunlit_linear, scol, radiance, irradiance, colorEmissive, visibility, additive, atten, micro);
        color = pbrBaseLight(diffuseColor, specularColor, metallic, v, gb.normal, perceptualRoughness, light_dir, sunlit_linear, scol, radiance, irradiance, colorEmissive, visibility, additive, atten, micro, ao);
        // </FS:Trish>
        // <FS:Trish> Skin: swap the sun's single lobe pbrBaseLight gave it for the sharp and broad
        // pair at skin's F0 (FSRenderSkinDualSpecular), at the sun disc's widened roughness as there
#ifdef FS_SKIN_DUAL_SPEC
        if (fs_skin > 0.0)
        {
            vec3 fs_l = normalize(light_dir);
            float fs_r = sunDiscRoughness(max(perceptualRoughness, 0.045)); // MIN_PBR_ROUGHNESS, as pbrBaseLight
            vec3 fs_delta = fsSkinDualLobe(gb.normal, v, fs_l, fs_r) - fsSkinGGX(gb.normal, v, fs_l, fs_r, specularColor);
            color = max(color + fs_delta * fsSkinSunScale(dot(gb.normal, fs_l), scol, sunlit_linear, micro) * fs_skin, vec3(0.0));
        }
#endif
        // </FS:Trish>
        // <FS:Trish> Skin: warm ambient occlusion and sun shadow edges (FSRenderSkinWarmShadows). The
        // ambient pbrIbl took away, and the sunlight the penumbra took away, come back red first.
#ifdef FS_SKIN_WARM_SHADOWS
        if (fs_skin > 0.0)
        {
            vec3 fs_amb_vis = gtaoMultiBounce(visibility, diffuseColor); // what pbrIbl gave the diffuse ambient
            vec3 fs_irr = classic_mode > 0 ? srgb_to_linear(irradiance * 0.9) : irradiance; // as pbrBaseLight
            vec3 fs_warm = fs_irr * diffuseColor * (fsSkinWarmVisibility(fs_amb_vis, fs_skin) - fs_amb_vis);
            vec3 fs_l = normalize(light_dir);
            fs_warm += diffuseColor * (1.0 / M_PI) * fsSkinSunScale(dot(gb.normal, fs_l), 1.0, sunlit_linear, micro) *
                       (fsSkinWarmVisibility(vec3(scol), fs_skin) - vec3(scol));
            color += fs_warm;
        }
#endif
        // </FS:Trish>
        // <FS:Trish> Skin: soft rim sheen of its fine hair, from the sun and the ambient light
        // (FSRenderSkinSheen)
#ifdef FS_SKIN_SHEEN
        if (fs_skin > 0.0)
        {
            vec3 fs_l = normalize(light_dir);
            vec3 fs_irr = classic_mode > 0 ? srgb_to_linear(irradiance * 0.9) : irradiance; // as pbrBaseLight
            color += fsSkinSheenColor(baseColor.rgb) * fs_skin *
                     (fsSkinSheenBRDF(gb.normal, v, fs_l) * fsSkinSunScale(dot(gb.normal, fs_l), scol, sunlit_linear, micro) +
                      fs_irr * (visibility * fsSkinSheenRim(dot(gb.normal, v))));
        }
#endif
        // </FS:Trish>
        // Light through the leaf takes its colour twice, so it comes out more saturated
        color += fs_leaf_light * diffuseColor * diffuseColor / max(dot(diffuseColor, vec3(0.3333)), 0.05);
        // Light bounced from nearby surfaces, on the diffuse albedo like the ambient light
        color += fs_gi * diffuseColor;
        // <FS:Trish> Weather: thunder
        fs_flash_diffuse = diffuseColor;
        fs_flash_f0 = specularColor;
        fs_flash_rough = perceptualRoughness;
        // </FS:Trish>
    }
    else if (GET_GBUFFER_FLAG(gb.gbufferFlag, GBUFFER_FLAG_HAS_HDRI))
    {
        // actual HDRI sky, just copy color value
        color = colorEmissive.rgb;
    }
    else if (GET_GBUFFER_FLAG(gb.gbufferFlag, GBUFFER_FLAG_SKIP_ATMOS))
    {
        //should only be true of WL sky, port over base color value and scale for fake HDR
#if defined(HAS_EMISSIVE)
        color = colorEmissive.rgb;
#else
        color = baseColor.rgb;
#endif
        color = srgb_to_linear(color);
        color *= sky_hdr_scale;
    }
    else
    {
#ifndef FS_TILE_NO_LEGACY // <FS:Trish/> FSPerfTiledSoftenLight: no pixel of these tiles takes this branch
        // legacy shaders are still writng sRGB to gbuffer
        baseColor.rgb = srgb_to_linear(baseColor.rgb);

        spec.rgb = srgb_to_linear(spec.rgb);

        // <FS:Trish> Weather: rain on the ground, on copies of the dry material. Legacy glossiness is
        // spec.a, its roughness 1 - spec.a (as the probes and the specular lobe read it; terrain and
        // trees write 0 or -1, fully rough); no metals. The gloss it gains shows as the shore's does:
        // specular colour and environment reflection, scaled by the gain.
        vec3 fs_rain_base = baseColor.rgb;
        float fs_rain_gloss = clamp(spec.a, 0.0, 1.0);
        float fs_rain_rough = 1.0 - fs_rain_gloss;
        float fs_rain_metal = 0.0;
#ifdef FS_WEATHER
        if (fs_wx_any) // the weather pass's wetness and puddles
        {
            fs_wx_rain(fs_wx, fs_rain_base, fs_rain_rough, fs_rain_metal);
        }
#endif
        float fs_rain_gain = max(1.0 - fs_rain_rough - fs_rain_gloss, 0.0);
        // </FS:Trish>

        // Wet (see the PBR branch): darker, glossier, and reflecting the environment
        baseColor.rgb *= mix(1.0, 0.6, fs_wet);
        spec.a = mix(spec.a, max(spec.a, 0.8), fs_wet);
        spec.rgb = max(spec.rgb, vec3(0.04 * fs_wet));
        envIntensity = max(envIntensity, 0.35 * fs_wet);

        // <FS:Trish> Weather: the wetter of the rain and the shore, never both darkenings
        baseColor.rgb = min(baseColor.rgb, fs_rain_base);
        if (fs_rain_gain > 0.0) // spec.a only where it rose: terrain's -1 stays
        {
            spec.a = max(spec.a, 1.0 - fs_rain_rough);
            spec.rgb = max(spec.rgb, vec3(0.06 * fs_rain_gain));
            envIntensity = max(envIntensity, 0.5 * fs_rain_gain);
        }
        // </FS:Trish>
        // <FS:Trish> Weather: lying snow over the wet material (see the PBR branch). Roughness as the rain
        // reads it, 1 - spec.a; snow is a rough dielectric, so the wet gloss and reflection go under it.
        // The snow itself is lit by the PBR branch's model (fs_snow_lit, below), so it reads the same on a
        // legacy surface as on a PBR one; the legacy lighting is kept for what the cover leaves bare.
        float fs_snow = 0.0;
        float fs_snow_rough = 1.0;
#ifdef FS_WEATHER
        if (fs_wx_any)
        {
            fs_snow = fs_wx.cover;
            fs_snow_rough = 1.0 - clamp(spec.a, 0.0, 1.0);
            float fs_snow_metal = 0.0;
            fs_wx_cover(fs_wx, baseColor.rgb, fs_snow_rough, fs_snow_metal);
            // the cover's detail and the puddles turn gb.normal; the ambient lobe follows it
            fs_wx_normal(fs_wx, gb.normal);
            fs_amb_norm = normalize(mix(fs_amb_norm, gb.normal, fs_wx_normal_weight(fs_wx)));
            if (fs_snow > 0.0)
            {
                // fs_snow_rough came back mixed by the cover already: gloss = mix(spec.a, 1 - snow rough, cover).
                // Terrain and trees' negative spec.a is a sentinel, left alone.
                if (spec.a >= 0.0) spec.a = 1.0 - fs_snow_rough;
                spec.rgb = mix(spec.rgb, vec3(0.04), fs_snow);
                baseColor.a = mix(baseColor.a, 0.0, fs_snow); // covered fullbright pixels take the lit path below
                envIntensity = mix(envIntensity, 0.0, fs_snow);
                amblit = mix(amblit, fsAmblitLinear(fs_amb_srgb, gb.normal, light_dir), fs_snow); // as the PBR branch
                amblit_linear = amblit;
            }
#ifdef FS_TILED_CLUSTERED
            // the merged clustered lights light this wet or covered material (fsWeatherLayerF.glsl fs_weather_gbuffer's
            // forms): whole cover as PBR, otherwise in the legacy G-buffer's sRGB
            fs_cl_gb.normal = gb.normal;
            if (fs_snow >= 1.0)
            {
                fs_cl_gb.albedo.rgb = baseColor.rgb;
                fs_cl_gb.specular = vec4(1.0, fs_snow_rough, 0.0, 0.0);
                fs_cl_gb.gbufferFlag = GBUFFER_FLAG_HAS_PBR;
            }
            else
            {
                fs_cl_gb.albedo = vec4(linear_to_srgb(baseColor.rgb), baseColor.a);
                fs_cl_gb.specular = vec4(linear_to_srgb(spec.rgb), spec.a);
                fs_cl_gb.envIntensity = envIntensity;
            }
#endif
        }
#endif
        // The covered material (baseColor and fs_snow_rough are the cover's mix already) lit as the PBR branch lights
        // it, a dielectric with no occlusion of its own: snow lit by the legacy model came out a few percent darker
        // than the same snow on a PBR surface (its own ambient and sun terms, adjustIrradiance), a visible square
        // where a PBR floor meets legacy ground. Mixed in by the cover at the end of this branch.
        vec3 fs_snow_lit = vec3(0.0);
        if (fs_snow > 0.0)
        {
            vec3 fs_irr = amblit_linear;
            vec3 fs_rad = vec3(0.0);
#ifdef FS_INDIRECT
            sampleReflectionProbesFS(fs_irr, fs_rad, tc, pos.xyz, gb.normal, fs_amb_norm, 1.0 - fs_snow_rough, amblit_linear);
#else
            sampleReflectionProbes(fs_irr, fs_rad, tc, pos.xyz, gb.normal, 1.0 - fs_snow_rough, false, amblit_linear);
#endif
            fs_rad *= fsHorizonOcclusion(reflect(normalize(pos.xyz), gb.normal), gb.normal, gb.geoNormal, fs_snow_rough);
#ifdef FS_WEATHER
            fs_irr += fs_snow_bounce_light(pos.xyz, gb.normal, light_dir, sunlit_linear, PUNCTUAL_LIGHT_SCALE, amblit_linear); // light bounced off snow
#endif
            float fs_vis = ssaoVisibility(ambocc);
#ifdef FS_AVATAR_OCCLUSION
            fs_vis = min(fs_vis, fsAvatarOcclusion(pos.xyz, gb.normal));
#endif
            vec3 fs_dc = vec3(0.0);
            vec3 fs_sc = vec3(0.0);
            calcDiffuseSpecular(baseColor.rgb, 0.0, fs_dc, fs_sc);
            float fs_micro = fsMicroShadow(dot(gb.normal, light_dir), 1.0);
            fs_snow_lit = pbrBaseLight(fs_dc, fs_sc, 0.0, -normalize(pos.xyz), gb.normal, fs_snow_rough, light_dir, sunlit_linear,
                                       scol, fs_rad, fs_irr, vec3(0.0), fs_vis, additive, atten, fs_micro, 1.0)
                        + fs_gi * fs_dc;
        }
        // </FS:Trish>

        // <FS:Trish> Fully fullbright (baseColor.a at 1): the mix with the albedo at the end of this
        // branch keeps none of the lighting worked out before it, so go straight to the albedo and what
        // follows that mix, the environment reflection. Its inputs (the decoded and wet adjusted albedo,
        // spec and envIntensity above, the lookup itself) are as in the full branch. Everything after
        // this branch (caustics, the final scale, the merged clustered lights) is unchanged.
        if (fs_snow >= 1.0) // <FS:Trish/> Weather: whole cover, all fs_snow_lit (the mix below): no legacy lighting
        {
            color.rgb = vec3(0.0);
        }
        else if (baseColor.a >= 1.0)
        {
            color.rgb = baseColor.rgb;

            if (envIntensity > 0.0)
            {  // add environment map
                vec3 fs_legacyenv = vec3(0);
                fsSampleReflectionProbesLegacyEnv(fs_legacyenv, tc, pos.xyz, gb.normal, envIntensity);
                applyLegacyEnv(color, fs_legacyenv, spec, pos.xyz, gb.normal, envIntensity);
            }
        }
        else
        {
        // </FS:Trish>
        float da          = clamp(dot(gb.normal, light_dir.xyz), 0.0, 1.0);

        vec3 irradiance = amblit;
        vec3 glossenv = vec3(0);
        vec3 legacyenv = vec3(0);

#ifdef FS_INDIRECT
        sampleReflectionProbesLegacyFS(irradiance, glossenv, legacyenv, tc, pos.xyz, gb.normal, fs_amb_norm, spec.a, envIntensity, amblit_linear);
#else
        sampleReflectionProbesLegacy(irradiance, glossenv, legacyenv, tc, pos.xyz, gb.normal, spec.a, envIntensity, false, amblit_linear);
#endif

        adjustIrradiance(irradiance, ambocc);
#if defined(HAS_SSAO)
        irradiance *= fsAORangeScale(ambocc); // <FS:Trish/> FSRenderAOFullRange
#endif
        // <FS:Trish> Skin: the occluded ambient comes back red first (FSRenderSkinWarmShadows)
#ifdef FS_SKIN_WARM_SHADOWS
        if (fs_skin > 0.0)
        {
            float fs_vis = max(ssaoVisibility(ambocc), 0.02);
            irradiance *= fsSkinWarmVisibility(vec3(fs_vis), fs_skin) / fs_vis;
        }
#endif
        // </FS:Trish>
        // <FS:Trish> Soft occlusion around avatars: the darker of it and the screen-space term, on
        // the visibility scale ssaoVisibility gives the screen-space term
#ifdef FS_AVATAR_OCCLUSION
        float fs_cap = fsAvatarOcclusion(pos.xyz, gb.normal);
        irradiance *= min(1.0, fs_cap / max(ssaoVisibility(ambocc), 0.05));
#endif
        // </FS:Trish>
        irradiance += fs_gi; // light bounced from nearby surfaces (FSRenderSSGI)
#ifdef FS_WEATHER
        irradiance += fs_snow_bounce_light(pos.xyz, gb.normal, light_dir, sunlit_linear, 1.0, amblit_linear); // <FS:Trish/> Weather: light bounced off snow
#endif

        // <FS:Trish> Not on the reflections: the screen-space and avatar terms are what the camera
        // sees around this point, not what its reflection sees, and drew a shadow into reflections
        // that moved with the camera. The legacy branch has no material occlusion to put there.
        //// The environment lobes get the same ambient visibility the diffuse one does.
        //// adjustIrradiance spends the screen-space buffer on irradiance alone, so a legacy
        //// surface down in a crevice had its diffuse ambient occluded while its reflection
        //// carried on at full strength -- the brighter of the two terms, and the one the eye
        //// reads as contact. On the response curve the settings describe, not the raw buffer;
        //// see ssaoVisibility.
        //float envVisibility = ssaoVisibility(ambocc);
        //#ifdef FS_AVATAR_OCCLUSION
        //envVisibility = min(envVisibility, fs_cap);
        //#endif
        //// Specular occlusion (see fsSpecularOcclusion): envVisibility itself when off. glossenv
        //// is filtered by (1 - glossiness), legacyenv is the mirror lookup.
        //float fs_nv = dot(gb.normal, -normalize(pos.xyz));
        //glossenv *= fsSpecularOcclusion(envVisibility, fs_nv, 1.0 - spec.a);
        //legacyenv *= fsSpecularOcclusion(envVisibility, fs_nv, 0.0);
        // </FS:Trish>

        // No normal-map micro-shadows here: the cone needs the material's own occlusion, which
        // legacy materials do not have, and SSAO is the wrong scale for it.

        // apply lambertian IBL only (see pbrIbl)
        color.rgb = irradiance;

        if (classic_mode > 0)
        {
            da = pow(da,1.2);
            vec3 sun_contrib = vec3(min(da, scol));

            color.rgb = srgb_to_linear(color.rgb * 0.9 + (linear_to_srgb(sun_contrib) * sunlit_linear * 0.7));
            sunlit_linear = srgb_to_linear(sunlit_linear);
        }
        else
        {
            vec3 sun_contrib = min(da, scol) * sunlit_linear;
            color.rgb += sun_contrib;
        }

        // <FS:Trish> Skin: the sun shadow's penumbra goes warm (FSRenderSkinWarmShadows)
#ifdef FS_SKIN_WARM_SHADOWS
        if (fs_skin > 0.0)
        {
            color.rgb += sunlit_linear * (min(vec3(da), fsSkinWarmVisibility(vec3(scol), fs_skin)) - vec3(min(da, scol)));
        }
#endif
        // </FS:Trish>

        color.rgb *= baseColor.rgb;
        // Backlit foliage, more saturated as in the PBR branch
        color.rgb += fs_leaf_light * baseColor.rgb * baseColor.rgb / max(dot(baseColor.rgb, vec3(0.3333)), 0.05);

        vec3 refnormpersp = reflect(pos.xyz, gb.normal);
        // <FS:Trish> The sun shadow, before the specular below reuses scol
#ifdef FS_SKIN_LIGHTING
        float fs_scol = scol;
#endif
        // </FS:Trish>

        if (spec.a > 0.0)
        {
            vec3  lv = light_dir.xyz;
            vec3  h, l, v = -normalize(pos.xyz);
            float nh, nl, nv, vh, lightDist;
            vec3 n = gb.normal;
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

                scol *= fres*blinnPhongLobe(nh, spec.a)*gt/(nh*max(nl, 1e-6));
                // <FS:Trish> Skin takes the two-lobe specular instead (FSRenderSkinDualSpecular)
#ifdef FS_SKIN_DUAL_SPEC
                color.rgb += lit*scol*sunlit_linear.rgb*spec.rgb * (1.0 - fs_skin);
#else
                color.rgb += lit*scol*sunlit_linear.rgb*spec.rgb;
#endif
                // </FS:Trish>
            }

            // add radiance map
            applyGlossEnv(color, glossenv, spec, pos.xyz, gb.normal);

        }

        // <FS:Trish> Skin: the sun's two-lobe specular, also where the legacy material has none
        // (system avatar bakes), scaled as the PBR branch scales its lobe (FSRenderSkinDualSpecular)
#ifdef FS_SKIN_DUAL_SPEC
        if (fs_skin > 0.0)
        {
            vec3 fs_l = normalize(light_dir);
            vec3 fs_v = -normalize(pos.xyz);
            float fs_nl = clamp(dot(gb.normal, fs_l), 0.0, 1.0);
            color.rgb += fsSkinDualLobe(gb.normal, fs_v, fs_l, sunDiscRoughness(fsSkinLegacyRoughness(spec))) *
                         sunlit_linear * (PUNCTUAL_LIGHT_SCALE * fs_nl * fs_scol * fs_skin);
        }
#endif
        // </FS:Trish>
        // <FS:Trish> Skin: soft rim sheen of its fine hair, from the sun and the ambient light
        // (FSRenderSkinSheen); irradiance already carries the occlusion here
#ifdef FS_SKIN_SHEEN
        if (fs_skin > 0.0)
        {
            vec3 fs_l = normalize(light_dir);
            vec3 fs_v = -normalize(pos.xyz);
            float fs_nl = clamp(dot(gb.normal, fs_l), 0.0, 1.0);
            color.rgb += fsSkinSheenColor(baseColor.rgb) * fs_skin *
                         (fsSkinSheenBRDF(gb.normal, fs_v, fs_l) * sunlit_linear * (PUNCTUAL_LIGHT_SCALE * fs_nl * fs_scol) +
                          irradiance * fsSkinSheenRim(dot(gb.normal, fs_v)));
        }
#endif
        // </FS:Trish>

        color.rgb = mix(color.rgb, baseColor.rgb, baseColor.a);

        if (envIntensity > 0.0)
        {  // add environment map
            applyLegacyEnv(color, legacyenv, spec, pos.xyz, gb.normal, envIntensity);
        }
        } // <FS:Trish/> fully fullbright, above
        color.rgb = mix(color.rgb, fs_snow_lit, fs_snow); // <FS:Trish/> Weather: the snow lit as on a PBR surface
        // <FS:Trish> Weather: thunder, on the lit share as the mix with the albedo above keeps it
        fs_flash_diffuse = baseColor.rgb * (1.0 - clamp(baseColor.a, 0.0, 1.0));
        fs_flash_f0 = spec.rgb * (1.0 - clamp(baseColor.a, 0.0, 1.0));
        fs_flash_rough = 1.0 - clamp(spec.a, 0.0, 1.0);
        // </FS:Trish>
#endif // <FS:Trish/> FS_TILE_NO_LEGACY
   }

#ifdef FS_WATER_CAUSTICS
    color.rgb += fs_caustics;
#endif
    // <FS:Trish> Weather: thunder. The flash from the side of its glow, with a fill so faces turned away still show it;
    // under a roof (the rain's roof map, bound while the flash is on even with dry ground; a point 0.5 m off the surface,
    // so walls take the room's or the open side's test) a tenth of it. No roof map drawn yet: open. No shadows.
#ifndef FS_TILE_SKY
    if (fs_flash.w > 0.0)
    {
        float fs_open = 1.0;
        if (fs_rain_on)
        {
            fs_open = mix(0.1, 1.0, 1.0 - fs_sheltered(fs_rain_pos + fs_rain_geo_n * 0.5));
        }
        float fs_nl = max(dot(gb.normal, fs_flash.xyz), 0.0);
        vec3 fs_lv = fs_flash.xyz - normalize(pos.xyz);
        vec3 fs_h = fs_lv * inversesqrt(max(dot(fs_lv, fs_lv), 1e-8)); // no NaN where the view ray lines up with the flash
        float fs_a = max(fs_flash_rough * fs_flash_rough, 0.02);
        float fs_pow = max(2.0 / (fs_a * fs_a) - 2.0, 1.0); // Blinn-Phong for the roughness, normalised; never pow(0, 0), a NaN
        float fs_spec = pow(max(dot(gb.normal, fs_h), 1e-4), fs_pow) * (fs_pow + 8.0) * (0.25 / (8.0 * M_PI)) * fs_nl;
        color.rgb += fs_flash_color * (fs_flash.w * fs_open) * (fs_flash_diffuse * (0.35 + 0.65 * fs_nl) + fs_flash_f0 * fs_spec);
    }
#endif
    // </FS:Trish>
#ifdef FS_LIGHT_CAUSTICS
    color.rgb += fs_light_caustic; // <FS:Trish/> FSRenderLightCaustics
#endif

    //color.r = classic_mode > 0 ? 1.0 : 0.0;
    float final_scale = 1;
    if (classic_mode > 0)
        final_scale = 1.1;


    frag_color.rgb = clampHDRRange(color.rgb * final_scale); //output linear since local lights will be added to this shader's results
    // <FS:Trish> FSPerfTiledClusteredLights: the clustered point lights added to the sun light here, as the separate
    // pass would add them right after it (additive blend): the same g-buffer reads (gb, pos and tc are unchanged
    // above), the same maths and scale, nothing for the sky
#ifdef FS_TILED_CLUSTERED
    frag_color.rgb += fsClusteredLightPixel(tc, depth, pos.xyz, fs_cl_gb, fs_cl_classic);
#endif
    // </FS:Trish>
    frag_color.a = 0.0;
}
