// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
// The level meters' scale, colours and ballistics as plain functions (no JUCE), so that
// they can be tested. LevelMeter.h draws them.
#pragma once

#include <algorithm>
#include <cmath>
#include <vector>

namespace meter {

// Colour zones, in dBFS of the sample peak: green up to -18, yellow to -9, orange to -3,
// red above. The scale runs from kFloorDb to 0 dBFS.
inline constexpr float kFloorDb = -60.0f;
inline constexpr float kGreenMaxDb = -18.0f;
inline constexpr float kYellowMaxDb = -9.0f;
inline constexpr float kOrangeMaxDb = -3.0f;
// A sample at or above this latches the clip indicator (until it is clicked).
inline constexpr float kClipDb = -0.1f;
inline constexpr float kSilenceDb = -100.0f; // what silence reads as

// Ballistics: an instant attack, a release of 20 dB per second; the peak marker holds for
// 1.5 s and then falls at 30 dB per second (never below the level).
inline constexpr float kReleaseDbPerSecond = 20.0f;
inline constexpr double kPeakHoldSeconds = 1.5;
inline constexpr float kPeakFallDbPerSecond = 30.0f;

enum class Zone { Green, Yellow, Orange, Red };

constexpr Zone zoneOf(float db) noexcept
{
    return db <= kGreenMaxDb ? Zone::Green : db <= kYellowMaxDb ? Zone::Yellow : db <= kOrangeMaxDb ? Zone::Orange : Zone::Red;
}

// Linear gain to dBFS, kSilenceDb for silence (and for NaN), at most +12 dB.
inline float gainToDb(float gain) noexcept
{
    if (!(gain > 0.0f)) return kSilenceDb;
    return std::clamp(20.0f * std::log10(gain), kSilenceDb, 12.0f);
}

// One LED segment: it lights while the level is above bottomDb.
struct Segment
{
    float bottomDb;
    float topDb;
    Zone zone;
};

// About `count` segments from kFloorDb to 0 dBFS, bottom first. The zone borders are
// segment borders: green gets half of the segments, yellow a quarter, orange a sixth and
// red the rest (at least one each), so the loud end has the finer steps.
inline std::vector<Segment> layoutSegments(int count)
{
    count = std::max(count, 8);
    const int red = std::max(1, static_cast<int>(std::lround(count / 12.0)));
    const int orange = std::max(1, static_cast<int>(std::lround(count / 6.0)));
    const int yellow = std::max(1, static_cast<int>(std::lround(count / 4.0)));
    const int green = std::max(1, count - red - orange - yellow);
    std::vector<Segment> segments;
    segments.reserve(static_cast<std::size_t>(green + yellow + orange + red));
    const auto add = [&](float from, float to, int n, Zone zone) {
        for (int i = 0; i < n; ++i)
            segments.push_back({ from + (to - from) * static_cast<float>(i) / static_cast<float>(n),
                                 from + (to - from) * static_cast<float>(i + 1) / static_cast<float>(n), zone });
    };
    add(kFloorDb, kGreenMaxDb, green, Zone::Green);
    add(kGreenMaxDb, kYellowMaxDb, yellow, Zone::Yellow);
    add(kYellowMaxDb, kOrangeMaxDb, orange, Zone::Orange);
    add(kOrangeMaxDb, 0.0f, red, Zone::Red);
    return segments;
}

// How many segments (from the bottom) a level lights.
inline int litSegments(const std::vector<Segment>& segments, float db) noexcept
{
    int n = 0;
    while (n < static_cast<int>(segments.size()) && db > segments[static_cast<std::size_t>(n)].bottomDb) ++n;
    return n;
}

// One channel's displayed level, peak marker and clip latch. update() takes the sample
// peak since the previous call and the seconds that passed, so the movement does not
// depend on how often it is called.
struct Ballistics
{
    float levelDb = kSilenceDb;
    float peakDb = kSilenceDb;
    double peakAge = 0.0; // seconds since peakDb was reached
    bool clipped = false;

    void update(float peakGain, double seconds) noexcept
    {
        seconds = std::max(seconds, 0.0);
        const float in = gainToDb(peakGain);
        levelDb = in >= levelDb ? in : std::max(in, levelDb - kReleaseDbPerSecond * static_cast<float>(seconds));
        if (in >= peakDb) {
            peakDb = in;
            peakAge = 0.0;
        } else {
            const double before = peakAge;
            peakAge += seconds;
            const double falling = peakAge - std::max(before, kPeakHoldSeconds); // time past the hold
            if (falling > 0.0) peakDb -= kPeakFallDbPerSecond * static_cast<float>(falling);
            peakDb = std::max(peakDb, levelDb);
        }
        if (in >= kClipDb) clipped = true;
    }
};

} // namespace meter
