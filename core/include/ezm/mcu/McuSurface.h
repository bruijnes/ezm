// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#pragma once

#include "ezm/RoutingGraph.h"
#include "ezm/mcu/McuProtocol.h"

#include <array>
#include <string>
#include <vector>

namespace ezm::mcu {

// Maps a Mackie Control surface onto the mixer strips of a RoutingGraph.
// Runs on the control (message) thread; MIDI input must be marshalled there.
//
//  fader 1-8   strip level (motorised, follows GUI changes unless touched)
//  master      level of the master output (setMasterOutput)
//  V-Pot       pan (PAN button) or input trim (TRACK button); push = centre / 0 dB
//  MUTE/SOLO   toggles; SELECT selects the strip for the GUI
//  BANK / CH   move the 8-strip window by 8 / 1
class McuSurface
{
public:
    explicit McuSurface(RoutingGraph& graph, std::uint8_t deviceId = kDeviceMcuPro);

    void setMasterOutput(NodeId output) { master_ = output; }
    // Gain at the top of the fader travel: +10 dB (default) or e.g. 0 dB.
    void setFaderMaxDb(float maxDb);

    // Which nodes the surface shows, in fader order (bank 1 = the first eight): strips,
    // and buses, outputs or FX faders (Control nodes; fader and mute only).
    // Until a layout is set, or after clearLayout(), every strip in graph order.
    void setLayout(std::vector<NodeId> strips);
    void clearLayout();
    void handleMidi(const std::uint8_t* data, std::size_t size);

    // Messages needed to bring the hardware in sync; call at ~30 Hz.
    std::vector<Message> refresh();
    // Forget the hardware state so the next refresh() resends everything (e.g. after reconnect).
    void invalidate();

    enum class VPotMode { Pan, Trim };
    VPotMode vpotMode() const noexcept { return vpotMode_; }

    int bankOffset() const noexcept { return bankOffset_; }
    NodeId selected() const noexcept { return selected_; }

private:
    std::vector<NodeId> surfaceStrips() const;
    NodeId stripAt(int slot) const;
    NodeId faderTarget(int fader) const;
    bool hasPanAndTrim(NodeId id) const; // not an FX fader (NodeKind::Control)
    void moveBank(int delta);

    struct SlotCache
    {
        NodeId node = kInvalidNode;
        int faderValue = -1;
        int mute = -1, solo = -1, select = -1;
        int ring = -1;
        std::string name, value;
    };

    RoutingGraph& graph_;
    std::uint8_t deviceId_;
    NodeId master_ = kInvalidNode;
    float faderMaxDb_ = 10.0f;
    std::vector<NodeId> layout_;
    bool hasLayout_ = false;
    NodeId selected_ = kInvalidNode;
    int bankOffset_ = 0;
    bool meterModeSent_ = false;
    VPotMode vpotMode_ = VPotMode::Pan;
    int modeLeds_ = -1;
    std::array<bool, kNumStrips + 1> touched_{};
    std::array<SlotCache, kNumStrips + 1> cache_{};
};

} // namespace ezm::mcu
