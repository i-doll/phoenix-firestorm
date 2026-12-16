/**
 * @file class3\deferred\pointLightF.glsl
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

/*[EXTRA_CODE_HERE]*/

out vec4 frag_color;

uniform vec3 env_mat[3];
uniform float sun_wash;

// light params
#ifdef FS_BATCHED_LIGHTS
// Batched path (fsBatchedPointLightV.glsl, FSPerfBatchedLocalLights): one instance per light,
// its parameters arrive per instance and are copied into these at the top of main()
flat in vec4 fs_light_color; // rgb linear colour, a falloff
flat in float fs_light_size;
flat in vec3 trans_center;
// deferredUtil.glsl declares color and size as uniforms; globals of the same names fail to link
// on AMD ("Storage qualifiers must match"), so this file's copies get names of their own
#define color fs_batch_color
#define size fs_batch_size
vec3 color;
float falloff;
float size;
#else
uniform vec3 color;
uniform float falloff;
uniform float size;
in vec3 trans_center;
#endif

in vec4 vary_fragcoord;

uniform vec2 screen_res;

uniform mat4 inv_proj;
uniform vec4 viewport;
uniform int classic_mode;

void calcHalfVectors(vec3 lv, vec3 n, vec3 v, out vec3 h, out vec3 l, out float nh, out float nl, out float nv, out float vh, out float lightDist);
float blinnPhongLobe(float nh, float glossiness);
void calcDiffuseSpecular(vec3 baseColor, float metallic, inout vec3 diffuseColor, inout vec3 specularColor);
vec3 pbrEnergyCompensation(vec3 specularColor, float perceptualRoughness, float nv);
vec3 clampRadiance(vec3 c);
float fsMicroShadow(float nl, float ao); // deferredUtil.glsl: normal-map micro-shadows, 1 when off
float unpackRoughness(vec2 p);
float calcLegacyDistanceAttenuation(float distance, float falloff);
vec4 getNorm(vec2 screenpos);
vec4 getPosition(vec2 pos_screen);
vec2 getScreenXY(vec4 clip);
vec2 getScreenCoord(vec4 clip);
vec3 srgb_to_linear(vec3 c);
float getDepth(vec2 tc);

void pbrPunctual(vec3 diffuseColor, vec3 specularColor,
                    float perceptualRoughness,
                    float metallic,
                    vec3 n, // normal
                    vec3 v, // surface point to camera
                    vec3 l, // surface point to light
                    out float nl,
                    out vec3 diff,
                    out vec3 spec);

// <FS:Trish> FSRenderPhysicalLights (deferredUtil.glsl)
#ifdef FS_PHYSICAL_LIGHTS
void fsPbrPunctualSphere(vec3 diffuseColor, vec3 specularColor, float perceptualRoughness, float metallic,
                    vec3 n, vec3 v, vec3 lv, float light_radius, out float nl, out vec3 diff, out vec3 spec);
#endif
// </FS:Trish>

GBufferInfo getGBuffer(vec2 screenpos);
// <FS:Trish> Weather: the rain's wetness and puddles and the lying snow or sand, from the weather pass's layer
// (fsWeatherLayerF.glsl, fssnowpass.cpp), applied to the G-buffer read: the surface as the sun pass lights it
#ifdef FS_WEATHER
void fs_weather_gbuffer(inout GBufferInfo gb, vec2 tc);
#endif
// </FS:Trish>
// <FS:Trish> Avatar skin lighting (fsSkinUtil.glsl)
#ifdef FS_SKIN_LIGHTING
float fsSkinWeightGB(GBufferInfo gb, vec2 tc);
#endif
#ifdef FS_SKIN_DUAL_SPEC
vec3 fsSkinDualLobe(vec3 n, vec3 v, vec3 l, float perceptualRoughness);
vec3 fsSkinLegacySpecular(vec3 n, vec3 v, vec3 l, vec4 spec);
#endif
#ifdef FS_SKIN_TRANS_LOCAL
float fsSkinThickness(vec2 tc, vec3 pos, vec3 n);
vec3 fsSkinLocalTranslucency(vec3 albedo, vec3 n, vec3 l, float thickness_mm, float w, vec3 pos);
vec3 fsSkinAlbedo(GBufferInfo gb);
#endif
// </FS:Trish>
// <FS:Trish> Shadow maps of the local point lights (FSRenderLocalLightShadows, fsPointShadowMapF.glsl)
#ifdef FS_POINT_SHADOW_MAP
uniform int fs_lls_slot;                // this light's shadow map slot, -1 for none
vec3 fsPointShadowMap(int slot, vec3 pos, vec3 n, vec3 shading_light);
#endif
// </FS:Trish>

