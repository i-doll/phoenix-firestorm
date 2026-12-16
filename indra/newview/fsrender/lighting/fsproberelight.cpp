/**
 * @file fsproberelight.cpp
 * @brief Reflection probe faces relit from a stored G-buffer instead of rendered again (FSPerfProbeRelight)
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

#include "fsrender/lighting/fsproberelight.h"
#include "fsrender/core/fsdrawutil.h" // render-architecture: fsDrawScreenTriangle
#include "fsreversez.h"

#include "llappviewer.h"
#include "lldrawable.h"
#include "llframetimer.h"
#include "llgl.h"
#include "llglslshader.h"
#include "llreflectionmap.h"
#include "llrender.h"
#include "llrendertarget.h"
#include "llspatialpartition.h"
#include "llstaticstringtable.h"
#include "lltexturefetch.h"
#include "llvertexbuffer.h"
#include "llviewercamera.h"
#include "llviewercontrol.h"
#include "llviewerobject.h"
#include "llviewerregion.h"
#include "llviewershadermgr.h"
#include "llworld.h"
#include "pipeline.h"

namespace
{
    // Texture unit used only while the storage is allocated and the G-buffer formats are read, its previous
    // bindings put back after. Untracked by LLRender (see the list of untracked units in use: 40/41 VBOIT,
    // 42 SPD source, 43 fog, 44 SPD Hi-Z, 45 aerial perspective, 46/47 PPR and screen-space shadows, 48 probe
    // interior map).
    constexpr GLuint FS_RELIGHT_SETUP_UNIT = 60;

    constexpr U32 FACES = 6;
    constexpr U32 NORMAL_ATTACHMENT = 2;    // frag_data[2]: normal, with the G-buffer flags in alpha
    constexpr F32 LOG_INTERVAL = 10.f;
    constexpr F32 TEXTURE_SETTLE_STALE = 30.f;
    constexpr F32 HIT_RATE_WINDOW = 30.f;       // the hit rate that decides whether storage is worth keeping
    constexpr U32 HIT_RATE_MIN_FACES = 36;      // eligible faces in the window before it decides anything
    constexpr F32 PAUSE_MIN = 60.f;             // storing pauses this long after a useless window, doubling
    constexpr F32 PAUSE_MAX = 600.f;
    constexpr F32 SCORE_TIME_CONSTANT = 120.f;  // how fast a probe's relit and refresh counts fade
    constexpr F32 NEAR_DISTANCE = 32.f;         // a probe this far from the camera is worth half of one at it
    constexpr F32 KEEP_MARGIN = 1.25f;          // a probe replaces a kept one only when worth this much more
    constexpr F32 MIN_ANGLE = 1.f / 128.f;      // objects smaller than this (radius over distance) are left out

    struct Face
    {
        bool mValid = false;
        F32 mTime = 0.f;        // when it was captured
        bool mTexturesPending = false;
        U64 mCameraKey = 0;
        U64 mSceneKey = 0;
    };

    struct Slot
    {
        const LLReflectionMap* mProbe = nullptr;
        std::vector<GLuint> mTex;   // a 2D array of FACES layers per colour attachment, then depth
        Face mFaces[FACES];
        F32 mLastUse = 0.f;
        bool mKept = false;         // admitted: not recycled for other probes' refreshes

        void clearFaces()
        {
            for (Face& f : mFaces)
            {
                f = Face();
            }
        }

        bool hasFaces() const
        {
            for (const Face& f : mFaces)
            {
                if (f.mValid)
                {
                    return true;
                }
            }
            return false;
        }
    };

    // What decides which probes keep their storage. Counts fade with SCORE_TIME_CONSTANT.
    struct ProbeStats
    {
        F32 mLastRefresh = -1.f;    // when its current or last refresh started
        F32 mPrevRefresh = -1.f;    // and the one before
        F32 mRelit = 0.f;           // faces relit from storage
        F32 mRefreshes = 0.f;
        F32 mScoreTime = 0.f;
    };

    // The G-buffer layout the storage was made for
    struct Layout
    {
        U32 mWidth = 0;
        U32 mHeight = 0;
        std::vector<GLint> mFormats;    // colour attachments, then depth
        std::vector<GLuint> mNames;     // the G-buffer textures they were read from
        U64 mBytesPerProbe = 0;
        bool mValid = false;
    };

    std::vector<Slot> sSlots;
    Layout sLayout;
    U32 sMaxSlots = 0;
    bool sFailed = false;       // a copy failed: off for the rest of the session
    bool sCheckErrors = false;  // check the next copies for GL errors (new storage)

    LLGLSLShader sSkyResetProgram;  // postDeferredNoTCV.glsl + fsProbeRelightF.glsl
    bool sProgramTried = false;

    // the face being captured (beginFace .. endFace)
    LLReflectionMap* sProbe = nullptr;
    U32 sFace = 0;
    bool sEligible = false;
    bool sSceneKeyReady = false;    // restoreGBuffer worked the keys out for storeGBuffer
    bool sSceneStable = false;
    U64 sCameraKey = 0;
    U64 sSceneKey = 0;

    // the probe whose refresh (irradiance then radiance faces) is under way; its slot is never taken
    const LLReflectionMap* sRefreshProbe = nullptr;
    std::unordered_map<const LLReflectionMap*, ProbeStats> sStats;

    // the scene key is the same for every face of a probe: worked out once a frame per probe
    const LLReflectionMap* sKeyProbe = nullptr;
    U32 sKeyFrame = 0;
    U64 sKeyCached = 0;
    bool sKeyStable = false;
    F32 sReachUsed = 0.f;

    // FSPerfProbeRelightMinHitRate: storage freed and storing paused while it doesn't pay
    F32 sPausedUntil = -1.f;
    F32 sPauseLength = PAUSE_MIN;
    F32 sWindowStart = -1.f;
    U32 sWindowFaces = 0;
    U32 sWindowRelit = 0;

    // counts for the log
    U32 sRelit = 0;
    U32 sRelitRadiance = 0;
    U32 sFull = 0;
    U32 sMissNone = 0;
    U32 sMissCamera = 0;
    U32 sMissScene = 0;
    U32 sMissUnstable = 0;
    U32 sMissAge = 0;
    U32 sMissPaused = 0;
    U32 sStored = 0;
    U32 sNotAdmitted = 0;
    U32 sEvicted = 0;
    U32 sKeptNew = 0;

    bool setting_on()
    {
        static LLCachedControl<bool> on(gSavedSettings, "FSPerfProbeRelight", false);
        return on;
    }

    bool paused()
    {
        return sPausedUntil >= 0.f && gFrameTimeSeconds < sPausedUntil;
    }

    F32 max_age()
    {
        static LLCachedControl<F32> max_stale(gSavedSettings, "FSPerfProbeMaxStaleSeconds", 120.f);
        return llclamp((F32)max_stale, 10.f, 600.f);
    }

    ProbeStats* stats_of(const LLReflectionMap* probe)
    {
        auto it = sStats.find(probe);
        if (it == sStats.end())
        {
            return nullptr;
        }
        ProbeStats& s = it->second;
        const F32 now = gFrameTimeSeconds;
        if (now > s.mScoreTime)
        {
            const F32 fade = expf(-(now - s.mScoreTime) / SCORE_TIME_CONSTANT);
            s.mRelit *= fade;
            s.mRefreshes *= fade;
            s.mScoreTime = now;
        }
        return &s;
    }

    // Likely to be refreshed again while what it stored is still young enough to use: refreshed twice within
    // FSPerfProbeMaxStaleSeconds, or relit from storage lately
    bool admitted(const LLReflectionMap* probe)
    {
        const ProbeStats* s = stats_of(probe);
        if (!s)
        {
            return false;
        }
        const bool refreshed_twice = s->mPrevRefresh >= 0.f && s->mLastRefresh - s->mPrevRefresh <= max_age();
        return refreshed_twice || s->mRelit >= 1.f;
    }

    // How much keeping this probe's storage is worth: faces relit and refreshes lately, nearer probes more (the
    // manager refreshes those more often, and they cover what is on screen)
    F32 probe_value(const LLReflectionMap* probe)
    {
        const ProbeStats* s = probe ? stats_of(probe) : nullptr;
        if (!s)
        {
            return 0.f;
        }
        F32 distance = probe->mDistance;
        if (!(distance > 0.f)) // also catches NaN
        {
            distance = 0.f;
        }
        const F32 near_weight = 1.f / (1.f + distance / NEAR_DISTANCE);
        return (s->mRelit + 0.5f * s->mRefreshes) * near_weight;
    }

    bool supported()
    {
        return !sFailed && gGLManager.mGLVersion >= 4.29f && glCopyImageSubData != nullptr && glTexImage3D != nullptr;
    }

    // FNV-1a
    struct Hasher
    {
        U64 mHash = 0xcbf29ce484222325ULL;
        void mix(const void* data, size_t bytes)
        {
            const U8* p = (const U8*)data;
            for (size_t i = 0; i < bytes; ++i)
            {
                mHash = (mHash ^ p[i]) * 0x100000001b3ULL;
            }
        }
        template <typename T> void add(const T& v) { mix(&v, sizeof(T)); }
        // a whole word at a time, for the scene walk (thousands of objects per probe)
        void word(U64 v)
        {
            mHash = (mHash ^ v) * 0x100000001b3ULL;
            mHash ^= mHash >> 29;
        }
        void ptr(const void* p) { word((U64)(uintptr_t)p); }
    };

    U32 bytes_per_texel(GLint fmt)
    {
        switch (fmt)
        {
        case GL_RGBA:
        case GL_RGBA8:
        case GL_RGB10_A2:
        case GL_R11F_G11F_B10F:
        case GL_RGB:
        case GL_RGB8:
        case GL_DEPTH_COMPONENT24:
        case GL_DEPTH_COMPONENT32F:
        case GL_DEPTH24_STENCIL8:
        case GL_DEPTH_COMPONENT:
            return 4;
        default:
            return 8; // 16 bit channels, and anything unexpected counted large
        }
    }

    bool is_depth_format(GLint fmt)
    {
        return fmt == GL_DEPTH_COMPONENT || fmt == GL_DEPTH_COMPONENT16 || fmt == GL_DEPTH_COMPONENT24 ||
               fmt == GL_DEPTH_COMPONENT32 || fmt == GL_DEPTH_COMPONENT32F ||
               fmt == GL_DEPTH24_STENCIL8 || fmt == GL_DEPTH32F_STENCIL8;
    }

    void release_slot(Slot& slot)
    {
        if (!slot.mTex.empty())
        {
            glDeleteTextures((GLsizei)slot.mTex.size(), slot.mTex.data());
            slot.mTex.clear();
        }
        slot.mProbe = nullptr;
        slot.clearFaces();
    }

    // frees every probe's storage, keeping the layout
    void release_slots()
    {
        for (Slot& slot : sSlots)
        {
            release_slot(slot);
        }
        sSlots.clear();
    }

    void release_all()
    {
        release_slots();
        sLayout = Layout();
        sMaxSlots = 0;
    }

    U32 kept_count()
    {
        U32 kept = 0;
        for (const Slot& slot : sSlots)
        {
            kept += (slot.mProbe && slot.mKept) ? 1 : 0;
        }
        return kept;
    }

    // all slots but one may be kept: the other takes the refresh under way
    U32 max_kept()
    {
        return sMaxSlots > 1 ? sMaxSlots - 1 : 0;
    }

    // the kept slot worth least, other than the probe being refreshed
    Slot* weakest_kept(F32& value)
    {
        Slot* weakest = nullptr;
        value = 0.f;
        for (Slot& slot : sSlots)
        {
            if (!slot.mProbe || !slot.mKept || slot.mProbe == sRefreshProbe)
            {
                continue;
            }
            const F32 v = probe_value(slot.mProbe);
            if (!weakest || v < value)
            {
                weakest = &slot;
                value = v;
            }
        }
        return weakest;
    }

    U32 budget_slots()
    {
        static LLCachedControl<U32> budget_mb(gSavedSettings, "FSPerfProbeRelightBudgetMB", 128);
        if (!sLayout.mValid || sLayout.mBytesPerProbe == 0)
        {
            return 0;
        }
        const U64 budget = (U64)llclamp((U32)budget_mb, 64U, 2048U) * 1024 * 1024;
        return (U32)llmin(budget / sLayout.mBytesPerProbe, (U64)256);
    }

    // The G-buffer's attachments and their formats; a different layout drops the storage
    bool check_layout(LLRenderTarget& gbuffer)
    {
        const U32 count = gbuffer.getNumTextures();
        if (count == 0 || !gbuffer.getDepth())
        {
            return false;
        }

        // The formats are read again whenever the G-buffer's textures are new: any change of size or format
        // (HDR or the emissive buffer toggled) reallocates them
        static std::vector<GLuint> names;   // kept: this runs every frame the relight is on (main thread)
        names.resize(count + 1);
        for (U32 i = 0; i <= count; ++i)
        {
            names[i] = i < count ? gbuffer.getTexture(i) : gbuffer.getDepth();
        }
        // The formats the render target allocated, not glGetTexLevelParameteriv: with the render thread on, each
        // query (and the binding query around them) waited for it to replay everything queued, 300 ms and more
        // with the GPU behind. Unsized formats get the sized format the driver picks for them.
        static std::vector<GLint> formats;
        formats.resize(count + 1);
        for (U32 i = 0; i <= count; ++i)
        {
            GLint fmt = (GLint)(i < count ? gbuffer.getFSInternalFormat(i) : gbuffer.getFSDepthFormat());
            if (fmt == GL_RGBA)
            {
                fmt = GL_RGBA8;
            }
            else if (fmt == GL_RGB)
            {
                fmt = GL_RGB8;
            }
            formats[i] = fmt;
        }
        // The colour formats too: an HDR toggle at the same size can hand back the same recycled names in another
        // format, and the copies into the probes' textures then failed unseen (errors are only checked at first)
        if (sLayout.mValid && sLayout.mWidth == gbuffer.getWidth() && sLayout.mHeight == gbuffer.getHeight() &&
            sLayout.mNames == names && sLayout.mFormats == formats)
        {
            return true;
        }

        Layout layout;
        layout.mWidth = gbuffer.getWidth();
        layout.mHeight = gbuffer.getHeight();
        layout.mFormats = formats;
        layout.mNames = names;

        U64 bytes = 0;
        for (GLint fmt : layout.mFormats)
        {
            if (fmt == 0)
            {
                return false;
            }
            bytes += bytes_per_texel(fmt);
        }
        layout.mBytesPerProbe = bytes * layout.mWidth * layout.mHeight * FACES;
        layout.mValid = true;

        const bool same = sLayout.mValid && sLayout.mWidth == layout.mWidth && sLayout.mHeight == layout.mHeight &&
                          sLayout.mFormats == layout.mFormats;
        if (same)
        {
            sLayout.mNames = names; // reallocated as before: what is stored still fits
        }
        else
        {
            if (sLayout.mValid)
            {
                LL_INFOS("FSProbes") << "Probe relight: G-buffer layout changed, stored faces dropped" << LL_ENDL;
            }
            release_all();
            sLayout = layout;
            sMaxSlots = budget_slots();
            LL_INFOS("FSProbes") << "Probe relight: " << layout.mWidth << "x" << layout.mHeight << " G-buffer with "
                                 << count << " colour attachments, " << (layout.mBytesPerProbe / (1024 * 1024))
                                 << " MB per probe, storage for " << sMaxSlots << " probes" << LL_ENDL;
        }
        return true;
    }

    bool allocate_slot_textures(Slot& slot)
    {
        const size_t n = sLayout.mFormats.size();
        slot.mTex.assign(n, 0);
        glGenTextures((GLsizei)n, slot.mTex.data());

        // FS_RELIGHT_SETUP_UNIT is this file's own unit: left unbound after, no binding to query and put back
        // (a query that waited for the render thread)
        glActiveTexture(GL_TEXTURE0 + FS_RELIGHT_SETUP_UNIT);
        clear_glerror();
        for (size_t i = 0; i < n; ++i)
        {
            const GLint fmt = sLayout.mFormats[i];
            GLenum base = GL_RGBA;
            GLenum type = GL_UNSIGNED_BYTE;
            if (fmt == GL_DEPTH24_STENCIL8)
            {
                base = GL_DEPTH_STENCIL;
                type = GL_UNSIGNED_INT_24_8;
            }
            else if (fmt == GL_DEPTH32F_STENCIL8)
            {
                base = GL_DEPTH_STENCIL;
                type = GL_FLOAT_32_UNSIGNED_INT_24_8_REV;
            }
            else if (is_depth_format(fmt))
            {
                base = GL_DEPTH_COMPONENT;
                type = GL_FLOAT;
            }
            glBindTexture(GL_TEXTURE_2D_ARRAY, slot.mTex[i]);
            glTexImage3D(GL_TEXTURE_2D_ARRAY, 0, fmt, (GLsizei)sLayout.mWidth, (GLsizei)sLayout.mHeight, (GLsizei)FACES, 0,
                         base, type, nullptr);
            glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAX_LEVEL, 0);
        }
        glBindTexture(GL_TEXTURE_2D_ARRAY, 0);
        glActiveTexture(GL_TEXTURE0 + gGL.getCurrentTexUnitIndex());

        if (glGetError() != GL_NO_ERROR)
        {
            LL_WARNS("FSProbes") << "Probe relight: storage allocation failed, probe faces are rendered in full" << LL_ENDL;
            release_slot(slot);
            sFailed = true;
            return false;
        }
        sCheckErrors = true;
        return true;
    }

    // Copies one face between the storage and the G-buffer. GL errors are checked on the first copies into
    // new storage only (a format the copy can't take shows up there).
    bool copy_face(Slot& slot, U32 face, LLRenderTarget& gbuffer, bool to_storage)
    {
        const size_t n = sLayout.mFormats.size();
        if (slot.mTex.size() != n)
        {
            return false;
        }
        const bool check = sCheckErrors;
        if (check)
        {
            clear_glerror();
        }
        const U32 colour_count = (U32)n - 1;
        for (U32 i = 0; i < n; ++i)
        {
            const GLuint gb = i < colour_count ? gbuffer.getTexture(i) : gbuffer.getDepth();
            if (to_storage)
            {
                glCopyImageSubData(gb, GL_TEXTURE_2D, 0, 0, 0, 0,
                                   slot.mTex[i], GL_TEXTURE_2D_ARRAY, 0, 0, 0, (GLint)face,
                                   (GLsizei)sLayout.mWidth, (GLsizei)sLayout.mHeight, 1);
            }
            else
            {
                glCopyImageSubData(slot.mTex[i], GL_TEXTURE_2D_ARRAY, 0, 0, 0, (GLint)face,
                                   gb, GL_TEXTURE_2D, 0, 0, 0, 0,
                                   (GLsizei)sLayout.mWidth, (GLsizei)sLayout.mHeight, 1);
            }
        }
        if (check)
        {
            sCheckErrors = false;
            if (glGetError() != GL_NO_ERROR)
            {
                LL_WARNS("FSProbes") << "Probe relight: G-buffer copy failed, probe faces are rendered in full from now on" << LL_ENDL;
                sFailed = true;
                release_all();
                return false;
            }
        }
        return true;
    }

    Slot* find_slot(const LLReflectionMap* probe)
    {
        for (Slot& slot : sSlots)
        {
            if (slot.mProbe == probe)
            {
                return &slot;
            }
        }
        return nullptr;
    }

    // The slot to keep a probe's faces in: its own, a free one, a new one within the budget, or the slot of a
    // probe that isn't kept, used longest ago. Kept probes give theirs up only to a probe that is admitted and
    // clearly worth more (normally one slot stays unkept, so this happens only after the budget shrank).
    Slot* take_slot(const LLReflectionMap* probe)
    {
        if (Slot* own = find_slot(probe))
        {
            return own;
        }
        Slot* pick = nullptr;
        for (Slot& slot : sSlots)
        {
            if (!slot.mProbe && (!pick || (pick->mTex.empty() && !slot.mTex.empty())))
            {
                pick = &slot; // free, with textures if any is
            }
        }
        if (!pick && sSlots.size() < sMaxSlots)
        {
            sSlots.emplace_back();
            pick = &sSlots.back();
        }
        if (!pick)
        {
            for (Slot& slot : sSlots)
            {
                // never a probe in the middle of its own refresh
                if (slot.mKept || slot.mProbe == sRefreshProbe)
                {
                    continue;
                }
                if (!pick || slot.mLastUse < pick->mLastUse)
                {
                    pick = &slot;
                }
            }
        }
        if (!pick && admitted(probe))
        {
            F32 weakest_value = 0.f;
            Slot* weakest = weakest_kept(weakest_value);
            if (weakest && probe_value(probe) > weakest_value * KEEP_MARGIN)
            {
                pick = weakest;
            }
        }
        if (!pick)
        {
            ++sNotAdmitted;
            return nullptr;
        }
        if (pick->mProbe && pick->hasFaces())
        {
            ++sEvicted;
        }
        if (pick->mTex.empty() && !allocate_slot_textures(*pick))
        {
            return nullptr;
        }
        pick->mProbe = probe;
        pick->mKept = false;
        pick->clearFaces();
        return pick;
    }

    // At the end of a probe's refresh: keep its storage if it is likely to be used again before it ages out
    void consider_keeping(const LLReflectionMap* probe)
    {
        Slot* slot = find_slot(probe);
        if (!slot || slot->mKept || !slot->hasFaces() || !admitted(probe))
        {
            return;
        }
        if (kept_count() < max_kept())
        {
            slot->mKept = true;
            ++sKeptNew;
            return;
        }
        F32 weakest_value = 0.f;
        Slot* weakest = weakest_kept(weakest_value);
        if (weakest && weakest != slot && probe_value(probe) > weakest_value * KEEP_MARGIN)
        {
            // the other probe's faces stay usable until its slot is taken
            weakest->mKept = false;
            slot->mKept = true;
            ++sKeptNew;
        }
    }

    // The camera of this face: origin, direction, planes, field of view and the render types in effect
    U64 camera_key()
    {
        const LLViewerCamera* camera = LLViewerCamera::getInstance();
        Hasher h;
        h.mix(camera->getOrigin().mV, sizeof(F32) * 3);
        h.mix(camera->getAtAxis().mV, sizeof(F32) * 3);
        h.mix(camera->getUpAxis().mV, sizeof(F32) * 3);
        const F32 values[] = { camera->getNear(), camera->getFar(), camera->getView(), camera->getAspect() };
        h.mix(values, sizeof(values));
        for (U32 i = 0; i < LLPipeline::NUM_RENDER_TYPES; ++i)
        {
            const bool on = gPipeline.hasRenderType(i);
            h.add(on);
        }
        return h.mHash;
    }

    // A transform, quantized (1 cm, 1/1024 of the axes) so that only real movement changes it
    void add_matrix(Hasher& hash, const LLMatrix4& m)
    {
        for (U32 row = 0; row < 3; ++row)
        {
            for (U32 col = 0; col < 3; ++col)
            {
                hash.word((U64)(S64)ll_round(m.mMatrix[row][col] * 1024.f));
            }
        }
        for (U32 col = 0; col < 3; ++col)
        {
            hash.word((U64)(S64)ll_round(m.mMatrix[3][col] * 100.f));
        }
    }

    // The scene near the probe: every object within reach that is big enough to show in the probe (identity,
    // transform, the simulator's update CRC), every moving linkset in reach with its members, terrain patches by
    // when they last rebuilt, and whether anything in reach waits for a rebuild. Group rebuild times of prims,
    // trees and grass are deliberately not used: groups rebuild for the main camera's sake (LOD, texture
    // animation size thresholds, batching) without changing what a probe sees. Prunes on each group's extents
    // (this node and all its children).
    class SceneWalk : public OctreeTraveler
    {
    public:
        SceneWalk(Hasher& hash, const LLVector4a& center, F32 reach, U32 type)
            : mHash(hash), mCenter(center), mReach(reach), mReach2(reach * reach), mType(type)
        {
        }

        void traverse(const OctreeNode* node) override
        {
            if (!node || node->getListenerCount() == 0)
            {
                return;
            }
            LLSpatialGroup* group = (LLSpatialGroup*)node->getListener(0);
            if (!group || group->isDead())
            {
                return;
            }
            if (!inReach(group->getExtents()))
            {
                return;
            }
            if (!group->isEmpty() && inReach(group->getObjectExtents()))
            {
                const bool geom_dirty = group->hasState(LLSpatialGroup::GEOM_DIRTY);
                if (mType == LLViewerRegion::PARTITION_TERRAIN)
                {
                    // terrain patches have no CRC: a rebuild (an edit, or the patch's detail following the camera)
                    // counts as a change
                    mHash.ptr(group);
                    mHash.add(group->mLastUpdateTime);
                    mDirty = mDirty || geom_dirty;
                }
                else
                {
                    // the bridge partition's own groups hold no geometry
                    if (mType != LLViewerRegion::PARTITION_BRIDGE)
                    {
                        mDirty = mDirty || geom_dirty;
                    }
                    visitDrawables(group);
                }
            }
            OctreeTraveler::traverse(node);
        }

        void visit(const OctreeNode*) override {}

        // the nearest point of the box to the probe is within reach
        bool inReach(const LLVector4a* ext) const
        {
            LLVector4a nearest;
            nearest.setMax(ext[0], mCenter);
            nearest.setMin(nearest, ext[1]);
            LLVector4a d;
            d.setSub(nearest, mCenter);
            return d.dot3(d).getF32() <= mReach2;
        }

        // in reach, and not smaller than about a probe texel as seen from the probe
        bool significant(const LLVector4a* ext) const
        {
            if (!ext)
            {
                return true;
            }
            LLVector4a center;
            center.setAdd(ext[0], ext[1]);
            center.mul(0.5f);
            LLVector4a size;
            size.setSub(ext[1], ext[0]);
            const F32 radius = size.getLength3().getF32() * 0.5f;
            LLVector4a d;
            d.setSub(center, mCenter);
            const F32 distance = d.getLength3().getF32() - radius;
            if (distance > mReach)
            {
                return false;
            }
            return distance <= 0.f || radius >= distance * MIN_ANGLE;
        }

        void addDrawable(const LLDrawable* drawable)
        {
            mHash.ptr(drawable);
            add_matrix(mHash, drawable->getWorldMatrix());
            const LLViewerObject* vobj = drawable->getVObj();
            mHash.word(vobj ? (U64)vobj->getCRC() : 0);
        }

        void visitDrawables(LLSpatialGroup* group)
        {
            for (LLSpatialGroup::element_iter i = group->getDataBegin(); i != group->getDataEnd(); ++i)
            {
                LLDrawable* drawable = (LLDrawable*)(*i)->getDrawable();
                if (!drawable || drawable->isDead())
                {
                    continue;
                }
                if (drawable->isSpatialBridge())
                {
                    visitBridge(drawable);
                }
                else if (significant(drawable->getSpatialExtents()))
                {
                    addDrawable(drawable);
                }
            }
        }

        // every group of a bridge, unpruned (its extents are in the bridge's frame)
        class BridgeWalk : public OctreeTraveler
        {
        public:
            BridgeWalk(SceneWalk& owner) : mOwner(owner) {}
            void traverse(const OctreeNode* node) override
            {
                if (!node || node->getListenerCount() == 0)
                {
                    return;
                }
                LLSpatialGroup* group = (LLSpatialGroup*)node->getListener(0);
                if (!group || group->isDead())
                {
                    return;
                }
                if (!group->isEmpty())
                {
                    mOwner.mDirty = mOwner.mDirty || group->hasState(LLSpatialGroup::GEOM_DIRTY);
                    for (LLSpatialGroup::element_iter i = group->getDataBegin(); i != group->getDataEnd(); ++i)
                    {
                        const LLDrawable* drawable = (const LLDrawable*)(*i)->getDrawable();
                        if (drawable && !drawable->isDead() && !drawable->isSpatialBridge())
                        {
                            mOwner.addDrawable(drawable);
                        }
                    }
                }
                OctreeTraveler::traverse(node);
            }
            void visit(const OctreeNode*) override {}
            SceneWalk& mOwner;
        };

        // A linkset that can move (a spatial bridge) carries its own octree, in its own frame: its transform,
        // and every member
        void visitBridge(LLDrawable* drawable)
        {
            LLSpatialBridge* bridge = (LLSpatialBridge*)drawable;
            // avatars, attachments, animesh and HUDs are left out of probe captures (relight requires that)
            if (bridge->mPartitionType != LLViewerRegion::PARTITION_BRIDGE &&
                bridge->mPartitionType != LLViewerRegion::PARTITION_VOLUME)
            {
                return;
            }
            const LLViewerObject* vobj = drawable->getVObj();
            if (vobj && vobj->isAttachment())
            {
                return;
            }
            if (!significant(drawable->getSpatialExtents()))
            {
                return;
            }
            mHash.ptr(drawable);
            add_matrix(mHash, drawable->getWorldMatrix());
            if (bridge->mOctree)
            {
                BridgeWalk walk(*this);
                walk.traverse(bridge->mOctree);
            }
        }

        Hasher& mHash;
        LLVector4a mCenter;
        F32 mReach;
        F32 mReach2;
        U32 mType;
        bool mDirty = false;
    };

    // How far from the probe a change counts (FSPerfProbeRelightReach, at least twice the probe's radius, at
    // most the capture's far plane)
    F32 scene_reach(const LLReflectionMap* probe)
    {
        static LLCachedControl<F32> reach_setting(gSavedSettings, "FSPerfProbeRelightReach", 64.f);
        const F32 far_plane = llclamp(LLViewerCamera::getInstance()->getFar(), 1.f, 1024.f);
        const F32 reach = llmax(llclamp((F32)reach_setting, 8.f, 1024.f), probe->mRadius * 2.f);
        return llmin(reach, far_plane);
    }

    // The scene near the probe, as a hash; stable is false while a group in reach waits for a rebuild. The same
    // for every face of the probe, so worked out once a frame per probe.
    U64 scene_key(const LLReflectionMap* probe, bool& stable)
    {
        const U32 frame = LLFrameTimer::getFrameCount();
        if (probe == sKeyProbe && frame == sKeyFrame)
        {
            stable = sKeyStable;
            return sKeyCached;
        }

        LL_PROFILE_ZONE_SCOPED_CATEGORY_DISPLAY;
        const LLVector4a center = probe->mOrigin;
        const F32 reach = scene_reach(probe);
        sReachUsed = reach;

        static const U32 partitions[] =
        {
            LLViewerRegion::PARTITION_TERRAIN,
            LLViewerRegion::PARTITION_TREE,
            LLViewerRegion::PARTITION_GRASS,
            LLViewerRegion::PARTITION_VOLUME,
            LLViewerRegion::PARTITION_BRIDGE,
        };

        Hasher h;
        h.add(reach);
        stable = true;
        const F32 cx = center.getF32ptr()[0];
        const F32 cy = center.getF32ptr()[1];
        for (LLViewerRegion* region : LLWorld::getInstance()->getRegionList())
        {
            if (!region)
            {
                continue;
            }
            // only the regions that reach into the sphere
            const LLVector3 origin = region->getOriginAgent();
            const F32 width = region->getWidth();
            const F32 dx = llmax(origin.mV[VX] - cx, 0.f, cx - (origin.mV[VX] + width));
            const F32 dy = llmax(origin.mV[VY] - cy, 0.f, cy - (origin.mV[VY] + width));
            if (dx * dx + dy * dy > reach * reach)
            {
                continue;
            }
            h.ptr(region);
            for (U32 type : partitions)
            {
                LLSpatialPartition* part = region->getSpatialPartition(type);
                h.word(type);
                if (!part || !part->mOctree)
                {
                    continue;
                }
                SceneWalk walk(h, center, reach, type);
                walk.traverse(part->mOctree);
                stable = stable && !walk.mDirty;
            }
        }

        sKeyProbe = probe;
        sKeyFrame = frame;
        sKeyCached = h.mHash;
        sKeyStable = stable;
        return h.mHash;
    }

    bool program_ready()
    {
        if (sProgramTried)
        {
            return sSkyResetProgram.isComplete();
        }
        sProgramTried = true;

        sSkyResetProgram.mName = "FS Probe Relight Sky Reset";
        sSkyResetProgram.mShaderFiles.clear();
        sSkyResetProgram.mShaderFiles.push_back(std::make_pair("deferred/postDeferredNoTCV.glsl", GL_VERTEX_SHADER));
        sSkyResetProgram.mShaderFiles.push_back(std::make_pair("deferred/fsProbeRelightF.glsl", GL_FRAGMENT_SHADER));
        sSkyResetProgram.mShaderLevel = LLViewerShaderMgr::instance()->getShaderLevel(LLViewerShaderMgr::SHADER_DEFERRED);
        if (!sSkyResetProgram.createShader())
        {
            LL_WARNS("ShaderLoading") << "Probe relight program failed to build, probe faces are rendered in full" << LL_ENDL;
            sSkyResetProgram.unload();
            return false;
        }
        return true;
    }

    // With the stored face copied into the bound G-buffer: every pixel that isn't opaque geometry goes back to
    // what the G-buffer clear just left there (fsProbeRelightF.glsl), so the sky pool draws as in a full render
    bool reset_sky(Slot& slot, U32 face)
    {
        if (slot.mTex.size() <= NORMAL_ATTACHMENT + 1 || !program_ready() || gPipeline.mScreenTriangleVB.isNull())
        {
            return false;
        }

        GLfloat clear_color[4] = { 1.f, 0.f, 1.f, 1.f };
        GLfloat clear_depth = 1.f;
        glGetFloatv(GL_COLOR_CLEAR_VALUE, clear_color);
        // Not glGetFloatv(GL_DEPTH_CLEAR_VALUE): the stream doesn't track it, so the read waited for the render
        // thread to replay everything queued, once per face restored. FSReverseZ is the only code that sets it.
        clear_depth = FSReverseZ::active() ? 0.f : 1.f;

        sSkyResetProgram.bind();
        static LLStaticHashedString sNorm("fs_relight_norm");
        static LLStaticHashedString sLayer("fs_relight_layer");
        static LLStaticHashedString sClearColor("fs_relight_clear_color");
        static LLStaticHashedString sClearDepth("fs_relight_clear_depth");
        sSkyResetProgram.uniform1i(sNorm, (GLint)FS_RELIGHT_SETUP_UNIT);
        sSkyResetProgram.uniform1i(sLayer, (GLint)face);
        sSkyResetProgram.uniform4fv(sClearColor, 1, clear_color);
        sSkyResetProgram.uniform1f(sClearDepth, clear_depth);

        glActiveTexture(GL_TEXTURE0 + FS_RELIGHT_SETUP_UNIT); // this file's own unit: no binding to query and put back
        glBindTexture(GL_TEXTURE_2D_ARRAY, slot.mTex[NORMAL_ATTACHMENT]);
        glActiveTexture(GL_TEXTURE0 + gGL.getCurrentTexUnitIndex());

        {
            LLGLDepthTest depth(GL_TRUE, GL_TRUE, GL_ALWAYS);
            LLGLDisable blend(GL_BLEND);
            LLGLDisable cull(GL_CULL_FACE);
            gGL.setColorMask(true, true);
            fsDrawScreenTriangle(gPipeline.mScreenTriangleVB);
        }

        glActiveTexture(GL_TEXTURE0 + FS_RELIGHT_SETUP_UNIT);
        glBindTexture(GL_TEXTURE_2D_ARRAY, 0);
        glActiveTexture(GL_TEXTURE0 + gGL.getCurrentTexUnitIndex());

        sSkyResetProgram.unbind();
        return true;
    }

    bool textures_pending()
    {
        LLTextureFetch* fetch = LLAppViewer::getTextureFetch();
        return fetch && fetch->getNumRequests() > 0;
    }

    // May this face be captured into, or relit from, storage at all?
    bool face_usable(LLRenderTarget& gbuffer)
    {
        if (!sEligible || !sProbe || !setting_on() || !supported() || gUseWireframe ||
            gPipeline.mRT != &gPipeline.mAuxillaryRT || &gbuffer != &gPipeline.mAuxillaryRT.deferredScreen)
        {
            return false;
        }
        static LLCachedControl<bool> probe_avatars(gSavedSettings, "FSRenderProbeAvatars", false);
        if (probe_avatars || sProbe->getIsDynamic() || sFace >= FACES)
        {
            return false;
        }
        // the sky reset tells opaque geometry by the G-buffer flags that the class 3 deferred shaders write
        if (LLViewerShaderMgr::instance()->getShaderLevel(LLViewerShaderMgr::SHADER_DEFERRED) < 3)
        {
            return false;
        }
        return check_layout(gbuffer);
    }
}


//static
void FSProbeRelight::beginFace(LLReflectionMap* probe, U32 face, bool eligible)
{
    sProbe = probe;
    sFace = face;
    sEligible = eligible;
    sSceneKeyReady = false;

    // A refresh starts with irradiance face 0, or with radiance face 0 when the irradiance was kept
    // (FSPerfProbeReuseIrradiance): counted for the storage admission and value
    if (eligible && probe && face == 0 && setting_on())
    {
        const bool radiance = gPipeline.mReflectionMapManager.isRadiancePass();
        if (!radiance || sRefreshProbe != probe)
        {
            sStats.try_emplace(probe);
            ProbeStats* s = stats_of(probe);
            s->mPrevRefresh = s->mLastRefresh;
            s->mLastRefresh = gFrameTimeSeconds;
            s->mRefreshes += 1.f;
            sRefreshProbe = probe;
        }
    }
}

//static
void FSProbeRelight::endFace()
{
    // the last radiance face: the refresh is complete, keep the probe's storage if it is worth it
    if (sEligible && sProbe && sProbe == sRefreshProbe && sFace == FACES - 1 &&
        gPipeline.mReflectionMapManager.isRadiancePass())
    {
        consider_keeping(sProbe);
        sRefreshProbe = nullptr;
    }
    sProbe = nullptr;
    sEligible = false;
    sSceneKeyReady = false;
}

//static
bool FSProbeRelight::restoreGBuffer(LLRenderTarget& gbuffer)
{
    sSceneKeyReady = false;
    if (!face_usable(gbuffer))
    {
        return false;
    }
    if (paused())
    {
        ++sMissPaused;
        ++sFull;
        return false;
    }
    LL_PROFILE_ZONE_SCOPED_CATEGORY_DISPLAY;

    sCameraKey = camera_key();
    sSceneKey = scene_key(sProbe, sSceneStable);
    sSceneKeyReady = true;

    Slot* slot = find_slot(sProbe);
    const Face* stored = slot ? &slot->mFaces[sFace] : nullptr;
    if (!stored || !stored->mValid)
    {
        // nothing stored for this face yet (a probe's first capture, or storage just started again after a pause):
        // not a miss the hit rate counts, or every window after a pause failed by construction and the pause doubled
        ++sMissNone;
        ++sFull;
        return false;
    }
    ++sWindowFaces;
    if (stored->mCameraKey != sCameraKey)
    {
        ++sMissCamera;
        ++sFull;
        return false;
    }
    if (!sSceneStable)
    {
        ++sMissUnstable;
        ++sFull;
        return false;
    }
    if (stored->mSceneKey != sSceneKey)
    {
        ++sMissScene;
        ++sFull;
        return false;
    }
    F32 age_limit = max_age();
    if (stored->mTexturesPending || textures_pending())
    {
        age_limit = llmin(age_limit, TEXTURE_SETTLE_STALE);
    }
    const F32 age = gFrameTimeSeconds - stored->mTime;
    if (age < 0.f || age >= age_limit)
    {
        ++sMissAge;
        ++sFull;
        return false;
    }

    {
        LL_PROFILE_GPU_ZONE("probe relight restore");
        if (!copy_face(*slot, sFace, gbuffer, false))
        {
            gbuffer.clear(); // a partial copy may have landed
            ++sFull;
            return false;
        }
        if (!reset_sky(*slot, sFace))
        {
            // back to the cleared G-buffer the full render expects
            gbuffer.clear();
            ++sFull;
            return false;
        }
    }
    slot->mLastUse = gFrameTimeSeconds;
    if (ProbeStats* s = stats_of(sProbe))
    {
        s->mRelit += 1.f;
    }
    ++sRelit;
    ++sWindowRelit;
    if (gPipeline.mReflectionMapManager.isRadiancePass())
    {
        ++sRelitRadiance;
    }
    return true;
}

//static
void FSProbeRelight::storeGBuffer(LLRenderTarget& gbuffer)
{
    if (!sSceneKeyReady || !sSceneStable || paused() || !face_usable(gbuffer))
    {
        return;
    }
    LL_PROFILE_ZONE_SCOPED_CATEGORY_DISPLAY;
    LL_PROFILE_GPU_ZONE("probe relight store");

    Slot* slot = take_slot(sProbe);
    if (!slot)
    {
        return;
    }
    Face& face = slot->mFaces[sFace];
    face.mValid = false;
    if (!copy_face(*slot, sFace, gbuffer, true))
    {
        return;
    }
    face.mValid = true;
    face.mTime = gFrameTimeSeconds;
    face.mTexturesPending = textures_pending();
    face.mCameraKey = sCameraKey;
    face.mSceneKey = sSceneKey;
    slot->mLastUse = gFrameTimeSeconds;
    ++sStored;
}

//static
void FSProbeRelight::frameUpdate()
{
    if (!setting_on() || sFailed)
    {
        if (!sSlots.empty() || sLayout.mValid)
        {
            release_all();
        }
        sStats.clear();
        sRefreshProbe = nullptr;
        sKeyProbe = nullptr;
        sPausedUntil = -1.f;
        sPauseLength = PAUSE_MIN;
        return;
    }

    // the budget may have changed
    if (sLayout.mValid)
    {
        sMaxSlots = budget_slots();
        while (sSlots.size() > sMaxSlots)
        {
            // drop a free slot, else the unkept one used longest ago, else the kept one worth least; never the
            // probe being refreshed unless nothing else is left
            size_t drop = sSlots.size();
            for (size_t i = 0; i < sSlots.size() && drop == sSlots.size(); ++i)
            {
                if (!sSlots[i].mProbe)
                {
                    drop = i;
                }
            }
            if (drop == sSlots.size())
            {
                for (size_t i = 0; i < sSlots.size(); ++i)
                {
                    const Slot& slot = sSlots[i];
                    if (slot.mKept || slot.mProbe == sRefreshProbe)
                    {
                        continue;
                    }
                    if (drop == sSlots.size() || slot.mLastUse < sSlots[drop].mLastUse)
                    {
                        drop = i;
                    }
                }
            }
            if (drop == sSlots.size())
            {
                F32 lowest = 0.f;
                for (size_t i = 0; i < sSlots.size(); ++i)
                {
                    if (sSlots[i].mProbe == sRefreshProbe)
                    {
                        continue;
                    }
                    const F32 v = probe_value(sSlots[i].mProbe);
                    if (drop == sSlots.size() || v < lowest)
                    {
                        drop = i;
                        lowest = v;
                    }
                }
            }
            if (drop == sSlots.size())
            {
                drop = 0;
            }
            release_slot(sSlots[drop]);
            sSlots.erase(sSlots.begin() + drop);
        }
        // one slot stays for refreshes
        while (kept_count() > max_kept())
        {
            F32 value = 0.f;
            Slot* weakest = weakest_kept(value);
            if (!weakest)
            {
                break;
            }
            weakest->mKept = false;
        }
    }

    // FSPerfProbeRelightMinHitRate: storage that hardly ever gets used is freed, and storing pauses for a while
    // While paused, and when the clock went back, the window starts over, so the first window after a pause measures
    // storage in use, not the pause
    if (sWindowStart < 0.f || gFrameTimeSeconds < sWindowStart || paused())
    {
        sWindowStart = gFrameTimeSeconds;
        sWindowFaces = sWindowRelit = 0;
    }
    else if (gFrameTimeSeconds - sWindowStart >= HIT_RATE_WINDOW)
    {
        static LLCachedControl<F32> min_hit_rate(gSavedSettings, "FSPerfProbeRelightMinHitRate", 0.1f);
        const F32 rate = sWindowFaces > 0 ? (F32)sWindowRelit / (F32)sWindowFaces : 0.f;
        if (min_hit_rate > 0.f && sWindowFaces >= HIT_RATE_MIN_FACES && !paused())
        {
            if (rate < (F32)min_hit_rate)
            {
                const U32 mb = (U32)((sSlots.size() * sLayout.mBytesPerProbe) / (1024 * 1024));
                release_slots();
                sPausedUntil = gFrameTimeSeconds + sPauseLength;
                LL_INFOS("FSProbes") << "Probe relight: " << sWindowRelit << " of " << sWindowFaces << " faces relit in the last "
                                     << (S32)HIT_RATE_WINDOW << " s (" << (S32)(rate * 100.f) << "%, below "
                                     << (S32)(min_hit_rate * 100.f) << "%), storage freed (" << mb << " MB), storing paused for "
                                     << (S32)sPauseLength << " s" << LL_ENDL;
                sPauseLength = llmin(sPauseLength * 2.f, PAUSE_MAX);
            }
            else
            {
                sPauseLength = PAUSE_MIN;
            }
        }
        sWindowStart = gFrameTimeSeconds;
        sWindowFaces = sWindowRelit = 0;
    }

    static LLFrameTimer timer;
    if (timer.getElapsedTimeF32() < LOG_INTERVAL)
    {
        return;
    }
    timer.reset();

    // a kept probe that hasn't been refreshed or relit for a long time goes back to the shared slots
    const F32 now = gFrameTimeSeconds;
    for (Slot& slot : sSlots)
    {
        if (!slot.mProbe || !slot.mKept || slot.mProbe == sRefreshProbe)
        {
            continue;
        }
        const ProbeStats* s = stats_of(slot.mProbe);
        if (!s || (now - s->mLastRefresh > 2.f * max_age() && s->mRelit < 1.f))
        {
            slot.mKept = false;
        }
    }

    if (sRelit == 0 && sFull == 0)
    {
        return;
    }
    U32 used = 0;
    for (const Slot& slot : sSlots)
    {
        used += slot.mProbe ? 1 : 0;
    }
    LL_INFOS("FSProbes") << "Probe relight, last " << (S32)LOG_INTERVAL << " s: " << sRelit << " faces relit from stored G-buffers ("
                         << sRelitRadiance << " in radiance passes), " << sFull << " rendered in full (" << sMissNone
                         << " not stored, " << sMissCamera << " probe moved, " << sMissScene << " scene changed near the probe, "
                         << sMissUnstable << " scene rebuilding, " << sMissAge << " too old, " << sMissPaused
                         << " storage paused), " << sStored << " stored, " << sNotAdmitted << " not admitted, " << sEvicted
                         << " probes evicted, " << sKeptNew << " newly kept; storage " << used << " of " << sMaxSlots
                         << " probes (" << kept_count() << " kept), " << (U32)((sSlots.size() * sLayout.mBytesPerProbe) / (1024 * 1024))
                         << " MB; reach " << (S32)sReachUsed << " m" << LL_ENDL;
    sRelit = sRelitRadiance = sFull = sMissNone = sMissCamera = sMissScene = sMissUnstable = sMissAge = sMissPaused = 0;
    sStored = sNotAdmitted = sEvicted = sKeptNew = 0;
}

//static
void FSProbeRelight::forget(const LLReflectionMap* probe)
{
    if (sProbe == probe)
    {
        sProbe = nullptr;
        sEligible = false;
    }
    if (sRefreshProbe == probe)
    {
        sRefreshProbe = nullptr;
    }
    if (sKeyProbe == probe)
    {
        sKeyProbe = nullptr;
    }
    sStats.erase(probe);
    for (Slot& slot : sSlots)
    {
        if (slot.mProbe == probe)
        {
            // keep the textures for the next probe
            slot.mProbe = nullptr;
            slot.mKept = false;
            slot.clearFaces();
            slot.mLastUse = 0.f;
        }
    }
}

//static
void FSProbeRelight::loadShaders()
{
    sSkyResetProgram.unload();
    sProgramTried = false;
}

//static
void FSProbeRelight::release()
{
    loadShaders();
    release_all();
    sProbe = nullptr;
    sEligible = false;
    sSceneKeyReady = false;
    sRefreshProbe = nullptr;
    sKeyProbe = nullptr;
    sStats.clear();
}
