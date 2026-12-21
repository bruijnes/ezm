// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#include "MainComponent.h"

#include "BuildInfo.h"
#include "FxFaders.h"
#include "LevelMeter.h"
#include "AwaySettings.h"
#include "OverlaySettings.h"
#include "ProfileSettings.h"
#include "TickerSettings.h"
#include "WebcamCapture.h"

#include <EzmTheme.h>

#include <ezm/FaderLaw.h>

#include <juce_audio_utils/juce_audio_utils.h>

namespace {

namespace theme = ezm::theme;
const auto kBackground = theme::background;
const auto kPanel = theme::panel;
const auto kAccent = theme::accent;
const auto kWarn = theme::warn;
// The meters' peak readouts (LevelMeter.h): the box, and the row above a fader's meter.
constexpr int kReadoutWidth = 32;
constexpr int kReadoutRow = 14;

ezm::NodeId inputFeeding(const ezm::RoutingGraph& g, ezm::NodeId strip)
{
    for (const auto& r : g.routes())
        if (r.to == strip && g.node(r.from)->kind == ezm::NodeKind::Input) return r.from;
    return ezm::kInvalidNode;
}

// What EZM Camera shows, for the preview next to the output strips.
CameraPreviewState previewState(const CameraOutput& camera)
{
    const auto dot = juce::String::fromUTF8(" \xc2\xb7 ");
    CameraPreviewState state;
    state.on = camera.enabled();
    if (!state.on) {
        state.label = "Camera off";
        return state;
    }
    state.frame = camera.shownFrame();
    state.serial = camera.shownSerial();
    const bool image = camera.hasImageFrame(); // (state.frame may be the idle frame under the ticker)
    const auto frames = camera.animationFrames();
    const auto imageLabel = frames > 0 ? "Animated GIF" + dot + juce::String(static_cast<int>(frames)) + " frames" : juce::String("Image");
    if (camera.showingAway()) {
        const auto awayFrames = camera.awayAnimationFrames();
        state.label = (awayFrames > 0 ? "Animated GIF" + dot + juce::String(static_cast<int>(awayFrames)) + " frames"
                                      : juce::String("Image"))
                      + dot + "away";
    } else if (camera.showingBrowserVideo())
        state.label = "Browser video" + dot + juce::String(juce::roundToInt(camera.browserFps())) + " fps";
    else if (camera.showingWebcam()) {
        const auto webcam = camera.webcamCapture().status();
        state.label = "Webcam" + dot + webcam.name + dot + juce::String(webcam.format.width) + "x" + juce::String(webcam.format.height) + " "
                      + juce::String(juce::roundToInt(webcam.fps)) + " fps";
    } else if (camera.source() == VirtualCamera::Source::Webcam)
        state.label = "Idle frame" + dot + camera.webcamStatus();
    else if (camera.source() == VirtualCamera::Source::Browser)
        state.label = (image ? imageLabel : juce::String("Idle frame")) + dot + "no browser video";
    else
        state.label = image ? imageLabel : "Idle frame" + dot + "no image";
    if (camera.opening()) state.label << dot << "opening " << (camera.openingSource().webcam.name.isNotEmpty() ? camera.openingSource().webcam.name : juce::String("the webcam")) << "...";
    else if (camera.switchError().isNotEmpty()) state.label = "Could not switch: " + camera.switchError();
    if (camera.showingOverlay()) state.label << dot << "overlay";
    if (camera.ticker() && camera.tickerMessages() > 0) state.label << dot << "ticker";
    if (camera.busy()) state.label = "Setting up...";
    else if (camera.lastError().isNotEmpty()) state.label = "Error: " + camera.lastError(); // (not describe(): it reads the registry)
    return state;
}

} // namespace

// Lists every channel of the device: stereo pairing, show it in the mixer, put it on the
// surface, and its position (which surface fader it lands on).
class LayoutEditor final : public juce::Component, private juce::Timer
{
public:
    // onChange(true) when the graph must be rebuilt (stereo pairing), else false.
    // reasonOf tells whether a present strip is in use (see ChannelActivity.h);
    // watchedSeconds is how long EZM has been watching input levels.
    LayoutEditor(Session& session, std::function<void(bool)> onChange,
                 std::function<activity::Reason(const Session::Strip&)> reasonOf, std::function<double()> watchedSeconds)
        : session_(session), onChange_(std::move(onChange)), reasonOf_(std::move(reasonOf)),
          watchedSeconds_(std::move(watchedSeconds))
    {
        hint_.setText("Order = fader order. Channels on the MCU fill the surface faders in this order; "
                      "use BANK on the surface for more than 8. Stereo links a channel with the next one.",
                      juce::dontSendNotification);
        hint_.setColour(juce::Label::textColourId, theme::textMuted);
        addAndMakeVisible(hint_);
        hideInactive_.onClick = [this] { setInactiveHidden(); };
        followMixer_.setTooltip("On: the MCU shows exactly the channels shown in the mixer, in the same order, so "
                                "hidden channels leave the MCU too and the rest close up. Buses and outputs ticked "
                                "for MCU stay after them. Off: the MCU ticks per channel decide (they are kept).");
        followMixer_.onClick = [this] {
            session_.setMcuFollowsMixer(followMixer_.getToggleState());
            changed(false);
        };
        addAndMakeVisible(followMixer_);
        showAll_.onClick = [this] {
            for (auto* strip : session_.present()) strip->inMixer = true;
            summary_.setText({}, juce::dontSendNotification);
            changed(false);
        };
        summary_.setColour(juce::Label::textColourId, theme::textMuted);
        addAndMakeVisible(hideInactive_);
        addAndMakeVisible(showAll_);
        addAndMakeVisible(summary_);
        viewport_.setViewedComponent(&rows_, false);
        viewport_.setScrollBarsShown(true, false);
        addAndMakeVisible(viewport_);
        rebuild();
        setSize(640, 520);
        startTimer(1000); // refresh the "silent" / "unrouted" hints
    }

    void resized() override
    {
        auto r = getLocalBounds().reduced(10);
        hint_.setBounds(r.removeFromTop(48));
        auto buttons = r.removeFromTop(28);
        followMixer_.setBounds(buttons.removeFromLeft(150).reduced(2));
        showAll_.setBounds(buttons.removeFromRight(100).reduced(2));
        hideInactive_.setBounds(buttons.removeFromRight(110).reduced(2));
        summary_.setBounds(buttons);
        r.removeFromTop(4);
        viewport_.setBounds(r);
        layoutRows();
    }

    // The session's strips changed elsewhere (an FX fader added or removed).
    void refresh() { rebuild(); }

private:
    struct Row
    {
        juce::Label name, position, activity; // activity: "silent" / "unrouted" hint
        juce::String key; // the strip's Session key; empty for buses and outputs
        juce::ToggleButton stereo{ "Stereo" }, mixer{ "Mixer" }, surface{ "MCU" };
        juce::TextButton up, down;
    };

    void rebuild()
    {
        rows_.removeAllChildren();
        items_.clear();
        followMixer_.setToggleState(session_.mcuFollowsMixer(), juce::dontSendNotification);
        int surfaceIndex = 0;
        for (auto* strip : session_.present()) {
            auto row = std::make_unique<Row>();
            row->key = strip->key;
            row->activity.setFont(juce::FontOptions(11.0f));
            row->activity.setColour(juce::Label::textColourId, theme::textMuted);
            row->activity.setJustificationType(juce::Justification::centredRight);
            row->name.setText(strip->displayName, juce::dontSendNotification);
            row->name.setEditable(false, true, false); // double-click to rename
            row->name.setTooltip(strip->fxFader ? juce::String("FX fader: it moves plugin parameters (a channel's FX menu, "
                                                               "Control with fader). Double-click to rename.")
                                                : "Double-click to rename (channel " + strip->deviceName
                                                      + "). Leave it empty for the device's name.");
            if (strip->fxFader) row->name.setColour(juce::Label::textColourId, kAccent);
            row->name.onTextChange = [this, strip, label = &row->name] {
                const auto text = label->getText().trim();
                strip->customName = text == strip->deviceName ? juce::String() : text;
                changed(true);
            };
            row->stereo.setToggleState(strip->stereo, juce::dontSendNotification);
            row->stereo.setEnabled(strip->stereo || strip->canLinkStereo);
            row->mixer.setToggleState(strip->inMixer, juce::dontSendNotification);
            // While the MCU follows the mixer, show the effective state; the strip keeps its own.
            const bool onSurface = session_.effectiveOnSurface(*strip);
            row->surface.setToggleState(onSurface, juce::dontSendNotification);
            row->surface.setEnabled(!session_.mcuFollowsMixer());
            row->surface.setTooltip(session_.mcuFollowsMixer()
                                        ? "Follows the Mixer tick (\"MCU follows mixer\" is on)."
                                        : juce::String());
            if (onSurface) {
                const int bank = surfaceIndex / ezm::mcu::kNumStrips + 1;
                const int fader = surfaceIndex % ezm::mcu::kNumStrips + 1;
                row->position.setText("Bank " + juce::String(bank) + ", fader " + juce::String(fader),
                                      juce::dontSendNotification);
                ++surfaceIndex;
            }
            row->position.setColour(juce::Label::textColourId, kAccent);
            row->up.setButtonText(juce::String::charToString(0x25B2));
            row->down.setButtonText(juce::String::charToString(0x25BC));

            row->stereo.onClick = [this, strip, b = &row->stereo] { strip->stereo = b->getToggleState(); changed(true); };
            row->mixer.onClick = [this, strip, b = &row->mixer] { strip->inMixer = b->getToggleState(); changed(false); };
            row->surface.onClick = [this, strip, b = &row->surface] { strip->onSurface = b->getToggleState(); changed(false); };
            row->up.onClick = [this, strip] { session_.move(*strip, -1); changed(false); };
            row->down.onClick = [this, strip] { session_.move(*strip, +1); changed(false); };

            for (juce::Component* c : std::initializer_list<juce::Component*>{ &row->name, &row->activity, &row->mixer,
                                                                               &row->surface, &row->position, &row->up,
                                                                               &row->down })
                rows_.addAndMakeVisible(c);
            rows_.addChildComponent(row->stereo);
            row->stereo.setVisible(!strip->fxFader); // an FX fader has no channel to pair
            items_.push_back(std::move(row));
        }

        // Buses and outputs can go on surface faders too (after the channels).
        for (const auto& d : session_.destinations()) {
            auto row = std::make_unique<Row>();
            row->name.setText(d.key + (d.isBus ? "  (bus)" : "  (output)"), juce::dontSendNotification);
            row->name.setColour(juce::Label::textColourId, d.isBus ? kWarn : kAccent);
            const bool on = session_.onSurface(d.key);
            row->surface.setToggleState(on, juce::dontSendNotification);
            if (on) {
                row->position.setText("Bank " + juce::String(surfaceIndex / ezm::mcu::kNumStrips + 1) + ", fader "
                                          + juce::String(surfaceIndex % ezm::mcu::kNumStrips + 1),
                                      juce::dontSendNotification);
                ++surfaceIndex;
            }
            row->position.setColour(juce::Label::textColourId, kAccent);
            row->surface.onClick = [this, key = d.key, b = &row->surface] {
                session_.setOnSurface(key, b->getToggleState());
                changed(false);
            };
            for (juce::Component* c : std::initializer_list<juce::Component*>{ &row->name, &row->surface, &row->position })
                rows_.addAndMakeVisible(c);
            items_.push_back(std::move(row));
        }
        layoutRows();
        timerCallback();
    }

    void timerCallback() override
    {
        // By key: the session may have been rebuilt since these rows were made.
        std::map<juce::String, activity::Reason> reasons;
        for (const auto* strip : session_.present()) reasons[strip->key] = reasonOf_(*strip);
        for (auto& row : items_) {
            const auto it = reasons.find(row->key);
            const auto reason = it == reasons.end() ? activity::Reason::Active : it->second;
            row->activity.setText(reason == activity::Reason::Unrouted ? "unrouted"
                                  : reason == activity::Reason::Silent ? "silent"
                                                                       : juce::String(),
                                  juce::dontSendNotification);
        }
        juce::String tip = "Hide from the mixer every channel that is routed nowhere, or that had no input "
                           "above -60 dB during the last minute. Channels with MIC or plugins are only hidden "
                           "when routed nowhere. \"Show all\" brings them back.";
        tip << (session_.mcuFollowsMixer() ? "\nThe MCU follows (\"MCU follows mixer\" is on)."
                                           : "\nThe MCU layout is not changed (\"MCU follows mixer\" is off).");
        showAll_.setTooltip(juce::String("Show every channel in the mixer again. ")
                            + (session_.mcuFollowsMixer() ? "The MCU follows." : "The MCU layout is not changed."));
        if (watchedSeconds_() < activity::kMinObservedSeconds)
            tip << "\n\nEZM started less than " << juce::String(static_cast<int>(activity::kMinObservedSeconds))
                << " seconds ago: only routing is checked now.";
        hideInactive_.setTooltip(tip);
    }

