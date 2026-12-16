/**
 * @file fsfsr.cpp
 * @brief FSRenderFSR: AMD FidelityFX Super Resolution 3.1 upscaling (see fsfsr.h).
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

#include "llviewerprecompiledheaders.h"

#include "fsrender/post/fsfsr.h"

#include "fsrender/budget/fsdynamicresolution.h"
#include "fsrender/core/fsgpu.h"
#include "fsrender/core/fsframedata.h"
#include "fsrender/core/fsframehooks.h"
#include "fsrender/core/fsrenderlifecycle.h"
#include "fsrender/core/fsshaderutil.h"
#include "fsrender/core/fstargetutil.h"
#include "fsrender/gbuffer/fsmotionvectors.h"
#include "fsrender/post/fstaa.h"
#include "fsrender/core/fsshaderprograms.h"
#include "fsrender/core/pipeline_internal.h"
#include "fsweather.h"
#include "fsprecipitation.h" // the G-buffer's camera for the puddle mask

#include "fsglstream.h"
#include "fsreversez.h"
#include "llappviewer.h"
#include "llframetimer.h"
#include "llglslshader.h"
#include "llrender.h"
#include "llrendertarget.h"
#include "llviewercamera.h"
#include "llviewercontrol.h"
#include "llviewerdisplay.h"
#include "lldrawable.h"
#include "llface.h"
#include "llviewermedia.h"
#include "llviewerregion.h"
#include "llviewershadermgr.h"
#include "llviewertexture.h"
#include "llviewerwindow.h"
#include "llwindow.h"
#include "pipeline.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#if FS_HAVE_FSR3GL
#include <fsr3gl/fsr3gl.h>
#endif

extern bool gSnapshot;
extern bool gCubeSnapshot;

namespace
{
    bool sFrameWanted = false;      // FSR runs this frame (decided in beginFrame, before FSTAA's)
    F32 sAppliedScale = 1.f;        // the main view's targets were last (re)allocated at this scale
    U32 sJitterIndex = 0;
    U32 sJitterPhases = 8;
    F32 sLodBias = 0.f;

    bool setting_on()
    {
        static LLCachedControl<bool> on(gSavedSettings, "FSRenderFSR", false);
        return on;
    }

#if FS_HAVE_FSR3GL
    fsr3gl::Context* sContext = nullptr;
    U32 sCtxMaxW = 0;
    U32 sCtxMaxH = 0;
    U32 sCtxDisplayW = 0;
    U32 sCtxDisplayH = 0;
    U32 sCtxFlags = 0;
    bool sCtxFailed = false;        // don't try again every frame (until the shaders are loaded again); renders as without FSR
    U32 sInputFailures = 0;         // frames in a row whose inputs were missing: past a few, FSR turns off like sCtxFailed
    U32 sInputFailW = 0, sInputFailH = 0; // the render size those frames had: a new size (a resize in progress) starts the count again
    U32 sTexUnitBase = 0;           // fsr3gl's 16 texture units
    bool sReset = true;             // the next dispatch starts without history
    LLRenderTarget* sOutput = nullptr;
    LLRenderTarget* sOutputPair = nullptr;  // window sized partner of sOutput for the finishing effects

    // ---- reactive mask (FSRenderFSRReactive) ----
    LLRenderTarget* sReactive = nullptr;    // R8, render resolution
    LLRenderTarget* sContrib[2] = { nullptr, nullptr };    // R16F: the alpha contribution, this frame's and last frame's
    U32 sContribIndex = 0;                  // the one written last
    U32 sContribFrame = 0;                  // FSFrameData::mFrame it was written in
    GLint sRxLocPrev = -1;
    GLint sRxLocStill = -1;
    GLint sRxLocHistory = -1;
    GLint sRxLocMotion = -1;
    GLint sRxLocUseMotion = -1;
    GLint sRxLocHair = -1;          // FSMotionVectors::riggedAlphaMask
    GLint sRxLocUseHair = -1;
    GLint sRxLocMedia = -1;         // sMediaMask
    GLint sRxLocMediaReactive = -1;
    GLint sRxLocPreWeather = -1;    // sPreWeather
    GLint sRxLocUseWeather = -1;
    LLRenderTarget* sPreWeather = nullptr;  // RGBA16F, render resolution: the scene before the falling weather
    U32 sPreWeatherFrame = 0;               // LLFrameTimer frame it was taken in

    // ---- media mask (FSRenderFSRMediaMask) ----
    LLRenderTarget* sMediaMask = nullptr;   // R8, render resolution: 1 where media plays
    U32 sMediaMaskFrame = 0;                // LLFrameTimer frame it was drawn in
    U32 sReactiveFrame = 0;                 // LLFrameTimer frame it was built in
    GLuint sReactiveProgram = 0;
    bool sReactiveTried = false;
    GLint sRxLocPre = -1;
    GLint sRxLocPost = -1;
    GLint sRxLocSize = -1;
    GLint sRxLocScale = -1;

    // ---- frame generation ----
    bool sFGPrepared = false;       // this frame's prepare ran: the swap may interpolate
    bool sFGReset = true;           // the next interpolation starts over (its output isn't shown)
    U64 sFGFrameID = 0;
    U32 sFGRenderW = 0;
    U32 sFGRenderH = 0;
    F32 sFGNear = 0.1f;
    F32 sFGFar = 1000.f;
    F32 sFGFov = 1.f;
    F32 sFGDeltaMs = 16.6f;
    U32 sFGShown = 0;               // frames interpolated and shown, last frames (frameGenActive)
    bool sFGWarned = false;
    bool sFGNeeded = true;          // FSRenderFSRFrameGenAdaptive: a frame costs more than a refresh

    // What became of the frames, logged every 10 s while it is on
    enum FGOutcome { FG_SHOWN, FG_NOT_NEEDED, FG_RESET, FG_SIZE, FG_NO_THREAD, FG_FAILED, FG_NOT_PREPARED, FG_COUNT };
    const char* const FG_OUTCOME_NAMES[FG_COUNT] = { "interpolated", "not needed (a frame fits a refresh)", "reset",
                                                     "size changed", "no render thread", "failed", "not prepared" };
    U32 sFGOutcomes[FG_COUNT] = {};
    LLFrameTimer sFGStatsTimer;
    F32 sFGLastCost = 0.f;
    F32 sFGLastPeriod = 0.f;

    U32 sFGGenerated = 0;           // since the last takeGeneratedRate
    LLFrameTimer sFGRateTimer;

    void fg_note(FGOutcome outcome)
    {
        ++sFGOutcomes[outcome];
        if (outcome == FG_SHOWN)
        {
            ++sFGGenerated;
        }
        if (sFGStatsTimer.getElapsedTimeF32() < 10.f)
        {
            return;
        }
        const F32 seconds = llmax(sFGStatsTimer.getElapsedTimeF32(), 0.001f);
        U32 real = 0;
        for (U32 c : sFGOutcomes)
        {
            real += c;
        }
        std::string skipped;
        for (S32 i = 1; i < FG_COUNT; ++i)
        {
            if (sFGOutcomes[i])
            {
                skipped += llformat("%s%s %u", skipped.empty() ? "" : ", ", FG_OUTCOME_NAMES[i], sFGOutcomes[i]);
            }
        }
        LL_INFOS("FSR") << llformat("Frame generation, last %.0f s: %.1f rendered frames a second, %.1f shown; "
                                    "frame cost %.1f ms against a refresh of %.1f ms",
                                    seconds, (F32)real / seconds, (F32)(real + sFGOutcomes[FG_SHOWN]) / seconds,
                                    sFGLastCost, sFGLastPeriod)
                        << (skipped.empty() ? std::string() : "; without an interpolated frame: " + skipped) << LL_ENDL;
        std::fill(std::begin(sFGOutcomes), std::end(sFGOutcomes), 0u);
        sFGStatsTimer.reset();
    }

    // The rate frame generation shows at most: the refresh, the frame rate limit when on, and with
    // FSRenderFSRFrameGenHalveLimit the budget's target when one is set (FSRenderDynamicResolutionTargetFPS; not
    // FSDynamicResolution::targetFPS's 60 fallback, which would cap a fast monitor at 60). 0 when nothing is known.
    // Turning it on (fg_needed) and capping the rendered rate (frameGenRenderedCap) use the same rate, so it doesn't
    // turn on for a frame that already fits and then hold the shown rate below what the scene reached.
    F32 fg_shown_fps()
    {
        const S32 refresh = gViewerWindow && gViewerWindow->getWindow() ? gViewerWindow->getWindow()->getRefreshRate() : 0;
        F32 fps = refresh > 0 ? (F32)refresh : 0.f;
        static LLCachedControl<bool> limit_framerate(gSavedSettings, "FSLimitFramerate", true);
        static LLCachedControl<U32> max_fps(gSavedSettings, "FramePerSecondLimit", 60);
        if (limit_framerate && max_fps > 0)
        {
            fps = fps > 0.f ? llmin(fps, (F32)max_fps) : (F32)max_fps;
        }
        static LLCachedControl<bool> halve(gSavedSettings, "FSRenderFSRFrameGenHalveLimit", true);
        static LLCachedControl<F32> target(gSavedSettings, "FSRenderDynamicResolutionTargetFPS", 0.f);
        if (halve && target > 0.f)
        {
            const F32 t = llclamp((F32)target, 15.f, 2000.f);
            fps = fps > 0.f ? llmin(fps, t) : t;
        }
        return fps;
    }

    // FSRenderFSRFrameGenAdaptive: with a fixed refresh, a generated frame only helps when a rendered frame doesn't fit
    // one refresh (otherwise it halves the rendered rate for nothing). The scene's smoothed GPU and CPU time (dynamic
    // resolution's timer, running with it or the frame budget) against the refresh interval, with some hysteresis.
    bool fg_needed()
    {
        static LLCachedControl<bool> adaptive(gSavedSettings, "FSRenderFSRFrameGenAdaptive", true);
        F32 gpu_ms = 0.f;
        F32 cpu_ms = 0.f;
        const S32 refresh = gViewerWindow && gViewerWindow->getWindow() ? gViewerWindow->getWindow()->getRefreshRate() : 0;
        if (!adaptive || refresh <= 0 || !FSDynamicResolution::sceneTimings(gpu_ms, cpu_ms))
        {
            sFGNeeded = true;
            return true;
        }
        // what can be shown: the same rate the rendered frames are capped to
        const F32 period = 1000.f / llmax(fg_shown_fps(), 1.f);
        const F32 cost = llmax(gpu_ms, cpu_ms);
        sFGLastCost = cost;
        sFGLastPeriod = period;
        if (sFGNeeded ? cost < period * 0.85f : cost > period * 1.05f)
        {
            sFGNeeded = !sFGNeeded;
        }
        return sFGNeeded;
    }
    LLRenderTarget* sFGNoUi = nullptr;      // the world view as presented, before the UI (H): taken after the present
    bool sFGNoUiTaken = false;
    LLRenderTarget* sFGWindow = nullptr;    // the whole back buffer with UI (W)
    // The last frame's W: its real frame is presented after a delay (FSRenderThread's held present), by then the next
    // frame's copy has often been replayed, and one shared W then showed that newer frame before the in-between one
    LLRenderTarget* sFGWindowHeld = nullptr;
    LLRenderTarget* sFGWithUi = nullptr;    // its world view (F)
    LLRenderTarget* sFGInterp = nullptr;    // the interpolated frame (I)

    bool frame_gen_setting()
    {
        static LLCachedControl<bool> on(gSavedSettings, "FSRenderFSRFrameGen", false);
        return on;
    }

    // Frame generation presents from the render thread's swap (FSRenderThread): without it the swap hook never runs,
    // so neither the context's interpolation resources nor the per-frame prepare and capture are worth making.
    // Main thread, outside a DirectScope (isRecording is false inside one).
    bool frame_gen_possible()
    {
        if (!frame_gen_setting())
        {
            return false;
        }
        if (!FSGLStream::isRecording())
        {
            if (!sFGWarned)
            {
                sFGWarned = true;
                LL_WARNS("FSR") << "Frame generation needs the render thread (FSRenderThread): real frames only" << LL_ENDL;
            }
            return false;
        }
        return true;
    }

    bool reactive_setting()
    {
        static LLCachedControl<bool> reactive(gSavedSettings, "FSRenderFSRReactive", true);
        return reactive;
    }

    // Window size / render size on each axis (FSRenderFSRRatio, in hundredths: 150 is 1.5)
    F32 ratio()
    {
        static LLCachedControl<S32> r(gSavedSettings, "FSRenderFSRRatio", 150);
        return (F32)llclamp((S32)r, 100, 300) / 100.f;
    }

    // fsr3gl's loader: the viewer's own GL function pointers, which are FSGLStream's proxies while the
    // render thread records, so every call FSR makes is recorded and replayed in order like the viewer's
    void* gl_proc(const char* name)
    {
#define FSGL_FN(n) if (std::strcmp(name, #n) == 0) { return reinterpret_cast<void*>(::n); }
#define FSGL_WGL(n)
#include "fsglstream_funcs.inl"
#undef FSGL_FN
#undef FSGL_WGL
        return nullptr;
    }

    void message(int severity, const char* text, void*)
    {
        if (severity >= 2)
        {
            LL_WARNS("FSR") << text << LL_ENDL;
        }
        else if (severity == 1)
        {
            LL_INFOS("FSR") << "warning: " << text << LL_ENDL;
        }
        else
        {
            LL_DEBUGS("FSR") << text << LL_ENDL;
        }
    }

    void destroy_context()
    {
        if (sContext)
        {
            fsr3gl::destroyContext(sContext);
            sContext = nullptr;
            glUseProgram(LLGLSLShader::sCurBoundShader);
        }
        sCtxMaxW = sCtxMaxH = sCtxDisplayW = sCtxDisplayH = 0;
        sReset = true;
    }

    // fsr3gl leaves program 0 bound and its texture units empty: the viewer's caches must agree
    void restore_viewer_state()
    {
        glUseProgram(LLGLSLShader::sCurBoundShader);
        for (U32 unit = sTexUnitBase; unit < sTexUnitBase + 16 && unit < LL_NUM_TEXTURE_LAYERS; ++unit)
        {
            LLTexUnit* tex_unit = gGL.getTexUnit(unit);
            tex_unit->unbind(tex_unit->getCurrType());
        }
        gGL.getTexUnit(0)->activate();
    }

    GLint gl_int(GLenum what)
    {
        GLint v = 0;
        glGetIntegerv(what, &v);
        return v;
    }

    // Made or resized when the window, the largest render size or the depth convention changes. Synchronous GL
    // (shader builds, limits): under a DirectScope, like the viewer's own shader loads.
    bool ensure_context(U32 render_w, U32 render_h, U32 display_w, U32 display_h)
    {
        const U32 flags = (FSReverseZ::enabled() ? fsr3gl::CONTEXT_DEPTH_INVERTED : 0u) |
                          (frame_gen_possible() ? fsr3gl::CONTEXT_ENABLE_FRAME_INTERPOLATION : 0u);
        // the largest render size: the scale FSR set; dynamic resolution only goes below it
        const U32 max_w = llmax(render_w, (U32)std::ceil((F32)display_w * sAppliedScale));
        const U32 max_h = llmax(render_h, (U32)std::ceil((F32)display_h * sAppliedScale));
        if (sContext && flags != sCtxFlags)
        {
            destroy_context();
        }
        if (sContext)
        {
            if (display_w == sCtxDisplayW && display_h == sCtxDisplayH && render_w <= sCtxMaxW && render_h <= sCtxMaxH)
            {
                return true;
            }
            FSGLStream::DirectScope direct;
            const fsr3gl::Result r = fsr3gl::resizeContext(sContext, max_w, max_h, display_w, display_h);
            restore_viewer_state();
            if (r != fsr3gl::Result::Ok)
            {
                LL_WARNS("FSR") << "Resize to " << max_w << "x" << max_h << " -> " << display_w << "x" << display_h
                                << " failed: " << fsr3gl::resultToString(r) << LL_ENDL;
                destroy_context();
                sCtxFailed = true;
                return false;
            }
            sCtxMaxW = max_w;
            sCtxMaxH = max_h;
            sCtxDisplayW = display_w;
            sCtxDisplayH = display_h;
            sReset = true;
            return true;
        }
        if (sCtxFailed)
        {
            return false;
        }

        FSGLStream::DirectScope direct;
        fsr3gl::ContextDesc desc;
        desc.maxRenderWidth = max_w;
        desc.maxRenderHeight = max_h;
        desc.displayWidth = display_w;
        desc.displayHeight = display_h;
        desc.flags = flags;
        desc.outputFormat = GL_RGBA16F;
        desc.interpolationOutputFormat = GL_RGBA16F;   // what it writes and reads: H, F and I
        desc.getProcAddress = &gl_proc;
        desc.messageCallback = &message;
        // Texture units: the top 16 a compute shader can reach (32 on NVIDIA: units 16 to 31); the viewer's cache of
        // those units is cleared after each call (restore_viewer_state). Buffer bindings past the fork's (storage 0 to
        // 7, uniform blocks up to 15); image units are bound only for a dispatch anyway.
        const GLint tex_units = gl_int(GL_MAX_COMPUTE_TEXTURE_IMAGE_UNITS);
        const GLint ubo_bindings = gl_int(GL_MAX_UNIFORM_BUFFER_BINDINGS);
        const GLint ssbo_bindings = gl_int(GL_MAX_SHADER_STORAGE_BUFFER_BINDINGS);
        // capped to the viewer's own units too (LL_NUM_TEXTURE_LAYERS): restore_viewer_state and the reactive mask
        // reach these through LLTexUnit, which has nothing past them
        desc.textureUnitBase = (U32)llmax(llmin(tex_units, (GLint)LL_NUM_TEXTURE_LAYERS) - 16, 0);
        sTexUnitBase = desc.textureUnitBase;
        desc.imageUnitBase = 0;
        desc.uniformBufferBindingBase = ubo_bindings >= 22 ? 20u : (U32)llmax(ubo_bindings - 2, 0);
        desc.storageBufferBindingBase = ssbo_bindings >= 9 ? 8u : (U32)llmax(ssbo_bindings - 1, 0);

        const fsr3gl::Result r = fsr3gl::createContext(desc, &sContext);
        restore_viewer_state();
        if (r != fsr3gl::Result::Ok)
        {
            LL_WARNS("FSR") << "FSR 3.1 is unavailable: " << fsr3gl::resultToString(r) << LL_ENDL;
            sContext = nullptr;
            sCtxFailed = true;
            return false;
        }
        sCtxMaxW = max_w;
        sCtxMaxH = max_h;
        sCtxDisplayW = display_w;
        sCtxDisplayH = display_h;
        sCtxFlags = flags;
        sReset = true;
        LL_INFOS("FSR") << "FSR 3.1 context: render up to " << max_w << "x" << max_h << ", display " << display_w << "x"
                        << display_h << ((flags & fsr3gl::CONTEXT_DEPTH_INVERTED) ? ", reverse-Z" : "")
                        << ((flags & fsr3gl::CONTEXT_ENABLE_FRAME_INTERPOLATION) ? ", frame generation" : "") << LL_ENDL;
        return true;
    }

    // PostAfterAntiAlias (after FXAA/SMAA/TAA's place): the finished image, upscaled to the window
    void upscale(FSFrameHookContext& ctx)
    {
        if (!FSFSR::frameActive() || !ctx.mSource || !*ctx.mSource)
        {
            return;
        }
        LLRenderTarget* src = *ctx.mSource;
        LLRenderTarget* motion = FSMotionVectors::current();
        LLRenderTarget& depth = ctx.mPipe.mRT->deferredScreen;
        const U32 rw = src->getWidth();
        const U32 rh = src->getHeight();
        if (!motion || !depth.getDepth() || motion->getWidth() != rw || motion->getHeight() != rh ||
            depth.getWidth() != rw || depth.getHeight() != rh)
        {
            // A frame or two can miss them (a resize); more, and the jitter would reach the screen without anything
            // resolving it: off, as when the context fails, until the shaders load again. Only while the size
            // holds: dragging the window's edge changes it every frame, and the inputs follow a frame late
            if (rw != sInputFailW || rh != sInputFailH)
            {
                sInputFailW = rw;
                sInputFailH = rh;
                sInputFailures = 0;
            }
            if (++sInputFailures >= 3)
            {
                LL_WARNS("FSR") << "Inputs missing or of another size (motion vectors " << (motion ? "made" : "missing")
                                << "): FSR is off until the shaders are reloaded" << LL_ENDL;
                sCtxFailed = true;
                // the context goes now (its targets in beginFrame, as !wanted()); a held present first
                FSGLStream::flushScheduledOnRender();
                destroy_context();
            }
            return;
        }
        sInputFailures = 0;
        const FSFrameData& frame = FSFrameData::get();
        const U32 dw = frame.mOutputWidth ? frame.mOutputWidth : rw;
        const U32 dh = frame.mOutputHeight ? frame.mOutputHeight : rh;
        if (!ensure_context(rw, rh, dw, dh) || fsEnsureTarget(sOutput, dw, dh, GL_RGBA16F) == FSTargetResult::Failed ||
            fsEnsureTarget(sOutputPair, dw, dh, GL_RGBA16F) == FSTargetResult::Failed)
        {
            return;
        }

        static LLCachedControl<F32> sharpness(gSavedSettings, "FSRenderFSRSharpness", 1.f);
        static LLCachedControl<bool> debug(gSavedSettings, "FSRenderFSRDebug", false);
        const LLViewerCamera* camera = LLViewerCamera::getInstance();

        fsr3gl::UpscaleDesc d;
        d.color = { src->getTexture(), rw, rh };
        d.depth = { depth.getDepth(), rw, rh };
        d.motionVectors = { motion->getTexture(), rw, rh };
        if (sReactive && sReactiveFrame == LLFrameTimer::getFrameCount() && sReactive->getWidth() == rw && sReactive->getHeight() == rh)
        {
            d.reactive = { sReactive->getTexture(), rw, rh };
        }
        // FSRenderFSRMediaMask: media playing on a prim, an animated texture
        if (sMediaMask && sMediaMaskFrame == LLFrameTimer::getFrameCount() && sMediaMask->getWidth() == rw && sMediaMask->getHeight() == rh)
        {
            d.transparencyAndComposition = { sMediaMask->getTexture(), rw, rh };
        }
        d.output = { sOutput->getTexture(), dw, dh };
        d.renderWidth = rw;
        d.renderHeight = rh;
        d.upscaleWidth = dw;
        d.upscaleHeight = dh;
        // FSFrameData's jitter is in NDC (2 / width a pixel)
        d.jitterX = frame.mJitterX * 0.5f * (F32)rw;
        d.jitterY = frame.mJitterY * 0.5f * (F32)rh;
        d.frameTimeDeltaMs = llclamp(gFrameIntervalSeconds.value() * 1000.f, 1.f, 200.f);
        d.cameraNear = llmax(camera->getNear(), 0.01f);
        d.cameraFar = llmax(camera->getFar(), d.cameraNear + 1.f);
        d.cameraFovAngleVertical = camera->getView();
        d.viewSpaceToMetersFactor = 1.f;
        d.sharpness = llclamp((F32)sharpness, 0.f, 1.f);
        d.enableSharpening = d.sharpness > 0.f;
        d.reset = sReset || !FSMotionVectors::matrices().mValid;
        d.debugView = debug;

        // FSR 3.1's tunables (its "configure" keys), from the settings; sent when one changes or the context is new
        {
            static LLCachedControl<F32> shading_change(gSavedSettings, "FSRenderFSRShadingChangeScale", 0.25f);
            static LLCachedControl<F32> accumulation(gSavedSettings, "FSRenderFSRAccumulationPerFrame", 0.15f);
            static LLCachedControl<F32> velocity_factor(gSavedSettings, "FSRenderFSRVelocityFactor", 1.f);
            static fsr3gl::Context* s_tuned = nullptr;
            static F32 s_values[3] = { -1.f, -1.f, -1.f };
            const F32 values[3] = { llmax((F32)shading_change, 0.f), llclamp((F32)accumulation, 0.01f, 1.f),
                                    llclamp((F32)velocity_factor, 0.f, 1.f) };
            const fsr3gl::Tunable keys[3] = { fsr3gl::Tunable::ShadingChangeScale, fsr3gl::Tunable::AccumulationAddedPerFrame,
                                              fsr3gl::Tunable::VelocityFactor };
            for (int i = 0; i < 3; ++i)
            {
                // sReset too: a resize (createResources) puts the library defaults back in the same context, and a
                // recreated context can land at the old address
                if (sReset || s_tuned != sContext || s_values[i] != values[i])
                {
                    fsr3gl::setTunable(sContext, keys[i], values[i]);
                    s_values[i] = values[i];
                }
            }
            s_tuned = sContext;
        }
        const fsr3gl::Result r = fsr3gl::dispatchUpscale(sContext, d);
        restore_viewer_state();
        if (r != fsr3gl::Result::Ok)
        {
            LL_WARNS_ONCE("FSR") << "Upscale failed: " << fsr3gl::resultToString(r) << LL_ENDL;
            return;
        }
        sReset = false;

        // Frame generation: this frame's depth and motion vectors, for the interpolation at the swap
        sFGPrepared = false;
        if (frame_gen_possible() && sFGNeeded && (sCtxFlags & fsr3gl::CONTEXT_ENABLE_FRAME_INTERPOLATION))
        {
            fsr3gl::FrameGenPrepareDesc p;
            p.depth = d.depth;
            p.motionVectors = d.motionVectors;
            p.renderWidth = rw;
            p.renderHeight = rh;
            p.jitterX = d.jitterX;
            p.jitterY = d.jitterY;
            p.frameTimeDeltaMs = d.frameTimeDeltaMs;
            p.cameraNear = d.cameraNear;
            p.cameraFar = d.cameraFar;
            p.cameraFovAngleVertical = d.cameraFovAngleVertical;
            p.viewSpaceToMetersFactor = 1.f;
            p.frameID = ++sFGFrameID;
            const fsr3gl::Result pr = fsr3gl::dispatchFrameGenPrepare(sContext, p);
            restore_viewer_state();
            if (pr == fsr3gl::Result::Ok)
            {
                sFGPrepared = true;
                sFGReset = sFGReset || d.reset;
                sFGRenderW = rw;
                sFGRenderH = rh;
                sFGNear = d.cameraNear;
                sFGFar = d.cameraFar;
                sFGFov = d.cameraFovAngleVertical;
                sFGDeltaMs = d.frameTimeDeltaMs;
            }
            else
            {
                LL_WARNS_ONCE("FSR") << "Frame generation prepare failed: " << fsr3gl::resultToString(pr) << LL_ENDL;
                sFGReset = true;
            }
        }
        *ctx.mSource = sOutput;     // the chain goes on at window size: the finishing effects, then the present 1:1
        if (ctx.mTarget)
        {
            *ctx.mTarget = sOutputPair;
        }
    }

    void unload_programs()
    {
        if (sReactiveProgram)
        {
            glDeleteProgram(sReactiveProgram);
            sReactiveProgram = 0;
        }
        sReactiveTried = false;
        destroy_context();
        sCtxFailed = false;
        sInputFailures = 0;
    }

    void release_gl()
    {
        // a held real frame reads the window copy deleted below (the lifecycle's release comes without the flush the
        // FSR-off path does; nothing to do when nothing is held)
        FSGLStream::flushScheduledOnRender();
        unload_programs();
        fsDeleteTarget(sOutput);
        fsDeleteTarget(sOutputPair);
        fsDeleteTarget(sReactive);
        fsDeleteTarget(sMediaMask);
        fsDeleteTarget(sPreWeather);
        fsDeleteTarget(sContrib[0]);
        fsDeleteTarget(sContrib[1]);
        sContribFrame = 0;
        fsDeleteTarget(sFGWindow);
        fsDeleteTarget(sFGWindowHeld);
        fsDeleteTarget(sFGNoUi);
        sFGNoUiTaken = false;
        fsDeleteTarget(sFGWithUi);
        fsDeleteTarget(sFGInterp);
        sFGPrepared = false;
        sFGReset = true;
        sFGShown = 0;
    }

    // The default framebuffer's back buffer, (x, y, w, h), into dst at its origin
    void copy_back_buffer(LLRenderTarget& dst, S32 x, S32 y, S32 w, S32 h)
    {
        dst.bindTarget();
        glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
        glBlitFramebuffer(x, y, x + w, y + h, 0, 0, w, h, GL_COLOR_BUFFER_BIT, GL_NEAREST);
        dst.flush();
    }

    // AfterPresent: the world view exactly as the present wrote it (its dither included), before any UI. fsr3gl tells
    // the UI by what differs between this and the frame with UI, so it must be the same pixels; FSR's own output
    // isn't (the present dithers it), and every pixel then counted as UI, pasted unmoved over the generated frame.
    void capture_no_ui(FSFrameHookContext&)
    {
        sFGNoUiTaken = false;
        if (!sFGPrepared || !sFGNeeded || !sOutput)
        {
            return;
        }
        const LLRect rect = gViewerWindow->getWorldViewRectRaw();
        const U32 dw = (U32)rect.getWidth();
        const U32 dh = (U32)rect.getHeight();
        if (dw != sOutput->getWidth() || dh != sOutput->getHeight() ||
            fsEnsureTarget(sFGNoUi, dw, dh, GL_RGBA16F) == FSTargetResult::Failed)
        {
            return;
        }
        LLGLDisable scissor(GL_SCISSOR_TEST);
        copy_back_buffer(*sFGNoUi, rect.mLeft, rect.mBottom, (S32)dw, (S32)dh);
        sFGNoUiTaken = true;
    }

    LLTrace::BlockTimerStatHandle FTM_FS_FSR("FS FSR Upscale");
    bool upscale_active()
    {
        return FSFSR::frameActive();
    }
    bool capture_active()
    {
        return sFGPrepared;
    }

    // PostHDRScene: where blended alpha changed the scene this frame. Both images are scene referred HDR; compared after
    // a simple tone curve, so a change counts the same in shadow and in sunlight.
    bool ensure_reactive_program()
    {
        if (sReactiveTried)
        {
            return sReactiveProgram != 0;
        }
        sReactiveTried = true;
        const std::string body = FSShaderUtil::readShaderFile("deferred", "fsFSRReactiveC.glsl", "FSRenderFSRReactive");
        if (body.empty())
        {
            return false;
        }
        FSGLStream::DirectScope direct;
        sReactiveProgram = FSShaderUtil::buildComputeProgram("#version 430 core\n" + body, "FSRenderFSRReactive", "the reactive mask");
        if (sReactiveProgram)
        {
            sRxLocPre = glGetUniformLocation(sReactiveProgram, "fs_rx_pre");
            sRxLocPost = glGetUniformLocation(sReactiveProgram, "fs_rx_post");
            sRxLocSize = glGetUniformLocation(sReactiveProgram, "fs_rx_size");
            sRxLocScale = glGetUniformLocation(sReactiveProgram, "fs_rx_scale");
            sRxLocPrev = glGetUniformLocation(sReactiveProgram, "fs_rx_prev");
            sRxLocStill = glGetUniformLocation(sReactiveProgram, "fs_rx_still");
            sRxLocHistory = glGetUniformLocation(sReactiveProgram, "fs_rx_history");
            sRxLocMotion = glGetUniformLocation(sReactiveProgram, "fs_rx_motion");
            sRxLocUseMotion = glGetUniformLocation(sReactiveProgram, "fs_rx_use_motion");
            sRxLocHair = glGetUniformLocation(sReactiveProgram, "fs_rx_hair");
            sRxLocUseHair = glGetUniformLocation(sReactiveProgram, "fs_rx_use_hair");
            sRxLocMedia = glGetUniformLocation(sReactiveProgram, "fs_rx_media");
            sRxLocMediaReactive = glGetUniformLocation(sReactiveProgram, "fs_rx_media_reactive");
            sRxLocPreWeather = glGetUniformLocation(sReactiveProgram, "fs_rx_pre_weather");
            sRxLocUseWeather = glGetUniformLocation(sReactiveProgram, "fs_rx_use_weather");
        }
        glUseProgram(LLGLSLShader::sCurBoundShader);
        return sReactiveProgram != 0;
    }

    void build_reactive(FSFrameHookContext& ctx)
    {
        LLRenderTarget* post = ctx.mSource ? *ctx.mSource : nullptr;
        LLRenderTarget* pre = FSTAA::preAlphaThisFrame();
        if (!post || !pre || pre->getWidth() != post->getWidth() || pre->getHeight() != post->getHeight() || !ensure_reactive_program())
        {
            return;
        }
        const U32 w = post->getWidth();
        const U32 h = post->getHeight();
        if (fsEnsureTarget(sReactive, w, h, GL_R8) == FSTargetResult::Failed)
        {
            return;
        }
        static LLCachedControl<F32> scale(gSavedSettings, "FSRenderFSRReactiveScale", 1.5f);
        bool fresh = false;
        for (LLRenderTarget*& c : sContrib)
        {
            const FSTargetResult made = fsEnsureTarget(c, w, h, GL_R16F);
            if (made == FSTargetResult::Failed)
            {
                return;
            }
            fresh |= made != FSTargetResult::Reused;
        }
        const FSFrameData& frame = FSFrameData::get();
        // last frame's contribution is there to compare with (no teleport, cut or resize since), reprojected by the
        // motion vectors; at the same pixel when the camera stood still
        const bool history = !fresh && sContribFrame != 0 && sContribFrame + 1 == frame.mFrame && frame.mHistoryValid &&
                             frame.mHasPrevCamera;
        const bool still = history && frame.mCamera.mView == frame.mPrevCamera.mView && frame.mCamera.mProj == frame.mPrevCamera.mProj;
        LLRenderTarget* prev = sContrib[sContribIndex];
        LLRenderTarget* next = sContrib[1 - sContribIndex];
        // Three units of fsr3gl's range (compute shaders see 32 texture units on some drivers; the 46 and 47 used before
        // were past it, so the samplers read whatever unit 0 held), through LLTexUnit so its cache stays right
        const S32 unit_pre = (S32)sTexUnitBase;
        const S32 unit_post = unit_pre + 1;
        const S32 unit_prev = unit_pre + 2;
        const S32 unit_motion = unit_pre + 3;
        const S32 unit_hair = unit_pre + 4;
        const S32 unit_media = unit_pre + 5;
        const S32 unit_weather = unit_pre + 6;
        const bool use_weather = sPreWeather && sPreWeatherFrame == LLFrameTimer::getFrameCount() &&
                                 sPreWeather->getWidth() == w && sPreWeather->getHeight() == h;
        static LLCachedControl<F32> media_reactive(gSavedSettings, "FSRenderFSRMediaReactive", 0.8f);
        const bool use_media = sMediaMask && sMediaMaskFrame == LLFrameTimer::getFrameCount() && sMediaMask->getWidth() == w &&
                               sMediaMask->getHeight() == h && media_reactive > 0.f;
        LLRenderTarget* motion = FSMotionVectors::current();
        const bool use_motion = motion && motion->getWidth() == w && motion->getHeight() == h;
        LLRenderTarget* hair = FSMotionVectors::riggedAlphaMask();
        const bool use_hair = hair && hair->getWidth() == w && hair->getHeight() == h;
        gGL.getTexUnit(0)->activate(); // the unit the pass puts back at its end, as before
        FSComputePass pass(sReactiveProgram);
        pass.texture(unit_media, use_media ? sMediaMask->getTexture() : prev->getTexture());
        pass.texture(unit_hair, use_hair ? hair->getTexture() : prev->getTexture());
        pass.texture(unit_weather, use_weather ? sPreWeather->getTexture() : prev->getTexture());
        pass.texture(unit_pre, pre->getTexture());
        pass.texture(unit_post, post->getTexture());
        pass.texture(unit_prev, prev->getTexture());
        pass.texture(unit_motion, use_motion ? motion->getTexture() : prev->getTexture());
        glUniform1i(sRxLocPre, unit_pre);
        glUniform1i(sRxLocPost, unit_post);
        glUniform1i(sRxLocPrev, unit_prev);
        glUniform2i(sRxLocSize, (GLint)w, (GLint)h);
        glUniform1f(sRxLocScale, llclamp((F32)scale, 0.f, 10.f));
        glUniform1f(sRxLocStill, still ? 1.f : 0.f);
        glUniform1f(sRxLocHistory, history ? 1.f : 0.f);
        glUniform1i(sRxLocMotion, unit_motion);
        glUniform1f(sRxLocUseMotion, use_motion ? 1.f : 0.f);
        glUniform1i(sRxLocHair, unit_hair);
        glUniform1f(sRxLocUseHair, use_hair ? 1.f : 0.f);
        glUniform1i(sRxLocMedia, unit_media);
        glUniform1f(sRxLocMediaReactive, use_media ? llclamp((F32)media_reactive, 0.f, 0.9f) : 0.f);
        glUniform1i(sRxLocPreWeather, unit_weather);
        glUniform1f(sRxLocUseWeather, use_weather ? 1.f : 0.f);
        pass.image(0, sReactive->getTexture(), GL_WRITE_ONLY, GL_R8);
        pass.image(1, next->getTexture(), GL_WRITE_ONLY, GL_R16F);
        pass.dispatch2D(w, h, 8, 8);
        // fsr3gl samples the mask, and the next frame's pass samples the contribution (and writes the other one)
        pass.end(FSGPU::IMAGE_WRITE, FSGPU::SAMPLED_READ | FSGPU::IMAGE_WRITE);
        sContribIndex = 1 - sContribIndex;
        sContribFrame = frame.mFrame;
        sReactiveFrame = LLFrameTimer::getFrameCount();
    }
    bool reactive_active()
    {
        return FSFSR::reactiveWanted();
    }

    // PostHDRScene, before the reactive mask: where media on a prim plays this frame. FSR takes a pixel that doesn't
    // move for one whose picture stays, so a video's frames were blended into each other and it looked blocky; FSR 3.1
    // wants animated textures in its transparency and composition mask, and reactive. The faces of the media whose
    // picture changed in the last half second (a still page keeps the history, which keeps it sharp) are drawn again,
    // jittered like the scene and tested against its depth, into an R8 mask at the render resolution.
    // Weather: the rain's puddles where rings fall or trails ripple go in too (draw_puddle_mask).
    bool puddle_mask_wanted()
    {
        const FSWeather& weather = FSWeather::instance();
        return gFSPuddleMaskProgram.isComplete() && gPipeline.mScreenTriangleVB.notNull() && weather.groundActive() &&
               weather.wetGround() && weather.puddles() && weather.puddleLevel() > 0.f &&
               !weather.snowLying(); // the rain ground binding takes no snow units here
    }

    // Full screen, before the media's faces: the puddles' rings and trails change their shading on ground that
    // doesn't move, so FSR blended them into its history and they blurred away (fsPuddleMaskF.glsl)
    void draw_puddle_mask()
    {
        LLGLSLShader& shader = gFSPuddleMaskProgram;
        LLGLDepthTest no_depth(GL_FALSE, GL_FALSE);
        LLGLDisable blend(GL_BLEND);
        const FSPrecipitation::SceneCameraScope scene_camera("puddle mask"); // the G-buffer's camera, not what the post passes left
        gPipeline.bindDeferredShader(shader); // scene depth, screen size, inverse projection
        const S32 shelter_unit = shader.mActiveTextureChannels;
        fs_bind_rain_ground(shader, -1, false, true); // puddle level, rain, roof map, puddle trails
        gPipeline.mScreenTriangleVB->setBuffer();
        gPipeline.mScreenTriangleVB->drawArrays(LLRender::TRIANGLES, 0, 3);
        // the roof map's unit and the trail map's (fs_bind_rain_ground: past the snow's three)
        for (S32 unit : { shelter_unit, shelter_unit + 4 })
        {
            if (unit < llmin(gGLManager.mNumTextureImageUnits, (S32)LL_NUM_TEXTURE_LAYERS))
            {
                gGL.getTexUnit(unit)->unbind(LLTexUnit::TT_TEXTURE);
            }
        }
        gGL.getTexUnit(0)->activate();
        gPipeline.unbindDeferredShader(shader);
    }

    void build_media_mask(FSFrameHookContext& ctx)
    {
        LLRenderTarget* scene = ctx.mSource ? *ctx.mSource : nullptr;
        LLRenderTarget& depth = gPipeline.mRT->deferredScreen;
        if (!scene || !depth.getDepth())
        {
            return;
        }
        const U32 w = scene->getWidth();
        const U32 h = scene->getHeight();
        if (depth.getWidth() != w || depth.getHeight() != h)
        {
            return;
        }

        constexpr F64 PLAYING_WITHIN = 0.5;
        const F64 now = LLTimer::getTotalSeconds();
        std::vector<LLFace*> faces;
        const bool puddles = puddle_mask_wanted();
        static LLViewerMedia::impl_list s_no_media;
        LLViewerMedia::impl_list& media = (gDebugProgram.isComplete() && LLViewerMedia::instanceExists())
                                              ? LLViewerMedia::getInstance()->getPriorityList()
                                              : s_no_media;
        for (LLViewerMediaImpl* impl : media)
        {
            if (!impl || impl->isMediaDisabled() || !impl->hasMedia() || now - impl->fsPictureChangedAt() > PLAYING_WITHIN)
            {
                continue;
            }
            LLViewerMediaTexture* tex = LLViewerTextureManager::findMediaTexture(impl->getMediaTextureID());
            if (!tex || !tex->isPlaying())
            {
                continue;
            }
            const LLViewerTexture::ll_face_list_t* list = tex->getFaceList(LLRender::DIFFUSE_MAP);
            const S32 count = tex->getNumFaces(LLRender::DIFFUSE_MAP);
            for (S32 i = 0; list && i < count && i < (S32)list->size(); ++i)
            {
                LLFace* face = (*list)[i];
                LLDrawable* drawable = face ? face->getDrawable() : nullptr;
                if (drawable && !drawable->isDead() && !drawable->isState(LLDrawable::RIGGED) && face->getVertexBuffer() &&
                    face->getIndicesCount() > 0 && face->getGeomCount() > 0 && (drawable->isActive() || drawable->getRegion()))
                {
                    faces.push_back(face);
                }
            }
        }
        if (faces.empty() && !puddles)
        {
            return;
        }
        if (fsEnsureTarget(sMediaMask, w, h, GL_R8) == FSTargetResult::Failed)
        {
            return;
        }

        LLVertexBuffer::unbind();
        sMediaMask->bindTarget();
        glClearColor(0.f, 0.f, 0.f, 0.f);
        sMediaMask->clear(GL_COLOR_BUFFER_BIT);
        if (puddles)
        {
            draw_puddle_mask(); // reads the depth, so before it is attached; the faces then draw over it at 1
        }
        // the scene's depth, as the held overlays test against it under FSR (fs_render_taa_overlays)
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, depth.getDepth(), 0);
        if (!faces.empty())
        {
            FSTAA::JitterScope jitter(true);
            LLGLDepthTest depth_test(GL_TRUE, GL_FALSE, GL_LEQUAL);
            LLGLDisable blend(GL_BLEND);
            LLGLDisable cull(GL_CULL_FACE);
            LLGLEnable offset(GL_POLYGON_OFFSET_FILL);
            FSReverseZ::polygonOffset(-1.f, -4.f);  // the face is the surface in that depth: toward the camera
            gGL.setColorMask(true, false);

            gGL.matrixMode(LLRender::MM_PROJECTION);
            gGL.pushMatrix();
            gGL.loadMatrix(gGLProjection);
            gGL.matrixMode(LLRender::MM_MODELVIEW);
            gGL.pushMatrix();
            gGLLastMatrix = NULL;
            gGL.loadMatrix(gGLModelView);

            gDebugProgram.bind();
            gGL.diffuseColor4f(1.f, 1.f, 1.f, 1.f);
            for (LLFace* face : faces)
            {
                LLDrawable* drawable = face->getDrawable();
                gGL.pushMatrix();
                gGL.multMatrix((GLfloat*)(drawable->isActive() ? drawable->getRenderMatrix().mMatrix
                                                               : drawable->getRegion()->mRenderMatrix.mMatrix));
                LLVertexBuffer* vb = face->getVertexBuffer();
                vb->setBuffer();
                vb->draw(LLRender::TRIANGLES, face->getIndicesCount(), face->getIndicesStart());
                gGL.popMatrix();
            }
            gDebugProgram.unbind();

            gGL.matrixMode(LLRender::MM_PROJECTION);
            gGL.popMatrix();
            gGL.matrixMode(LLRender::MM_MODELVIEW);
            gGL.popMatrix();
            gGLLastMatrix = NULL;
            FSReverseZ::polygonOffset(0.f, 0.f);
            gGL.setColorMask(true, true);
        }
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, 0, 0);
        sMediaMask->flush();
        LLVertexBuffer::unbind();
        sMediaMaskFrame = LLFrameTimer::getFrameCount();
    }
    bool media_mask_active()
    {
        static LLCachedControl<bool> media_mask(gSavedSettings, "FSRenderFSRMediaMask", true);
        return media_mask && FSFSR::frameActive();
    }

    LLTrace::BlockTimerStatHandle FTM_FS_FSR_MEDIA_MASK("FS FSR Media Mask");
    FSFrameHooks::Registration sMediaMaskHook(FSFramePoint::PostHDRScene, -100, "FS FSR Media Mask", FTM_FS_FSR_MEDIA_MASK,
                                              &build_media_mask, &media_mask_active,
                                              { FSFrameHooks::reads(FSFrameResource::DEPTH, FSGPU::ATTACHMENT),
                                                FSFrameHooks::writes(FSFrameResource::MEDIA_MASK, FSGPU::ATTACHMENT) });

    LLTrace::BlockTimerStatHandle FTM_FS_FSR_REACTIVE("FS FSR Reactive Mask");
    FSFrameHooks::Registration sReactiveMask(FSFramePoint::PostHDRScene, 0, "FS FSR Reactive Mask", FTM_FS_FSR_REACTIVE,
                                             &build_reactive, &reactive_active,
                                             { FSFrameHooks::reads(FSFrameResource::SCENE, FSGPU::SAMPLED_READ),
                                               FSFrameHooks::reads(FSFrameResource::PRE_ALPHA, FSGPU::SAMPLED_READ),
                                               FSFrameHooks::reads(FSFrameResource::MOTION, FSGPU::SAMPLED_READ),
                                               FSFrameHooks::reads(FSFrameResource::HAIR_MASK, FSGPU::SAMPLED_READ),
                                               FSFrameHooks::reads(FSFrameResource::MEDIA_MASK, FSGPU::SAMPLED_READ),
                                               FSFrameHooks::readsWrites(FSFrameResource::REACTIVE_HISTORY, FSGPU::SAMPLED_READ, FSGPU::IMAGE_WRITE),
                                               FSFrameHooks::writes(FSFrameResource::REACTIVE, FSGPU::IMAGE_WRITE) });
    // after FXAA/SMAA/TAA's place, before the lens effects, grain and vignette
    FSFrameHooks::Registration sUpscale(FSFramePoint::PostAfterAntiAlias, 2000, "FS FSR Upscale", FTM_FS_FSR, &upscale, &upscale_active,
                                        { FSFrameHooks::reads(FSFrameResource::SCENE, FSGPU::SAMPLED_READ),
                                          FSFrameHooks::reads(FSFrameResource::DEPTH, FSGPU::SAMPLED_READ),
                                          FSFrameHooks::reads(FSFrameResource::MOTION, FSGPU::SAMPLED_READ),
                                          FSFrameHooks::reads(FSFrameResource::REACTIVE, FSGPU::SAMPLED_READ),
                                          FSFrameHooks::reads(FSFrameResource::MEDIA_MASK, FSGPU::SAMPLED_READ),
                                          FSFrameHooks::writes(FSFrameResource::POST_TARGET, FSGPU::IMAGE_WRITE) });
    // PostAfterFinishing, last: a real frame's present still held on the render thread (overlapped frame generation)
    // runs before this frame's present writes the back buffer; as late as possible, so it overlaps this frame's replay
    void flush_held_present(FSFrameHookContext&)
    {
        FSGLStream::flushScheduledOnRender();
    }
    bool flush_active()
    {
        return frame_gen_setting();
    }
    LLTrace::BlockTimerStatHandle FTM_FS_FSR_FLUSH("FS FSR Held Present");
    FSFrameHooks::Registration sFlush(FSFramePoint::PostAfterFinishing, 9000, "FS FSR Held Present", FTM_FS_FSR_FLUSH,
                                      &flush_held_present, &flush_active,
                                      { FSFrameHooks::writes(FSFrameResource::BACK_BUFFER, FSGPU::ATTACHMENT) });

    LLTrace::BlockTimerStatHandle FTM_FS_FSR_NO_UI("FS FSR Frame Capture");
    FSRenderLifecycle::Registration sLifecycle("FSFSR", &unload_programs, &release_gl);
#endif // FS_HAVE_FSR3GL
}

namespace FSFSR
{
    void afterWorldOverlays()
    {
#if FS_HAVE_FSR3GL
        if (!capture_active())
        {
            return;
        }
        LL_RECORD_BLOCK_TIME(FTM_FS_FSR_NO_UI);
        FSFrameHookContext ctx{ gPipeline, FSFramePoint::AfterPresent };
        capture_no_ui(ctx);
#endif
    }

    bool supported()
    {
#if FS_HAVE_FSR3GL
        return gGLManager.mGLVersion >= 4.45f;
#else
        return false;
#endif
    }

    bool wanted()
    {
        static LLCachedControl<bool> has_hdr(gSavedSettings, "RenderHDREnabled", true);
#if FS_HAVE_FSR3GL
        if (sCtxFailed)
        {
            return false;   // it couldn't start: full resolution and no jitter, as without it
        }
#endif
        return setting_on() && supported() && LLPipeline::sRenderDeferred && has_hdr;
    }

    void prewarm()
    {
#if FS_HAVE_FSR3GL
        if (sContext || sCtxFailed || !wanted() || !gViewerWindow)
        {
            return;
        }
        const LLRect rect = gViewerWindow->getWorldViewRectRaw();
        if (rect.getWidth() <= 0 || rect.getHeight() <= 0)
        {
            return;
        }
        const U32 dw = (U32)rect.getWidth();
        const U32 dh = (U32)rect.getHeight();
        const U32 rw = llmax((U32)std::ceil((F32)dw / ratio()), 1u);
        const U32 rh = llmax((U32)std::ceil((F32)dh / ratio()), 1u);
        ensure_context(rw, rh, dw, dh);
#endif
    }

    void beginFrame(bool for_snapshot)
    {
        // Snapshots (a SnapshotGuard lives: scaleMainTarget renders them at full size) and reflection probes leave the
        // scale alone; the targets go back to it on the first frame after (ensureMainScale)
        const bool snapshot = for_snapshot || gSnapshot || gCubeSnapshot || FSDynamicResolution::suspended();
        sFrameWanted = wanted() && !snapshot;
#if FS_HAVE_FSR3GL
        if (snapshot && frame_gen_setting())
        {
            FSGLStream::flushScheduledOnRender();   // a held real frame first: a snapshot frame runs no frame points
        }
#endif
#if FS_HAVE_FSR3GL
        if (!setting_on() && sContext)
        {
            FSGLStream::flushScheduledOnRender();   // a held real frame reads the window copy released below
            release_gl();
        }
        // not wanted for another reason (unsupported, no HDR, the context failed, inputs missing): its targets go,
        // but not the context state (release_gl would clear sCtxFailed and the context would be tried every frame)
        if (!wanted() && (sOutput || sOutputPair || sReactive || sContrib[0] || sContrib[1] || sFGWindow || sFGWindowHeld || sFGNoUi ||
                          sFGWithUi || sFGInterp))
        {
            FSGLStream::flushScheduledOnRender();
            fsDeleteTarget(sOutput);
            fsDeleteTarget(sOutputPair);
            fsDeleteTarget(sReactive);
            fsDeleteTarget(sMediaMask);
            fsDeleteTarget(sContrib[0]);
            fsDeleteTarget(sContrib[1]);
            sContribFrame = 0;
            fsDeleteTarget(sFGWindow);
            fsDeleteTarget(sFGWindowHeld);
            fsDeleteTarget(sFGNoUi);
            sFGNoUiTaken = false;
            fsDeleteTarget(sFGWithUi);
            fsDeleteTarget(sFGInterp);
            sFGPrepared = false;
            sFGReset = true;
            sFGShown = 0;
        }
        // FSRenderFSRReactive off: the mask and its two contribution images (by the setting, not this frame's
        // reactiveWanted, so a snapshot frame doesn't free and remake them)
        if (!reactive_setting() && (sReactive || sContrib[0] || sContrib[1]))
        {
            fsDeleteTarget(sReactive);
            fsDeleteTarget(sContrib[0]);
            fsDeleteTarget(sContrib[1]);
            sContribFrame = 0;
        }
        // frame generation off with FSR still on: its five targets (about 265 MB at 4K) go too
        if (setting_on() && !frame_gen_setting() && (sFGWindow || sFGWindowHeld || sFGNoUi || sFGWithUi || sFGInterp))
        {
            FSGLStream::flushScheduledOnRender();
            fsDeleteTarget(sFGWindow);
            fsDeleteTarget(sFGWindowHeld);
            fsDeleteTarget(sFGNoUi);
            sFGNoUiTaken = false;
            fsDeleteTarget(sFGWithUi);
            fsDeleteTarget(sFGInterp);
            sFGPrepared = false;
            sFGReset = true;
            sFGShown = 0;
        }
#endif
        if (snapshot)
        {
            return;
        }
        F32 scale = 1.f;
#if FS_HAVE_FSR3GL
        if (sFrameWanted)
        {
            scale = 1.f / ratio();
        }
#endif
        if (scale != sAppliedScale)
        {
            sAppliedScale = scale;
#if FS_HAVE_FSR3GL
            sReset = true;
            sFGReset = true;
#endif
        }
        FSDynamicResolution::ensureMainScale("FSR");
    }

    F32 appliedScale()
    {
        return sAppliedScale;
    }

    bool frameActive()
    {
        return sFrameWanted && FSTAA::frameActive();
    }

    bool jitterWanted()
    {
        return sFrameWanted;
    }

    void capturePreWeather(LLRenderTarget& screen)
    {
        if (!frameActive() || !reactiveWanted())
        {
            return;
        }
        const U32 width = screen.getWidth();
        const U32 height = screen.getHeight();
        LL_PROFILE_GPU_ZONE("fsr pre weather copy");
        screen.flush();
        if (fsEnsureTarget(sPreWeather, width, height, GL_RGBA16F) != FSTargetResult::Failed)
        {
            sPreWeather->copyContents(screen, 0, 0, width, height, 0, 0, width, height, GL_COLOR_BUFFER_BIT, GL_NEAREST);
            sPreWeatherFrame = LLFrameTimer::getFrameCount();
        }
        screen.bindTarget();
    }

    bool reactiveWanted()
    {
#if FS_HAVE_FSR3GL
        return reactive_setting() && sFrameWanted;
#else
        return false;   // sFrameWanted is never true without fsr3gl
#endif
    }

    void nextJitter(U32 render_width, F32& px_x, F32& px_y)
    {
        px_x = px_y = 0.f;
#if FS_HAVE_FSR3GL
        const U32 out = FSFrameData::get().mOutputWidth;
        const U32 display_width = out ? out : (U32)std::lround((F32)render_width / llmax(sAppliedScale, 0.1f));
        const S32 phases = llmax(fsr3gl::getJitterPhaseCount(render_width, display_width), 1);
        sJitterPhases = (U32)phases;
        sJitterIndex = (sJitterIndex + 1) % (U32)phases;
        fsr3gl::getJitterOffset((S32)sJitterIndex, phases, &px_x, &px_y);
        static LLCachedControl<F32> taa_bias(gSavedSettings, "FSRenderTAATextureBias", -0.5f);
        const F32 ratio = display_width ? (F32)render_width / (F32)display_width : 1.f;
        sLodBias = llclamp(std::log2(llmax(ratio, 0.01f)) + llmin((F32)taa_bias, 0.f), -2.f, 0.f);
#endif
    }

    F32 lodBias()
    {
        return sLodBias;
    }

    U32 jitterPhases()
    {
        return sJitterPhases;
    }

    bool frameGenWanted()
    {
#if FS_HAVE_FSR3GL
        return frame_gen_possible() && wanted();
#else
        return false;
#endif
    }

    bool frameGenNeedsTiming()
    {
        static LLCachedControl<bool> adaptive(gSavedSettings, "FSRenderFSRFrameGenAdaptive", true);
        return adaptive && frameGenWanted();
    }

    bool frameGenHalvesTarget()
    {
        static LLCachedControl<bool> adaptive(gSavedSettings, "FSRenderFSRFrameGenAdaptive", true);
        return !adaptive && frameGenActive();
    }

    bool configured()
    {
        return setting_on() && supported();
    }

    bool frameGenActive()
    {
#if FS_HAVE_FSR3GL
        return frameGenWanted() && sFGShown > 0;
#else
        return false;
#endif
    }

    F32 frameGenRenderedCap()
    {
#if FS_HAVE_FSR3GL
        static LLCachedControl<bool> halve(gSavedSettings, "FSRenderFSRFrameGenHalveLimit", true);
        if (!halve || !frameGenActive())
        {
            return 0.f;
        }
        const F32 shown = fg_shown_fps();
        if (shown <= 0.f)
        {
            return 0.f; // no refresh, limit or target known: nothing to cap to
        }
        return llmax(shown * 0.5f, 10.f);
#else
        return 0.f;
#endif
    }

    bool frameGenHalvesLimit()
    {
        return frameGenRenderedCap() > 0.f;
    }

    F32 takeGeneratedRate()
    {
#if FS_HAVE_FSR3GL
        const F32 seconds = sFGRateTimer.getElapsedTimeAndResetF32();
        const F32 rate = seconds > 0.f ? (F32)sFGGenerated / seconds : 0.f;
        sFGGenerated = 0;
        return rate;
#else
        return 0.f;
#endif
    }

    void frameGenWindow(U32& texture, S32& width, S32& height)
    {
#if FS_HAVE_FSR3GL
        texture = sFGWindow ? sFGWindow->getTexture() : 0;
        width = sFGWindow ? (S32)sFGWindow->getWidth() : 0;
        height = sFGWindow ? (S32)sFGWindow->getHeight() : 0;
#else
        texture = 0;
        width = height = 0;
#endif
    }

    bool beforeSwap(void (*first_swap)(U64), U64 value, bool overlap)
    {
#if FS_HAVE_FSR3GL
        const bool prepared = sFGPrepared;
        sFGPrepared = false;
        const bool no_ui = sFGNoUiTaken;
        sFGNoUiTaken = false;
        // Rule: a frame shown without an interpolated frame before it resets the next interpolation (skip() below):
        // fsr3gl's frame ids go on by one, so it can't see the gap and would blend stale colour with new motion.
        auto skip = [](FGOutcome outcome)
        {
            fg_note(outcome);
            sFGReset = true;
            sFGShown = 0;
            return false;
        };
        if (!frameGenWanted())
        {
            sFGReset = true;
            sFGShown = 0;
            return false;
        }
        if (!fg_needed())
        {
            return skip(FG_NOT_NEEDED);     // this frame's inputs weren't made either
        }
        if (!prepared || !sContext || !sOutput || !no_ui || !sFGNoUi)
        {
            return skip(FG_NOT_PREPARED);
        }
        if (!FSGLStream::isRecording())
        {
            if (!sFGWarned)
            {
                sFGWarned = true;
                LL_WARNS("FSR") << "Frame generation needs the render thread (FSRenderThread): real frames only" << LL_ENDL;
            }
            return skip(FG_NO_THREAD);
        }
        const LLRect rect = gViewerWindow->getWorldViewRectRaw();
        const U32 dw = (U32)rect.getWidth();
        const U32 dh = (U32)rect.getHeight();
        const S32 ww = gViewerWindow->getWindowWidthRaw();
        const S32 wh = gViewerWindow->getWindowHeightRaw();
        if (dw != sCtxDisplayW || dh != sCtxDisplayH || sOutput->getWidth() != dw || sOutput->getHeight() != dh || ww <= 0 || wh <= 0)
        {
            return skip(FG_SIZE);
        }
        // this frame's W goes into the other target: the last one's is still to be presented from its own
        std::swap(sFGWindow, sFGWindowHeld);
        if (fsEnsureTarget(sFGWindow, (U32)ww, (U32)wh, GL_RGBA8) == FSTargetResult::Failed ||
            fsEnsureTarget(sFGWithUi, dw, dh, GL_RGBA16F) == FSTargetResult::Failed ||
            fsEnsureTarget(sFGInterp, dw, dh, GL_RGBA16F) == FSTargetResult::Failed)
        {
            return skip(FG_FAILED);
        }

        LL_PROFILE_GPU_ZONE("fsr frame generation");
        LLGLDisable scissor(GL_SCISSOR_TEST);   // the UI can leave it on; blits obey it
        copy_back_buffer(*sFGWindow, 0, 0, ww, wh);
        copy_back_buffer(*sFGWithUi, rect.mLeft, rect.mBottom, (S32)dw, (S32)dh);

        fsr3gl::InterpolateDesc d;
        d.currentColor = { sFGNoUi->getTexture(), dw, dh };
        d.currentColorWithUi = { sFGWithUi->getTexture(), dw, dh };
        d.output = { sFGInterp->getTexture(), dw, dh };
        d.renderWidth = sFGRenderW;
        d.renderHeight = sFGRenderH;
        d.frameTimeDeltaMs = sFGDeltaMs;
        d.cameraNear = sFGNear;
        d.cameraFar = sFGFar;
        d.cameraFovAngleVertical = sFGFov;
        d.viewSpaceToMetersFactor = 1.f;
        d.reset = sFGReset;
        d.transferFunction = fsr3gl::TransferFunction::SRGB;
        d.frameID = sFGFrameID;
        const fsr3gl::Result r = fsr3gl::dispatchInterpolation(sContext, d);
        restore_viewer_state();
        const bool was_reset = sFGReset;
        sFGReset = false;
        if (r != fsr3gl::Result::Ok)
        {
            LL_WARNS_ONCE("FSR") << "Frame interpolation failed: " << fsr3gl::resultToString(r) << LL_ENDL;
            return skip(FG_FAILED);
        }
        if (was_reset)
        {
            // the interpolation that resets isn't an in-between frame; the next one is (no reset again here)
            fg_note(FG_RESET);
            sFGShown = 0;
            return false;
        }

        // I over the world view (the UI around it is still in the back buffer), shown first; then the real frame back
        LLRenderTarget::copyContentsToFramebuffer(*sFGInterp, 0, 0, (S32)dw, (S32)dh, rect.mLeft, rect.mBottom,
                                                  rect.mLeft + (S32)dw, rect.mBottom + (S32)dh, GL_COLOR_BUFFER_BIT, GL_NEAREST);
        if (!overlap)
        {
            FSGLStream::recordCall(first_swap, value);
            LLRenderTarget::copyContentsToFramebuffer(*sFGWindow, 0, 0, ww, wh, 0, 0, ww, wh, GL_COLOR_BUFFER_BIT, GL_NEAREST);
        }
        sFGShown = llmin(sFGShown + 1, 1000u);
        fg_note(FG_SHOWN);
        return true;
#else
        return false;
#endif
    }
}
