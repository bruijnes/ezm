// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#include "Test.h"

#include "ezm/FaderInterlock.h"
#include "ezm/FaderLaw.h"

using namespace ezm;

namespace {

struct Setup
{
    RoutingGraph g;
    NodeId micIn, mic, musicIn, music, monitors;
    FaderInterlock lock;

    Setup()
    {
        micIn = g.addInput("Mic", { 0 });
        mic = g.addStrip("Mic", 1);
        musicIn = g.addInput("Music", { 1 });
        music = g.addStrip("Music", 1);
        monitors = g.addOutput("Monitors", { 0, 1 });
        g.connect(micIn, mic);
        g.connect(musicIn, music);
        g.connect(mic, monitors);
        g.connect(music, monitors);
        g.addCoupling(monitors, micIn, LoopPolicy::Dim);
        lock.poll(g, monitors); // baseline
    }

    float gain(NodeId id) { return g.state(id)->gainDb.load(); }
    void set(NodeId id, float db) { g.state(id)->gainDb.store(db); }
};

} // namespace

TEST_CASE("interlock: first poll only remembers, never moves faders")
{
    Setup s; // both at 0 dB after the baseline poll
    CHECK_NEAR(s.gain(s.mic), 0.0, 1e-6);
    CHECK_NEAR(s.gain(s.monitors), 0.0, 1e-6);
}

TEST_CASE("interlock: raising the monitors closes the mics, and vice versa")
{
    Setup s;
    s.set(s.monitors, 3.0f);
    s.lock.poll(s.g, s.monitors);
    CHECK(s.gain(s.mic) <= fader::kMinDb);
    CHECK_NEAR(s.gain(s.monitors), 3.0, 1e-6);
    CHECK_NEAR(s.gain(s.music), 0.0, 1e-6); // not a mic: untouched

    s.set(s.mic, -10.0f); // open the mic
    s.lock.poll(s.g, s.monitors);
    CHECK(s.gain(s.monitors) <= fader::kMinDb);
    CHECK_NEAR(s.gain(s.mic), -10.0, 1e-6);

    s.lock.poll(s.g, s.monitors); // its own change does not bounce back
    CHECK_NEAR(s.gain(s.mic), -10.0, 1e-6);
}

TEST_CASE("interlock: moving down never acts; monitors win a tie")
{
    Setup s;
    s.set(s.mic, -20.0f);
    s.lock.poll(s.g, s.monitors);
    CHECK_NEAR(s.gain(s.monitors), 0.0, 1e-6);

    s.set(s.mic, -5.0f);
    s.set(s.monitors, 2.0f);
    s.lock.poll(s.g, s.monitors);
    CHECK_NEAR(s.gain(s.monitors), 2.0, 1e-6);
    CHECK(s.gain(s.mic) <= fader::kMinDb);
}

TEST_CASE("interlock: no coupling, no lock")
{
    Setup s;
    s.g.removeCoupling(s.monitors, s.micIn);
    s.set(s.monitors, 5.0f);
    s.lock.poll(s.g, s.monitors);
    CHECK_NEAR(s.gain(s.mic), 0.0, 1e-6);
}
