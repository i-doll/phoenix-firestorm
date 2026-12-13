/**
 * @file waterF.glsl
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

// class3/environment/waterF.glsl

#define WATER_MINIMAL 1

out vec4 frag_color;

#ifdef HAS_SUN_SHADOW
float sampleDirectionalShadow(vec3 pos, vec3 norm, vec2 pos_screen);
#endif

vec3 scaleSoftClipFragLinear(vec3 l);
// <FS:Trish> The out parameters named in the definition's order (atmosphericsFuncs.glsl): the calls
// pass them by position, and the swapped names would mislead the next caller
//void calcAtmosphericVarsLinear(vec3 inPositionEye, vec3 norm, vec3 light_dir, out vec3 sunlit, out vec3 amblit, out vec3 atten, out vec3 additive);
void calcAtmosphericVarsLinear(vec3 inPositionEye, vec3 norm, vec3 light_dir, out vec3 sunlit, out vec3 amblit, out vec3 additive, out vec3 atten);
// </FS:Trish>
vec4 applyWaterFogViewLinear(vec3 pos, vec4 color);

void mirrorClip(vec3 pos);

// PBR interface
vec2 BRDF(float NoV, float roughness);

void calcDiffuseSpecular(vec3 baseColor, float metallic, inout vec3 diffuseColor, inout vec3 specularColor);

void pbrPunctual(vec3 diffuseColor, vec3 specularColor,
                    float perceptualRoughness,
                    float metallic,
                    vec3 n, // normal
                    vec3 v, // surface point to camera
                    vec3 l, // surface point to light
                    out float nl,
                    out vec3 diff,
                    out vec3 spec);

// <FS:Trish> FSRenderSunDiscSpecular (deferredUtil.glsl)
uniform float fs_sun_disc_spec;
void fsSunDiscPunctual(vec3 diffuseColor, vec3 specularColor, float perceptualRoughness, float metallic,
                       vec3 n, vec3 v, vec3 l, out float nl, out vec3 diff, out vec3 spec);
// </FS:Trish>

uniform sampler2D bumpMap;
uniform sampler2D bumpMap2;
uniform float     blend_factor;
#ifdef TRANSPARENT_WATER
uniform sampler2D screenTex;
uniform sampler2D depthMap;
#endif

uniform sampler2D exclusionTex;

uniform int classic_mode;
uniform vec3 lightDir;
uniform vec3 specular;
uniform float blurMultiplier;
uniform float refScale;
uniform float kd;
uniform vec3 normScale;
uniform float fresnelScale;
uniform float fresnelOffset;

//bigWave is (refCoord.w, view.w);
in vec4 refCoord;
in vec4 littleWave;
in vec4 view;
in vec3 vary_position;
in vec3 vary_normal;
in vec3 vary_tangent;
in vec3 vary_light_dir;

vec3 BlendNormal(vec3 bump1, vec3 bump2)
{
    vec3 n = mix(bump1, bump2, blend_factor);
    return n;
}

vec3 srgb_to_linear(vec3 col);
vec3 linear_to_srgb(vec3 col);

vec3 atmosLighting(vec3 light);
vec3 scaleSoftClip(vec3 light);
vec3 toneMapNoExposure(vec3 color);

vec3 transform_normal(vec3 vN, vec3 vT, vec3 vB, vec3 vNt)
{
    return normalize(vNt.x * vT + vNt.y * vB + vNt.z * vN);
}

void sampleReflectionProbesWater(inout vec3 ambenv, inout vec3 glossenv,
        vec2 tc, vec3 pos, vec3 norm, float glossiness, vec3 amblit_linear);

void sampleReflectionProbes(inout vec3 ambenv, inout vec3 glossenv,
        vec2 tc, vec3 pos, vec3 norm, float glossiness, bool transparent, vec3 amblit_linear);

void sampleReflectionProbesLegacy(inout vec3 ambenv, inout vec3 glossenv, inout vec3 legacyenv,
        vec2 tc, vec3 pos, vec3 norm, float glossiness, float envIntensity, bool transparent, vec3 amblit);


vec3 getPositionWithNDC(vec3 ndc);
float fsPositionZWithNDC(vec3 ndc); // <FS:Trish/> deferredUtil.glsl: its z alone
float ndcZFromScreenDepth(float d); // <FS:Trish/> FSRenderReverseZ

#ifdef FS_WATER_FOAM
float fsWaterFoam(vec2 screen_tc, vec3 pos, vec3 up, vec2 view_offset);
#endif

// <FS:Trish> Detailed foam (fsWaterFoamF.glsl, linked for the shoreline, the churned-water or the
// breaking swells' foam)
#if defined(FS_WATER_FOAM) || defined(FS_WATER_RIPPLE_FOAM) || defined(FS_SHORE_SWELLS)
#define FS_FOAM_DETAIL
vec4 fsWaterFoamDetail(vec2 view_offset, float cover, vec2 flow, float footprint);
#endif
// </FS:Trish>

// <FS:Trish> Interactive ripples (fsWaterRipplesF.glsl)
#ifdef FS_WATER_RIPPLES
vec2 fsWaterRipples(vec2 view_offset, out float foam);
#endif
// </FS:Trish>

// <FS:Trish> Automatic shore swells (fsShoreSwellsF.glsl)
#ifdef FS_SHORE_SWELLS
vec2 fsShoreSwells(vec2 view_offset, float footprint, out float crest);
uniform vec3 waterFogColorLinear; // the light through the swells' crests is tinted by it
#endif
// </FS:Trish>

#ifdef FS_WATER_GLINTS
float fsWaterGlint(vec3 pos, vec3 n, vec3 up, vec3 v, vec3 l, vec2 view_offset);
#endif

// <ID:VolumetricClouds>
#ifdef ID_VOLUMETRIC_CLOUDS
vec4 idCloudsInFront(vec3 pos_eye, vec3 haze_add, float haze_atten);
vec3 atmosFragLightingLinear(vec3 light, vec3 additive, vec3 atten);
uniform int id_cloud_scene_active;

// fb, the refracted screen copy, already has the clouds in it; only the rest of the colour gets them here.
vec3 idWaterClouds(vec3 color, vec3 fb, float fb_weight, vec3 pos, vec3 additive, vec3 atten)
{
    vec4 cloud = idCloudsInFront(pos, atmosFragLightingLinear(vec3(0.0), additive, atten), atten.r);
    if (cloud.a >= 1.0)
    {
        return color;
    }
    vec3 rest = color - fb_weight * fb;
    return fb_weight * fb + rest * cloud.a + (1.0 - fb_weight) * cloud.rgb;
}
#endif
// </ID:VolumetricClouds>

// <ID:Weather> Rain rings and splash mist (idWeatherUtil.glsl)
vec4 idRainOnWater(vec3 agent, vec2 pattern_xy, float dist, float footprint, float view_up);
vec3 idRainDull(vec3 c, float amount);
uniform vec3 eyeVec;
uniform vec2 id_wet_anchor;
// </ID:Weather>

void generateWaveNormals(out vec3 wave1, out vec3 wave2, out vec3 wave3)
{
    // Generate all of our wave normals.
    // We layer these back and forth.

    vec2 bigwave = vec2(refCoord.w, view.w);

    if (blend_factor <= 0.0)
    {
        wave1 = texture(bumpMap, bigwave).xyz * 2.0 - 1.0;
        wave2 = texture(bumpMap, littleWave.xy).xyz * 2.0 - 1.0;
        wave3 = texture(bumpMap, littleWave.zw).xyz * 2.0 - 1.0;
        return;
    }
    if (blend_factor >= 1.0)
    {
        wave1 = texture(bumpMap2, bigwave).xyz * 2.0 - 1.0;
        wave2 = texture(bumpMap2, littleWave.xy).xyz * 2.0 - 1.0;
        wave3 = texture(bumpMap2, littleWave.zw).xyz * 2.0 - 1.0;
        return;
    }

    vec3 wave1_a = texture(bumpMap, bigwave).xyz * 2.0 - 1.0;
    vec3 wave2_a = texture(bumpMap, littleWave.xy).xyz * 2.0 - 1.0;
    vec3 wave3_a = texture(bumpMap, littleWave.zw).xyz * 2.0 - 1.0;

    vec3 wave1_b = texture(bumpMap2, bigwave).xyz * 2.0 - 1.0;
    vec3 wave2_b = texture(bumpMap2, littleWave.xy).xyz * 2.0 - 1.0;
    vec3 wave3_b = texture(bumpMap2, littleWave.zw).xyz * 2.0 - 1.0;

    wave1 = BlendNormal(wave1_a, wave1_b);
    wave2 = BlendNormal(wave2_a, wave2_b);
    wave3 = BlendNormal(wave3_a, wave3_b);
}

void calculateFresnelFactors(out vec3 df3, out vec2 df2, vec3 viewVec, vec3 wave1, vec3 wave2, vec3 wave3, vec3 wavef)
{
    // We calculate the fresnel here.
    // We do this by getting the dot product for each sets of waves, and applying scale and offset.

    df3 = max(vec3(0), vec3(
        dot(viewVec, wave1),
        dot(viewVec, (wave2 + wave3) * 0.5),
        dot(viewVec, wave3)
    ) * fresnelScale + fresnelOffset);

    df3 *= df3;

    df2 = max(vec2(0), vec2(
        df3.x + df3.y + df3.z,
        dot(viewVec, wavef) * fresnelScale + fresnelOffset
    ));
}

void main()
{
    mirrorClip(vary_position);

    vec3 vN = vary_normal;
    vec3 vT = vary_tangent;
    vec3 vB = cross(vN, vT);

    vec3 pos = vary_position.xyz;
    //float linear_depth = 1 / -pos.z; // <FS:Trish/> never used

    float dist = length(pos.xyz);

    //normalize view vector
    vec3 viewVec = normalize(pos.xyz);

    // Setup our waves.

    vec3 wave1 = vec3(0, 0, 1);
    vec3 wave2 = vec3(0, 0, 1);
    vec3 wave3 = vec3(0, 0, 1);

    generateWaveNormals(wave1, wave2, wave3);

    float dmod = sqrt(dist);
    vec2 distort = (refCoord.xy/refCoord.z) * 0.5 + 0.5;

    vec3 wavef = (wave1 + wave2 * 0.4 + wave3 * 0.6) * 0.5;

    // <FS:Trish> Interactive ripples tilt the wave normal before anything uses it, so they move
    // the refraction, reflection, specular and glints. Called before any early return: it takes
    // derivatives.
#ifdef FS_WATER_RIPPLES
    float fs_ripple_foam = 0.0;
    vec2 fs_ripple_slope = fsWaterRipples(view.xy, fs_ripple_foam);
    wavef.xy -= fs_ripple_slope * wavef.z;
#endif
    // </FS:Trish>

    // <FS:Trish> Shore swells tilt it the same way. The footprint is a derivative, so it is taken
    // here, before any early return.
#ifdef FS_SHORE_SWELLS
    vec2 fs_swell_fw = fwidth(view.xy);
    float fs_swell_crest = 0.0; // the thin water at the crests, for the light through them below
    vec2 fs_swell_slope = fsShoreSwells(view.xy, max(fs_swell_fw.x, fs_swell_fw.y), fs_swell_crest);
    wavef.xy -= fs_swell_slope * wavef.z;
#endif
    // </FS:Trish>

    // <ID:Weather> The footprint is a derivative, so this runs before any early return
    vec4 id_rain = idRainOnWater(view.xyz + eyeVec, view.xy + (eyeVec.xy - id_wet_anchor), length(view.xyz),
                                 max(length(dFdx(view.xy)), length(dFdy(view.xy))), normalize(view.xyz).z);
    wavef.xy += id_rain.xy;
    // </ID:Weather>

    // <FS:Trish> Detailed foam: the pixel's size on the water, taken here before any early return
    // since it is a derivative, and the tilt of the waves and ripples, which the foam rides
#ifdef FS_FOAM_DETAIL
    vec2 fs_foam_fw = fwidth(view.xy);
    float fs_foam_footprint = max(fs_foam_fw.x, fs_foam_fw.y);
    vec2 fs_foam_flow = wavef.xy * 0.05;
#endif
    // </FS:Trish>

    // <FS:Trish> FSRenderSunDiscSpecular: how much the sun's normal (fs_sun_n below, the same sum)
    // turns across the pixel, taken here: the shoreline and exclusion return below leaves only
    // part of a quad running, and derivatives taken after it read the returned lanes' garbage,
    // which blurred or speckled the sun's glitter along exclusion edges and shorelines
    vec3 fs_sun_dx = vec3(0.0);
    vec3 fs_sun_dy = vec3(0.0);
    if (fs_sun_disc_spec > 0.0)
    {
        vec3 fs_up = transform_normal(vN, vT, vB, vec3(0,0,1));
        float fs_vdu = clamp(-dot(viewVec, fs_up)*2, 0, 1);
        vec3 fs_n = transform_normal(vN, vT, vB, normalize(wavef));
        vec3 fs_sun_n0 = normalize(fs_n + fs_up*max(max(dist, 5.0), 32.0)/32.0*(1.0-fs_vdu));
        fs_sun_dx = dFdx(fs_sun_n0);
        fs_sun_dy = dFdy(fs_sun_n0);
    }
    // </FS:Trish>

    vec3 waver = wavef*3;

    //figure out distortion vector (ripply)
    vec2 distort2 = distort + waver.xy * refScale / max(dmod, 1.0) * 2;

    distort2 = clamp(distort2, vec2(0), vec2(0.999));

    float water_mask = texture(exclusionTex, distort).r;

    // Settle the exclusion mask and the shoreline fade before any lighting. Where they reduce
    // this fragment to the refraction colour (or to nothing), the atmospherics, shadow PCF,
    // probe sampling and BRDF below would all be blended away by a weight of zero. Every
    // fetch above that needs implicit derivatives has already happened, so leaving early here
    // cannot disturb a neighbour's mip selection.
    float fade = 1;
#ifdef TRANSPARENT_WATER
    float depth = texture(depthMap, distort).r;

    // <FS:Trish> FSRenderReverseZ: the NDC depth under either depth convention. Only the depth of
    // this first lookup is used (the shoreline fade below), so only the z and w rows are taken
    //vec3 refPos = getPositionWithNDC(vec3(distort*2.0-vec2(1.0), depth*2.0-1.0));
    //vec3 refPos = getPositionWithNDC(vec3(distort*2.0-vec2(1.0), ndcZFromScreenDepth(depth)));
    float refPosZ = fsPositionZWithNDC(vec3(distort*2.0-vec2(1.0), ndcZFromScreenDepth(depth)));
    // </FS:Trish>

    // Calculate some distance fade in the water to better assist with refraction blending and reducing the refraction texture's "disconnect".
#ifdef SHORELINE_FADE
    //fade = max(0,min(1, (pos.z - refPos.z) / 10));
    fade = max(0,min(1, (pos.z - refPosZ) / 10)); // <FS:Trish/>
#else
    fade = 1;
#endif
    fade *= water_mask;
    distort2 = mix(distort, distort2, min(1, fade * 10));
    depth = texture(depthMap, distort2).r;

    // <FS:Trish> FSRenderReverseZ: the NDC depth under either depth convention
    //refPos = getPositionWithNDC(vec3(distort2 * 2.0 - vec2(1.0), depth * 2.0 - 1.0));
    vec3 refPos = getPositionWithNDC(vec3(distort2 * 2.0 - vec2(1.0), ndcZFromScreenDepth(depth)));
    // </FS:Trish>

    // <FS:Trish> Where the distorted lookup lands on something in front of the water (an object
    // standing in it), fall back to the undistorted one gradually over 30 cm instead of at once:
    // the hard switch drew a seam along such objects' outlines and water lines
    //if (pos.z < refPos.z - 0.05)
    //{
    //    distort2 = distort;
    //}
    // The two lookups' colours are blended, not their coordinates: a coordinate between them can land
    // on the object's own outline above the water and draw it into the refraction
    //distort2 = mix(distort2, distort, smoothstep(0.05, 0.35, refPos.z - pos.z));
    float fs_front = smoothstep(0.05, 0.35, refPos.z - pos.z);
    vec4 fb = fs_front > 0.0 ? mix(texture(screenTex, distort2), texture(screenTex, distort), fs_front) : texture(screenTex, distort2);
    distort2 = mix(distort2, distort, fs_front); // the probe lookups below
    // </FS:Trish>

    //vec4 fb = texture(screenTex, distort2);

    if (fade <= 0.0)
    {
        // The final mix below is mix(fb, color, 0), and the alpha term is never positive.
        frag_color = vec4(clamp(fb.rgb, vec3(0), vec3(65504)), 0.0);
        return;
    }
#else
    if (water_mask < 1)
        discard;

    vec4 fb = applyWaterFogViewLinear(viewVec*2048.0, vec4(1.0));
#endif

    vec3 df3 = vec3(0);
    vec2 df2 = vec2(0);

    vec3 sunlit;
    vec3 amblit;
    vec3 additive;
    vec3 atten;
    // <FS:Trish> Called below with the view space normal: wavef is tangent space here, and the
    // ambient term compared it with the view space light direction
    //calcAtmosphericVarsLinear(pos.xyz, wavef, vary_light_dir, sunlit, amblit, additive, atten);
    // </FS:Trish>

    calculateFresnelFactors(df3, df2, normalize(view.xyz), wave1, wave2, wave3, wavef);

    vec3 up = transform_normal(vN, vT, vB, vec3(0,0,1));
    float vdu = -dot(viewVec, up)*2;

    vec3 wave_ibl = wavef * normScale;
    wave_ibl.z *= 2.0;
    wave_ibl = transform_normal(vN, vT, vB, normalize(wave_ibl));

    vec3 norm = transform_normal(vN, vT, vB, normalize(wavef));
    calcAtmosphericVarsLinear(pos.xyz, norm, vary_light_dir, sunlit, amblit, additive, atten); // <FS:Trish/> see above

    vdu = clamp(vdu, 0, 1);
    //wavef.z *= max(vdu*vdu*vdu, 0.1);

    wavef = normalize(wavef);

    //wavef = vec3(0, 0, 1);
    wavef = transform_normal(vN, vT, vB, wavef);

    dist = max(dist, 5.0);

    float shadow = 1.0f;

#ifdef HAS_SUN_SHADOW
    shadow = sampleDirectionalShadow(pos.xyz, norm.xyz, distort);
#endif

    vec3 sunlit_linear = sunlit;

    float metallic = 1.0;
    float perceptualRoughness = blurMultiplier;
    float gloss      = 1 - perceptualRoughness;

    vec3  irradiance = vec3(0);
    vec3  radiance  = vec3(0);
    vec3 legacyenv = vec3(0);

    // TODO: Make this an option.
#ifdef WATER_MINIMAL
    sampleReflectionProbesWater(irradiance, radiance, distort2, pos.xyz, wave_ibl.xyz, gloss, amblit);
#elif WATER_MINIMAL_PLUS
    sampleReflectionProbes(irradiance, radiance, distort2, pos.xyz, wave_ibl.xyz, gloss, false, amblit);
#endif
    radiance = idRainDull(radiance, id_rain.z * 0.3); // <ID:Weather/>

    vec3 diffuseColor = vec3(0);
    vec3 specularColor = vec3(0);
    vec3 specular_linear = srgb_to_linear(specular);
    calcDiffuseSpecular(specular_linear, metallic, diffuseColor, specularColor);

    vec3 v = -normalize(pos.xyz);

    vec3 colorEmissive = vec3(0);
    float ao = 1.0;
    vec3 light_dir = transform_normal(vN, vT, vB, lightDir);

    float NdotV = clamp(abs(dot(norm, v)), 0.001, 1.0);

    float nl = 0;
    vec3 diffPunc = vec3(0);
    vec3 specPunc = vec3(0);

    // <FS:Trish> FSRenderSunDiscSpecular
    //pbrPunctual(diffuseColor, specularColor, perceptualRoughness, metallic, normalize(wavef+up*max(dist, 32.0)/32.0*(1.0-vdu)), v, normalize(light_dir), nl, diffPunc, specPunc);
    //
    //vec3 punctual = clamp(nl * (diffPunc + specPunc), vec3(0), vec3(10)) * sunlit_linear * shadow * atten;
    vec3 fs_sun_n = normalize(wavef+up*max(dist, 32.0)/32.0*(1.0-vdu));
    vec3 punctual;
    if (fs_sun_disc_spec > 0.0)
    {
        // The sun's disc on the waves. A wave normal that turns a lot from one pixel to the next
        // would catch the disc in one pixel and miss it in the next, a sparkle of single pixels
        // that TAA cannot settle; the lobe is widened by how much it turns (Tokuyoshi and
        // Kaplanyan 2019, as fsSpecularAAF), so the far water keeps a steady glitter path and the
        // near water a crisp disc. The derivatives were taken before the early return above.
        //vec3 fs_dx = dFdx(fs_sun_n);
        //vec3 fs_dy = dFdy(fs_sun_n);
        vec3 fs_dx = fs_sun_dx;
        vec3 fs_dy = fs_sun_dy;
        float fs_alpha = max(perceptualRoughness, 0.045); // MIN_PBR_ROUGHNESS
        fs_alpha *= fs_alpha;
        float fs_alpha2 = fs_alpha * fs_alpha + min(0.5 * (dot(fs_dx, fs_dx) + dot(fs_dy, fs_dy)), 0.18);
        fsSunDiscPunctual(diffuseColor, specularColor, sqrt(sqrt(fs_alpha2)), metallic, fs_sun_n, v, normalize(light_dir), nl, diffPunc, specPunc);
        // Limited as before, but by the largest channel, so a bright glint keeps the sun's colour
        // instead of turning toward white or yellow as each channel clips on its own
        vec3 fs_sun = max(nl * (diffPunc + specPunc), vec3(0));
        float fs_peak = max(fs_sun.r, max(fs_sun.g, fs_sun.b));
        fs_sun *= fs_peak > 10.0 ? 10.0 / fs_peak : 1.0;
        punctual = fs_sun * sunlit_linear * shadow * atten;
    }
    else
    {
        pbrPunctual(diffuseColor, specularColor, perceptualRoughness, metallic, fs_sun_n, v, normalize(light_dir), nl, diffPunc, specPunc);
        punctual = clamp(nl * (diffPunc + specPunc), vec3(0), vec3(10)) * sunlit_linear * shadow * atten;
    }
    // </FS:Trish>
    radiance *= df2.y;
    //radiance = toneMapNoExposure(radiance);
    vec3 color = vec3(0);
    color = mix(fb.rgb, radiance, min(1, df2.x)) + punctual.rgb;

    // <FS:Trish> FSRenderShoreSwellsTranslucency: light through the thin water at the swells'
    // crests (after Rare, "The Technical Art of Sea of Thieves", SIGGRAPH 2018). Strongest
    // looking toward the sun through the wave at a low angle, plus a weaker part from the sky.
    // The colour is the water's own fog colour, brightened and a little more saturated, as light
    // through a thin layer of that water looks. The mask is soft everywhere, so no lines.
#ifdef FS_SHORE_SWELLS
    if (fs_swell_crest > 0.0)
    {
        vec3 fs_l = normalize(light_dir);
        float fs_sun_up = dot(fs_l, up);
        // Toward the sun across the water: the horizontal parts, the view's not normalised so
        // looking straight down sees nothing through the crest
        vec3 fs_lh = fs_l - up * fs_sun_up;
        vec3 fs_vh = v - up * dot(v, up);
        float fs_toward = clamp(-dot(fs_lh, fs_vh) * inversesqrt(max(dot(fs_lh, fs_lh), 1e-6)), 0.0, 1.0);
        float fs_through = fs_toward * fs_toward * fs_toward * (1.0 - 0.6 * clamp(fs_sun_up, 0.0, 1.0))
                         * smoothstep(-0.05, 0.1, fs_sun_up);
        vec3 fs_tint = max(waterFogColorLinear, vec3(0.0));
        fs_tint /= max(max(fs_tint.r, fs_tint.g), max(fs_tint.b, 1e-4));
        fs_tint *= fs_tint; // more saturated, its brightest channel still 1
        vec3 fs_glow = fs_tint * (sunlit_linear * shadow * atten * (0.6 * fs_through) + amblit * 0.12);
        color += fs_glow * fs_swell_crest;
    }
#endif
    // </FS:Trish>

    float water_haze_scale = 4;

    if (classic_mode > 0)
        water_haze_scale = 1;

    // This looks super janky, but we do this to restore water haze in the distance.
    // These values were finagled in to try and bring back some of the distant brightening on legacy water.  Also works reasonably well on PBR skies such as PBR midday.
    // color = mix(color, additive * water_haze_scale, (1 - atten));

    // We shorten the fade here at the shoreline so it doesn't appear too soft from a distance.
    fade *= 60;
    fade = min(1, fade);
    color = mix(fb.rgb, color, fade);

#ifdef FS_WATER_GLINTS
    // Sun glints (fsWaterGlintF.glsl), added to the regular sun highlight above, lit and
    // shadowed like it
    color += fsWaterGlint(pos.xyz, wavef, up, v, normalize(light_dir), view.xy) * sunlit_linear * shadow * atten * fade;
#endif

    // <FS:Trish> Churned-water foam and the water line touch from the ripples share the
    // shoreline foam's look
//#ifdef FS_WATER_FOAM
#if defined(FS_WATER_FOAM) || defined(FS_WATER_RIPPLES) || defined(FS_SHORE_SWELLS)
    // Shoreline foam on top of everything else (fsWaterFoamF.glsl): rough and white, so it
    // takes diffuse sun and sky light and hides the refraction and reflection beneath it
    //float foam = fsWaterFoam(distort, pos.xyz, up, view.xy) * water_mask;
    float foam = 0.0;
#ifdef FS_WATER_FOAM
    foam = fsWaterFoam(distort, pos.xyz, up, view.xy);
#endif
#ifdef FS_WATER_RIPPLES
    foam = max(foam, fs_ripple_foam);
#endif
    // Shore swells add no foam: they only raise the surface
    //#ifdef FS_SHORE_SWELLS
    //    foam = max(foam, fs_swell_foam);
    //#endif
    foam *= water_mask;
    // </FS:Trish>
    if (foam > 0.0)
    {
        vec3 foam_light = sunlit_linear * shadow * max(dot(up, normalize(light_dir)), 0.0) + amblit;
        // <FS:Trish> Detailed foam: lace and bubbles from the coverage, see-through where thin
#ifdef FS_FOAM_DETAIL
        vec4 fs_foam = fsWaterFoamDetail(view.xy, foam, fs_foam_flow, fs_foam_footprint);
        color = mix(color, foam_light * fs_foam.rgb, fs_foam.a);
#else
        color = mix(color, foam_light * 0.85, foam);
#endif
        // </FS:Trish>
    }
#endif

    color = idRainDull(color, id_rain.w); // <ID:Weather/>

    // <ID:VolumetricClouds>
#ifdef ID_VOLUMETRIC_CLOUDS
#ifdef TRANSPARENT_WATER
    float fb_weight = 1.0 - fade * min(1, df2.x);
#else
    float fb_weight = 0.0;
#endif
    color = idWaterClouds(color, fb.rgb, fb_weight, pos.xyz, additive, atten);
    // Pre-compensated in-scatter may be negative until the haze pass; same bound as the composite.
    float floor_c = (id_cloud_scene_active != 0) ? -11.2 : 0.0;
#endif
    // </ID:VolumetricClouds>

    // <FS:Trish> min(x, 0) of a non-negative maximum is always 0: the alpha was 0 all along, and is
    // written as that. (max() may have been meant, for glow, but that would change the look.)
    //float spec = min(max(max(punctual.r, punctual.g), punctual.b), 0);

    // Keep HDR highlights for the exposure/tone-map pass and bound half-float output.
    //frag_color = vec4(clamp(color.rgb, vec3(0), vec3(65504)), clamp(spec * water_mask, 0.0, 1.0));
    // <ID:VolumetricClouds>
#ifdef ID_VOLUMETRIC_CLOUDS
    frag_color = vec4(clamp(color.rgb, vec3(floor_c), vec3(65504)), 0.0);
#else
    frag_color = vec4(clamp(color.rgb, vec3(0), vec3(65504)), 0.0);
#endif
    // </ID:VolumetricClouds>
    // </FS:Trish>
}