void main()
{
#ifdef FS_BATCHED_LIGHTS
    color = fs_light_color.rgb;
    falloff = fs_light_color.a;
    size = fs_light_size;
#endif
    vec3 final_color = vec3(0);
    vec2 tc          = getScreenCoord(vary_fragcoord);
    vec3 pos         = getPosition(tc).xyz;
    vec3 lv = trans_center.xyz - pos;
    if (size <= 0.0 || dot(lv, lv) >= size * size)
    {
        discard;
    }
    GBufferInfo gb = getGBuffer(tc);
    // <FS:Trish> Weather: the wet, puddled or covered surface (fsWeatherLayerF.glsl)
#ifdef FS_WEATHER
    fs_weather_gbuffer(gb, tc);
#endif
    // </FS:Trish>
    // <FS:Trish> How much of this pixel is avatar skin (fsSkinUtil.glsl), 0 elsewhere
#ifdef FS_SKIN_LIGHTING
    float fs_skin = fsSkinWeightGB(gb, tc);
#endif
    // </FS:Trish>

    vec3 n = gb.normal;
    if (dot(n, lv) <= 0.0)
    {
        // <FS:Trish> Skin: light through it from behind (FSRenderSkinTranslucencyLocal)
#ifdef FS_SKIN_TRANS_LOCAL
        if (fs_skin > 0.0)
        {
            vec3 fs_t = fsSkinLocalTranslucency(fsSkinAlbedo(gb), n, normalize(lv), fsSkinThickness(tc, pos, n), fs_skin, pos) *
                        color * calcLegacyDistanceAttenuation(length(lv) / size, falloff);
            if (dot(fs_t, fs_t) > 0.0)
            {
                frag_color = vec4(max(fs_t * (classic_mode > 0 ? 0.9 : 1.0), vec3(0.0)), 0.0);
                return;
            }
        }
#endif
        // </FS:Trish>
        discard;
    }

    vec3 diffuse = gb.albedo.rgb;
    vec4 spec    = gb.specular;

    vec3 v = -normalize(pos);
    float dist = length(lv) / size;
    float dist_atten = calcLegacyDistanceAttenuation(dist, falloff);

    if (GET_GBUFFER_FLAG(gb.gbufferFlag, GBUFFER_FLAG_HAS_PBR))
    {
        vec3 colorEmissive = gb.emissive.rgb;
        vec3 orm = spec.rgb;
        float perceptualRoughness = unpackRoughness(spec.ga);
        float metallic = orm.b;
        vec3 baseColor = diffuse.rgb;

        // The shared split, not a copy of it. Carrying an inlined duplicate is how the
        // deferred local lights came to disagree with the sun and IBL about a dielectric's
        // diffuse albedo -- same surface, different answer depending on what was lighting it.
        vec3 diffuseColor;
        vec3 specularColor;
        calcDiffuseSpecular(baseColor, metallic, diffuseColor, specularColor);

        vec3 intensity = dist_atten * color * PUNCTUAL_LIGHT_SCALE; // see deferredUtil.glsl -- must match every other site

        float nl = 0;
        vec3 diffPunc = vec3(0);
        vec3 specPunc = vec3(0);

        // <FS:Trish> A sphere light's highlight (FSRenderPhysicalLights), see fsPbrPunctualSphere in deferredUtil.glsl
#ifdef FS_PHYSICAL_LIGHTS
        fsPbrPunctualSphere(diffuseColor, specularColor, perceptualRoughness, metallic, n.xyz, v, lv, size, nl, diffPunc, specPunc);
#else
        // </FS:Trish>
        pbrPunctual(diffuseColor, specularColor, perceptualRoughness, metallic, n.xyz, v, normalize(lv), nl, diffPunc, specPunc);
        // <FS:Trish>
#endif
        // </FS:Trish>
        // <FS:Trish> Skin: the two-lobe specular in place of the single lobe (FSRenderSkinDualSpecular)
#ifdef FS_SKIN_DUAL_SPEC
        if (fs_skin > 0.0)
        {
            specPunc = mix(specPunc, fsSkinDualLobe(n, v, normalize(lv), perceptualRoughness), fs_skin);
        }
#endif
        // </FS:Trish>
        intensity *= fsMicroShadow(nl, orm.r);

        final_color += intensity* clampRadiance(nl * (diffPunc + specPunc));
    }
    else
    {
        // PBR computes its own half vector and angular terms in pbrPunctual.
        vec3 h, l;
        float nh, nl, nv, vh, lightDist;
        calcHalfVectors(lv, n, v, h, l, nh, nl, nv, vh, lightDist);

        if (dot(n, l) <= 0.0)
        {
            discard;
        }

        diffuse = srgb_to_linear(diffuse);
        spec.rgb = srgb_to_linear(spec.rgb);

        float lit = nl * dist_atten;

        final_color = color.rgb*lit*diffuse;

        if (spec.a > 0.0)
        {
            lit = min(nl*6.0, 1.0) * dist_atten;

            float sa = nh;
            float f = 1 - vh;
            float f2 = f * f;
            float fres = (f2 * f2 * f) * 0.4 + 0.5;
            float gtdenom = 2 * nh;
            float gt = max(0,(min(gtdenom * nv / vh, gtdenom * nl / vh)));

            if (nh > 0.0)
            {
                float scol = fres*blinnPhongLobe(nh, spec.a)*gt/(nh*max(nl, 1e-6));
                // <FS:Trish> Skin takes the two-lobe specular instead (FSRenderSkinDualSpecular)
#ifdef FS_SKIN_DUAL_SPEC
                final_color += lit*scol*color.rgb*spec.rgb * (1.0 - fs_skin);
#else
                final_color += lit*scol*color.rgb*spec.rgb;
#endif
                // </FS:Trish>
            }
        }
        // <FS:Trish> Skin: the two-lobe specular, also where the legacy material has none
#ifdef FS_SKIN_DUAL_SPEC
        if (fs_skin > 0.0)
        {
            final_color += fsSkinLegacySpecular(n, v, l, spec) * color.rgb * (dist_atten * fs_skin);
        }
#endif
        // </FS:Trish>

        // Bounded the same way the PBR branch above is. The specular term divides by two
        // cosines that calcHalfVectors only floors at 1e-6, and the Blinn-Phong LUT carries a
        // normalization of its own on top -- at grazing angles that product runs past what a
        // half-float target can hold, and an inf here spreads to the whole frame through bloom.
        // Colour-preserving, so a highlight that hits the ceiling dims rather than changing hue.
        final_color = clampRadiance(final_color);

        if (dot(final_color, final_color) <= 0.0)
        {
            discard;
        }
    }
    // <FS:Trish> Shadowed by the light's own shadow map, where it has one
#ifdef FS_POINT_SHADOW_MAP
    if (fs_lls_slot >= 0)
    {
        final_color *= fsPointShadowMap(fs_lls_slot, pos, n, trans_center.xyz);
    }
#endif
    // </FS:Trish>
    float final_scale = 1.0;
    if (classic_mode > 0)
        final_scale = 0.9;
    frag_color.rgb = max(final_color * final_scale, vec3(0));
    frag_color.a = 0.0;
}
