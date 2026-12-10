// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#include "Test.h"

#include "VoiceStripDsp.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <numbers>
#include <vector>

using namespace ezm::fx;

namespace {

constexpr double kFs = 48000.0;

double rms(const std::vector<float>& x, std::size_t from, std::size_t to)
{
    double e = 0;
    for (std::size_t i = from; i < to; ++i) e += double(x[i]) * x[i];
    return std::sqrt(e / double(to - from));
}

std::vector<float> run(VoiceStrip& fx, std::vector<float> x)
{
    for (std::size_t i = 0; i < x.size(); i += 64) {
        float* ch[] = { x.data() + i };
        fx.process(ch, static_cast<int>(std::min<std::size_t>(64, x.size() - i)));
    }
    return x;
}

// Voice-like bursts (harmonic, syllables) with pauses, over steady fan-like noise.
struct Signal { std::vector<float> voice, noise; };
Signal makeSignal(double seconds)
{
    Signal s;
    const auto n = static_cast<std::size_t>(seconds * kFs);
    s.voice.resize(n);
    s.noise.resize(n);
    double phase = 0.0, lp = 0.0;
    std::uint32_t rng = 5;
    for (std::size_t i = 0; i < n; ++i) {
        const double t = double(i) / kFs;
        const bool talking = std::fmod(t, 2.0) < 1.2;
        const double env = talking ? std::pow(std::sin(std::numbers::pi * std::fmod(t * 4.0, 1.0)), 2.0) : 0.0;
        phase += 130.0 / kFs;
        double v = 0;
        for (int h = 1; h < 40; ++h) v += std::sin(2 * std::numbers::pi * h * phase) / h;
        s.voice[i] = static_cast<float>(0.15 * env * v);
        rng = rng * 1664525u + 1013904223u;
        const double white = (rng >> 8) / double(1 << 24) - 0.5;
        lp += 0.05 * (white - lp);
        s.noise[i] = static_cast<float>(0.01 * (lp * 6.0 + white * 0.4));
    }
    return s;
}

} // namespace

TEST_CASE("voice strip: live denoiser delay is the reported latency")
{
    // Irregular clicks over a faint floor: the clicks stand far above the learned noise,
    // pass, and line up at exactly latency() samples.
    SpectralDenoiser d;
    d.prepare(kFs);
    std::vector<float> in(96000, 0.0f), out(96000);
    std::uint32_t rng = 3;
    for (std::size_t i = 0; i < in.size(); ++i) {
        rng = rng * 1664525u + 1013904223u;
        in[i] = static_cast<float>(1e-5 * ((rng >> 8) / double(1 << 24) - 0.5));
    }
    for (std::size_t i = 30000; i < 90000; i += 2000 + (i % 777)) in[i] = 0.5f;
    for (std::size_t i = 0; i < in.size(); ++i) out[i] = d.process(in[i]);
    double best = -1;
    int bestLag = 0;
    for (int lag = 0; lag < 1000; ++lag) {
        double c = 0;
        for (std::size_t i = 30000; i < 90000; ++i) c += out[i + static_cast<std::size_t>(lag)] * in[i];
        if (c > best) { best = c; bestLag = lag; }
    }
    std::cout << "    live denoiser: delay " << bestLag << " (reported " << SpectralDenoiser::latency() << ")\n";
    CHECK(bestLag == SpectralDenoiser::latency());
}

