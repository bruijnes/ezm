// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#pragma once

#include "RoutingGraph.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <vector>

namespace ezm {

// Realtime mixer core.
//
// Threading model:
//  - prepare(), commit() and collectGarbage() run on the control (message) thread.
//  - process() runs on the audio thread; it never allocates, locks or frees.
//  - commit() compiles the RoutingGraph into an immutable render plan and swaps it in
//    with a single atomic store. Old plans are freed by collectGarbage() once the audio
//    thread has provably moved on to a newer one.
//  - Continuous parameters (fader, pan, mute, solo, route gain) are atomics in
//    NodeState/RouteState and take effect on the next block without a commit.
class MixEngine
{
public:
    MixEngine();
    ~MixEngine();
    MixEngine(const MixEngine&) = delete;
    MixEngine& operator=(const MixEngine&) = delete;

    // Audio must be stopped. Call commit() afterwards.
    void prepare(double sampleRate, int maxBlockSize, float rampMs = 10.0f);

    // Returns false (and keeps the current plan) if the graph contains a cycle.
    bool commit(const RoutingGraph& graph);

    void collectGarbage(bool audioStopped = false);

    // `inputs`/`outputs` form the flat device channel array that Input/Output nodes refer to.
    void process(const float* const* inputs, int numInputs, float* const* outputs, int numOutputs,
                 int numSamples) noexcept;

    double sampleRate() const noexcept { return sampleRate_; }
    int maxBlockSize() const noexcept { return maxBlockSize_; }

    // Latency added by inserts on the longest path, in samples (for display / PDC planning).
    int pluginLatencySamples() const noexcept { return pluginLatency_.load(std::memory_order_relaxed); }

    struct Plan;

private:
    double sampleRate_ = 48000.0;
    int maxBlockSize_ = 512;
    int rampSamples_ = 480;

    std::atomic<Plan*> current_{ nullptr };
    std::atomic<std::uint64_t> audioGeneration_{ 0 };
    std::uint64_t generation_ = 0;
    std::vector<std::pair<std::unique_ptr<Plan>, std::uint64_t>> retired_;
    std::atomic<int> pluginLatency_{ 0 };
};

} // namespace ezm
