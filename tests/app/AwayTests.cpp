// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#include "../Test.h"

#include "Away.h"

namespace {

constexpr std::int64_t kMinute = 60'000;

// A detector that is on with a 5-minute timeout; the clock starts at t0 with fresh input.
struct Fixture
{
    static constexpr std::int64_t t0 = 1'000'000;
    away::Detector d;
    std::int64_t lastInput = t0;
    Fixture()
    {
        d.setEnabled(true, t0);
        d.setTimeoutMinutes(5, t0);
        d.update(t0, 0);
    }
    // The session's idle time at `now`, given the last keyboard / mouse input.
    bool at(std::int64_t now) { return d.update(now, now - lastInput); }
};

} // namespace

TEST_CASE("away: goes away exactly at the timeout")
{
    Fixture f;
    CHECK(!f.d.away());
    CHECK(!f.at(Fixture::t0 + kMinute));
    CHECK(!f.at(Fixture::t0 + 5 * kMinute - 1));
    CHECK(!f.d.away());
    CHECK(f.at(Fixture::t0 + 5 * kMinute)); // changed
    CHECK(f.d.away());
    CHECK(!f.at(Fixture::t0 + 6 * kMinute)); // still away: no change
    CHECK(f.d.away());
    CHECK(f.d.lastInputMs() == Fixture::t0);
}

TEST_CASE("away: back at the first input")
{
    Fixture f;
    f.at(Fixture::t0 + 10 * kMinute);
    CHECK(f.d.away());
    f.lastInput = Fixture::t0 + 10 * kMinute + 500; // a key press
    CHECK(f.at(Fixture::t0 + 10 * kMinute + 600));
    CHECK(!f.d.away());
    // And away again a full timeout after that input, not before.
    CHECK(!f.at(f.lastInput + 5 * kMinute - 1));
    CHECK(f.at(f.lastInput + 5 * kMinute));
}

TEST_CASE("away: the same idle reading stays away")
{
    // The session's idle time is what was seen last: a poll that reports less idle time
    // than before means input; the same last input stays away.
    Fixture f;
    f.at(Fixture::t0 + 7 * kMinute);
    CHECK(f.d.away());
    CHECK(!f.d.update(Fixture::t0 + 8 * kMinute, 8 * kMinute)); // the same last input
    CHECK(f.d.away());
}

TEST_CASE("away: off never goes away; turning it on while idle goes away at once")
{
    Fixture f;
    f.d.setEnabled(false, Fixture::t0);
    CHECK(!f.at(Fixture::t0 + 60 * kMinute));
    CHECK(!f.d.away());
    CHECK(f.d.setEnabled(true, Fixture::t0 + 60 * kMinute));
    CHECK(f.d.away());
    CHECK(f.d.setEnabled(false, Fixture::t0 + 60 * kMinute));
    CHECK(!f.d.away());
}

TEST_CASE("away: changing the timeout while away")
{
    Fixture f;
    f.at(Fixture::t0 + 6 * kMinute);
    CHECK(f.d.away());
    // Longer than the idle time so far: present again until the new timeout.
    CHECK(f.d.setTimeoutMinutes(10, Fixture::t0 + 6 * kMinute));
    CHECK(!f.d.away());
    CHECK(!f.at(Fixture::t0 + 10 * kMinute - 1));
    CHECK(f.at(Fixture::t0 + 10 * kMinute));
    // Shorter: still away.
    CHECK(!f.d.setTimeoutMinutes(2, Fixture::t0 + 10 * kMinute));
    CHECK(f.d.away());
    // Shortening while present can make the person away at once.
    Fixture g;
    g.at(Fixture::t0 + 3 * kMinute);
    CHECK(!g.d.away());
    CHECK(g.d.setTimeoutMinutes(2, Fixture::t0 + 3 * kMinute));
    CHECK(g.d.away());
}

TEST_CASE("away: timeout limits")
{
    away::Detector d;
    CHECK(d.timeoutMinutes() == away::kDefaultMinutes);
    d.setTimeoutMinutes(0, 0);
    CHECK(d.timeoutMinutes() == away::kMinMinutes);
    d.setTimeoutMinutes(-5, 0);
    CHECK(d.timeoutMinutes() == away::kMinMinutes);
    d.setTimeoutMinutes(100000, 0);
    CHECK(d.timeoutMinutes() == away::kMaxMinutes);
    d.setTimeoutMinutes(45, 0);
    CHECK(d.timeoutMinutes() == 45);
}

TEST_CASE("away: no input seen yet is not away")
{
    away::Detector d;
    CHECK(!d.setEnabled(true, 0));
    CHECK(!d.away());
    CHECK(d.lastInputMs() == away::Detector::kNever);
    // The first poll: idle for an hour already (as in a session nobody is signed in to).
    CHECK(d.update(3'600'000, 3'600'000));
    CHECK(d.away());
}

TEST_CASE("away: control surface activity counts as input")
{
    Fixture f;
    // Keyboard and mouse idle, but the surface is used: present.
    CHECK(!f.d.noteActivity(Fixture::t0 + 4 * kMinute));
    CHECK(!f.at(Fixture::t0 + 8 * kMinute));
    CHECK(!f.d.away());
    CHECK(f.at(Fixture::t0 + 9 * kMinute)); // five minutes after the surface
    CHECK(f.d.away());
    // Back at once on the surface.
    CHECK(f.d.noteActivity(Fixture::t0 + 20 * kMinute));
    CHECK(!f.d.away());
    // An older idle reading does not undo it.
    CHECK(!f.at(Fixture::t0 + 20 * kMinute + 100));
    CHECK(!f.d.away());
}

TEST_CASE("away: never with browser video")
{
    Fixture f;
    CHECK(!f.d.setImageSource(false, Fixture::t0));
    CHECK(!f.at(Fixture::t0 + 60 * kMinute));
    CHECK(!f.d.away());
    CHECK(!f.d.setTest(true, Fixture::t0 + 60 * kMinute)); // not even the test
    CHECK(!f.d.away());
    f.d.setTest(false, Fixture::t0 + 60 * kMinute);
    // Back to the image source while idle: away at once; to browser video: present.
    CHECK(f.d.setImageSource(true, Fixture::t0 + 60 * kMinute));
    CHECK(f.d.away());
    CHECK(f.d.setImageSource(false, Fixture::t0 + 61 * kMinute));
    CHECK(!f.d.away());
}

TEST_CASE("away: the test shows it now, also when off, and input does not end it")
{
    Fixture f;
    f.d.setEnabled(false, Fixture::t0);
    CHECK(f.d.setTest(true, Fixture::t0));
    CHECK(f.d.away());
    CHECK(!f.d.noteActivity(Fixture::t0 + 1));
    CHECK(f.d.away());
    CHECK(f.d.setTest(false, Fixture::t0 + 2));
    CHECK(!f.d.away());
}
