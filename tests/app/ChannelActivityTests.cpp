// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#include "../Test.h"

#include "ChannelActivity.h"

using activity::classify;
using activity::Facts;
using activity::Reason;

TEST_CASE("activity: a strip routed nowhere is inactive, whatever its signal")
{
    CHECK(classify(Facts{ false, false, 120.0, 0.5 }) == Reason::Unrouted);
    CHECK(classify(Facts{ false, true, 120.0, 0.5 }) == Reason::Unrouted); // MIC/plugins too
    CHECK(classify(Facts{ false, false, 2.0, -1.0 }) == Reason::Unrouted); // just started
}

TEST_CASE("activity: silent for a minute is inactive, a recent signal is not")
{
    CHECK(classify(Facts{ true, false, 300.0, -1.0 }) == Reason::Silent);
    CHECK(classify(Facts{ true, false, 300.0, 61.0 }) == Reason::Silent);
    CHECK(classify(Facts{ true, false, 300.0, 59.0 }) == Reason::Active);
    CHECK(classify(Facts{ true, false, 300.0, 0.0 }) == Reason::Active);
}

TEST_CASE("activity: shorter than a minute running, the whole time watched counts")
{
    CHECK(classify(Facts{ true, false, 30.0, -1.0 }) == Reason::Silent);
    CHECK(classify(Facts{ true, false, 30.0, 20.0 }) == Reason::Active);
    // Under 10 s: routing only.
    CHECK(classify(Facts{ true, false, 5.0, -1.0 }) == Reason::Active);
}

TEST_CASE("activity: MIC and plugin strips are never inactive for silence")
{
    CHECK(classify(Facts{ true, true, 300.0, -1.0 }) == Reason::Active);
}

TEST_CASE("activity: tracker keeps the last time above -60 dBFS per key")
{
    activity::Tracker t;
    t.observe("In 1", 0.5f, 100.0);
    t.observe("In 2", 0.0005f, 100.0); // below -60 dBFS
    t.observe("In 1", 0.0f, 150.0);
    t.observe("In 2", 0.0f, 150.0);

    auto f1 = t.facts("In 1", 170.0);
    CHECK_NEAR(f1.observedSeconds, 70.0, 1e-9);
    CHECK_NEAR(f1.secondsSinceSignal, 70.0, 1e-9);
    CHECK(classify(f1) == Reason::Silent);

    auto f2 = t.facts("In 2", 170.0);
    CHECK(f2.secondsSinceSignal < 0.0);
    CHECK(classify(f2) == Reason::Silent);

    t.observe("In 1", 0.01f, 165.0);
    CHECK(classify(t.facts("In 1", 170.0)) == Reason::Active);

    // A key never seen counts as just started: routing only.
    CHECK(classify(t.facts("Unknown", 170.0)) == Reason::Active);
}
