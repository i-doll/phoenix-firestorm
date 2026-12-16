/**
 * @file pbropaqueF.glsl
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

#ifdef FS_GDD_BINDLESS
#extension GL_ARB_bindless_texture : require
#endif


#ifndef IS_HUD

// deferred opaque implementation

#ifdef FS_GDD
// FSPerfGPUDrivenPBR (pbropaqueV.glsl): each draw's material constants, and with FS_GDD_BINDLESS its
// textures, arrive as flat inputs holding what the stock path puts in these uniforms
flat in vec4 fs_gdd_factors;
flat in vec3 fs_gdd_emissive;
#define minimum_alpha fs_gdd_factors.x
#define roughnessFactor fs_gdd_factors.y
#define metallicFactor fs_gdd_factors.z
#define emissiveColor fs_gdd_emissive
#ifdef FS_GDD_BINDLESS
flat in uvec4 fs_gdd_tex01;
flat in uvec4 fs_gdd_tex23;
#define diffuseMap sampler2D(fs_gdd_tex01.xy)
#define bumpMap sampler2D(fs_gdd_tex01.zw)
#define specularMap sampler2D(fs_gdd_tex23.xy)
#define emissiveMap sampler2D(fs_gdd_tex23.zw)
#endif
#endif

#ifndef FS_GDD_BINDLESS
uniform sampler2D diffuseMap;  //always in sRGB space
uniform sampler2D bumpMap;
uniform sampler2D emissiveMap;
uniform sampler2D specularMap; // Packed: Occlusion, Metal, Roughness
#endif

#ifndef FS_GDD
uniform float metallicFactor;
uniform float roughnessFactor;
uniform vec3 emissiveColor;
#endif

out vec4 frag_data[4];

in vec3 vary_position;
in vec4 vertex_color;
in vec3 vary_normal;
in vec3 vary_tangent;
flat in float vary_sign;

in vec2 base_color_texcoord;
in vec2 normal_texcoord;
in vec2 metallic_roughness_texcoord;
in vec2 emissive_texcoord;

#ifndef FS_GDD
uniform float minimum_alpha; // PBR alphaMode: MASK, See: mAlphaCutoff, setAlphaCutoff()
#endif

vec3 linear_to_srgb(vec3 c);
vec3 srgb_to_linear(vec3 c);

uniform vec4 clipPlane;
uniform float clipSign;

void mirrorClip(vec3 pos);
vec4 encodeNormal(vec3 n, float env, float gbuffer_flag);
vec4 encodeNormalGeo(vec3 n, vec3 geometric_normal, float gbuffer_flag);
vec4 packORM(vec3 orm);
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
void fs_avatar_weather(inout vec3 base, inout float rough, inout float metal, inout vec3 emissive, inout vec3 n, vec3 pos, vec2 uv, int slot, bool skin, out float cover);
void fs_avatar_weather_derivs(vec3 pos, vec2 uv);
#endif
// </FS:Trish>
float filterSpecularRoughness(float perceptualRoughness, vec3 n);
#ifdef FS_SPECULAR_AA
float fsSpecularAARoughness(float perceptualRoughness, vec3 n, vec3 mapNormal);
#endif

uniform mat3 normal_matrix;

// <FS:Trish> FSRenderNormalMapAO: occlusion from the normal map itself, for the many materials without an
// occlusion map. After Chan 2018 ("Material Advances in Call of Duty: WWII"), which integrates the normal map's
// slopes (dh/du = -n.x / n.z) into a height map offline and runs GTAO on it. Here the same is done locally, per
// pixel: the slopes four texels away and the pixel's own give each neighbour's height by the trapezoid rule, and
// its horizon elevation above the pixel's own tangent plane. For a neighbour at distance R that comes down to
//   sin(elevation) = (s_neighbour - s_here) R / 2 / (sqrt(h^2 + R^2) sqrt(1 + s_here^2))
// so a flat or evenly tilted surface is never occluded, only one whose slope bends up around it (a groove, a
// gap between bricks). Visibility is 1 - the mean of the four positive sines (two GTAO slices with a cosine
// weight), at two radii. 8 normal map taps, only with the setting on; 1 when off.
// The radii are in texels of the mip the pixel actually sees, and the taps read that mip: in texels of the full
// map, a distant surface's taps all landed in one filtered texel and its occlusion faded out, while the slopes
// they compare were already averaged over the footprint. The sine above depends only on slopes, not on the
// distance, so the same formula holds at every mip. Up close (mip 0) it is as before. Not for the default flat
// map (4 x 4) of a material without a normal map, which has nothing to occlude. Away from mip 0 the pixel's
// own slope is read again at that mip, a ninth tap.
uniform float fs_normal_map_ao; // FSRenderNormalMapAO ? its strength : 0

// a normal map tap; a BC5 normal map (FSRenderTextureCompressNormals) holds x and y only, blue reads 0: z rebuilt there
vec3 fsNormalMapAOTap(vec2 uv, float lod)
{
    vec3 t = textureLod(bumpMap, uv, lod).xyz;
    vec3 n = t * 2.0 - 1.0;
    if (t.z == 0.0)
    {
        n.z = sqrt(max(1.0 - dot(n.xy, n.xy), 0.0));
    }
    return n;
}

float fsNormalMapAOSlope(vec2 uv, int axis, float lod)
{
    vec3 n = fsNormalMapAOTap(uv, lod);
    return -n[axis] / max(n.z, 0.2);
}

float fsNormalMapAOVisibility(vec2 uv, vec2 slope, vec2 texel, float radius, float lod)
{
    float occ = 0.0;
    for (int axis = 0; axis < 2; ++axis)
    {
        vec2 offset = axis == 0 ? vec2(texel.x * radius, 0.0) : vec2(0.0, texel.y * radius);
        float s0 = slope[axis];
        float inv = inversesqrt(1.0 + s0 * s0);
        // forward: the neighbour's height over the pixel's own plane, and backward the same mirrored
        float sf = fsNormalMapAOSlope(uv + offset, axis, lod);
        float sb = fsNormalMapAOSlope(uv - offset, axis, lod);
        float hf = 0.5 * (s0 + sf) * radius;
        float hb = -0.5 * (s0 + sb) * radius;
        occ += max(0.5 * (sf - s0) * radius * inversesqrt(hf * hf + radius * radius) * inv, 0.0);
        occ += max(0.5 * (s0 - sb) * radius * inversesqrt(hb * hb + radius * radius) * inv, 0.0);
    }
    return 1.0 - clamp(occ * 0.25, 0.0, 1.0);
}

float fsNormalMapAO(vec2 uv, vec3 n)
{
    if (fs_normal_map_ao <= 0.0)
    {
        return 1.0;
    }
    vec2 size = vec2(textureSize(bumpMap, 0));
    if (max(size.x, size.y) <= 4.0)
    {
        return 1.0;     // the flat default (flatnormal.tga), uniform across the draw
    }
    // the isotropic mip of the footprint, as trilinear filtering picks it, kept to mips of 16 texels or more
    vec2 dx = dFdx(uv) * size;
    vec2 dy = dFdy(uv) * size;
    float lod = 0.5 * log2(max(max(dot(dx, dx), dot(dy, dy)), 1e-8));
    // Past that cap the taps read a finer mip than the pixel covers and shimmered on distant or narrow surfaces:
    // faded out over the next mip, and not taken at all past it
    float lod_max = max(log2(min(size.x, size.y)) - 4.0, 0.0);
    float fs_fade = 1.0 - clamp(lod - lod_max, 0.0, 1.0);
    if (fs_fade <= 0.0)
    {
        return 1.0;
    }
    lod = clamp(lod, 0.0, lod_max);
    vec2 texel = exp2(lod) / size;
    // the pixel's own slope from the same mip as its neighbours' (the caller's tap may be anisotropic, finer)
    if (lod > 0.0)
    {
        n = fsNormalMapAOTap(uv, lod);
    }
    vec2 slope = -n.xy / max(n.z, 0.2);
    float vis = 0.5 * (fsNormalMapAOVisibility(uv, slope, texel, 3.0, lod) + fsNormalMapAOVisibility(uv, slope, texel, 10.0, lod));
    return mix(1.0, vis, min(fs_normal_map_ao, 1.0) * fs_fade);
}
// </FS:Trish>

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

    vec4 basecolor = texture(diffuseMap, base_color_texcoord.xy).rgba;
    basecolor.rgb = srgb_to_linear(basecolor.rgb);

    basecolor *= vertex_color;


    vec3 col = basecolor.rgb;

    // from mikktspace.com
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
    vec3 tnorm = normalize( vNt.x * vT + vNt.y * vB + vNt.z * vN );

    // RGB = Occlusion, Roughness, Metal
    // default values, see LLViewerTexture::sDefaultPBRORMImagep
    //   occlusion 1.0
    //   roughness 0.0
    //   metal     0.0
    vec3 spec = texture(specularMap, metallic_roughness_texcoord.xy).rgb;

    spec.g *= roughnessFactor;
    spec.b *= metallicFactor;
    // <FS:Trish> FSRenderNormalMapAO: the lower of the authored occlusion and the normal map's own, so a
    // material that has an occlusion map isn't darkened twice for the same detail
    spec.r = min(spec.r, fsNormalMapAO(normal_texcoord.xy, vNt));
    // </FS:Trish>

    // Widen roughness by whatever normal detail this pixel lost to minification, before the
    // value is frozen into the GBuffer -- every light that reads it then gets the corrected
    // lobe, and it costs one evaluation instead of one per light.
#ifdef FS_SPECULAR_AA
    spec.g = fsSpecularAARoughness(spec.g, tnorm, vNt);
#else
    spec.g = filterSpecularRoughness(spec.g, tnorm);
#endif

    // <FS:Trish> No emissive factor (the glTF default, 0, which most materials keep): the map's
    // fetch would be multiplied by 0, so it is skipped. The test is per draw (a uniform, or a
    // flat input with FS_GDD), so every fragment takes the same branch.
    //vec3 emissive = emissiveColor;
    //emissive *= srgb_to_linear(texture(emissiveMap, emissive_texcoord.xy).rgb);
    vec3 emissive = vec3(0.0);
    if (any(greaterThan(emissiveColor, vec3(0.0))))
    {
        emissive = emissiveColor * srgb_to_linear(texture(emissiveMap, emissive_texcoord.xy).rgb);
    }
    // </FS:Trish>

    tnorm *= gl_FrontFacing ? 1.0 : -1.0;

    //spec.rgb = vec3(1,1,0);
    //col = vec3(0,0,0);
    //emissive = vary_tangent.xyz*0.5+0.5;
    //emissive = vec3(sign*0.5+0.5);
    //emissive = vNt * 0.5 + 0.5;
    //emissive = tnorm*0.5+0.5;
    // See: C++: addDeferredAttachments(), GLSL: softenLightF
    mirrorClip(vary_position);
    // <FS:Trish> FSRenderAlphaCoverage: distant leaves keep their coverage (FS_ALPHA_SCALE, LLShaderMgr::loadShaderFile)
#ifdef FS_ALPHA_COVERAGE
    float fs_alpha_test = basecolor.a;
    if (minimum_alpha > 0.0)
    {
        fs_alpha_test *= FS_ALPHA_HASH * FS_ALPHA_SCALE(FS_ALPHA_LOD(diffuseMap, base_color_texcoord.xy));
    }
    if (fs_alpha_test < minimum_alpha)
#else
    if (basecolor.a < minimum_alpha)
#endif
    // </FS:Trish>
    {
        discard;
    }

    // <FS:Trish> Weather: snow and wetness on avatars
    float fs_av_flag = FS_MASK_FLAG(GBUFFER_FLAG_HAS_PBR, minimum_alpha > 0.0);
#ifdef FS_AVATAR_WEATHER
    float fs_av_cover;
    fs_avatar_weather(col, spec.g, spec.b, emissive, tnorm, vary_position, fs_av_uv, fs_av_slot, fs_avatar_weather_skin(), fs_av_cover);
    fs_av_flag = fs_avatar_weather_flag(fs_av_flag, fs_av_cover);
#endif
    // </FS:Trish>

    frag_data[0] = max(vec4(col, 0.0), vec4(0));                                                   // Diffuse
    frag_data[1] = packORM(max(spec.rgb, vec3(0)));  // Occlusion, Roughness (green+alpha), Metal
    // Geometric normal in place of environment intensity: PBR never reads the latter, and
    // the deferred passes have no other way to know where the surface actually faces once a
    // normal map has moved tnorm.
    //frag_data[2] = encodeNormalGeo(tnorm, normalize(vary_normal) * (gl_FrontFacing ? 1.0 : -1.0), FS_MASK_FLAG(GBUFFER_FLAG_HAS_PBR, minimum_alpha > 0.0));
    frag_data[2] = encodeNormalGeo(tnorm, normalize(vary_normal) * (gl_FrontFacing ? 1.0 : -1.0), fs_av_flag); // <FS:Trish/> Weather

#if defined(HAS_EMISSIVE)
    frag_data[3] = max(vec4(emissive,0), vec4(0));                                                // PBR sRGB Emissive
#endif
}

#else

// forward fullbright implementation for HUDs

uniform sampler2D diffuseMap;  //always in sRGB space

uniform vec3 emissiveColor;
uniform sampler2D emissiveMap;

out vec4 frag_color;

in vec3 vary_position;
in vec4 vertex_color;

in vec2 base_color_texcoord;
in vec2 emissive_texcoord;

uniform float minimum_alpha; // PBR alphaMode: MASK, See: mAlphaCutoff, setAlphaCutoff()

vec3 linear_to_srgb(vec3 c);
vec3 srgb_to_linear(vec3 c);

void main()
{
    vec4 basecolor = texture(diffuseMap, base_color_texcoord.xy).rgba;

    basecolor.a *= vertex_color.a;

    if (basecolor.a < minimum_alpha)
    {
        discard;
    }

    vec3 col = vertex_color.rgb * srgb_to_linear(basecolor.rgb);

    // <FS:Trish> No emissive factor: no fetch, as in the deferred path above
    //vec3 emissive = emissiveColor;
    //emissive *= srgb_to_linear(texture(emissiveMap, emissive_texcoord.xy).rgb);
    vec3 emissive = vec3(0.0);
    if (any(greaterThan(emissiveColor, vec3(0.0))))
    {
        emissive = emissiveColor * srgb_to_linear(texture(emissiveMap, emissive_texcoord.xy).rgb);
    }
    // </FS:Trish>

    col += emissive;

    // HUDs are rendered after gamma correction, output in sRGB space
    frag_color.rgb = linear_to_srgb(col);
    frag_color.a = 0.0;
}

#endif

