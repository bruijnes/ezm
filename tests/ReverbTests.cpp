// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#include "Test.h"

#include "../plugins/reverb/ReverbDsp.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <limits>
#include <numbers>
#include <vector>

using namespace ezm::fx;

namespace {

constexpr double kFs = 48000.0;

// Wet only, flat filters: the reverb's own impulse response.
ReverbParams plainWet()
{
    ReverbParams p;
    p.wetDb = 0.0f;
    p.dry = false;
    p.preDelayMs = 0.0f;
    p.early = 0.0f;
    p.lowCutHz = 20.0f;
    p.highCutHz = 20000.0f;
    return p;
}

struct Stereo
{
    std::vector<float> l, r;
};

// Runs `in` through a fresh reverb in blocks of 128.
Stereo render(const ReverbParams& p, const std::vector<float>& in, double fs = kFs)
{
    Reverb reverb;
    reverb.setParams(p);
    reverb.prepare(fs);
    Stereo out{ in, in };
    for (std::size_t at = 0; at < in.size(); at += 128) {
        const int n = static_cast<int>(std::min<std::size_t>(128, in.size() - at));
        float* ch[] = { out.l.data() + at, out.r.data() + at };
        reverb.process(ch, 2, n);
    }
    return out;
}

std::vector<float> impulse(std::size_t length)
{
    std::vector<float> x(length, 0.0f);
    x[0] = 1.0f;
    return x;
}

// Decay time of `ir` in the band lo .. hi Hz: Schroeder backward integration, the slope
// between -5 and -25 dB (T20) extended to 60 dB.
double measureRt60(const std::vector<float>& ir, double lo, double hi)
{
    auto band = ir;
    for (auto f : { Biquad::highpass(kFs, lo), Biquad::highpass(kFs, lo), Biquad::lowpass(kFs, hi), Biquad::lowpass(kFs, hi) })
        for (auto& v : band) v = f.process(v);
    std::vector<double> energy(band.size());
    double sum = 0.0;
    for (std::size_t i = band.size(); i-- > 0;) energy[i] = (sum += static_cast<double>(band[i]) * band[i]);
    auto timeAt = [&](double db) {
        for (std::size_t i = 0; i < energy.size(); ++i)
            if (10.0 * std::log10(energy[i] / energy[0]) <= db) return static_cast<double>(i) / kFs;
        return 0.0;
    };
    return 3.0 * (timeAt(-25.0) - timeAt(-5.0));
}

double rms(const float* x, std::size_t n)
{
    double s = 0.0;
    for (std::size_t i = 0; i < n; ++i) s += static_cast<double>(x[i]) * x[i];
    return std::sqrt(s / static_cast<double>(n));
}

} // namespace

TEST_CASE("reverb: decays at the set RT60, per band")
{
    for (const float decay : { 0.6f, 2.0f, 5.0f }) {
        auto p = plainWet();
        p.decayS = decay;
        p.hfDecay = 0.4f;
        p.dampHz = 2000.0f;
        const auto ir = render(p, impulse(static_cast<std::size_t>(kFs * (1.0 + 2.5 * decay))));
        Reverb designed;
        designed.setParams(p);
        designed.prepare(kFs);
        for (const auto& [lo, hi] : { std::pair{ 250.0, 500.0 }, std::pair{ 8000.0, 12000.0 } }) {
            const double expected = designed.designedDecaySeconds(std::sqrt(lo * hi));
            const double measured = measureRt60(ir.l, lo, hi);
            std::cout << "    decay " << decay << " s, " << lo << ".." << hi << " Hz: designed " << expected << " s, measured "
                      << measured << " s\n";
            // High band: the modulated lines' interpolation takes a little more treble per
            // pass than the shelf alone, most audible in long decays.
            CHECK(std::abs(measured - expected) < (lo < 1000.0 ? 0.1 : 0.2) * expected);
        }
        // Low band at the set decay; the high band at about decay x HF decay.
        CHECK(std::abs(designed.designedDecaySeconds(350.0) - decay) < 0.1 * decay);
        CHECK(designed.designedDecaySeconds(10000.0) < 0.55 * decay);
    }
}

