// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#pragma once

#include "InsertProcessor.h"
#include "SmoothedGain.h"
#include "Types.h"

#include <algorithm>
#include <atomic>
#include <memory>
#include <vector>

namespace ezm {

inline constexpr float kTrimRangeDb = 24.0f; // input trim: -24 .. +24 dB

// kMeterActivity: the app's "which channels are in use" tracker (input meters only).
enum MeterReader { kMeterGui = 0, kMeterSurface = 1, kMeterActivity = 2, kNumMeterReaders = 3 };

// Peak meter written by the audio thread. Each reader (GUI, control surface) has its own
// accumulator, so every reader sees every peak since its previous take().
class PeakMeter
{
public:
    void push(float peak) noexcept
    {
        for (auto& v : values_)
            if (peak > v.load(std::memory_order_relaxed)) v.store(peak, std::memory_order_relaxed);
    }
    float take(MeterReader reader) noexcept { return values_[reader].exchange(0.0f, std::memory_order_relaxed); }

private:
    std::atomic<float> values_[kNumMeterReaders] = {};
};

// Persistent per-node state. Survives routing changes, so fader positions and
// ramps stay continuous when the graph is recompiled.
struct NodeState
{
    // --- Control parameters: written by GUI/MIDI, read by the audio thread.
    std::atomic<float> gainDb{ 0.0f };
    std::atomic<float> trimDb{ 0.0f }; // strips: input trim, before inserts and fader
    std::atomic<float> pan{ 0.0f }; // -1 (left) .. +1 (right); balance for stereo strips
    std::atomic<bool> mute{ false };
    std::atomic<bool> solo{ false };
    std::atomic<bool> meterPost{ false }; // strips: the GUI meters show `meters`, else `preMeters`

    // --- Insert chain (strips only). Modified on the control thread, then commit().
    std::vector<std::shared_ptr<InsertProcessor>> inserts;

    // --- Audio thread output.
    PeakMeter meters[kMaxChannelsPerNode];      // output, after fader and pan
    PeakMeter preMeters[kMaxChannelsPerNode];   // strips: input as it arrives, before trim
    PeakMeter inputMeters[kMaxChannelsPerNode]; // strips: input, after trim
    std::atomic<bool> loopDimActive{ false }; // outputs: dimmed by loop prevention

    // --- Audio-thread-only smoothing state.
    SmoothedGain gainLeft;  // strip: fader*mute*solo*panL; bus/output: overall level
    SmoothedGain gainRight; // strip: fader*mute*solo*panR
    SmoothedGain trim;      // strip: input trim
};

struct RouteState
{
    std::atomic<float> gainDb{ 0.0f };
    std::atomic<float> trimDb{ 0.0f }; // strips: input trim, before inserts and fader
    SmoothedGain gain; // audio thread only
};

} // namespace ezm
