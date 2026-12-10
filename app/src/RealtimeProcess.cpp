// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#include "RealtimeProcess.h"

#include <juce_core/juce_core.h>

#if JUCE_WINDOWS
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <timeapi.h>
#pragma comment(lib, "winmm.lib")
#endif

namespace RealtimeProcess {

void enable()
{
#if JUCE_WINDOWS
    // Efficiency mode off, and keep the requested timer resolution while hidden.
    // Declared here so the code builds with SDKs that lack the newer flag.
    struct PowerThrottlingState
    {
        ULONG Version;
        ULONG ControlMask;
        ULONG StateMask;
    };
    constexpr ULONG kVersion = 1;
    constexpr ULONG kExecutionSpeed = 0x1;        // PROCESS_POWER_THROTTLING_EXECUTION_SPEED
    constexpr ULONG kIgnoreTimerResolution = 0x4; // PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION
    PowerThrottlingState state{ kVersion, kExecutionSpeed | kIgnoreTimerResolution, 0 };
    if (!SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &state, sizeof state)) {
        // Older Windows 10 knows only the execution-speed flag.
        state.ControlMask = kExecutionSpeed;
        SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &state, sizeof state);
    }
    timeBeginPeriod(1);
    // Above other desktop work, below REALTIME (which can starve the system).
    SetPriorityClass(GetCurrentProcess(), HIGH_PRIORITY_CLASS);
#endif
}

} // namespace RealtimeProcess
