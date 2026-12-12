/**
 * @file fstagdepth.h
 * @brief FSNameTagIgnoreAlpha: the depth the UI over the world (name tags, floating text) tests against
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

#ifndef FS_TAGDEPTH_H
#define FS_TAGDEPTH_H

class LLPipeline;
class LLRenderTarget;

// LLPipeline::mFSTagDepth is the main view's depth before alpha (fs_take_tag_depth, pipeline_gbuffer.cpp), so in-world
// alpha doesn't cut into the UI. Alpha that is fully opaque (an avatar's BOM skin worn with an alpha layer, a solid hair
// cap: the alpha pools' core prepass fragments) should hide it like opaque geometry, though, or a name tag showed through
// its own avatar's head. The UI gets a copy of the tag depth with those cores drawn in; soft particles, TAA and the
// water haze keep reading mFSTagDepth.
namespace FSTagDepth
{
    // Binds the copy (taken from mFSTagDepth at the first call of a frame) for the core prepass to draw its rigged cores
    // into again. False when the tag depth isn't in use this frame (FSNameTagIgnoreAlpha off, name tags off, not the
    // main view): nothing to draw then.
    bool beginCores(LLPipeline& pipe);
    void endCores();
    // The depth the UI tests against this frame: the copy with the cores, else mFSTagDepth, else null (the scene's own)
    LLRenderTarget* forUI(LLPipeline& pipe);
    void release();
}

#endif // FS_TAGDEPTH_H
