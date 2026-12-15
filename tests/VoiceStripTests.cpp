// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#include "Test.h"

#include "VoiceStripDsp.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <numbers>
#include <vector>

#if defined(__SSE__) || defined(_M_X64)
#include <xmmintrin.h>
#endif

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

namespace {

double dbOf(double v) { return 20 * std::log10(std::max(v, 1e-12)); }

// Speech-like: utterances of syllables (harmonic voice with a moving pitch, fast onsets,
// short gaps between syllables, a quieter word ending), 1.6 s each, 1.4 s pauses. Peak
// at peakDb dBFS. starts: where each utterance begins.
struct Speech { std::vector<float> x; std::vector<std::size_t> starts; std::size_t length = 0; };
Speech makeSpeech(double seconds, double peakDb, double f0, std::uint32_t seed)
{
    Speech s;
    const auto n = static_cast<std::size_t>(seconds * kFs);
    std::vector<double> env(n, 0.0);
    std::uint32_t rng = seed;
    auto uniform = [&rng](double a, double b) {
        rng = rng * 1664525u + 1013904223u;
        return a + (b - a) * (rng >> 8) / double(1 << 24);
    };
    s.length = static_cast<std::size_t>(1.6 * kFs);
    for (std::size_t u = static_cast<std::size_t>(0.5 * kFs); u + s.length < n; u += static_cast<std::size_t>(3.0 * kFs)) {
        s.starts.push_back(u);
        std::size_t t = u;
        while (t < u + s.length) {
            const auto len = static_cast<std::size_t>(uniform(0.12, 0.25) * kFs);
            const bool last = t + len + static_cast<std::size_t>(0.25 * kFs) >= u + s.length;
            const double level = last ? 0.3 : uniform(0.6, 1.0); // word ending ~10 dB down
            const double att = 0.008 * kFs, rel = 0.04 * kFs;
            for (std::size_t k = 0; k < len && t + k < u + s.length; ++k) {
                double e = 1.0;
                if (k < att) e = 0.5 - 0.5 * std::cos(std::numbers::pi * k / att);
                else if (k > len - rel) e = 0.5 + 0.5 * std::cos(std::numbers::pi * (k - (len - rel)) / rel);
                env[t + k] = level * e;
            }
            t += len + static_cast<std::size_t>(uniform(0.02, 0.07) * kFs);
        }
    }
    s.x.resize(n);
    double phase = 0.0, peak = 0.0;
    for (std::size_t i = 0; i < n; ++i) {
        const double t = double(i) / kFs;
        phase += f0 * (1.0 + 0.12 * std::sin(2 * std::numbers::pi * 2.7 * t)) / kFs;
        double v = 0;
        for (int h = 1; h * f0 < 4000.0; ++h) v += std::sin(2 * std::numbers::pi * h * phase) / h;
        s.x[i] = static_cast<float>(env[i] * v);
        peak = std::max(peak, std::abs(v * env[i]));
    }
    const double scale = std::pow(10.0, peakDb / 20.0) / peak;
    for (float& v : s.x) v = static_cast<float>(v * scale);
    return s;
}

// Mechanical key clicks: 2 .. 5 ms broadband bursts with a sharp attack, ~6 per second.
std::vector<float> makeClicks(double seconds, double peakDb, std::uint32_t seed)
{
    std::vector<float> x(static_cast<std::size_t>(seconds * kFs), 0.0f);
    std::uint32_t rng = seed;
    auto uniform = [&rng](double a, double b) {
        rng = rng * 1664525u + 1013904223u;
        return a + (b - a) * (rng >> 8) / double(1 << 24);
    };
    const double peak = std::pow(10.0, peakDb / 20.0);
    for (auto t = static_cast<std::size_t>(0.05 * kFs); t + 512 < x.size(); t += static_cast<std::size_t>(uniform(0.1, 0.25) * kFs)) {
        const auto len = static_cast<std::size_t>(uniform(0.002, 0.005) * kFs);
        const double tone = uniform(1500.0, 4000.0);
        double maxAbs = 0;
        std::vector<double> b(len);
        for (std::size_t k = 0; k < len; ++k) {
            b[k] = uniform(-1.0, 1.0) * std::exp(-double(k) / (double(len) / 4.0))
                 + 0.5 * std::sin(2 * std::numbers::pi * tone * double(k) / kFs) * std::exp(-double(k) / (double(len) / 3.0));
            maxAbs = std::max(maxAbs, std::abs(b[k]));
        }
        for (std::size_t k = 0; k < len; ++k) x[t + k] += static_cast<float>(b[k] * peak / maxAbs);
    }
    return x;
}

// Runs the expander alone as the strip does: gain from the input, applied to the input
// delayed by the look-ahead. Returns the output (aligned with the input) and the gain.
struct GateRun { std::vector<float> y, gain; int opens = 0; double maxLevelDb = -200.0; };
GateRun runGate(const std::vector<float>& x, float thresholdDb = -32.0f, float depthDb = 22.5f)
{
    VoiceGate gate;
    gate.prepare(kFs, 1);
    gate.setParams(thresholdDb, depthDb);
    GateRun r;
    const auto L = static_cast<std::size_t>(VoiceStrip::kGateLookahead);
    r.y.assign(x.size(), 0.0f);
    r.gain.assign(x.size(), 1.0f);
    bool wasOpen = gate.isOpen();
    for (std::size_t i = 0; i < x.size(); ++i) {
        const float* ch[] = { x.data() };
        const float g = gate.process(ch, static_cast<int>(i));
        if (gate.isOpen() && !wasOpen) ++r.opens;
        if (i > 48000) r.maxLevelDb = std::max(r.maxLevelDb, double(gate.levelDb()));
        wasOpen = gate.isOpen();
        if (i >= L) { // the gain meets the sample that came in L samples earlier
            r.gain[i - L] = g;
            r.y[i - L] = x[i - L] * g;
        }
    }
    return r;
}

double attenuationDb(const std::vector<float>& in, const std::vector<float>& out, std::size_t from)
{
    const auto to = in.size() - static_cast<std::size_t>(VoiceStrip::kGateLookahead);
    return dbOf(rms(in, from, to)) - dbOf(rms(out, from, to));
}

} // namespace

