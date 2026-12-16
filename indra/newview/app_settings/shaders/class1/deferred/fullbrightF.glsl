/**
 * @file deferred/fullbrightF.glsl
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

#ifdef FS_GDD_LEGACY
#extension GL_ARB_bindless_texture : require
// FSPerfGPUDrivenLegacy (diffuseV.glsl, fullbrightV.glsl): the texture the stock diffuseLookup would pick,
// as a bindless handle, and the batch's minimum_alpha
flat in uvec2 fs_gdd_diffuse;
flat in float fs_gdd_minimum_alpha;
#define HAS_DIFFUSE_LOOKUP
vec4 diffuseLookup(vec2 texcoord)
{
    return texture(sampler2D(fs_gdd_diffuse), texcoord);
}
// <FS:Trish> FSRenderAlphaCoverage: the mip level of that texture, as LLShaderMgr::loadShaderFile makes it for the indexed units
#ifdef FS_ALPHA_COVERAGE
float fsDiffuseLookupLod(vec2 texcoord)
{
    return FS_ALPHA_LOD(sampler2D(fs_gdd_diffuse), texcoord);
}
#endif
// </FS:Trish>
#endif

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

#if !defined(HAS_DIFFUSE_LOOKUP)
uniform sampler2D diffuseMap;
#endif

in vec3 vary_position;
in vec4 vertex_color;
in vec2 vary_texcoord0;

vec3 srgb_to_linear(vec3 cs);
vec3 linear_to_srgb(vec3 cl);

#ifdef HAS_ALPHA_MASK
#ifdef FS_GDD_LEGACY
#define minimum_alpha fs_gdd_minimum_alpha
#else
uniform float minimum_alpha;
#endif
#endif

#ifdef IS_ALPHA
uniform vec4 waterPlane;
void waterClip(vec3 pos);
void calcAtmosphericVars(vec3 inPositionEye, vec3 light_dir, float ambFactor, out vec3 sunlit, out vec3 amblit, out vec3 additive,
                         out vec3 atten);
vec4 applySkyAndWaterFog(vec3 pos, vec3 additive, vec3 atten, vec4 color);
// <FS:Trish> Weather: the haze of rain, snow, fog and dust (fsWeatherHazeF.glsl), as class2 alphaF.glsl applies it.
// This program has no reflection probes, so the haze keeps the sky's ambient.
#ifdef FS_WEATHER
bool fsWeatherHazeAbove(vec3 pos);
void fsWeatherHazeLight(vec3 ray, out vec3 light_dir, out vec3 sunlit, out vec3 amblit);
void fsWeatherHazeLightFrom(vec3 ray, vec3 sky_sunlit, vec3 amb_srgb, out vec3 light_dir, out vec3 sunlit, out vec3 amblit);
vec3 fsWeatherSunlitLinear(vec3 sunlit_srgb);
vec3 fsWeatherHazeOver(vec3 color, vec3 pos, vec3 light_dir, vec3 sunlit, vec3 amblit);
#endif
// </FS:Trish>
#endif

void mirrorClip(vec3 pos);

#ifdef FS_FADE_IN
void fsFadeIn(); // fsFadeInF.glsl
#endif

// <FS:Trish> Soft particles (FSRenderSoftParticles)
#ifdef FS_SOFT_PARTICLES
float fsSoftParticleFade(vec3 pos); // fsSoftParticlesF.glsl
vec4 fsSoftParticleApply(vec4 color, float fade);
#endif
// </FS:Trish>
// <ID:VolumetricClouds>
#if defined(ID_VOLUMETRIC_CLOUDS) && defined(IS_ALPHA) && !defined(IS_HUD)
vec3 idApplyClouds(vec3 color, vec3 pos_eye, vec3 haze_add, float haze_atten);
vec3 atmosFragLightingLinear(vec3 light, vec3 additive, vec3 atten);
#endif
// </ID:VolumetricClouds>

void main()
{
#ifdef FS_FADE_IN
    fsFadeIn();
#endif
    mirrorClip(vary_position);
#ifdef IS_ALPHA
    waterClip(vary_position.xyz);
#endif

#ifdef HAS_DIFFUSE_LOOKUP
    vec4 color = diffuseLookup(vary_texcoord0.xy);
#else
    vec4 color = texture(diffuseMap, vary_texcoord0.xy);
#endif

    float final_alpha = color.a * vertex_color.a;

#ifdef HAS_ALPHA_MASK
    // <FS:Trish> FSRenderAlphaCoverage: distant leaves keep their coverage (FS_ALPHA_SCALE, LLShaderMgr::loadShaderFile)
#if defined(FS_ALPHA_COVERAGE) && !defined(IS_HUD) && defined(HAS_DIFFUSE_LOOKUP)
    if (color.a * FS_ALPHA_HASH * FS_ALPHA_SCALE(fsDiffuseLookupLod(vary_texcoord0.xy)) < minimum_alpha)
#elif defined(FS_ALPHA_COVERAGE) && !defined(IS_HUD)
    if (color.a * FS_ALPHA_HASH * FS_ALPHA_SCALE(FS_ALPHA_LOD(diffuseMap, vary_texcoord0.xy)) < minimum_alpha)
#else
    if (color.a < minimum_alpha)
#endif
    // </FS:Trish>
    {
        discard;
    }
#endif

#ifdef FS_HAIR
    // <FS:Trish> FSRenderAlphaCorePrepass: 4, depth only, the core's fully opaque fragments
    //if ((fs_hair_pass == 1 && final_alpha < fs_hair_cut) || (fs_hair_pass == 2 && final_alpha >= fs_hair_cut))
    if ((fs_hair_pass == 1 && final_alpha < fs_hair_cut) || (fs_hair_pass == 2 && final_alpha >= fs_hair_cut) ||
        (fs_hair_pass == 4 && (final_alpha < fs_hair_cut || (fs_hair_opaque_at_cut == 0 && final_alpha < 0.998))))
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
    // A particle adds only what its soft fade leaves, as the colour pass draws it.
#ifdef FS_SOFT_PARTICLES
    final_alpha *= fsSoftParticleFade(vary_position);
#endif
    fsVBOITSplat(final_alpha);
    frag_color = vec4(0.0);
    fs_wboit_weight = vec4(0.0);
    return;
    // </FS:Trish>
#endif

    color.rgb *= vertex_color.rgb;

    vec3 pos = vary_position;

    color.a = final_alpha;
#ifndef IS_HUD
    color.rgb = srgb_to_linear(color.rgb);
#ifdef IS_ALPHA

    vec3 sunlit;
    vec3 amblit;
    vec3 additive;
    vec3 atten;
    calcAtmosphericVars(pos.xyz, vec3(0), 1.0, sunlit, amblit, additive, atten);

    color.rgb = applySkyAndWaterFog(pos, additive, atten, color).rgb;

    // <FS:Trish> Weather: fullbright alpha fades into the haze like the rest of the scene instead of glowing through it
#ifdef FS_WEATHER
    if (fsWeatherHazeAbove(pos.xyz))
    {
        vec3 fs_haze_ray = normalize(pos.xyz);
        vec3 fs_haze_light_dir;
        vec3 fs_haze_sunlit;
        vec3 fs_haze_amblit;
        // calcAtmosphericVars above gave the sky's sunlight (sRGB) and its ambient before the normal's part
        fsWeatherHazeLightFrom(fs_haze_ray, fsWeatherSunlitLinear(sunlit), amblit, fs_haze_light_dir, fs_haze_sunlit, fs_haze_amblit);
        color.rgb = fsWeatherHazeOver(color.rgb, pos.xyz, fs_haze_light_dir, fs_haze_sunlit, fs_haze_amblit);
    }
#endif
    // </FS:Trish>

#endif

#endif

    // <ID:VolumetricClouds>
#if defined(ID_VOLUMETRIC_CLOUDS) && defined(IS_ALPHA) && !defined(IS_HUD)
    color.rgb = idApplyClouds(color.rgb, pos, atmosFragLightingLinear(vec3(0.0), additive, atten), atten.r);
#endif
    // </ID:VolumetricClouds>
    // <FS:Trish> NaN to 0 and infinity to the half float maximum (max() alone lets a NaN through on AMD),
    // and a NaN alpha counts as clear: neither reaches the sorted blend or the WBOIT sums. Inline, as not
    // every fullbright program links deferredUtil.glsl's fsScrubNaN.
    //frag_color = max(color, vec4(0));
    color.rgb = min(mix(color.rgb, vec3(0.0), isnan(color.rgb)), vec3(65504.0));
    color.a = isnan(color.a) ? 0.0 : color.a;
    frag_color = max(color, vec4(0));
    // </FS:Trish>
    // <FS:Trish> Soft particles: fade where the particle meets the scene, before WBOIT weighs the alpha
#ifdef FS_SOFT_PARTICLES
    frag_color = fsSoftParticleApply(frag_color, fsSoftParticleFade(vary_position));
#endif
    // </FS:Trish>
#ifdef FS_WBOIT
    fs_wboit_weight = vec4(0.0);
    fs_glass_out = vec4(0.0); // <FS:Trish/> FSRenderAlphaGlassScattering
    if (fs_wboit != 0)
    { // weight falls with the square of the view distance in metres (McGuire and Bavoil eq. 7)
        float wboit_a = clamp(frag_color.a, 0.0, 1.0);
        float wboit_z = 1.0 / gl_FragCoord.w;
        float wboit_w = wboit_a * clamp(1.0 / (1e-5 + pow(wboit_z / 5.0, 2.0) + pow(wboit_z / 200.0, 6.0)), 1e-3, 300.0);
#ifdef FS_VBOIT
        // <FS:Trish> FSRenderAlphaVBOIT: the transmittance in front of it; the floor keeps a pixel whose every
        // layer reads as hidden (the grid is coarser than the screen) an even blend instead of black
        if (fs_wboit == 3)
        {
            wboit_w = fsVBOITTransmittance() + 1e-4;
        }
        // </FS:Trish>
#endif
        frag_color = vec4(min(frag_color.rgb, vec3(64.0)) * wboit_a * wboit_w, wboit_a);
        fs_wboit_weight = vec4(wboit_a * wboit_w, 0.0, 0.0, 0.0);
    }
#endif
}

