// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#include "CameraSwitch.h"

#include <EzmTheme.h>

#include <algorithm>

namespace theme = ezm::theme;

namespace camswitch {

namespace {

std::vector<const camprofile::SourceSpec*> profileSources(const camprofile::Profile& p)
{
    std::vector<const camprofile::SourceSpec*> v{ &p.primary };
    if (p.hasSecondary) v.push_back(&p.secondary);
    return v;
}

juce::String formatFor(const camprofile::Profile& p, const webcam::Device& device)
{
    for (const auto* s : profileSources(p))
        if (s->kind == Source::Webcam && webcam::sameDevice(s->webcam, device)) return s->webcamFormat;
    return {};
}

juce::String webcamLabel(int number) { return number > 0 ? "Webcam " + juce::String(number) : juce::String("Webcam"); }

} // namespace

Facts factsFor(const camprofile::Profile& p, const camprofile::SourceSpec& live, bool cameraOn)
{
    Facts f;
    f.cameraOn = cameraOn;
    f.profile = p;
    f.live = live;
    f.hasAwayImage = p.awayImage != juce::File();
    f.autoAway = p.awayOn;
    f.overlayOn = p.overlayOn;
    f.overlayWebcamOnly = p.overlayWebcamOnly;
    f.hasOverlay = p.overlayImage != juce::File();
    f.tickerOn = p.tickerOn;
    return f;
}

std::vector<Button> sources(const Facts& f)
{
    std::vector<Button> row;
    const auto sources = profileSources(f.profile);

    // The profile's images.
    std::vector<juce::File> images;
    for (const auto* s : sources)
        if (s->kind == Source::Image && s->image != juce::File() && std::find(images.begin(), images.end(), s->image) == images.end())
            images.push_back(s->image);
    for (std::size_t i = 0; i < images.size(); ++i) {
        Button b;
        b.kind = Kind::Image;
        b.source.kind = Source::Image;
        b.source.image = images[i];
        b.state.label = images.size() == 1 ? juce::String("Image") : "Image " + juce::String(static_cast<int>(i) + 1);
        b.state.usable = std::find(f.unreadable.begin(), f.unreadable.end(), images[i]) == f.unreadable.end();
        b.state.tooltip = b.state.usable ? "The image " + images[i].getFileName() : images[i].getFileName() + " cannot be read";
        row.push_back(b);
    }

    // Browser video: while the extension is connected, the profile uses it, or it is on air.
    const camprofile::SourceSpec* browserSlot = nullptr;
    for (const auto* s : sources)
        if (s->kind == Source::Browser && browserSlot == nullptr) browserSlot = s;
    if (f.browserConnected || browserSlot != nullptr || f.live.kind == Source::Browser) {
        Button b;
        b.kind = Kind::Browser;
        b.source.kind = Source::Browser;
        // The image while no video comes: the browser source's, else the first image.
        b.source.image = f.live.kind == Source::Browser ? f.live.image
                         : browserSlot != nullptr      ? browserSlot->image
                         : images.empty()              ? juce::File()
                                                       : images.front();
        b.state.label = "Browser";
        b.state.usable = f.browserConnected;
        b.state.tooltip = f.browserVideo       ? juce::String("The video the browser sends")
                          : f.browserConnected ? juce::String("Browser video: the extension is connected, no video is sent; the image shows meanwhile")
                                               : juce::String("Browser video: no browser extension is connected (Camera menu: Browser video help); "
                                                              "the image shows meanwhile");
        row.push_back(b);
    }

    // The webcams, by number; the one on air also while it is unplugged.
    auto webcams = f.webcams;
    const bool liveWebcam = f.live.kind == Source::Webcam && (f.live.webcam.link.isNotEmpty() || f.live.webcam.name.isNotEmpty());
    const bool liveListed = liveWebcam && std::any_of(webcams.begin(), webcams.end(), [&](const WebcamFacts& w) {
                                return webcam::sameDevice(w.device, f.live.webcam);
                            });
    if (liveWebcam && !liveListed) webcams.push_back({ f.live.webcam, f.liveWebcamNumber });
    std::stable_sort(webcams.begin(), webcams.end(), [](const WebcamFacts& a, const WebcamFacts& b) {
        return (a.number > 0 ? a.number : 1 << 20) < (b.number > 0 ? b.number : 1 << 20);
    });
    for (const auto& w : webcams) {
        Button b;
        b.kind = Kind::Webcam;
        b.source.kind = Source::Webcam;
        b.source.webcam = w.device;
        b.source.webcamFormat = formatFor(f.profile, w.device);
        b.state.label = webcamLabel(w.number);
        const bool isLive = liveWebcam && webcam::sameDevice(w.device, f.live.webcam);
        const auto name = w.device.name.isNotEmpty() ? w.device.name : juce::String("webcam");
        b.state.tooltip = name;
        if (isLive && (!liveListed || f.liveWebcamMissing)) {
            b.state.usable = false;
            b.state.warn = true;
            b.state.tooltip << " is not connected: the idle frame shows until it is plugged in again";
        } else if (isLive && f.liveWebcamProblem.isNotEmpty()) {
            b.state.usable = false;
            b.state.warn = true;
            b.state.tooltip << ": " << f.liveWebcamProblem;
        } else if (f.switchError.isNotEmpty() && webcam::sameDevice(w.device, f.switchErrorDevice)) {
            b.state.usable = false;
            b.state.warn = true;
            b.state.tooltip << "\nCould not switch to it: " << f.switchError << " (click to try again)";
        }
        row.push_back(b);
    }

    int key = 1;
    for (auto& b : row) {
        b.state.lit = !f.away && camprofile::sameSource(b.source, f.live);
        b.state.pending = f.opening && camprofile::sameSource(b.source, f.openingSource);
        if (b.state.pending) b.state.tooltip << "\nOpening...";
        if (key <= 9) b.key = key++;
    }

    // Away, last.
    Button away;
    away.kind = Kind::Away;
    away.key = 0;
    away.state.label = "Away";
    away.state.lit = f.away;
    away.state.usable = f.hasAwayImage;
    away.state.tooltip = !f.hasAwayImage ? juce::String("Away: no away image chosen, click to choose one (Away settings)")
                         : f.manualAway  ? juce::String("Away: the away image is on air; click (or a source) to go back")
                         : f.away        ? juce::String("Away: on air, nobody has used the computer for a while; click to keep it on air")
                                         : juce::String("Away: put the away image on air now (over any source); click again to go back");
    row.push_back(away);

    const juce::String off = f.cameraOn ? juce::String() : juce::String("\nEZM Camera is off (Camera menu).");
    for (auto& b : row) {
        if (b.kind != Kind::Away && f.away && b.state.usable && camprofile::sameSource(b.source, f.live))
            b.state.tooltip << "\nUnder the away image: click to put it back on air";
        if (b.key >= 0) b.state.tooltip << " (Ctrl+" << b.key << (b.kind == Kind::Away ? "; right-click: Away settings" : "") << ")";
        b.state.tooltip << off;
    }
    return row;
}

ButtonState overlayButton(const Facts& f)
{
    ButtonState b;
    b.label = "Overlay";
    b.lit = f.overlayOn;
    b.usable = f.hasOverlay;
    b.tooltip = !f.hasOverlay         ? juce::String("No overlay image chosen (Camera menu: Overlay settings)")
                : f.overlayWebcamOnly ? juce::String("The overlay over the webcam's picture (not over the other sources): on / off")
                                      : juce::String("The overlay over the picture: on / off");
    return b;
}

ButtonState tickerButton(const Facts& f)
{
    ButtonState b;
    b.label = "Ticker";
    b.lit = f.tickerOn;
    b.tooltip = "The news ticker along the bottom: on / off";
    return b;
}

Action clickAction(const Button& button, const Facts& f)
{
    if (button.kind == Kind::Away) {
        if (!f.hasAwayImage) return Action::ChooseAway;
        return f.manualAway ? Action::AwayOff : Action::AwayOn;
    }
    if (f.away) return Action::Show; // off the away image (to this source, or the one under it)
    if (f.opening && camprofile::sameSource(button.source, f.openingSource)) return Action::None;
    if (camprofile::sameSource(button.source, f.live)) return f.opening ? Action::Show : Action::None; // (back: the opening is given up)
    return Action::Show;
}

int buttonForKey(const std::vector<Button>& row, int digit)
{
    for (std::size_t i = 0; i < row.size(); ++i)
        if (row[i].key == digit) return static_cast<int>(i);
    return -1;
}

Shortcut shortcut(int digit, bool shift)
{
    Shortcut s;
    if (digit < 0 || digit > 9) return s;
    if (shift) {
        if (digit >= 1) s.profile = digit - 1;
    } else {
        s.button = digit;
    }
    return s;
}

int rowsFor(int buttons, int width, int gap) noexcept
{
    const int perRow = std::max(1, (width + gap) / (kMinButtonWidth + gap));
    return std::max(1, (buttons + perRow - 1) / perRow);
}

} // namespace camswitch