TEST_CASE("voice strip: expander keeps headphone bleed and key clicks at -40 dBFS down")
{
    // Bleed: two other voices, continuous, peaks -40 dBFS. The expander starts open; judge
    // from 1 s on. Clicks at -40 (and -35 as margin) in silence.
    const auto a = makeSpeech(12.0, -40.0, 210.0, 11), b = makeSpeech(12.0, -40.0, 170.0, 12);
    std::vector<float> bleed(a.x.size());
    for (std::size_t i = 0; i < bleed.size(); ++i) bleed[i] = a.x[i] + b.x[(i + 30000) % b.x.size()];
    double peak = 0;
    for (float v : bleed) peak = std::max(peak, double(std::abs(v)));
    for (float& v : bleed) v = static_cast<float>(v * std::pow(10.0, -40.0 / 20.0) / peak);
    const auto r = runGate(bleed);
    const double bleedDb = attenuationDb(bleed, r.y, static_cast<std::size_t>(kFs));
    std::cout << "    expander: -40 dBFS bleed -" << bleedDb << " dB, opened " << r.opens << "x (detector max " << r.maxLevelDb << " dB)";
    CHECK(bleedDb >= 15.0);
    CHECK(r.opens == 0);
    for (int clickDb : { -40, -35, -30, -25 }) {
        const auto clicks = makeClicks(10.0, clickDb, 21);
        const auto c = runGate(clicks);
        const double att = attenuationDb(clicks, c.y, static_cast<std::size_t>(kFs));
        std::cout << "; clicks " << clickDb << " dBFS -" << att << " dB (" << c.opens << " opens, detector max " << c.maxLevelDb << ")";
        if (clickDb <= -35) CHECK(att >= 15.0);
    }
    std::cout << "\n";
}

