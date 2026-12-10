// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#include "Test.h"

#include "ToneFit.h"
#include "ezm/ClockBridge.h"

#include <cmath>
#include <numbers>
#include <vector>

using namespace ezm;

namespace {

struct Result
{
    double snrDb = 0.0;
    double amplitude = 0.0;
    double minFill = 1e9, maxFill = 0.0;
    double ratio = 0.0;
    std::uint64_t underruns = 0, overruns = 0;
};

struct Disturbance
{
    double jitterMs = 0.3;      // callbacks run a little late, never early
    double lateProbability = 0; // a packet arrives one period late (then two at once)
    double dropAt = -1;         // seconds: one packet is lost
    double stallAt = -1;        // seconds: the producer stalls 50 ms, then catches up in a burst
    double sourceRate = 48000;  // nominal rate of the source device
};

// Producer: a tone sampled by a device whose clock is off by `ppm`, delivered in
// WASAPI-like 10 ms blocks. Consumer: the engine pulling 64-frame blocks at 48 kHz.
Result simulate(double ppm, double seconds, double toneHz = 1000.0, Disturbance d = {}, ClockBridge* out = nullptr)
{
    constexpr double rate = 48000.0;
    constexpr int consumerBlock = 64;
    const int producerBlock = static_cast<int>(d.sourceRate / 100.0);
    ClockBridge local;
    ClockBridge& bridge = out ? *out : local;
    bridge.prepare(1, d.sourceRate, rate, consumerBlock, producerBlock);

    std::uint32_t rng = 12345;
    auto uniform = [&] {
        rng = rng * 1664525u + 1013904223u;
        return (rng >> 8) / double(1 << 24);
    };

    const double producerRate = d.sourceRate * (1.0 + ppm * 1e-6); // true speed of the source clock
    const double period = producerBlock / producerRate;
    std::vector<float> in(static_cast<std::size_t>(producerBlock)), outBuf(consumerBlock), captured;
    std::uint64_t produced = 0, consumedBlocks = 0, producedBlocks = 0;
    double lastDelivery = 0;
    bool dropped = false;
    Result r;
    const double settle = seconds - 4.0;
    while (consumedBlocks * consumerBlock / rate < seconds) {
        const double nominal = (producedBlocks + 1) * period; // the block is complete at this time
        double delivery = nominal + uniform() * d.jitterMs * 1e-3;
        if (uniform() < d.lateProbability) delivery += period;
        if (d.stallAt >= 0 && nominal >= d.stallAt && nominal < d.stallAt + 0.05) delivery = d.stallAt + 0.05;
        delivery = std::max(delivery, lastDelivery);
        const double tConsume = (consumedBlocks + 1) * consumerBlock / rate;
        if (delivery <= tConsume) {
            for (int i = 0; i < producerBlock; ++i, ++produced)
                in[static_cast<std::size_t>(i)] = static_cast<float>(
                    0.5 * std::sin(2.0 * std::numbers::pi * toneHz * static_cast<double>(produced) / producerRate));
            const float* ch[] = { in.data() };
            if (d.dropAt >= 0 && !dropped && nominal >= d.dropAt)
                dropped = true; // lost: the samples never arrive
            else
                bridge.push(ch, producerBlock, delivery);
            lastDelivery = delivery;
            ++producedBlocks;
        } else {
            float* ch[] = { outBuf.data() };
            bridge.pull(ch, consumerBlock, tConsume - consumerBlock / rate + uniform() * d.jitterMs * 1e-3);
            ++consumedBlocks;
            if (tConsume > settle) {
                captured.insert(captured.end(), outBuf.begin(), outBuf.end());
                r.minFill = std::min(r.minFill, bridge.fillFrames());
                r.maxFill = std::max(r.maxFill, bridge.fillFrames());
            }
        }
    }

    const auto fit = ezmtest::fitTone(captured, toneHz, rate);
    r.amplitude = fit.amplitude;
    r.snrDb = fit.snrDb;
    r.ratio = bridge.ratio();
    r.underruns = bridge.underruns();
    r.overruns = bridge.overruns();
    return r;
}

} // namespace

TEST_CASE("clock bridge: locks onto a fast source clock without dropouts")
{
    const auto r = simulate(+200.0, 90.0);
    std::cout << "    +200 ppm: SNR " << r.snrDb << " dB, ratio " << r.ratio << ", fill " << r.minFill << ".."
              << r.maxFill << ", underruns " << r.underruns << "\n";
    CHECK(r.underruns <= 1); // the first pull may find the buffer still priming
    CHECK(r.overruns == 0);
    CHECK_NEAR(r.ratio, 1.0002, 0.00005);
    CHECK_NEAR(r.amplitude, 0.5, 0.005);
    CHECK(r.snrDb > 90.0);
}

