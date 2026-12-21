// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#include "Test.h"

#include "ezm/FaderLaw.h"
#include "ezm/MixEngine.h"

#include <cmath>
#include <vector>

using namespace ezm;

namespace {

constexpr int kBlock = 64;

// Small harness: N device inputs held at constant values, M device outputs.
struct Rig
{
    MixEngine engine;
    std::vector<std::vector<float>> in, out;
    std::vector<const float*> inPtrs;
    std::vector<float*> outPtrs;

    Rig(int numIn, int numOut, int blockSize = kBlock)
        : in(static_cast<std::size_t>(numIn), std::vector<float>(static_cast<std::size_t>(blockSize), 0.0f)),
          out(static_cast<std::size_t>(numOut), std::vector<float>(static_cast<std::size_t>(blockSize), 0.0f))
    {
        engine.prepare(48000.0, kBlock, 1.0f); // 48-sample ramps keep the tests short
        for (auto& v : in) inPtrs.push_back(v.data());
        for (auto& v : out) outPtrs.push_back(v.data());
    }

    void setInput(int ch, float value)
    {
        for (auto& s : in[static_cast<std::size_t>(ch)]) s = value;
    }

    void run(int blocks = 4)
    {
        const int n = static_cast<int>(out[0].size());
        for (int b = 0; b < blocks; ++b)
            engine.process(inPtrs.data(), static_cast<int>(inPtrs.size()), outPtrs.data(),
                           static_cast<int>(outPtrs.size()), n);
    }

    float last(int ch) const { return out[static_cast<std::size_t>(ch)].back(); }
};

class GainInsert : public InsertProcessor
{
public:
    explicit GainInsert(float g) : gain(g) {}
    void process(float* const* ch, int numCh, int n) noexcept override
    {
        for (int c = 0; c < numCh; ++c)
            for (int i = 0; i < n; ++i) ch[c][i] *= gain;
    }
    int latencySamples() const noexcept override { return 32; }
    float gain;
    int prepareCount = 0;

protected:
    void prepare(double, int, int) override { ++prepareCount; }
};

const float kCentre = std::cos(3.14159265f / 4.0f);

} // namespace

TEST_CASE("engine: mono mic strip to stereo output, -3 dB centre pan")
{
    Rig rig(1, 2);
    RoutingGraph g;
    const auto mic = g.addInput("Mic", { 0 });
    const auto strip = g.addStrip("Mic", 1);
    const auto out = g.addOutput("Out", { 0, 1 });
    g.connect(mic, strip);
    g.connect(strip, out);
    CHECK(rig.engine.commit(g));

    rig.setInput(0, 1.0f);
    rig.run();
    CHECK_NEAR(rig.last(0), kCentre, 1e-5);
    CHECK_NEAR(rig.last(1), kCentre, 1e-5);

    g.state(strip)->pan.store(-1.0f);
    g.state(strip)->gainDb.store(-6.0f);
    rig.run();
    CHECK_NEAR(rig.last(0), std::pow(10.0, -6.0 / 20.0), 1e-4);
    CHECK_NEAR(rig.last(1), 0.0, 1e-5);
}

TEST_CASE("engine: a mic made stereo keeps the mono level and pan, and stereo inserts keep their width")
{
    // A "widening" insert: left as is, right inverted (a stand-in for a stereo effect).
    class Widen : public InsertProcessor
    {
    public:
        void process(float* const* ch, int numCh, int n) noexcept override
        {
            channels = numCh;
            if (numCh > 1)
                for (int i = 0; i < n; ++i) ch[1][i] = -ch[1][i];
        }
        int channels = 0;

    protected:
        void prepare(double, int, int) override {}
    };

    Rig rig(1, 2);
    RoutingGraph g;
    const auto mic = g.addInput("Mic", { 0 });
    const auto strip = g.addStrip("Mic", 2, true);
    const auto out = g.addOutput("Out", { 0, 1 });
    g.connect(mic, strip);
    g.connect(strip, out);
    auto widen = std::make_shared<Widen>();
    g.state(strip)->inserts.push_back(widen);
    CHECK(rig.engine.commit(g));

    rig.setInput(0, 1.0f);
    rig.run();
    CHECK(widen->channels == 2);                  // the insert sees a stereo strip
    CHECK_NEAR(rig.last(0), kCentre, 1e-5);       // same level as the mono strip: -3 dB centre
    CHECK_NEAR(rig.last(1), -kCentre, 1e-5);      // and the insert's stereo survives

    g.state(strip)->pan.store(-1.0f);
    rig.run();
    CHECK_NEAR(rig.last(0), 1.0, 1e-4);
    CHECK_NEAR(rig.last(1), 0.0, 1e-5);
}

