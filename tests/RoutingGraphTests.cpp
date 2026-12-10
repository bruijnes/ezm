// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#include "Test.h"

#include "ezm/RoutingGraph.h"

using namespace ezm;

TEST_CASE("routing: basic connect and validation")
{
    RoutingGraph g;
    const auto mic = g.addInput("Mic", { 0 });
    const auto strip = g.addStrip("Mic", 1);
    const auto out = g.addOutput("Monitors", { 0, 1 });

    CHECK(g.connect(mic, strip));
    CHECK(g.connect(strip, out));
    CHECK(!g.connect(strip, out));  // duplicate
    CHECK(!g.connect(out, strip));  // output as source
    CHECK(!g.connect(strip, mic));  // input as destination
    CHECK(!g.connect(strip, strip)); // self
    CHECK(g.processingOrder().has_value());
}

TEST_CASE("routing: digital feedback loop is rejected")
{
    RoutingGraph g;
    const auto a = g.addBus("A");
    const auto b = g.addBus("B");
    const auto c = g.addBus("C");
    CHECK(g.connect(a, b));
    CHECK(g.connect(b, c));
    const auto r = g.connect(c, a);
    CHECK(!r);
    CHECK(r.loopPath.size() == 4); // a -> b -> c -> a
}

TEST_CASE("loop prevention: Block refuses mic -> coupled monitors")
{
    RoutingGraph g;
    const auto mic = g.addInput("Mic", { 0 });
    const auto strip = g.addStrip("Mic", 1);
    const auto mix = g.addBus("Monitor mix");
    const auto monitors = g.addOutput("Monitors", { 0, 1 });
    const auto phones = g.addOutput("Headphones", { 2, 3 });

    CHECK(g.addCoupling(monitors, mic, LoopPolicy::Block));
    CHECK(g.connect(mic, strip));
    CHECK(g.connect(strip, mix));
    const auto r = g.connect(mix, monitors);
    CHECK(!r);
    CHECK(r.reason.find("acoustic") != std::string::npos);
    CHECK(g.connect(mix, phones)); // headphones do not leak into the mic
}

TEST_CASE("loop prevention: Block coupling refused when routes already close the loop")
{
    RoutingGraph g;
    const auto mic = g.addInput("Mic", { 0 });
    const auto strip = g.addStrip("Mic", 1);
    const auto monitors = g.addOutput("Monitors", { 0, 1 });
    CHECK(g.connect(mic, strip));
    CHECK(g.connect(strip, monitors));
    CHECK(!g.addCoupling(monitors, mic, LoopPolicy::Block));
    CHECK(g.addCoupling(monitors, mic, LoopPolicy::Dim));
    CHECK(g.activeLoops().size() == 1);
}

TEST_CASE("loop prevention: loops through two rooms are detected")
{
    // Mic A -> speakers B; mic B hears speakers B -> speakers A; mic A hears speakers A.
    RoutingGraph g;
    const auto micA = g.addInput("Mic A", { 0 });
    const auto micB = g.addInput("Mic B", { 1 });
    const auto spkA = g.addOutput("Speakers A", { 0 });
    const auto spkB = g.addOutput("Speakers B", { 1 });
    CHECK(g.addCoupling(spkA, micA, LoopPolicy::Block));
    CHECK(g.addCoupling(spkB, micB, LoopPolicy::Block));
    CHECK(g.connect(micA, spkB));
    CHECK(!g.connect(micB, spkA));
}

TEST_CASE("routing: removing a node removes its routes and couplings")
{
    RoutingGraph g;
    const auto mic = g.addInput("Mic", { 0 });
    const auto strip = g.addStrip("Mic", 1);
    const auto out = g.addOutput("Out", { 0 });
    g.connect(mic, strip);
    g.connect(strip, out);
    g.addCoupling(out, mic, LoopPolicy::Warn);
    CHECK(g.removeNode(strip));
    CHECK(g.routes().empty());
    CHECK(g.couplings().size() == 1);
    CHECK(g.removeNode(out));
    CHECK(g.couplings().empty());
}
