// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#include "../Test.h"

#include "Watchdog.h"

using watchdog::Monitor;
using Step = Monitor::Step;

TEST_CASE("watchdog: a message thread that answers is never stuck")
{
    Monitor m(10);
    for (int i = 0; i < 100; ++i) {
        CHECK(m.tick() == Step::Ping); // the last ping was answered: the next
        m.pong();                      // (answered before the next period)
    }
    CHECK(!m.stuck());
    CHECK(m.stalls() == 0);
}

TEST_CASE("watchdog: a slow answer is not a stall; none for the limit is, reported once")
{
    Monitor m(10);
    CHECK(m.tick() == Step::Ping);
    // Busy for a few periods, then it answers: no stall.
    for (int i = 0; i < 9; ++i) CHECK(m.tick() == Step::None);
    CHECK(!m.stuck());
    m.pong();
    CHECK(m.tick() == Step::Ping);
    // No answer at all: Stuck at the tenth period after the ping, then quiet.
    for (int i = 0; i < 9; ++i) CHECK(m.tick() == Step::None);
    CHECK(m.tick() == Step::Stuck);
    CHECK(m.stuck());
    CHECK(m.stalls() == 1);
    for (int i = 0; i < 50; ++i) CHECK(m.tick() == Step::None); // (not dumped again and again)
    CHECK(m.stalls() == 1);
}

TEST_CASE("watchdog: a stall that passes is over at the next answer, and a new one counts again")
{
    Monitor m(3);
    CHECK(m.tick() == Step::Ping);
    CHECK(m.tick() == Step::None);
    CHECK(m.tick() == Step::None);
    CHECK(m.tick() == Step::Stuck);
    m.pong(); // the thread came back
    CHECK(m.tick() == Step::Ping);
    CHECK(!m.stuck());
    CHECK(m.tick() == Step::None);
    CHECK(m.tick() == Step::None);
    CHECK(m.tick() == Step::Stuck);
    CHECK(m.stalls() == 2);
}

TEST_CASE("watchdog: the dump's name is dated; the oldest make room for a new one")
{
    CHECK(watchdog::dumpName(juce::Time(2026, 11, 21, 15, 30, 12)) == "EZM-hang-20261221-153012"); // (months from 0)
    const std::vector<juce::String> none;
    CHECK(watchdog::toRemove(none, 3).empty());
    CHECK(watchdog::toRemove({ "EZM-hang-20261221-153012" }, 3).empty());
    CHECK(watchdog::toRemove({ "EZM-hang-20261221-153012", "EZM-hang-20261220-090000" }, 3).empty());
    // Three there, three to keep: two must remain beside the new one (the two newest).
    const auto gone = watchdog::toRemove({ "EZM-hang-20261221-153012", "EZM-hang-20261220-090000", "EZM-hang-20261101-120000" }, 3);
    CHECK(gone.size() == 1);
    CHECK(!gone.empty() && gone.front() == "EZM-hang-20261101-120000");
    // Unsorted, more than kept: all but the newest two go, oldest first.
    const auto many = watchdog::toRemove({ "EZM-hang-20261221-153012", "EZM-hang-20261101-120000", "EZM-hang-20261220-090000",
                                           "EZM-hang-20261215-000000", "EZM-hang-20261219-235959" },
                                         3);
    CHECK(many.size() == 3);
    CHECK(many.size() == 3 && many[0] == "EZM-hang-20261101-120000" && many[1] == "EZM-hang-20261215-000000"
          && many[2] == "EZM-hang-20261219-235959");
    CHECK(watchdog::toRemove({ "a", "b" }, 1).size() == 2); // keep 1: only the new one stays
}
