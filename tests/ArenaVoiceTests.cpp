// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#include "Test.h"

#include "../plugins/arena-voice/ArenaVoiceDsp.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <numbers>
#include <vector>

using namespace ezm::fx;

namespace {

// Energy of `x` at `hz` (Goertzel), normalised.
double toneLevel(const std::vector<float>& x, double hz, double fs)
{
    const double w = 2.0 * std::numbers::pi * hz / fs, c = 2.0 * std::cos(w);
    double s1 = 0, s2 = 0;
    for (float v : x) {
        const double s0 = v + c * s1 - s2;
        s2 = s1;
        s1 = s0;
    }
    return std::sqrt(s1 * s1 + s2 * s2 - c * s1 * s2) / x.size();
}

} // namespace

TEST_CASE("arena voice: pitch shifter moves a tone down by the ratio")
{
    constexpr double fs = 48000.0;
    PitchShifter shifter;
    shifter.prepare(fs, 45.0);
    shifter.setRatio(std::pow(2.0f, -5.0f / 12.0f));
    std::vector<float> out;
    for (int i = 0; i < 96000; ++i) {
        const float y = shifter.process(static_cast<float>(0.5 * std::sin(2 * std::numbers::pi * 440.0 * i / fs)));
        if (i >= 48000) out.push_back(y);
    }
    const double shifted = 440.0 * std::pow(2.0, -5.0 / 12.0); // ~329.6 Hz
    std::cout << "    440 Hz -5 st: level at " << shifted << " Hz " << toneLevel(out, shifted, fs) << ", at 440 Hz "
              << toneLevel(out, 440.0, fs) << "\n";
    CHECK(toneLevel(out, shifted, fs) > 10.0 * toneLevel(out, 440.0, fs));
}

TEST_CASE("arena voice: whole chain is stable, bounded and decays to silence")
{
    constexpr double fs = 48000.0;
    ArenaVoice fx;
    fx.prepare(fs, 512);
    ArenaVoiceParams p;
    p.grit = 1.0f;
    p.echo = 1.0f;
    p.space = 1.0f;
    p.sub = 1.0f;
    fx.setParams(p);
    std::vector<float> in(512), l(512), r(512);
    float peak = 0.0f, tail = 0.0f;
    std::uint32_t rng = 1;
    for (int block = 0; block < 94 * 20; ++block) { // 20 s: 4 s loud noise "speech", then silence
        for (auto& v : in) {
            rng = rng * 1664525u + 1013904223u;
            v = block < 94 * 4 ? ((rng >> 8) / float(1 << 24) - 0.5f) * 1.8f : 0.0f;
        }
        fx.process(in.data(), l.data(), r.data(), 512);
        for (int i = 0; i < 512; ++i) {
            CHECK(std::isfinite(l[i]) && std::isfinite(r[i]));
            peak = std::max({ peak, std::abs(l[i]), std::abs(r[i]) });
            if (block >= 94 * 19) tail = std::max({ tail, std::abs(l[i]), std::abs(r[i]) });
        }
    }
    std::cout << "    chain: peak " << peak << ", tail after 15 s silence " << tail << "\n";
    CHECK(peak < 1.2f);   // soft ceiling
    CHECK(tail < 1e-3f);  // echo and reverb die away
}

TEST_CASE("arena voice: no flutter (volume pumping) on a voice-like vowel")
{
    // Plain two-head shifters pump ~5 dB at ~11 Hz ("fan blades"); the phase-aligned
    // heads must keep the envelope steady.
    constexpr double fs = 48000.0;
    for (const double f0 : { 110.0, 150.0 }) {
        PitchShifter shifter;
        shifter.prepare(fs, 45.0);
        shifter.setRatio(std::pow(2.0f, -5.0f / 12.0f));
        std::vector<float> out;
        double phase = 0.0;
        for (int i = 0; i < 6 * 48000; ++i) {
            phase += f0 * (1.0 + 0.004 * std::sin(2 * std::numbers::pi * 5.0 * i / fs)) / fs;
            double x = 0.0;
            for (int h = 1; h < 30; ++h) x += std::sin(2 * std::numbers::pi * h * phase) / h;
            const float y = shifter.process(static_cast<float>(0.1 * x));
            if (i > 48000) out.push_back(y);
        }
        std::vector<double> env; // 25 ms frames
        for (std::size_t i = 0; i + 1200 <= out.size(); i += 1200) {
            double e = 0;
            for (int k = 0; k < 1200; ++k) e += out[i + k] * out[i + k];
            env.push_back(10.0 * std::log10(e / 1200 + 1e-20));
        }
        std::sort(env.begin(), env.end());
        const double spread = env[env.size() * 95 / 100] - env[env.size() * 5 / 100];
        std::cout << "    " << f0 << " Hz vowel, -5 st: envelope spread " << spread << " dB\n";
        CHECK(spread < 1.5);
    }
}

