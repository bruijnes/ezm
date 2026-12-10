// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#pragma once

// Keeps EZM a realtime audio process when its window is hidden or minimised. Windows 11
// treats a process without a visible window as background work: it may run it in
// efficiency mode (EcoQoS: lower clocks, efficiency cores) and stops honouring its 1 ms
// timer resolution. For a mixer that means late callbacks and audible ticks. This opts
// the process out of both and raises its priority class. No-op elsewhere.
namespace RealtimeProcess {
void enable();
}
