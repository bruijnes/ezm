// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#include "BridgeInput.h"

juce::String BridgeInput::open(juce::AudioIODeviceType& wasapi, const juce::String& deviceName, double targetRate,
                               int maxTargetBlock)
{
    name_ = deviceName;
    device_.reset(wasapi.createDevice({}, deviceName));
    if (device_ == nullptr) return "Device not found: " + deviceName;

    // Shared mode runs at the Windows mixer rate; prefer the main device's rate if offered.
    const auto rates = device_->getAvailableSampleRates();
    const double rate = rates.contains(targetRate) ? targetRate : (rates.isEmpty() ? targetRate : rates[0]);
    juce::BigInteger inputs;
    inputs.setRange(0, std::max(1, device_->getInputChannelNames().size()), true);
    if (auto error = device_->open(inputs, {}, rate, device_->getDefaultBufferSize()); error.isNotEmpty()) {
        device_.reset();
        return deviceName + ": " + error;
    }

    const int channels = device_->getActiveInputChannels().countNumberOfSetBits();
    bridge_.prepare(channels, device_->getCurrentSampleRate(), targetRate, maxTargetBlock,
                    device_->getCurrentBufferSizeSamples());
    device_->start(this);
    return {};
}

BridgeInput::~BridgeInput()
{
    if (device_ != nullptr) {
        device_->stop();
        device_->close();
    }
}

juce::StringArray BridgeInput::channelNames() const
{
    // "CABLE Output (VB-Audio Virtual Cable)" -> "CABLE Output 1", "CABLE Output 2"
    auto base = name_.upToFirstOccurrenceOf("(", false, false).trim();
    if (base.isEmpty()) base = name_;
    juce::StringArray names;
    for (int c = 0; c < bridge_.numChannels(); ++c) names.add(base + " " + juce::String(c + 1));
    return names;
}

void BridgeInput::audioDeviceIOCallbackWithContext(const float* const* inputs, int numInputs, float* const*,
                                                   int, int numSamples, const juce::AudioIODeviceCallbackContext&)
{
    const double time = now();
    // A device that delivers fewer channels than it opened with: the rest is silence.
    const float* channels[64] = {};
    for (int c = 0; c < std::min(numInputs, static_cast<int>(std::size(channels))); ++c) channels[c] = inputs[c];
    bridge_.push(channels, numSamples, time);
}
