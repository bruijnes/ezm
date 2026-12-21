// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#pragma once

#include "NodeState.h"
#include "Types.h"

#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace ezm {

// What to do when audio from a microphone input can reach the speakers it is
// acoustically coupled to (monitor -> mic feedback loop).
enum class LoopPolicy {
    Block, // refuse any route that would close the loop
    Dim,   // allow it, but dim the output while a strip on the loop path is live
    Warn,  // allow it, only report it
};

struct NodeDesc
{
    NodeId id = kInvalidNode;
    NodeKind kind = NodeKind::Strip;
    std::string name;
    int numChannels = 2;
    // Strips: a stereo strip fed by a mono source (a mic made stereo so stereo plugins keep
    // their width). It pans with the mono law, so its level matches the mono strip it was.
    bool monoSource = false;
    std::vector<int> deviceChannels; // Input/Output: indices into the engine's flat device channel array
    std::shared_ptr<NodeState> state = std::make_shared<NodeState>();
};

struct Route
{
    NodeId from = kInvalidNode;
    NodeId to = kInvalidNode;
    std::shared_ptr<RouteState> state = std::make_shared<RouteState>();
};

// "Whatever comes out of `output` can be picked up by `input`" (speakers -> mic).
struct AcousticCoupling
{
    NodeId output = kInvalidNode;
    NodeId input = kInvalidNode;
    LoopPolicy policy = LoopPolicy::Block;
    float dimDb = -20.0f;
};

struct ConnectResult
{
    bool ok = false;
    std::string reason;
    std::vector<NodeId> loopPath; // offending path when rejected because of a loop
    explicit operator bool() const noexcept { return ok; }
};

struct LoopReport
{
    AcousticCoupling coupling;
    std::vector<NodeId> path; // input -> ... -> output
};

// Control-thread model of the mixer. Not realtime-safe; the engine compiles it
// into a render plan (MixEngine::commit).
class RoutingGraph
{
public:
    NodeId addInput(std::string name, std::vector<int> deviceChannels);
    NodeId addOutput(std::string name, std::vector<int> deviceChannels);
    NodeId addStrip(std::string name, int numChannels, bool monoSource = false);
    NodeId addBus(std::string name, int numChannels = 2);
    NodeId addControl(std::string name);
    bool removeNode(NodeId id);

    ConnectResult connect(NodeId from, NodeId to, float gainDb = 0.0f);
    bool disconnect(NodeId from, NodeId to);

    ConnectResult addCoupling(NodeId output, NodeId input, LoopPolicy policy, float dimDb = -20.0f);
    bool removeCoupling(NodeId output, NodeId input);

    // All couplings that currently have a signal path input -> output.
    std::vector<LoopReport> activeLoops() const;

    // Shortest path from -> to over routes; empty when unreachable.
    std::vector<NodeId> findPath(NodeId from, NodeId to) const;

    // Feed-forward processing order (inputs first); nullopt if the graph has a cycle.
    std::optional<std::vector<NodeId>> processingOrder() const;

    const NodeDesc* node(NodeId id) const;
    NodeState* state(NodeId id) const;
    const Route* route(NodeId from, NodeId to) const;
    const std::vector<NodeDesc>& nodes() const noexcept { return nodes_; }
    const std::vector<Route>& routes() const noexcept { return routes_; }
    const std::vector<AcousticCoupling>& couplings() const noexcept { return couplings_; }
    std::vector<NodeId> nodesOfKind(NodeKind kind) const;

private:
    NodeId addNode(NodeKind kind, std::string name, int numChannels, std::vector<int> deviceChannels);
    std::vector<NodeId> successors(NodeId id, bool includeBlockingCouplings) const;
    std::vector<NodeId> findPathImpl(NodeId from, NodeId to, bool includeBlockingCouplings) const;

    std::vector<NodeDesc> nodes_;
    std::vector<Route> routes_;
    std::vector<AcousticCoupling> couplings_;
    NodeId nextId_ = 1;
};

const char* toString(NodeKind kind);

} // namespace ezm