TEST_CASE("engine: mute ramps instead of clicking")
{
    Rig rig(1, 2);
    RoutingGraph g;
    const auto mic = g.addInput("Mic", { 0 });
    const auto strip = g.addStrip("Mic", 1);
    const auto out = g.addOutput("Out", { 0, 1 });
    g.connect(mic, strip);
    g.connect(strip, out);
    rig.engine.commit(g);
    rig.setInput(0, 1.0f);
    rig.run();

    g.state(strip)->mute.store(true);
    rig.run(1);
    const auto& o = rig.out[0];
    float maxStep = 0.0f;
    for (std::size_t i = 1; i < o.size(); ++i) maxStep = std::max(maxStep, std::abs(o[i] - o[i - 1]));
    CHECK(maxStep < 0.05f);
    CHECK_NEAR(o.back(), 0.0, 1e-6);
}

TEST_CASE("engine: solo-in-place and bus summing")
{
    Rig rig(2, 2);
    RoutingGraph g;
    const auto a = g.addInput("A", { 0 });
    const auto b = g.addInput("B", { 1 });
    const auto sa = g.addStrip("A", 1);
    const auto sb = g.addStrip("B", 1);
    const auto bus = g.addBus("Mix");
    const auto out = g.addOutput("Out", { 0, 1 });
    g.connect(a, sa);
    g.connect(b, sb);
    g.connect(sa, bus);
    g.connect(sb, bus);
    g.connect(bus, out);
    rig.engine.commit(g);
    rig.setInput(0, 0.25f);
    rig.setInput(1, 0.5f);
    rig.run();
    CHECK_NEAR(rig.last(0), 0.75f * kCentre, 1e-5);

    g.state(sb)->solo.store(true);
    rig.run();
    CHECK_NEAR(rig.last(0), 0.5f * kCentre, 1e-5);
}

TEST_CASE("engine: loop prevention Dim lowers monitors while the mic is live")
{
    Rig rig(2, 2);
    RoutingGraph g;
    const auto mic = g.addInput("Mic", { 0 });
    const auto music = g.addInput("Music", { 1 });
    const auto micStrip = g.addStrip("Mic", 1);
    const auto musicStrip = g.addStrip("Music", 1);
    const auto monitors = g.addOutput("Monitors", { 0, 1 });
    g.connect(mic, micStrip);
    g.connect(music, musicStrip);
    g.connect(micStrip, monitors);
    g.connect(musicStrip, monitors);
    CHECK(g.addCoupling(monitors, mic, LoopPolicy::Dim, -20.0f));
    rig.engine.commit(g);

    rig.setInput(1, 1.0f);
    rig.run();
    CHECK_NEAR(rig.last(0), 0.1f * kCentre, 1e-5);
    CHECK(g.state(monitors)->loopDimActive.load());

    g.state(micStrip)->mute.store(true);
    rig.run();
    CHECK_NEAR(rig.last(0), kCentre, 1e-5);
    CHECK(!g.state(monitors)->loopDimActive.load());
}

TEST_CASE("engine: inserts run on the strip and report latency")
{
    Rig rig(1, 2);
    RoutingGraph g;
    const auto mic = g.addInput("Mic", { 0 });
    const auto strip = g.addStrip("Mic", 1);
    const auto out = g.addOutput("Out", { 0, 1 });
    g.connect(mic, strip);
    g.connect(strip, out);
    auto insert = std::make_shared<GainInsert>(2.0f);
    g.state(strip)->inserts.push_back(insert);
    rig.engine.commit(g);
    CHECK(insert->prepareCount == 1);
    CHECK(rig.engine.pluginLatencySamples() == 32);

    rig.setInput(0, 0.25f);
    rig.run();
    CHECK_NEAR(rig.last(0), 0.5f * kCentre, 1e-5);

    insert->setBypassed(true);
    rig.run();
    CHECK_NEAR(rig.last(0), 0.25f * kCentre, 1e-5);

    rig.engine.commit(g); // same config: no re-prepare
    CHECK(insert->prepareCount == 1);
}

TEST_CASE("engine: device blocks larger than maxBlockSize are split")
{
    Rig rig(1, 1, kBlock * 3 + 5);
    RoutingGraph g;
    const auto in = g.addInput("In", { 0 });
    const auto out = g.addOutput("Out", { 0 });
    g.connect(in, out);
    rig.engine.commit(g);
    rig.setInput(0, 0.5f);
    rig.run(2);
    CHECK_NEAR(rig.last(0), 0.5, 1e-6);
}

TEST_CASE("engine: stereo source to mono destination is averaged")
{
    Rig rig(2, 1);
    RoutingGraph g;
    const auto in = g.addInput("Stereo", { 0, 1 });
    const auto out = g.addOutput("Mono", { 0 });
    g.connect(in, out);
    rig.engine.commit(g);
    rig.setInput(0, 1.0f);
    rig.setInput(1, 0.5f);
    rig.run();
    CHECK_NEAR(rig.last(0), 0.75, 1e-6);
}

