// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#pragma once

#include "ezm/Resampling.h"

#include <atomic>
#include <cstdint>
#include <vector>

namespace ezm {

// Moves audio from a device running on its own clock (the producer: a WASAPI device,
// a virtual audio device) into the engine's clock domain (the consumer: the master
// device's audio callback). The two clocks never run at exactly the same speed, so the
// consumer resamples with a ratio that a slow control loop adjusts to keep the buffer
// at a fixed fill: no drift, no growing latency, no clicks.
//
// Lock-free single producer / single consumer. push() runs on the producer's thread,
// pull() on the audio thread; neither allocates or locks. prepare() runs while neither
// is active.
class ClockBridge
{
public:
    // producerPeriod: the producer's usual block size (WASAPI shared: ~10 ms). The buffer
    // aims at two producer periods plus one consumer block, so a packet that arrives a
    // period late does not cause a dropout; it grows by half a period (at least 2 ms) after
    // each dropout, up to two periods (at least 10 ms) more.
    void prepare(int numChannels, double sourceRate, double targetRate, int maxConsumerBlock, int producerPeriod);
    // Back to the state right after prepare(): empty, unlocked, nominal ratio. Does not
    // allocate, so a consumer that also pushes (one thread for both sides) may call it
    // from the audio thread, e.g. when the source stream stops and later starts afresh.
    void reset() noexcept;

    // `time`: seconds on a clock shared by both sides (e.g. QueryPerformanceCounter), read
    // as early as possible in each callback: for push() the moment the block became
    // available, for pull() the moment the output block starts. Callback jitter is filtered out with a
    // delay-locked loop per side, so the fill is measured on smooth timelines instead of
    // the producer's block-sized steps.
    // A null channel pointer pushes silence for that channel.
    void push(const float* const* channels, int numFrames, double time) noexcept;
    // Always writes numFrames frames to every channel (silence while priming or starved).
    void pull(float* const* out, int numFrames, double time) noexcept;

    int numChannels() const noexcept { return numChannels_; }
    double ratio() const noexcept { return ratio_.load(std::memory_order_relaxed); } // source frames per output frame
    double fillFrames() const noexcept { return fillAverage_.load(std::memory_order_relaxed); }
    // Buffered latency the loop aims for, in source frames.
    double targetFrames() const noexcept { return targetFill_.load(std::memory_order_relaxed); }
    std::uint64_t resyncs() const noexcept { return resyncs_.load(std::memory_order_relaxed); }
    std::uint64_t underruns() const noexcept { return underruns_.load(std::memory_order_relaxed); }
    std::uint64_t overruns() const noexcept { return overruns_.load(std::memory_order_relaxed); }

    static constexpr int kHalfTaps = SincKernel::kHalfTaps; // sinc kernel: 64 taps
    static constexpr int kPhases = SincKernel::kPhases;     // kernel table resolution

private:
    void restart(std::uint64_t written) noexcept;
    void silence(float* const* out, int numFrames) const noexcept;

    int numChannels_ = 0;
    std::uint64_t capacity_ = 0; // power of two
    std::uint64_t mask_ = 0;
    std::vector<std::vector<float>> ring_;
    SincKernel kernel_;

    std::atomic<std::uint64_t> written_{ 0 }; // producer: frames written

    // Producer timeline, published with a sequence lock: frames written at filtered time.
    Dll producerDll_;
    std::atomic<std::uint32_t> stampSeq_{ 0 };
    std::atomic<std::uint64_t> stampFrames_{ 0 };
    std::atomic<double> stampTime_{ 0.0 };
    Dll consumerDll_;
    int lastPullFrames_ = 0;
    std::atomic<std::uint64_t> released_{ 0 }; // consumer: frames no longer needed

    // Consumer state.
    double readPos_ = 0.0;
    bool primed_ = false;
    bool everPrimed_ = false;
    double producerPeriod_ = 0.0;
    double maxTarget_ = 0.0;
    double growStep_ = 0.0;
    double nominalRatio_ = 1.0;
    double targetRate_ = 48000.0;
    double target_ = 0.0;
    double initialTarget_ = 0.0;
    double integral_ = 0.0;
    double lockTime_ = 0.0; // seconds since (re)priming, for gain scheduling
    double fill_ = 0.0;

    std::atomic<double> ratio_{ 1.0 };
    std::atomic<double> fillAverage_{ 0.0 };
    std::atomic<double> targetFill_{ 0.0 };
    std::atomic<std::uint64_t> resyncs_{ 0 };
    std::atomic<std::uint64_t> underruns_{ 0 };
    std::atomic<std::uint64_t> overruns_{ 0 };
};

} // namespace ezm
