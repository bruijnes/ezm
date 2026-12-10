// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#pragma once

#include <juce_core/juce_core.h>

// Version and build shown in the GUI. The commit and its date are written into this file
// by `git archive` (export-subst in .gitattributes), which is how release and test builds
// are made; a build from a plain checkout shows "dev".
namespace BuildInfo {

inline constexpr const char* kCommitRaw = "$Format:%h$";
inline constexpr const char* kDateRaw = "$Format:%ci$";

inline bool stamped() { return !juce::String(kCommitRaw).startsWith("$Format"); }

// "0.2.0"
inline juce::String version() { return JUCE_APPLICATION_VERSION_STRING; }

// "2026-12-07 01:43 · a8db95b", or "dev"
inline juce::String build()
{
    if (!stamped()) return "dev";
    return juce::String(kDateRaw).substring(0, 16) + juce::String::fromUTF8(" \xc2\xb7 ") + kCommitRaw;
}

// "EZM 0.2.0 (2026-12-07 01:43 · a8db95b)"
inline juce::String full() { return "EZM " + version() + " (" + build() + ")"; }

} // namespace BuildInfo