    void setInactiveHidden()
    {
        int hidden = 0;
        for (auto* strip : session_.present())
            if (reasonOf_(*strip) != activity::Reason::Active) {
                if (strip->inMixer) ++hidden;
                strip->inMixer = false;
            }
        summary_.setText(hidden == 0   ? juce::String("No inactive channels to hide")
                         : hidden == 1 ? juce::String("1 channel hidden")
                                       : juce::String(hidden) + " channels hidden",
                         juce::dontSendNotification);
        changed(false);
    }

    void layoutRows()
    {
        constexpr int kRowHeight = 30;
        const int width = std::max(1, viewport_.getWidth() - viewport_.getScrollBarThickness());
        rows_.setSize(width, static_cast<int>(items_.size()) * kRowHeight);
        for (std::size_t i = 0; i < items_.size(); ++i) {
            auto r = juce::Rectangle<int>(0, static_cast<int>(i) * kRowHeight, width, kRowHeight).reduced(2);
            auto& row = *items_[i];
            row.down.setBounds(r.removeFromRight(28));
            row.up.setBounds(r.removeFromRight(28));
            row.position.setBounds(r.removeFromRight(120));
            row.surface.setBounds(r.removeFromRight(64));
            row.mixer.setBounds(r.removeFromRight(70));
            row.stereo.setBounds(r.removeFromRight(76));
            row.activity.setBounds(r.removeFromRight(60));
            row.name.setBounds(r);
        }
    }

    void changed(bool rebuildGraph)
    {
        // Rebuilding destroys the button whose handler is running: defer it.
        juce::MessageManager::callAsync([safe = juce::Component::SafePointer<LayoutEditor>(this), rebuildGraph] {
            if (safe == nullptr) return;
            safe->onChange_(rebuildGraph);
            safe->rebuild();
        });
    }

    Session& session_;
    std::function<void(bool)> onChange_;
    std::function<activity::Reason(const Session::Strip&)> reasonOf_;
    std::function<double()> watchedSeconds_;
    juce::Label hint_, summary_;
    juce::TextButton hideInactive_{ "Hide inactive" }, showAll_{ "Show all" };
    juce::ToggleButton followMixer_{ "MCU follows mixer" };
    juce::Viewport viewport_;
    juce::Component rows_;
    std::vector<std::unique_ptr<Row>> items_;
};

// A strip in the mixer: a channel or an FX fader.
class MixerStrip : public juce::Component
{
public:
    virtual void syncFromState() = 0;
};

class StripComponent final : public MixerStrip
{
public:
    StripComponent(MainComponent& owner, ezm::NodeId id) : owner_(owner), id_(id)
    {
        auto& graph = owner_.host().graph();
        name_.setText(graph.node(id)->name, juce::dontSendNotification);
        name_.setJustificationType(juce::Justification::centred);
        name_.setTooltip(juce::String(graph.node(id)->name) + "\nDouble-click to rename.");
        name_.setEditable(false, true, false);
        name_.onTextChange = [this] { owner_.renameStrip(id_, name_.getText()); };
        addAndMakeVisible(name_);

        fader_.setSliderStyle(juce::Slider::LinearVertical);
        fader_.setTextBoxStyle(juce::Slider::TextBoxBelow, false, 60, 18);
        fader_.setRange(0.0, 1.0);
        fader_.textFromValueFunction = [this](double pos) {
            const float db = ezm::fader::positionToDb(static_cast<float>(pos), owner_.faderMaxDb());
            return db <= ezm::fader::kMinDb ? juce::String("-inf") : juce::String(db, 1) + " dB";
        };
        fader_.valueFromTextFunction = [this](const juce::String& text) {
            return static_cast<double>(ezm::fader::dbToPosition(text.getFloatValue(), owner_.faderMaxDb()));
        };
        fader_.setDoubleClickReturnValue(true, ezm::fader::dbToPosition(0.0f, owner_.faderMaxDb()));
        fader_.updateText(); // the text box was filled before textFromValueFunction existed
        fader_.onValueChange = [this] {
            state().gainDb.store(ezm::fader::positionToDb(static_cast<float>(fader_.getValue()), owner_.faderMaxDb()));
        };
        addAndMakeVisible(fader_);

        pan_.setSliderStyle(juce::Slider::RotaryHorizontalVerticalDrag);
        pan_.setTextBoxStyle(juce::Slider::NoTextBox, false, 0, 0);
        pan_.setRange(-1.0, 1.0);
        pan_.setDoubleClickReturnValue(true, 0.0);
        pan_.onValueChange = [this] { state().pan.store(static_cast<float>(pan_.getValue())); };
        pan_.setTooltip("Pan (double-click: centre)");
        addAndMakeVisible(pan_);

        // Input trim: matches the levels of the inputs before plugins and fader.
        trim_.setSliderStyle(juce::Slider::RotaryHorizontalVerticalDrag);
        trim_.setTextBoxStyle(juce::Slider::NoTextBox, false, 0, 0);
        trim_.setRange(-ezm::kTrimRangeDb, ezm::kTrimRangeDb, 0.5);
        trim_.setDoubleClickReturnValue(true, 0.0);
        trim_.setPopupDisplayEnabled(true, true, nullptr);
        trim_.textFromValueFunction = [](double db) { return juce::String(db, 1) + " dB"; };
        trim_.setColour(juce::Slider::rotarySliderFillColourId, kWarn);
        trim_.onValueChange = [this] {
            state().trimDb.store(static_cast<float>(trim_.getValue()));
            trim_.setTooltip("Input trim: " + trim_.getTextFromValue(trim_.getValue()) + " (double-click: 0 dB)");
        };
        addAndMakeVisible(trim_);
        for (auto* label : { &trimLabel_, &panLabel_ }) {
            label->setJustificationType(juce::Justification::centred);
            label->setFont(juce::FontOptions(11.0f));
            label->setColour(juce::Label::textColourId, theme::textMuted);
            label->setInterceptsMouseClicks(false, false);
            addAndMakeVisible(*label);
        }
        addAndMakeVisible(inputMeter_);
        addAndMakeVisible(inputMeter_.readout());

        setupToggle(mute_, theme::mute, [this] { state().mute.store(mute_.getToggleState()); });
        setupToggle(solo_, theme::solo, [this] { state().solo.store(solo_.getToggleState()); });
        setupToggle(mic_, kWarn, [this] { owner_.setMicLoopGuard(id_, mic_.getToggleState()); });
        mic_.setTooltip("This input is a microphone that can hear the monitor speakers. Its fader and the "
                        "monitor fader lock each other: raising the monitors closes this mic, opening this "
                        "mic closes the monitors (loop prevention).");

        fx_.setTooltip("VST3 inserts");
        fx_.onClick = [this] { showInsertMenu(); };
        addAndMakeVisible(fx_);
        addAndMakeVisible(meter_);
        addAndMakeVisible(meter_.readout());

        // Both meters show the input as it arrives (pre: for setting the preamp's gain) or,
        // after a click, what the strip sends on (post). A click switches; the tag shows which.
        meterMode_.setJustificationType(juce::Justification::centredRight);
        meterMode_.setFont(juce::FontOptions(10.0f, juce::Font::bold));
        meterMode_.onClick = [this] { toggleMeterMode(); };
        addAndMakeVisible(meterMode_);
        for (auto* m : { &meter_, &inputMeter_ }) m->onClick = [this] { toggleMeterMode(); };
        showMeterMode();
        syncFromState();
    }

    ezm::NodeId id() const noexcept { return id_; }

    void syncFromState() override
    {
        auto& s = state();
        const auto sync = [](juce::Slider& slider, double v) {
            if (!slider.isMouseButtonDown() && std::abs(slider.getValue() - v) > 1e-4)
                slider.setValue(v, juce::dontSendNotification);
        };
        sync(fader_, ezm::fader::dbToPosition(s.gainDb.load(), owner_.faderMaxDb()));
        sync(pan_, s.pan.load());
        mute_.setToggleState(s.mute.load(), juce::dontSendNotification);
        solo_.setToggleState(s.solo.load(), juce::dontSendNotification);
        mic_.setToggleState(owner_.hasMicLoopGuard(id_), juce::dontSendNotification);
        fx_.setButtonText("FX " + juce::String(static_cast<int>(s.inserts.size())));
        // Both taps are read every tick, so a switch does not show peaks from before it.
        const float post[] = { s.meters[0].take(ezm::kMeterGui), s.meters[1].take(ezm::kMeterGui) };
        const float pre[] = { s.preMeters[0].take(ezm::kMeterGui), s.preMeters[1].take(ezm::kMeterGui) };
        if (s.meterPost.load() != meterPost_) showMeterMode(); // (a session was loaded)
        const float* shown = meterPost_ ? post : pre;
        meter_.update(shown[0], shown[1]);
        inputMeter_.update(meter_.numChannels() > 1 ? std::max(shown[0], shown[1]) : shown[0]);
        sync(trim_, s.trimDb.load());
    }

    void paint(juce::Graphics& g) override
    {
        const bool selected = owner_.surfaceLink().surface().selected() == id_;
        const auto r = getLocalBounds().reduced(2).toFloat();
        g.setColour(kPanel);
        g.fillRoundedRectangle(r, 4.0f);
        g.setColour(selected ? kAccent : theme::border);
        g.drawRoundedRectangle(r.reduced(selected ? 1.0f : 0.5f), 4.0f, selected ? 2.0f : 1.0f);
    }

    void resized() override
    {
        auto r = getLocalBounds().reduced(6);
        name_.setBounds(r.removeFromTop(20));
        fx_.setBounds(r.removeFromTop(24).reduced(2));
        mic_.setBounds(r.removeFromTop(24).reduced(2));
        auto knobs = r.removeFromTop(48);
        auto labels = knobs.removeFromBottom(12);
        trimLabel_.setBounds(labels.removeFromLeft(labels.getWidth() / 2));
        panLabel_.setBounds(labels);
        trim_.setBounds(knobs.removeFromLeft(knobs.getWidth() / 2));
        pan_.setBounds(knobs);
        auto input = r.removeFromTop(12); // the input meter with its peak readout on the right
        inputMeter_.readout().setBounds(input.removeFromRight(kReadoutWidth));
        inputMeter_.setBounds(input.reduced(4, 3));
        r.removeFromTop(6); // apart from the fader meter's readout below
        auto buttons = r.removeFromBottom(26);
        mute_.setBounds(buttons.removeFromLeft(buttons.getWidth() / 2).reduced(2));
        solo_.setBounds(buttons.reduced(2));
        auto readoutRow = r.removeFromTop(kReadoutRow).withTrimmedBottom(2);
        meter_.readout().setBounds(readoutRow.removeFromRight(kReadoutWidth));
        meterMode_.setBounds(readoutRow.removeFromRight(30));
        meter_.setBounds(r.removeFromRight(13).withTrimmedBottom(20));
        fader_.setBounds(r);
    }

private:
    // A label that switches the meters when clicked.
    struct ModeTag final : juce::Label
    {
        std::function<void()> onClick;
        void mouseDown(const juce::MouseEvent&) override { if (onClick) onClick(); }
    };

    ezm::NodeState& state() { return *owner_.host().graph().state(id_); }

    void toggleMeterMode()
    {
        state().meterPost.store(!meterPost_);
        showMeterMode();
    }

    // Pre: the input's own channels (L and R for a stereo input), before trim, inserts,
    // fader and mute. Post: L and R after pan, as the strip sends them on.
    void showMeterMode()
    {
        meterPost_ = state().meterPost.load();
        const auto* node = owner_.host().graph().node(id_);
        meter_.setNumChannels(meterPost_ || (node->numChannels > 1 && !node->monoSource) ? 2 : 1);
        meter_.reset();
        inputMeter_.reset();
        meterMode_.setText(meterPost_ ? "POST" : "PRE", juce::dontSendNotification);
        meterMode_.setColour(juce::Label::textColourId, meterPost_ ? kAccent : theme::textMuted);
        const juce::String tip = meterPost_
            ? "Post-fader: the level after trim, inserts, fader, pan and mute, as the strip sends it on. "
              "Click: show the input before all that (pre)."
            : "Pre-fader: the input as it arrives, before trim, inserts and fader (set the preamp's gain "
              "with this). Click: show the level after the fader (post).";
        for (auto* c : std::initializer_list<juce::SettableTooltipClient*>{ &meter_, &inputMeter_, &meterMode_ })
            c->setTooltip(tip + " Right click: peak hold.");
        for (auto* r : { &meter_.readout(), &inputMeter_.readout() })
            r->setTooltip(juce::String(meterPost_ ? "Post" : "Pre") + "-fader. Click: switch.");
    }

