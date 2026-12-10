// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#pragma once

#include "ezm/Resampling.h"

#include <EzmShared.h>

#include <atomic>
#include <cstdint>
#include <vector>

namespace ezm {

// One "EZM Virtual Mic n" capture endpoint as an engine output. EZM is the producer here
// and the driver's clock is the master: the driver takes 48 frames from the mic's ring in
// shared memory (EzmShared.h, EZM_MIC_SHARED) every millisecond of QueryPerformanceCounter
// time and publishes how far it has read, with a QPC stamp. Every engine block, this
// writer estimates where the driver reads now (a delay-locked loop on those stamps),
// resamples the block from the engine's clock to the driver's 48 kHz with a ratio that a
// PI loop adjusts, and writes it as 32-bit PCM so that the ring stays a small, fixed lead
// ahead of the driver's reads.
//
// Runs on the engine's audio thread: no allocation, no locks, no system calls.
class VirtualMicWriter
{
public:
    static constexpr int kChannels = EZM_MIC_CHANNELS;
    static constexpr double kDriverRate = EZM_MIC_SAMPLE_RATE;

    // shared: the mapped section (read-write), valid until this writer is destroyed or
    // prepared again. Null: write() does nothing.
    void prepare(EZM_MIC_SHARED* shared, int mic, double engineRate, int maxBlock);

    // now: seconds on the QueryPerformanceCounter timeline (ticks / frequency), taken at
    // the start of the engine's block. A null channel pointer writes silence.
    void write(const float* const* in, int numFrames, double now) noexcept;

    bool streaming() const noexcept { return streaming_.load(std::memory_order_relaxed); }
    double ratio() const noexcept { return ratio_.load(std::memory_order_relaxed); } // engine frames per driver frame
    // Frames queued ahead of the driver just before each write (smoothed), and the aim.
    double leadFrames() const noexcept { return leadAverage_.load(std::memory_order_relaxed); }
    double targetFrames() const noexcept { return targetLead_.load(std::memory_order_relaxed); }
    // Delay from the start of an engine block to the driver taking its first frame (seconds).
    double latency() const noexcept;
    std::uint64_t resyncs() const noexcept { return resyncs_.load(std::memory_order_relaxed); }
    std::uint64_t underruns() const noexcept { return underruns_.load(std::memory_order_relaxed); }
    std::uint64_t restarts() const noexcept { return restarts_.load(std::memory_order_relaxed); }

private:
    struct Snapshot
    {
        std::int32_t active = 0;
        std::int64_t readFrames = 0, stampQpc = 0;
        std::uint32_t startCount = 0;
    };
    bool readState(Snapshot& s) const noexcept;
    double driverPosition(double time) const noexcept { return anchorFrames_ + (time - anchorTime_) * kDriverRate; }
    enum class Resync { Restart, TooLittle, TooMuch };
    void resync(Resync kind, double driverNow, std::int64_t notBefore) noexcept;
    void publish(std::int64_t frames) noexcept;
    void zero(std::int64_t from, std::int64_t to) noexcept;

    EZM_MIC_SHARED* shared_ = nullptr;
    int mic_ = 0;
    double engineRate_ = 48000.0;
    double nominalStep_ = 1.0; // engine frames per driver frame
    double qpcFrequency_ = 1.0;
    SincKernel kernel_;

    // Engine-side history for the interpolator.
    std::vector<float> history_[kChannels];
    std::uint64_t historyMask_ = 0;
    std::uint64_t inWritten_ = 0;
    double readPos_ = 0.0; // engine-frame position of the next driver frame

    // Driver timeline.
    Dll driverDll_;
    double anchorFrames_ = 0.0, anchorTime_ = 0.0; // the driver had read anchorFrames_ at anchorTime_
    std::int64_t lastReadFrames_ = 0;
    std::uint32_t lastStartCount_ = 0;
    Snapshot last_; // the driver's state as last read (a torn read falls back to it)
    Dll engineDll_;
    int lastBlock_ = 0;

    std::int64_t written_ = 0; // our writeFrames (the copy in shared memory is only ever written)
    bool active_ = false;      // the driver streams and we are locked on to it
    bool everLocked_ = false;
    double initialTarget_ = 0.0, target_ = 0.0, maxTarget_ = 0.0, growStep_ = 0.0, threshold_ = 0.0;
    double calm_ = 0.0; // seconds since the last underrun (the lead shrinks back after a while)
    double integral_ = 0.0, lock_ = 0.0, lead_ = 0.0;
    double drift_ = 1.0; // engine frames per driver frame as the DLLs measure it (smoothed)

    std::atomic<bool> streaming_{ false };
    std::atomic<double> ratio_{ 1.0 };
    std::atomic<double> leadAverage_{ 0.0 };
    std::atomic<double> targetLead_{ 0.0 };
    std::atomic<std::uint64_t> resyncs_{ 0 }, underruns_{ 0 }, restarts_{ 0 };
};

} // namespace ezm