TEST_CASE("arena voice: no flutter on noise and breath either")
{
    // Nothing to align in noise: the crossfade must then keep the power constant instead.
    constexpr double fs = 48000.0;
    const float ratio = std::pow(2.0f, -5.0f / 12.0f);
    PitchShifter shifter;
    shifter.prepare(fs, 45.0);
    shifter.setRatio(ratio);
    std::vector<double> env; // power per 5 ms
    std::uint32_t rng = 7;
    double acc = 0;
    for (int i = 0; i < 20 * 48000; ++i) {
        rng = rng * 1664525u + 1013904223u;
        const float y = shifter.process(((rng >> 8) / float(1 << 24) - 0.5f) * 0.1f);
        acc += y * y;
        if (i % 240 == 239) {
            if (i > 48000) env.push_back(acc / 240);
            acc = 0;
        }
    }
    double mean = 0;
    for (double v : env) mean += v;
    mean /= env.size();
    const double headRate = 2.0 * (1.0 - ratio) / 0.045; // Hz
    double re = 0, im = 0;
    for (std::size_t i = 0; i < env.size(); ++i) {
        re += (env[i] / mean - 1) * std::cos(2 * std::numbers::pi * headRate * i / 200.0);
        im -= (env[i] / mean - 1) * std::sin(2 * std::numbers::pi * headRate * i / 200.0);
    }
    const double ripple = 2.0 * std::sqrt(re * re + im * im) / env.size();
    std::cout << "    noise: power ripple at " << headRate << " Hz = " << ripple * 100 << " %\n";
    CHECK(ripple < 0.02); // was ~33 % with a fixed sin^2 crossfade
}

namespace {

// Speech-like test signal: a 110 Hz voice with harmonics in 250 ms syllables (150 ms
// gaps), and a 1 s pause every 3 s. `rmsDb`: level while a syllable sounds.
struct Speech
{
    std::vector<float> signal;
    std::vector<bool> voiced;
};

Speech makeSpeech(double fs, double seconds, double rmsDb)
{
    Speech s;
    const auto n = static_cast<std::size_t>(fs * seconds);
    s.signal.resize(n);
    s.voiced.resize(n);
    double norm = 0;
    for (int k = 1; k <= 12; ++k) norm += 0.5 / (k * k);
    const double amp = std::pow(10.0, rmsDb / 20.0) / std::sqrt(norm);
    for (std::size_t i = 0; i < n; ++i) {
        const double t = static_cast<double>(i) / fs;
        const double inCycle = std::fmod(t, 3.0);
        const double inSyllable = std::fmod(inCycle, 0.4);
        const bool on = inCycle < 2.0 && inSyllable < 0.25;
        double v = 0;
        if (on) {
            const double env = std::sin(std::numbers::pi * inSyllable / 0.25);
            for (int k = 1; k <= 12; ++k) v += std::sin(2 * std::numbers::pi * 110.0 * k * t) / k;
            v *= amp * std::min(1.0, 3.0 * env);
        }
        s.signal[i] = static_cast<float>(v);
        s.voiced[i] = on && inSyllable > 0.04 && inSyllable < 0.21;
    }
    return s;
}

struct ArenaRun
{
    double inDb = 0, outDb = 0, tailDb = 0;
};

ArenaRun runArena(ArenaVoice& fx, const Speech& sp, double fs, double measureFrom)
{
    std::vector<float> l(sp.signal.size()), r(sp.signal.size());
    for (std::size_t i = 0; i < sp.signal.size(); i += 256) {
        const int n = static_cast<int>(std::min<std::size_t>(256, sp.signal.size() - i));
        fx.process(sp.signal.data() + i, l.data() + i, r.data() + i, n);
    }
    double in = 0, out = 0, tail = 0;
    std::size_t nv = 0, nt = 0;
    for (std::size_t i = static_cast<std::size_t>(measureFrom * fs); i < sp.signal.size(); ++i) {
        const double t = std::fmod(static_cast<double>(i) / fs, 3.0);
        if (sp.voiced[i]) {
            in += sp.signal[i] * sp.signal[i];
            out += 0.5 * (l[i] * l[i] + r[i] * r[i]);
            ++nv;
        } else if (t > 2.2 && t < 2.9) { // the pause, 200 ms after the last syllable: reverb and echo tails
            tail += 0.5 * (l[i] * l[i] + r[i] * r[i]);
            ++nt;
        }
    }
    auto db = [](double p, std::size_t n) { return 10.0 * std::log10(p / std::max<std::size_t>(n, 1) + 1e-20); };
    return { db(in, nv), db(out, nv), db(tail, nt) };
}

} // namespace

