// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#pragma once

#include <ezm/ClockBridge.h>

#include <juce_core/juce_core.h>

// A source of input channels next to the main device, on its own clock: a WASAPI input
// (BridgeInput) or an EZM Virtual playback device (VirtualInput). Its channels follow the
// device's inputs in the engine, clock-corrected by a ClockBridge.
class ExternalInput
{
public:
    virtual ~ExternalInput() = default;

    virtual const juce::String& name() const noexcept = 0;
    // Channel names as EZM shows them, e.g. "CABLE Output 1", "EZM Virtual 1 L".
    virtual juce::StringArray channelNames() const = 0;
    virtual int numChannels() const noexcept = 0;
    // Audio thread of the main device: fills numFrames per channel. `time` is now().
    virtual void pull(float* const* out, int numFrames, double time) noexcept = 0;
    virtual const ezm::ClockBridge& clock() const noexcept = 0;

    // Seconds on the QueryPerformanceCounter timeline (JUCE's high-resolution ticks are
    // QPC on Windows), the clock the EZM Virtual Audio driver stamps its audio with.
    static double now() noexcept
    {
        static const double perTick = 1.0 / static_cast<double>(juce::Time::getHighResolutionTicksPerSecond());
        return static_cast<double>(juce::Time::getHighResolutionTicks()) * perTick;
    }
};
