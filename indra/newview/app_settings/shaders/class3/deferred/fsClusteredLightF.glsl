/**
 * @file class3/deferred/fsClusteredLightF.glsl
 * @brief Every local point light of a pixel's cluster in one full screen pass (FSRenderClusteredLights)
 *
 * $LicenseInfo:firstyear=2026&license=viewerlgpl$
 * Phoenix Firestorm Viewer Source Code
 * Copyright (C) 2026, The Phoenix Firestorm Project, Inc.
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
 * The Phoenix Firestorm Project, Inc., 1831 Oakwood Drive, Fairmont, Minnesota 56031-3225 USA
 * http://www.firestormviewer.org
 * $/LicenseInfo$
 */

// fsclusteredlights.cpp sorts the point lights into clusters (64 pixel screen tiles by depth
// slices spaced evenly in log depth) and uploads two buffer textures: the lights, and a header
// of (offset, count) per cluster followed by the clusters' lists of light indices. Each pixel
// finds its cluster and lights itself with that list only.
//
// The light loop is in fsClusteredLightUtilF.glsl, which the tiled sun light pass links too when
// it lights these lights itself (FSPerfTiledClusteredLights). Its per light maths is
// multiPointLightF.glsl's, line for line: the same attenuation, PBR and legacy branches, clamps
// and classic mode scale, so the result is what the stock box and full screen passes add up to,
// within float rounding (the stock passes add in the half float target one light at a time, here
// the sum is taken first).

/*[EXTRA_CODE_HERE]*/

out vec4 frag_color;

uniform int fs_cl_debug;                // 1: add a heat map of the lights per cluster

uniform int classic_mode;

in vec4 vary_fragcoord;

float getDepth(vec2 pos_screen);
bool isFarDepth(float d);
vec4 getPositionWithDepth(vec2 pos_screen, float depth);
vec2 getScreenCoord(vec4 clip);
GBufferInfo getGBuffer(vec2 screenpos);
// <FS:Trish> Weather: the rain's wetness and puddles and the lying snow or sand, from the weather pass's layer
// (fsWeatherLayerF.glsl, fssnowpass.cpp), applied to the G-buffer read: the surface as the sun pass lights it
#ifdef FS_WEATHER
void fs_weather_gbuffer(inout GBufferInfo gb, vec2 tc);
#endif
// </FS:Trish>

// fsClusteredLightUtilF.glsl
ivec2 fsClusterListOf(vec2 tc, vec3 pos);
vec3 fsClusteredLightSum(vec2 tc, vec3 pos, GBufferInfo gb, int first, int count);
vec3 fsClusteredLightScale(vec3 sum, int classic);

vec3 heatColor(float t)
{
    t = clamp(t, 0.0, 1.0);
    return clamp(vec3(t * 3.0 - 1.0, 1.5 - abs(t * 3.0 - 1.5), 1.0 - t * 3.0), vec3(0.0), vec3(1.0));
}

void main()
{
    vec2 tc          = getScreenCoord(vary_fragcoord);
    // The sky has no surface to light. It fell in the last depth slice, so it walked that
    // slice's lights only to find every one out of range (or a far plane at infinity). The
    // debug heat map still covers it.
    // Nothing added instead of discard (the pass blends additively, without depth): a discard
    // ahead of the light loop's texture lookups can hang AMD GPUs.
    float depth      = getDepth(tc);
    vec3 pos         = getPositionWithDepth(tc, depth).xyz;
    if (isFarDepth(depth) && fs_cl_debug == 0)
    {
        frag_color = vec4(0.0);
        return;
    }

    ivec2 list = fsClusterListOf(tc, pos);
    int first = list.x;
    int count = list.y;

    if (count <= 0)
    {
        frag_color = vec4(0.0);
        return;
    }

    // Debug view: blue for one light in the cluster, through green to red at 32 or more
    vec3 heat = fs_cl_debug != 0 ? heatColor(float(count) / 32.0) * 0.25 : vec3(0.0);

    GBufferInfo gb = getGBuffer(tc);
#ifdef FS_WEATHER
    fs_weather_gbuffer(gb, tc); // Weather: the wet, puddled or covered surface
#endif
    vec3 final_color = fsClusteredLightSum(tc, pos, gb, first, count);

    frag_color.rgb = fsClusteredLightScale(final_color, classic_mode) + heat;
    frag_color.a   = 0.0;
}
