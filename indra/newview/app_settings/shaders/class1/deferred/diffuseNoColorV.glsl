/**
 * @file diffuseNoColorV.glsl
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

uniform mat3 normal_matrix;
uniform mat4 texture_matrix0;
uniform mat4 modelview_projection_matrix;

in vec3 position;
in vec3 normal;
in vec2 texcoord0;

out vec3 vary_normal;

out vec2 vary_texcoord0;
// <FS:Trish> Weather: the raw texture coordinates, for the snow patches (fsAvatarWeatherF.glsl)
#ifdef FS_AVATAR_WEATHER
out vec3 fs_av_rest_n; // the rest pose normal of a rigged or system mesh, 0 for anything else (fsAvatarWeatherF.glsl)
out vec3 fs_av_rest_p; // with fs_av_rest_n: the rest pose position (object space), for the snow's patches
uniform mat4 modelview_matrix;
out vec2 fs_av_uv;
out vec3 fs_av_pos; // eye space, for the snow's tangent frame
#endif
// </FS:Trish>

void main()
{
    //transform vertex
    gl_Position = modelview_projection_matrix * vec4(position.xyz, 1.0);
    vary_texcoord0 = (texture_matrix0 * vec4(texcoord0,0,1)).xy;
    // <FS:Trish> Weather
#ifdef FS_AVATAR_WEATHER
    fs_av_rest_n = vec3(0.0); // no rest pose here: placed by its normal as drawn
    fs_av_rest_p = vec3(0.0);
    fs_av_uv = texcoord0;
    fs_av_pos = (modelview_matrix * vec4(position.xyz, 1.0)).xyz;
#endif
    // </FS:Trish>

    vary_normal = normalize(normal_matrix * normal);
}
