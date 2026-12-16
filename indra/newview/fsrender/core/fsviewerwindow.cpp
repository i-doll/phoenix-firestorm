/**
 * @file fsviewerwindow.cpp
 * @brief Firestorm's steps in llviewerwindow.cpp: dropped files, threaded texture upload choices, the
 * avatars only and photo shadow snapshot passes, the planar mirror view of cube snapshots and the screen
 * height post effects scale by. Moved from llviewerwindow.cpp (2026-12-11), code unchanged. The
 * LLViewerWindow members are declared in fsviewerwindowmembers.h.
 *
 * $LicenseInfo:firstyear=2026&license=viewerlgpl$
 * Phoenix Firestorm Viewer Source Code
 * Copyright (C) 2026, The Phoenix Firestorm Project, Inc.
 *
 * Second Life Viewer Source Code
 * Copyright (C) 2010, Linden Research, Inc.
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

#include "llviewerprecompiledheaders.h"

#include "fsrender/core/fsviewerwindow.h"

#include "llviewerwindow.h"

#include "llcallbacklist.h" // doOnIdleOneTime
#include "llgl.h"
#include "llimage.h"
#include "llimagegl.h"
#include "llstartup.h"
#include "llviewercamera.h"
#include "llviewercontrol.h"
#include "llviewerdisplay.h"
#include "llviewermenufile.h" // can_upload_dropped_files, upload_dropped_files
#include "llviewertexture.h"
#include "pipeline.h"
#include "fsrender/lighting/fsmirrorplanar.h" // FSRenderMirrorPlanar
#include "fsrender/shadows/fsphotoshadows.h" // FSRenderPhotoShadows

// ---- LLViewerWindow members ----
// Drag and drop files to upload
LLWindowCallbacks::DragNDropResult LLViewerWindow::handleDropFiles(LLWindow *window, LLCoordGL pos, MASK mask, LLWindowCallbacks::DragNDropAction action, const std::vector<std::string>& files)
{
    if (LLStartUp::getStartupState() < STATE_STARTED || !can_upload_dropped_files(files))
    {
        return LLWindowCallbacks::DND_NONE;
    }

    if (LLWindowCallbacks::DNDA_DROPPED == action)
    {
        // Let the OS finish the drop first, reading the files can take a while
        doOnIdleOneTime([files]() { upload_dropped_files(files); });
    }
    return LLWindowCallbacks::DND_COPY;
}

F32 LLViewerWindow::getFSScreenEquivalentHeightRaw() const
{
    if (mFSSnapshotScreenHeight > 0.f) // only set while rawSnapshot renders at the image size
    {
        return mFSSnapshotScreenHeight;
    }
    return (F32)getWorldViewHeightRaw();
}

// ---- FSViewerWindow ----
// Avatars only snapshot: raw holds the avatar colour (already un-premultiplied, RGB)
// and alpha the coverage in its first channel. raw becomes RGBA.
static bool fs_combine_avatar_matte(LLImageRaw* raw, const LLImageRaw* alpha)
{
    const S32 width = raw->getWidth();
    const S32 height = raw->getHeight();
    if (raw->getComponents() != 3 || alpha->getComponents() != 3 ||
        alpha->getWidth() != width || alpha->getHeight() != height)
    {
        return false;
    }

    LLPointer<LLImageRaw> color = new LLImageRaw(raw->getData(), width, height, 3);
    if (color->isBufferInvalid() || !raw->resize(width, height, 4)) // resize reallocates
    {
        return false;
    }

    const S32 pixels = width * height;
    const U8* c = color->getData();
    const U8* a = alpha->getData();
    U8* out = raw->getData();
    S32 clear = 0;
    S32 solid = 0;
    for (S32 i = 0; i < pixels; ++i, c += 3, a += 3, out += 4)
    {
        const U8 coverage = a[0];
        clear += coverage == 0 ? 1 : 0;
        solid += coverage == 255 ? 1 : 0;
        if (coverage == 0)
        {
            out[0] = out[1] = out[2] = out[3] = 0;
            continue;
        }
        out[0] = c[0];
        out[1] = c[1];
        out[2] = c[2];
        out[3] = coverage;
    }

    LL_INFOS("Snapshot") << "Avatars only snapshot " << width << "x" << height << ": "
                         << (100.f * clear / llmax(pixels, 1)) << "% transparent, "
                         << (100.f * solid / llmax(pixels, 1)) << "% opaque, the rest partly covered" << LL_ENDL;
    return true;
}

void FSViewerWindow::initImageGL(LLWindow* window)
{
    bool threaded_texture_uploads = gSavedSettings.getBOOL("RenderGLMultiThreadedTextures");
    bool threaded_media_uploads = gSavedSettings.getBOOL("RenderGLMultiThreadedMedia");
    // Texture creation (upload + mip generation) on the GL thread by default on NVIDIA, it keeps
    // the main thread out of glTexImage2D/glGenerateMipmap while scenes load. NVIDIA syncs uploads with a
    // client side fence (see LLImageGL::syncToMainThread). RenderGLMultiThreadedTexturesNVIDIA off restores
    // RenderGLMultiThreadedTextures alone.
#if !LL_DARWIN
    if (gGLManager.mIsNVIDIA && gSavedSettings.getBOOL("RenderGLMultiThreadedTexturesNVIDIA"))
    {
        threaded_texture_uploads = true;
    }
#endif
    // Force these settings off on Windows, they're buggy.
#if LL_WINDOWS
    if (gGLManager.mIsAMD && gSavedSettings.getBOOL("RenderAMDDisableTextureThreading"))
    {
        threaded_texture_uploads = false;
        threaded_media_uploads = false;
    }
#endif
    LL_INFOS("RenderInit") << "Threaded texture uploads enabled: " << threaded_texture_uploads
        << " (saved setting: " << gSavedSettings.getBOOL("RenderGLMultiThreadedTextures") << ")" << LL_ENDL;
    LL_INFOS("RenderInit") << "Threaded media uploads enabled: " << threaded_media_uploads
        << " (saved setting: " << gSavedSettings.getBOOL("RenderGLMultiThreadedMedia") << ")" << LL_ENDL;
    LLImageGL::initClass(window, LLViewerTexture::MAX_GL_IMAGE_CATEGORY, false, threaded_texture_uploads, threaded_media_uploads);
}

void FSViewerWindow::avatarsOnlyRequest(bool& avatars_only, LLSnapshotModel::ESnapshotLayerType& type, bool& show_ui, bool& show_hud)
{
    // Avatars only snapshot. The UI and HUDs would land in the colour of every pass but
    // not in the matte, so they stay out.
    if (type == LLSnapshotModel::SNAPSHOT_TYPE_AVATARS_ALPHA)
    {
        avatars_only = LLPipeline::canRenderAvatarOnly();
        if (!avatars_only)
        {
            LL_WARNS("Snapshot") << "Avatars only snapshot needs advanced lighting with HDR and no vision sphere, taking a plain one" << LL_ENDL;
        }
        type = LLSnapshotModel::SNAPSHOT_TYPE_COLOR;
        show_ui = false;
        show_hud = false;
    }
}

void FSViewerWindow::warnTiledSnapshot(F32 scale_factor, S32 image_width, S32 image_height)
{
    // Above 1 the capture is tiled, and display() -- with the whole post chain behind
    // it -- runs once per window-sized tile. Every screen-space effect is then computed
    // against a tile rather than the frame and restarts at the seams, which looks like a
    // rendering fault rather than the capacity decision it is. The single-pass path
    // declines silently, so say so here.
    //
    // scale_factor cannot exceed 1 with the UI shown: image_width/height were clamped to
    // the window above, which is what makes this a fallback notice rather than a
    // to-be-expected one.
    if (scale_factor > 1.f)
    {
        LL_WARNS("Snapshot") << "Single-pass snapshot at " << image_width << "x" << image_height
                             << " is unavailable; using tiled mode." << LL_ENDL;
    }
}

void FSViewerWindow::avatarsOnlyBegin(LLImageRaw* raw, LLPointer<LLImageRaw>& avatar_alpha, bool& avatars_only)
{
    // Avatars only snapshot: the coverage, read back like the colour
    if (avatars_only)
    {
        avatar_alpha = new LLImageRaw(raw->getWidth(), raw->getHeight(), 3);
        if (avatar_alpha->isBufferInvalid())
        {
            LL_WARNS("Snapshot") << "Not enough memory for an avatars only snapshot, taking a plain one" << LL_ENDL;
            avatar_alpha = nullptr;
            avatars_only = false;
        }
    }
    if (avatars_only)
    {
        gPipeline.beginAvatarOnlySnapshot(); // the include options, read once for every tile
    }
}

void FSViewerWindow::avatarsOnlyTilePasses(bool avatars_only, S32 avatars_only_old_occlusion, bool do_rebuild, F32 scale_factor, U32 subfield)
{
    // Avatars only snapshot: the full scene first, for the exposure, the
    // reflections, shadows and probes the avatar passes reuse, then the avatars over
    // black. The display() below is the pass over white, whose colour is read as usual.
    //
    // Under deferred rendering display() drops for_snapshot and ends with swap(), which
    // swaps only when gDisplaySwapBuffers is set and then sets it. A plain snapshot runs
    // one display() per tile after the reset above, so it never swaps. Every pass after the
    // first would put its own frame on screen -- the avatars over black, over white, then
    // the white-on-black coverage -- and the colour and coverage would then be read from a
    // back buffer that was just swapped. The flag is cleared before each of them.
    if (avatars_only)
    {
        LLPipeline::setAvatarOnlyPass(LLPipeline::AVATAR_ONLY_OFF);
        LLPipeline::sUseOcclusion = avatars_only_old_occlusion;
        display(do_rebuild, scale_factor, subfield, true);

        // Occlusion results from an almost empty frame would leak into the next normal ones
        LLPipeline::sUseOcclusion = 0;
        LLPipeline::setAvatarOnlyPass(LLPipeline::AVATAR_ONLY_BLACK);
        gDisplaySwapBuffers = false;
        display(do_rebuild, scale_factor, subfield, true);

        LLPipeline::setAvatarOnlyPass(LLPipeline::AVATAR_ONLY_WHITE);
        gDisplaySwapBuffers = false;
    }
}

void FSViewerWindow::photoShadowTilePasses(bool avatars_only, bool do_rebuild, F32 scale_factor, U32 subfield)
{
    // FSRenderPhotoShadows: frames drawn first, each with the sun shadow from another
    // point of the sun's disc, blended into this tile's shadows. display() doesn't run the
    // world's updates, so the scene holds still between them; they are never swapped.
    if (!avatars_only)
    {
        FSPhotoShadows::beginSnapshotTile();
        const U32 photo_frames = FSPhotoShadows::snapshotExtraFrames();
        for (U32 photo_frame = 0; photo_frame < photo_frames; ++photo_frame)
        {
            gDisplaySwapBuffers = false;
            display(do_rebuild, scale_factor, subfield, true);
        }
        gDisplaySwapBuffers = false;
    }
}

void FSViewerWindow::avatarsOnlyEnd(LLImageRaw* raw, LLPointer<LLImageRaw>& avatar_alpha, bool avatars_only, S32 avatars_only_old_occlusion)
{
    // Avatars only snapshot
    if (avatars_only)
    {
        gPipeline.endAvatarOnlySnapshot(); // ends the passes; the selection goes static again when the preview session ends
        LLPipeline::sUseOcclusion = avatars_only_old_occlusion;
        gPipeline.releaseAvatarOnlyTargets();

        if (!fs_combine_avatar_matte(raw, avatar_alpha))
        {
            LL_WARNS("Snapshot") << "Could not combine the avatars only matte, keeping the black background" << LL_ENDL;
        }
        avatar_alpha = nullptr;
    }
}

void FSViewerWindow::cubeLookDir(LLViewerCamera* camera, const FSMirrorPlanar::View* fs_planar_view, const LLVector3& look_dir, const LLVector3& look_upvec)
{
    // FSRenderMirrorPlanar
    if (fs_planar_view)
    {
        camera->lookDir(fs_planar_view->mAt, fs_planar_view->mUp);
        FSMirrorPlanar::recordCamera(*camera);
    }
    else
    {
        camera->lookDir(look_dir, look_upvec);
    }
}