    void setupToggle(juce::TextButton& b, juce::Colour on, std::function<void()> onClick)
    {
        b.setClickingTogglesState(true);
        b.setColour(juce::TextButton::buttonOnColourId, on);
        b.setColour(juce::TextButton::textColourOnId, theme::onAccent);
        b.onClick = std::move(onClick);
        addAndMakeVisible(b);
    }

    void showInsertMenu()
    {
        juce::PopupMenu menu;
        auto& inserts = state().inserts;
        for (int i = 0; i < static_cast<int>(inserts.size()); ++i) {
            auto* p = dynamic_cast<PluginInsert*>(inserts[static_cast<std::size_t>(i)].get());
            const auto name = p ? p->plugin().getName() : juce::String("Insert");
            juce::PopupMenu sub;
            sub.addItem("Open editor", p != nullptr, false, [p] { p->showEditor(); });
            sub.addItem("Bypass", true, inserts[static_cast<std::size_t>(i)]->bypassed(), [this, i] {
                auto& ins = *state().inserts[static_cast<std::size_t>(i)];
                ins.setBypassed(!ins.bypassed());
            });
            if (auto plugin = std::dynamic_pointer_cast<PluginInsert>(inserts[static_cast<std::size_t>(i)]))
                sub.addSubMenu("Control with fader", owner_.fxFaderMenu(plugin), true, nullptr,
                               plugin->faderLink().fader.isNotEmpty());
            sub.addItem("Remove", [this, i] {
                auto& list = state().inserts;
                list.erase(list.begin() + i);
                owner_.host().commit(); // the plugin is released once the audio thread lets go
            });
            menu.addSubMenu(juce::String(i + 1) + ". " + name, sub);
        }
        menu.addSeparator();
        menu.addItem("Add VST3...", [this] { chooseAndAddPlugin(); });
        menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&fx_));
    }

    void chooseAndAddPlugin()
    {
        chooser_ = std::make_unique<juce::FileChooser>(
            "Choose a VST3 plugin", juce::File("C:\\Program Files\\Common Files\\VST3"), "*.vst3");
        const auto chooserFlags = juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles
                         | juce::FileBrowserComponent::canSelectDirectories;
        chooser_->launchAsync(chooserFlags, [this](const juce::FileChooser& fc) {
            const auto file = fc.getResult();
            if (file == juce::File()) return;
            auto& engine = owner_.host().engine();
            juce::String error;
            auto insert = owner_.plugins().load(file, engine.sampleRate(), engine.maxBlockSize(), error);
            if (insert == nullptr) {
                juce::AlertWindow::showMessageBoxAsync(juce::MessageBoxIconType::WarningIcon, "EZM", error);
                return;
            }
            state().inserts.push_back(insert);
            owner_.host().commit();
            insert->showEditor();
        });
    }

    MainComponent& owner_;
    ezm::NodeId id_;
    juce::Label name_;
    juce::Slider fader_, pan_, trim_;
    juce::Label trimLabel_{ {}, "TRIM" }, panLabel_{ {}, "PAN" };
    LevelMeter inputMeter_{ LevelMeter::Orientation::Horizontal };
    juce::TextButton mute_{ "M" }, solo_{ "S" }, mic_{ "MIC" }, fx_{ "FX" };
    LevelMeter meter_;
    ModeTag meterMode_;
    bool meterPost_ = false;
    std::unique_ptr<juce::FileChooser> chooser_;
};

// An FX fader in the mixer (FxFaders.h): name (double-click to rename), a menu with what it
// controls and Delete, the fader in dB and M (the linked parameters off). The tooltips
// list the inserts it moves.
class FxFaderStripComponent final : public MixerStrip
{
public:
    FxFaderStripComponent(MainComponent& owner, ezm::NodeId id) : owner_(owner), id_(id)
    {
        name_.setText(owner_.host().graph().node(id)->name, juce::dontSendNotification);
        name_.setJustificationType(juce::Justification::centred);
        name_.setEditable(false, true, false);
        name_.onTextChange = [this] { owner_.renameStrip(id_, name_.getText()); };
        addAndMakeVisible(name_);
        kind_.setText("FX FADER", juce::dontSendNotification);
        kind_.setJustificationType(juce::Justification::centred);
        kind_.setFont(juce::FontOptions(10.0f, juce::Font::bold));
        kind_.setColour(juce::Label::textColourId, kAccent);
        addAndMakeVisible(kind_);
        menu_.onClick = [this] { showMenu(); };
        addAndMakeVisible(menu_);

        fader_.setSliderStyle(juce::Slider::LinearVertical);
        fader_.setTextBoxStyle(juce::Slider::TextBoxBelow, false, 60, 18);
        fader_.setRange(0.0, 1.0);
        fader_.textFromValueFunction = [this](double pos) {
            const float db = ezm::fader::positionToDb(static_cast<float>(pos), owner_.faderMaxDb());
            return db <= ezm::fader::kMinDb ? juce::String("-inf") : juce::String(db, 1) + " dB";
        };
        fader_.valueFromTextFunction = [this](const juce::String& text) {
            return static_cast<double>(ezm::fader::dbToPosition(text.getFloatValue(), owner_.faderMaxDb()));
        };
        fader_.setDoubleClickReturnValue(true, ezm::fader::dbToPosition(0.0f, owner_.faderMaxDb()));
        fader_.updateText(); // the text box was filled before textFromValueFunction existed
        fader_.onValueChange = [this] {
            if (auto* st = owner_.host().graph().state(id_))
                st->gainDb.store(ezm::fader::positionToDb(static_cast<float>(fader_.getValue()), owner_.faderMaxDb()));
        };
        addAndMakeVisible(fader_);
        mute_.setClickingTogglesState(true);
        mute_.setColour(juce::TextButton::buttonOnColourId, theme::mute);
        mute_.setColour(juce::TextButton::textColourOnId, theme::onAccent);
        mute_.onClick = [this] {
            if (auto* st = owner_.host().graph().state(id_)) st->mute.store(mute_.getToggleState());
        };
        addAndMakeVisible(mute_);
        updateTooltips();
        syncFromState();
    }

    void syncFromState() override
    {
        auto* st = owner_.host().graph().state(id_);
        if (st == nullptr) return; // deleted; the mixer is redrawn next
        auto& s = *st;
        const double pos = ezm::fader::dbToPosition(s.gainDb.load(), owner_.faderMaxDb());
        if (!fader_.isMouseButtonDown() && std::abs(fader_.getValue() - pos) > 1e-4)
            fader_.setValue(pos, juce::dontSendNotification);
        mute_.setToggleState(s.mute.load(), juce::dontSendNotification);
        if (++ticks_ % 30 == 0) updateTooltips(); // links change from the channels' FX menus
    }

    void paint(juce::Graphics& g) override
    {
        const auto r = getLocalBounds().reduced(2).toFloat();
        g.setColour(kPanel);
        g.fillRoundedRectangle(r, 4.0f);
        g.setColour(kAccent.withAlpha(0.6f));
        g.drawRoundedRectangle(r.reduced(0.5f), 4.0f, 1.0f);
    }

    void resized() override
    {
        // Lined up with the channel strips: name, FX row, MIC row, then the fader.
        auto r = getLocalBounds().reduced(6);
        name_.setBounds(r.removeFromTop(20));
        menu_.setBounds(r.removeFromTop(24).reduced(2));
        kind_.setBounds(r.removeFromTop(24));
        r.removeFromTop(48 + 12 + 6 + kReadoutRow);
        mute_.setBounds(r.removeFromBottom(26).reduced(2));
        fader_.setBounds(r.withTrimmedRight(13));
    }

private:
    void updateTooltips()
    {
        const auto text = owner_.describeFxFader(id_);
        for (auto* c : std::initializer_list<juce::SettableTooltipClient*>{ &name_, &kind_, &fader_, &menu_ }) c->setTooltip(text);
        mute_.setTooltip("Off: every linked parameter to the bottom of its range (a reverb's wet to -inf).");
    }

    void showMenu()
    {
        juce::PopupMenu menu;
        menu.addSectionHeader(owner_.host().graph().node(id_)->name);
        for (const auto& line : juce::StringArray::fromLines(owner_.describeFxFader(id_)))
            if (line.startsWith("  ")) menu.addItem(line.trim(), false, false, nullptr);
        menu.addSeparator();
        menu.addItem("Delete FX fader", [safe = juce::Component::SafePointer<MainComponent>(&owner_), id = id_] {
            if (safe != nullptr) safe->deleteFxFader(id);
        });
        menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&menu_));
    }

    MainComponent& owner_;
    ezm::NodeId id_;
    juce::Label name_, kind_;
    juce::TextButton menu_{ "FX" }, mute_{ "M" };
    juce::Slider fader_;
    int ticks_ = 0;
};

// Rows: strips and buses. Columns: buses and outputs. A filled cell is a route; buses
// only feed outputs. The row names and the column header stay in place while the cells
// scroll. Right-click a bus name to remove it; "+ Bus" adds one.
class RoutingMatrix final : public juce::Component
{
public:
    RoutingMatrix(AudioHost& host, std::function<void()> onChanged)
        : host_(host), onChanged_(std::move(onChanged)), header_(*this), names_(*this), cells_(*this)
    {
        addBus_.onClick = [this] { promptForBus(); };
        addAndMakeVisible(addBus_);
        hint_.setText("Click a cell to route; click a column header to route all channels there. "
                      "Right-click a bus to remove it.",
                      juce::dontSendNotification);
        hint_.setColour(juce::Label::textColourId, theme::textMuted);
        addAndMakeVisible(hint_);
        addAndMakeVisible(header_);
        addAndMakeVisible(names_);
        viewport_.setViewedComponent(&cells_, false);
        viewport_.onScroll = [this] { header_.repaint(); names_.repaint(); };
        addAndMakeVisible(viewport_);
        reload();

        // Size to the content, up to most of the screen.
        const auto screen = juce::Desktop::getInstance().getDisplays().getPrimaryDisplay()->userArea;
        const int w = kNameWidth + cells_.getWidth() + 2 * kMargin + viewport_.getScrollBarThickness();
        const int h = kHeaderHeight + cells_.getHeight() + 2 * kMargin + kFooter + viewport_.getScrollBarThickness();
        setSize(juce::jlimit(420, screen.getWidth() * 9 / 10, w), juce::jlimit(240, screen.getHeight() * 85 / 100, h));
    }

    void paint(juce::Graphics& g) override { g.fillAll(kBackground); }

    void resized() override
    {
        auto r = getLocalBounds().reduced(kMargin);
        auto footer = r.removeFromBottom(kFooter);
        addBus_.setBounds(footer.removeFromLeft(100).reduced(0, 4));
        hint_.setBounds(footer.withTrimmedLeft(8));
        auto top = r.removeFromTop(kHeaderHeight);
        top.removeFromLeft(kNameWidth);
        header_.setBounds(top);
        names_.setBounds(r.removeFromLeft(kNameWidth));
        viewport_.setBounds(r);
    }

private:
    static constexpr int kMargin = 10;
    static constexpr int kNameWidth = 170;
    static constexpr int kHeaderHeight = 40;
    static constexpr int kCellW = 54;
    static constexpr int kCellH = 24;
    static constexpr int kFooter = 34;

    struct RowInfo { juce::String name; ezm::NodeId id; bool isBus; };

    class ScrollViewport final : public juce::Viewport
    {
    public:
        std::function<void()> onScroll;
        void visibleAreaChanged(const juce::Rectangle<int>&) override { if (onScroll) onScroll(); }
    };

    // Column labels: "Output 19-20" is shown as two lines, "Output" / "19-20".
    class Header final : public juce::Component
    {
    public:
        explicit Header(RoutingMatrix& m) : m_(m) {}
        void paint(juce::Graphics& g) override
        {
            const int x0 = -m_.viewport_.getViewPositionX();
            g.setFont(juce::FontOptions(12.0f));
            for (std::size_t c = 0; c < m_.columns_.size(); ++c) {
                const auto& col = m_.columns_[c];
                const juce::Rectangle<int> r(x0 + static_cast<int>(c) * kCellW, 0, kCellW, getHeight());
                if (c == static_cast<std::size_t>(m_.hoverCol_)) {
                    g.setColour(kPanel.brighter(0.15f));
                    g.fillRect(r);
                }
                g.setColour(col.isBus ? kWarn : kAccent);
                const int split = col.key.lastIndexOfChar(' ');
                if (split > 0 && !col.isBus) {
                    g.drawText(col.key.substring(0, split), r.withHeight(getHeight() / 2).translated(0, 2),
                               juce::Justification::centredBottom);
                    g.drawText(col.key.substring(split + 1), r.withTrimmedTop(getHeight() / 2).translated(0, 2),
                               juce::Justification::centredTop);
                } else {
                    g.drawFittedText(col.key, r.reduced(2), juce::Justification::centred, 2);
                }
            }
        }