TEST_CASE("clock bridge: locks onto a slow source clock without dropouts")
{
    const auto r = simulate(-200.0, 90.0);
    std::cout << "    -200 ppm: SNR " << r.snrDb << " dB, ratio " << r.ratio << ", fill " << r.minFill << ".."
              << r.maxFill << ", underruns " << r.underruns << "\n";
    CHECK(r.underruns <= 1);
    CHECK(r.overruns == 0);
    CHECK_NEAR(r.ratio, 0.9998, 0.00005);
    CHECK(r.snrDb > 90.0);
}

TEST_CASE("clock bridge: high frequencies pass cleanly")
{
    const auto r = simulate(+50.0, 90.0, 15000.0);
    std::cout << "    15 kHz: SNR " << r.snrDb << " dB, amplitude " << r.amplitude << "\n";
    CHECK_NEAR(r.amplitude, 0.5, 0.01);
    CHECK(r.snrDb > 80.0);
}

TEST_CASE("clock bridge: interpolation kernel quality (no drift, no jitter)")
{
    const auto r1 = simulate(0.0, 90.0, 1000.0, Disturbance{ 0.0 });
    const auto r2 = simulate(0.0, 90.0, 15000.0, Disturbance{ 0.0 });
    std::cout << "    kernel: 1 kHz " << r1.snrDb << " dB, 15 kHz " << r2.snrDb << " dB\n";
    CHECK(r1.snrDb > 110.0);
    CHECK(r2.snrDb > 100.0);
}

TEST_CASE("clock bridge: 19 kHz still passes (64-tap kernel)")
{
    const auto r = simulate(+50.0, 90.0, 19000.0);
    std::cout << "    19 kHz: amplitude " << r.amplitude << ", SNR " << r.snrDb << " dB\n";
    CHECK_NEAR(r.amplitude, 0.5, 0.01);
    CHECK(r.snrDb > 85.0);
}

TEST_CASE("clock bridge: late packets (WASAPI under load) cause no dropouts")
{
    Disturbance d;
    d.lateProbability = 0.05;
    const auto r = simulate(+120.0, 90.0, 1000.0, d);
    std::cout << "    late packets: underruns " << r.underruns << ", SNR " << r.snrDb << " dB\n";
    CHECK(r.underruns == 0);
    CHECK(r.snrDb > 100.0);
}

TEST_CASE("clock bridge: a lost packet is re-synced at once, the drift lock is kept")
{
    Disturbance d;
    d.dropAt = 60.0;
    ClockBridge bridge;
    const auto r = simulate(+200.0, 90.0, 1000.0, d, &bridge);
    std::cout << "    lost packet: resyncs " << bridge.resyncs() << ", underruns " << r.underruns << ", ratio "
              << r.ratio << ", SNR " << r.snrDb << " dB\n";
    CHECK(bridge.resyncs() >= 1);
    CHECK_NEAR(r.ratio, 1.0002, 0.00003);
    CHECK(r.snrDb > 100.0);
}

TEST_CASE("clock bridge: a 50 ms stall recovers without replaying audio")
{
    Disturbance d;
    d.stallAt = 60.0;
    const auto r = simulate(-150.0, 90.0, 1000.0, d);
    std::cout << "    stall: underruns " << r.underruns << ", ratio " << r.ratio << ", SNR " << r.snrDb << " dB\n";
    CHECK(r.underruns <= 2);
    CHECK_NEAR(r.ratio, 0.99985, 0.00003);
    CHECK(r.snrDb > 100.0);
}

TEST_CASE("clock bridge: 44.1 kHz source into a 48 kHz engine")
{
    Disturbance d;
    d.sourceRate = 44100.0;
    const auto r = simulate(+80.0, 90.0, 1000.0, d);
    std::cout << "    44.1 -> 48: ratio " << r.ratio << ", underruns " << r.underruns << ", SNR " << r.snrDb << " dB\n";
    CHECK(r.underruns <= 1);
    CHECK_NEAR(r.ratio, 44100.0 / 48000.0 * 1.00008, 0.00003);
    CHECK(r.snrDb > 95.0);
}

TEST_CASE("clock bridge: silence while priming, then audio")
{
    ClockBridge bridge;
    bridge.prepare(2, 48000.0, 48000.0, 64, 64);
    std::vector<float> l(64, 0.25f), r(64, -0.25f), ol(64, 1.0f), orr(64, 1.0f);
    float* out[] = { ol.data(), orr.data() };
    const float* in[] = { l.data(), r.data() };
    bool sawSilence = false, sawAudio = false;
    for (int i = 0; i < 40; ++i) { // producer and consumer at the same pace, as in real life
        const double t = i * 64 / 48000.0;
        bridge.push(in, 64, t);
        bridge.pull(out, 64, t + 0.0001);
        if (i == 0) sawSilence = ol[0] == 0.0f && orr[63] == 0.0f;
        if (i == 39) sawAudio = std::abs(ol[32] - 0.25f) < 1e-3f && std::abs(orr[32] + 0.25f) < 1e-3f;
    }
    CHECK(sawSilence);
    CHECK(sawAudio);
    CHECK(bridge.underruns() == 0);
}
