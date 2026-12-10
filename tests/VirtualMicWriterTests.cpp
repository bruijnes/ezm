// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#include "Test.h"
#include "ToneFit.h"

#include "ezm/VirtualMicWriter.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <numbers>
#include <vector>

using namespace ezm;

namespace {

constexpr std::int64_t kQpcFrequency = 10'000'000;

// Plays the EZM Virtual Audio driver's capture side: a 1 ms timer that takes the frames
// of every elapsed millisecond (48 * whole milliseconds since the stream started, as the
// driver's position counts them), with the same rules as EzmMicRead: frame f comes from
// the ring only if f < writeFrames and f >= writeFrames - ringFrames, else silence.
struct FakeMicDriver
{
    std::unique_ptr<EZM_MIC_SHARED> shared = std::make_unique<EZM_MIC_SHARED>();
    int mic = 0;
    double t0 = 0.0;          // stream start
    std::int64_t read = 0;    // the driver's own read position
    std::uint32_t seq = 0;
    std::vector<float> captured;   // left channel as Windows gets it
    std::vector<float> capturedR;
    std::vector<double> readTime;  // when each captured frame was taken

    FakeMicDriver()
    {
        std::memset(shared.get(), 0, sizeof(EZM_MIC_SHARED));
        shared->magic = EZM_MIC_MAGIC;
        shared->version = EZM_MIC_VERSION;
        shared->micCount = 2;
        shared->ringFrames = EZM_MIC_RING_FRAMES;
        shared->qpcFrequency = kQpcFrequency;
        for (auto& m : shared->mics) m.periodFrames = 48;
    }
    EZM_MIC_STATE& st() { return shared->mics[mic]; }
    void stamp(double time)
    {
        st().seq = static_cast<ezm_i32>(++seq);
        st().readFrames = read;
        st().stampQpc = static_cast<std::int64_t>(time * kQpcFrequency);
        st().seq = static_cast<ezm_i32>(++seq);
    }
    void start(double time)
    {
        t0 = time;
        read = 0;
        st().seq = static_cast<ezm_i32>(++seq);
        st().active = 1;
        st().startCount = st().startCount + 1;
        st().readFrames = 0;
        st().writeFrames = 0; // as EzmMicStart
        st().stampQpc = static_cast<std::int64_t>(time * kQpcFrequency);
        st().seq = static_cast<ezm_i32>(++seq);
    }
    void stop() { st().active = 0; }
    void timer(double time)
    {
        const auto ms = static_cast<std::int64_t>(std::floor((time - t0) * 1000.0));
        const std::int64_t until = 48 * ms;
        if (until <= read) return;
        const std::int64_t w = st().writeFrames; // read once, only compared
        for (std::int64_t f = read; f < until; ++f) {
            float l = 0.0f, r = 0.0f;
            if (w > f && w - f < EZM_MIC_RING_FRAMES) {
                const ezm_i32* p = shared->rings[mic] + (f & (EZM_MIC_RING_FRAMES - 1)) * 2;
                l = static_cast<float>(p[0] / 2147483648.0);
                r = static_cast<float>(p[1] / 2147483648.0);
            }
            captured.push_back(l);
            capturedR.push_back(r);
            readTime.push_back(time);
        }
        read = until;
        stamp(time);
    }
};

struct Timing
{
    double engineRate = 48000.0;
    int block = 64;
    double ppm = 0.0;              // the engine's clock against QPC
    double engineJitterMs = 0.1;   // callbacks run a little late
    double driverJitterMs = 0.3;   // the driver's timer too
    double lateProbability = 0.0;  // an engine block `lateMs` late
    double lateMs = 0.0;
    double stopAt = -1.0;          // the app stops recording for a second
    double stepAt = -1.0;          // engine audio: silence, then a DC step at this time
};

struct Result
{
    double snrDb = 0.0, amplitude = 0.0, stepLatencyMs = -1.0;
    std::uint64_t underruns = 0, resyncs = 0;
    int silentRuns = 0; // runs of >= 8 zero frames in the last part (dropouts)
    bool rightOk = true;
};

Result simulate(FakeMicDriver& driver, double seconds, const Timing& t, VirtualMicWriter& writer)
{
    constexpr double tone = 1000.0;
    writer.prepare(driver.shared.get(), driver.mic, t.engineRate, t.block);
    const double engineRate = t.engineRate * (1.0 + t.ppm * 1e-6); // in QPC time
    std::uint32_t rng = 12345;
    auto uniform = [&] {
        rng = rng * 1664525u + 1013904223u;
        return (rng >> 8) / double(1 << 24);
    };
    std::vector<float> left(static_cast<std::size_t>(t.block)), right(static_cast<std::size_t>(t.block));
    std::int64_t block = 0, tick = 0;
    double stepTime = -1.0;
    bool stopped = false;
    driver.start(0.0); // the app starts recording; EZM's next block sees it
    double nextEngine = -1.0, nextTimer = -1.0;
    for (;;) {
        if (nextEngine < 0) {
            nextEngine = static_cast<double>(block) * t.block / engineRate + uniform() * t.engineJitterMs * 1e-3;
            if (uniform() < t.lateProbability) nextEngine += t.lateMs * 1e-3;
        }
        if (nextTimer < 0) nextTimer = driver.t0 + (tick + 1) * 0.001 + uniform() * t.driverJitterMs * 1e-3;
        if (std::min(nextEngine, nextTimer) > seconds) break;
        if (nextTimer <= nextEngine) {
            if (t.stopAt >= 0 && !stopped && nextTimer >= t.stopAt && nextTimer < t.stopAt + 1.0) {
                driver.stop();
                stopped = true;
            }
            if (stopped && nextTimer >= t.stopAt + 1.0) {
                stopped = false;
                driver.start(nextTimer);
                tick = 0;
                nextTimer = -1.0;
                continue;
            }
            if (!stopped) driver.timer(nextTimer);
            ++tick;
            nextTimer = -1.0;
        } else {
            for (int i = 0; i < t.block; ++i) {
                const double tau = static_cast<double>(block * t.block + i) / engineRate; // this sample's time
                double v = 0.5 * std::sin(2.0 * std::numbers::pi * tone * tau);
                if (t.stepAt >= 0) {
                    v = tau >= t.stepAt ? 0.5 : 0.0;
                    if (v > 0 && stepTime < 0) stepTime = tau;
                }
                left[static_cast<std::size_t>(i)] = static_cast<float>(v);
                right[static_cast<std::size_t>(i)] = static_cast<float>(-0.5 * v);
            }
            const float* in[] = { left.data(), right.data() };
            writer.write(in, t.block, nextEngine);
            ++block;
            if (std::getenv("EZM_MIC_TRACE") && (block < 200 ? block % 5 == 0 : block % static_cast<std::int64_t>(engineRate / t.block / 2) == 0))
                std::cout << "      t " << nextEngine << " lead " << writer.leadFrames() << " target " << writer.targetFrames()
                          << " ratio " << writer.ratio() << " resyncs " << writer.resyncs() << " written "
                          << driver.st().writeFrames << " read " << driver.read << "\n";
            nextEngine = -1.0;
        }
    }

    Result r;
    r.underruns = writer.underruns();
    r.resyncs = writer.resyncs();
    const auto& c = driver.captured;
    if (t.stepAt >= 0) {
        for (std::size_t i = 0; i < c.size(); ++i)
            if (c[i] > 0.25f) {
                r.stepLatencyMs = 1000.0 * (driver.readTime[i] - stepTime);
                break;
            }
        return r;
    }
    const std::size_t rate = 48000, keep = 2 * rate;
    if (c.size() < keep + rate) return r;
    std::vector<float> last(c.end() - static_cast<std::ptrdiff_t>(keep), c.end());
    const auto fit = ezmtest::fitTone(last, tone, 48000.0);
    r.snrDb = fit.snrDb;
    r.amplitude = fit.amplitude;
    int run = 0;
    for (std::size_t i = c.size() - keep; i < c.size(); ++i) {
        run = c[i] == 0.0f ? run + 1 : 0;
        if (run == 8) ++r.silentRuns;
        if (std::abs(driver.capturedR[i] + 0.5f * c[i]) > 1e-4f) r.rightOk = false;
    }
    return r;
}

void report(const char* what, const Result& r, const VirtualMicWriter& w)
{
    std::cout << "    " << what << ": SNR " << r.snrDb << " dB, amplitude " << r.amplitude << ", lead "
              << 1000.0 * w.leadFrames() / 48000.0 << " ms (target " << 1000.0 * w.targetFrames() / 48000.0
              << "), latency " << 1000.0 * w.latency() << " ms, ratio " << w.ratio() << ", underruns " << r.underruns
              << ", resyncs " << r.resyncs << "\n";
}

} // namespace

