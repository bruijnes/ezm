// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#pragma once

#include <ezm/mcu/McuSurface.h>

#include <juce_audio_devices/juce_audio_devices.h>

#include <array>
#include <functional>

// Connects a Mackie Control device (MCU Pro, X-Touch in MC mode, ...) over MIDI.
// MIDI input arrives on a driver thread and is queued lock-free; the message
// thread applies it and refreshes the hardware.
class SurfaceLink final : private juce::MidiInputCallback, private juce::Timer
{
public:
    explicit SurfaceLink(ezm::RoutingGraph& graph);
    ~SurfaceLink() override;

    ezm::mcu::McuSurface& surface() noexcept { return surface_; }

    // Opens the first MIDI in/out pair whose name looks like a Mackie Control device.
    bool connectAutomatically();
    bool connect(const juce::MidiDeviceInfo& input, const juce::MidiDeviceInfo& output);
    void disconnect();
    bool isConnected() const noexcept { return input_ != nullptr && output_ != nullptr; }
    juce::String deviceName() const { return input_ ? input_->getName() : juce::String(); }

    // Someone used the surface (a button, a fader touched, a knob turned; not sysex, active
    // sensing or fader positions). Message thread, at most once per tick.
    std::function<void()> onActivity;

private:
    void handleIncomingMidiMessage(juce::MidiInput*, const juce::MidiMessage&) override;
    void timerCallback() override;

    ezm::mcu::McuSurface surface_;
    std::unique_ptr<juce::MidiInput> input_;
    std::unique_ptr<juce::MidiOutput> output_;

    struct ShortMessage { std::uint8_t bytes[3]; };
    static constexpr int kQueueSize = 1024;
    juce::AbstractFifo fifo_{ kQueueSize };
    std::array<ShortMessage, kQueueSize> queue_{};
    int ticks_ = 0;
};
