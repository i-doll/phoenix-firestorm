/**
 * @file fsdrawpoolwater.h
 * @brief What lldrawpoolwater.cpp and fsdrawpoolwater.cpp share: the fork's water uniforms and texture units.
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

#ifndef FS_DRAWPOOLWATER_H
#define FS_DRAWPOOLWATER_H

#include "stdtypes.h"
#include "llsettingswater.h"

class LLGLSLShader;
class LLRenderTarget;

// The waves' scroll for waterV.glsl, for the water and its screen-space reflections
void fs_set_wave_scroll(LLGLSLShader& shader, const LLSettingsWater::ptr_t& pwater);

// Shoreline foam's uniforms and depth. Returns the texture unit fs_foam_depth was bound on, or -1
S32 fs_bind_water_foam(LLGLSLShader* shader, LLRenderTarget& water_dis);

// Interactive ripples and shore swells: one step a frame for the main view while water is in view.
// Call before the water shader is bound.
void fs_update_water_simulations();

// After the foam, ripple and swell units are bound: ends the foam depth capture's view, binds the
// sun glints and Snell's window
void fs_bind_water_view_extras(LLGLSLShader* shader);

// Unbinds the foam, ripple and swell units (-1: not bound), which unbindDeferredShader doesn't know about
void fs_unbind_water_units(S32 fs_foam_unit, S32 fs_ripple_unit, S32 fs_swell_unit);

#endif // FS_DRAWPOOLWATER_H