TEST_CASE("virtual mic: locks to the driver's clock with drift, clean and a few ms late")
{
    for (double ppm : { +200.0, -150.0 }) {
        FakeMicDriver driver;
        driver.mic = 1;
        VirtualMicWriter writer;
        Timing t;
        t.ppm = ppm;
        const auto r = simulate(driver, 40.0, t, writer);
        report(ppm > 0 ? "+200 ppm" : "-150 ppm", r, writer);
        CHECK(r.snrDb > 100.0);
        CHECK_NEAR(r.amplitude, 0.5, 0.005);
        CHECK(r.rightOk);
        CHECK(r.silentRuns == 0);
        CHECK(r.underruns == 0);
        CHECK_NEAR(writer.ratio(), 1.0 + ppm * 1e-6, 30e-6);
        CHECK(writer.latency() < 0.005);
    }
}

TEST_CASE("virtual mic: other engine rates and block sizes")
{
    struct Case { double rate; int block; };
    for (const Case c : { Case{ 44100.0, 128 }, Case{ 96000.0, 32 }, Case{ 48000.0, 480 } }) {
        FakeMicDriver driver;
        VirtualMicWriter writer;
        Timing t;
        t.engineRate = c.rate;
        t.block = c.block;
        t.ppm = 80.0;
        t.engineJitterMs = c.block == 480 ? 1.0 : 0.1; // a WASAPI-sized block with WASAPI-like jitter
        const auto r = simulate(driver, 40.0, t, writer);
        report((std::to_string(static_cast<int>(c.rate)) + "/" + std::to_string(c.block)).c_str(), r, writer);
        CHECK(r.snrDb > 100.0);
        CHECK(r.silentRuns == 0);
        CHECK(r.underruns == 0);
        CHECK(writer.latency() < (c.block == 480 ? 0.016 : 0.006));
    }
}

