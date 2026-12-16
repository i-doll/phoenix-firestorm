/**
 * @file class3\deferred\multiPointLightF.glsl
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

uniform vec3  env_mat[3];
uniform float sun_wash;
uniform int   light_count;
uniform vec4  light[LIGHT_COUNT];     // .w = size; see C++ fullscreen_lights.push_back()
uniform vec4  light_col[LIGHT_COUNT]; // .a = falloff

uniform vec2  screen_res;
uniform float far_z;
uniform mat4  inv_proj;
uniform int classic_mode;

in vec4 vary_fragcoord;

void calcHalfVectors(vec3 lv, vec3 n, vec3 v, out vec3 h, out vec3 l, out float nh, out float nl, out float nv, out float vh, out float lightDist);
float blinnPhongLobe(float nh, float glossiness);
void calcDiffuseSpecular(vec3 baseColor, float metallic, inout vec3 diffuseColor, inout vec3 specularColor);
vec3 pbrEnergyCompensation(vec3 specularColor, float perceptualRoughness, float nv);
vec3 clampRadiance(vec3 c);
float fsMicroShadow(float nl, float ao); // deferredUtil.glsl: normal-map micro-shadows, 1 when off
float unpackRoughness(vec2 p);
float calcLegacyDistanceAttenuation(float distance, float falloff);
vec4 getPosition(vec2 pos_screen);
vec4 getNorm(vec2 screenpos);
vec2 getScreenXY(vec4 clip);
vec2 getScreenCoord(vec4 clip);
vec3 srgb_to_linear(vec3 c);

// Util
vec3 hue_to_rgb(float hue);

void pbrPunctual(vec3 diffuseColor, vec3 specularColor,
                    float perceptualRoughness,
                    float metallic,
                    vec3 n, // normal
                    vec3 v, // surface point to camera
                    vec3 l, // surface point to light
                    out float nl,
                    out vec3 diff,
                    out vec3 spec);
// <FS:Trish> The same with the pixel's multiple-scattering factor passed in (deferredUtil.glsl):
// taken once before the loop instead of a LUT fetch per light
void pbrPunctual(vec3 diffuseColor, vec3 specularColor,
                    float perceptualRoughness,
                    float metallic,
                    vec3 n,
                    vec3 v,
                    vec3 l,
                    out float nl,
                    out vec3 diff,
                    out vec3 spec,
                    vec3 ms_comp);
vec3 fsPbrMultiscatterComp(vec3 specularColor, float perceptualRoughness, vec3 n, vec3 v);
// FSRenderPhysicalLights (deferredUtil.glsl)
#ifdef FS_PHYSICAL_LIGHTS
void fsPbrPunctualSphere(vec3 diffuseColor, vec3 specularColor, float perceptualRoughness, float metallic,
                    vec3 n, vec3 v, vec3 lv, float light_radius, out float nl, out vec3 diff, out vec3 spec,
                    vec3 ms_comp);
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
uniform int fs_lls_slots[LIGHT_COUNT];  // per light: its shadow map slot, -1 for none
//vec3 fsPointShadowMap(int slot, vec3 pos, vec3 n, vec3 shading_light);
// The surface's position and normal along the agent axes, taken once per pixel
vec3 fsPointShadowPosAgent(vec3 pos);
vec3 fsPointShadowDirAgent(vec3 v);
vec3 fsPointShadowMapAgent(int slot, vec3 pos_agent, vec3 n_agent, vec3 shading_light);
#endif
// </FS:Trish>

void main()
{
    vec3 final_color = vec3(0, 0, 0);
    vec2 tc          = getScreenCoord(vary_fragcoord);
    vec3 pos         = getPosition(tc).xyz;
    if (pos.z < far_z)
    {
        // <FS:Trish> Nothing added instead of discard (the pass blends additively, without depth):
        // a discard ahead of the light loop's shadow map lookups can hang AMD GPUs
        //discard;
        frag_color = vec4(0.0);
        return;
        // </FS:Trish>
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
    // <FS:Trish> Skin: how thick it is where lights may shine through it from behind, once for
    // every light (FSRenderSkinTranslucencyLocal)
#ifdef FS_SKIN_TRANS_LOCAL
    float fs_thick = fs_skin > 0.0 ? fsSkinThickness(tc, pos, gb.normal) : 0.0;
    vec3 fs_albedo = fsSkinAlbedo(gb);
#endif
    // </FS:Trish>

    vec3 n = gb.normal;
    // <FS:Trish> Along the agent axes once, not once per shadowed light
#ifdef FS_POINT_SHADOW_MAP
    vec3 fs_pos_agent = fsPointShadowPosAgent(pos);
    vec3 fs_n_agent = fsPointShadowDirAgent(n);
#endif
    // </FS:Trish>

    vec4 spec    = gb.specular;
    vec3 diffuse = gb.albedo.rgb;

    vec3  h, l, v = -normalize(pos);
    float nh, nv, vh, lightDist;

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
        // <FS:Trish/> Multiple-scattering factor (FSRenderMultiscatter), the same for every light of the pixel
        vec3 fs_ms_comp = fsPbrMultiscatterComp(specularColor, perceptualRoughness, n, v);

        for (int light_idx = 0; light_idx < LIGHT_COUNT; ++light_idx)
        {
            vec3  lightColor = light_col[ light_idx ].rgb; // Already in linear, see pipeline.cpp: volume->getLightLinearColor();
            float falloff    = light_col[ light_idx ].a;
            float lightSize  = light[ light_idx ].w;
            vec3  lv         = light[ light_idx ].xyz - pos;

            lightDist = length(lv);

            float dist = lightDist / lightSize;
            // A back-facing light gives NdotL = 0 inside pbrPunctual, so its contribution is
            // exactly zero -- skip the BRDF rather than evaluate it and multiply by nothing.
            if (dist <= 1.0 && dot(n, lv) > 0.0)
            {
                lv /= max(lightDist, 1e-8);

                float dist_atten = calcLegacyDistanceAttenuation(dist, falloff);

                vec3 intensity = dist_atten * lightColor * PUNCTUAL_LIGHT_SCALE;
                float nl = 0;
                vec3 diff = vec3(0);
                vec3 specPunc = vec3(0);
                // <FS:Trish> The pixel's multiple-scattering factor, taken once before the loop
                //pbrPunctual(diffuseColor, specularColor, perceptualRoughness, metallic, n.xyz, v, lv, nl, diff, specPunc);
#ifdef FS_PHYSICAL_LIGHTS
                // A sphere light's highlight (FSRenderPhysicalLights), see fsPbrPunctualSphere in deferredUtil.glsl
                fsPbrPunctualSphere(diffuseColor, specularColor, perceptualRoughness, metallic, n.xyz, v, light[ light_idx ].xyz - pos, lightSize, nl, diff, specPunc, fs_ms_comp);
#else
                pbrPunctual(diffuseColor, specularColor, perceptualRoughness, metallic, n.xyz, v, lv, nl, diff, specPunc, fs_ms_comp);
#endif
                // </FS:Trish>
                // <FS:Trish> Skin: the two-lobe specular in place of the single lobe (FSRenderSkinDualSpecular)
#ifdef FS_SKIN_DUAL_SPEC
                if (fs_skin > 0.0)
                {
                    specPunc = mix(specPunc, fsSkinDualLobe(n, v, lv, perceptualRoughness), fs_skin);
                }
#endif
                // </FS:Trish>
                intensity *= fsMicroShadow(nl, orm.r);
                // <FS:Trish> Shadowed by the light's own shadow map, where it has one
#ifdef FS_POINT_SHADOW_MAP
                if (fs_lls_slots[light_idx] >= 0)
                {
                    //intensity *= fsPointShadowMap(fs_lls_slots[light_idx], pos, n, light[light_idx].xyz);
                    intensity *= fsPointShadowMapAgent(fs_lls_slots[light_idx], fs_pos_agent, fs_n_agent, light[light_idx].xyz);
                }
#endif
                // </FS:Trish>
                final_color += intensity * clampRadiance(nl * (diff + specPunc));
            }
            // <FS:Trish> Skin: light through it from behind (FSRenderSkinTranslucencyLocal)
#ifdef FS_SKIN_TRANS_LOCAL
            else if (fs_thick > 0.0 && dist <= 1.0)
            {
                final_color += fsSkinLocalTranslucency(fs_albedo, n, lv / max(lightDist, 1e-8), fs_thick, fs_skin, pos) *
                               lightColor * calcLegacyDistanceAttenuation(dist, falloff);
            }
#endif
            // </FS:Trish>
        }
    }
    else
    {
        diffuse = srgb_to_linear(diffuse);
        spec.rgb = srgb_to_linear(spec.rgb);

        // As of OSX 10.6.7 ATI Apple's crash when using a variable size loop
        for (int i = 0; i < LIGHT_COUNT; ++i)
        {
            vec3  lv   = light[i].xyz - pos;
            float dist = length(lv);
            dist /= light[i].w;
            if (dist <= 1.0)
            {
                float nl = dot(n, lv);
                if (nl > 0.0)
                {
                    float lightDist;
                    calcHalfVectors(lv, n, v, h, l, nh, nl, nv, vh, lightDist);

                    float fa         = light_col[i].a;
                    float dist_atten = calcLegacyDistanceAttenuation(dist, fa);

                    float lit = nl * dist_atten;

                    vec3 col = light_col[i].rgb * lit * diffuse;

                    if (spec.a > 0.0)
                    {
                        lit        = min(nl * 6.0, 1.0) * dist_atten;
                        float f = 1 - vh;
                        float f2 = f * f;
                        float fres = (f2 * f2 * f) * 0.4 + 0.5;

                        float gtdenom = 2 * nh;
                        float gt      = max(0, min(gtdenom * nv / vh, gtdenom * nl / vh));

                        if (nh > 0.0)
                        {
                            float scol = fres * blinnPhongLobe(nh, spec.a) * gt / (nh * max(nl, 1e-6));
                            // <FS:Trish> Skin takes the two-lobe specular instead (FSRenderSkinDualSpecular)
#ifdef FS_SKIN_DUAL_SPEC
                            col += lit * scol * light_col[i].rgb * spec.rgb * (1.0 - fs_skin);
#else
                            col += lit * scol * light_col[i].rgb * spec.rgb;
#endif
                            // </FS:Trish>
                        }
                    }
                    // <FS:Trish> Skin: the two-lobe specular, also where the legacy material has none
#ifdef FS_SKIN_DUAL_SPEC
                    if (fs_skin > 0.0)
                    {
                        col += fsSkinLegacySpecular(n, v, l, spec) * light_col[i].rgb * (dist_atten * fs_skin);
                    }
#endif
                    // </FS:Trish>

                    // Bounded the same way the PBR branch above is. The specular term divides
                    // by two cosines that calcHalfVectors only floors at 1e-6, and the
                    // Blinn-Phong LUT carries a normalization of its own on top -- at grazing
                    // angles that product runs past what a half-float target can hold, and an
                    // inf here spreads to the whole frame through bloom. Colour-preserving, so
                    // a highlight that hits the ceiling dims rather than changing hue.
                    // <FS:Trish> Shadowed by the light's own shadow map, where it has one
#ifdef FS_POINT_SHADOW_MAP
                    if (fs_lls_slots[i] >= 0)
                    {
                        //col *= fsPointShadowMap(fs_lls_slots[i], pos, n, light[i].xyz);
                        col *= fsPointShadowMapAgent(fs_lls_slots[i], fs_pos_agent, fs_n_agent, light[i].xyz);
                    }
#endif
                    // </FS:Trish>
                    final_color += clampRadiance(col);
                }
                // <FS:Trish> Skin: light through it from behind (FSRenderSkinTranslucencyLocal)
#ifdef FS_SKIN_TRANS_LOCAL
                else if (fs_thick > 0.0)
                {
                    final_color += fsSkinLocalTranslucency(fs_albedo, n, normalize(lv), fs_thick, fs_skin, pos) *
                                   light_col[i].rgb * calcLegacyDistanceAttenuation(dist, light_col[i].a);
                }
#endif
                // </FS:Trish>
            }
        }
    }
    float final_scale = 1.0;
    if (classic_mode > 0)
        final_scale = 0.9;
    frag_color.rgb = max(final_color * final_scale, vec3(0));
    frag_color.a   = 0.0;

#ifdef IS_AMD_CARD
    // If it's AMD make sure the GLSL compiler sees the arrays referenced once by static index. Otherwise it seems to optimise the storage
    // away which leads to unfun crashes and artifacts.
    vec4 dummy1 = light[0];
    vec4 dummy2 = light_col[0];
    vec4 dummy3 = light[LIGHT_COUNT - 1];
    vec4 dummy4 = light_col[LIGHT_COUNT - 1];
    // <FS:Trish>
#ifdef FS_POINT_SHADOW_MAP
    int dummy5 = fs_lls_slots[0];
    int dummy6 = fs_lls_slots[LIGHT_COUNT - 1];
#endif
    // </FS:Trish>
#endif
}
