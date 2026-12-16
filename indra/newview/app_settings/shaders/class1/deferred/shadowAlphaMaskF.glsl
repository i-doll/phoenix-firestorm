/**
 * @file shadowAlphaMaskF.glsl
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

out vec4 frag_color;

in vec4 post_pos;
in float target_pos_x;
in vec4 vertex_color;
in vec2 vary_texcoord0;
uniform float minimum_alpha;
uniform float fs_shelter_min_alpha; // <FS:Trish/> Weather

void main()
{
    float alpha = diffuseLookup(vary_texcoord0.xy).a;

    // <FS:Trish> FSRenderAlphaCoverage: distant leaves keep their coverage (FS_ALPHA_SCALE, LLShaderMgr::loadShaderFile)
#ifdef FS_ALPHA_COVERAGE
    // <FS:Trish> Weather: not in the shelter map's pass, whose point sample (fs_shelter_lod_bias) needs no scale
    //if (alpha * FS_ALPHA_SCALE(fsDiffuseLookupLod(vary_texcoord0.xy)) < minimum_alpha)
    if (alpha * (fs_shelter_lod_bias < 0.0 ? 1.0 : FS_ALPHA_SCALE(fsDiffuseLookupLod(vary_texcoord0.xy))) < minimum_alpha)
    // </FS:Trish>
#else
    if (alpha < minimum_alpha)
#endif
    // </FS:Trish>
    {
        discard;
    }

#if !defined(IS_FULLBRIGHT)
    alpha *= vertex_color.a;
#endif

    // <FS:Trish> Weather: the shelter map counts a surface from this alpha (after the tint) whole,
    // without the stipple below; 0 outside that pass
    if (fs_shelter_min_alpha > 0.0)
    {
        if (alpha < fs_shelter_min_alpha)
        {
            discard;
        }
        // the shelter map's colour (FSShelterMap::porous): the top of a porous caster in red, of one whose
        // texture is whole (mean alpha from 0.7: an opaque texture in alpha mask mode, a roof) in green
        fs_shelter_bias_add = 20.0; // the last mip
        float fs_mean = diffuseLookup(vary_texcoord0.xy).a;
        frag_color = fs_mean < 0.7 ? vec4(gl_FragCoord.z, 1.0, 0.0, 1.0) : vec4(1.0, gl_FragCoord.z, 0.0, 1.0);
        return;
    }
    // </FS:Trish>

    if (alpha < 0.05) // treat as totally transparent
    {
        discard;
    }

    if (alpha < 0.88) // treat as semi-transparent
    {
        if (fract(0.5*floor(target_pos_x / post_pos.w )) < 0.25)
        {
            discard;
        }
    }

    frag_color = vec4(1,1,1,1);
}
