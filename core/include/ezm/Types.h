// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#pragma once

#include <cstdint>

namespace ezm {

using NodeId = std::uint32_t;
inline constexpr NodeId kInvalidNode = 0;

// Input:  a group of (virtual) device input channels, e.g. "Mic 1" or "Spotify (bridge)".
// Strip:  a mixer channel with inserts (VST), fader, pan, mute, solo. Always stereo out.
// Bus:    a summing point (monitor mix, stream mix, ...).
// Output: a group of (virtual) device output channels, e.g. "Monitors L/R".
// Control: a fader without audio (an "FX fader"): the app maps its level and mute onto
//         plugin parameters. No routes; the engine leaves it out of the render plan.
enum class NodeKind { Input, Strip, Bus, Output, Control };

inline constexpr int kMaxChannelsPerNode = 8;

} // namespace ezm