TEST_CASE("voice strip: expander passes -19 dBFS speech whole, without chatter or clicks")
{
    // Speech with the bleed and the clicks underneath: the speech must come through
    // unchanged (onsets too), the expander must open once per utterance.
    const auto speech = makeSpeech(20.0, -19.0, 115.0, 31);
    const auto bleed = makeSpeech(20.0, -40.0, 200.0, 32);
    const auto clicks = makeClicks(20.0, -40.0, 33);
    std::vector<float> mix(speech.x.size());
    for (std::size_t i = 0; i < mix.size(); ++i) mix[i] = speech.x[i] + bleed.x[(i + 70000) % bleed.x.size()] + clicks[i];
    const auto r = runGate(mix);

    // The onset: the first 10 ms of each utterance, energy-weighted. A word that starts
    // softly (its first 10 ms ~7 dB under the speech peak) only opens the expander a few
    // ms in: the 5.3 ms look-ahead cannot cover all of that.
    double worstWhole = 0, worstOnset = 0, meanOnset = 0;
    for (std::size_t s : speech.starts) {
        // Energy-weighted loss over the utterance, and over its first 10 ms.
        auto loss = [&](std::size_t from, std::size_t to) {
            double e0 = 0, e1 = 0;
            for (std::size_t i = from; i < to; ++i) {
                e0 += double(speech.x[i]) * speech.x[i];
                e1 += double(speech.x[i]) * r.gain[i] * speech.x[i] * r.gain[i];
            }
            return 10 * std::log10(e0 / std::max(e1, 1e-30));
        };
        worstWhole = std::max(worstWhole, loss(s, s + speech.length));
        const double onset = loss(s, s + static_cast<std::size_t>(0.010 * kFs));
        worstOnset = std::max(worstOnset, onset);
        meanOnset += onset / double(speech.starts.size());
    }
    float maxStep = 0, maxJumpIn = 0, maxJumpOut = 0;
    for (std::size_t i = 1; i + 300 < mix.size(); ++i) {
        maxStep = std::max(maxStep, std::abs(r.gain[i] - r.gain[i - 1]));
        maxJumpIn = std::max(maxJumpIn, std::abs(mix[i] - mix[i - 1]));
        maxJumpOut = std::max(maxJumpOut, std::abs(r.y[i] - r.y[i - 1]));
    }
    std::cout << "    expander: speech -" << worstWhole << " dB (worst utterance), onsets (first 10 ms) -" << meanOnset
              << " dB mean, -" << worstOnset << " dB worst, " << r.opens << " opens for " << speech.starts.size() << " utterances, largest gain step "
              << maxStep << " per sample\n";
    CHECK(worstWhole < 0.5);
    CHECK(meanOnset < 1.0);
    CHECK(worstOnset < 2.5);
    CHECK(r.opens == static_cast<int>(speech.starts.size())); // once per utterance: no chatter
    CHECK(maxStep <= 1.0f / static_cast<float>(0.001 * kFs) + 1e-4f); // a ramp, never a step
    CHECK(maxJumpOut <= maxJumpIn);
}

TEST_CASE("voice strip: latency stays within the live budget and is reported")
{
    VoiceStrip fx;
    fx.setParams(VoiceStripParams{});
    fx.prepare(kFs, 2);
    const double ms = 1000.0 * fx.latencySamples() / kFs;
    std::cout << "    latency (Live, default): " << fx.latencySamples() << " samples = " << ms << " ms at 48 kHz\n";
    CHECK(fx.latencySamples() == SpectralDenoiser::latency());
    CHECK(VoiceStrip::kGateLookahead <= fx.latencySamples()); // the look-ahead costs nothing extra
    CHECK(ms <= 5.4);
}

