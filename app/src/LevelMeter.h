// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#pragma once

#include "MeterScale.h"

#include <juce_gui_basics/juce_gui_basics.h>

#include <array>
#include <functional>

// The highest peak of the peak hold (LevelMeter::peakHold) as a number ("-12.3"), coloured
// by the meter's zones. It repaints only when the shown text changes, i.e. by 0.1 dB or more.
class PeakReadout final : public juce::Component, public juce::SettableTooltipClient
{
public:
    PeakReadout();

    void setDb(float db);
    juce::String text() const { return meter::formatReadout(tenths_); }
    static juce::Colour colourFor(int tenths);
    std::function<void()> onClick;
    std::function<void()> onMenu; // a right click

    juce::String getTooltip() override;
    void paint(juce::Graphics&) override;
    void mouseDown(const juce::MouseEvent&) override;

private:
    int tenths_ = meter::kSilentTenths;
};

// A studio-style LED meter for one or two channels: segments coloured by zone
// (MeterScale.h: green, yellow, orange, red; unlit ones dimmed), a peak segment at the
// highest peak of the peak hold, and a clip light at the end that latches at -0.1 dBFS
// until the meter is clicked (or onClick, when set, runs instead). A right click on any
// meter or readout chooses the peak hold of all meters. readout() shows that
// peak as a number (the higher of the channels); the owner places it next to the meter.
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
    void resetClip(); // also starts the held peaks afresh
    // The peak hold of every meter in seconds (meter::kPeakHoldChoices; 0: until the meter is
    // clicked). onPeakHoldChosen runs when the person picks one, for the owner to save it.
    static double peakHold() noexcept;
    static void setPeakHold(double seconds);
    static inline std::function<void(double)> onPeakHoldChosen;
    static void showPeakHoldMenu(juce::Component& target);
    void reset(); // forget the level, the peaks and the clip light (another signal follows)
    std::function<void()> onClick; // a click on the meter or its readout; default: resetClip()
    bool clipped() const noexcept;
    const meter::Ballistics& channel(int index) const { return meters_[static_cast<std::size_t>(index)].ballistics; }
    float peakDb() const noexcept; // the readout's value: the higher channel's window peak
    PeakReadout& readout() noexcept { return readout_; }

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
    PeakReadout readout_;
    std::vector<meter::Segment> scale_;
    std::vector<juce::Colour> litColours_, unlitColours_;
    double lastTime_ = -1.0;
};