TEST_CASE("voice strip: live mode removes steady fan noise in pauses, keeps the voice")
{
    VoiceStrip fx;
    VoiceStripParams p;
    p.comp = 0.0f; // judge the cleaning stage alone
    p.deEss = 0.0f;
    p.bodyDb = p.presenceDb = p.airDb = 0.0f;
    fx.setParams(p);
    fx.prepare(kFs, 1);
    const auto sig = makeSignal(14.0);
    std::vector<float> mixed(sig.voice.size());
    for (std::size_t i = 0; i < mixed.size(); ++i) mixed[i] = sig.voice[i] + sig.noise[i];
    const auto out = run(fx, mixed);
    const auto L = static_cast<std::size_t>(fx.latencySamples());
    double nIn = 0, nOut = 0, vIn = 0, vOut = 0;
    for (int k = 3; k < 7; ++k) {
        const auto p0 = static_cast<std::size_t>((2.0 * k + 1.5) * kFs), p1 = static_cast<std::size_t>((2.0 * k + 1.9) * kFs);
        nIn += rms(mixed, p0, p1);
        nOut += rms(out, p0 + L, p1 + L);
        const auto v0 = static_cast<std::size_t>((2.0 * k + 0.1) * kFs), v1 = static_cast<std::size_t>((2.0 * k + 1.1) * kFs);
        vIn += rms(sig.voice, v0, v1);
        vOut += rms(out, v0 + L, v1 + L);
    }
    const double noiseDb = 20 * std::log10(nIn / std::max(nOut, 1e-12));
    const double voiceDb = 20 * std::log10(vOut / vIn);
    std::cout << "    live: noise in pauses -" << noiseDb << " dB, voice " << voiceDb << " dB\n";
    CHECK(noiseDb > 20.0);
    CHECK(voiceDb > -2.0);
}

TEST_CASE("voice strip: compressor evens out loud and soft, limiter holds -1 dBFS")
{
    VoiceStrip fx;
    VoiceStripParams p;
    p.gate = 0.0f;
    p.clean = 0.0f;
    p.comp = 0.8f;
    fx.setParams(p);
    fx.prepare(kFs, 1);
    std::vector<float> x(static_cast<std::size_t>(6 * kFs));
    for (std::size_t i = 0; i < x.size(); ++i) { // 1 s soft (-30 dBFS), 1 s loud (0 dBFS), repeated
        const double a = (i / 48000) % 2 ? 1.0 : 0.0316;
        x[i] = static_cast<float>(a * std::sin(2 * std::numbers::pi * 300.0 * i / kFs));
    }
    const auto out = run(fx, x);
    const double soft = rms(out, 4 * 48000 + 24000, 5 * 48000), loud = rms(out, 5 * 48000 + 24000, 6 * 48000);
    double peak = 0;
    for (float v : out) peak = std::max(peak, double(std::abs(v)));
    const double spreadIn = 30.0, spreadOut = 20 * std::log10(loud / soft);
    std::cout << "    comp: loud/soft " << spreadIn << " dB in -> " << spreadOut << " dB out, peak " << 20 * std::log10(peak) << " dBFS\n";
    CHECK(spreadOut < 18.0);
    CHECK(peak <= std::pow(10.0, -1.0 / 20.0) + 1e-4);
}

TEST_CASE("voice strip: de-esser tames sibilance, leaves the voice body")
{
    auto level = [](float deEss, double hz) {
        VoiceStrip fx;
        VoiceStripParams p;
        p.gate = p.clean = p.comp = 0.0f;
        p.bodyDb = p.presenceDb = p.airDb = 0.0f;
        p.deEss = deEss;
        fx.setParams(p);
        fx.prepare(kFs, 1);
        std::vector<float> x(48000);
        for (std::size_t i = 0; i < x.size(); ++i) x[i] = static_cast<float>(0.3 * std::sin(2 * std::numbers::pi * hz * i / kFs));
        const auto out = run(fx, x);
        return 20 * std::log10(rms(out, 24000, 48000));
    };
    const double sCut = level(0.0f, 7000) - level(1.0f, 7000);
    const double bodyCut = level(0.0f, 500) - level(1.0f, 500);
    std::cout << "    de-esser: 7 kHz -" << sCut << " dB, 500 Hz -" << bodyCut << " dB\n";
    CHECK(sCut > 6.0);
    CHECK(bodyCut < 1.0);
}
