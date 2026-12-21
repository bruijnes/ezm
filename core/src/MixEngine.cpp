// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#include "ezm/MixEngine.h"

#include "ezm/FaderLaw.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <deque>
#include <numbers>
#include <unordered_map>
#include <unordered_set>

namespace ezm {

namespace {

struct CompiledRoute
{
    int source = 0;
    std::shared_ptr<RouteState> state;
};

// Loop prevention for one Dim coupling on an output.
struct DimRule
{
    bool always = false;      // a path without any strip exists: the loop is always live
    std::vector<int> strips;  // plan indices of strips on the mic -> output path
    float gain = 1.0f;
};

struct CompiledNode
{
    NodeKind kind = NodeKind::Strip;
    int numIn = 0;
    int numOut = 0;
    std::shared_ptr<NodeState> state;
    std::vector<int> deviceChannels;
    std::vector<CompiledRoute> inputs;
    std::vector<std::shared_ptr<InsertProcessor>> inserts;
    std::vector<DimRule> dimRules;

    float* in[kMaxChannelsPerNode] = {};
    float* out[kMaxChannelsPerNode] = {};
    bool live = false; // strips: audible in the current block
    bool monoSource = false; // strips: stereo from a mono source, panned with the mono law
};

std::unordered_set<NodeId> reachable(const RoutingGraph& g, NodeId start, bool forward)
{
    std::unordered_set<NodeId> seen{ start };
    std::deque<NodeId> queue{ start };
    while (!queue.empty()) {
        const NodeId cur = queue.front();
        queue.pop_front();
        for (const auto& r : g.routes()) {
            const NodeId next = forward ? (r.from == cur ? r.to : kInvalidNode)
                                        : (r.to == cur ? r.from : kInvalidNode);
            if (next != kInvalidNode && seen.insert(next).second) queue.push_back(next);
        }
    }
    return seen;
}

bool reachableAvoidingStrips(const RoutingGraph& g, NodeId from, NodeId to)
{
    std::unordered_set<NodeId> seen{ from };
    std::deque<NodeId> queue{ from };
    while (!queue.empty()) {
        const NodeId cur = queue.front();
        queue.pop_front();
        if (cur == to) return true;
        for (const auto& r : g.routes())
            if (r.from == cur && g.node(r.to)->kind != NodeKind::Strip && seen.insert(r.to).second)
                queue.push_back(r.to);
    }
    return false;
}

float peakOf(const float* data, int n) noexcept
{
    float p = 0.0f;
    for (int i = 0; i < n; ++i) p = std::max(p, std::abs(data[i]));
    return p;
}

} // namespace

struct MixEngine::Plan
{
    std::uint64_t generation = 0;
    int maxBlockSize = 0;
    int rampSamples = 1;
    std::vector<CompiledNode> nodes; // in processing order
    std::vector<float> storage;
    std::vector<float> rampA, rampB;

