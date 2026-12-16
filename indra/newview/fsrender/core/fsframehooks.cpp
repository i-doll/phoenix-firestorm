/**
 * @file fsframehooks.cpp
 * @brief Named points in the main view's frame where render passes can be added (see fsframehooks.h).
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

#include "fsrender/core/fsframehooks.h"

#include "llprofiler.h"

#include <algorithm>
#include <cstring>
#include <vector>

namespace
{
    struct Hook
    {
        S32 mOrder;
        const char* mName;
        LLTrace::BlockTimerStatHandle* mTimer;
        FSFrameHooks::run_t mRun;
        bool (*mActive)();
        std::vector<FSPassUse> mUses;
    };

    // Function-local: registrations are file-scope statics of other files, constructed in any order
    std::vector<Hook>* hooks()
    {
        static std::vector<Hook> table[(size_t)FSFramePoint::COUNT];
        return table;
    }

    const char* POINT_NAMES[] = {
        "BeforeShadows", "AfterShadows", "AfterGBuffer", "BeforeLighting", "BeforeForward",
        "PostHDRScene", "PostAfterAntiAlias", "PostAfterFinishing", "AfterPresent"
    };
    static_assert(sizeof(POINT_NAMES) / sizeof(POINT_NAMES[0]) == (size_t)FSFramePoint::COUNT, "a name per point");
}

void FSFrameHookContext::swap()
{
    if (mSource && mTarget)
    {
        std::swap(*mSource, *mTarget);
    }
}

namespace FSFrameHooks
{
    Registration::Registration(FSFramePoint point, S32 order, const char* name, LLTrace::BlockTimerStatHandle& timer, run_t run,
                               bool (*active)(), std::initializer_list<FSPassUse> uses)
    {
        std::vector<Hook>& list = hooks()[(size_t)point];
        Hook hook{ order, name, &timer, std::move(run), active, std::vector<FSPassUse>(uses) };
        // stable: passes registered at the same order keep their registration order
        auto it = std::upper_bound(list.begin(), list.end(), order, [](S32 o, const Hook& h) { return o < h.mOrder; });
        list.insert(it, std::move(hook));
    }

    void run(FSFramePoint point, LLPipeline& pipe, bool main_view, LLRenderTarget** source, LLRenderTarget** target)
    {
        static bool logged = false;
        if (!logged)
        {
            logged = true;
            LL_INFOS("FSRender") << "Frame points and the passes registered at them: " << describe() << LL_ENDL;
            checkOrder();
        }
        std::vector<Hook>& list = hooks()[(size_t)point];
        if (list.empty() || !main_view)
        {
            return;
        }
        FSFrameHookContext ctx{ pipe, point, source, target };
        for (Hook& hook : list)
        {
            if (hook.mActive && !hook.mActive())
            {
                continue;
            }
            LL_RECORD_BLOCK_TIME(*hook.mTimer);
            LLFSGPUZone::Scope gpu_zone(hook.mName);
            hook.mRun(ctx);
        }
    }

    const char* pointName(FSFramePoint point)
    {
        return point < FSFramePoint::COUNT ? POINT_NAMES[(size_t)point] : "?";
    }

    std::vector<PassInfo> passes()
    {
        std::vector<PassInfo> out;
        for (size_t p = 0; p < (size_t)FSFramePoint::COUNT; ++p)
        {
            for (const Hook& hook : hooks()[p])
            {
                out.push_back(PassInfo{ (FSFramePoint)p, hook.mOrder, hook.mName, &hook.mUses });
            }
        }
        return out;
    }

    // A pass that reads a resource some pass writes, with no writer before it in the frame, sees last frame's
    // contents: right for a history, an ordering mistake otherwise. A pass's own read and write is its history
    // (a ping-pong pair); a resource nobody registered writes is made outside the hooks (depth, the scene).
    void checkOrder()
    {
        const std::vector<PassInfo> all = passes();
        for (size_t i = 0; i < all.size(); ++i)
        {
            for (const FSPassUse& use : *all[i].mUses)
            {
                if (!use.mRead)
                {
                    continue;
                }
                bool written_before = false;
                bool written_after = false;
                bool written_here = false;
                for (size_t j = 0; j < all.size(); ++j)
                {
                    for (const FSPassUse& other : *all[j].mUses)
                    {
                        if (other.mWrite && strcmp(other.mResource, use.mResource) == 0)
                        {
                            (j < i ? written_before : j > i ? written_after : written_here) = true;
                        }
                    }
                }
                if (!written_before && written_after && !written_here)
                {
                    LL_WARNS("FSRender") << all[i].mName << " reads " << use.mResource
                                         << " before any pass writes it this frame (it sees last frame's)" << LL_ENDL;
                }
            }
        }
    }

    std::string describe()
    {
        std::string out;
        for (size_t p = 0; p < (size_t)FSFramePoint::COUNT; ++p)
        {
            if (!out.empty())
            {
                out += "; ";
            }
            out += POINT_NAMES[p];
            const std::vector<Hook>& list = hooks()[p];
            if (!list.empty())
            {
                out += ":";
                for (const Hook& hook : list)
                {
                    out += " ";
                    out += hook.mName;
                    if (!hook.mUses.empty())
                    {
                        // reads before the arrow, writes after: (depth > motion)
                        std::string in, outs;
                        for (const FSPassUse& use : hook.mUses)
                        {
                            if (use.mRead)
                            {
                                in += in.empty() ? "" : " ";
                                in += use.mResource;
                            }
                            if (use.mWrite)
                            {
                                outs += outs.empty() ? "" : " ";
                                outs += use.mResource;
                            }
                        }
                        out += " (" + in + " > " + outs + ")";
                    }
                }
            }
        }
        return out;
    }
}
