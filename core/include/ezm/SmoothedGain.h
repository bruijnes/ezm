// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#pragma once

namespace ezm {

// Linear gain ramp to avoid zipper noise and clicks. Audio-thread only.
class SmoothedGain
{
public:
    void setTarget(float target, int rampSamples) noexcept
    {
        if (target == target_) return;
        target_ = target;
        remaining_ = rampSamples > 0 ? rampSamples : 1;
        increment_ = (target_ - current_) / static_cast<float>(remaining_);
    }

    void snapTo(float value) noexcept
    {
        current_ = target_ = value;
        remaining_ = 0;
    }

    bool isSmoothing() const noexcept { return remaining_ > 0; }
    float current() const noexcept { return current_; }
    float target() const noexcept { return target_; }

    float next() noexcept
    {
        if (remaining_ > 0) {
            current_ += increment_;
            if (--remaining_ == 0) current_ = target_;
        }
        return current_;
    }

    // Writes the per-sample gain into `ramp`.
    void fill(float* ramp, int numSamples) noexcept
    {
        for (int i = 0; i < numSamples; ++i) ramp[i] = next();
    }

private:
    float current_ = 0.0f;
    float target_ = 0.0f;
    float increment_ = 0.0f;
    int remaining_ = 0;
};

} // namespace ezm
