// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#include "CameraSwitch.h"

#include <EzmTheme.h>

namespace theme = ezm::theme;

namespace camswitch {

namespace {

SlotFacts slotFacts(const camprofile::SourceSpec& spec, bool present)
{
    SlotFacts s;
    s.present = present;
    s.kind = spec.kind;
    s.label = present ? camprofile::shortName(spec) : juce::String("(none)");
    s.hasImage = spec.image != juce::File();
    s.webcamChosen = spec.webcam.name.isNotEmpty() || spec.webcam.link.isNotEmpty();
    s.webcamName = spec.webcam.name;
    return s;
}

} // namespace

Facts factsFor(const camprofile::Profile& p, int shown, bool cameraOn)
{
    Facts f;
    f.cameraOn = cameraOn;
    f.shown = shown == 1 && p.hasSecondary ? 1 : 0;
    f.slots[0] = slotFacts(p.primary, true);
    f.slots[1] = slotFacts(p.secondary, p.hasSecondary);
    f.hasAwayImage = p.awayImage != juce::File();
    f.autoAway = p.awayOn;
    f.overlayOn = p.overlayOn;
    f.hasOverlay = p.overlayImage != juce::File();
    f.tickerOn = p.tickerOn;
    return f;
}

int onAir(const Facts& f)
{
    if (f.away) return kAway;
    return f.shown == 1 && f.slots[1].present ? kSecondary : kPrimary;
}

std::array<ButtonState, kCount> describe(const Facts& f)
{
    std::array<ButtonState, kCount> b;
    const juce::String off = f.cameraOn ? juce::String() : juce::String("\nEZM Camera is off (Camera menu).");
    const int air = onAir(f);
    for (int i = 0; i < 2; ++i) {
        const auto& s = f.slots[static_cast<std::size_t>(i)];
        auto& state = b[static_cast<std::size_t>(i)];
        const juce::String which = i == 0 ? "Primary" : "Secondary";
        const juce::String keys = " (Ctrl+" + juce::String(i + 1) + "; right-click: choose the source)";
        state.lit = air == i;
        state.label = s.label;
        if (!s.present) {
            state.usable = false;
            state.label = "+ " + which;
            state.tooltip = "No secondary source: click to choose one";
            continue;
        }
        switch (s.kind) {
        case Source::Image:
            state.usable = s.hasImage;
            state.tooltip = which + (s.hasImage ? ": show the image " + s.label : juce::String(": no image chosen, click to choose one"));
            break;
        case Source::Browser:
            state.usable = f.browserConnected;
            state.tooltip = which
                            + (f.browserVideo       ? juce::String(": show the video the browser sends")
                               : f.browserConnected ? juce::String(": browser video; the extension is connected, no video is sent; "
                                                                   "the image shows meanwhile")
                                                    : juce::String(": browser video; no browser extension is connected (Camera menu: "
                                                                   "Browser video help); the image shows meanwhile"));
            break;
        case Source::Webcam:
            state.usable = s.webcamChosen && !s.webcamMissing && s.webcamProblem.isEmpty();
            state.tooltip = which
                            + (!s.webcamChosen                ? juce::String(": no webcam chosen, click to choose one")
                               : s.webcamMissing              ? ": webcam " + s.webcamName + " is not connected"
                               : s.webcamProblem.isNotEmpty() ? ": webcam " + s.webcamName + ": " + s.webcamProblem
                                                              : ": show the webcam " + s.webcamName
                                                                    + (air == i ? " (click: choose another)" : ""));
            break;
        }
        if (f.away && f.shown == i) state.tooltip << "\nUnder the away image: click to put it back on air";
        state.tooltip << keys << off;
    }

    auto& away = b[kAway];
    away.label = "Away";
    away.lit = f.away;
    away.usable = f.hasAwayImage;
    away.tooltip = !f.hasAwayImage ? juce::String("Away: no away image chosen, click to choose one (Away settings)")
                   : f.manualAway  ? juce::String("Away: the away image is on air; click (or Primary / Secondary) to go back")
                   : f.away        ? juce::String("Away: on air, nobody has used the computer for a while; click to keep it on air")
                                   : juce::String("Away: put the away image on air now (any source); click again to go back");
    away.tooltip << " (Ctrl+3; right-click: Away settings)" << off;

    b[kOverlay].label = "Overlay";
    b[kOverlay].lit = f.overlayOn;
    b[kOverlay].usable = f.hasOverlay;
    b[kOverlay].tooltip = f.hasOverlay ? juce::String("The overlay over the picture: on / off")
                                       : juce::String("No overlay image chosen (Camera menu: Overlay settings)");

    b[kTicker].label = "Ticker";
    b[kTicker].lit = f.tickerOn;
    b[kTicker].tooltip = "The news ticker along the bottom: on / off";
    return b;
}

Action clickAction(int button, const Facts& f, bool mouse)
{
    if (button == kAway) {
        if (!f.hasAwayImage) return Action::ChooseAway;
        return f.manualAway ? Action::AwayOff : Action::AwayOn;
    }
    const int slot = button == kSecondary ? 1 : 0;
    const auto& s = f.slots[static_cast<std::size_t>(slot)];
    if (!s.present) return mouse ? Action::ChooseSource : Action::None;
    if (s.kind == Source::Image && !s.hasImage) return Action::ChooseImage;
    if (s.kind == Source::Webcam && !s.webcamChosen) return Action::ChooseWebcam;
    if (f.away) return Action::Switch; // off the away image, to this slot
    if (s.kind == Source::Webcam && mouse && f.shown == slot) return Action::ChooseWebcam;
    return slot == f.shown ? Action::None : Action::Switch;
}

Shortcut shortcut(int digit, bool shift)
{
    Shortcut s;
    if (digit < 1 || digit > 9) return s;
    if (shift) s.profile = digit - 1;
    else if (digit <= 3) s.button = digit == 1 ? kPrimary : digit == 2 ? kSecondary : kAway;
    return s;
}

} // namespace camswitch