TEST_CASE("arena voice: as loud as the input (level matched), at any mic level")
{
    constexpr double fs = 48000.0;
    for (double level : { -18.0, -36.0 }) {
        ArenaVoice fx;
        fx.prepare(fs, 256);
        fx.setParams({});
        const auto r = runArena(fx, makeSpeech(fs, 15.0, level), fs, 6.0);
        std::cout << "    input " << r.inDb << " dB -> output " << r.outDb << " dB (match gain " << fx.levelMatchDb()
                  << " dB), tail " << r.tailDb - r.outDb << " dB below the voice\n";
        CHECK_NEAR(r.outDb, r.inDb, 2.0);
    }
}

TEST_CASE("arena voice: echo and reverb duck under the voice and bloom in the pauses")
{
    constexpr double fs = 48000.0;
    ArenaVoice fx;
    fx.prepare(fs, 256);
    fx.setParams({});
    const auto sp = makeSpeech(fs, 6.0, -24.0);
    std::vector<float> l(256), r(256);
    double duckInWord = 0, duckInPause = 0;
    for (std::size_t i = 0; i + 256 <= sp.signal.size(); i += 256) {
        fx.process(sp.signal.data() + i, l.data(), r.data(), 256);
        const double t = static_cast<double>(i + 256) / fs;
        if (t > 3.0 + 1.2 && t < 3.0 + 1.25) duckInWord = fx.duckDb(); // inside a syllable (t mod 0.4 ~ 0.0-0.25)
        if (t > 3.0 + 2.8 && t < 3.0 + 2.85) duckInPause = fx.duckDb(); // 600 ms into the pause
    }
    std::cout << "    duck: " << duckInWord << " dB in a word, " << duckInPause << " dB in the pause\n";
    CHECK(duckInWord > 6.0);
    CHECK(duckInPause < 1.0);
}

TEST_CASE("arena voice: the default tail stays well below the voice")
{
    constexpr double fs = 48000.0;
    ArenaVoice fx;
    fx.prepare(fs, 256);
    fx.setParams({});
    const auto r = runArena(fx, makeSpeech(fs, 15.0, -24.0), fs, 6.0);
    std::cout << "    defaults: tail " << r.tailDb - r.outDb << " dB relative to the voice\n";
    CHECK(r.tailDb - r.outDb < -12.0);
}

TEST_CASE("arena voice: auto depth puts any voice on the target pitch")
{
    constexpr double fs = 48000.0;
    for (double voiceHz : { 85.0, 105.0, 130.0 }) {
        ArenaVoice fx;
        fx.prepare(fs, 256);
        fx.setParams({}); // auto depth, target 66 Hz
        // A voice with harmonics, in syllables, for 6 s.
        std::vector<float> in(256), l(256), r(256);
        double phase = 0.0;
        for (int b = 0; b < static_cast<int>(6.0 * fs / 256); ++b) {
            for (int i = 0; i < 256; ++i) {
                const double t = (b * 256 + i) / fs;
                const double env = std::fmod(t, 0.4) < 0.25 ? 1.0 : 0.0;
                phase += 2.0 * std::numbers::pi * voiceHz / fs;
                double v = 0.0;
                for (int k = 1; k <= 10; ++k) v += std::sin(k * phase) / k;
                in[static_cast<std::size_t>(i)] = static_cast<float>(0.1 * env * v);
            }
            fx.process(in.data(), l.data(), r.data(), 256);
        }
        const double landed = voiceHz * std::pow(2.0, fx.currentSemitones() / 12.0);
        std::cout << "    " << voiceHz << " Hz voice: tracked " << fx.trackedPitchHz() << " Hz, shift "
                  << fx.currentSemitones() << " st -> " << landed << " Hz\n";
        CHECK_NEAR(fx.trackedPitchHz(), voiceHz, voiceHz * 0.03);
        CHECK_NEAR(landed, 66.0, 66.0 * 0.03);
    }
}