TEST_CASE("reverb: wet off gives the dry input exactly, wet only removes it")
{
    std::vector<float> in(48000);
    std::uint32_t seed = 1;
    for (auto& v : in) v = static_cast<float>((seed = seed * 1664525u + 1013904223u) >> 8) / 16777216.0f - 0.5f;
    ReverbParams p;
    p.wetDb = Reverb::kWetOffDb;
    p.dry = true;
    const auto out = render(p, in);
    CHECK(out.l == in);
    CHECK(out.r == in);

    // Mono: the same.
    Reverb mono;
    mono.setParams(p);
    mono.prepare(kFs);
    auto x = in;
    float* ch[] = { x.data() };
    mono.process(ch, 1, 4800);
    CHECK(std::equal(x.begin(), x.begin() + 4800, in.begin()));

    // Dry off and wet off: silence.
    p.dry = false;
    const auto none = render(p, in);
    CHECK(rms(none.l.data(), none.l.size()) == 0.0);
}

TEST_CASE("reverb: stereo output is decorrelated, width 0 is mono")
{
    auto p = plainWet();
    p.decayS = 2.0f;
    auto corr = [](const Stereo& s) {
        double lr = 0, ll = 0, rr = 0;
        for (std::size_t i = 2400; i < s.l.size(); ++i) { // after 50 ms
            lr += static_cast<double>(s.l[i]) * s.r[i];
            ll += static_cast<double>(s.l[i]) * s.l[i];
            rr += static_cast<double>(s.r[i]) * s.r[i];
        }
        return lr / std::sqrt(ll * rr);
    };
    const auto wide = render(p, impulse(96000));
    std::cout << "    L/R correlation, width 100 %: " << corr(wide) << "\n";
    CHECK(std::abs(corr(wide)) < 0.15);
    p.width = 0.0f;
    const auto narrow = render(p, impulse(96000));
    CHECK(corr(narrow) > 0.999);
}

TEST_CASE("reverb: stable, finite and DC free at extreme settings")
{
    for (const float size : { 0.0f, 1.0f })
        for (const float decay : { 0.3f, 8.0f }) {
            ReverbParams p;
            p.wetDb = 6.0f;
            p.dry = false;
            p.size = size;
            p.decayS = decay;
            p.hfDecay = 1.0f;
            p.dampHz = 16000.0f;
            p.preDelayMs = 100.0f;
            p.early = 1.0f;
            p.lowCutHz = 20.0f;
            p.highCutHz = 20000.0f;
            p.modulation = 1.0f;
            // A DC step plus full-scale noise for 2 s, then 25 s of silence.
            std::vector<float> in(static_cast<std::size_t>(kFs * 27.0), 0.0f);
            std::uint32_t seed = 7;
            for (std::size_t i = 0; i < static_cast<std::size_t>(2.0 * kFs); ++i)
                in[i] = 0.5f + 0.5f * (static_cast<float>((seed = seed * 1664525u + 1013904223u) >> 8) / 8388608.0f - 1.0f);
            const auto out = render(p, in);
            bool finite = true;
            float peak = 0.0f;
            for (float v : out.l) {
                finite = finite && std::isfinite(v);
                peak = std::max(peak, std::abs(v));
            }
            double mean = 0.0;
            for (std::size_t i = 4800; i < static_cast<std::size_t>(2.0 * kFs); ++i) mean += out.l[i];
            mean /= 2.0 * kFs - 4800;
            const double tail = rms(out.l.data() + out.l.size() - 4800, 4800);
            std::cout << "    size " << size << ", decay " << decay << " s: peak " << peak << ", DC " << mean << ", tail rms " << tail << "\n";
            CHECK(finite);
            CHECK(peak < 8.0f);
            CHECK(std::abs(mean) < 1e-3);
            CHECK(tail < 1e-5); // 25 s of silence is > 3 decay times even at 8 s
        }
}

