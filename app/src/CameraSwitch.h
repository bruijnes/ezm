// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#pragma once

#include "VirtualCamera.h"

#include <juce_gui_basics/juce_gui_basics.h>

#include <array>
#include <functional>

// The row of buttons under EZM's camera preview: the sources (Image, Browser, Webcam; the
// one EZM Camera shows lit) and, when it fits, the overlay and the ticker on / off. A source
// that cannot show anything now (no image chosen, no browser extension connected, the webcam
// unplugged) is greyed but stays clickable; its tooltip says why. Ctrl+1/2/3 in EZM's
// window do what the source buttons do (MainComponent).
namespace camswitch {

using VirtualCamera::Source;

// What the buttons show, as CameraOutput tells it.
struct Facts
{
    bool cameraOn = false;
    Source source = Source::Image;
    bool hasImage = false;          // an image is chosen (and was read)
    bool browserConnected = false;  // the browser extension is connected
    bool browserVideo = false;      // it sends video (frames arrive)
    bool webcamChosen = false;
    juce::String webcamName;
    bool webcamMissing = false;     // the chosen one is not in Windows' list (unplugged)
    juce::String webcamProblem;     // why the capture fails (busy, blocked...; empty: it does not)
    bool overlayOn = false;
    bool hasOverlay = false;        // an overlay image is chosen
    bool tickerOn = false;
};

struct ButtonState
{
    bool lit = false;    // the current source; a toggle that is on
    bool usable = true;  // else greyed (still clickable)
    juce::String tooltip;
};

enum Index
{
    kImage,
    kBrowser,
    kWebcam,
    kOverlay,
    kTicker,
    kCount
};

std::array<ButtonState, kCount> describe(const Facts& facts);

// What clicking a source's button does: switch to it, or first choose what it lacks (an
// image, a webcam). Clicking the webcam that shows already offers the other devices
// (with the mouse only: a shortcut never opens a menu).
enum class Action
{
    None,
    Switch,
    ChooseImage,
    ChooseWebcam,
};
Action clickAction(Source source, const Facts& facts, bool mouse);

Source sourceAt(int index) noexcept; // kImage, kBrowser, kWebcam

} // namespace camswitch

// The row itself. It asks for the facts on the message thread a few times a second, only
// while it is showing.
class CameraSwitch final : public juce::Component, private juce::Timer
{
public:
    static constexpr int kHeight = 24;
    static constexpr int kRateHz = 4;

    explicit CameraSwitch(std::function<camswitch::Facts()> query);
    ~CameraSwitch() override;

    std::function<void(camswitch::Source)> onSource; // a source button was clicked
    std::function<void()> onOverlay, onTicker;

    void refresh();

    void resized() override;
    void visibilityChanged() override;
    void parentHierarchyChanged() override;

private:
    class Segment;
    void timerCallback() override;
    void updateTimer();

    std::function<camswitch::Facts()> query_;
    std::array<std::unique_ptr<Segment>, camswitch::kCount> buttons_;
};
