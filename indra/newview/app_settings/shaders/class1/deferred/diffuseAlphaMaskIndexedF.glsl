/**
 * @file diffuseAlphaMaskIndexedF.glsl
 *
 * $LicenseInfo:firstyear=2011&license=viewerlgpl$
 * Second Life Viewer Source Code
 * Copyright (C) 2011, Linden Research, Inc.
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

out vec4 frag_data[4];

in vec3 vary_normal;
in vec3 vary_position;

#ifdef FS_GDD_LEGACY
#define minimum_alpha fs_gdd_minimum_alpha
#else
uniform float minimum_alpha;
#endif

in vec4 vertex_color;
in vec2 vary_texcoord0;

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
    mirrorClip(vary_position);

    vec4 col = diffuseLookup(vary_texcoord0.xy) * vertex_color;

    // <FS:Trish> FSRenderAlphaCoverage: distant leaves keep their coverage (FS_ALPHA_SCALE, LLShaderMgr::loadShaderFile)
#ifdef FS_ALPHA_COVERAGE
    if (col.a * FS_ALPHA_HASH * FS_ALPHA_SCALE(fsDiffuseLookupLod(vary_texcoord0.xy)) < minimum_alpha)
#else
    if (col.a < minimum_alpha)
#endif
    // </FS:Trish>
    {
        discard;
    }

    frag_data[0] = vec4(col.rgb, 0.0);
    frag_data[1] = vec4(0,0,0,0);
    vec3 nvn = normalize(vary_normal);
    float fs_av_env = 0.0; // <FS:Trish/> Weather
    float fs_av_flag = FS_MASK_FLAG(GBUFFER_FLAG_HAS_ATMOS, minimum_alpha > 0.0); // <FS:Trish/> Weather
    // <FS:Trish> Weather: snow and wetness on avatars, onto the legacy G-buffer values
#ifdef FS_AVATAR_WEATHER
    float fs_av_cover;
    fs_avatar_weather_legacy(frag_data[0], frag_data[1], fs_av_env, nvn, vary_position, fs_av_uv, fs_av_slot, fs_avatar_weather_skin(), fs_av_cover);
    fs_av_flag = fs_avatar_weather_flag(fs_av_flag, fs_av_cover);
#endif
    //frag_data[2] = encodeNormal(nvn.xyz, 0, FS_MASK_FLAG(GBUFFER_FLAG_HAS_ATMOS, minimum_alpha > 0.0));
    frag_data[2] = encodeNormal(nvn.xyz, fs_av_env, fs_av_flag);
    // </FS:Trish>

#if defined(HAS_EMISSIVE)
    frag_data[3] = vec4(0);
#endif
}
