/**
 * @file fsTiledSoftenV.glsl
 * @brief FSPerfTiledSoftenLight: the sun light pass's vertex shader for one class of screen tile (fstiledsoften.cpp)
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

// In place of class2/deferred/softenLightV.glsl's full-screen triangle: one instance per tile of the class being
// drawn, the tile found in the class's list (fsTiledSoftenClassifyC.glsl) and its quad placed over its 16x16
// pixels. vary_fragcoord is worked out as there, from the position on the screen, so the fragment shader reads the
// g-buffer at the same pixel centres. Only built with OpenGL 4.3 (GLSL 4.20 or later for the layout binding).
// FS_TILE_NO_ATMOS: in place of postDeferredNoTCV.glsl for a program without the atmospherics (the skin scattering
// over the avatar tiles), which has none of the varyings to touch.

in vec3 position;   // the tile quad's corner, (0, 0) to (1, 1)

layout(binding = 54) uniform usamplerBuffer fs_tile_list;  // texture unit 54 (fstiledsoften.cpp), during the draw
uniform int fs_tile_base;       // the first entry of this class's list
uniform vec2 fs_tile_target;    // the screen target's size in pixels

out vec2 vary_fragcoord;

#ifndef FS_TILE_NO_ATMOS
// forwards
void setAtmosAttenuation(vec3 c);
void setAdditiveColor(vec3 c);
#endif

// Pixels per tile: FS_TILE_SIZE in fstiledsoften.cpp, which the classify compute shader is built with
#ifndef FS_TILE_SIZE
#define FS_TILE_SIZE 16
#endif

void main()
{
    uint packed_tile = texelFetch(fs_tile_list, fs_tile_base + gl_InstanceID).r;
    vec2 tile = vec2(float(packed_tile & 0xFFFFu), float(packed_tile >> 16));
    // the screen's last row and column of tiles stop at its edge
    vec2 px = min((tile + position.xy) * float(FS_TILE_SIZE), fs_tile_target);

    vec4 pos = vec4(px / fs_tile_target * 2.0 - 1.0, 0.0, 1.0);
    gl_Position = pos;

#ifndef FS_TILE_NO_ATMOS
    // as softenLightV.glsl: touch the varyings the atmospherics declare
    setAtmosAttenuation(vec3(1));
    setAdditiveColor(vec3(0));
#endif

    vary_fragcoord = (pos.xy*0.5+0.5);
}
