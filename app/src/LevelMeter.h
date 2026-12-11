// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#pragma once

#include "MeterScale.h"

#include <juce_gui_basics/juce_gui_basics.h>

#include <array>

// A studio-style LED meter for one or two channels: segments coloured by zone
// (MeterScale.h: green, yellow, orange, red; unlit ones dimmed), a peak-hold segment, and
// a clip light at the end that latches at -0.1 dBFS until the meter is clicked.
//
// Feed it once per GUI tick with each channel's sample peak since the previous tick
// (NodeState's PeakMeter::take); the ballistics use the real time between calls. It
// repaints only itself, and only when a segment, the peak or the clip light changes; the
// segment rectangles and colours are worked out in resized().
class LevelMeter final : public juce::Component, public juce::SettableTooltipClient
{
public:
    enum class Orientation { Vertical, Horizontal };

    explicit LevelMeter(Orientation orientation = Orientation::Vertical, int channels = 1);

    void setNumChannels(int channels); // 1 or 2
    int numChannels() const noexcept { return channels_; }
    void update(float peakLeft, float peakRight = 0.0f);
    // As update(), with the time given (seconds, any monotonic clock): for tests and snapshots.
    void updateAt(double nowSeconds, float peakLeft, float peakRight = 0.0f);
    void resetClip();
    bool clipped() const noexcept;
    const meter::Ballistics& channel(int index) const { return meters_[static_cast<std::size_t>(index)].ballistics; }

    void paint(juce::Graphics&) override;
    void resized() override;
    void mouseDown(const juce::MouseEvent&) override;

private:
    struct Channel
    {
        meter::Ballistics ballistics;
        int lit = 0;     // segments lit (drawn state)
        int peak = -1;   // the peak segment shown (-1: none)
        bool clip = false;
        std::vector<juce::Rectangle<float>> segments; // bottom (or left) first
        juce::Rectangle<float> clipLight;
    };

    void refresh(); // repaint when what is drawn changed

    Orientation orientation_;
    int channels_;
    std::array<Channel, 2> meters_;
    std::vector<meter::Segment> scale_;
    std::vector<juce::Colour> litColours_, unlitColours_;
    double lastTime_ = -1.0;
};
