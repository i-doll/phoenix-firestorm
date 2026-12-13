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

#include "fsrender/core/fsframedata.h" // <ID:Weather/>
#include "llprofiler.h"

#include <algorithm>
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
        bool mSnapshots; // <ID:Weather/>
    };

    // Function-local: registrations are file-scope statics of other files, constructed in any order
    std::vector<Hook>* hooks()
    {
        static std::vector<Hook> table[(size_t)FSFramePoint::COUNT];
        return table;
    }

    const char* POINT_NAMES[] = {
        "BeforeShadows", "AfterShadows", "AfterGBuffer", "BeforeLighting", "BeforeForward",
        "AfterWater", // <ID:Weather/>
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
                               bool (*active)(), bool snapshots) // <ID:Weather/>
    {
        std::vector<Hook>& list = hooks()[(size_t)point];
        Hook hook{ order, name, &timer, std::move(run), active, snapshots }; // <ID:Weather/>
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
        }
        std::vector<Hook>& list = hooks()[(size_t)point];
        // <ID:Weather>
        //if (list.empty() || !main_view)
        if (list.empty() || (!main_view && !FSFrameData::isSnapshotView(pipe)))
        // </ID:Weather>
        {
            return;
        }
        FSFrameHookContext ctx{ pipe, point, source, target };
        for (Hook& hook : list)
        {
            // <ID:Weather>
            if (!main_view && !hook.mSnapshots)
            {
                continue;
            }
            // </ID:Weather>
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
                }
            }
        }
        return out;
    }
}
