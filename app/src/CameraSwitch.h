// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#pragma once

#include "CameraProfiles.h"

#include <juce_gui_basics/juce_gui_basics.h>

#include <functional>
#include <memory>
#include <vector>

// The controls under EZM's camera preview: the camera profile (CameraProfiles.h; a menu
// button next to it for the profile commands), one button for every source that can go on
// air now, and the overlay and the ticker on / off. The sources: each image of the profile
// ("Image"; "Image 1", "Image 2" for two), browser video ("Browser": while the extension is
// connected, or the profile uses it, or it is on air), each connected webcam ("Webcam 1",
// "Webcam 2": numbered by device, webcam::Numbers; the device's name in the tooltip) and the
// away image ("Away", last). A click puts that source on air, crossfading from whatever is
// on air; the one on air is lit in the accent (during a fade: the one it fades to; a webcam
// being opened is outlined until its picture comes). A source that cannot show anything now
// (the extension sends no video, a webcam busy or unplugged, no away image) is greyed but
// stays clickable; its tooltip says why. A webcam on air that is unplugged keeps its button,
// outlined in the warning colour. Ctrl+1..9 in EZM's window click the buttons in the order shown, Ctrl+0 Away,
// Ctrl+Shift+1..9 choose profile 1..9 (MainComponent).
namespace camswitch {

using VirtualCamera::Source;

// A connected webcam, as listed and numbered.
struct WebcamFacts
{
    webcam::Device device;
    int number = 0; // webcam::Numbers (0: none)
};

// What the controls show, as the active profile and CameraOutput tell it.
struct Facts
{
    bool cameraOn = false;
    camprofile::Profile profile;         // (its sources: the images, whether it uses the browser, webcam formats)
    std::vector<juce::File> unreadable;  // images of the profile that cannot be read (greyed)
    camprofile::SourceSpec live;         // on air (under the away image while that shows)
    std::vector<WebcamFacts> webcams;    // connected (EZM Camera never among them)
    juce::String liveWebcamProblem;      // the webcam on air: why it shows nothing (busy, blocked; empty: none)
    bool liveWebcamMissing = false;      // ... it is unplugged
    int liveWebcamNumber = 0;            // ... its number (webcam::Numbers; for its button while unplugged)
    bool browserConnected = false;       // the browser extension is connected
    bool browserVideo = false;           // it sends video (frames arrive)
    bool opening = false;                // a webcam is being opened for a switch
    camprofile::SourceSpec openingSource;
    juce::String switchError;            // a switch to a webcam was given up: why
    webcam::Device switchErrorDevice;
    bool away = false;                   // the away image is on air, by hand or not
    bool manualAway = false;             // by hand (the Away button)
    bool hasAwayImage = false;           // an away image is chosen (and can be read)
    bool autoAway = false;               // the automatic away is on (Away settings)
    bool overlayOn = false;
    bool overlayWebcamOnly = true;
    bool hasOverlay = false;             // an overlay image is chosen
    bool tickerOn = false;
    juce::StringArray profiles;          // their names, in the menu's order
    int activeProfile = 0;
};

// The facts a profile gives, with `live` on air; the caller adds what only the devices know.
Facts factsFor(const camprofile::Profile& profile, const camprofile::SourceSpec& live, bool cameraOn);

struct ButtonState
{
    bool lit = false;     // on air; a toggle that is on
    bool usable = true;   // else greyed (still clickable)
    bool pending = false; // being opened (outlined)
    bool warn = false;    // a webcam unplugged, busy, or a switch to it given up (outlined in the warning colour)
    juce::String label;
    juce::String tooltip;
};

enum class Kind
{
    Image,
    Browser,
    Webcam,
    Away,
};

// One button of the row of sources.
struct Button
{
    Kind kind = Kind::Image;
    camprofile::SourceSpec source; // what it puts on air (not Away)
    int key = -1;                  // its shortcut: Ctrl+key (1..9; Away 0; -1: none)
    ButtonState state;
};

// The row: the images, the browser, the webcams (by number), Away last.
std::vector<Button> sources(const Facts& facts);
// The toggles.
ButtonState overlayButton(const Facts& facts);
ButtonState tickerButton(const Facts& facts);

// What clicking a button does: put its source on air (also off the away image: the source
// under it again), nothing (on air already, or being opened), the away image on air by hand
// (also over an automatic away: by hand it stays), off it, or with no away image its
// settings to choose one.
enum class Action
{
    None,
    Show,
    AwayOn,
    AwayOff,
    ChooseAway,
};
Action clickAction(const Button& button, const Facts& facts);

// The button Ctrl+digit clicks (0..9): its index in `row` (-1: none).
int buttonForKey(const std::vector<Button>& row, int digit);

// What Ctrl+digit (0..9) does in EZM's window: Ctrl+digit a button of the row (digit 0..9),
// Ctrl+Shift+1..9 profile 1..9 (profile: 0..8); -1: not that.
struct Shortcut
{
    int button = -1; // the digit
    int profile = -1;
};
Shortcut shortcut(int digit, bool shift);

// The rows the source buttons take in `width` (at least kMinButtonWidth each), and how many
// go on each row (as even as can be).
inline constexpr int kMinButtonWidth = 56;
int rowsFor(int buttons, int width, int gap) noexcept;

} // namespace camswitch

// The controls themselves. They ask for the facts on the message thread a few times a
// second, only while showing, and at once on refresh() (after a switch). Their height follows
// the number of source buttons (heightFor); onHeightChanged when that changes.
class CameraSwitch final : public juce::Component, private juce::Timer
{
public:
    static constexpr int kRowHeight = 24;
    static constexpr int kGap = 4;
    static constexpr int kButtonGap = 2;
    static constexpr int kRateHz = 4;

    explicit CameraSwitch(std::function<camswitch::Facts()> query);
    ~CameraSwitch() override;

    std::function<void(const camswitch::Button&)> onSource;     // a source button was clicked
    std::function<void(const camswitch::Button&)> onSourceMenu; // ... right-clicked
    std::function<void(int)> onProfile;                          // a profile was chosen (its index)
    std::function<void()> onProfileMenu;                         // the button next to the profiles
    std::function<void()> onOverlay, onTicker;
    std::function<void()> onHeightChanged;

    void refresh();
    int heightFor(int width) const;
    // The row as shown (for the shortcuts), and a button to point a menu at (null: none).
    const std::vector<camswitch::Button>& row() const noexcept { return row_; }
    juce::Component* buttonFor(const camswitch::Button& button);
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
    std::vector<camswitch::Button> row_;
    std::vector<std::unique_ptr<Segment>> sourceButtons_;
    std::unique_ptr<Segment> overlay_, ticker_;
};
