// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <functional>

class CameraOutput;
namespace camprofile {
class Store;
}

// Camera menu > Profile settings: all of the active camera profile in one place. Its name,
// then tabs: Picture (the source it starts with and a second one, the transition, fit and mirror) and
// the Away, Overlay and Ticker settings (their own dialogs' contents). Everything changes the
// active profile as it is edited; when another profile becomes active meanwhile (the
// selector under the preview, a shortcut) the dialog shows that one.
class ProfileSettings final : public juce::Component, private juce::Timer
{
public:
    ProfileSettings(CameraOutput& camera, camprofile::Store& profiles);
    ~ProfileSettings() override;

    std::function<juce::String(const juce::String&)> onRename; // renames the active profile: an error, or ""
    std::function<void()> onSlotsChanged;                       // a source changed here

    void paint(juce::Graphics&) override;
    void resized() override;

    static constexpr int kWidth = 600, kHeight = 780;

private:
    class PicturePage;

    void timerCallback() override;
    void build();
    void rename();

    CameraOutput& camera_;
    camprofile::Store& profiles_;
    juce::Label nameLabel_, hint_;
    juce::TextEditor name_;
    juce::TextButton close_{ "Close" };
    juce::TabbedComponent tabs_{ juce::TabbedButtonBar::TabsAtTop };
    juce::uint64 serial_ = 0;
    juce::String shownId_;
};