TEST_CASE("voice strip: compression at normal, loud and very loud speech; limiter holds -1 dBFS")
{
    double grAt[3] = {}, rmsAt[3] = {};
    const double levels[3] = { -19.0, -11.0, -4.0 };
    for (int k = 0; k < 3; ++k) {
        const auto speech = makeSpeech(16.0, levels[k], 115.0, 41);
        VoiceStrip fx;
        fx.setParams(VoiceStripParams{});
        fx.prepare(kFs, 1);
        std::vector<float> x = speech.x;
        std::vector<double> grs;
        const double loud = 0.3 * std::pow(10.0, levels[k] / 20.0);
        for (std::size_t i = 0; i < x.size(); i += 64) {
            float* ch[] = { x.data() + i };
            fx.process(ch, static_cast<int>(std::min<std::size_t>(64, x.size() - i)));
            const bool inSpeech = std::any_of(speech.starts.begin() + 1, speech.starts.end(),
                                              [&](std::size_t s) { return i >= s && i < s + speech.length; });
            if (inSpeech && std::abs(speech.x[i]) > loud) grs.push_back(fx.gainReductionDb());
        }
        std::sort(grs.begin(), grs.end());
        grAt[k] = grs.empty() ? 0.0 : grs[grs.size() / 2];
        double e = 0, pk = 0;
        std::size_t n = 0;
        const auto L = static_cast<std::size_t>(fx.latencySamples());
        for (std::size_t s : speech.starts)
            for (std::size_t i = s; i < s + speech.length; ++i, ++n) e += double(x[i + L]) * x[i + L];
        for (float v : x) pk = std::max(pk, double(std::abs(v)));
        rmsAt[k] = 10 * std::log10(e / double(n));
        std::cout << "    comp: input peak " << levels[k] << " dBFS -> reduction " << grAt[k] << " dB (median), output "
                  << rmsAt[k] << " dBFS RMS, peak " << dbOf(pk) << " dBFS\n";
        CHECK(pk <= std::pow(10.0, -1.0 / 20.0) + 1e-4);
    }
    CHECK(grAt[0] >= 2.5 && grAt[0] <= 7.0); // normal speech: a few dB
    CHECK(grAt[1] > grAt[0] && grAt[2] > grAt[1]);
    CHECK(rmsAt[0] >= -22.0 && rmsAt[0] <= -10.0); // broadcast level
    CHECK(rmsAt[2] - rmsAt[0] < 10.0);             // 15 dB louder in, much less out
}

TEST_CASE("voice strip: warm broadcast EQ curve")
{
    const VoiceStripParams p; // the defaults are the "warm broadcast" sound
    auto at = [&](double hz) { return VoiceStrip::eqResponseDb(kFs, p, hz); };
    std::cout << "    EQ:";
    for (double hz : { 40.0, 60.0, 80.0, 110.0, 200.0, 380.0, 1000.0, 4000.0, 10000.0 }) std::cout << " " << hz << " Hz " << at(hz);
    std::cout << " dB\n";
    CHECK(at(40.0) < -9.0); // rumble stays out: no boom
    CHECK(at(60.0) < -3.0);
    CHECK(at(110.0) > 2.5 && at(110.0) < 4.5);   // warmth
    CHECK(at(380.0) < -1.5 && at(380.0) > -4.0); // less box
    CHECK(std::abs(at(1000.0)) < 0.5);
    CHECK(at(4000.0) > 1.5 && at(4000.0) < 3.5); // presence
    CHECK(at(10000.0) > 0.5 && at(10000.0) < 2.5);
    VoiceStripParams flat;
    flat.bodyDb = flat.lowMidDb = flat.presenceDb = flat.airDb = 0.0f;
    CHECK(std::abs(VoiceStrip::eqResponseDb(kFs, flat, 1000.0)) < 0.05);
}