// One button: a source (lit: shown) or a toggle (lit: on), greyed when not usable.
class CameraSwitch::Segment final : public juce::Button
{
public:
    explicit Segment(bool toggle) : juce::Button({}), toggle_(toggle) {}

    std::function<void()> onRightClick;

    void set(const camswitch::ButtonState& state)
    {
        if (state.tooltip != getTooltip()) setTooltip(state.tooltip);
        const bool changed = state.lit != state_.lit || state.usable != state_.usable || state.label != state_.label;
        state_ = state;
        if (changed) repaint();
    }

    void mouseDown(const juce::MouseEvent& e) override
    {
        if (e.mods.isPopupMenu()) {
            if (onRightClick) onRightClick();
            return;
        }
        juce::Button::mouseDown(e);
    }
    void mouseUp(const juce::MouseEvent& e) override
    {
        if (!e.mods.isPopupMenu()) juce::Button::mouseUp(e);
    }

    void paintButton(juce::Graphics& g, bool highlighted, bool down) override
    {
        const auto r = getLocalBounds().toFloat().reduced(0.5f);
        const bool sourceLit = !toggle_ && state_.lit;
        auto fill = sourceLit ? theme::accent : highlighted || down ? theme::controlHover : theme::control;
        if (sourceLit && (highlighted || down)) fill = fill.brighter(0.08f);
        g.setColour(fill);
        g.fillRoundedRectangle(r, 3.0f);
        if (toggle_ && state_.lit) { // on: an accent outline and text
            g.setColour(theme::accent.withAlpha(0.8f));
            g.drawRoundedRectangle(r.reduced(0.5f), 3.0f, 1.0f);
        }
        g.setColour(sourceLit                  ? theme::onAccent
                    : !state_.usable           ? theme::textDim
                    : toggle_ && state_.lit    ? theme::accent
                    : toggle_                  ? theme::textMuted
                                               : theme::text);
        g.setFont(juce::FontOptions(12.0f, sourceLit ? juce::Font::bold : juce::Font::plain));
        g.drawFittedText(state_.label, getLocalBounds().reduced(4, 0), juce::Justification::centred, 1, 0.7f);
    }

private:
    bool toggle_;
    camswitch::ButtonState state_{ false, true, {}, {} };
};

