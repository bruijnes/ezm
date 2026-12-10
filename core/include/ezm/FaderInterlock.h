// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#pragma once

#include "RoutingGraph.h"

#include <unordered_map>

namespace ezm {

// Loop prevention by locking faders: the monitor output and the microphone strips
// acoustically coupled to it (LoopPolicy::Dim/Block/Warn alike) exclude each other.
// Raising the monitor fader closes the mic faders; raising a mic fader closes the
// monitor fader. Only upward moves act; whatever moved last wins. Runs on the control
// thread: call poll() regularly (it sees changes from GUI, surface and sessions alike).
class FaderInterlock
{
public:
    void poll(RoutingGraph& graph, NodeId monitor);

    // The mic strips locked against `monitor`.
    static std::vector<NodeId> micStrips(const RoutingGraph& graph, NodeId monitor);

private:
    std::unordered_map<const NodeState*, float> last_;
};

} // namespace ezm