TEST_CASE("virtual mic: the recording app stops and starts again")
{
    FakeMicDriver driver;
    VirtualMicWriter writer;
    Timing t;
    t.ppm = -100.0;
    t.stopAt = 10.0;
    const auto r = simulate(driver, 40.0, t, writer);
    report("restart", r, writer);
    CHECK(writer.restarts() == 2);
    CHECK(r.underruns == 0);
    CHECK(r.silentRuns == 0);
    CHECK(r.snrDb > 100.0);
}

TEST_CASE("virtual mic: late engine blocks grow the lead, then it stays clean")
{
    FakeMicDriver driver;
    VirtualMicWriter writer;
    Timing t;
    t.ppm = 150.0;
    t.lateProbability = 0.001; // about twice a second for the first part...
    t.lateMs = 3.0;
    const auto r = simulate(driver, 60.0, t, writer);
    report("late blocks", r, writer);
    CHECK(r.underruns >= 1);
    CHECK(writer.targetFrames() <= 48.0 * 13.0);
    // ...the lead grew until late blocks no longer starve the driver.
    CHECK(r.silentRuns == 0);
    CHECK(r.snrDb > 100.0);
}

TEST_CASE("virtual mic: measured delay from the engine to the driver")
{
    FakeMicDriver driver;
    VirtualMicWriter writer;
    Timing t;
    t.ppm = 50.0;
    t.stepAt = 20.0;
    const auto r = simulate(driver, 22.0, t, writer);
    std::cout << "    step: engine -> driver " << r.stepLatencyMs << " ms (writer estimate " << 1000.0 * writer.latency()
              << " ms)\n";
    CHECK(r.stepLatencyMs > 0.5);
    CHECK(r.stepLatencyMs < 5.0);
}

TEST_CASE("virtual mic: hostile ring state and no driver")
{
    // Anyone may write the section: EZM ignores implausible driver states and recovers
    // when a sane one follows.
    FakeMicDriver driver;
    VirtualMicWriter writer;
    writer.prepare(driver.shared.get(), 0, 48000.0, 64);
    std::vector<float> l(64, 0.25f), r(64, 0.25f);
    const float* in[] = { l.data(), r.data() };
    struct Bad { std::int64_t readFrames; double stampSeconds; };
    int block = 0;
    for (const Bad bad : { Bad{ -5, 1.0 }, Bad{ 0x7fffffffffffffffLL, 1.0 }, Bad{ 1000, 1e9 }, Bad{ 1000, -1e9 } }) {
        driver.st().active = 1;
        driver.st().readFrames = bad.readFrames;
        driver.st().stampQpc = static_cast<std::int64_t>(bad.stampSeconds * kQpcFrequency);
        for (int i = 0; i < 20; ++i, ++block) writer.write(in, 64, 1.0 + block * 64 / 48000.0);
        CHECK(!writer.streaming());
    }
    driver.st().readFrames = 480;
    driver.st().stampQpc = static_cast<std::int64_t>((1.0 + block * 64 / 48000.0) * kQpcFrequency);
    for (int i = 0; i < 20; ++i, ++block) writer.write(in, 64, 1.0 + block * 64 / 48000.0);
    CHECK(writer.streaming());
    CHECK(driver.st().writeFrames > 480 && driver.st().writeFrames < 480 + 20 * 64 + 1000);

    VirtualMicWriter none;
    none.prepare(nullptr, 0, 48000.0, 64);
    none.write(in, 64, 1.0);
    CHECK(!none.streaming());
}
