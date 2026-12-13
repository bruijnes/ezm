// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
// The level meters' scale, colours and ballistics as plain functions (no JUCE), so that
// they can be tested. LevelMeter.h draws them.
#pragma once

#include <algorithm>
#include <cmath>
#include <deque>
#include <string>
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

// Ballistics: an instant attack, a release of 20 dB per second. The peak marker and the
// readout show the highest sample peak of the last few seconds: the peak hold, which the
// person chooses (kPeakHoldChoices; 0 holds until the meter is reset). A Ballistics on its
// own holds kPeakWindowSeconds.
inline constexpr float kReleaseDbPerSecond = 20.0f;
inline constexpr double kPeakWindowSeconds = 0.8;
inline constexpr double kPeakHoldChoices[] = { 0.8, 1.5, 3.0, 0.0 };
inline constexpr double kDefaultPeakHoldSeconds = 1.5;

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

// The highest of the peaks added in the last `window` seconds: a true sliding window, not
// a decay. add() takes a peak and the seconds since the previous add(); a peak counts until
// exactly `window` seconds after it was added (window <= 0: for good). Only the peaks that
// can still become the maximum are kept (each lower than the one before it), so a few
// entries at most.
class PeakWindow
{
public:
    void add(float db, double seconds, double window = kPeakWindowSeconds)
    {
        now_ += std::max(seconds, 0.0);
        while (!entries_.empty() && entries_.back().db <= db) entries_.pop_back();
        entries_.push_back({ now_, db });
        // The newest entry is always younger than the window, so the queue never empties.
        // The margin absorbs the rounding of the summed tick times.
        if (window > 0.0)
            while (now_ - entries_.front().time >= window - 1e-9) entries_.pop_front();
    }

    float maxDb() const noexcept { return entries_.empty() ? kSilenceDb : entries_.front().db; }

private:
    struct Entry
    {
        double time;
        float db;
    };
    std::deque<Entry> entries_;
    double now_ = 0.0;
};

// One channel's displayed level, peak marker and clip latch. update() takes the sample
// peak since the previous call and the seconds that passed, so the movement does not
// depend on how often it is called.
struct Ballistics
{
    float levelDb = kSilenceDb;
    float peakDb = kSilenceDb; // the highest sample peak of the last holdSeconds
    bool clipped = false;
    double holdSeconds = kPeakWindowSeconds; // 0: hold until reset
    PeakWindow window;

    void update(float peakGain, double seconds)
    {
        seconds = std::max(seconds, 0.0);
        const float in = gainToDb(peakGain);
        levelDb = in >= levelDb ? in : std::max(in, levelDb - kReleaseDbPerSecond * static_cast<float>(seconds));
        window.add(in, seconds, holdSeconds);
        peakDb = window.maxDb();
        if (in >= kClipDb) clipped = true;
    }
};

// The peak readout: dBFS in tenths, as shown ("-12.3", "+1.5", "-inf" for silence).
// readoutTenths() is what the text is made of, so a readout only changes when it does.
inline constexpr int kSilentTenths = -10000;

inline int readoutTenths(float db) noexcept
{
    if (!(db > kSilenceDb)) return kSilentTenths;
    return static_cast<int>(std::lround(db * 10.0f));
}

inline std::string formatReadout(int tenths)
{
    if (tenths <= kSilentTenths) return "-inf";
    const int magnitude = std::abs(tenths);
    std::string text = tenths < 0 ? "-" : tenths > 0 ? "+" : "";
    return text + std::to_string(magnitude / 10) + "." + std::to_string(magnitude % 10);
}

} // namespace meter
