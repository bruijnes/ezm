// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#include "CameraSwitch.h"

#include <EzmTheme.h>

namespace theme = ezm::theme;

namespace camswitch {

Source sourceAt(int index) noexcept
{
    return index == kBrowser ? Source::Browser : index == kWebcam ? Source::Webcam : Source::Image;
}

std::array<ButtonState, kCount> describe(const Facts& f)
{
    std::array<ButtonState, kCount> b;
    const juce::String off = f.cameraOn ? juce::String() : juce::String("\nEZM Camera is off (Camera menu).");

    b[kImage].lit = f.source == Source::Image;
    b[kImage].usable = f.hasImage;
    b[kImage].tooltip = (f.hasImage ? juce::String("Show the image") : juce::String("No image chosen: click to choose one"))
                        + " (Ctrl+1)" + off;

    b[kBrowser].lit = f.source == Source::Browser;
    b[kBrowser].usable = f.browserConnected;
    b[kBrowser].tooltip = juce::String(f.browserVideo       ? "Show the video the browser sends"
                                       : f.browserConnected ? "Browser video: the extension is connected, no video is sent; "
                                                              "the image shows meanwhile"
                                                            : "Browser video: no browser extension is connected (Camera menu: "
                                                              "Browser video help); the image shows meanwhile")
                          + " (Ctrl+2)" + off;

    b[kWebcam].lit = f.source == Source::Webcam;
    b[kWebcam].usable = f.webcamChosen && !f.webcamMissing && f.webcamProblem.isEmpty();
    b[kWebcam].tooltip = (!f.webcamChosen         ? juce::String("No webcam chosen: click to choose one")
                          : f.webcamMissing       ? "Webcam " + f.webcamName + " is not connected"
                          : f.webcamProblem.isNotEmpty() ? "Webcam " + f.webcamName + ": " + f.webcamProblem
                                                  : "Show the webcam " + f.webcamName
                                                        + (f.source == Source::Webcam ? " (click: choose another)" : ""))
                         + " (Ctrl+3)" + off;

    b[kOverlay].lit = f.overlayOn;
    b[kOverlay].usable = f.hasOverlay;
    b[kOverlay].tooltip = f.hasOverlay ? juce::String("The overlay over the picture: on / off")
                                       : juce::String("No overlay image chosen (Camera menu: Overlay settings)");

    b[kTicker].lit = f.tickerOn;
    b[kTicker].tooltip = "The news ticker along the bottom: on / off";
    return b;
}

Action clickAction(Source source, const Facts& f, bool mouse)
{
    if (source == Source::Image && !f.hasImage) return Action::ChooseImage;
    if (source == Source::Webcam && (!f.webcamChosen || (mouse && f.source == Source::Webcam))) return Action::ChooseWebcam;
    return source == f.source ? Action::None : Action::Switch;
}

} // namespace camswitch

// One button: a source (lit: shown) or a toggle (lit: on), greyed when not usable.
class CameraSwitch::Segment final : public juce::Button
{
public:
    Segment(const juce::String& name, bool toggle) : juce::Button(name), toggle_(toggle) {}

    void set(const camswitch::ButtonState& state)
    {
        if (state.tooltip != getTooltip()) setTooltip(state.tooltip);
        const bool changed = state.lit != state_.lit || state.usable != state_.usable;
        state_ = state;
        if (changed) repaint();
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
        g.drawFittedText(getName(), getLocalBounds().reduced(2, 0), juce::Justification::centred, 1, 0.85f);
    }

private:
    bool toggle_;
    camswitch::ButtonState state_{ false, true, {} };
};

CameraSwitch::CameraSwitch(std::function<camswitch::Facts()> query) : query_(std::move(query))
{
    const char* names[] = { "Image", "Browser", "Webcam", "Overlay", "Ticker" };
    for (int i = 0; i < camswitch::kCount; ++i) {
        auto& button = buttons_[static_cast<std::size_t>(i)];
        button = std::make_unique<Segment>(names[i], i >= camswitch::kOverlay);
        button->setWantsKeyboardFocus(false); // (EZM's window keeps its shortcuts)
        button->onClick = [this, i] {
            if (i == camswitch::kOverlay) {
                if (onOverlay) onOverlay();
            } else if (i == camswitch::kTicker) {
                if (onTicker) onTicker();
            } else if (onSource) {
                onSource(camswitch::sourceAt(i));
            }
            refresh();
        };
        addAndMakeVisible(*button);
    }
}

CameraSwitch::~CameraSwitch() = default;

void CameraSwitch::refresh()
{
    if (!query_) return;
    const auto states = camswitch::describe(query_());
    for (std::size_t i = 0; i < states.size(); ++i) buttons_[i]->set(states[i]);
}

void CameraSwitch::resized()
{
    // The sources share the width; the toggles follow after a gap, when there is room for them.
    auto r = getLocalBounds();
    const bool toggles = r.getWidth() >= 220;
    auto sources = toggles ? r.removeFromLeft(r.getWidth() * 3 / 5) : r;
    if (toggles) r.removeFromLeft(6);
    const int gap = 2;
    const int w = (sources.getWidth() - 2 * gap) / 3;
    for (int i = 0; i < 3; ++i) {
        auto& button = *buttons_[static_cast<std::size_t>(i)];
        button.setBounds(i < 2 ? sources.removeFromLeft(w) : sources);
        sources.removeFromLeft(gap);
    }
    buttons_[camswitch::kOverlay]->setVisible(toggles);
    buttons_[camswitch::kTicker]->setVisible(toggles);
    if (toggles) {
        const int tw = (r.getWidth() - gap) / 2;
        buttons_[camswitch::kOverlay]->setBounds(r.removeFromLeft(tw));
        r.removeFromLeft(gap);
        buttons_[camswitch::kTicker]->setBounds(r);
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
