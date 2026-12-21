// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#pragma once

#include <juce_core/juce_core.h>

#include <atomic>
#include <memory>
#include <vector>

// EZM's watchdog: a thread of its own that checks twice a second that the message thread
// still answers (a message posted to it). When twenty checks in a row go unanswered (ten
// seconds; counted, not timed, so that a computer waking from sleep does not count), EZM's
// window is frozen: a minidump of the whole process is then written to
// %LOCALAPPDATA%\Deep Media\EZM\dumps (the newest few are kept) with a note of the version,
// so that the freeze can be diagnosed afterwards (which thread waits for what). EZM itself
// is left as it is.
//
// The dump is written by a second EZM process (kDumpFlag), not from inside the frozen one:
// MiniDumpWriteDump from within needs the loader lock and the heap, which is just what a
// thread stuck in a driver or Media Foundation may hold, and it would load dbgcore.dll
// into the sick process. The child only reads EZM's memory (its threads pause while it
// does, about a second). Nothing in here ever waits for the message thread.
namespace watchdog {

// The decision, without threads or clocks: tick() once per period from the watchdog's
// thread; pong() from the message thread, when the ping posted to it ran.
class Monitor
{
public:
    enum class Step
    {
        None,  // nothing to do (a ping is pending, not yet for long)
        Ping,  // post a ping to the message thread
        Stuck, // the pending ping has gone unanswered for the limit: once per stall
    };

    explicit Monitor(int periodsUntilStuck) noexcept : limit_(periodsUntilStuck) {}

    Step tick() noexcept;
    void pong() noexcept { pending_ = false; } // any thread
    // Another limit from now on (shutting down: longer, since EZM's threads are stopped then).
    void setLimit(int periodsUntilStuck) noexcept { limit_ = periodsUntilStuck; }

    bool stuck() const noexcept { return stuck_; }
    int stalls() const noexcept { return stalls_; } // how often Stuck was returned

private:
    int limit_;
    std::atomic<bool> pending_{ false }; // a ping was posted and not answered yet
    int unanswered_ = 0;                 // periods the pending ping went unanswered
    bool stuck_ = false;
    int stalls_ = 0;
};

// The dump's name (no extension) for a moment: "EZM-hang-20261221-153012".
juce::String dumpName(const juce::Time& when);
// Of the dump names in a folder (sorted here), those to remove so that `keep` - 1 remain
// (room for the new one): the oldest, by name (they are dated).
std::vector<juce::String> toRemove(std::vector<juce::String> names, int keep);

// The helper's command line: EZM.exe kDumpFlag <process id> <dump file>.
inline constexpr const char* kDumpFlag = "--ezm-write-dump";
// The helper (run from main() for kDumpFlag): writes the minidump of that process to that
// file. Returns a process exit code (0: written).
int runDumpHelper(const juce::StringArray& args);

} // namespace watchdog

class Watchdog final : private juce::Thread
{
public:
    static constexpr int kPeriodMs = 500;
    static constexpr int kStuckAfterMs = 10000;
    static constexpr int kShutdownStuckAfterMs = 60000;
    static constexpr int kKeepDumps = 3;      // on disk
    static constexpr int kMaxDumpsPerRun = 2; // (a stall that comes and goes is dumped again, once)

    // `about`: what the note says about this EZM (its version and build).
    Watchdog(juce::File dumpDirectory, juce::String about);
    ~Watchdog() override;

    // EZM is closing: its threads are stopped (which can take a while) and the message
    // thread no longer answers; a freeze from here on is dumped only after much longer.
    void shuttingDown();

private:
    void run() override;
    void writeDump();

    juce::File directory_;
    juce::String about_;
    std::shared_ptr<watchdog::Monitor> monitor_;
    int written_ = 0;
};
