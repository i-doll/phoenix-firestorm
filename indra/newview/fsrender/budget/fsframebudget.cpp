/**
 * @file fsframebudget.cpp
 * @brief FSRenderFrameBudget (see fsframebudget.h).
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

#include "fsrender/budget/fsframebudget.h"

#include "llgl.h"
#include "llviewercontrol.h"

#include <cmath>

namespace
{
    constexpr U32 KNOBS = (U32)FSBudgetKnob::COUNT;
    constexpr U32 LEVELS = 4;                       // full, then three steps down
    constexpr F32 LEVEL_SCALE[LEVELS] = { 1.f, 0.75f, 0.5f, 0.35f };

    constexpr F32 LOWER_MARGIN = 1.05f;             // frame time over the target before lowering
    constexpr F32 FAR_OVER = 1.25f;                 // GPU this far over the budget: two steps at once
    constexpr F32 RAISE_BUDGET = 0.75f;             // GPU time must fit this much of the budget to raise
    constexpr F64 SUSTAIN_SECONDS = 0.5;            // a condition must hold this long to act
    constexpr F64 SETTLE_SECONDS = 0.5;             // after a change, the averages catch up first
    constexpr F64 MIN_RAISE_HOLDOFF = 2.0;
    constexpr F64 MAX_RAISE_HOLDOFF = 30.0;
    constexpr F64 CPU_PROBE_SECONDS = 8.0;          // CPU bound this long: give a step back to see

    struct KnobInfo
    {
        const char* mName;      // for the log
        const char* mSetting;   // its on/off setting
    };
    const KnobInfo KNOB_INFO[KNOBS] = {
        { "probe refresh", "FSRenderFrameBudgetProbeRefresh" },
        { "far shadow cascades", "FSRenderFrameBudgetFarCascades" },
        { "projector shadows", "FSRenderFrameBudgetProjectorShadows" },
        { "point light shadow faces", "FSRenderFrameBudgetPointShadows" },
        { "spot volumetric steps", "FSRenderFrameBudgetSpotVolumetrics" },
        { "underwater ray steps", "FSRenderFrameBudgetUnderwaterRays" },
        { "sun ray steps", "FSRenderFrameBudgetSunRays" },
        { "glow iterations", "FSRenderFrameBudgetGlow" },
        { "mirror updates", "FSRenderFrameBudgetMirrors" },
        { "SSR glossy samples", "FSRenderFrameBudgetSSRSamples" },
        { "SSR iterations", "FSRenderFrameBudgetSSRIterations" },
        { "VRS quality", "FSRenderFrameBudgetVRS" },
    };

    U32 sSteps = 0;                 // steps taken down, 0 .. max_steps()
    U32 sMask = 0;                  // the knobs that were on when the steps were taken
    U32 sOrder[KNOBS] = {};         // the knobs that are on, in ladder order
    U32 sRank[KNOBS] = {};          // a knob's place in sOrder
    U32 sCount = 0;
    F64 sLastChange = 0.0;
    F64 sLastRaise = -1000.0;
    F64 sRaiseHoldoff = MIN_RAISE_HOLDOFF;
    F64 sLowerSince = -1.0;
    F64 sRaiseSince = -1.0;
    F64 sCPUBoundSince = -1.0;

    // Whether lowering a knob can save anything with the settings as they are. One that can't would take its
    // ladder steps for nothing, and every step waits for the averages to settle, so recovery came slower.
    bool knob_useful(FSBudgetKnob knob)
    {
        switch (knob)
        {
        case FSBudgetKnob::SSRGlossySamples:
            return false;   // the SSR shader traces one ray whatever the count (screenSpaceReflUtil.glsl, numSamples)
        case FSBudgetKnob::VRSQuality:
        {
            static LLCachedControl<bool> vrs(gSavedSettings, "FSRenderVRS", false);
            return vrs && gGLManager.mHasNVShadingRateImage && gGLManager.mHasDSA;  // as FSVRS draws it
        }
        case FSBudgetKnob::SpotVolumetricSteps:
        {
            // the march never goes below 4 steps, and the temporal march takes half the setting (pipeline_effects.cpp)
            static LLCachedControl<S32> steps(gSavedSettings, "FSRenderSpotVolumetricSteps", 8);
            static LLCachedControl<bool> temporal(gSavedSettings, "FSRenderSpotVolumetricTemporal", false);
            return (temporal ? (S32)steps / 2 : (S32)steps) > 4;
        }
        default:
            return true;
        }
    }

    U32 current_mask()
    {
        static LLCachedControl<bool>* on[KNOBS] = {};
        U32 mask = 0;
        for (U32 k = 0; k < KNOBS; ++k)
        {
            if (!on[k])
            {
                on[k] = new LLCachedControl<bool>(gSavedSettings, KNOB_INFO[k].mSetting, true);
            }
            const bool knob_on = *on[k] && knob_useful((FSBudgetKnob)k);
            if (knob_on)
            {
                mask |= 1u << k;
            }
        }
        return mask;
    }

    // The ladder over the knobs that are on; a change of that set starts again from full quality
    void refresh_order()
    {
        const U32 mask = current_mask();
        if (mask == sMask && sCount > 0)
        {
            return;
        }
        const bool changed = mask != sMask;
        sMask = mask;
        sCount = 0;
        for (U32 k = 0; k < KNOBS; ++k)
        {
            sRank[k] = KNOBS;
            if (mask & (1u << k))
            {
                sRank[k] = sCount;
                sOrder[sCount++] = k;
            }
        }
        if (changed && sSteps != 0)
        {
            sSteps = 0;
            LL_INFOS("FSFrameBudget") << "The knobs it may lower changed: back to full quality" << LL_ENDL;
        }
    }

    U32 max_steps()
    {
        return sCount * (LEVELS - 1);
    }

    // Round robin: step n lowers the knob ranked n % count to level n / count + 1
    U32 level_of(FSBudgetKnob knob)
    {
        const U32 k = (U32)knob;
        if (sSteps == 0 || k >= KNOBS || sRank[k] >= sCount)
        {
            return 0;
        }
        return sSteps / sCount + (sRank[k] < sSteps % sCount ? 1 : 0);
    }

    void change(S32 delta, const char* why, F32 gpu_ms, F32 budget_ms, F64 now)
    {
        sSteps = (U32)llclamp((S32)sSteps + delta, 0, (S32)max_steps());
        sLastChange = now;
        sLowerSince = sRaiseSince = -1.0;
        LL_INFOS("FSFrameBudget") << "Step " << sSteps << " of " << max_steps() << " (" << why << ", GPU "
                                  << gpu_ms << " ms of " << budget_ms << " ms): " << FSFrameBudget::describe() << LL_ENDL;
    }
}

namespace FSFrameBudget
{
    bool enabled()
    {
        static LLCachedControl<bool> on(gSavedSettings, "FSRenderFrameBudget", false);
        return on;
    }

    S32 apply(FSBudgetKnob knob, S32 user_value, S32 minimum)
    {
        const U32 level = level_of(knob);
        if (level == 0)
        {
            return user_value;
        }
        // never raises a setting that was already below the minimum
        return llmin(user_value, llmax(minimum, ll_round((F32)user_value * LEVEL_SCALE[level])));
    }

    S32 applyInterval(FSBudgetKnob knob, S32 user_value, S32 maximum)
    {
        const U32 level = level_of(knob);
        if (level == 0)
        {
            return user_value;
        }
        const S32 base = llmax(user_value, 1);
        const S32 longer = (S32)std::ceil((F32)base / LEVEL_SCALE[level] - 0.001f);
        return llmax(user_value, llmin(maximum, longer));
    }

    F32 applyQuality(FSBudgetKnob knob, F32 user_value, F32 minimum)
    {
        const U32 level = level_of(knob);
        if (level == 0)
        {
            return user_value;
        }
        return llmin(user_value, llmax(minimum, user_value * LEVEL_SCALE[level]));
    }

    bool exhausted()
    {
        return sCount == 0 || sSteps >= max_steps();
    }

    void reset()
    {
        if (sSteps != 0)
        {
            sSteps = 0;
            LL_INFOS("FSFrameBudget") << "Back to full quality" << LL_ENDL;
        }
        sLowerSince = sRaiseSince = sCPUBoundSince = -1.0;
        sRaiseHoldoff = MIN_RAISE_HOLDOFF;
    }

    void update(F32 gpu_ms, F32 cpu_ms, F32 frame_ms, U32 samples, F32 budget_ms, bool gpu_bound,
                bool resolution_reduced, F64 now)
    {
        if (!enabled())
        {
            reset();
            return;
        }
        refresh_order();
        if (samples < 8 || now - sLastChange < SETTLE_SECONDS)
        {
            return;
        }

        // Lower: too slow, and the GPU alone is what can't keep up
        const bool want_lower = sSteps < max_steps() && frame_ms > budget_ms * LOWER_MARGIN && gpu_bound &&
                                gpu_ms > budget_ms * 0.9f;
        sLowerSince = want_lower ? (sLowerSince < 0.0 ? now : sLowerSince) : -1.0;
        if (want_lower && now - sLowerSince >= SUSTAIN_SECONDS)
        {
            if (now - sLastRaise < 3.0 * sRaiseHoldoff)
            {
                sRaiseHoldoff = llmin(sRaiseHoldoff * 2.0, MAX_RAISE_HOLDOFF); // the last raise didn't hold
            }
            const bool far_over = gpu_ms > budget_ms * FAR_OVER;
            change(far_over ? 2 : 1, far_over ? "GPU bound, well over" : "GPU bound", gpu_ms, budget_ms, now);
            return;
        }

        // Raise: only once the resolution is full again (it goes down last, so it comes back first)
        if (sSteps == 0 || resolution_reduced)
        {
            sRaiseSince = sCPUBoundSince = -1.0;
            return;
        }
        const bool headroom = gpu_ms < budget_ms * RAISE_BUDGET;
        sRaiseSince = headroom ? (sRaiseSince < 0.0 ? now : sRaiseSince) : -1.0;
        // A CPU bound frame hides the GPU's real cost (its span follows the CPU): give a step back to see
        sCPUBoundSince = !gpu_bound ? (sCPUBoundSince < 0.0 ? now : sCPUBoundSince) : -1.0;
        const bool cpu_probe = !gpu_bound && now - sCPUBoundSince >= CPU_PROBE_SECONDS;
        if (now - sLastChange >= sRaiseHoldoff && ((headroom && now - sRaiseSince >= SUSTAIN_SECONDS) || cpu_probe))
        {
            sLastRaise = now;
            if (now - sLastChange > 10.0 * sRaiseHoldoff)
            {
                sRaiseHoldoff = MIN_RAISE_HOLDOFF; // stable for a long time: forget earlier oscillation
            }
            sCPUBoundSince = -1.0;
            change(-1, headroom ? "GPU headroom" : "CPU bound", gpu_ms, budget_ms, now);
        }
        (void)cpu_ms;
    }

    std::string describe()
    {
        std::string out;
        for (U32 i = 0; i < sCount; ++i)
        {
            const U32 k = sOrder[i];
            const U32 level = level_of((FSBudgetKnob)k);
            if (level == 0)
            {
                continue;
            }
            if (!out.empty())
            {
                out += ", ";
            }
            out += KNOB_INFO[k].mName;
            out += " ";
            out += std::to_string(ll_round(LEVEL_SCALE[level] * 100.f));
            out += "%";
        }
        return out.empty() ? std::string("full quality") : out;
    }
}