TEST_CASE("voice strip: warmth adds a little second harmonic, nothing when off")
{
    auto h2 = [](float warmth) {
        VoiceStrip fx;
        VoiceStripParams p;
        p.gate = p.clean = p.deEss = 0.0f;
        p.bodyDb = p.lowMidDb = p.presenceDb = p.airDb = 0.0f;
        p.warmth = warmth;
        fx.setParams(p);
        fx.prepare(kFs, 1);
        std::vector<float> x(static_cast<std::size_t>(kFs));
        for (std::size_t i = 0; i < x.size(); ++i) x[i] = static_cast<float>(0.05 * std::sin(2 * std::numbers::pi * 250.0 * double(i) / kFs));
        const auto y = run(fx, x);
        auto amp = [&](double hz) { // single-bin DFT over the last half second
            double re = 0, im = 0;
            for (std::size_t i = 24000; i < 48000; ++i) {
                re += y[i] * std::cos(2 * std::numbers::pi * hz * double(i) / kFs);
                im += y[i] * std::sin(2 * std::numbers::pi * hz * double(i) / kFs);
            }
            return std::hypot(re, im);
        };
        return dbOf(amp(500.0)) - dbOf(amp(250.0));
    };
    const double on = h2(0.4f), off = h2(0.0f);
    std::cout << "    warmth: 2nd harmonic " << on << " dBc (default), " << off << " dBc (off)\n";
    CHECK(on > -50.0 && on < -30.0);
    CHECK(off < -70.0);
}

TEST_CASE("voice strip: Studio mode keeps headphone bleed down with the same expander")
{
    VoiceStripParams p;
    p.studio = true;
    VoiceStripParams noGate = p;
    noGate.gate = 0.0f;
    VoiceStrip fx, ref;
    fx.setParams(p);
    fx.prepare(kFs, 1);
    ref.setParams(noGate);
    ref.prepare(kFs, 1);
    const auto bleed = makeSpeech(8.0, -40.0, 210.0, 51);
    const auto y = run(fx, bleed.x), yRef = run(ref, bleed.x);
    const double att = dbOf(rms(yRef, 96000, y.size())) - dbOf(rms(y, 96000, y.size()));
    std::cout << "    studio: bleed -" << att << " dB by the expander, latency " << fx.latencySamples() << "\n";
    CHECK(att >= 15.0);
}

TEST_CASE("voice strip: CPU per block")
{
#if defined(__SSE__) || defined(_M_X64)
    // As in a host (JUCE's ScopedNoDenormals): flush denormals, which the silent pauses
    // would otherwise produce in the filters' decaying state.
    const auto csr = _mm_getcsr();
    _mm_setcsr(csr | 0x8040);
#endif
    VoiceStrip fx;
    fx.setParams(VoiceStripParams{});
    fx.prepare(kFs, 2);
    const auto speech = makeSpeech(20.0, -19.0, 115.0, 61);
    std::vector<float> l = speech.x, r = speech.x;
    const auto t0 = std::chrono::steady_clock::now();
    for (std::size_t i = 0; i + 128 <= l.size(); i += 128) {
        float* ch[] = { l.data() + i, r.data() + i };
        fx.process(ch, 128);
    }
    const double s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    const double blockUs = 1e6 * s / double(l.size() / 128);
#if defined(__SSE__) || defined(_M_X64)
    _mm_setcsr(csr);
#endif
    std::cout << "    cpu: stereo, " << blockUs << " us per 128-sample block (" << 20.0 / s << "x realtime)\n";
#ifdef NDEBUG // an optimised build: a debug build is many times slower
    CHECK(20.0 / s > 5.0);
#endif
}

