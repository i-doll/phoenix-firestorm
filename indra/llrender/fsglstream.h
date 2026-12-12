/**
 * @file fsglstream.h
 * @brief GL command stream for the optional render thread (FSRenderThread).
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

#ifndef FS_GLSTREAM_H
#define FS_GLSTREAM_H

#include "stdtypes.h"
#include <functional>
#include <string>

// On Windows every GL entry point the viewer calls is a function pointer
// loaded by LLGLManager (llglheaders.h). The stream replaces each of those
// pointers with a proxy. While the stream runs, a call on the main thread is
// recorded into a command buffer instead of reaching the driver, and a render
// thread that owns the GL context replays the buffer in order. The main
// thread keeps running the old code unchanged; only the driver work moves.
//
// A call is deferred only when that is exactly equivalent:
//  - it returns nothing and all its arguments are values, or
//  - it reads client memory of a size that can be computed (uniform arrays,
//    buffer and texture uploads, name lists), which is copied at record time, or
//  - its pointer argument is a buffer offset because the matching buffer is
//    bound (draw indices, vertex attributes, indirect draws, PBO transfers).
// Everything else (any return value, any output, any read of client memory
// of unknown size) is synchronous: the main thread waits until the render
// thread has replayed everything recorded so far and has made the call with
// the main thread's own arguments. A few frequent queries are answered on the
// main thread from state the recorder tracks itself, from constants, or (query
// objects) from results the render thread collects, which keeps the GL rules
// (a query result may become available later than it would have before).
//
// Proxies are only installed when FSRenderThread was on at startup. Without
// them nothing here runs and GL calls go straight to the driver as before.
namespace FSGLStream
{
    struct ContextOps
    {
        std::function<void()> mReleaseOnMain;    // main thread gives the context up
        std::function<void()> mAcquireOnMain;    // main thread takes it back
        std::function<bool()> mAcquireOnRender;  // render thread makes it current
        std::function<void()> mReleaseOnRender;  // render thread gives it up
        F32 mGLVersion = 0.f;                    // gGLManager.mGLVersion
    };

    // Replaces the GL function pointers with proxies. Main thread, after
    // LLGLManager loaded them, before any other GL thread could be mid-call
    // through a proxy that does not exist yet. Idempotent.
    bool install();

    // Moves the context to a new render thread and starts recording.
    bool start(const ContextOps& ops);
    // Replays what is left, moves the context back to the main thread and
    // joins the render thread. GL calls go straight to the driver afterwards.
    void stop();

    // True on the main thread while its GL calls are recorded.
    bool isRecording();

    // Runs fn on the render thread, in stream order, and waits for it.
    void runSync(const std::function<void()>& fn);

    // While one exists, the main thread makes its GL calls directly: the render thread replays
    // what was recorded, hands the context over and waits until the scope ends, when the state
    // the recorder tracks is read again and recording resumes. For bursts of calls that would
    // each wait for the render thread, such as loading shaders (about 80 waits per program).
    // Does nothing when not recording, so scopes nest. Main thread.
    class DirectScope
    {
    public:
        DirectScope();
        ~DirectScope();
        DirectScope(const DirectScope&) = delete;
        DirectScope& operator=(const DirectScope&) = delete;
    private:
        bool mPaused = false;
    };

    // Calls fn(value) on the render thread in stream order without waiting (directly when not
    // recording). For GL calls made outside the proxies that return nothing.
    void recordCall(void (*fn)(U64), U64 value);

    // Render thread only, from a call it replays (recordCall, present): runs fn(value) on the render thread once
    // delay_ns have passed, between replayed chunks or from its idle wait, so it keeps replaying in the meantime.
    // One at a time: scheduling another runs the one held first (at its time). fn must leave every piece of GL state
    // it changes as it found it: the recorder's tracked state must stay true. FSRenderFSRFrameGen's real frame
    // present, half a frame after the generated one.
    void scheduleOnRender(void (*fn)(U64), U64 value, U64 delay_ns);
    // Main thread: records a call that runs what scheduleOnRender holds (waiting for its time), so nothing recorded
    // after it can run before it. Does nothing without the render thread (nothing is ever scheduled then).
    void flushScheduledOnRender();
    // Render thread only: drops what scheduleOnRender holds without running it. Returns whether something was held.
    bool discardScheduledOnRender();
    // Render thread only: runs what scheduleOnRender holds now (waiting for its time), before anything that must follow it
    void runScheduledOnRender();

    // Whether count textures of target can be made with glCreateTextures now without waiting
    // for the render thread. When not, more are requested without waiting, so they can be
    // shortly after. Always true when not recording. Main thread.
    bool reserveTextures(U32 target, U32 count);

    // While recording: the result of the query id's latest end or timestamp if the render thread has
    // collected it already. Never waits (a glGetQueryObject* read the cache can't answer does). False when
    // not recording, or when the result isn't known (yet, or since a DirectScope). Main thread.
    bool peekQueryResult(U32 id, U64& value);

    // FSRenderAsyncOcclusionReadback: as peekQueryResult, and tells a result not in yet (QUERY_PENDING, the
    // render thread will collect it) from a query it doesn't track (QUERY_UNTRACKED: not recording, issued before
    // a DirectScope or not through the proxies, or given up on), whose glGetQueryObject* reads would wait for the
    // render thread. Never waits. Main thread.
    enum EQueryState { QUERY_UNTRACKED = 0, QUERY_PENDING, QUERY_READY };
    EQueryState peekQueryState(U32 id, U64& value);

    // Render thread work that waits on the GPU (fences of asynchronous readbacks). fn runs on the
    // render thread after each replayed chunk and while it waits for work, and returns true while
    // it still has work, which keeps the waiting thread polling. stop() calls it once more on the
    // main thread with finish = true, once the context is back there: it must then complete
    // everything, waiting if it has to. One function; main thread.
    void setRenderPoll(bool (*fn)(bool finish));

    // Clears the GL error flags without waiting: in stream order while recording, directly
    // otherwise. For code that only wants a clean slate before its own glGetError check.
    void clearErrors();

    // Records the present (fn runs on the render thread, in stream order)
    // and waits until the previous present has been executed, so the main
    // thread is never more than one frame ahead of the render thread.
    void present(std::function<void()> fn);

    // FSRenderMaxFramesQueued: call on the thread that owns the GL context right after a buffer swap.
    // Fences the frame just presented and waits until the GPU has finished the one max_queued frames
    // before it, so at most max_queued frames wait in the driver's queue. 0 turns the limit off.
    void limitQueuedFrames(U32 max_queued);

    // FSRenderThreadCheck: log GL calls made on a thread that has no GL
    // context, and the first synchronous call of each entry point.
    void setCheck(bool check);

    // FSRenderThreadFilter: drop calls that would set state to what it already is (on by
    // default; the stats line counts them). Main thread.
    void setFilter(bool filter);

    // FSRenderThreadCallStats: count the recorded calls per entry point and per GPU zone for the
    // stats lines (off by default: a few ns on every recorded call). Main thread.
    void setCallStats(bool on);

    // FSPerfRenderThreadKeepVAOState: keep what is known of the vertex arrays' element buffers over a
    // DirectScope instead of learning it again with a synchronous draw from each (off by default). Main thread.
    void setKeepVAOState(bool on);

    // Kinds of GL objects counted for the stats line
    enum EObjKind
    {
        OBJ_QUERY = 0,
        OBJ_BUFFER,
        OBJ_TEXTURE,
        OBJ_VAO,
        OBJ_FRAMEBUFFER,
        OBJ_RENDERBUFFER,
        OBJ_SAMPLER,
        OBJ_SYNC,
        OBJ_PROGRAM,
        OBJ_COUNT
    };
    const char* objKindName(S32 kind);

    struct Stats
    {
        U64 mRecordedCalls = 0;
        U64 mRecordedBytes = 0;
        U64 mSyncCalls = 0;
        F64 mSyncWaitMs = 0.0;      // main thread blocked on synchronous calls
        F64 mPresentWaitMs = 0.0;   // main thread blocked on the frame bound
        F64 mRenderBusyMs = 0.0;    // render thread replaying
        F64 mRenderIdleMs = 0.0;    // render thread waiting for work
        std::string mTopSyncs;      // "glGetError x12, ..." most frequent synchronous calls
        std::string mTopCalls;      // "glUniformMatrix4fv 812 (50 KB), ..." most recorded calls, per frame (FSRenderThreadCallStats)
        std::string mTopSkips;      // "glBindTexture 340, ..." calls dropped as redundant, per frame
        std::string mTopZones;      // "shadow simple 4100 (draws 900, texture binds 20), ..." calls per GPU zone, per frame (FSRenderThreadCallStats)
        U64 mSkippedCalls = 0;      // calls dropped as redundant (they would set state to what it is)

        // GL objects made minus deleted through the proxies since they were installed (any thread),
        // and how many were made and deleted since the last call: a kind that keeps growing leaks
        S64 mObjLive[OBJ_COUNT] = {};
        U64 mObjMade[OBJ_COUNT] = {};
        U64 mObjDeleted[OBJ_COUNT] = {};
        // Query bookkeeping: ended queries the render thread has yet to collect, ids it tracks,
        // results held for the main thread, ids the main thread tracks
        U64 mQueriesPending = 0;
        U64 mQueryRenderIds = 0;
        U64 mQueryResults = 0;
        U64 mQueryIssued = 0;
        F64 mRenderPollMs = 0.0;        // render thread collecting query results (in busy and idle)
        F64 mRenderPollHookMs = 0.0;    // render thread in the poll hook (readback fences)
        U64 mQueryAvailCalls = 0;       // GL_QUERY_RESULT_AVAILABLE reads the render thread made
        std::string mTopZoneTimes;      // "shadow simple 1.20 ms, ..." render thread replay time per GPU zone, per frame (FSRenderThreadCallStats)
    };
    // Main thread. Returns the counters since the last call and resets them.
    Stats takeStats();
}

#endif // FS_GLSTREAM_H
