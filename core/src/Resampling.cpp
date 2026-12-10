// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#include "ezm/Resampling.h"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace ezm {

namespace {

double besselI0(double x)
{
    double sum = 1.0, term = 1.0;
    for (int k = 1; k < 50; ++k) {
        term *= (x / (2.0 * k)) * (x / (2.0 * k));
        sum += term;
        if (term < 1e-12 * sum) break;
    }
    return sum;
}

} // namespace

double Dll::update(double time, double framesSinceLast, double framePeriod, double bandwidthHz) noexcept
{
    if (!started) {
        e2 = framePeriod;
        t = time;
        started = true;
        return t;
    }
    // Bandwidth scaled to this interval's length: rejects jitter and follows slow clock
    // changes, whatever the block sizes.
    const double period = framesSinceLast * e2;
    const double omega = 2.0 * std::numbers::pi * bandwidthHz * period;
    const double predicted = t + period;
    const double e = time - predicted;
    t = predicted + std::sqrt(2.0) * omega * e;
    e2 += omega * omega * e / framesSinceLast;
    return predicted;
}

void SincKernel::build(double ratio)
{
    // Cut-off just below the lower of the two Nyquist frequencies.
    const double cutoff = 0.5 * std::min(1.0, 1.0 / ratio) * 0.94;
    const double beta = 9.0;
    const double i0beta = besselI0(beta);
    constexpr int taps = 2 * kHalfTaps;
    kernel_.assign(static_cast<std::size_t>((kPhases + 1) * taps), 0.0f);
    for (int p = 0; p <= kPhases; ++p) {
        const double frac = static_cast<double>(p) / kPhases;
        double sum = 0.0;
        for (int t = 0; t < taps; ++t) {
            const double x = (t - (kHalfTaps - 1)) - frac; // distance from the read position
            const double r = x / kHalfTaps;
            const double window = std::abs(r) >= 1.0 ? 0.0 : besselI0(beta * std::sqrt(1.0 - r * r)) / i0beta;
            const double arg = 2.0 * cutoff * x;
            const double sinc = std::abs(arg) < 1e-12 ? 1.0 : std::sin(std::numbers::pi * arg) / (std::numbers::pi * arg);
            const double h = 2.0 * cutoff * sinc * window;
            kernel_[static_cast<std::size_t>(p * taps + t)] = static_cast<float>(h);
            sum += h;
        }
        for (int t = 0; t < taps; ++t) kernel_[static_cast<std::size_t>(p * taps + t)] /= static_cast<float>(sum); // unity DC gain
    }
}

float SincKernel::sample(const float* ring, std::uint64_t mask, double position) const noexcept
{
    const double base = std::floor(position);
    const double frac = position - base;
    const double phase = frac * kPhases;
    const int p = static_cast<int>(phase);
    const float mix = static_cast<float>(phase - p);
    constexpr int taps = 2 * kHalfTaps;
    const float* k0 = kernel_.data() + static_cast<std::size_t>(p * taps);
    const float* k1 = k0 + taps;
    const auto first = static_cast<std::uint64_t>(static_cast<std::int64_t>(base)) - (kHalfTaps - 1);
    float acc = 0.0f;
    for (int t = 0; t < taps; ++t) {
        const float k = k0[t] + (k1[t] - k0[t]) * mix;
        acc += ring[(first + static_cast<std::uint64_t>(t)) & mask] * k;
    }
    return acc;
}

} // namespace ezm
