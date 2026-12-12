/**
 * @file fsrenderthread.cpp
 * @brief Optional render thread (FSRenderThread): viewer side.
 *
 * $LicenseInfo:firstyear=2026&license=fsviewerlgpl$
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

#include "llviewerprecompiledheaders.h"

#include "fsrender/core/fsrenderthread.h"
#include "fsrender/post/fsfsr.h" // render-architecture: FSRenderFSRFrameGen

#include "fsglstream.h"
#include "llappviewer.h"
#include "llgl.h"
#include "llimagegl.h"
#include "lltimer.h"
#include "llviewercontrol.h"
#include "llviewerwindow.h"


#if LL_WINDOWS
#include "llwindowwin32.h"
#endif

namespace
{
    bool sTried = false;
    bool sActive = false;
    bool sPrevThreadedTextures = false;
    bool sPrevThreadedMedia = false;

    LLTimer sStatsTimer;
    LLTimer sFrameTimer;
    U32 sFrames = 0;
    F64 sFrameSeconds = 0.0;

    constexpr F32 STATS_PERIOD = 60.f; // <FS:Trish/> was 10: four lines each time, a large share of the log

#if LL_WINDOWS
    HDC sDC = nullptr;
    HGLRC sRC = nullptr;

    // FSRenderFSRFrameGen, render thread: the smoothed time between generated frames' presents (seconds); 0 for the
    // first after a gap (frames without one), measured again before anything is held back
    F64 frame_gen_interval()
    {
        static F64 last = 0.0;
        static F64 interval = 0.0;
        const F64 now = LLTimer::getTotalSeconds();
        if (last > 0.0 && now - last < 0.1)
        {
            const F64 dt = now - last;
            interval = interval > 0.0 ? interval * 0.875 + dt * 0.125 : dt;
        }
        else
        {
            interval = 0.0;
        }
        last = now;
        return interval;
    }

    // With vsync: the generated frame's present, recorded before the real one's; the next swap's vblank spaces them
    void frame_gen_first_swap(U64 dc)
    {
        SwapBuffers(reinterpret_cast<HDC>(dc));
        frame_gen_interval();
    }

    // Without vsync (overlapped): the real frame's present, scheduled (FSGLStream::scheduleOnRender) half an interval
    // after the generated one; the render thread replays the next frame meanwhile. Its window copy W into the back
    // buffer with DSA calls (no binding changes), the scissor test as it was: the recorder's state stays true.
    struct HeldPresent
    {
        HDC mDC = nullptr;
        GLuint mWindowTexture = 0;
        S32 mWidth = 0;
        S32 mHeight = 0;
        U32 mQueued = 2;
    };
    HeldPresent sHeldPresent;   // render thread
    GLuint sHeldFBO = 0;        // render thread
    void frame_gen_real_swap(U64)
    {
        const HeldPresent& h = sHeldPresent;
        if (h.mWindowTexture && h.mWidth > 0 && h.mHeight > 0)
        {
            if (!sHeldFBO)
            {
                glCreateFramebuffers(1, &sHeldFBO);
            }
            glNamedFramebufferTexture(sHeldFBO, GL_COLOR_ATTACHMENT0, h.mWindowTexture, 0);
            const GLboolean scissor = glIsEnabled(GL_SCISSOR_TEST);
            if (scissor)
            {
                glDisable(GL_SCISSOR_TEST);
            }
            glBlitNamedFramebuffer(sHeldFBO, 0, 0, 0, h.mWidth, h.mHeight, 0, 0, h.mWidth, h.mHeight, GL_COLOR_BUFFER_BIT, GL_NEAREST);
            // detached again: a deleted texture still attached here would keep its storage alive
            glNamedFramebufferTexture(sHeldFBO, GL_COLOR_ATTACHMENT0, 0, 0);
            if (scissor)
            {
                glEnable(GL_SCISSOR_TEST);
            }
        }
        SwapBuffers(h.mDC);
        FSGLStream::limitQueuedFrames(h.mQueued);
    }

    bool swapHook()
    {
        if (!FSGLStream::isRecording())
        {
            return false;
        }
        HDC dc = sDC;
        // FSRenderMaxFramesQueued: read here on the main thread, applied by the render thread after its swap
        static LLCachedControl<U32> max_queued(gSavedSettings, "FSRenderMaxFramesQueued", 2);
        const U32 queued = max_queued;
        // FSRenderFSRFrameGen: an interpolated frame first, when there is one this frame
        static LLCachedControl<bool> vsync(gSavedSettings, "RenderVSyncEnable", false);
        const bool overlap = !vsync;
        if (FSFSR::beforeSwap(&frame_gen_first_swap, reinterpret_cast<U64>(dc), overlap) && overlap)
        {
            U32 window_texture = 0;
            S32 width = 0;
            S32 height = 0;
            FSFSR::frameGenWindow(window_texture, width, height);
            FSGLStream::present([dc, queued, window_texture, width, height]()
            {
                // A real frame still held from last time is older than this generated one: show it first,
                // before sHeldPresent is overwritten (it would have blitted this frame's window, out of order)
                FSGLStream::runScheduledOnRender();
                SwapBuffers(dc);    // the generated frame
                const F64 interval = frame_gen_interval();
                sHeldPresent = HeldPresent{ dc, window_texture, width, height, queued };
                const U64 delay_ns = interval > 0.0 ? (U64)(llmin(interval * 0.5, 0.025) * 1e9) : 0;
                FSGLStream::scheduleOnRender(&frame_gen_real_swap, 0, delay_ns);
            });
            return true;
        }
        FSGLStream::present([dc, queued]()
        {
            // A real frame still held here means this frame drew into the back buffer without the frame points
            // (teleport and login screens), so nothing flushed it: it is older than what is about to be shown, drop it
            FSGLStream::discardScheduledOnRender();
            SwapBuffers(dc);
            FSGLStream::limitQueuedFrames(queued);
        });
        return true;
    }
#endif

    void logStats(const char* what)
    {
        const FSGLStream::Stats s = FSGLStream::takeStats();
        const F64 frames = sFrames ? (F64)sFrames : 1.0;
        const F64 frame_ms = sFrameSeconds * 1000.0 / frames;
        const F64 sync_ms = s.mSyncWaitMs / frames;
        const F64 wait_ms = s.mPresentWaitMs / frames;
        LL_INFOS("FSRenderThread") << what
            << llformat(" %u frames, %.2f ms/frame: main busy %.2f ms (waits: sync %.2f ms, frame bound %.2f ms), "
                        "render busy %.2f ms, render idle %.2f ms; per frame %.1f sync calls, %.0f GL calls, %.0f KB recorded",
                        sFrames, frame_ms, frame_ms - sync_ms - wait_ms, sync_ms, wait_ms,
                        s.mRenderBusyMs / frames, s.mRenderIdleMs / frames,
                        (F64)s.mSyncCalls / frames, (F64)s.mRecordedCalls / frames, (F64)s.mRecordedBytes / 1024.0 / frames)
            << llformat(", %.0f redundant calls dropped", (F64)s.mSkippedCalls / frames)
            << (s.mTopSyncs.empty() ? std::string() : "; most frequent sync calls: " + s.mTopSyncs)
            << LL_ENDL;
        // Which calls make up the stream: what to cut next
        if (!s.mTopCalls.empty())
        {
            LL_INFOS("FSRenderThread") << "Calls per frame (recorded bytes): " << s.mTopCalls << LL_ENDL;
        }
        if (!s.mTopSkips.empty())
        {
            LL_INFOS("FSRenderThread") << "Redundant calls dropped per frame: " << s.mTopSkips << LL_ENDL;
        }
        if (!s.mTopZones.empty())
        {
            LL_INFOS("FSRenderThread") << "Calls per frame by GPU zone: " << s.mTopZones << LL_ENDL;
        }
        if (!s.mTopZoneTimes.empty())
        {
            LL_INFOS("FSRenderThread") << "Render thread replay time per frame by GPU zone: " << s.mTopZoneTimes << LL_ENDL;
        }
        // What lives on: a count that keeps growing over a long session while the scene stays the
        // same is a leak (live = made minus deleted since the render thread started; made/deleted
        // are for this period)
        std::string objects;
        for (S32 k = 0; k < FSGLStream::OBJ_COUNT; ++k)
        {
            objects += llformat("%s%s %lld (+%llu -%llu)", k ? ", " : "", FSGLStream::objKindName(k), (long long)s.mObjLive[k],
                                (unsigned long long)s.mObjMade[k], (unsigned long long)s.mObjDeleted[k]);
        }
        LL_INFOS("FSRenderThread") << "Live GL objects: " << objects
            << llformat("; queries pending %llu, tracked by the render thread %llu, results held %llu, issued %llu; "
                        "per frame: query polls %.2f ms (%.0f query checks), readback poll %.2f ms; LLImageGL %d (%llu MB)",
                        (unsigned long long)s.mQueriesPending, (unsigned long long)s.mQueryRenderIds,
                        (unsigned long long)s.mQueryResults, (unsigned long long)s.mQueryIssued,
                        s.mRenderPollMs / frames, (F64)s.mQueryAvailCalls / frames, s.mRenderPollHookMs / frames,
                        LLImageGL::sCount, (unsigned long long)(LLImageGL::getTextureBytesAllocated() >> 20))
            << LL_ENDL;
        sFrames = 0;
        sFrameSeconds = 0.0;
    }

    void start()
    {
#if LL_WINDOWS
        if (!gViewerWindow || !gViewerWindow->getWindow() || !gGLManager.mInited || gHeadlessClient || gNonInteractive)
        {
            LL_WARNS("FSRenderThread") << "FSRenderThread is on but there is no GL window; staying single-threaded" << LL_ENDL;
            return;
        }
        LLWindowWin32* window = dynamic_cast<LLWindowWin32*>(gViewerWindow->getWindow());
        if (!window || !window->getFSDeviceContext() || !window->getFSGLContext())
        {
            LL_WARNS("FSRenderThread") << "FSRenderThread is on but the window has no GL context; staying single-threaded" << LL_ENDL;
            return;
        }
        sDC = window->getFSDeviceContext();
        sRC = window->getFSGLContext();

        LL_PROFILE_ZONE_NAMED_CATEGORY_DISPLAY("FSRT start");

        // The shared-context texture and media workers run their GL right
        // away (their calls bypass the stream), while the main thread's GL
        // runs later on the render thread. They stay threaded: a worker never
        // touches a texture the main thread made, it uploads into a new name
        // of its own (LLImageGL::createGLTexture off the main thread, also
        // for media updates), waits for the upload (NVIDIA) or has the main
        // thread record a glWaitSync (others), and only then posts the name
        // swap to the main thread, so everything the main thread records with
        // the new name runs after the upload. Each thread has its own gGL.
        // With the PBO upload ring (FSPerfTextureUploadPBO) the texture worker
        // doesn't use its context for most textures: it stages the pixels in
        // the ring and the main thread records the upload from there
        // (LLImageGL::fsPrepareUpload), so the driver lock the contexts share
        // is no longer held by uploads while the render thread waits for it.
        // Without the workers, every upload is copied into the stream (or the
        // ring) inside the frame.
        sPrevThreadedTextures = LLImageGLThread::sEnabledTextures;
        sPrevThreadedMedia = LLImageGLThread::sEnabledMedia;
        static LLCachedControl<bool> threaded_textures(gSavedSettings, "FSRenderThreadTextureThread", true);
        if (!threaded_textures)
        {
            LLImageGLThread::sEnabledTextures = false;
            LLImageGLThread::sEnabledMedia = false;
        }

        FSGLStream::install();

        FSGLStream::ContextOps ops;
        ops.mReleaseOnMain = []() { wglMakeCurrent(NULL, NULL); };
        ops.mAcquireOnMain = []()
        {
            if (!wglMakeCurrent(sDC, sRC))
            {
                LL_WARNS("FSRenderThread") << "Main thread could not take the GL context back, error " << (U32)GetLastError() << LL_ENDL;
            }
        };
        ops.mAcquireOnRender = []() -> bool
        {
            if (!wglMakeCurrent(sDC, sRC))
            {
                LL_WARNS("FSRenderThread") << "Render thread could not make the GL context current, error " << (U32)GetLastError() << LL_ENDL;
                return false;
            }
            return true;
        };
        ops.mReleaseOnRender = []() { wglMakeCurrent(NULL, NULL); };
        ops.mGLVersion = gGLManager.mGLVersion;

        if (!FSGLStream::start(ops))
        {
            LLImageGLThread::sEnabledTextures = sPrevThreadedTextures;
            LLImageGLThread::sEnabledMedia = sPrevThreadedMedia;
            return;
        }
        LLWindowWin32::sFSSwapBuffersHook = &swapHook;
        sActive = true;
        sStatsTimer.reset();
        sFrameTimer.reset();
        sFrames = 0;
        sFrameSeconds = 0.0;
        LL_INFOS("FSRenderThread") << "Render thread started: GL runs on its own thread, the main thread records" << LL_ENDL;
#else
        LL_WARNS("FSRenderThread") << "FSRenderThread is only implemented on Windows; staying single-threaded" << LL_ENDL;
#endif
    }
}

namespace FSRenderThread
{
    void frameStart()
    {
        if (!sTried)
        {
            sTried = true;
            static LLCachedControl<bool> render_thread(gSavedSettings, "FSRenderThread", false);
            if (render_thread)
            {
                start();
            }
        }
        if (!sActive)
        {
            return;
        }

        static LLCachedControl<bool> check(gSavedSettings, "FSRenderThreadCheck", false);
        FSGLStream::setCheck(check);
        static LLCachedControl<bool> filter(gSavedSettings, "FSRenderThreadFilter", true);
        FSGLStream::setFilter(filter);
        static LLCachedControl<bool> call_stats(gSavedSettings, "FSRenderThreadCallStats", false);
        FSGLStream::setCallStats(call_stats);
        static LLCachedControl<bool> keep_vao_state(gSavedSettings, "FSPerfRenderThreadKeepVAOState", false);
        FSGLStream::setKeepVAOState(keep_vao_state);

        ++sFrames;
        sFrameSeconds += sFrameTimer.getElapsedTimeAndResetF64();
        if (sStatsTimer.getElapsedTimeF32() >= STATS_PERIOD)
        {
            sStatsTimer.reset();
            logStats("Stats:");
        }
    }

    void shutdown()
    {
        if (!sActive)
        {
            return;
        }
#if LL_WINDOWS
        LLWindowWin32::sFSSwapBuffersHook = nullptr;
#endif
        logStats("Final stats:");
        FSGLStream::stop();
        LLImageGLThread::sEnabledTextures = sPrevThreadedTextures;
        LLImageGLThread::sEnabledMedia = sPrevThreadedMedia;
        sActive = false;
    }
}