TEST_CASE("voice strip: room notches cut narrow at their frequency, nothing at 0 dB")
{
    VoiceStripParams p;
    p.bodyDb = p.lowMidDb = p.presenceDb = p.airDb = 0.0f;
    p.lowCutHz = 20.0f;
    auto at = [&](double hz) { return VoiceStrip::eqResponseDb(kFs, p, hz); };
    const double off = at(390.0);
    p.res1Hz = 390.0f;
    p.res1Db = -8.0f;
    p.res2Hz = 700.0f;
    p.res2Db = -12.0f;
    std::cout << "    notches: off " << off << " dB; 390 Hz " << at(390.0) << ", 340 Hz " << at(340.0) << ", 450 Hz " << at(450.0)
              << ", 700 Hz " << at(700.0) << ", 550 Hz " << at(550.0) << ", 1 kHz " << at(1000.0) << " dB\n";
    CHECK(std::abs(off) < 0.05);
    CHECK(std::abs(at(390.0) + 8.0) < 0.2);
    CHECK(std::abs(at(700.0) + 12.0) < 0.2);
    CHECK(at(340.0) > -3.0 && at(450.0) > -3.0); // narrow: an eighth of an octave away, less than half the depth
    CHECK(at(550.0) > -2.0);
    CHECK(at(200.0) > -0.3 && at(1500.0) > -0.3);
}

TEST_CASE("voice strip: Low-mid frequency moves the bell, Body frequency moves the body")
{
    VoiceStripParams p;
    p.bodyDb = p.presenceDb = p.airDb = 0.0f;
    p.lowCutHz = 20.0f;
    p.lowMidDb = -6.0f;
    auto deepest = [&]() {
        double best = 0, hz = 0;
        for (double f = 100; f < 2000; f *= 1.01)
            if (const double d = VoiceStrip::eqResponseDb(kFs, p, f); d < best) { best = d; hz = f; }
        return hz;
    };
    p.lowMidHz = 250.0f;
    const double low = deepest();
    p.lowMidHz = 700.0f;
    const double high = deepest();
    p.lowMidDb = 0.0f;
    p.bodyDb = 6.0f;
    p.bodyHz = 150.0f;
    const double body150 = VoiceStrip::eqResponseDb(kFs, p, 150.0), body80 = VoiceStrip::eqResponseDb(kFs, p, 80.0);
    std::cout << "    low-mid: deepest at " << low << " Hz (set 250), " << high << " Hz (set 700); body at 150 Hz: "
              << body150 << " dB, 80 Hz " << body80 << " dB\n";
    CHECK(std::abs(low / 250.0 - 1.0) < 0.02);
    CHECK(std::abs(high / 700.0 - 1.0) < 0.02);
    CHECK(std::abs(body150 - 6.0) < 0.1);
    CHECK(body80 < 3.0);
}

TEST_CASE("voice strip: the default EQ is the earlier fixed curve")
{
    // Before the frequencies could be set: body 110 Hz, low-mid 380 Hz (both Q 1.1),
    // presence 4 kHz (Q 0.9), air shelf 10 kHz, after the 2nd-order low cut.
    const VoiceStripParams p;
    const Biquad old[] = { Biquad::highpass(kFs, p.lowCutHz), Biquad::peak(kFs, 110.0, 1.1, p.bodyDb),
                           Biquad::peak(kFs, 380.0, 1.1, p.lowMidDb), Biquad::peak(kFs, 4000.0, 0.9, p.presenceDb),
                           Biquad::highShelf(kFs, 10000.0, p.airDb) };
    double worst = 0;
    for (double hz = 20; hz < 20000; hz *= 1.02) {
        double ref = 0;
        for (const auto& f : old) ref += f.magnitudeDb(kFs, hz);
        worst = std::max(worst, std::abs(VoiceStrip::eqResponseDb(kFs, p, hz) - ref));
    }
    // And the filters as they run: the default EQ's output against the old chain's.
    BroadcastEq eq;
    eq.setParams(p);
    eq.prepare(kFs, 1);
    Biquad chain[] = { old[1], old[2], old[3], old[4] };
    const auto sig = makeSignal(1.0);
    double diff = 0, peak = 0;
    for (float v : sig.voice) {
        eq.tick();
        const float y = eq.process(0, v);
        float r = v;
        for (auto& f : chain) r = f.process(r);
        diff = std::max(diff, double(std::abs(y - r)));
        peak = std::max(peak, double(std::abs(r)));
    }
    std::cout << "    default EQ vs the earlier curve: largest difference " << worst << " dB; running: " << dbOf(diff / peak) << " dB\n";
    CHECK(worst < 0.1);
    CHECK(diff / peak < 1e-4);
}

