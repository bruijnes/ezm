// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#pragma once

#include <juce_core/juce_core.h>

#include <algorithm>
#include <map>

// Which channels are in use, for "Hide inactive" in the Faders dialog.
// A channel is inactive when it feeds nothing, or when its input stayed below -60 dBFS
// for the last minute. MIC channels and channels with plugins are deliberate: silence
// alone never makes them inactive.
namespace activity {

inline constexpr float kSignalThreshold = 0.001f; // -60 dBFS
inline constexpr double kWindowSeconds = 60.0;     // silent this long: inactive
inline constexpr double kMinObservedSeconds = 10.0; // watched less: judge by routing only

enum class Reason { Active, Unrouted, Silent };

struct Facts
{
    bool routed = true;            // the strip feeds at least one bus or output
    bool exemptFromSignal = false; // MIC or plugins: never inactive for silence
    double observedSeconds = 0.0;  // how long the input has been watched
    double secondsSinceSignal = -1.0; // < 0: no signal seen while watched
};

inline Reason classify(const Facts& f) noexcept
{
    if (!f.routed) return Reason::Unrouted;
    if (f.exemptFromSignal || f.observedSeconds < kMinObservedSeconds) return Reason::Active;
    const double silentFor = f.secondsSinceSignal < 0.0 ? f.observedSeconds : f.secondsSinceSignal;
    // Silent for the whole window (or the whole time watched, when that is shorter).
    return silentFor >= std::min(kWindowSeconds, f.observedSeconds) ? Reason::Silent : Reason::Active;
}

// Last time each channel (by Session strip key, which survives graph rebuilds) had input
// signal. Fed from the GUI timer with the strips' input peaks.
class Tracker
{
public:
    void observe(const juce::String& key, float peak, double now)
    {
        auto [it, added] = channels_.try_emplace(key, Channel{ now, -1.0 });
        if (peak > kSignalThreshold) it->second.lastSignal = now;
    }

    // The signal part of Facts; routing and exemptions are filled in by the caller.
    Facts facts(const juce::String& key, double now) const
    {
        Facts f;
        if (const auto it = channels_.find(key); it != channels_.end()) {
            f.observedSeconds = now - it->second.firstSeen;
            if (it->second.lastSignal >= 0.0) f.secondsSinceSignal = now - it->second.lastSignal;
        }
        return f;
    }

private:
    struct Channel
    {
        double firstSeen;
        double lastSignal; // < 0: never
    };
    std::map<juce::String, Channel> channels_;
};

} // namespace activity
