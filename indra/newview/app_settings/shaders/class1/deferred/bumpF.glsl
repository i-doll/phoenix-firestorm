/**
 * @file bumpF.glsl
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

out vec4 frag_data[4];

uniform float minimum_alpha;
uniform sampler2D diffuseMap;
uniform sampler2D bumpMap;

in vec3 vary_mat0;
in vec3 vary_mat1;
in vec3 vary_mat2;

in vec4 vertex_color;
in vec2 vary_texcoord0;
in vec3 vary_position;

void mirrorClip(vec3 pos);
vec4 encodeNormal(vec3 n, float env, float gbuffer_flag);
// <FS:Trish> Weather: snow and wetness on avatars (fsAvatarWeatherF.glsl)
#ifdef FS_AVATAR_WEATHER
uniform int fs_av_slot; // the avatar's slot, LLRenderPass::fsApplyAvatarWeather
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
    vec4 col = texture(diffuseMap, vary_texcoord0.xy);

    vec3 norm = texture(bumpMap, vary_texcoord0.xy).rgb * 2.0 - 1.0;

    vec3 tnorm = vec3(dot(norm,vary_mat0),
            dot(norm,vary_mat1),
            dot(norm,vary_mat2));

    vec3 nvn = normalize(tnorm);
#ifdef FS_SPECULAR_AA
    float glossiness = 1.0 - fsSpecularAARoughness(1.0 - vertex_color.a, nvn, norm);
#else
    float glossiness = 1.0 - filterSpecularRoughness(1.0 - vertex_color.a, nvn);
#endif

    // Evaluate normal derivatives before any potentially non-uniform discard.
    mirrorClip(vary_position);
    // <FS:Trish> FSRenderAlphaCoverage: distant leaves keep their coverage (FS_ALPHA_SCALE, LLShaderMgr::loadShaderFile)
#ifdef FS_ALPHA_COVERAGE
    float fs_alpha_test = col.a;
    if (minimum_alpha > 0.0)
    {
        fs_alpha_test *= FS_ALPHA_HASH * FS_ALPHA_SCALE(FS_ALPHA_LOD(diffuseMap, vary_texcoord0.xy));
    }
    if (fs_alpha_test < minimum_alpha)
#else
    if (col.a < minimum_alpha)
#endif
    // </FS:Trish>
    {
        discard;
    }
    col *= vertex_color;

    frag_data[0] = vec4(col.rgb, 0.0);
    frag_data[1] = vec4(vertex_color.aaa, glossiness); // spec
    //frag_data[1] = vec4(vec3(vertex_color.a), vertex_color.a+(1.0-vertex_color.a)*vertex_color.a); // spec - from former class3 - maybe better, but not so well tested
    // <FS:Trish> Marked like the other alpha masked writers, so masked shiny-bump leaves are backlit too (FSRenderFoliage)
    //frag_data[2] = encodeNormal(nvn, vertex_color.a, GBUFFER_FLAG_HAS_ATMOS);
    // Weather: snow and wetness on avatars, onto the legacy G-buffer values
    //frag_data[2] = encodeNormal(nvn, vertex_color.a, FS_MASK_FLAG(GBUFFER_FLAG_HAS_ATMOS, minimum_alpha > 0.0));
    float fs_av_env = vertex_color.a;
    float fs_av_flag = FS_MASK_FLAG(GBUFFER_FLAG_HAS_ATMOS, minimum_alpha > 0.0);
#ifdef FS_AVATAR_WEATHER
    float fs_av_cover;
    fs_avatar_weather_legacy(frag_data[0], frag_data[1], fs_av_env, nvn, vary_position, fs_av_uv, fs_av_slot, fs_avatar_weather_skin(), fs_av_cover);
    fs_av_flag = fs_avatar_weather_flag(fs_av_flag, fs_av_cover);
#endif
    frag_data[2] = encodeNormal(nvn, fs_av_env, fs_av_flag);
    // </FS:Trish>

#if defined(HAS_EMISSIVE)
    frag_data[3] = vec4(0, 0, 0, 0);
#endif
}
