// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#include "Test.h"
#include "ToneFit.h"

#include "ezm/VirtualEndpointReader.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <numbers>
#include <vector>

using namespace ezm;

namespace {

constexpr std::int64_t kQpcFrequency = 10'000'000; // as on current Windows

// Plays a role of the EZM Virtual Audio driver: writes frames into the shared ring and
// publishes writeFrames/stampQpc under the sequence lock, as EzmSharedWrite does.
struct FakeDriver
{
    std::unique_ptr<EZM_SHARED> shared = std::make_unique<EZM_SHARED>();
    int endpoint = 0;

    FakeDriver()
    {
        std::memset(shared.get(), 0, sizeof(EZM_SHARED));
        shared->magic = EZM_SHARED_MAGIC;
        shared->version = EZM_SHARED_VERSION;
        shared->endpointCount = 2;
        shared->ringFrames = EZM_RING_FRAMES;
        shared->qpcFrequency = kQpcFrequency;
    }
    EZM_ENDPOINT_STATE& st() { return shared->endpoints[endpoint]; }
    void setFormat(std::uint32_t tag, std::uint32_t bits, std::uint32_t channels)
    {
        st().formatTag = tag;
        st().bitsPerSample = bits;
        st().channels = channels;
        st().blockAlign = bits / 8 * channels;
        st().sampleRate = 48000;
    }
    void write(const std::vector<float>& left, const std::vector<float>& right, double time)
    {
        auto& s = st();
        const auto block = s.blockAlign, bytes = s.blockAlign / s.channels;
        for (std::size_t i = 0; i < left.size(); ++i) {
            unsigned char* frame = shared->rings[endpoint] + ((s.writeFrames + static_cast<std::int64_t>(i)) % EZM_RING_FRAMES) * block;
            for (std::uint32_t c = 0; c < s.channels; ++c) {
                const float v = c == 0 ? left[i] : right[i];
                unsigned char* p = frame + c * bytes;
                if (s.formatTag == EZM_FORMAT_FLOAT) {
                    std::memcpy(p, &v, 4);
                } else if (bytes == 2) {
                    const auto q = static_cast<std::int16_t>(std::lround(v * 32767.0f));
                    std::memcpy(p, &q, 2);
                } else if (bytes == 3) {
                    const auto q = static_cast<std::int32_t>(std::lround(v * 8388607.0f));
                    p[0] = static_cast<unsigned char>(q & 0xff);
                    p[1] = static_cast<unsigned char>((q >> 8) & 0xff);
                    p[2] = static_cast<unsigned char>((q >> 16) & 0xff);
                }
            }
        }
        s.seq = s.seq + 1;
        s.writeFrames = s.writeFrames + static_cast<std::int64_t>(left.size());
        s.stampQpc = static_cast<std::int64_t>(time * kQpcFrequency);
        s.seq = s.seq + 1;
    }
};

struct Run
{
    double snrDb = 0.0, amplitude = 0.0, ratio = 0.0;
    std::uint64_t underruns = 0;
    bool silentWhileStopped = true;
};

// The driver's stream runs on a clock `ppm` off the engine's and moves in 10 ms steps
// (the Windows audio engine period); the engine pulls 64-frame blocks at 48 kHz.
// With stopAt >= 0 the stream stops for a second and starts again.
struct Timing
{
    int period = 480;          // frames the driver publishes at once
    double jitterMs = 0.3;     // publishing runs a little late, never early
    double lateProbability = 0; // a publish is `lateMs` late (a DPC held up by other work)
    double lateMs = 0;
};

Run simulate(FakeDriver& driver, double ppm, double seconds, double stopAt = -1.0, Timing timing = {},
             VirtualEndpointReader* out = nullptr)
{
    constexpr double rate = 48000.0;
    constexpr int block = 64;
    const int period = timing.period;
    constexpr double tone = 1000.0;
    VirtualEndpointReader local;
    VirtualEndpointReader& reader = out ? *out : local;
    driver.st().periodFrames = static_cast<std::uint32_t>(timing.period == 480 ? 0 : timing.period);
    reader.prepare(driver.shared.get(), driver.endpoint, rate, block);

    const double sourceRate = rate * (1.0 + ppm * 1e-6);
    std::vector<float> left(static_cast<std::size_t>(period)), right(static_cast<std::size_t>(period)), outL(block),
        outR(block), captured;
    std::uint64_t produced = 0, periods = 0, blocks = 0;
    std::uint32_t rng = 7;
    auto uniform = [&] {
        rng = rng * 1664525u + 1013904223u;
        return (rng >> 8) / double(1 << 24);
    };
    auto jitter = [&] { return uniform() * 0.0003; };
    double lastPublish = 0.0, nextPublish = -1.0;
    driver.st().active = 1;
    Run r;
    while (blocks * block / rate < seconds) {
        // The frames are complete at the nominal time; the driver publishes them a little
        // later (drawn once per period).
        if (nextPublish < 0) {
            nextPublish = static_cast<double>(periods + 1) * period / sourceRate + uniform() * timing.jitterMs * 1e-3;
            if (uniform() < timing.lateProbability) nextPublish += timing.lateMs * 1e-3;
            nextPublish = std::max(nextPublish, lastPublish);
        }
        const double tPeriod = nextPublish;
        const double tBlock = (blocks + 1) * block / rate;
        const bool stopped = stopAt >= 0 && tPeriod >= stopAt && tPeriod < stopAt + 1.0;
        if (tPeriod <= tBlock) {
            driver.st().active = stopped ? 0 : 1;
            if (!stopped) {
                for (int i = 0; i < period; ++i, ++produced) {
                    const double phase = 2.0 * std::numbers::pi * tone * static_cast<double>(produced) / sourceRate;
                    left[static_cast<std::size_t>(i)] = static_cast<float>(0.5 * std::sin(phase));
                    right[static_cast<std::size_t>(i)] = static_cast<float>(-0.25 * std::sin(phase));
                }
                driver.write(left, right, tPeriod);
            }
            lastPublish = tPeriod;
            nextPublish = -1.0;
            ++periods;
            continue;
        }
        float* out[] = { outL.data(), outR.data() };
        const double t = tBlock - block / rate;
        reader.pull(out, block, t + jitter());
        ++blocks;
        if (stopped && t > stopAt + 0.1)
            for (float v : outL) r.silentWhileStopped = r.silentWhileStopped && v == 0.0f;
        if (t > seconds - 2.0)
            for (int i = 0; i < block; ++i) {
                captured.push_back(outL[static_cast<std::size_t>(i)]);
                if (std::abs(outR[static_cast<std::size_t>(i)] + 0.5f * outL[static_cast<std::size_t>(i)]) > 1e-3f) r.amplitude = -1.0;
            }
    }

    const auto fit = ezmtest::fitTone(captured, tone, rate);
    if (r.amplitude == 0.0) r.amplitude = fit.amplitude;
    r.snrDb = fit.snrDb;
    r.ratio = reader.clock().ratio();
    r.underruns = reader.clock().underruns();
    return r;
}

} // namespace

