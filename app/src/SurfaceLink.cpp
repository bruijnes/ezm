// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#include "SurfaceLink.h"

#include <cstring>

SurfaceLink::SurfaceLink(ezm::RoutingGraph& graph) : surface_(graph)
{
    startTimer(5); // drain MIDI input every 5 ms; hardware refresh at ~33 Hz
}

SurfaceLink::~SurfaceLink()
{
    stopTimer();
    disconnect();
}

bool SurfaceLink::connectAutomatically()
{
    auto looksLikeMcu = [](const juce::String& name) {
        return name.containsIgnoreCase("MCU") || name.containsIgnoreCase("Mackie")
            || name.containsIgnoreCase("X-Touch") || name.containsIgnoreCase("Platform M");
    };
    const auto ins = juce::MidiInput::getAvailableDevices();
    const auto outs = juce::MidiOutput::getAvailableDevices();
    for (const auto& in : ins) {
        if (!looksLikeMcu(in.name)) continue;
        for (const auto& out : outs)
            if (looksLikeMcu(out.name) && connect(in, out)) return true;
    }
    return false;
}

bool SurfaceLink::connect(const juce::MidiDeviceInfo& input, const juce::MidiDeviceInfo& output)
{
    disconnect();
    input_ = juce::MidiInput::openDevice(input.identifier, this);
    output_ = juce::MidiOutput::openDevice(output.identifier);
    if (input_ == nullptr || output_ == nullptr) {
        disconnect();
        return false;
    }
    surface_.invalidate();
    input_->start();
    return true;
}

void SurfaceLink::disconnect()
{
    if (input_) input_->stop();
    input_.reset();
    output_.reset();
}

void SurfaceLink::handleIncomingMidiMessage(juce::MidiInput*, const juce::MidiMessage& message)
{
    // The surface only sends short messages; sysex (device queries) is ignored.
    const int size = message.getRawDataSize();
    if (size < 1 || size > 3) return;
    const auto scope = fifo_.write(1);
    if (scope.blockSize1 + scope.blockSize2 == 0) return; // queue full: drop
    ShortMessage& m = queue_[static_cast<std::size_t>(scope.blockSize1 > 0 ? scope.startIndex1 : scope.startIndex2)];
    m = {};
    std::memcpy(m.bytes, message.getRawData(), static_cast<std::size_t>(size));
}

void SurfaceLink::timerCallback()
{
    bool touched = false;
    const auto scope = fifo_.read(fifo_.getNumReady());
    scope.forEach([this, &touched](int index) {
        const auto& m = queue_[static_cast<std::size_t>(index)];
        surface_.handleMidi(m.bytes, 3);
        // A pressed button or touched fader (note on), a turned V-Pot or jog wheel (CC). Not
        // fader positions: a motorised fader may report the moves EZM makes itself.
        const int status = m.bytes[0] & 0xf0;
        touched = touched || (status == 0x90 && m.bytes[2] > 0) || status == 0xb0;
    });
    if (touched && onActivity) onActivity();

    if (++ticks_ % 6 != 0 || output_ == nullptr) return;
    for (const auto& msg : surface_.refresh())
        output_->sendMessageNow(juce::MidiMessage(msg.data(), static_cast<int>(msg.size())));
}