CameraSwitch::CameraSwitch(std::function<camswitch::Facts()> query) : query_(std::move(query))
{
    for (int i = 0; i < camswitch::kCount; ++i) {
        auto& button = buttons_[static_cast<std::size_t>(i)];
        button = std::make_unique<Segment>(i >= camswitch::kOverlay);
        button->setWantsKeyboardFocus(false); // (EZM's window keeps its shortcuts)
        button->onClick = [this, i] {
            if (i == camswitch::kOverlay) {
                if (onOverlay) onOverlay();
            } else if (i == camswitch::kTicker) {
                if (onTicker) onTicker();
            } else if (onSlot) {
                onSlot(i);
            }
            refresh();
        };
        if (i < camswitch::kOverlay) // (Primary, Secondary, Away)
            button->onRightClick = [this, i] {
                if (onSlotMenu) onSlotMenu(i);
            };
        addAndMakeVisible(*button);
    }
    profiles_.setTooltip("Camera profile: all of EZM Camera's settings (Ctrl+Shift+1..9)");
    profiles_.setWantsKeyboardFocus(false);
    profiles_.onChange = [this] {
        const int index = profiles_.getSelectedItemIndex();
        if (index >= 0 && onProfile) onProfile(index);
        refresh();
    };
    addAndMakeVisible(profiles_);
    menu_.setButtonText(juce::String::fromUTF8("\xe2\x80\xa6")); // "..."
    menu_.setTooltip("Profiles: new, rename, duplicate, delete, settings");
    menu_.setWantsKeyboardFocus(false);
    menu_.onClick = [this] {
        if (onProfileMenu) onProfileMenu();
    };
    addAndMakeVisible(menu_);
}

CameraSwitch::~CameraSwitch() = default;

juce::Component& CameraSwitch::slotButton(int button)
{
    return *buttons_[button == camswitch::kSecondary || button == camswitch::kAway ? static_cast<std::size_t>(button) : 0u];
}

void CameraSwitch::refresh()
{
    if (!query_) return;
    const auto facts = query_();
    if (facts.profiles != profileNames_) {
        profileNames_ = facts.profiles;
        profiles_.clear(juce::dontSendNotification);
        for (int i = 0; i < profileNames_.size(); ++i) profiles_.addItem(profileNames_[i], i + 1);
    }
    if (profiles_.getSelectedItemIndex() != facts.activeProfile)
        profiles_.setSelectedItemIndex(facts.activeProfile, juce::dontSendNotification);
    const auto states = camswitch::describe(facts);
    for (std::size_t i = 0; i < states.size(); ++i) buttons_[i]->set(states[i]);
}

void CameraSwitch::resized()
{
    // Three rows: the profile (and its menu); what goes on air (the two sources, and Away,
    // narrower: its label is short); the two toggles.
    auto r = getLocalBounds();
    auto row = r.removeFromTop(kRowHeight);
    menu_.setBounds(row.removeFromRight(28));
    row.removeFromRight(2);
    profiles_.setBounds(row);
    r.removeFromTop(kGap);
    const int gap = 2;
    const auto button = [this](int i) -> juce::Component& { return *buttons_[static_cast<std::size_t>(i)]; };
    row = r.removeFromTop(kRowHeight);
    r.removeFromTop(kGap);
    button(camswitch::kAway).setBounds(row.removeFromRight(juce::jlimit(40, 56, row.getWidth() / 5)));
    row.removeFromRight(gap);
    const int w = (row.getWidth() - gap) / 2;
    button(camswitch::kPrimary).setBounds(row.removeFromLeft(w));
    row.removeFromLeft(gap);
    button(camswitch::kSecondary).setBounds(row);
    row = r.removeFromTop(kRowHeight);
    button(camswitch::kOverlay).setBounds(row.removeFromLeft((row.getWidth() - gap) / 2));
    row.removeFromLeft(gap);
    button(camswitch::kTicker).setBounds(row);
}

void CameraSwitch::updateTimer()
{
    if (isVisible() && getParentComponent() != nullptr) {
        if (!isTimerRunning()) startTimerHz(kRateHz);
        timerCallback();
    } else {
        stopTimer();
    }
}

void CameraSwitch::timerCallback()
{
    if (isShowing() && !getBounds().isEmpty()) refresh();
}

void CameraSwitch::visibilityChanged() { updateTimer(); }
void CameraSwitch::parentHierarchyChanged() { updateTimer(); }
