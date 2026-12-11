// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <functional>

// What EZM Camera outputs now, for the preview (CameraOutput gives it on the message thread).
struct CameraPreviewState
{
    bool on = false;         // EZM Camera enabled
    juce::Image frame;       // the 1280x720 frame it shows; null while on: the idle frame
    juce::uint64 serial = 0; // changes whenever `frame` does
    juce::String label;      // "Browser video · 30 fps", "Image", "Camera off"...
};

// A small 16:9 view of what EZM Camera sends to the apps, with a line under it naming the
// source and rate. It asks for the state at most 15 times a second, on the message thread,
// and only while it is showing; a new frame is scaled down once (a cheap box filter into
// an image of the view's physical size) and then just drawn. While the camera is off it
// shows a dark placeholder with a hint. The x in the corner hides it (onClose).
class CameraPreview final : public juce::Component, public juce::SettableTooltipClient, private juce::Timer
{
public:
    static constexpr int kPreferredWidth = 240;
    static constexpr int kLabelHeight = 20;
    static constexpr int kRateHz = 15;

    explicit CameraPreview(std::function<CameraPreviewState()> query);

    std::function<void()> onClose;
    // The height for a width: the 16:9 view and the line under it.
    static int heightForWidth(int width) noexcept { return width * 9 / 16 + kLabelHeight; }

    // A cheap downscale (each output pixel averages up to 4 x 4 samples of its source area).
    static juce::Image downscale(const juce::Image& source, int width, int height);

    void refresh(); // query and repaint now (also used by the timer)

    void paint(juce::Graphics&) override;
    void resized() override;
    void visibilityChanged() override;
    void parentHierarchyChanged() override;
    void mouseMove(const juce::MouseEvent&) override;
    void mouseExit(const juce::MouseEvent&) override;
    void mouseDown(const juce::MouseEvent&) override;

private:
    void timerCallback() override { refresh(); }
    void updateTimer();
    juce::Rectangle<int> videoArea() const;
    juce::Rectangle<int> closeArea() const;
    juce::Rectangle<int> labelArea() const;

    std::function<CameraPreviewState()> query_;
    CameraPreviewState state_;
    juce::Image scaled_;        // state_.frame (or the idle frame) at the view's physical size
    juce::uint64 scaledSerial_ = 0;
    bool scaledIdle_ = false;
    bool hoverClose_ = false;
};