        // Click a column header: route every channel to it, or (if all are) none.
        void mouseDown(const juce::MouseEvent& e) override
        {
            const auto c = static_cast<std::size_t>((e.x + m_.viewport_.getViewPositionX()) / kCellW);
            if (c >= m_.columns_.size()) return;
            const auto to = m_.columns_[c].id;
            const auto& graph = m_.host_.graph();
            bool all = true;
            for (const auto& row : m_.rows_)
                if (!row.isBus && graph.route(row.id, to) == nullptr) all = false;
            for (const auto& row : m_.rows_)
                if (!row.isBus) m_.host_.setRoute(row.id, to, !all);
            m_.onChanged_();
            m_.cells_.repaint();
        }

    private:
        RoutingMatrix& m_;
    };

    class Names final : public juce::Component
    {
    public:
        explicit Names(RoutingMatrix& m) : m_(m) {}
        void paint(juce::Graphics& g) override
        {
            const int y0 = -m_.viewport_.getViewPositionY();
            g.setFont(juce::FontOptions(13.0f));
            for (std::size_t r = 0; r < m_.rows_.size(); ++r) {
                const juce::Rectangle<int> b(0, y0 + static_cast<int>(r) * kCellH, getWidth() - 6, kCellH);
                if (r == static_cast<std::size_t>(m_.hoverRow_)) {
                    g.setColour(kPanel.brighter(0.15f));
                    g.fillRect(b);
                }
                g.setColour(m_.rows_[r].isBus ? kWarn : theme::text);
                g.drawText(m_.rows_[r].name, b.withTrimmedLeft(4), juce::Justification::centredLeft, true);
            }
        }
        void mouseDown(const juce::MouseEvent& e) override
        {
            const int r = (e.y + m_.viewport_.getViewPositionY()) / kCellH;
            if (r < 0 || r >= static_cast<int>(m_.rows_.size()) || !m_.rows_[static_cast<std::size_t>(r)].isBus) return;
            if (!e.mods.isPopupMenu()) return;
            juce::PopupMenu menu;
            menu.addItem("Remove bus \"" + m_.rows_[static_cast<std::size_t>(r)].name + "\"",
                         [&m = m_, name = m_.rows_[static_cast<std::size_t>(r)].name] {
                             m.changeStructure([&] { m.host_.session().removeBus(name); });
                         });
            menu.showMenuAsync({});
        }

    private:
        RoutingMatrix& m_;
    };

    class Cells final : public juce::Component
    {
    public:
        explicit Cells(RoutingMatrix& m) : m_(m) {}
        void paint(juce::Graphics& g) override
        {
            const auto& graph = m_.host_.graph();
            for (std::size_t r = 0; r < m_.rows_.size(); ++r)
                for (std::size_t c = 0; c < m_.columns_.size(); ++c) {
                    const juce::Rectangle<int> cell(static_cast<int>(c) * kCellW, static_cast<int>(r) * kCellH, kCellW, kCellH);
                    if (r == static_cast<std::size_t>(m_.hoverRow_) || c == static_cast<std::size_t>(m_.hoverCol_)) {
                        g.setColour(kPanel.brighter(0.08f));
                        g.fillRect(cell);
                    }
                    const auto box = cell.withSizeKeepingCentre(16, 16).toFloat();
                    if (!m_.allowed(r, c)) continue;
                    if (graph.route(m_.rows_[r].id, m_.columns_[c].id) != nullptr) {
                        g.setColour(m_.columns_[c].isBus ? kWarn : kAccent);
                        g.fillRoundedRectangle(box, 3.0f);
                    } else {
                        g.setColour(theme::textDim);
                        g.drawRoundedRectangle(box, 3.0f, 1.2f);
                    }
                }
        }
        void mouseMove(const juce::MouseEvent& e) override { m_.setHover(e.y / kCellH, e.x / kCellW); }
        void mouseExit(const juce::MouseEvent&) override { m_.setHover(-1, -1); }
        void mouseDown(const juce::MouseEvent& e) override
        {
            const auto r = static_cast<std::size_t>(e.y / kCellH);
            const auto c = static_cast<std::size_t>(e.x / kCellW);
            if (r >= m_.rows_.size() || c >= m_.columns_.size() || !m_.allowed(r, c)) return;
            const auto from = m_.rows_[r].id;
            const auto to = m_.columns_[c].id;
            const bool on = m_.host_.graph().route(from, to) == nullptr;
            if (m_.host_.setRoute(from, to, on)) {
                m_.onChanged_();
                repaint();
            } else {
                juce::AlertWindow::showMessageBoxAsync(juce::MessageBoxIconType::WarningIcon, "Routing",
                                                       "This route would create a feedback loop.");
            }
        }

    private:
        RoutingMatrix& m_;
    };

    bool allowed(std::size_t r, std::size_t c) const { return !(rows_[r].isBus && columns_[c].isBus); }

    void setHover(int row, int col)
    {
        if (row == hoverRow_ && col == hoverCol_) return;
        hoverRow_ = row;
        hoverCol_ = col;
        header_.repaint();
        names_.repaint();
        cells_.repaint();
    }

    void reload()
    {
        auto& session = host_.session();
        columns_ = session.destinations();
        rows_.clear();
        for (auto* s : session.present())
            if (!s->fxFader) rows_.push_back({ s->displayName, s->id, false });
        for (const auto& b : session.buses()) rows_.push_back({ b.name, b.id, true });
        cells_.setSize(static_cast<int>(columns_.size()) * kCellW, static_cast<int>(rows_.size()) * kCellH);
        header_.repaint();
        names_.repaint();
        cells_.repaint();
    }

    void promptForBus()
    {
        auto* dialog = new juce::AlertWindow("New bus", "Name of the bus, e.g. Phones or Stream:",
                                             juce::MessageBoxIconType::NoIcon);
        dialog->addTextEditor("name", "Phones");
        dialog->addButton("Add", 1, juce::KeyPress(juce::KeyPress::returnKey));
        dialog->addButton("Cancel", 0, juce::KeyPress(juce::KeyPress::escapeKey));
        dialog->enterModalState(true, juce::ModalCallbackFunction::create([this, dialog](int result) {
            const auto name = dialog->getTextEditorContents("name");
            if (result == 1) changeStructure([&] { host_.session().addBus(name); });
        }), true);
    }

    template <typename Fn>
    void changeStructure(Fn&& change)
    {
        host_.saveSession(); // keep the current routes before the session changes
        change();
        juce::MessageManager::callAsync([safe = juce::Component::SafePointer<RoutingMatrix>(this)] {
            if (safe == nullptr) return;
            safe->host_.rebuildSession();
            safe->onChanged_();
            safe->reload();
        });
    }

    AudioHost& host_;
    std::function<void()> onChanged_;
    std::vector<Session::Destination> columns_;
    std::vector<RowInfo> rows_;
    int hoverRow_ = -1, hoverCol_ = -1;

    juce::TextButton addBus_{ "+ Bus" };
    juce::Label hint_;
    Header header_;
    Names names_;
    Cells cells_;
    ScrollViewport viewport_;
};

// A bus or output: fader, stereo meter, mute, and the loop guard's DIM indicator.
class OutputStripComponent final : public juce::Component
{
public:
    OutputStripComponent(ezm::RoutingGraph& graph, ezm::NodeId id, float maxDb)
        : graph_(graph), id_(id), maxDb_(maxDb)
    {
        name_.setText(graph.node(id)->name, juce::dontSendNotification);
        name_.setJustificationType(juce::Justification::centred);
        name_.setFont(juce::FontOptions(15.0f, juce::Font::bold));
        addAndMakeVisible(name_);

        dim_.setText("DIM", juce::dontSendNotification);
        dim_.setJustificationType(juce::Justification::centred);
        dim_.setColour(juce::Label::backgroundColourId, kWarn);
        dim_.setColour(juce::Label::textColourId, theme::onAccent);
        dim_.setTooltip("Loop guard: dimmed while a microphone that hears these speakers is live");
        addChildComponent(dim_);

        fader_.setSliderStyle(juce::Slider::LinearVertical);
        fader_.setTextBoxStyle(juce::Slider::TextBoxBelow, false, 60, 18);
        fader_.setRange(0.0, 1.0);
        fader_.textFromValueFunction = [this](double pos) {
            const float db = ezm::fader::positionToDb(static_cast<float>(pos), maxDb_);
            return db <= ezm::fader::kMinDb ? juce::String("-inf") : juce::String(db, 1) + " dB";
        };
        fader_.valueFromTextFunction = [this](const juce::String& text) {
            return static_cast<double>(ezm::fader::dbToPosition(text.getFloatValue(), maxDb_));
        };
        fader_.setDoubleClickReturnValue(true, ezm::fader::dbToPosition(0.0f, maxDb_));
        fader_.updateText(); // the text box was filled before textFromValueFunction existed
        fader_.onValueChange = [this] {
            state().gainDb.store(ezm::fader::positionToDb(static_cast<float>(fader_.getValue()), maxDb_));
        };
        addAndMakeVisible(fader_);

        mute_.setClickingTogglesState(true);
        mute_.setColour(juce::TextButton::buttonOnColourId, theme::mute);
        mute_.setColour(juce::TextButton::textColourOnId, theme::onAccent);
        mute_.onClick = [this] { state().mute.store(mute_.getToggleState()); };
        addAndMakeVisible(mute_);
        meter_.setNumChannels(graph.node(id)->numChannels > 1 ? 2 : 1);
        meter_.setTooltip("Output level (click to clear the clip lights and the held peak; right click: peak hold)");
        addAndMakeVisible(meter_);
        addAndMakeVisible(meter_.readout());
        syncFromState();
    }

    void syncFromState()
    {
        auto& s = state();
        const double pos = ezm::fader::dbToPosition(s.gainDb.load(), maxDb_);
        if (!fader_.isMouseButtonDown() && std::abs(fader_.getValue() - pos) > 1e-4)
            fader_.setValue(pos, juce::dontSendNotification);
        mute_.setToggleState(s.mute.load(), juce::dontSendNotification);
        dim_.setVisible(s.loopDimActive.load());
        meter_.update(s.meters[0].take(ezm::kMeterGui), s.meters[1].take(ezm::kMeterGui));
    }

    void paint(juce::Graphics& g) override
    {
        const auto r = getLocalBounds().reduced(2).toFloat();
        g.setColour(theme::panelRaised);
        g.fillRoundedRectangle(r, 4.0f);
        g.setColour(theme::border);
        g.drawRoundedRectangle(r.reduced(0.5f), 4.0f, 1.0f);
    }

    void resized() override
    {
        auto r = getLocalBounds().reduced(6);
        name_.setBounds(r.removeFromTop(22));
        dim_.setBounds(r.removeFromTop(22).reduced(4, 2));
        r.removeFromTop(62); // line the fader up with the input strips
        mute_.setBounds(r.removeFromBottom(26).reduced(2));
        meter_.readout().setBounds(r.removeFromTop(kReadoutRow).removeFromRight(kReadoutWidth).withTrimmedBottom(2));
        meter_.setBounds(r.removeFromRight(meter_.numChannels() > 1 ? 17 : 10).withTrimmedBottom(20));
        fader_.setBounds(r);
    }

private:
    ezm::NodeState& state() { return *graph_.state(id_); }

    ezm::RoutingGraph& graph_;
    ezm::NodeId id_;
    float maxDb_;
    juce::Label name_, dim_;
    juce::Slider fader_;
    juce::TextButton mute_{ "M" };
    LevelMeter meter_;
};