TEST_CASE("engine: plans are swapped and retired safely")
{
    Rig rig(1, 1);
    RoutingGraph g;
    const auto in = g.addInput("In", { 0 });
    const auto out = g.addOutput("Out", { 0 });
    rig.engine.commit(g);
    rig.setInput(0, 1.0f);
    rig.run();
    CHECK_NEAR(rig.last(0), 0.0, 1e-6);

    g.connect(in, out);
    rig.engine.commit(g);
    rig.engine.collectGarbage(); // old plan may still be in use: must not crash
    rig.run();
    CHECK_NEAR(rig.last(0), 1.0, 1e-6);
    rig.engine.collectGarbage();
}

TEST_CASE("engine: input trim scales the strip before the fader and feeds the input meter")
{
    Rig rig(1, 2);
    RoutingGraph g;
    const auto mic = g.addInput("Mic", { 0 });
    const auto strip = g.addStrip("Mic", 1);
    const auto out = g.addOutput("Out", { 0, 1 });
    g.connect(mic, strip);
    g.connect(strip, out);
    rig.engine.commit(g);
    rig.setInput(0, 0.25f);
    rig.run();
    CHECK_NEAR(rig.last(0), 0.25f * kCentre, 1e-5);

    g.state(strip)->trimDb.store(6.0206f); // x2
    rig.run();
    CHECK_NEAR(rig.last(0), 0.5f * kCentre, 1e-4);
    g.state(strip)->inputMeters[0].take(kMeterGui);
    rig.run(1);
    CHECK_NEAR(g.state(strip)->inputMeters[0].take(kMeterGui), 0.5, 1e-4);

    g.state(strip)->gainDb.store(fader::kMinDb); // fader down: input meter still shows the input
    rig.run();
    CHECK_NEAR(rig.last(0), 0.0, 1e-6);
    CHECK_NEAR(g.state(strip)->inputMeters[0].take(kMeterGui), 0.5, 1e-4);
}

TEST_CASE("engine: the pre meter shows the input before trim, inserts, fader and mute; the post meter after")
{
    Rig rig(2, 2);
    RoutingGraph g;
    const auto src = g.addInput("Pair", { 0, 1 });
    const auto strip = g.addStrip("Pair", 2);
    const auto out = g.addOutput("Out", { 0, 1 });
    g.connect(src, strip);
    g.connect(strip, out);
    auto insert = std::make_shared<GainInsert>(0.5f);
    g.state(strip)->inserts.push_back(insert);
    rig.engine.commit(g);
    rig.setInput(0, 0.4f);
    rig.setInput(1, 0.2f);
    auto& st = *g.state(strip);
    const auto settle = [&] { // past the ramps, then one block read alone
        rig.run();
        for (auto* m : { &st.preMeters[0], &st.preMeters[1], &st.meters[0], &st.inputMeters[0] }) m->take(kMeterGui);
        rig.run(1);
    };

    settle();
    CHECK_NEAR(st.preMeters[0].take(kMeterGui), 0.4, 1e-6);
    CHECK_NEAR(st.preMeters[1].take(kMeterGui), 0.2, 1e-6);
    CHECK_NEAR(st.inputMeters[0].take(kMeterGui), 0.4, 1e-6);
    CHECK_NEAR(st.meters[0].take(kMeterGui), 0.2, 1e-5); // the insert halves it

    st.trimDb.store(6.0206f); // x2
    st.gainDb.store(-6.0206f); // x0.5
    settle();
    CHECK_NEAR(st.preMeters[0].take(kMeterGui), 0.4, 1e-6);
    CHECK_NEAR(st.inputMeters[0].take(kMeterGui), 0.8, 1e-4); // after trim, before the insert
    CHECK_NEAR(st.meters[0].take(kMeterGui), 0.2, 1e-4);      // 0.4 x2 x0.5 x0.5

    st.mute.store(true);
    settle();
    CHECK_NEAR(st.preMeters[0].take(kMeterGui), 0.4, 1e-6);
    CHECK_NEAR(st.preMeters[1].take(kMeterGui), 0.2, 1e-6);
    CHECK_NEAR(st.meters[0].take(kMeterGui), 0.0, 1e-6);
}

TEST_CASE("engine: a control node (FX fader) carries no audio and takes no routes")
{
    Rig rig(1, 2);
    RoutingGraph g;
    const auto mic = g.addInput("Mic", { 0 });
    const auto strip = g.addStrip("Mic", 1);
    const auto out = g.addOutput("Out", { 0, 1 });
    const auto fx = g.addControl("Reverb 1");
    g.connect(mic, strip);
    g.connect(strip, out);
    CHECK(!g.connect(strip, fx));
    CHECK(!g.connect(fx, out));
    CHECK(rig.engine.commit(g));
    rig.setInput(0, 1.0f);
    g.state(fx)->gainDb.store(-100.0f);
    g.state(fx)->mute.store(true);
    rig.run();
    CHECK_NEAR(rig.last(0), kCentre, 1e-5);
}
