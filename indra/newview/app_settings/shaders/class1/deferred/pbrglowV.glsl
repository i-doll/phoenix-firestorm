/**
 * @file pbgglowV.glsl
 *
 * $LicenseInfo:firstyear=2023&license=viewerlgpl$
 * Second Life Viewer Source Code
 * Copyright (C) 2023, Linden Research, Inc.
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

#ifdef RIGGED_PRECISE_MATH
invariant gl_Position;
precise gl_Position;
#endif


#ifdef HAS_SKIN
uniform mat4 modelview_matrix;
uniform mat4 projection_matrix;
mat3x4 getSkinBlend();
vec4 skinTransformH(mat3x4 b, vec3 pos, mat4 m);
#else
uniform mat4 modelview_projection_matrix;
#endif

uniform mat4 texture_matrix0;

uniform vec4[2] texture_base_color_transform;
uniform vec4[2] texture_emissive_transform;

in vec3 position;
in vec4 emissive;

in vec2 texcoord0;

out vec2 base_color_texcoord;
out vec2 emissive_texcoord;

out vec4 vertex_emissive;
// <FS:Trish> Weather: the normal (eye space) and raw texture coordinates, for the snow's cover (fsAvatarWeatherF.glsl)
#ifdef FS_AVATAR_WEATHER
out vec3 fs_av_rest_n; // the rest pose normal of a rigged or system mesh, 0 for anything else (fsAvatarWeatherF.glsl)
out vec3 fs_av_rest_p; // with fs_av_rest_n: the rest pose position (object space), for the snow's patches
#ifdef HAS_SKIN
vec3 fsAvatarRestNormal(vec3 n); // objectSkinV.glsl
#endif
uniform mat3 normal_matrix;
in vec3 normal;
out vec3 fs_av_normal;
out vec2 fs_av_uv;
#ifdef HAS_SKIN
vec3 skinNormal(mat3x4 b, vec3 pos, vec3 dir, mat4 m);
#endif
#endif
// </FS:Trish>

vec2 texture_transform(vec2 vertex_texcoord, vec4[2] khr_gltf_transform, mat4 sl_animation_transform);

void main()
{
#ifdef HAS_SKIN
    vec3 pos = skinTransformH(getSkinBlend(), position.xyz, modelview_matrix).xyz;

    gl_Position = projection_matrix*vec4(pos,1.0);
#else
    //transform vertex
    gl_Position = modelview_projection_matrix * vec4(position.xyz, 1.0);
#endif

    base_color_texcoord = texture_transform(texcoord0, texture_base_color_transform, texture_matrix0);
    emissive_texcoord = texture_transform(texcoord0, texture_emissive_transform, texture_matrix0);

    vertex_emissive = emissive;
    // <FS:Trish> Weather
#ifdef FS_AVATAR_WEATHER
#if defined(HAS_SKIN)
    fs_av_rest_n = fsAvatarRestNormal(normal); // objectSkinV.glsl: 0 for vertices skinned earlier this frame
    fs_av_rest_p = position;
#else
    fs_av_rest_n = vec3(0.0); // a rigid attachment: placed by its normal as drawn
    fs_av_rest_p = vec3(0.0);
#endif
#ifdef HAS_SKIN
    fs_av_normal = skinNormal(getSkinBlend(), position.xyz, normal, modelview_matrix);
#else
    fs_av_normal = normal_matrix * normal;
#endif
    fs_av_uv = texcoord0;
#endif
    // </FS:Trish>
}