// One button: a source (lit: on air; outlined: being opened) or a toggle (lit: on), greyed
// when not usable.
class CameraSwitch::Segment final : public juce::Button
{
public:
    explicit Segment(bool toggle) : juce::Button({}), toggle_(toggle) {}

    std::function<void()> onRightClick;

    void set(const camswitch::ButtonState& state)
    {
        if (state.tooltip != getTooltip()) setTooltip(state.tooltip);
        const bool changed = state.lit != state_.lit || state.usable != state_.usable || state.label != state_.label
                             || state.pending != state_.pending || state.warn != state_.warn;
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
        if (state_.warn) { // unplugged, busy, could not be opened
            g.setColour(theme::warn);
            g.drawRoundedRectangle(r.reduced(0.5f), 3.0f, 1.5f);
        } else if ((toggle_ && state_.lit) || (!sourceLit && state_.pending)) { // on, or being opened: an accent outline
            g.setColour(theme::accent.withAlpha(state_.pending ? 1.0f : 0.8f));
            g.drawRoundedRectangle(r.reduced(0.5f), 3.0f, state_.pending ? 1.5f : 1.0f);
        }
        g.setColour(sourceLit                  ? theme::onAccent
                    : !state_.usable           ? theme::textDim
                    : (toggle_ && state_.lit) || state_.pending ? theme::accent
                    : toggle_                  ? theme::textMuted
                                               : theme::text);
        g.setFont(juce::FontOptions(12.0f, sourceLit ? juce::Font::bold : juce::Font::plain));
        g.drawFittedText(state_.label, getLocalBounds().reduced(3, 0), juce::Justification::centred, 1, 0.75f);
    }

private:
    bool toggle_;
    camswitch::ButtonState state_;
};

