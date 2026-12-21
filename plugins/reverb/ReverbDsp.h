// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#pragma once

#include "ArenaVoiceDsp.h" // Biquad

#include <array>
#include <cstdint>
#include <vector>

// "EZM Reverb": an algorithmic reverb for voice, without latency (the dry signal passes
// untouched; only the wet path has delays). Mono or stereo in, the same out.
//
//   input (L+R)/2 -> low cut -> high cut -> pre-delay -+-> early reflections (8 taps per side)
//                                                       +-> 4 allpass diffusers -> FDN
//
// The late reverb is a 16-line feedback delay network: an orthonormal Hadamard feedback
// matrix (energy preserving), each line slowly modulated (cubic Lagrange read, an LFO
// rate of its own) so its modes keep moving and nothing rings metallic, and in each
// line a first-order shelf that sets the decay: the line loses exactly 60 dB per decay
// time below the damping frequency and per decay time x HF decay above it. The left and
// right outputs tap the lines with orthogonal sign patterns (decorrelated), then width.
//
// Parameter changes glide: delay lengths (size, pre-delay) move at most 0.03 samples per
// sample (a pitch bend of at most ~50 cents while they move, instead of a click), filters and decay follow in
// ~50 ms, levels in ~15 ms. Wet at or below kWetOffDb is silence: the output is then the
// dry input, bit for bit. A NaN or inf in the input does not stay in the tail.
// Realtime-safe after prepare().
namespace ezm::fx {

struct ReverbParams
{
    float wetDb = -12.0f;      // reverb level; <= Reverb::kWetOffDb: off
    bool dry = true;           // true: insert (dry + reverb), false: send (reverb only)
    float preDelayMs = 25.0f;  // 0 .. 100
    float size = 0.55f;        // 0 .. 1: delay lengths x 0.2 .. 1 (small room .. arena)
    float decayS = 1.6f;       // RT60 below the damping frequency, 0.3 .. 8 s
    float hfDecay = 0.55f;     // RT60 above the damping frequency, as a fraction (0.1 .. 1)
    float dampHz = 6000.0f;    // 1 .. 16 kHz
    float early = 0.15f;       // early reflections level (0 .. 1)
    float lowCutHz = 180.0f;   // on the reverb only, 20 .. 1000 Hz
    float highCutHz = 9000.0f; // on the reverb only, 1 .. 20 kHz
    float width = 1.0f;        // 0: mono reverb, 1: full stereo
    float modulation = 0.5f;   // 0 .. 1 (line modulation depth, up to 0.4 ms)
};

class Reverb
{
public:
    static constexpr float kWetOffDb = -80.0f;
    static constexpr int kLines = 16;

    void prepare(double sampleRate);
    void setParams(const ReverbParams& p) noexcept { target_ = p; }
    // Takes the parameters at once (no glide), e.g. right after prepare() or for tests.
    void jumpToParams() noexcept;
    void reset() noexcept; // clears the tail
    // In place, 1 or 2 channels.
    void process(float* const* channels, int numChannels, int numSamples) noexcept;

    // Decay time the network is set to at `hz` (from the line filters), for tests.
    double designedDecaySeconds(double hz) const noexcept;

private:
    struct Line
    {
        std::vector<float> buffer;
        std::uint32_t mask = 0, write = 0;
        float baseSamples = 0.0f;               // length at size 1
        float gDc = 0.0f, gHf = 0.0f;           // shelf gains (per pass)
        float lpB = 0.0f, lpA = 0.0f, lpX = 0.0f, lpY = 0.0f; // the shelf's one-pole low-pass
        float lfoC = 1.0f, lfoS = 0.0f, lfoCos = 1.0f, lfoSin = 0.0f; // quadrature LFO
    };
    struct Allpass
    {
        std::vector<float> buffer;
        std::uint32_t mask = 0, write = 0, delay = 1;
        float g = 0.7f;
    };

    void control() noexcept; // every kStep samples: glide, coefficients
    void updateLineFilters() noexcept;
    static float readCubic(const Line& l, float delay) noexcept;

    static constexpr int kStep = 32;
    double fs_ = 48000.0;
    ReverbParams target_, current_;
    bool prepared_ = false;
    int count_ = 0;

    // Pre-delay + early reflection line (mono, filtered input).
    std::vector<float> pre_;
    std::uint32_t preMask_ = 0, preWrite_ = 0;
    Biquad lowCut_, highCut_;
    float lowCutApplied_ = 0.0f, highCutApplied_ = 0.0f;

    std::array<Allpass, 4> diffusers_;
    std::array<Line, kLines> lines_;
    float sizeScale_ = 1.0f, sizeStep_ = 0.0f;   // delay scale and its maximum change per sample
    float preDelay_ = 0.0f;                       // samples, gliding
    float modDepth_ = 0.0f;                       // samples
    float tankGain_ = 1.0f;

    // Levels, smoothed per sample.
    float wet_ = 0.0f, dry_ = 1.0f, early_ = 0.0f, width_ = 1.0f, levelCoef_ = 0.0f;
    float controlCoef_ = 0.0f;
};

} // namespace ezm::fx
