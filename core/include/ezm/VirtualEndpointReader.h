// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#pragma once

#include "ezm/ClockBridge.h"

#include <EzmShared.h>

#include <cstdint>
#include <vector>

namespace ezm {

// One "EZM Virtual n" playback device as an engine input. The EZM Virtual Audio driver
// copies what Windows plays into a ring in shared memory (EzmShared.h), stamped with
// QueryPerformanceCounter times; this reader converts new frames to float and feeds
// them through a ClockBridge into the engine's clock domain.
//
// Everything runs on the engine's audio thread: pull() first takes whatever the driver
// wrote since the last call (with the driver's own timestamp), then pulls a resampled
// block. No allocation, no locks, no system calls.
class VirtualEndpointReader
{
public:
    static constexpr int kChannels = 2;          // always stereo; a mono stream feeds both
    static constexpr double kSourceRate = 48000; // the only rate the driver offers

    // shared: the mapped section (read-only), valid until this reader is destroyed.
    void prepare(const EZM_SHARED* shared, int endpoint, double targetRate, int maxConsumerBlock);

    // now: seconds on the QueryPerformanceCounter timeline (ticks / frequency), taken at
    // the start of the engine's block. Always writes numFrames frames to both channels.
    void pull(float* const* out, int numFrames, double now) noexcept;

    bool streaming() const noexcept { return streaming_; }
    const ClockBridge& clock() const noexcept { return bridge_; }

private:
    struct Snapshot
    {
        std::int32_t active = 0;
        std::int64_t writeFrames = 0, stampQpc = 0;
        std::uint32_t formatTag = 0, bitsPerSample = 0, channels = 0, blockAlign = 0, sampleRate = 0;
    };
    bool readState(Snapshot& s) const noexcept;
    bool usable(const Snapshot& s) const noexcept;
    void convert(const Snapshot& s, std::int64_t first, int frames) noexcept;

    const EZM_SHARED* shared_ = nullptr;
    int endpoint_ = 0;
    double qpcFrequency_ = 1.0;
    ClockBridge bridge_;
    std::vector<float> scratch_[kChannels];
    bool streaming_ = false;
    std::int64_t readFrames_ = 0; // driver frames already pushed into the bridge
};

} // namespace ezm