TEST_CASE("reverb: parameter changes do not click")
{
    // A 200 Hz tone through the reverb (insert use); every 0.5 s all parameters jump.
    // A click is a jump in the output's second difference far above what the tone and
    // its reverb give in steady state.
    std::vector<ReverbParams> settings(5);
    settings[1].size = 1.0f, settings[1].preDelayMs = 100.0f, settings[1].decayS = 8.0f, settings[1].wetDb = 6.0f;
    settings[2].size = 0.0f, settings[2].preDelayMs = 0.0f, settings[2].decayS = 0.3f, settings[2].lowCutHz = 1000.0f,
    settings[2].highCutHz = 1000.0f, settings[2].dry = false;
    settings[3].wetDb = Reverb::kWetOffDb, settings[3].width = 0.0f, settings[3].early = 1.0f, settings[3].modulation = 1.0f;
    settings[4].wetDb = 0.0f, settings[4].dampHz = 1000.0f, settings[4].hfDecay = 0.1f;

    Reverb reverb;
    reverb.setParams(settings[0]);
    reverb.prepare(kFs);
    const auto block = static_cast<std::size_t>(kFs / 2);
    std::vector<float> l(block * settings.size()), r;
    for (std::size_t i = 0; i < l.size(); ++i) l[i] = static_cast<float>(0.3 * std::sin(2.0 * std::numbers::pi * 200.0 * i / kFs));
    r = l;
    for (std::size_t s = 0; s < settings.size(); ++s) {
        reverb.setParams(settings[s]);
        for (std::size_t at = s * block; at < (s + 1) * block; at += 64) {
            float* ch[] = { l.data() + at, r.data() + at };
            reverb.process(ch, 2, 64);
        }
    }
    // Second difference of a 0.3 sine at 200 Hz: 0.3 * w^2 ~ 0.0021. Allow a margin for
    // the reverb's own content, far below a click (a step of 0.01 gives 0.01).
    float worst = 0.0f;
    for (std::size_t i = block; i < l.size(); ++i)
        for (const auto* x : { &l, &r })
            worst = std::max(worst, std::abs((*x)[i] - 2.0f * (*x)[i - 1] + (*x)[i - 2]));
    std::cout << "    largest second difference after parameter jumps: " << worst << "\n";
    CHECK(worst < 0.01f);
}

TEST_CASE("reverb: CPU per 128-sample block")
{
    Reverb reverb;
    reverb.setParams(ReverbParams{});
    reverb.prepare(kFs);
    std::vector<float> l(128), r(128);
    std::uint32_t seed = 3;
    const int blocks = 4000;
    const auto start = std::chrono::steady_clock::now();
    for (int b = 0; b < blocks; ++b) {
        for (std::size_t i = 0; i < 128; ++i) l[i] = r[i] = static_cast<float>((seed = seed * 1664525u + 1013904223u) >> 8) / 16777216.0f - 0.5f;
        float* ch[] = { l.data(), r.data() };
        reverb.process(ch, 2, 128);
    }
    const double us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - start).count() / blocks;
    std::cout << "    " << us << " us per 128-sample stereo block at 48 kHz (budget 2667 us)\n";
#ifdef NDEBUG // an optimised build: a debug build is many times slower
    CHECK(us < 400.0);
#endif
}

TEST_CASE("reverb: wet level, steady noise in")
{
    // Report how loud the reverb is at wet 0 dB for the presets' decay range.
    std::vector<float> in(static_cast<std::size_t>(kFs * 6.0));
    std::uint32_t seed = 11;
    for (auto& v : in) v = static_cast<float>((seed = seed * 1664525u + 1013904223u) >> 8) / 16777216.0f - 0.5f;
    const double inRms = rms(in.data(), in.size());
    for (const float decay : { 0.7f, 1.6f, 5.5f }) {
        auto p = plainWet();
        p.decayS = decay;
        const auto out = render(p, in);
        const double level = 20.0 * std::log10(rms(out.l.data() + 4 * 48000, 96000) / inRms);
        std::cout << "    decay " << decay << " s: reverb " << level << " dB re input\n";
        CHECK(level > -12.0 && level < 6.0);
    }
}

TEST_CASE("reverb: a NaN in the input does not poison the reverb or the dry signal")
{
    auto p = plainWet();
    p.dry = true;
    std::vector<float> in(48000, 0.1f);
    in[1000] = std::numeric_limits<float>::quiet_NaN();
    in[2000] = std::numeric_limits<float>::infinity();
    const auto out = render(p, in);
    bool finite = true;
    for (std::size_t i = 2001; i < out.l.size(); ++i) finite = finite && std::isfinite(out.l[i]) && std::isfinite(out.r[i]);
    CHECK(finite);
    // Wet off: the input as it came, NaN included; the samples after it untouched.
    p.wetDb = Reverb::kWetOffDb;
    const auto off = render(p, in);
    CHECK(std::isnan(off.l[1000]));
    CHECK(std::equal(off.l.begin() + 2001, off.l.end(), in.begin() + 2001));
}
