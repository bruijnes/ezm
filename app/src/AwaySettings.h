// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <memory>

class CameraOutput;

// Camera menu > Away settings: the away image (on/off, the file, after how many minutes
// without input), a "show now" test (off again when the dialog closes) and whether the
// person counts as present or away.
class AwaySettings final : public juce::Component, private juce::Timer
{
public:
    // embedded: a page of Profile settings (ProfileSettings.h), without a Close button of its own.
    explicit AwaySettings(CameraOutput& camera, bool embedded = false);
    ~AwaySettings() override;

    void paint(juce::Graphics&) override;
    void resized() override;

private:
    void timerCallback() override;
    void chooseImage();
    void showFile();
    void applyMinutes();

    CameraOutput& camera_;
    juce::Label imageLabel_, file_, timeoutLabel_, minutesUnit_, testLabel_, statusLabel_, status_, hint_;
    juce::ToggleButton on_{ "Show the away image when nobody uses the computer" }, test_{ "Show now" };
    juce::ComboBox timeout_;
    juce::TextEditor minutes_;
    juce::TextButton choose_{ "Choose..." }, clear_{ "Clear" }, close_{ "Close" };
    std::unique_ptr<juce::FileChooser> chooser_;
};
