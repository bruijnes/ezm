// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#pragma once

#include "ExternalInput.h"

#include <juce_audio_devices/juce_audio_devices.h>

// A Windows audio input (WASAPI, shared mode) used next to the main device: a virtual
// cable, a second interface, ... It runs on its own clock and thread; a ClockBridge
// brings its audio into the main device's clock domain.
class BridgeInput final : public ExternalInput, private juce::AudioIODeviceCallback
{
public:
    // Opens the named WASAPI input. Empty error string on success.
    juce::String open(juce::AudioIODeviceType& wasapi, const juce::String& deviceName, double targetRate,
                      int maxTargetBlock);
    ~BridgeInput() override;

    const juce::String& name() const noexcept override { return name_; }
    juce::StringArray channelNames() const override;
    int numChannels() const noexcept override { return bridge_.numChannels(); }
    void pull(float* const* out, int numFrames, double time) noexcept override { bridge_.pull(out, numFrames, time); }
    const ezm::ClockBridge& clock() const noexcept override { return bridge_; }

private:
    void audioDeviceIOCallbackWithContext(const float* const* inputs, int numInputs, float* const* outputs,
                                          int numOutputs, int numSamples,
                                          const juce::AudioIODeviceCallbackContext&) override;
    void audioDeviceAboutToStart(juce::AudioIODevice*) override {}
    void audioDeviceStopped() override {}

    juce::String name_;
    std::unique_ptr<juce::AudioIODevice> device_;
    ezm::ClockBridge bridge_;
};