TEST_CASE("virtual endpoint: float stream with clock drift, clean and locked")
{
    FakeDriver driver;
    driver.endpoint = 1;
    driver.setFormat(EZM_FORMAT_FLOAT, 32, 2);
    const auto r = simulate(driver, +120.0, 60.0);
    std::cout << "    float +120 ppm: ratio " << r.ratio << ", amplitude " << r.amplitude << ", SNR " << r.snrDb << " dB\n";
    CHECK_NEAR(r.amplitude, 0.5, 0.005); // and the right channel is -0.5 x left (amplitude < 0 otherwise)
    CHECK_NEAR(r.ratio, 1.00012, 0.00003);
    CHECK(r.underruns == 0);
    CHECK(r.snrDb > 100.0);
}

TEST_CASE("virtual endpoint: 16- and 24-bit PCM streams")
{
    for (std::uint32_t bits : { 16u, 24u }) {
        FakeDriver driver;
        driver.setFormat(EZM_FORMAT_PCM, bits, 2);
        const auto r = simulate(driver, -80.0, 40.0);
        std::cout << "    PCM" << bits << ": amplitude " << r.amplitude << ", SNR " << r.snrDb << " dB\n";
        CHECK_NEAR(r.amplitude, 0.5, 0.005);
        CHECK(r.underruns == 0);
        CHECK(r.snrDb > (bits == 16 ? 85.0 : 100.0));
    }
}

