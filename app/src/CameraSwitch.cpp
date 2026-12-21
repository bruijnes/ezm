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
    f.overlayOn = p.overlayOn;
    f.hasOverlay = p.overlayImage != juce::File();
    f.tickerOn = p.tickerOn;
    return f;
}

std::array<ButtonState, kCount> describe(const Facts& f)
{
    std::array<ButtonState, kCount> b;
    const juce::String off = f.cameraOn ? juce::String() : juce::String("\nEZM Camera is off (Camera menu).");
    for (int i = 0; i < 2; ++i) {
        const auto& s = f.slots[static_cast<std::size_t>(i)];
        auto& state = b[static_cast<std::size_t>(i)];
        const juce::String which = i == 0 ? "Primary" : "Secondary";
        const juce::String keys = " (Ctrl+" + juce::String(i + 1) + "; right-click: choose the source)";
        state.lit = f.shown == i && s.present;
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
                                                                    + (f.shown == i ? " (click: choose another)" : ""));
            break;
        }
        state.tooltip << keys << off;
    }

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

Action clickAction(int slot, const Facts& f, bool mouse)
{
    const auto& s = f.slots[slot == 1 ? 1u : 0u];
    if (!s.present) return mouse ? Action::ChooseSource : Action::None;
    if (s.kind == Source::Image && !s.hasImage) return Action::ChooseImage;
    if (s.kind == Source::Webcam && (!s.webcamChosen || (mouse && f.shown == slot))) return Action::ChooseWebcam;
    return slot == f.shown ? Action::None : Action::Switch;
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
        if (i < camswitch::kOverlay)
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

juce::Component& CameraSwitch::slotButton(int slot) { return *buttons_[slot == 1 ? 1u : 0u]; }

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
    // Three rows: the profile (and its menu), the two sources, the two toggles.
    auto r = getLocalBounds();
    auto row = r.removeFromTop(kRowHeight);
    menu_.setBounds(row.removeFromRight(28));
    row.removeFromRight(2);
    profiles_.setBounds(row);
    r.removeFromTop(kGap);
    const int gap = 2;
    for (const int first : { static_cast<int>(camswitch::kPrimary), static_cast<int>(camswitch::kOverlay) }) {
        row = r.removeFromTop(kRowHeight);
        r.removeFromTop(kGap);
        const int w = (row.getWidth() - gap) / 2;
        buttons_[static_cast<std::size_t>(first)]->setBounds(row.removeFromLeft(w));
        row.removeFromLeft(gap);
        buttons_[static_cast<std::size_t>(first + 1)]->setBounds(row);
    }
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
