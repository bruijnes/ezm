// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#include "Away.h"

#include <algorithm>

#if JUCE_WINDOWS
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#pragma comment(lib, "user32.lib")
#endif

namespace away {

std::int64_t systemIdleMs()
{
#if JUCE_WINDOWS
    LASTINPUTINFO info = { sizeof info, 0 };
    if (!GetLastInputInfo(&info)) return 0;
    return static_cast<std::int64_t>(static_cast<DWORD>(GetTickCount() - info.dwTime)); // (wraps with the tick count)
#else
    return 0;
#endif
}

bool Detector::setEnabled(bool on, std::int64_t nowMs)
{
    enabled_ = on;
    return evaluate(nowMs);
}

bool Detector::setTimeoutMinutes(int minutes, std::int64_t nowMs)
{
    minutes_ = clampMinutes(minutes);
    return evaluate(nowMs);
}

bool Detector::setImageSource(bool image, std::int64_t nowMs)
{
    imageSource_ = image;
    return evaluate(nowMs);
}

bool Detector::setTest(bool on, std::int64_t nowMs)
{
    test_ = on;
    return evaluate(nowMs);
}

bool Detector::setManual(bool on, std::int64_t nowMs)
{
    manual_ = on;
    return evaluate(nowMs);
}

bool Detector::noteActivity(std::int64_t nowMs)
{
    lastInput_ = std::max(lastInput_, nowMs);
    return evaluate(nowMs);
}

bool Detector::update(std::int64_t nowMs, std::int64_t systemIdleMs)
{
    lastInput_ = std::max(lastInput_, nowMs - std::max<std::int64_t>(0, systemIdleMs));
    return evaluate(nowMs);
}

bool Detector::evaluate(std::int64_t nowMs)
{
    const bool idle = lastInput_ != kNever && nowMs - lastInput_ >= static_cast<std::int64_t>(minutes_) * 60'000;
    const bool away = manual_ || (imageSource_ && (test_ || (enabled_ && idle)));
    if (away == away_) return false;
    away_ = away;
    return true;
}

} // namespace away