TEST_CASE("voice strip: sweeping and jumping the EQ frequencies does not click")
{
    // A 220 Hz tone through the EQ while a deep notch sweeps 150 Hz .. 1 kHz in 1 s, then
    // every frequency and depth jumps at once (as when typing a value or loading a
    // preset). A click is broadband: watch the output above 4 kHz, far above the tone.
    auto run = [](bool jumpOnly, double& hfPeak, double& level) {
        BroadcastEq eq;
        VoiceStripParams p;
        p.res1Db = -12.0f;
        p.res1Hz = 150.0f;
        eq.setParams(p);
        eq.prepare(kFs, 1);
        Biquad hp[] = { Biquad::highpass(kFs, 4000.0, 0.54), Biquad::highpass(kFs, 4000.0, 1.31) };
        const auto n = static_cast<std::size_t>(2.5 * kFs);
        hfPeak = level = 0;
        for (std::size_t i = 0; i < n; ++i) {
            if (i % 64 == 0) { // parameters change per block, as from a host
                const double t = double(i) / kFs;
                if (!jumpOnly && t < 1.0) p.res1Hz = static_cast<float>(150.0 * std::pow(1000.0 / 150.0, t));
                if (t >= 1.5) {
                    p.res1Hz = 230.0f;
                    p.res2Db = -12.0f;
                    p.res2Hz = 225.0f;
                    p.lowMidHz = 800.0f;
                    p.lowMidDb = -9.0f;
                    p.bodyHz = 200.0f;
                    p.bodyDb = 9.0f;
                }
                eq.setParams(p);
            }
            eq.tick();
            const float x = static_cast<float>(0.3 * std::sin(2 * std::numbers::pi * 220.0 * double(i) / kFs));
            const float y = eq.process(0, x);
            if (i > 4800) {
                hfPeak = std::max(hfPeak, double(std::abs(hp[1].process(hp[0].process(y)))));
                level = std::max(level, double(std::abs(y)));
            } else {
                hp[1].process(hp[0].process(y));
            }
        }
    };
    double sweepHf = 0, sweepLevel = 0, jumpHf = 0, jumpLevel = 0;
    run(false, sweepHf, sweepLevel);
    run(true, jumpHf, jumpLevel);
    // Reference: the same jump without the glide (coefficients step at once).
    double stepHf = 0;
    {
        VoiceStripParams a, b;
        a.res1Db = b.res1Db = b.res2Db = -12.0f;
        a.res1Hz = 150.0f;
        b.res1Hz = 230.0f;
        b.res2Hz = 225.0f;
        b.lowMidHz = 800.0f;
        b.lowMidDb = -9.0f;
        b.bodyHz = 200.0f;
        b.bodyDb = 9.0f;
        auto fa = BroadcastEq::design(kFs, a);
        const auto fb = BroadcastEq::design(kFs, b);
        Biquad hp[] = { Biquad::highpass(kFs, 4000.0, 0.54), Biquad::highpass(kFs, 4000.0, 1.31) };
        for (std::size_t i = 0; i < 48000; ++i) {
            if (i == 24000)
                for (std::size_t k = 0; k < fa.size(); ++k) fa[k].setCoefficients(fb[k]);
            float y = static_cast<float>(0.3 * std::sin(2 * std::numbers::pi * 220.0 * double(i) / kFs));
            for (auto& f : fa) y = f.process(y);
            const double h = hp[1].process(hp[0].process(y));
            if (i > 4800) stepHf = std::max(stepHf, std::abs(h));
        }
    }
    std::cout << "    EQ glide: above 4 kHz, sweep " << dbOf(sweepHf) << " dBFS, jump " << dbOf(jumpHf) << " dBFS (without the glide "
              << dbOf(stepHf) << " dBFS); tone " << dbOf(sweepLevel) << " dBFS\n";
    CHECK(sweepHf < 1e-3); // under -60 dBFS next to a -10 dBFS tone
    CHECK(jumpHf < 1e-3);
}

