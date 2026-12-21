// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

class CameraOutput;

// Camera menu > Ticker settings: the portal's address, the access token (never shown
// again once saved: typing replaces it), a standard message of EZM's own, the scroll speed, and how the portal answers.
class TickerSettings final : public juce::Component, private juce::Timer
{
public:
    // embedded: a page of Profile settings (ProfileSettings.h), without a Close button of its own.
    explicit TickerSettings(CameraOutput& camera, bool embedded = false);
    ~TickerSettings() override;

    void paint(juce::Graphics&) override;
    void resized() override;

private:
    void timerCallback() override;
    void save();
    void updateTokenHint();

    CameraOutput& camera_;
    juce::Label portalLabel_, tokenLabel_, standardLabel_, hoursLabel_, speedLabel_, statusLabel_, status_, updated_, hint_;
    juce::TextEditor portal_, token_, standard_;
    juce::ComboBox hours_, speed_;
    juce::TextButton save_{ "Save" }, forget_{ "Forget token" }, close_{ "Close" };
};
