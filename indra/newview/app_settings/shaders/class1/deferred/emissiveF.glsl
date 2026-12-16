/**
 * @file emissiveF.glsl
 *
 * $LicenseInfo:firstyear=2005&license=viewerlgpl$
 * Second Life Viewer Source Code
 * Copyright (C) 2005, Linden Research, Inc.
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

in vec4 vertex_color;
in vec2 vary_texcoord0;
// <FS:Trish> Weather: glow goes dark under the snow on avatars (fsAvatarWeatherF.glsl)
#ifdef FS_AVATAR_WEATHER
uniform int fs_av_slot; // the avatar's slot, LLRenderPass::fsApplyAvatarWeather
in vec3 fs_av_normal;
in vec2 fs_av_uv;
float fs_avatar_weather_glow(vec3 n, vec2 uv, int slot);
#endif
// </FS:Trish>

// <FS:Trish> Soft particles (FSRenderSoftParticles): the glow fades with the particle
#ifdef FS_SOFT_PARTICLES
float fsSoftParticleFade(); // fsSoftParticlesF.glsl
#endif
// </FS:Trish>

void main()
{
    // NOTE: when this shader is used, only alpha is being written to
    float a = diffuseLookup(vary_texcoord0.xy).a*vertex_color.a;
    frag_color = max(vec4(0, 0, 0, a), vec4(0));
#ifdef FS_SOFT_PARTICLES
    frag_color.a *= fsSoftParticleFade(); // <FS:Trish/> soft particles
#endif
#ifdef FS_AVATAR_WEATHER
    frag_color.a *= fs_avatar_weather_glow(normalize(fs_av_normal), fs_av_uv, fs_av_slot); // <FS:Trish/> Weather
#endif
}

