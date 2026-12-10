// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#include "ezm/ClockBridge.h"

#include <algorithm>
#include <cmath>

namespace ezm {

namespace {

std::uint64_t nextPowerOfTwo(std::uint64_t n)
{
    std::uint64_t p = 1;
    while (p < n) p <<= 1;
    return p;
}

} // namespace

void ClockBridge::prepare(int numChannels, double sourceRate, double targetRate, int maxConsumerBlock,
                          int producerPeriod)
{
    numChannels_ = std::max(1, numChannels);
    nominalRatio_ = sourceRate / targetRate;
    targetRate_ = targetRate;
    producerPeriod_ = std::max(1, producerPeriod);
    // The fill is measured on the producer's smooth timeline, i.e. its upper envelope: just
    // before a push the ring holds a period less. Two periods leave a whole period of slack.
    initialTarget_ = 2.0 * producerPeriod_ + maxConsumerBlock * nominalRatio_ + 2 * kHalfTaps + 32;
    // After dropouts the target may grow by two periods, and at least by 10 ms: a producer
    // with a short period (a 1 ms driver timer) can still be late by several milliseconds
    // on a busy system.
    maxTarget_ = initialTarget_ + std::max(2.0 * producerPeriod_, 0.010 * sourceRate);
    growStep_ = std::max(0.5 * producerPeriod_, 0.002 * sourceRate);

    // Room for the largest target, a full consumer block and generous slack for bursts.
    capacity_ = nextPowerOfTwo(static_cast<std::uint64_t>(maxTarget_ * 3 + maxConsumerBlock * 4 + 4 * kHalfTaps));
    mask_ = capacity_ - 1;
    ring_.assign(static_cast<std::size_t>(numChannels_), std::vector<float>(capacity_, 0.0f));

    kernel_.build(nominalRatio_);

    reset();
}

void ClockBridge::reset() noexcept
{
    target_ = initialTarget_;
    written_.store(0);
    released_.store(0);
    producerDll_ = {};
    consumerDll_ = {};
    lastPullFrames_ = 0;
    stampSeq_.store(0);
    stampFrames_.store(0);
    stampTime_.store(0.0);
    readPos_ = 0.0;
    primed_ = false;
    everPrimed_ = false;
    integral_ = 0.0;
    fill_ = 0.0;
    ratio_.store(nominalRatio_);
    fillAverage_.store(0.0);
    targetFill_.store(target_);
    resyncs_.store(0);
    underruns_.store(0);
    overruns_.store(0);
    lockTime_ = 0.0;
}

void ClockBridge::push(const float* const* channels, int numFrames, double time) noexcept
{
    if (numFrames <= 0 || capacity_ == 0) return;
    // `time` marks the end of this block: numFrames frames since the previous stamp.
    const double pushedAt = producerDll_.update(time, numFrames, 1.0 / (targetRate_ * nominalRatio_));
    const auto w = written_.load(std::memory_order_relaxed);
    const auto r = released_.load(std::memory_order_acquire);
    if (w + static_cast<std::uint64_t>(numFrames) - r > capacity_) { // consumer stalled: drop this block
        overruns_.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    for (int c = 0; c < numChannels_; ++c) {
        auto& ring = ring_[static_cast<std::size_t>(c)];
        const float* src = channels[c];
        for (int i = 0; i < numFrames; ++i) ring[(w + static_cast<std::uint64_t>(i)) & mask_] = src ? src[i] : 0.0f;
    }
    written_.store(w + static_cast<std::uint64_t>(numFrames), std::memory_order_release);

    // Publish "the first w + numFrames frames were available at pushedAt" for the
    // consumer's fill estimate.
    stampSeq_.fetch_add(1, std::memory_order_acq_rel); // odd: writing
    stampFrames_.store(w + static_cast<std::uint64_t>(numFrames), std::memory_order_relaxed);
    stampTime_.store(pushedAt, std::memory_order_relaxed);
    stampSeq_.fetch_add(1, std::memory_order_release); // even: consistent
}

void ClockBridge::restart(std::uint64_t written) noexcept
{
    // First start: read `target_` frames behind the producer, learn the drift from scratch.
    readPos_ = static_cast<double>(written) - target_;
    integral_ = 0.0;
    lockTime_ = 0.0;
    fill_ = target_;
    primed_ = everPrimed_ = true;
}

void ClockBridge::silence(float* const* out, int numFrames) const noexcept
{
    for (int c = 0; c < numChannels_; ++c) std::fill(out[c], out[c] + numFrames, 0.0f);
}

void ClockBridge::pull(float* const* out, int numFrames, double time) noexcept
{
    const auto written = written_.load(std::memory_order_acquire);
    // `time` marks the start of this block: the previous block's frames since the previous stamp.
    const double now = consumerDll_.update(time, lastPullFrames_ > 0 ? lastPullFrames_ : numFrames, 1.0 / targetRate_);
    lastPullFrames_ = numFrames;

    if (!primed_) {
        if (!everPrimed_) {
            if (static_cast<double>(written) < target_ + kHalfTaps) return silence(out, numFrames);
            restart(written);
        } else {
            // After a dropout: stay where we were (never replay audio) and wait until the
            // buffer holds the target again. The learned drift (integral_) is kept.
            if (static_cast<double>(written) - readPos_ < target_ + kHalfTaps) return silence(out, numFrames);
            fill_ = target_;
            primed_ = true;
        }
    }

    // Control loop (PI on the buffer fill, in source frames). With x = fill - target and
    // d = clock drift, the fill obeys x' = Fs * (d - kP*x - I), I' = kI*x: a second-order
    // loop with natural frequency w and damping z for kP = 2*z*w/Fs and kI = w^2/Fs.
    // Gain scheduling: w starts at 0.5 rad/s to lock within seconds and glides down to
    // 0.05 rad/s, where the ratio barely moves (corrections far below audible pitch, and
    // almost no phase modulation). The fill is smoothed over 1/(8w) for the same reason.
    lockTime_ += numFrames / targetRate_;
    const double w = std::max(0.05, 0.5 * std::exp(-lockTime_ / 10.0));
    constexpr double z = 0.8;
    const double sourceRate = targetRate_ * nominalRatio_;
    const double kP = 2.0 * z * w / sourceRate;
    const double kI = w * w / sourceRate;
    const double dt = numFrames / targetRate_;
    // Where the producer's timeline says the write position is "now" (smooth, unlike
    // `written`, which jumps a whole producer block at a time).
    double estimatedWritten = static_cast<double>(written);
    for (int attempt = 0; attempt < 3; ++attempt) {
        const auto seq = stampSeq_.load(std::memory_order_acquire);
        if (seq & 1u) continue;
        const auto frames = stampFrames_.load(std::memory_order_relaxed);
        const double at = stampTime_.load(std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_acquire); // keep the data loads before the re-check
        if (stampSeq_.load(std::memory_order_relaxed) != seq) continue;
        estimatedWritten = static_cast<double>(frames) + (now - at) * sourceRate;
        break;
    }
    const double fillNow = estimatedWritten - readPos_;

    // Steps (a lost or duplicated packet) are re-synced at once instead of being slewed by
    // the loop for seconds: too much buffered -> skip ahead; too little -> wait in silence.
    const double threshold = 0.75 * producerPeriod_;
    if (fillNow > target_ + threshold) {
        readPos_ = estimatedWritten - target_;
        fill_ = target_;
        resyncs_.fetch_add(1, std::memory_order_relaxed);
    } else if (fillNow < target_ - threshold) {
        resyncs_.fetch_add(1, std::memory_order_relaxed);
        primed_ = false;
        return silence(out, numFrames);
    } else {
        fill_ += (1.0 - std::exp(-dt * 8.0 * w)) * (fillNow - fill_);
    }
    const double x = fill_ - target_;
    integral_ = std::clamp(integral_ + kI * x * dt, -0.002, 0.002);
    const double correction = std::clamp(kP * x + integral_, -0.003, 0.003);
    const double ratio = nominalRatio_ * (1.0 + correction);

    // Every output frame needs kHalfTaps frames after its read position.
    const double needed = readPos_ + ratio * numFrames + kHalfTaps + 1;
    if (needed > static_cast<double>(written)) {
        underruns_.fetch_add(1, std::memory_order_relaxed);
        // Dropout: buffer more from now on (half a period, at least 2 ms), then resume.
        target_ = std::min(maxTarget_, target_ + growStep_);
        targetFill_.store(target_, std::memory_order_relaxed);
        primed_ = false;
        return silence(out, numFrames);
    }

    for (int c = 0; c < numChannels_; ++c) {
        const float* ring = ring_[static_cast<std::size_t>(c)].data();
        double pos = readPos_;
        for (int i = 0; i < numFrames; ++i, pos += ratio) out[c][i] = kernel_.sample(ring, mask_, pos);
    }
    readPos_ += ratio * numFrames;

    // Frames before the oldest tap of the next read can be overwritten.
    const auto keep = static_cast<std::uint64_t>(std::max(0.0, std::floor(readPos_) - kHalfTaps));
    released_.store(keep, std::memory_order_release);
    ratio_.store(ratio, std::memory_order_relaxed);
    fillAverage_.store(fill_, std::memory_order_relaxed);
}

} // namespace ezm
