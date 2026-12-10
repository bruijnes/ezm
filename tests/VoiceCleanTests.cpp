// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#include "Test.h"

#include "VoiceCleanDsp.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <numbers>
#include <vector>

using namespace ezm::fx;

namespace {

constexpr double kFs = 48000.0;

// Speech-like test signal: voiced "syllables" (harmonics, vibrato, 4 Hz syllable envelope)
// with pauses, plus fan-like noise (broadband, low-heavy, with a 40 Hz blade throb).
struct Signal
{
    std::vector<float> voice, noise;
};

Signal makeSignal(double seconds)
{
    Signal s;
    const auto n = static_cast<std::size_t>(seconds * kFs);
    s.voice.resize(n);
    s.noise.resize(n);
    double phase = 0.0, lp = 0.0;
    std::uint32_t rng = 99;
    for (std::size_t i = 0; i < n; ++i) {
        const double t = double(i) / kFs;
        const bool talking = std::fmod(t, 2.0) < 1.2; // 1.2 s talking, 0.8 s pause
        const double syllable = talking ? std::pow(std::sin(std::numbers::pi * std::fmod(t * 4.0, 1.0)), 2.0) : 0.0;
        phase += 130.0 * (1.0 + 0.03 * std::sin(2 * std::numbers::pi * 3.0 * t)) / kFs;
        double v = 0.0;
        for (int h = 1; h < 40; ++h)
            v += std::sin(2 * std::numbers::pi * h * phase) / h * (h >= 4 && h <= 9 ? 2.0 : 1.0); // formant-ish
        s.voice[i] = static_cast<float>(0.12 * syllable * v);
        rng = rng * 1664525u + 1013904223u;
        const double white = (rng >> 8) / double(1 << 24) - 0.5;
        lp += 0.05 * (white - lp); // low-heavy
        s.noise[i] = static_cast<float>(0.02 * (lp * 6.0 + white * 0.4) * (1.0 + 0.3 * std::sin(2 * std::numbers::pi * 40.0 * t)));
    }
    return s;
}

double rms(const std::vector<float>& x, std::size_t from, std::size_t to)
{
    double e = 0;
    for (std::size_t i = from; i < to; ++i) e += double(x[i]) * x[i];
    return std::sqrt(e / double(to - from));
}

std::vector<float> run(VoiceClean& fx, std::vector<float> x)
{
    for (std::size_t i = 0; i < x.size(); i += 256) {
        float* ch[] = { x.data() + i };
        fx.process(ch, static_cast<int>(std::min<std::size_t>(256, x.size() - i)));
    }
    return x;
}

} // namespace

TEST_CASE("voice clean: the dry path is delayed by exactly the reported latency")
{
    // With amount 0 the output must be the input delayed by latencySamples(), so a
    // partial amount mixes two aligned signals (no comb filtering).
    VoiceClean fx;
    VoiceCleanParams p;
    p.amount = 0.0f;
    p.gate = 0.0f;
    p.lowCutHz = 20.0f;
    fx.setParams(p);
    fx.prepare(kFs, 1);
    const auto sig = makeSignal(2.0);
    const auto out = run(fx, sig.voice);
    double best = -1, bestLag = 0;
    for (int lag = 0; lag < 2000; ++lag) {
        double c = 0;
        for (std::size_t i = 20000; i < 60000; ++i) c += out[i + lag] * sig.voice[i];
        if (c > best) { best = c; bestLag = lag; }
    }
    std::cout << "    dry path delay " << bestLag << " samples, reported " << fx.latencySamples() << "\n";
    CHECK(bestLag == fx.latencySamples());
}

TEST_CASE("voice clean: the denoised path is aligned with the dry path")
{
    VoiceClean fx;
    VoiceCleanParams p;
    p.gate = 0.0f;
    p.lowCutHz = 20.0f;
    fx.setParams(p);
    fx.prepare(kFs, 1);
    const auto sig = makeSignal(4.0);
    const auto out = run(fx, sig.voice);
    double best = -1, bestLag = 0;
    for (int lag = 0; lag < 2000; ++lag) {
        double c = 0;
        for (std::size_t i = 40000; i < 150000; ++i) c += out[i + lag] * sig.voice[i];
        if (c > best) { best = c; bestLag = lag; }
    }
    std::cout << "    denoised path delay " << bestLag << " samples\n";
    // RNNoise reshapes the spectrum, which moves the correlation peak by a sample or three
    // (it differs per compiler); 4 samples (0.08 ms) is far below any audible comb effect.
    CHECK(std::abs(bestLag - fx.latencySamples()) <= 4);
}

TEST_CASE("voice clean: fan noise alone is removed")
{
    // RNNoise judges real speech; a synthetic tone is no fair stand-in for a voice, so the
    // voice side is checked on real recordings outside the unit tests. Noise alone must go.
    VoiceClean fx;
    fx.setParams({});
    fx.prepare(kFs, 1);
    const auto sig = makeSignal(8.0);
    const auto out = run(fx, sig.noise);
    const auto from = static_cast<std::size_t>(3 * kFs), to = sig.noise.size() - 2000;
    const double reductionDb = 20 * std::log10(rms(sig.noise, from, to) / std::max(rms(out, from, to), 1e-12));
    std::cout << "    fan noise reduced by " << reductionDb << " dB\n";
    CHECK(reductionDb > 20.0);
}

TEST_CASE("voice clean: other sample rates pass through untouched")
{
    VoiceClean fx;
    fx.prepare(44100.0, 1);
    std::vector<float> x(1000, 0.25f);
    float* ch[] = { x.data() };
    fx.process(ch, 1000);
    CHECK(!fx.active());
    CHECK(x[500] == 0.25f);
}
