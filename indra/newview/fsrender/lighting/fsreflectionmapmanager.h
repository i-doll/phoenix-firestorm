/**
 * @file fsreflectionmapmanager.h
 * @brief Helpers shared between llreflectionmapmanager.cpp and fsreflectionmapmanager.cpp. Split from
 * llreflectionmapmanager.cpp (2026-12-11).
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

#ifndef FS_REFLECTIONMAPMANAGER_H
#define FS_REFLECTIONMAPMANAGER_H

#include "stdtypes.h"

class LLReflectionMap;
class LLVector4a;

// Firestorm's LLReflectionMapManager members are declared in llreflectionmapmanager.h and defined in
// fsreflectionmapmanager.cpp. These free helpers are defined there too and used from both files.

// How much a refresh of this probe is worth per second of age (FSPerfProbeUpdatePriority)
F32 update_importance(LLReflectionMap* p);

// The local lights a probe's capture can see, as a hash (FSPerfProbeSkipUnchanged, FSPerfProbeReuseIrradiance)
U64 fs_probe_light_signature(const LLReflectionMap* probe);

// Scheduling state set once per LLReflectionMapManager::update() and read by its sort helpers
extern bool sImportancePriority; // importance-weighted update order (FSPerfProbeUpdatePriority)
extern bool sMissingInView;      // a probe in view has a slot but no map yet: refreshes of complete probes wait

// FSRenderProbeFilterQuality on the bound radiance prefilter program
void fs_apply_probe_filter_quality();

// LLReflectionMapManager::update(): a complete static probe refreshed too recently to be refreshed again
// (RenderReflectionProbeMinRefresh)
bool fs_recently_refreshed(LLReflectionMap* probe);

// LLReflectionMapManager::doOcclusion(): true for a probe no query is taken for (no cube data, or not relevant),
// its occlusion cleared
bool fs_probe_not_occludable(LLReflectionMap* probe);

// Neighbour-graph bookkeeping (LLReflectionMapManager::shift and updateNeighbors)
void fs_shift_probe(LLReflectionMap* probe, const LLVector4a& offset);
void fs_stamp_neighbor_volume(LLReflectionMap* probe);

#endif // FS_REFLECTIONMAPMANAGER_H