TEST_CASE("virtual endpoint: silent while stopped, clean again after a restart")
{
    FakeDriver driver;
    driver.setFormat(EZM_FORMAT_FLOAT, 32, 2);
    const auto r = simulate(driver, +50.0, 40.0, 10.0);
    std::cout << "    restart: underruns " << r.underruns << ", SNR " << r.snrDb << " dB\n";
    CHECK(r.silentWhileStopped);
    CHECK(r.underruns == 0); // the stop is not a dropout: the bridge starts afresh
    CHECK(r.snrDb > 100.0);
}

TEST_CASE("virtual endpoint: no driver data, or an unsupported format, is silence")
{
    FakeDriver driver;
    driver.setFormat(EZM_FORMAT_FLOAT, 32, 2);
    driver.st().sampleRate = 44100; // not offered by the driver
    driver.st().active = 1;
    VirtualEndpointReader reader;
    reader.prepare(driver.shared.get(), 0, 48000.0, 64);
    std::vector<float> l(64, 1.0f), rr(64, 1.0f);
    float* out[] = { l.data(), rr.data() };
    reader.pull(out, 64, 1.0);
    CHECK(l[0] == 0.0f && rr[63] == 0.0f);
    CHECK(!reader.streaming());

    VirtualEndpointReader unmapped;
    unmapped.prepare(nullptr, 0, 48000.0, 64);
    std::fill(l.begin(), l.end(), 1.0f);
    unmapped.pull(out, 64, 1.0);
    CHECK(l[10] == 0.0f);
}

TEST_CASE("virtual endpoint: a 1 ms driver timer gives a few milliseconds of latency")
{
    FakeDriver driver;
    driver.setFormat(EZM_FORMAT_FLOAT, 32, 2);
    Timing t;
    t.period = 48;
    VirtualEndpointReader reader;
    const auto r = simulate(driver, +90.0, 60.0, -1.0, t, &reader);
    const double latencyMs = 1000.0 * reader.clock().targetFrames() / 48000.0;
    std::cout << "    1 ms timer: latency " << latencyMs << " ms, underruns " << r.underruns << ", SNR " << r.snrDb << " dB\n";
    CHECK(latencyMs < 6.0);
    CHECK(r.underruns == 0);
    CHECK(r.snrDb > 100.0);
}

TEST_CASE("virtual endpoint: late DPCs grow the buffer quickly, then it stays clean")
{
    FakeDriver driver;
    driver.setFormat(EZM_FORMAT_FLOAT, 32, 2);
    Timing t;
    t.period = 48;
    t.lateProbability = 0.002; // every half second or so a DPC is 4 ms late
    t.lateMs = 4.0;
    VirtualEndpointReader reader;
    const auto r = simulate(driver, -60.0, 60.0, -1.0, t, &reader);
    const double latencyMs = 1000.0 * reader.clock().targetFrames() / 48000.0;
    std::cout << "    late DPCs: latency " << latencyMs << " ms, underruns " << r.underruns << ", resyncs " << reader.clock().resyncs() << ", SNR " << r.snrDb << " dB\n";
    CHECK(r.underruns <= 3);
    CHECK(latencyMs < 15.0);
    CHECK(r.snrDb > 100.0); // the last seconds: no more dropouts
}
