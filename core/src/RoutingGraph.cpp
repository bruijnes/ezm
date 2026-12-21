// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#include "ezm/RoutingGraph.h"

#include <algorithm>
#include <deque>
#include <unordered_map>

namespace ezm {

const char* toString(NodeKind kind)
{
    switch (kind) {
    case NodeKind::Input: return "input";
    case NodeKind::Strip: return "strip";
    case NodeKind::Bus: return "bus";
    case NodeKind::Output: return "output";
    case NodeKind::Control: return "control";
    }
    return "?";
}

NodeId RoutingGraph::addNode(NodeKind kind, std::string name, int numChannels, std::vector<int> deviceChannels)
{
    NodeDesc d;
    d.id = nextId_++;
    d.kind = kind;
    d.name = std::move(name);
    d.numChannels = std::clamp(numChannels, 1, kMaxChannelsPerNode);
    d.deviceChannels = std::move(deviceChannels);
    nodes_.push_back(std::move(d));
    return nodes_.back().id;
}

NodeId RoutingGraph::addInput(std::string name, std::vector<int> deviceChannels)
{
    const int n = static_cast<int>(deviceChannels.size());
    return addNode(NodeKind::Input, std::move(name), n, std::move(deviceChannels));
}

NodeId RoutingGraph::addOutput(std::string name, std::vector<int> deviceChannels)
{
    const int n = static_cast<int>(deviceChannels.size());
    return addNode(NodeKind::Output, std::move(name), n, std::move(deviceChannels));
}

NodeId RoutingGraph::addStrip(std::string name, int numChannels, bool monoSource)
{
    // Strips are mono or stereo; wider sources go through a bus.
    const int channels = std::clamp(numChannels, 1, 2);
    const NodeId id = addNode(NodeKind::Strip, std::move(name), channels, {});
    for (auto& n : nodes_)
        if (n.id == id) n.monoSource = monoSource && channels == 2;
    return id;
}

NodeId RoutingGraph::addBus(std::string name, int numChannels)
{
    return addNode(NodeKind::Bus, std::move(name), numChannels, {});
}

NodeId RoutingGraph::addControl(std::string name)
{
    return addNode(NodeKind::Control, std::move(name), 1, {});
}

bool RoutingGraph::removeNode(NodeId id)
{
    auto it = std::find_if(nodes_.begin(), nodes_.end(), [id](const NodeDesc& n) { return n.id == id; });
    if (it == nodes_.end()) return false;
    nodes_.erase(it);
    std::erase_if(routes_, [id](const Route& r) { return r.from == id || r.to == id; });
    std::erase_if(couplings_, [id](const AcousticCoupling& c) { return c.output == id || c.input == id; });
    return true;
}

const NodeDesc* RoutingGraph::node(NodeId id) const
{
    for (const auto& n : nodes_)
        if (n.id == id) return &n;
    return nullptr;
}

NodeState* RoutingGraph::state(NodeId id) const
{
    const auto* n = node(id);
    return n ? n->state.get() : nullptr;
}

const Route* RoutingGraph::route(NodeId from, NodeId to) const
{
    for (const auto& r : routes_)
        if (r.from == from && r.to == to) return &r;
    return nullptr;
}

std::vector<NodeId> RoutingGraph::nodesOfKind(NodeKind kind) const
{
    std::vector<NodeId> ids;
    for (const auto& n : nodes_)
        if (n.kind == kind) ids.push_back(n.id);
    return ids;
}

std::vector<NodeId> RoutingGraph::successors(NodeId id, bool includeBlockingCouplings) const
{
    std::vector<NodeId> out;
    for (const auto& r : routes_)
        if (r.from == id) out.push_back(r.to);
    if (includeBlockingCouplings)
        for (const auto& c : couplings_)
            if (c.output == id && c.policy == LoopPolicy::Block) out.push_back(c.input);
    return out;
}

std::vector<NodeId> RoutingGraph::findPathImpl(NodeId from, NodeId to, bool includeBlockingCouplings) const
{
    std::unordered_map<NodeId, NodeId> parent;
    std::deque<NodeId> queue{ from };
    parent[from] = kInvalidNode;
    while (!queue.empty()) {
        const NodeId cur = queue.front();
        queue.pop_front();
        if (cur == to) {
            std::vector<NodeId> path;
            for (NodeId n = to; n != kInvalidNode; n = parent[n]) path.push_back(n);
            std::reverse(path.begin(), path.end());
            return path;
        }
        for (NodeId next : successors(cur, includeBlockingCouplings))
            if (parent.emplace(next, cur).second) queue.push_back(next);
    }
    return {};
}

std::vector<NodeId> RoutingGraph::findPath(NodeId from, NodeId to) const
{
    return findPathImpl(from, to, false);
}

ConnectResult RoutingGraph::connect(NodeId from, NodeId to, float gainDb)
{
    const auto* src = node(from);
    const auto* dst = node(to);
    if (!src || !dst) return { false, "unknown node", {} };
    if (from == to) return { false, "a node cannot feed itself", {} };
    if (src->kind == NodeKind::Output) return { false, "an output cannot be a route source", {} };
    if (dst->kind == NodeKind::Input) return { false, "an input cannot be a route destination", {} };
    if (src->kind == NodeKind::Control || dst->kind == NodeKind::Control) return { false, "a control fader carries no audio", {} };
    if (route(from, to)) return { false, "route already exists", {} };

    // A new edge from->to closes a loop iff `from` is already reachable from `to`,
    // either digitally or through a speaker->mic coupling with policy Block.
    if (auto back = findPathImpl(to, from, false); !back.empty()) {
        back.push_back(to);
        return { false, "would create a feedback loop in the routing", std::move(back) };
    }
    if (auto back = findPathImpl(to, from, true); !back.empty()) {
        back.push_back(to);
        return { false, "would create an acoustic feedback loop (monitor -> microphone)", std::move(back) };
    }

    Route r;
    r.from = from;
    r.to = to;
    r.state->gainDb.store(gainDb);
    routes_.push_back(std::move(r));
    return { true, {}, {} };
}

bool RoutingGraph::disconnect(NodeId from, NodeId to)
{
    return std::erase_if(routes_, [&](const Route& r) { return r.from == from && r.to == to; }) > 0;
}

ConnectResult RoutingGraph::addCoupling(NodeId output, NodeId input, LoopPolicy policy, float dimDb)
{
    const auto* out = node(output);
    const auto* in = node(input);
    if (!out || out->kind != NodeKind::Output) return { false, "coupling source must be an output", {} };
    if (!in || in->kind != NodeKind::Input) return { false, "coupling target must be an input", {} };

    if (policy == LoopPolicy::Block) {
        // Existing routes must not already close the loop; also no other blocking
        // coupling may combine with this one into a larger loop.
        if (auto path = findPathImpl(input, output, true); !path.empty())
            return { false, "existing routes already feed this microphone into these speakers", std::move(path) };
    }

    removeCoupling(output, input);
    couplings_.push_back({ output, input, policy, dimDb });
    return { true, {}, {} };
}

bool RoutingGraph::removeCoupling(NodeId output, NodeId input)
{
    return std::erase_if(couplings_, [&](const AcousticCoupling& c) {
        return c.output == output && c.input == input;
    }) > 0;
}

std::vector<LoopReport> RoutingGraph::activeLoops() const
{
    std::vector<LoopReport> loops;
    for (const auto& c : couplings_)
        if (auto path = findPath(c.input, c.output); !path.empty()) loops.push_back({ c, std::move(path) });
    return loops;
}

std::optional<std::vector<NodeId>> RoutingGraph::processingOrder() const
{
    // Kahn's algorithm, stable with respect to node creation order.
    std::unordered_map<NodeId, int> indegree;
    for (const auto& n : nodes_) indegree[n.id] = 0;
    for (const auto& r : routes_) ++indegree[r.to];

    std::vector<NodeId> order;
    order.reserve(nodes_.size());
    std::vector<NodeId> ready;
    for (const auto& n : nodes_)
        if (indegree[n.id] == 0) ready.push_back(n.id);

    for (std::size_t i = 0; i < ready.size(); ++i) {
        const NodeId cur = ready[i];
        order.push_back(cur);
        for (const auto& r : routes_)
            if (r.from == cur && --indegree[r.to] == 0) ready.push_back(r.to);
    }
    if (order.size() != nodes_.size()) return std::nullopt;
    return order;
}

} // namespace ezm
