// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#pragma once

#include <cstdint>
#include <vector>

// Building blocks shared by the clock-domain converters (ClockBridge, VirtualMicWriter).
namespace ezm {

// Second-order DLL (F. Adriaensen, "Using a DLL to filter time"): turns jittery callback
// or timestamp times into a smooth estimate of when each block boundary happened.
struct Dll
{
    bool started = false;
    double t = 0.0;  // filtered time of the previous call
    double e2 = 0.0; // filtered duration of one frame
    // `framesSinceLast`: frames between the previous call's time and this one (blocks may
    // vary in size). Returns the predicted time of this call, jitter removed.
    // `bandwidthHz`: loop bandwidth; low values reject more jitter but follow slower.
    double update(double time, double framesSinceLast, double framePeriod, double bandwidthHz = 0.1) noexcept;
};

// Kaiser-windowed sinc interpolator (64 taps, 512 phases with linear interpolation
// between them) reading from a power-of-two ring of floats.
class SincKernel
{
public:
    static constexpr int kHalfTaps = 32;
    static constexpr int kPhases = 512;

    // ratio: source frames per output frame (the cut-off follows the lower Nyquist).
    void build(double ratio);
    // Interpolated value at fractional source `position`; reads ring[(floor(position) -
    // kHalfTaps + 1 .. floor(position) + kHalfTaps) & mask].
    float sample(const float* ring, std::uint64_t mask, double position) const noexcept;

private:
    std::vector<float> kernel_; // (kPhases + 1) * 2 * kHalfTaps
};

} // namespace ezm