MainComponent::MainComponent()
    : preview_([this] { return previewState(camera_); }), cameraSwitch_([this] { return cameraFacts(); })
{
    // EZM Camera's settings: the active profile's (the camera settings of an older version
    // become the "Default" profile the first time). What cannot be read is told once.
    const auto profileWarnings = profiles_.load();
    camera_.applyProfile(profiles_.active(), false);
    camera_.onProfileChanged = [this] { profiles_.changed(camera_.profile()); };
    if (!profileWarnings.isEmpty())
        juce::MessageManager::callAsync([text = profileWarnings.joinIntoString("\n\n")] {
            juce::AlertWindow::showMessageBoxAsync(juce::MessageBoxIconType::WarningIcon, "Camera profiles", text);
        });
    title_.setText("EZM", juce::dontSendNotification);
    title_.setFont(juce::FontOptions(22.0f, juce::Font::bold));
    title_.setColour(juce::Label::textColourId, kAccent);
    addAndMakeVisible(title_);
    addAndMakeVisible(status_);
    version_.setText("v" + BuildInfo::version() + "\n" + BuildInfo::build(), juce::dontSendNotification);
    version_.setFont(juce::FontOptions(11.0f));
    version_.setColour(juce::Label::textColourId, theme::textMuted);
    version_.setJustificationType(juce::Justification::centredLeft);
    version_.setTooltip(BuildInfo::full());
    addAndMakeVisible(version_);
    loopWarning_.setColour(juce::Label::textColourId, kWarn);
    addAndMakeVisible(loopWarning_);

    audioButton_.onClick = [this] { showAudioMenu(); };
    surfaceButton_.onClick = [this] { showSurfaceMenu(); };
    cameraButton_.onClick = [this] { showCameraMenu(); };
    cameraButton_.setTooltip("EZM Camera: a webcam for Discord, OBS and browsers that shows an image, browser video or a webcam");
    addAndMakeVisible(cameraButton_);
    fadersButton_.onClick = [this] { showLayoutEditor(); };
    routingButton_.onClick = [this] { showRoutingMatrix(); };
    sessionButton_.onClick = [this] { showSessionMenu(); };
    recordButton_.setColour(juce::TextButton::buttonOnColourId, theme::mute);
    recordButton_.setTooltip("Record all inputs (unprocessed) and all outputs to WAV, for debugging");
    recordButton_.onClick = [this] { toggleRecording(); };
    addAndMakeVisible(recordButton_);
    addAndMakeVisible(sessionButton_);
    addAndMakeVisible(audioButton_);
    addAndMakeVisible(fadersButton_);
    addAndMakeVisible(routingButton_);
    addAndMakeVisible(surfaceButton_);
    reloadButton_.setColour(juce::TextButton::buttonOnColourId, kAccent);
    reloadButton_.setColour(juce::TextButton::textColourOnId, theme::onAccent);
    reloadButton_.onReload = [this] { reload(); };
    addAndMakeVisible(reloadButton_);

    preview_.onClose = [this] { setPreviewShown(false); };
    addChildComponent(preview_);
    preview_.setVisible(host_.settings().getBoolValue(kPreviewKey, true));
    cameraSwitch_.onSource = [this](const camswitch::Button& button) { pressSource(button); };
    cameraSwitch_.onSourceMenu = [this](const camswitch::Button& button) { showSourceMenu(button); };
    cameraSwitch_.onHeightChanged = [this] { resized(); };
    camera_.onWebcamsChanged = [this] { cameraSwitch_.refresh(); }; // (plugged in or out: the buttons)
    cameraSwitch_.onProfile = [this](int index) { switchProfile(index); };
    cameraSwitch_.onProfileMenu = [this] {
        profilesMenu().showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&cameraSwitch_.profileMenuButton()));
    };
    cameraSwitch_.onOverlay = [this] { camera_.setOverlayOn(!camera_.overlayOn()); };
    cameraSwitch_.onTicker = [this] { camera_.setTicker(!camera_.ticker()); };
    addChildComponent(cameraSwitch_);
    cameraSwitch_.setVisible(preview_.isVisible());
    setWantsKeyboardFocus(true); // (the shortcuts also when no control has the focus)

    viewport_.setViewedComponent(&stripHolder_, false);
    viewport_.setScrollBarsShown(false, true);
    addAndMakeVisible(viewport_);

    faderMaxDb_ = static_cast<float>(host_.settings().getDoubleValue("faderMaxDb", 10.0));
    LevelMeter::setPeakHold(host_.settings().getDoubleValue("meterPeakHold", meter::kDefaultPeakHoldSeconds));
    LevelMeter::onPeakHoldChosen = [this](double seconds) {
        host_.settings().setValue("meterPeakHold", seconds);
        host_.settings().saveIfNeeded();
    };
    surfaceLink_.surface().setFaderMaxDb(faderMaxDb_);
    host_.onSessionRebuilt = [this] { rebuildStrips(); };
    surfaceLink_.surface().setMasterOutput(host_.monitorOutput());
    surfaceLink_.onActivity = [this] { camera_.noteActivity(); }; // present (EZM Camera's away image)
    surfaceLink_.connectAutomatically();
    rebuildStrips();

    setSize(1100, 620);
    startTimerHz(30);
}

MainComponent::~MainComponent()
{
    host_.onSessionRebuilt = nullptr;
    LevelMeter::onPeakHoldChosen = nullptr;
}

void MainComponent::setMicLoopGuard(ezm::NodeId strip, bool enabled)
{
    auto& graph = host_.graph();
    const auto input = inputFeeding(graph, strip);
    if (input == ezm::kInvalidNode || host_.monitorOutput() == ezm::kInvalidNode) return;
    if (enabled)
        graph.addCoupling(host_.monitorOutput(), input, ezm::LoopPolicy::Dim, -20.0f);
    else
        graph.removeCoupling(host_.monitorOutput(), input);
    host_.commit();

    // A mono mic is processed in stereo (Session::build): its strip changes shape, so the
    // graph is rebuilt - later, as the MIC button that called this is part of the strip.
    const auto* node = graph.node(strip);
    const auto* in = graph.node(input);
    if (node != nullptr && in != nullptr && in->numChannels == 1 && node->monoSource != enabled)
        rebuildSessionLater();
}

void MainComponent::renameStrip(ezm::NodeId strip, const juce::String& name)
{
    for (auto& s : host_.session().strips())
        if (s.id == strip) {
            const auto text = name.trim();
            s.customName = text == s.deviceName ? juce::String() : text;
        }
    rebuildSessionLater();
}

void MainComponent::rebuildSessionLater()
{
    juce::MessageManager::callAsync([safe = juce::Component::SafePointer<MainComponent>(this)] {
        if (safe != nullptr) safe->host_.rebuildSession();
    });
}

bool MainComponent::hasMicLoopGuard(ezm::NodeId strip) const
{
    const auto& graph = host_.graph();
    const auto input = inputFeeding(graph, strip);
    for (const auto& c : graph.couplings())
        if (c.input == input && c.output == host_.monitorOutput()) return true;
    return false;
}

void MainComponent::rebuildStrips()
{
    surfaceLink_.surface().setMasterOutput(host_.monitorOutput());
    applyLayout();
}

void MainComponent::applyLayout()
{
    auto& session = host_.session();
    surfaceLink_.surface().setLayout(session.surfaceOrder());
    surfaceLink_.surface().invalidate();

    // Right-hand section: every bus, Main, and the other outputs that something feeds.
    outputs_.clear();
    const auto& graph = host_.graph();
    for (const auto& d : session.destinations()) {
        const bool fed = std::any_of(graph.routes().begin(), graph.routes().end(),
                                     [&](const ezm::Route& r) { return r.to == d.id; });
        if (!d.isBus && d.id != host_.monitorOutput() && !fed) continue;
        outputs_.push_back(std::make_unique<OutputStripComponent>(host_.graph(), d.id, faderMaxDb_));
        addAndMakeVisible(*outputs_.back());
    }

    strips_.clear();
    for (auto id : session.mixerOrder()) {
        if (graph.node(id)->kind == ezm::NodeKind::Control)
            strips_.push_back(std::make_unique<FxFaderStripComponent>(*this, id));
        else
            strips_.push_back(std::make_unique<StripComponent>(*this, id));
        stripHolder_.addAndMakeVisible(*strips_.back());
    }
    resized();
}

juce::PopupMenu MainComponent::fxFaderMenu(std::shared_ptr<PluginInsert> insert)
{
    juce::PopupMenu menu;
    const auto current = insert->faderLink();
    auto* preset = fxfader::defaultParameter(insert->plugin());
    const auto params = fxfader::controllable(insert->plugin());
    // One fader as a menu entry: EZM Reverb links its Wet at once; for other plugins the
    // entry opens the list of their parameters.
    auto entry = [&](const juce::String& text, bool linked, std::function<void(const juce::String&)> choose) {
        if (preset != nullptr) {
            menu.addItem(text, true, linked, [choose, key = fxfader::parameterKey(*preset)] { choose(key); });
            return;
        }
        juce::PopupMenu sub;
        for (auto* p : params) {
            const auto key = fxfader::parameterKey(*p);
            sub.addItem(p->getName(48), true, linked && key == current.param, [choose, key] { choose(key); });
            if (sub.getNumItems() >= 300) break;
        }
        menu.addSubMenu(text, sub, !params.isEmpty(), nullptr, linked);
    };
    for (const auto* s : host_.session().present())
        if (s->fxFader)
            entry(s->displayName, current.fader == s->key, [this, insert, key = s->key](const juce::String& param) {
                fxfader::link(*insert, key, param);
                fxFadersChanged();
            });
    menu.addSeparator();
    entry("New FX fader", false, [this, insert](const juce::String& param) { newFxFader(insert, param); });
    menu.addItem("None", true, current.fader.isEmpty(), [this, insert] {
        fxfader::unlink(*insert);
        fxFadersChanged();
    });
    return menu;
}

void MainComponent::newFxFader(std::shared_ptr<PluginInsert> insert, const juce::String& paramKey)
{
    auto* param = fxfader::findParameter(insert->plugin(), paramKey);
    if (param == nullptr) return;
    // Named after what it does ("Reverb", then "Reverb 2"), starting at the parameter's value.
    const auto base = insert->plugin().getName() == "EZM Reverb" ? juce::String("Reverb") : param->getName(20);
    const auto key = host_.session().addFxFader(base, host_.graph(),
                                                fxfader::toFaderDb(*param, param->getValue(), faderMaxDb_));
    fxfader::link(*insert, key, paramKey);
    fxFadersChanged();
}

juce::String MainComponent::describeFxFader(ezm::NodeId fader)
{
    for (const auto* s : host_.session().present())
        if (s->id == fader) return fxfader::describe(host_.session(), host_.graph(), *s);
    return {};
}

void MainComponent::deleteFxFader(ezm::NodeId fader)
{
    for (const auto* s : host_.session().present())
        if (s->id == fader && s->fxFader) {
            host_.session().removeFxFader(s->key, host_.graph());
            fxFadersChanged();
            return;
        }
}

void MainComponent::fxFadersChanged()
{
    // The session's strips may have moved in memory: the Faders dialog re-reads them now.
    if (auto* editor = dynamic_cast<LayoutEditor*>(layoutEditor_.getComponent())) editor->refresh();
    host_.saveSession();
    // Later: the caller may be a menu of a strip that this replaces.
    juce::MessageManager::callAsync([safe = juce::Component::SafePointer<MainComponent>(this)] {
        if (safe != nullptr) safe->applyLayout();
    });
}

void MainComponent::showSessionMenu()
{
    const auto folder = juce::File::getSpecialLocation(juce::File::userDocumentsDirectory).getChildFile("EZM");
    folder.createDirectory();
    juce::PopupMenu menu;
    menu.addItem("Save session as...", [this, folder] {
        sessionChooser_ = std::make_unique<juce::FileChooser>("Save session", folder.getChildFile("Session.ezm"), "*.ezm");
        sessionChooser_->launchAsync(juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::warnAboutOverwriting,
                                     [this](const juce::FileChooser& fc) {
                                         auto file = fc.getResult();
                                         if (file == juce::File()) return;
                                         if (!host_.saveSessionAs(file.withFileExtension("ezm")))
                                             juce::AlertWindow::showMessageBoxAsync(juce::MessageBoxIconType::WarningIcon,
                                                                                    "EZM", "Could not save the session.");
                                     });
    });
    menu.addItem("Open session...", [this, folder] {
        sessionChooser_ = std::make_unique<juce::FileChooser>("Open session", folder, "*.ezm");
        sessionChooser_->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
                                     [this](const juce::FileChooser& fc) {
                                         const auto file = fc.getResult();
                                         if (file == juce::File()) return;
                                         if (const auto problem = host_.openSession(file); problem.isNotEmpty())
                                             juce::AlertWindow::showMessageBoxAsync(juce::MessageBoxIconType::WarningIcon,
                                                                                    "EZM", problem);
                                     });
    });
    menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&sessionButton_));
}

void MainComponent::showRoutingMatrix()
{
    juce::DialogWindow::LaunchOptions options;
    options.content.setOwned(new RoutingMatrix(host_, [this] { applyLayout(); }));
    options.dialogTitle = "Routing";
    options.dialogBackgroundColour = kBackground;
    options.useNativeTitleBar = true;
    options.resizable = true;
    options.launchAsync();
}

void MainComponent::showLayoutEditor()
{
    juce::DialogWindow::LaunchOptions options;
    auto* editor = new LayoutEditor(host_.session(), [this](bool rebuildGraph) {
        if (rebuildGraph)
            host_.rebuildSession(); // calls rebuildStrips() through onSessionRebuilt
        else
            applyLayout();
        host_.saveSession();
    }, [this](const Session::Strip& strip) { return inactivity(strip); },
       [this] { return activityClock() - activityStart_; });
    layoutEditor_ = editor;
    options.content.setOwned(editor);
    options.dialogTitle = "Faders";
    options.dialogBackgroundColour = kBackground;
    options.useNativeTitleBar = true;
    options.resizable = true;
    options.launchAsync();
}

void MainComponent::paint(juce::Graphics& g)
{
    g.fillAll(kBackground);
    g.setColour(theme::topBar);
    g.fillRect(getLocalBounds().removeFromTop(kTopBarHeight));
    g.setColour(theme::border);
    g.fillRect(0, kTopBarHeight - 1, getWidth(), 1);
}

