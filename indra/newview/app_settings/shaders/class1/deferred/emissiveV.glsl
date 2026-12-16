/**
 * @file emissiveV.glsl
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

#ifdef RIGGED_PRECISE_MATH
invariant gl_Position;
precise gl_Position;
#endif

uniform mat4 texture_matrix0;
uniform mat4 modelview_matrix;
uniform mat4 modelview_projection_matrix;

in vec3 position;
void passTextureIndex();
in vec4 emissive;
in vec2 texcoord0;

void calcAtmospherics(vec3 inPositionEye);

vec3 atmosAmbient();
vec3 atmosAffectDirectionalLight(float lightIntensity);

out vec4 vertex_color;
out vec2 vary_texcoord0;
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

#ifdef HAS_SKIN
mat3x4 getSkinBlend();
vec4 skinTransformH(mat3x4 b, vec3 pos, mat4 m);
uniform mat4 projection_matrix;
#endif

void main()
{
    //transform vertex
    passTextureIndex();

#ifdef HAS_SKIN
    vec4 pos = skinTransformH(getSkinBlend(), position.xyz, modelview_matrix);
    gl_Position = projection_matrix * pos;
#else
    gl_Position = modelview_projection_matrix * vec4(position.xyz, 1.0);
    vec4 pos = (modelview_matrix * vec4(position.xyz, 1.0));
#endif

    vary_texcoord0 = (texture_matrix0 * vec4(texcoord0,0,1)).xy;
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

    calcAtmospherics(pos.xyz);

    vertex_color = emissive;


}
