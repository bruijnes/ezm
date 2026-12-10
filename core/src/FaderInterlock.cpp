// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#include "ezm/FaderInterlock.h"

#include "ezm/FaderLaw.h"

namespace ezm {

std::vector<NodeId> FaderInterlock::micStrips(const RoutingGraph& graph, NodeId monitor)
{
    std::vector<NodeId> mics;
    for (const auto& c : graph.couplings()) {
        if (c.output != monitor) continue;
        for (const auto& r : graph.routes())
            if (r.from == c.input && graph.node(r.to)->kind == NodeKind::Strip) mics.push_back(r.to);
    }
    return mics;
}

void FaderInterlock::poll(RoutingGraph& graph, NodeId monitor)
{
    NodeState* monitorState = graph.state(monitor);
    std::vector<NodeState*> mics;
    for (NodeId id : micStrips(graph, monitor)) mics.push_back(graph.state(id));

    // A fader "rose" when it went up since the last poll and is open now. A node seen for
    // the first time (new session, rebuilt graph) is only remembered.
    auto rose = [this](const NodeState* st) {
        const auto it = last_.find(st);
        const float now = st->gainDb.load();
        return it != last_.end() && now > it->second + 1e-4f && now > fader::kMinDb;
    };

    if (monitorState != nullptr && !mics.empty()) {
        const bool monitorRose = rose(monitorState);
        bool micRose = false;
        for (const auto* m : mics) micRose = micRose || rose(m);

        if (monitorRose) {
            for (auto* m : mics) m->gainDb.store(fader::kMinDb);
        } else if (micRose) {
            monitorState->gainDb.store(fader::kMinDb);
        }
    }

    last_.clear();
    if (monitorState != nullptr) last_[monitorState] = monitorState->gainDb.load();
    for (const auto* m : mics) last_[m] = m->gainDb.load();
}

} // namespace ezm
