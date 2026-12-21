// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#pragma once

#include "CameraProfiles.h"

#include <juce_gui_basics/juce_gui_basics.h>

#include <array>
#include <functional>

// The controls under EZM's camera preview: the camera profile (CameraProfiles.h; a menu
// button next to it for the profile commands), what goes on air (Primary, Secondary: each
// button names its source; Away: the away image, by hand), lit in the accent for the one
// EZM Camera sends (during a fade: the one it fades to), and the overlay and the ticker on /
// off. A source that cannot show anything now (no image chosen, no browser extension
// connected, the webcam unplugged, no away image) is greyed but stays clickable; its
// tooltip says why. A right-click on a source chooses what it is (on Away: its settings).
// Ctrl+1/2/3 in EZM's window do what the Primary, Secondary and Away buttons do,
// Ctrl+Shift+1..9 choose profile 1..9 (MainComponent).
namespace camswitch {

using VirtualCamera::Source;

// One of the two sources, as the buttons show it.
struct SlotFacts
{
    bool present = true;            // (the secondary is optional)
    Source kind = Source::Image;
    juce::String label;             // camprofile::shortName
    bool hasImage = false;          // an image is chosen (and can be read)
    bool webcamChosen = false;
    juce::String webcamName;
    bool webcamMissing = false;     // the chosen one is not in Windows' list (unplugged)
    juce::String webcamProblem;     // why the capture fails (busy, blocked...; empty: it does not)
};

// What the controls show, as the active profile and CameraOutput tell it.
struct Facts
{
    bool cameraOn = false;
    int shown = 0;                  // the slot showing: 0 primary, 1 secondary
    std::array<SlotFacts, 2> slots;
    bool away = false;              // the away image is on air (over the slot), by hand or not
    bool manualAway = false;        // by hand (the Away button)
    bool hasAwayImage = false;      // an away image is chosen (and can be read)
    bool autoAway = false;          // the automatic away is on (Away settings)
    bool browserConnected = false;  // the browser extension is connected
    bool browserVideo = false;      // it sends video (frames arrive)
    bool overlayOn = false;
    bool hasOverlay = false;        // an overlay image is chosen
    bool tickerOn = false;
    juce::StringArray profiles;     // their names, in the menu's order
    int activeProfile = 0;
};

// The facts a profile gives (with the source `shown` showing); the caller adds what only the
// devices know (the browser, whether the webcam is there, whether the image could be read).
Facts factsFor(const camprofile::Profile& profile, int shown, bool cameraOn);

struct ButtonState
{
    bool lit = false;    // the source showing; a toggle that is on
    bool usable = true;  // else greyed (still clickable)
    juce::String label;
    juce::String tooltip;
};

enum Index
{
    kPrimary,
    kSecondary,
    kAway,
    kOverlay,
    kTicker,
    kCount
};

std::array<ButtonState, kCount> describe(const Facts& facts);

// What is on air: one of kPrimary, kSecondary, kAway.
int onAir(const Facts& facts);

// What clicking Primary, Secondary or Away (kPrimary, kSecondary, kAway) does. A source:
// put it on air, or first choose what it lacks (a source at all, an image, a webcam);
// clicking the one on air does nothing, except that the webcam on air offers the other
// devices (with the mouse only: a shortcut never opens a menu), and that while the away
// image is on air it goes back to the slot under it. Away: the away image on air by hand,
// and off again (also over an automatic away: by hand it stays); with no away image, its
// settings to choose one.
enum class Action
{
    None,
    Switch,
    ChooseSource,
    ChooseImage,
    ChooseWebcam,
    AwayOn,
    AwayOff,
    ChooseAway,
};
Action clickAction(int button, const Facts& facts, bool mouse);

// What Ctrl+digit (1..9) does in EZM's window: Ctrl+1/2/3 click Primary, Secondary, Away
// (button: kPrimary...kAway), Ctrl+Shift+1..9 choose profile 1..9 (profile: 0..8); -1: not that.
struct Shortcut
{
    int button = -1;
    int profile = -1;
};
Shortcut shortcut(int digit, bool shift);

} // namespace camswitch

// The controls themselves. They ask for the facts on the message thread a few times a
// second, only while showing, and at once on refresh() (after a switch).
class CameraSwitch final : public juce::Component, private juce::Timer
{
public:
    static constexpr int kRowHeight = 24;
    static constexpr int kGap = 4;
    static constexpr int kHeight = 3 * kRowHeight + 2 * kGap;
    static constexpr int kRateHz = 4;

    explicit CameraSwitch(std::function<camswitch::Facts()> query);
    ~CameraSwitch() override;

    std::function<void(int)> onSlot;           // Primary, Secondary or Away was clicked (kPrimary...kAway)
    std::function<void(int)> onSlotMenu;       // ... right-clicked: choose its source (Away: its settings)
    std::function<void(int)> onProfile;        // a profile was chosen (its index)
    std::function<void()> onProfileMenu;       // the button next to the profiles
    std::function<void()> onOverlay, onTicker;

    void refresh();
    juce::Component& slotButton(int button); // (for a menu to point at; kPrimary...kAway)
    juce::Component& profileMenuButton() noexcept { return menu_; }

    void resized() override;
    void visibilityChanged() override;
    void parentHierarchyChanged() override;

private:
    class Segment;
    void timerCallback() override;
    void updateTimer();

    std::function<camswitch::Facts()> query_;
    juce::ComboBox profiles_;
    juce::TextButton menu_;
    juce::StringArray profileNames_;
    std::array<std::unique_ptr<Segment>, camswitch::kCount> buttons_;
};