void MainComponent::setPreviewShown(bool shown)
{
    host_.settings().setValue(kPreviewKey, shown);
    host_.settings().saveIfNeeded();
    preview_.setVisible(shown);
    cameraSwitch_.setVisible(shown);
    resized();
}

void MainComponent::resized()
{
    auto r = getLocalBounds();
    auto top = r.removeFromTop(kTopBarHeight).reduced(8, 6);
    title_.setBounds(top.removeFromLeft(70));
    version_.setBounds(top.removeFromLeft(150));
    reloadButton_.setBounds(top.removeFromRight(120).reduced(2));
    surfaceButton_.setBounds(top.removeFromRight(120).reduced(2));
    cameraButton_.setBounds(top.removeFromRight(90).reduced(2));
    sessionButton_.setBounds(top.removeFromRight(90).reduced(2));
    recordButton_.setBounds(top.removeFromRight(90).reduced(2));
    routingButton_.setBounds(top.removeFromRight(90).reduced(2));
    fadersButton_.setBounds(top.removeFromRight(90).reduced(2));
    audioButton_.setBounds(top.removeFromRight(90).reduced(2));
    status_.setBounds(top.removeFromLeft(top.getWidth() / 2));
    loopWarning_.setBounds(top);

    r.reduce(6, 6);
    // The camera preview: a column of its own at the right, so that it takes no height
    // from the faders (the channel strips scroll sideways). Smaller in narrow windows.
    // Left out (size 0) when it would leave less than two channel strips next to the outputs.
    constexpr int kStripWidth = 96;
    if (preview_.isVisible()) {
        const int width = getWidth() >= 900 ? CameraPreview::kPreferredWidth : 160;
        const int outputsWidth = static_cast<int>(outputs_.size()) * (kStripWidth + 10) + 8;
        if (r.getWidth() - (width + 8) - outputsWidth >= 2 * kStripWidth) {
            auto column = r.removeFromRight(width + 8).withTrimmedLeft(8);
            column.removeFromTop(2);
            preview_.setBounds(column.removeFromTop(CameraPreview::heightForWidth(width)));
            cameraSwitch_.setBounds(column.withTrimmedTop(4).withHeight(cameraSwitch_.heightFor(column.getWidth())));
        } else {
            preview_.setBounds({});
            cameraSwitch_.setBounds({});
        }
    }
    for (auto it = outputs_.rbegin(); it != outputs_.rend(); ++it)
        (*it)->setBounds(r.removeFromRight(kStripWidth + 10).withTrimmedBottom(viewport_.getScrollBarThickness()));
    r.removeFromRight(8);
    viewport_.setBounds(r);
    const int height = viewport_.getHeight() - viewport_.getScrollBarThickness();
    stripHolder_.setSize(std::max(1, static_cast<int>(strips_.size()) * kStripWidth), height);
    for (std::size_t i = 0; i < strips_.size(); ++i)
        strips_[i]->setBounds(static_cast<int>(i) * kStripWidth, 0, kStripWidth, height);
}

double MainComponent::activityClock()
{
    return juce::Time::getMillisecondCounterHiRes() / 1000.0;
}

void MainComponent::trackActivity()
{
    // Every present strip, also those hidden from the mixer; a reader of its own, so the
    // strips' meters are not disturbed.
    const auto now = activityClock();
    auto& graph = host_.graph();
    for (const auto* strip : host_.session().present())
        if (auto* st = strip->fxFader ? nullptr : graph.state(strip->id))
            activity_.observe(strip->key,
                              std::max(st->inputMeters[0].take(ezm::kMeterActivity),
                                       st->inputMeters[1].take(ezm::kMeterActivity)),
                              now);
}

activity::Reason MainComponent::inactivity(const Session::Strip& strip) const
{
    if (strip.fxFader) return activity::Reason::Active; // no audio of its own: never hidden as inactive
    const auto& graph = host_.graph();
    auto facts = activity_.facts(strip.key, activityClock());
    facts.routed = std::any_of(graph.routes().begin(), graph.routes().end(),
                               [&](const ezm::Route& r) { return r.from == strip.id; });
    const auto* st = graph.state(strip.id);
    facts.exemptFromSignal = hasMicLoopGuard(strip.id) || !strip.pluginRefs.empty() || (st && !st->inserts.empty());
    return activity::classify(facts);
}

void MainComponent::timerCallback()
{
    interlock_.poll(host_.graph(), host_.monitorOutput());
    fxfader::sync(host_.session(), host_.graph(), faderMaxDb_); // FX faders <-> plugin parameters
    trackActivity();
    for (auto& s : strips_) s->syncFromState();
    for (auto& o : outputs_) o->syncFromState();
    updateStatus();
    // A camera profile that could not be written: told once (each write tries again).
    if (const auto& error = profiles_.lastWriteError(); error.isNotEmpty() && error != profileWriteError_) {
        profileWriteError_ = error;
        juce::AlertWindow::showMessageBoxAsync(juce::MessageBoxIconType::WarningIcon, "Camera profiles", error);
    }
}

void MainComponent::updateStatus()
{
    const bool recording = host_.recorder().isRecording();
    recordButton_.setToggleState(recording, juce::dontSendNotification);
    if (recording) {
        const int secs = static_cast<int>(host_.recorder().seconds());
        recordButton_.setButtonText(juce::String::formatted("REC %d:%02d", secs / 60, secs % 60));
    } else {
        recordButton_.setButtonText("REC");
    }
    auto* device = host_.deviceManager().getCurrentAudioDevice();
    if (device == nullptr) {
        status_.setText("No audio device", juce::dontSendNotification);
        return;
    }
    const double sr = device->getCurrentSampleRate();
    const int buffer = device->getCurrentBufferSizeSamples();
    const int roundTrip = device->getInputLatencyInSamples() + device->getOutputLatencyInSamples()
                        + host_.engine().pluginLatencySamples();
    status_.setText(device->getTypeName() + " | " + device->getName() + " | " + juce::String(sr / 1000.0, 1)
                        + " kHz / " + juce::String(buffer) + " | " + juce::String(1000.0 * roundTrip / sr, 1)
                        + " ms round trip",
                    juce::dontSendNotification);

    juce::String warning;
    if (auto* main = host_.graph().state(host_.monitorOutput()); main && main->loopDimActive.load())
        warning = "Loop guard: monitors dimmed (mic live)";
    juce::String tip = BuildInfo::full() + "\n" + status_.getText();
    for (const auto& b : host_.bridges())
        tip << "\nBridge " << b->name() << ": " << juce::String((b->clock().ratio() - 1.0) * 1e6, 1) << " ppm, latency "
            << juce::String(1000.0 * b->clock().targetFrames() / host_.engine().sampleRate(), 1) << " ms, dropouts "
            << juce::String(static_cast<juce::int64>(b->clock().underruns())) << ", resyncs "
            << juce::String(static_cast<juce::int64>(b->clock().resyncs()));
    status_.setTooltip(tip);
    loopWarning_.setText(warning, juce::dontSendNotification);
    surfaceButton_.setButtonText(surfaceLink_.isConnected() ? "MCU: " + surfaceLink_.deviceName() : "MCU: none");
}

void MainComponent::showAudioSettings()
{
    auto selector = std::make_unique<juce::AudioDeviceSelectorComponent>(host_.deviceManager(), 0, 64, 0, 64,
                                                                          false, false, false, false);
    selector->setSize(520, 420);
    juce::DialogWindow::LaunchOptions options;
    options.content.setOwned(selector.release());
    options.dialogTitle = "Audio settings";
    options.dialogBackgroundColour = kBackground;
    options.useNativeTitleBar = true;
    options.resizable = false;
    options.launchAsync();
}

void MainComponent::setFaderMaxDb(float maxDb)
{
    faderMaxDb_ = maxDb;
    host_.settings().setValue("faderMaxDb", maxDb);
    host_.settings().saveIfNeeded();

    // Nothing may sit above the new top of the faders.
    for (const auto& node : host_.graph().nodes())
        if (node.kind != ezm::NodeKind::Input && node.state->gainDb.load() > maxDb) node.state->gainDb.store(maxDb);

    surfaceLink_.surface().setFaderMaxDb(maxDb);
    applyLayout(); // recreate the GUI faders on the new scale
}

void MainComponent::toggleRecording()
{
    auto& rec = host_.recorder();
    if (rec.isRecording()) {
        rec.stop();
        const auto folder = rec.folder();
        juce::AlertWindow::showMessageBoxAsync(juce::MessageBoxIconType::InfoIcon, "Recording saved",
                                               "Saved to:\n" + folder.getFullPathName());
        folder.revealToUser();
    } else if (const auto error = host_.startRecording(); error.isNotEmpty()) {
        juce::AlertWindow::showMessageBoxAsync(juce::MessageBoxIconType::WarningIcon, "Recording", error);
    }
}

void MainComponent::reload()
{
    // Save first: the updater restarts EZM from the saved session. Quitting then stops audio
    // and releases the plugins; the updater waits for this process to exit.
    host_.saveSession();
    host_.settings().saveIfNeeded();
    if (const auto error = Updater::launchReload(); error.isNotEmpty()) {
        juce::AlertWindow::showMessageBoxAsync(juce::MessageBoxIconType::WarningIcon, "Reload", error);
        return;
    }
    juce::JUCEApplication::getInstance()->systemRequestedQuit();
}

void MainComponent::showAudioMenu()
{
    juce::PopupMenu menu;
    menu.addItem("Audio device...", [this] { showAudioSettings(); });

    // Windows audio inputs next to the main device (virtual cables, other interfaces).
    juce::PopupMenu bridges;
    const auto& enabled = host_.bridgeDevices();
    for (const auto& name : host_.availableBridgeDevices())
        bridges.addItem(name, true, enabled.contains(name), [this, name, on = !enabled.contains(name)] {
            if (const auto error = host_.setBridgeDevice(name, on); error.isNotEmpty())
                juce::AlertWindow::showMessageBoxAsync(juce::MessageBoxIconType::WarningIcon, "Bridge inputs", error);
        });
    if (bridges.getNumItems() == 0) bridges.addItem("(no Windows audio inputs found)", false, false, [] {});
    menu.addSubMenu("Bridge inputs (Windows audio)", bridges);

    // Playback devices for Windows apps ("EZM Virtual 1..n"), each a stereo input in EZM.
    juce::PopupMenu virtualDevices;
    const int current = host_.virtualDeviceCount();
    if (current == 0)
        virtualDevices.addItem("(EZM Virtual Audio driver not installed)", false, false, [] {});
    else
        for (int n = 1; n <= EZM_MAX_ENDPOINTS; ++n)
            virtualDevices.addItem(juce::String(n) + (n == 1 ? " device" : " devices"), true, n == current,
                                   [this, n] { setVirtualDeviceCount(n); });
    menu.addSubMenu("EZM Virtual devices", virtualDevices);

    // Recording devices for Windows apps ("EZM Virtual Mic 1..n"), each an output pair in EZM.
    juce::PopupMenu virtualMics;
    const int mics = host_.virtualMicCount();
    if (current == 0)
        virtualMics.addItem("(EZM Virtual Audio driver not installed)", false, false, [] {});
    else if (mics < 0)
        virtualMics.addItem("(the installed driver has no mics: install the new driver)", false, false, [] {});
    else
        for (int n = 0; n <= EZM_MAX_MICS; ++n)
            virtualMics.addItem(n == 0 ? juce::String("None") : juce::String(n) + (n == 1 ? " mic" : " mics"), true, n == mics,
                                [this, n] { setVirtualMicCount(n); });
    menu.addSubMenu("EZM Virtual mics", virtualMics);
    menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&audioButton_));
}

