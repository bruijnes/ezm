// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <memory>

class CameraOutput;

// Camera menu > Overlay settings: the overlay (on/off, the file, fit or fill), the key
// colour (presets, any colour, or picked from the overlay in the preview), the keyer's
// similarity, smoothness and spill, the opacity, and a preview of the keyed overlay over a
// checkerboard or over what the camera shows under it.
class OverlaySettings final : public juce::Component, private juce::Timer
{
public:
    // embedded: a page of Profile settings (ProfileSettings.h), without a Close button of its own.
    explicit OverlaySettings(CameraOutput& camera, bool embedded = false);
    ~OverlaySettings() override;

    void paint(juce::Graphics&) override;
    void resized() override;

private:
    class Preview;

    void timerCallback() override;
    void chooseFile();
    void showFile();
    void showKey();
    void applyKey(bool save);
    void setKeyed(bool keyed);
    void setColour(juce::Colour colour);
    void chooseColour();
    void picked(juce::Point<int> framePosition);

    CameraOutput& camera_;
    juce::Label fileLabel_, file_, fitLabel_, colourLabel_, similarityLabel_, smoothnessLabel_, spillLabel_, opacityLabel_, statusLabel_,
        status_, hint_;
    juce::ToggleButton on_{ "Draw the overlay over the camera's image" },
        webcamOnly_{ "Only over the webcam, not over the other sources" },
        overCamera_{ "Show this preview over the camera's image" };
    juce::ComboBox fit_, preset_;
    juce::TextButton choose_{ "Choose..." }, clear_{ "Clear" }, swatch_, pick_{ "Pick" }, close_{ "Close" };
    juce::Slider similarity_, smoothness_, spill_, opacity_;
    std::unique_ptr<Preview> preview_;
    std::unique_ptr<juce::FileChooser> chooser_;
};