TEST_CASE("voice strip: the room notches and EQ frequencies add no latency")
{
    VoiceStripParams p;
    p.res1Db = p.res2Db = -10.0f;
    p.bodyHz = 150.0f;
    p.lowMidHz = 500.0f;
    VoiceStrip fx;
    fx.setParams(p);
    fx.prepare(kFs, 1);
    CHECK(fx.latencySamples() == SpectralDenoiser::latency());
    // An impulse through the strip with everything else off arrives after exactly that delay.
    p.clean = p.gate = p.comp = p.deEss = p.warmth = 0.0f;
    fx.setParams(p);
    fx.prepare(kFs, 1);
    std::vector<float> x(48000, 0.0f);
    x[24000] = 0.5f;
    const auto y = run(fx, x);
    std::size_t at = 0;
    for (std::size_t i = 0; i < y.size(); ++i)
        if (std::abs(y[i]) > std::abs(y[at])) at = i;
    std::cout << "    latency with notches: peak after " << at - 24000 << " samples (reported " << fx.latencySamples() << ")\n";
    CHECK(static_cast<int>(at - 24000) <= fx.latencySamples() + 2);
}

TEST_CASE("voice strip: de-esser also works at a low microphone gain")
{
    // A voice (300 Hz) with sibilant bursts at 7 kHz, all near -45 dBFS: the level alone never
    // reaches the de-esser's threshold, the bursts against the voice do.
    auto sibilance = [](float deEss) {
        VoiceStrip fx;
        VoiceStripParams p;
        p.gate = p.clean = p.comp = p.warmth = 0.0f;
        p.bodyDb = p.lowMidDb = p.presenceDb = p.airDb = 0.0f;
        p.deEss = deEss;
        fx.setParams(p);
        fx.prepare(kFs, 1);
        std::vector<float> x(96000);
        for (std::size_t i = 0; i < x.size(); ++i) {
            const double t = double(i) / kFs;
            const bool s = std::fmod(t, 0.5) > 0.35;
            x[i] = static_cast<float>(s ? 0.006 * std::sin(2 * std::numbers::pi * 7000.0 * t) : 0.006 * std::sin(2 * std::numbers::pi * 300.0 * t));
        }
        const auto y = run(fx, x);
        const auto L = static_cast<std::size_t>(fx.latencySamples());
        double e = 0, v = 0;
        for (int k = 1; k < 4; ++k) {
            const auto s0 = static_cast<std::size_t>((0.5 * k + 0.37) * kFs), v0 = static_cast<std::size_t>((0.5 * k + 0.1) * kFs);
            e += rms(y, s0 + L, s0 + L + 4800);
            v += rms(y, v0 + L, v0 + L + 4800);
        }
        return std::pair{ dbOf(e), dbOf(v) };
    };
    const auto off = sibilance(0.0f), on = sibilance(0.5f);
    std::cout << "    de-esser at -45 dBFS: sibilance -" << off.first - on.first << " dB, voice -" << off.second - on.second << " dB\n";
    CHECK(off.first - on.first > 4.0);
    CHECK(std::abs(off.second - on.second) < 0.5);
}
