/**
 * @file class3/deferred/screenSpaceReflTraceF.glsl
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

out vec4 frag_color;

in vec2 vary_fragcoord;
in vec3 camera_ray;

uniform sampler2D sceneMap;

GBufferInfo getGBuffer(vec2 screenpos);
float getDepth(vec2 pos_screen);
vec4 getPositionWithDepth(vec2 pos_screen, float depth);
// <FS:Trish> FSRenderReverseZ, and the PBR roughness packed into two channels
bool isFarDepth(float d);
float unpackRoughness(vec2 p);
// </FS:Trish>

float tapScreenSpaceReflection(int totalSamples, vec2 tc, vec3 viewPos, vec3 n, inout vec4 collectedColor, sampler2D source, float glossiness);

// <FS:Trish> Weather: the weather pass's layer (fsWeatherLayerF.glsl, attached while FS_WEATHER)
#ifdef FS_WEATHER
// the same struct as in fsWeatherLayerF.glsl, member for member (shader files share no headers): change them together
struct FSWeatherTexel
{
    float cover;
    float puddle;
    float wet;
    float crest;
    vec3 n;
    vec3 color;
    float rough;
};
bool fs_wx_fetch(vec2 tc, out FSWeatherTexel t);
void fs_wx_rain(FSWeatherTexel t, inout vec3 base, inout float rough, inout float metal);
void fs_wx_cover(FSWeatherTexel t, inout vec3 base, inout float rough, inout float metal);
void fs_wx_normal(FSWeatherTexel t, inout vec3 n);
#endif
// </FS:Trish>

void main()
{
    vec2 tc = vary_fragcoord.xy;
    float depth = getDepth(tc);

    // skip sky pixels
    // <FS:Trish> FSRenderReverseZ
    //if (depth >= 1.0)
    if (isFarDepth(depth))
    // </FS:Trish>
    {
        frag_color = vec4(0.0);
        return;
    }

    GBufferInfo gb = getGBuffer(tc);
    vec3 pos = getPositionWithDepth(tc, depth).xyz;

    float glossiness;
    // <FS:Trish> Our G-buffer keeps the PBR roughness in green and alpha (packORM)
    //if (GET_GBUFFER_FLAG(gb.gbufferFlag, GBUFFER_FLAG_HAS_PBR))
    //    glossiness = 1.0 - gb.specular.a;   // RT1.a = perceptualRoughness
    //else
    //    glossiness = gb.specular.a;          // Legacy: a = glossiness
    if (GET_GBUFFER_FLAG(gb.gbufferFlag, GBUFFER_FLAG_HAS_PBR))
        glossiness = 1.0 - unpackRoughness(gb.specular.ga);
    else if (gb.envIntensity > 0.0)
        glossiness = 1.0;   // GCP: Blinn-Phong env reflections ignore roughness (sharp, like the probes and mirrors)
    else
        glossiness = gb.specular.a;
    // </FS:Trish>

    // <FS:Trish> Weather: puddles and wet ground reflect what the lighting pass will light: the weather pass's layer
    // (fsWeatherLayerF.glsl, drawn before this trace: FSSnowPass::renderBeforeSSR) changes the roughness and turns the
    // normal (a puddle is a near mirror, its rings tilting it) as the sun pass changes them, so the trace runs along
    // the puddle's own mirror direction and reaches puddles on rough ground, which it skipped before. The same single
    // ray, no jitter. fs_wx_on 0 (no layer, dry and bare): nothing changes.
#ifdef FS_WEATHER
    FSWeatherTexel fs_wx;
    if (fs_wx_fetch(tc, fs_wx))
    {
        vec3 fs_base = vec3(0.5); // unused: the trace needs the roughness and the normal only
        if (GET_GBUFFER_FLAG(gb.gbufferFlag, GBUFFER_FLAG_HAS_PBR))
        {
            float fs_rough = 1.0 - glossiness;
            float fs_metal = gb.specular.b;
            fs_wx_rain(fs_wx, fs_base, fs_rough, fs_metal);
            fs_wx_cover(fs_wx, fs_base, fs_rough, fs_metal);
            glossiness = 1.0 - fs_rough;
        }
        else
        {
            // as the sun pass's legacy branch: the gloss the rain adds makes the surface env shiny (a mirror trace),
            // and a whole cover leaves the snow's own roughness
            float fs_gloss = clamp(gb.specular.a, 0.0, 1.0);
            float fs_rough = 1.0 - fs_gloss;
            float fs_metal = 0.0;
            fs_wx_rain(fs_wx, fs_base, fs_rough, fs_metal);
            if (1.0 - fs_rough > fs_gloss)
            {
                glossiness = 1.0;
            }
            if (fs_wx.cover >= 1.0)
            {
                glossiness = 1.0 - fs_wx.rough;
            }
        }
        fs_wx_normal(fs_wx, gb.normal);
    }
#endif
    // </FS:Trish>

    vec4 ssrColor = vec4(0.0);
    tapScreenSpaceReflection(1, tc, pos, gb.normal, ssrColor, sceneMap, glossiness);
    frag_color = ssrColor;
}