    void mixInto(const CompiledNode& src, CompiledNode& dst, SmoothedGain& gain, int n) noexcept;
    void render(const float* const* inputs, int numInputs, float* const* outputs, int numOutputs, int offset,
                int n) noexcept;
};

MixEngine::MixEngine() = default;

MixEngine::~MixEngine()
{
    delete current_.load();
}

void MixEngine::prepare(double sampleRate, int maxBlockSize, float rampMs)
{
    sampleRate_ = sampleRate;
    maxBlockSize_ = std::max(1, maxBlockSize);
    rampSamples_ = std::max(1, static_cast<int>(sampleRate * rampMs / 1000.0));
}

bool MixEngine::commit(const RoutingGraph& graph)
{
    const auto order = graph.processingOrder();
    if (!order) return false;

    auto plan = std::make_unique<Plan>();
    plan->generation = ++generation_;
    plan->maxBlockSize = maxBlockSize_;
    plan->rampSamples = rampSamples_;
    plan->rampA.resize(static_cast<std::size_t>(maxBlockSize_));
    plan->rampB.resize(static_cast<std::size_t>(maxBlockSize_));

    std::unordered_map<NodeId, int> index;
    std::size_t numBuffers = 0;
    for (NodeId id : *order) {
        const NodeDesc& d = *graph.node(id);
        if (d.kind == NodeKind::Control) continue; // no audio
        CompiledNode cn;
        cn.kind = d.kind;
        cn.numIn = d.numChannels;
        cn.numOut = d.kind == NodeKind::Strip ? 2 : d.numChannels;
        cn.state = d.state;
        cn.deviceChannels = d.deviceChannels;
        cn.monoSource = d.monoSource;
        if (d.kind == NodeKind::Strip) {
            cn.inserts = d.state->inserts;
            for (auto& ins : cn.inserts) ins->ensurePrepared(sampleRate_, maxBlockSize_, cn.numIn);
        }
        numBuffers += static_cast<std::size_t>(cn.numIn + (d.kind == NodeKind::Strip ? cn.numOut : 0));
        index[id] = static_cast<int>(plan->nodes.size());
        plan->nodes.push_back(std::move(cn));
    }

    plan->storage.assign(numBuffers * static_cast<std::size_t>(maxBlockSize_), 0.0f);
    float* next = plan->storage.data();
    for (auto& cn : plan->nodes) {
        for (int c = 0; c < cn.numIn; ++c, next += maxBlockSize_) cn.in[c] = next;
        for (int c = 0; c < cn.numOut; ++c) {
            if (cn.kind == NodeKind::Strip) {
                cn.out[c] = next;
                next += maxBlockSize_;
            } else {
                cn.out[c] = cn.in[c]; // processed in place
            }
        }
    }

    for (const auto& r : graph.routes())
        plan->nodes[static_cast<std::size_t>(index.at(r.to))].inputs.push_back({ index.at(r.from), r.state });

    for (const auto& c : graph.couplings()) {
        if (c.policy != LoopPolicy::Dim || graph.findPath(c.input, c.output).empty()) continue;
        DimRule rule;
        rule.gain = fader::dbToGain(c.dimDb);
        rule.always = reachableAvoidingStrips(graph, c.input, c.output);
        const auto downstream = reachable(graph, c.input, true);
        const auto upstream = reachable(graph, c.output, false);
        for (NodeId id : downstream)
            if (upstream.count(id) && graph.node(id)->kind == NodeKind::Strip) rule.strips.push_back(index.at(id));
        plan->nodes[static_cast<std::size_t>(index.at(c.output))].dimRules.push_back(std::move(rule));
    }

    // Longest insert latency along any path (informational until PDC lands).
    std::vector<int> latency(plan->nodes.size(), 0);
    int maxLatency = 0;
    for (std::size_t i = 0; i < plan->nodes.size(); ++i) {
        auto& cn = plan->nodes[i];
        int l = 0;
        for (const auto& r : cn.inputs) l = std::max(l, latency[static_cast<std::size_t>(r.source)]);
        for (const auto& ins : cn.inserts) l += ins->latencySamples();
        latency[i] = l;
        maxLatency = std::max(maxLatency, l);
    }
    pluginLatency_.store(maxLatency, std::memory_order_relaxed);

    Plan* old = current_.exchange(plan.release(), std::memory_order_acq_rel);
    if (old) retired_.emplace_back(std::unique_ptr<Plan>(old), generation_);
    return true;
}

void MixEngine::collectGarbage(bool audioStopped)
{
    // A retired plan is safe to free once the audio thread has started a block with the
    // plan that replaced it (or a newer one).
    const auto seen = audioGeneration_.load(std::memory_order_acquire);
    std::erase_if(retired_, [&](const auto& entry) { return audioStopped || seen >= entry.second; });
}

void MixEngine::process(const float* const* inputs, int numInputs, float* const* outputs, int numOutputs,
                        int numSamples) noexcept
{
    for (int c = 0; c < numOutputs; ++c)
        if (outputs[c]) std::memset(outputs[c], 0, sizeof(float) * static_cast<std::size_t>(numSamples));

    Plan* plan = current_.load(std::memory_order_acquire);
    if (!plan) return;
    audioGeneration_.store(plan->generation, std::memory_order_release);

    for (int offset = 0; offset < numSamples;) {
        const int n = std::min(plan->maxBlockSize, numSamples - offset);
        plan->render(inputs, numInputs, outputs, numOutputs, offset, n);
        offset += n;
    }
}

void MixEngine::Plan::mixInto(const CompiledNode& src, CompiledNode& dst, SmoothedGain& gain, int n) noexcept
{
    const bool ramp = gain.isSmoothing();
    if (ramp) gain.fill(rampA.data(), n);
    const float g = gain.current();
    if (!ramp && g == 0.0f) return;

    auto add = [&](const float* s, float* d, float scale) {
        if (ramp)
            for (int i = 0; i < n; ++i) d[i] += s[i] * rampA[static_cast<std::size_t>(i)] * scale;
        else
            for (int i = 0; i < n; ++i) d[i] += s[i] * g * scale;
    };

    if (src.numOut == dst.numIn) {
        for (int c = 0; c < dst.numIn; ++c) add(src.out[c], dst.in[c], 1.0f);
    } else if (src.numOut == 1) {
        for (int c = 0; c < dst.numIn; ++c) add(src.out[0], dst.in[c], 1.0f);
    } else if (dst.numIn == 1) {
        const float scale = 1.0f / static_cast<float>(src.numOut);
        for (int c = 0; c < src.numOut; ++c) add(src.out[c], dst.in[0], scale);
    } else {
        for (int c = 0; c < std::min(src.numOut, dst.numIn); ++c) add(src.out[c], dst.in[c], 1.0f);
    }
}

void MixEngine::Plan::render(const float* const* inputs, int numInputs, float* const* outputs, int numOutputs,
                             int offset, int n) noexcept
{
    const auto bytes = sizeof(float) * static_cast<std::size_t>(n);

    bool anySolo = false;
    for (const auto& nd : nodes)
        if (nd.kind == NodeKind::Strip && nd.state->solo.load(std::memory_order_relaxed)) anySolo = true;
    for (auto& nd : nodes)
        if (nd.kind == NodeKind::Strip) {
            const auto& s = *nd.state;
            nd.live = !s.mute.load(std::memory_order_relaxed)
                   && (!anySolo || s.solo.load(std::memory_order_relaxed))
                   && s.gainDb.load(std::memory_order_relaxed) > fader::kMinDb;
        }

    for (auto& nd : nodes) {
        NodeState& st = *nd.state;

        for (int c = 0; c < nd.numIn; ++c) std::memset(nd.in[c], 0, bytes);
        if (nd.kind == NodeKind::Input)
            for (int c = 0; c < nd.numIn; ++c) {
                const int ch = nd.deviceChannels[static_cast<std::size_t>(c)];
                if (ch >= 0 && ch < numInputs && inputs[ch]) std::memcpy(nd.in[c], inputs[ch] + offset, bytes);
            }

        for (auto& r : nd.inputs) {
            r.state->gain.setTarget(fader::dbToGain(r.state->gainDb.load(std::memory_order_relaxed)), rampSamples);
            mixInto(nodes[static_cast<std::size_t>(r.source)], nd, r.state->gain, n);
        }

        switch (nd.kind) {
        case NodeKind::Input:
        case NodeKind::Control:
            break;

        case NodeKind::Strip: {
            float pre[kMaxChannelsPerNode];
            for (int c = 0; c < nd.numIn; ++c) {
                pre[c] = peakOf(nd.in[c], n);
                st.preMeters[c].push(pre[c]);
            }
            st.trim.setTarget(fader::dbToGain(st.trimDb.load(std::memory_order_relaxed)), rampSamples);
            if (st.trim.isSmoothing() || st.trim.current() != 1.0f) {
                st.trim.fill(rampA.data(), n);
                for (int c = 0; c < nd.numIn; ++c) {
                    for (int i = 0; i < n; ++i) nd.in[c][i] *= rampA[static_cast<std::size_t>(i)];
                    st.inputMeters[c].push(peakOf(nd.in[c], n));
                }
            } else {
                for (int c = 0; c < nd.numIn; ++c) st.inputMeters[c].push(pre[c]); // unity trim: the same peak
            }

            for (auto& ins : nd.inserts)
                if (!ins->bypassed()) ins->process(nd.in, nd.numIn, n);

            const float g = nd.live ? fader::dbToGain(st.gainDb.load(std::memory_order_relaxed)) : 0.0f;
            const float pan = std::clamp(st.pan.load(std::memory_order_relaxed), -1.0f, 1.0f);
            float l, r;
            if (nd.numIn == 1 || nd.monoSource) { // constant power, -3 dB centre
                const float theta = (pan + 1.0f) * std::numbers::pi_v<float> / 4.0f;
                l = std::cos(theta);
                r = std::sin(theta);
            } else { // balance
                l = pan > 0.0f ? 1.0f - pan : 1.0f;
                r = pan < 0.0f ? 1.0f + pan : 1.0f;
            }
            st.gainLeft.setTarget(g * l, rampSamples);
            st.gainRight.setTarget(g * r, rampSamples);
            st.gainLeft.fill(rampA.data(), n);
            st.gainRight.fill(rampB.data(), n);
            const float* srcL = nd.in[0];
            const float* srcR = nd.in[nd.numIn > 1 ? 1 : 0];
            for (int i = 0; i < n; ++i) {
                nd.out[0][i] = srcL[i] * rampA[static_cast<std::size_t>(i)];
                nd.out[1][i] = srcR[i] * rampB[static_cast<std::size_t>(i)];
            }
            break;
        }

        case NodeKind::Bus:
        case NodeKind::Output: {
            float g = st.mute.load(std::memory_order_relaxed)
                        ? 0.0f
                        : fader::dbToGain(st.gainDb.load(std::memory_order_relaxed));
            float dim = 1.0f;
            for (const auto& rule : nd.dimRules) {
                bool active = rule.always;
                for (int s : rule.strips) active = active || nodes[static_cast<std::size_t>(s)].live;
                if (active) dim = std::min(dim, rule.gain);
            }
            st.loopDimActive.store(dim < 1.0f, std::memory_order_relaxed);
            st.gainLeft.setTarget(g * dim, rampSamples);
            st.gainLeft.fill(rampA.data(), n);
            for (int c = 0; c < nd.numIn; ++c)
                for (int i = 0; i < n; ++i) nd.in[c][i] *= rampA[static_cast<std::size_t>(i)];

            if (nd.kind == NodeKind::Output)
                for (int c = 0; c < nd.numIn; ++c) {
                    const int ch = nd.deviceChannels[static_cast<std::size_t>(c)];
                    if (ch < 0 || ch >= numOutputs || !outputs[ch]) continue;
                    float* dst = outputs[ch] + offset;
                    for (int i = 0; i < n; ++i) dst[i] += nd.in[c][i];
                }
            break;
        }
        }

        for (int c = 0; c < nd.numOut; ++c) st.meters[c].push(peakOf(nd.out[c], n));
    }
}

} // namespace ezm