camswitch::Facts MainComponent::cameraFacts()
{
    using VirtualCamera::Source;
    const auto& live = camera_.live();
    auto f = camswitch::factsFor(camera_.profile(), live, camera_.enabled());
    f.away = camera_.showingAway();
    f.manualAway = camera_.manualAway();
    f.hasAwayImage = f.hasAwayImage && camera_.awayAvailable(); // (read)
    f.browserConnected = camera_.browserConnected();
    f.browserVideo = camera_.browserSending();
    // The images: the one on air as read, the others whether their file is there.
    for (int i = 0; i < (camera_.hasSecondary() ? 2 : 1); ++i) {
        const auto& spec = camera_.slot(i);
        if (spec.kind != Source::Image || spec.image == juce::File()) continue;
        const bool readable = live.kind == Source::Image && live.image == spec.image ? camera_.hasImageFrame() : spec.image.existsAsFile();
        if (!readable) f.unreadable.push_back(spec.image);
    }
    // The webcams as last listed (listed again when Windows says one was plugged in or out,
    // and now and then while this shows), numbered; the one on air as its capture says.
    const auto& numbers = camera_.webcamNumbers();
    for (const auto& device : camera_.listedWebcams()) f.webcams.push_back({ device, numbers.numberOf(device) });
    if (live.kind == Source::Webcam) {
        f.liveWebcamNumber = numbers.numberOf(live.webcam);
        if (f.cameraOn) {
            using State = WebcamCapture::State;
            const auto status = camera_.webcamCapture().status();
            f.liveWebcamMissing = status.state == State::Disconnected;
            if (status.state == State::Busy || status.state == State::Blocked || status.state == State::Failed)
                f.liveWebcamProblem = status.message.isNotEmpty() ? status.message : camera_.webcamStatus();
        }
    }
    f.opening = camera_.opening();
    f.openingSource = camera_.openingSource();
    f.switchError = camera_.switchError();
    f.switchErrorDevice = camera_.switchErrorDevice();
    if (const auto now = juce::Time::getMillisecondCounter();
        camera_.enabled() && (webcamsListedAt_ == 0 || now - webcamsListedAt_ >= 30000)) {
        webcamsListedAt_ = now == 0 ? 1 : now;
        camera_.listWebcamsInBackground(); // (in the background: never waits)
    }
    for (const auto& p : profiles_.profiles()) f.profiles.add(p.name);
    f.activeProfile = profiles_.activeIndex();
    return f;
}

void MainComponent::cameraControlsChanged()
{
    cameraSwitch_.refresh();
    preview_.refresh();
}

void MainComponent::pressSource(const camswitch::Button& button)
{
    switch (camswitch::clickAction(button, cameraFacts())) {
    case camswitch::Action::None: break;
    case camswitch::Action::Show: camera_.putOnAir(button.kind == camswitch::Kind::Away ? camera_.live() : button.source); break;
    case camswitch::Action::AwayOn: camera_.setManualAway(true); break;
    case camswitch::Action::AwayOff: camera_.takeOffAway(); break;
    case camswitch::Action::ChooseAway: showAwaySettings(); break;
    }
    cameraControlsChanged();
}

bool MainComponent::pressSourceKey(int digit)
{
    const auto row = camswitch::sources(cameraFacts());
    const int index = camswitch::buttonForKey(row, digit);
    if (index < 0) return false;
    pressSource(row[static_cast<std::size_t>(index)]);
    return true;
}

void MainComponent::showSourceMenu(const camswitch::Button& button)
{
    using VirtualCamera::Source;
    if (button.kind == camswitch::Kind::Away) {
        showAwaySettings();
        return;
    }
    juce::PopupMenu menu;
    const auto source = button.source;
    if (button.kind == camswitch::Kind::Webcam) {
        menu.addSectionHeader(source.webcam.name.isNotEmpty() ? source.webcam.name : juce::String("Webcam"));
        if (camera_.live().kind == Source::Webcam && webcam::sameDevice(camera_.live().webcam, source.webcam)) {
            juce::PopupMenu formats;
            const auto& wanted = camera_.webcamFormat();
            formats.addItem("Auto (1280x720 at 30 fps, or the nearest)", true, wanted.isEmpty(), [this] { camera_.setWebcamFormat({}); });
            for (const auto& format : webcam::menuFormats(camera_.webcamCapture().status().formats)) {
                const auto name = webcam::describe(format);
                formats.addItem(name, true, name == wanted, [this, name] { camera_.setWebcamFormat(name); });
            }
            menu.addSubMenu("Format", formats);
        } else {
            menu.addItem("Format: when it is on air", false, false, [] {});
        }
    } else if (button.kind == camswitch::Kind::Image) {
        // The profile's source that is this image.
        const int slot = camera_.slot(0).kind == Source::Image && camera_.slot(0).image == source.image ? 0 : 1;
        menu.addSectionHeader(source.image.getFileName());
        menu.addItem("Another image...", [this, slot] { chooseSlotImage(slot); });
    } else {
        menu.addSectionHeader("Browser video");
        menu.addItem("Pairing code: " + camera_.pairingCode(), false, false, [] {});
        menu.addItem("How to install the browser extension...", [this] { showBrowserExtensionHelp(); });
    }
    menu.addSeparator();
    // The profile's first source: what it starts with (the profile is changed, not what is on air).
    const bool starts = camprofile::sameSource(camera_.slot(0), source);
    menu.addItem("The profile starts with this", !starts, starts, [this, source] { setSlot(0, source); });
    menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(cameraSwitch_.isShowing() ? cameraSwitch_.buttonFor(button) : &cameraButton_));
}

void MainComponent::switchProfile(int index)
{
    const auto& all = profiles_.profiles();
    if (index < 0 || index >= static_cast<int>(all.size()) || index == profiles_.activeIndex()) return;
    profiles_.setActive(all[static_cast<std::size_t>(index)].id);
    camera_.applyProfile(profiles_.active());
    cameraControlsChanged();
}

bool MainComponent::keyPressed(const juce::KeyPress& key)
{
    const auto mods = key.getModifiers();
    if (!mods.isCommandDown() || mods.isAltDown()) return false;
    int digit = key.getKeyCode() >= '0' && key.getKeyCode() <= '9' ? key.getKeyCode() - '0' : -1;
    // Ctrl+Shift+2 and +6 are control characters on Windows (Ctrl+@, Ctrl+^), which may come
    // without their key: the digit key that is down.
    for (int d = 1; d <= 9 && digit < 0 && mods.isShiftDown(); ++d)
        if (juce::KeyPress::isKeyCurrentlyDown('0' + d)) digit = d;
    const auto shortcut = camswitch::shortcut(digit, mods.isShiftDown());
    if (shortcut.profile >= 0) {
        switchProfile(shortcut.profile);
        return true;
    }
    return shortcut.button >= 0 && pressSourceKey(shortcut.button);
}

camprofile::SourceSpec MainComponent::slotSpec(int slot) const
{
    // A secondary that is not there starts afresh.
    return slot == 1 && !camera_.hasSecondary() ? camprofile::SourceSpec() : camera_.slot(slot);
}

void MainComponent::setSlot(int slot, const camprofile::SourceSpec& spec)
{
    if (const auto error = camera_.setSlot(slot, spec); error.isNotEmpty())
        juce::AlertWindow::showMessageBoxAsync(juce::MessageBoxIconType::WarningIcon, "EZM Camera", error);
    cameraControlsChanged();
}

juce::PopupMenu MainComponent::slotMenu(int slot)
{
    using VirtualCamera::Source;
    const bool present = slot == 0 || camera_.hasSecondary();
    const auto& spec = camera_.slot(slot);
    juce::PopupMenu menu;
    menu.addItem(spec.kind == Source::Image && present && spec.image != juce::File() ? "Image: " + spec.image.getFileName() + "..."
                                                                                     : juce::String("Image..."),
                 true, present && spec.kind == Source::Image, [this, slot] { chooseSlotImage(slot); });
    menu.addItem("Browser video", true, present && spec.kind == Source::Browser, [this, slot] {
        auto s = slotSpec(slot);
        s.kind = Source::Browser;
        setSlot(slot, s);
    });
    menu.addSubMenu("Webcam", webcamMenu(slot), true, nullptr, present && spec.kind == Source::Webcam);
    if (present && spec.kind == Source::Browser)
        menu.addItem(spec.image != juce::File() ? "Image while no video: " + spec.image.getFileName() + "..."
                                                : juce::String("Image while no video..."),
                     [this, slot] { chooseSlotImage(slot, false); });
    if (slot == 1) {
        menu.addSeparator();
        menu.addItem("None", true, !present, [this] {
            camera_.clearSecondary();
            cameraControlsChanged();
        });
    }
    return menu;
}

juce::PopupMenu MainComponent::webcamMenu(int slot)
{
    using VirtualCamera::Source;
    // The devices as Windows lists them (EZM Camera itself left out); the chosen one
    // ticked, also when it moved to another USB port.
    const bool present = slot == 0 || camera_.hasSecondary();
    const auto devices = camera_.webcamDevices();
    const auto& chosen = camera_.slot(slot).webcam;
    const bool isWebcam = present && camera_.slot(slot).kind == Source::Webcam;
    const int current = isWebcam ? webcam::find(devices, chosen.link, chosen.name) : -1;
    juce::PopupMenu webcams;
    for (int i = 0; i < static_cast<int>(devices.size()); ++i) {
        const auto& device = devices[static_cast<std::size_t>(i)];
        // Two of the same model: numbered.
        const auto same = std::count_if(devices.begin(), devices.begin() + i,
                                        [&](const webcam::Device& d) { return d.name == device.name; });
        const auto label = device.name + (same > 0 ? " (" + juce::String(static_cast<int>(same) + 1) + ")" : juce::String());
        webcams.addItem(label, true, i == current, [this, slot, device] {
            auto s = slotSpec(slot);
            if (s.kind != Source::Webcam || s.webcam.link != device.link) s.webcamFormat.clear(); // another device: Auto
            s.kind = Source::Webcam;
            s.webcam = device;
            setSlot(slot, s);
        });
    }
    // No list yet: it is on its way (the menu is built once; opened again it has it).
    if (devices.empty()) webcams.addItem(camera_.webcamsListed() ? "(no webcam found)" : "(listing the webcams...)", false, false, [] {});
    if (isWebcam && current < 0 && chosen.name.isNotEmpty()) webcams.addItem(chosen.name + " (not connected)", false, true, [] {});
    return webcams;
}

void MainComponent::chooseSlotImage(int slot, bool makeImage)
{
    cameraChooser_ = std::make_unique<juce::FileChooser>("Image for EZM Camera", camera_.slot(slot).image, "*.png;*.jpg;*.jpeg;*.bmp;*.gif");
    cameraChooser_->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
                                [this, slot, makeImage](const juce::FileChooser& chooser) {
                                    const auto file = chooser.getResult();
                                    if (file == juce::File()) return;
                                    auto s = slotSpec(slot);
                                    if (makeImage) s.kind = VirtualCamera::Source::Image;
                                    s.image = file;
                                    setSlot(slot, s);
                                });
}

juce::PopupMenu MainComponent::profilesMenu()
{
    juce::PopupMenu menu;
    const auto& all = profiles_.profiles();
    for (int i = 0; i < static_cast<int>(all.size()); ++i) {
        auto name = all[static_cast<std::size_t>(i)].name;
        juce::PopupMenu::Item item(name);
        item.setTicked(i == profiles_.activeIndex()).setAction([this, i] { switchProfile(i); });
        if (i < 9) item.shortcutKeyDescription = "Ctrl+Shift+" + juce::String(i + 1);
        menu.addItem(item);
    }
    menu.addSeparator();
    menu.addItem("New profile...", [this] { newProfile(); });
    menu.addItem("Rename...", [this] { renameProfile(); });
    menu.addItem("Duplicate", [this] {
        if (const auto error = profiles_.duplicate(profiles_.active().id); error.isNotEmpty())
            juce::AlertWindow::showMessageBoxAsync(juce::MessageBoxIconType::WarningIcon, "Camera profiles", error);
        cameraControlsChanged(); // (the same settings: nothing to apply)
    });
    menu.addItem("Delete...", all.size() > 1, false, [this] { deleteProfile(); });
    menu.addSeparator();
    menu.addItem("Profile settings...", [this] { showProfileSettings(); });
    menu.addItem("Show profiles folder", [this] { profiles_.folder().revealToUser(); });
    return menu;
}

// Asks for a name; ok(name) runs on OK.
void MainComponent::askProfileName(const juce::String& title, const juce::String& message, const juce::String& initial,
                                   std::function<void(const juce::String&)> ok)
{
    auto* window = new juce::AlertWindow(title, message, juce::MessageBoxIconType::NoIcon, this);
    window->addTextEditor("name", initial);
    window->addButton("OK", 1, juce::KeyPress(juce::KeyPress::returnKey));
    window->addButton("Cancel", 0, juce::KeyPress(juce::KeyPress::escapeKey));
    window->enterModalState(true, juce::ModalCallbackFunction::create([window, ok = std::move(ok)](int result) {
                                if (result == 1) ok(window->getTextEditorContents("name").trim());
                            }),
                            true);
}

void MainComponent::newProfile()
{
    askProfileName("New camera profile", "A copy of \"" + profiles_.active().name + "\" with this name:",
                   profiles_.uniqueName("Profile"), [this](const juce::String& name) {
                       auto from = camera_.profile();
                       if (const auto error = profiles_.create(name, from); error.isNotEmpty())
                           juce::AlertWindow::showMessageBoxAsync(juce::MessageBoxIconType::WarningIcon, "Camera profiles", error);
                       cameraControlsChanged();
                   });
}

void MainComponent::renameProfile()
{
    askProfileName("Rename camera profile", {}, profiles_.active().name, [this, id = profiles_.active().id](const juce::String& name) {
        if (const auto error = profiles_.rename(id, name); error.isNotEmpty())
            juce::AlertWindow::showMessageBoxAsync(juce::MessageBoxIconType::WarningIcon, "Camera profiles", error);
        cameraControlsChanged();
    });
}

