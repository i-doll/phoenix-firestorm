/**
 * @file pbrShadowAlphaMaskF.glsl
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

out vec4 frag_color;

uniform sampler2D diffuseMap;

in vec4 post_pos;
in float target_pos_x;
in vec4 vertex_color;
in vec2 vary_texcoord0;
uniform float minimum_alpha;

void main()
{
    float alpha = texture(diffuseMap,vary_texcoord0.xy).a * vertex_color.a;

    // <FS:Trish> FSRenderAlphaCoverage: distant leaves keep their coverage (FS_ALPHA_SCALE, LLShaderMgr::loadShaderFile)
#ifdef FS_ALPHA_COVERAGE
    // <FS:Trish> Weather: not in the shelter map's pass, whose point sample (fs_shelter_lod_bias) needs no scale
    //if (alpha * FS_ALPHA_SCALE(FS_ALPHA_LOD(diffuseMap, vary_texcoord0.xy)) < minimum_alpha)
    if (alpha * (fs_shelter_lod_bias < 0.0 ? 1.0 : FS_ALPHA_SCALE(FS_ALPHA_LOD(diffuseMap, vary_texcoord0.xy))) < minimum_alpha)
    // </FS:Trish>
#else
    if (alpha < minimum_alpha)
#endif
    // </FS:Trish>
    {
        discard;
    }

    // <FS:Trish> Weather: the shelter map (FSShelterMap::porous): the top of a porous caster in red, of one whose
    // texture is whole (mean alpha from 0.7: an opaque texture in alpha mask mode, a roof) in green
    if (fs_shelter_lod_bias < 0.0)
    {
        fs_shelter_bias_add = 20.0; // the last mip
        float fs_mean = texture(diffuseMap, vary_texcoord0.xy).a;
        frag_color = fs_mean < 0.7 ? vec4(gl_FragCoord.z, 1.0, 0.0, 1.0) : vec4(1.0, gl_FragCoord.z, 0.0, 1.0);
        return;
    }
    // </FS:Trish>
    frag_color = vec4(1,1,1,1);
}