CameraSwitch::CameraSwitch(std::function<camswitch::Facts()> query) : query_(std::move(query))
{
    overlay_ = std::make_unique<Segment>(true);
    ticker_ = std::make_unique<Segment>(true);
    for (auto* toggle : { overlay_.get(), ticker_.get() }) {
        toggle->setWantsKeyboardFocus(false); // (EZM's window keeps its shortcuts)
        addAndMakeVisible(*toggle);
    }
    overlay_->onClick = [this] {
        if (onOverlay) onOverlay();
        refresh();
    };
    ticker_->onClick = [this] {
        if (onTicker) onTicker();
        refresh();
    };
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

juce::Component* CameraSwitch::buttonFor(const camswitch::Button& button)
{
    for (std::size_t i = 0; i < row_.size() && i < sourceButtons_.size(); ++i)
        if (row_[i].kind == button.kind && (button.kind == camswitch::Kind::Away || camprofile::sameSource(row_[i].source, button.source)))
            return sourceButtons_[i].get();
    return nullptr;
}

int CameraSwitch::heightFor(int width) const
{
    const int rows = camswitch::rowsFor(static_cast<int>(std::max<std::size_t>(1, row_.size())), width, kButtonGap);
    return (rows + 2) * kRowHeight + (rows + 1) * kGap;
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

    const int heightBefore = heightFor(getWidth());
    row_ = camswitch::sources(facts);
    if (sourceButtons_.size() != row_.size()) {
        // Buttons by position: each asks the row for what it is when clicked.
        while (sourceButtons_.size() > row_.size()) sourceButtons_.pop_back();
        while (sourceButtons_.size() < row_.size()) {
            const std::size_t i = sourceButtons_.size();
            auto button = std::make_unique<Segment>(false);
            button->setWantsKeyboardFocus(false);
            button->onClick = [this, i] {
                if (i < row_.size() && onSource) onSource(row_[i]);
                refresh();
            };
            button->onRightClick = [this, i] {
                if (i < row_.size() && onSourceMenu) onSourceMenu(row_[i]);
            };
            addAndMakeVisible(*button);
            sourceButtons_.push_back(std::move(button));
        }
        resized();
    }
    for (std::size_t i = 0; i < row_.size(); ++i) sourceButtons_[i]->set(row_[i].state);
    overlay_->set(camswitch::overlayButton(facts));
    ticker_->set(camswitch::tickerButton(facts));
    if (heightFor(getWidth()) != heightBefore && onHeightChanged) onHeightChanged();
}

void CameraSwitch::resized()
{
    // The profile (and its menu); the sources, wrapped over as many rows as they need, as
    // evenly as can be; the two toggles.
    auto r = getLocalBounds();
    auto row = r.removeFromTop(kRowHeight);
    menu_.setBounds(row.removeFromRight(28));
    row.removeFromRight(2);
    profiles_.setBounds(row);
    r.removeFromTop(kGap);
    const int n = static_cast<int>(sourceButtons_.size());
    const int rows = camswitch::rowsFor(std::max(1, n), r.getWidth(), kButtonGap);
    int next = 0;
    for (int line = 0; line < rows; ++line) {
        const int count = (n - next + (rows - line) - 1) / (rows - line); // (the rest spread over the rows left)
        row = r.removeFromTop(kRowHeight);
        r.removeFromTop(kGap);
        for (int k = 0; k < count; ++k, ++next) {
            const int w = (row.getWidth() - (count - k - 1) * kButtonGap) / (count - k);
            sourceButtons_[static_cast<std::size_t>(next)]->setBounds(row.removeFromLeft(w));
            row.removeFromLeft(kButtonGap);
        }
    }
    row = r.removeFromTop(kRowHeight);
    overlay_->setBounds(row.removeFromLeft((row.getWidth() - kButtonGap) / 2));
    row.removeFromLeft(kButtonGap);
    ticker_->setBounds(row);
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