void MainComponent::deleteProfile()
{
    const auto& p = profiles_.active();
    juce::AlertWindow::showOkCancelBox(
        juce::MessageBoxIconType::QuestionIcon, "Delete camera profile",
        "Delete the profile \"" + p.name + "\"? Its file goes to the Recycle Bin.", "Delete", "Cancel", this,
        juce::ModalCallbackFunction::create([this, id = p.id](int result) {
            if (result != 1) return;
            if (const auto error = profiles_.remove(id); error.isNotEmpty()) {
                juce::AlertWindow::showMessageBoxAsync(juce::MessageBoxIconType::WarningIcon, "Camera profiles", error);
                return;
            }
            camera_.applyProfile(profiles_.active());
            cameraControlsChanged();
        }));
}

void MainComponent::showProfileSettings()
{
    juce::DialogWindow::LaunchOptions options;
    auto* content = new ProfileSettings(camera_, profiles_);
    content->onRename = [this](const juce::String& name) {
        const auto error = profiles_.rename(profiles_.active().id, name);
        cameraControlsChanged();
        return error;
    };
    content->onSlotsChanged = [this] { cameraControlsChanged(); };
    options.content.setOwned(content);
    options.dialogTitle = "Camera profile";
    options.dialogBackgroundColour = kBackground;
    options.useNativeTitleBar = true;
    options.resizable = true;
    options.launchAsync();
}

void MainComponent::showCameraMenu()
{
    using VirtualCamera::Fit;
    using VirtualCamera::Installation;
    using VirtualCamera::Source;
    auto report = [](const juce::String& error) {
        if (error.isNotEmpty())
            juce::AlertWindow::showMessageBoxAsync(juce::MessageBoxIconType::WarningIcon, "EZM Camera", error);
    };
    const auto installation = VirtualCamera::installation();
    const bool ready = !camera_.busy() && installation != Installation::Unsupported;
    juce::PopupMenu menu;
    menu.addSectionHeader("EZM Camera: " + camera_.describe());
    menu.addItem("Enable EZM Camera", ready, camera_.enabled(),
                 [this, report, on = !camera_.enabled()] { camera_.setEnabled(on, report); });
    menu.addItem("Show preview", true, preview_.isVisible(), [this] { setPreviewShown(!preview_.isVisible()); });
    menu.addSeparator();
    menu.addSubMenu("Profile: " + profiles_.active().name, profilesMenu());
    menu.addItem("Profile settings...", [this] { showProfileSettings(); });
    menu.addSeparator();
    const auto profile = camera_.profile();
    // The profile's sources: the one it starts with and a second one (its image gets a button
    // of its own under the preview).
    menu.addSubMenu("Starts with: " + camprofile::shortName(profile, 0), slotMenu(0), true, nullptr, camera_.shownSlot() == 0);
    menu.addSubMenu("Second source: " + camprofile::shortName(profile, 1), slotMenu(1), true, nullptr, camera_.shownSlot() == 1);
    {
        // The fade between the sources and between profiles (the buttons under the preview,
        // Ctrl+1/2, Ctrl+Shift+1..9).
        juce::PopupMenu transitions;
        for (const int ms : transition::kChoicesMs)
            transitions.addItem(ms == 0 ? juce::String("Cut") : juce::String(ms / 1000.0) + " s", true, camera_.transitionMs() == ms,
                                [this, ms] { camera_.setTransitionMs(ms); });
        menu.addSubMenu("Transition", transitions);
    }
    if (camera_.source() == Source::Webcam) {
        menu.addItem("Webcam: " + (camera_.enabled() ? camera_.webcamStatus() : juce::String("enable EZM Camera first")), false, false,
                     [] {});
        // Auto, and the formats of the device as last opened.
        juce::PopupMenu formats;
        const auto& wanted = camera_.webcamFormat();
        formats.addItem("Auto (1280x720 at 30 fps, or the nearest)", true, wanted.isEmpty(), [this] { camera_.setWebcamFormat({}); });
        bool listed = wanted.isEmpty();
        for (const auto& format : webcam::menuFormats(camera_.webcamCapture().status().formats)) {
            const auto name = webcam::describe(format);
            listed = listed || name == wanted;
            formats.addItem(name, true, name == wanted, [this, name] { camera_.setWebcamFormat(name); });
        }
        if (!listed) formats.addItem(wanted, true, true, [] {});
        menu.addSubMenu("Webcam format", formats);
    }
    if (profile.primary.kind == Source::Browser || (profile.hasSecondary && profile.secondary.kind == Source::Browser)) {
        menu.addItem("Browser: " + (camera_.enabled() ? camera_.browserStatus() : juce::String("enable EZM Camera first")), false,
                     false, [] {});
        menu.addItem("Pairing code: " + camera_.pairingCode(), false, false, [] {});
        menu.addItem("New pairing code", [this] { camera_.newPairingCode(); });
    }
    menu.addItem("How to install the browser extension...", [this] { showBrowserExtensionHelp(); });
    menu.addSeparator();
    menu.addItem("Fill (crop the edges)", true, camera_.fit() == Fit::Fill, [this] { camera_.setFit(Fit::Fill); });
    menu.addItem("Fit (black bars)", true, camera_.fit() == Fit::Fit, [this] { camera_.setFit(Fit::Fit); });
    menu.addItem("Mirror (flip left-right)", true, camera_.mirror(), [this] { camera_.setMirror(!camera_.mirror()); });
    menu.addSeparator();
    menu.addItem("Overlay", true, camera_.overlayOn(), [this] { camera_.setOverlayOn(!camera_.overlayOn()); });
    menu.addItem("Overlay only over the webcam", true, camera_.overlayWebcamOnly(),
                 [this] { camera_.setOverlayWebcamOnly(!camera_.overlayWebcamOnly()); });
    menu.addItem("Overlay settings...", [this] { showOverlaySettings(); });
    menu.addSeparator();
    menu.addItem("Ticker", true, camera_.ticker(), [this] { camera_.setTicker(!camera_.ticker()); });
    menu.addItem("Ticker settings...", [this] { showTickerSettings(); });
    menu.addSeparator();
    menu.addItem("Away image", true, camera_.awayOn(), [this] { camera_.setAwayOn(!camera_.awayOn()); });
    {
        juce::PopupMenu::Item now("Away now");
        now.isEnabled = camera_.awayAvailable();
        now.isTicked = camera_.manualAway();
        now.shortcutKeyDescription = "Ctrl+0";
        now.action = [this] { pressSourceKey(0); };
        menu.addItem(now);
    }
    menu.addItem("Away settings...", [this] { showAwaySettings(); });
    if (installation == Installation::Outdated || installation == Installation::Installed) {
        menu.addSeparator();
        if (installation == Installation::Outdated)
            menu.addItem("Update EZM Camera (administrator)...", ready, false, [this, report] { camera_.reinstall(report); });
        menu.addItem("Uninstall EZM Camera (administrator)...", ready, false, [this, report] { camera_.uninstall(report); });
    }
    menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&cameraButton_),
                       [weak = juce::Component::SafePointer<MainComponent>(this)](int) {
                           if (weak != nullptr) weak->cameraControlsChanged();
                       });
}

void MainComponent::showTickerSettings()
{
    juce::DialogWindow::LaunchOptions options;
    options.content.setOwned(new TickerSettings(camera_));
    options.dialogTitle = "Ticker settings";
    options.dialogBackgroundColour = kBackground;
    options.useNativeTitleBar = true;
    options.resizable = false;
    options.launchAsync();
}

void MainComponent::showAwaySettings()
{
    juce::DialogWindow::LaunchOptions options;
    options.content.setOwned(new AwaySettings(camera_));
    options.dialogTitle = "Away image";
    options.dialogBackgroundColour = kBackground;
    options.useNativeTitleBar = true;
    options.resizable = false;
    options.launchAsync();
}

void MainComponent::showOverlaySettings()
{
    juce::DialogWindow::LaunchOptions options;
    options.content.setOwned(new OverlaySettings(camera_));
    options.dialogTitle = "Overlay";
    options.dialogBackgroundColour = kBackground;
    options.useNativeTitleBar = true;
    options.resizable = false;
    options.launchAsync();
}

void MainComponent::showBrowserExtensionHelp()
{
    const auto folder = juce::File::getSpecialLocation(juce::File::currentExecutableFile).getSiblingFile("browser-extension");
    const juce::String text =
        "EZM Camera can show a video that plays in Chrome or Edge (YouTube, for example).\n\n"
        "Once: install EZM's browser extension\n"
        "1. Open chrome://extensions (Edge: edge://extensions).\n"
        "2. Turn on Developer mode.\n"
        "3. Click \"Load unpacked\" and choose this folder:\n   "
        + folder.getFullPathName()
        + "\n4. Click the EZM Camera extension's button (pin it from the puzzle-piece menu), "
          "enter the pairing code from EZM's Camera menu ("
        + camera_.pairingCode()
        + ") and click Save.\n\n"
          "Each time\n"
          "- In EZM: Camera > Enable EZM Camera, and Source: Browser video.\n"
          "- In the browser: start the video, then right-click it and choose \"Send video to EZM Camera\" "
          "(on YouTube right-click twice for the browser's own menu), or click the extension's button and "
          "pick the video. \"Stop sending\" is in the same places.\n\n"
          "While the video is paused or nothing arrives, EZM Camera shows the image. Protected "
          "(DRM) video such as Netflix cannot be sent.\n\n"
          "While it sends, the extension captures the tab (the browser shows its \"being captured\" icon "
          "on the tab; the extension's button says \"Tab kept awake\"). A captured tab keeps running at "
          "full speed in the background, minimized or covered, and is not put to sleep or discarded by "
          "Energy Saver, Memory Saver, Edge's sleeping tabs or efficiency mode. Its sound is not "
          "captured and plays as usual. After updating EZM, click the reload button of EZM Camera in "
          "chrome://extensions (edge://extensions). Energy Saver still limits the whole browser to "
          "30 frames per second; that is EZM Camera's rate anyway.\n\n"
          "Sound: let the browser play to one of the EZM Virtual devices (Windows sound settings, "
          "or the site's own output choice) and route that channel in EZM as usual.";
    juce::AlertWindow::showOkCancelBox(juce::MessageBoxIconType::InfoIcon, "EZM Camera: browser video", text, "Show folder", "Close",
                                       this, juce::ModalCallbackFunction::create([folder](int result) {
                                           if (result == 1 && folder.isDirectory()) folder.revealToUser();
                                       }));
}

void MainComponent::setVirtualDeviceCount(int count)
{
    // Choosing the current count again is useful too: it renames the devices "EZM Virtual n".
    status_.setText("Setting up EZM Virtual devices...", juce::dontSendNotification);
    host_.setVirtualDeviceCount(count, [](const juce::String& error) {
        if (error.isNotEmpty())
            juce::AlertWindow::showMessageBoxAsync(juce::MessageBoxIconType::WarningIcon, "EZM Virtual devices", error);
    });
}

void MainComponent::setVirtualMicCount(int count)
{
    // As for the devices: the current count again renames the mics "EZM Virtual Mic n".
    status_.setText("Setting up EZM Virtual mics...", juce::dontSendNotification);
    host_.setVirtualMicCount(count, [](const juce::String& error) {
        if (error.isNotEmpty())
            juce::AlertWindow::showMessageBoxAsync(juce::MessageBoxIconType::WarningIcon, "EZM Virtual mics", error);
    });
}

void MainComponent::showSurfaceMenu()
{
    juce::PopupMenu menu;
    const auto ins = juce::MidiInput::getAvailableDevices();
    const auto outs = juce::MidiOutput::getAvailableDevices();
    for (const auto& in : ins)
        for (const auto& out : outs)
            if (in.name == out.name || ins.size() == 1 || outs.size() == 1)
                menu.addItem(in.name + " -> " + out.name, [this, in, out] { surfaceLink_.connect(in, out); });
    menu.addSeparator();
    menu.addItem("Detect automatically", [this] { surfaceLink_.connectAutomatically(); });
    menu.addSeparator();
    juce::PopupMenu master;
    for (const auto& d : host_.session().destinations()) {
        if (d.isBus) continue;
        master.addItem(d.key, true, d.id == host_.monitorOutput(), [this, key = d.key] {
            host_.session().setMonitorKey(key);
            host_.rebuildSession(); // the loop guard follows the monitors
        });
    }
    menu.addSubMenu("Master fader / monitor speakers", master);
    menu.addItem("Faders max 0 dB (instead of +10 dB)", true, faderMaxDb_ <= 0.0f,
                 [this] { setFaderMaxDb(faderMaxDb_ <= 0.0f ? 10.0f : 0.0f); });
    menu.addItem("Disconnect", surfaceLink_.isConnected(), false, [this] { surfaceLink_.disconnect(); });
    menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&surfaceButton_));
}
