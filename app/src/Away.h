// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#pragma once

#include <juce_core/juce_core.h>

#include <cstdint>
#include <limits>

// EZM Camera's "away image": when nobody has used the computer for a while, the camera
// shows another image (still or animated GIF) instead of the chosen one, and switches back
// at the first input. Input is the keyboard and mouse of the session EZM runs in
// (systemIdleMs) and EZM's control surface (SurfaceLink: Detector::noteActivity).
// Automatically only with the image source: browser video (a livestream) and the webcam
// show as they are. By hand (the Away button under the preview, Ctrl+0) with any source:
// the away image stays until the person takes it off, input or not.
namespace away {

inline constexpr int kDefaultMinutes = 5;
inline constexpr int kMinMinutes = 1;
inline constexpr int kMaxMinutes = 24 * 60;
inline constexpr int kPresetMinutes[] = { 1, 2, 5, 10, 15, 30 };

inline int clampMinutes(int minutes) noexcept { return juce::jlimit(kMinMinutes, kMaxMinutes, minutes); }

// Milliseconds since the last keyboard or mouse input in this session (Windows:
// GetLastInputInfo, a cheap call; elsewhere 0, never idle).
std::int64_t systemIdleMs();

// The away state, by a monotonic clock in milliseconds that the caller passes in (tests
// use their own). Away: on, the source is the image, and no input for the timeout; or the
// "show now" test is on (the image source still needed); or by hand (any source, whatever
// the input). Message thread.
class Detector
{
public:
    // Each of these returns whether away() changed.
    bool setEnabled(bool on, std::int64_t nowMs);
    bool setTimeoutMinutes(int minutes, std::int64_t nowMs);
    bool setImageSource(bool image, std::int64_t nowMs); // false: browser video, never away
    bool setTest(bool on, std::int64_t nowMs);
    bool setManual(bool on, std::int64_t nowMs); // (input does not end it)
    // Input EZM sees itself (the control surface) at nowMs: back at once.
    bool noteActivity(std::int64_t nowMs);
    // The session's idle time at nowMs (systemIdleMs).
    bool update(std::int64_t nowMs, std::int64_t systemIdleMs);

    bool away() const noexcept { return away_; }
    bool enabled() const noexcept { return enabled_; }
    bool test() const noexcept { return test_; }
    bool manual() const noexcept { return manual_; }
    bool imageSource() const noexcept { return imageSource_; }
    int timeoutMinutes() const noexcept { return minutes_; }
    // The last input seen, on the caller's clock (kNever: none yet).
    static constexpr std::int64_t kNever = std::numeric_limits<std::int64_t>::min();
    std::int64_t lastInputMs() const noexcept { return lastInput_; }

private:
    bool evaluate(std::int64_t nowMs);

    bool enabled_ = false, test_ = false, manual_ = false, imageSource_ = true, away_ = false;
    int minutes_ = kDefaultMinutes;
    std::int64_t lastInput_ = kNever;
};

} // namespace away
