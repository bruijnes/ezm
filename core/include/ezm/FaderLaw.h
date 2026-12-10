// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#pragma once

#include <algorithm>
#include <cmath>
#include <limits>

namespace ezm::fader {

inline constexpr float kMinDb = -100.0f; // treated as -inf (silence)
inline constexpr float kMaxDb = 10.0f;

inline float dbToGain(float db) noexcept
{
    return db <= kMinDb ? 0.0f : std::pow(10.0f, db / 20.0f);
}

inline float gainToDb(float gain) noexcept
{
    return gain <= 0.0f ? kMinDb : 20.0f * std::log10(gain);
}

// Console-style taper: unity (0 dB) at 75% travel, +10 dB at the top.
namespace detail {
struct Point { float pos, db; };
inline constexpr Point kCurve[] = {
    { 0.00f, kMinDb }, { 0.05f, -60.0f }, { 0.25f, -30.0f },
    { 0.50f, -10.0f }, { 0.75f, 0.0f },   { 1.00f, kMaxDb },
};
inline constexpr int kNumPoints = sizeof(kCurve) / sizeof(kCurve[0]);
} // namespace detail

inline float positionToDb(float pos) noexcept
{
    using namespace detail;
    if (pos <= 0.0f) return kMinDb;
    if (pos >= 1.0f) return kMaxDb;
    for (int i = 1; i < kNumPoints; ++i)
        if (pos <= kCurve[i].pos) {
            const auto& a = kCurve[i - 1];
            const auto& b = kCurve[i];
            return a.db + (pos - a.pos) / (b.pos - a.pos) * (b.db - a.db);
        }
    return kMaxDb;
}

inline float dbToPosition(float db) noexcept
{
    using namespace detail;
    if (db <= kMinDb) return 0.0f;
    if (db >= kMaxDb) return 1.0f;
    for (int i = 1; i < kNumPoints; ++i)
        if (db <= kCurve[i].db) {
            const auto& a = kCurve[i - 1];
            const auto& b = kCurve[i];
            return a.pos + (db - a.db) / (b.db - a.db) * (b.pos - a.pos);
        }
    return 1.0f;
}

// The same taper with the top of the travel at `maxDb` instead of +10 dB (e.g. 0 dB
// for a console without gain above unity): the whole curve is stretched over the
// full travel, so no resolution is lost.
inline float positionToDb(float pos, float maxDb) noexcept
{
    return positionToDb(pos * dbToPosition(maxDb));
}

inline float dbToPosition(float db, float maxDb) noexcept
{
    const float top = dbToPosition(maxDb);
    return top <= 0.0f ? 0.0f : std::min(1.0f, dbToPosition(db) / top);
}

} // namespace ezm::fader
