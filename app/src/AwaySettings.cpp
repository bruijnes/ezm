// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#include "AwaySettings.h"

#include "VirtualCamera.h"

#include <EzmTheme.h>

#include <algorithm>
#include <iterator>

namespace theme = ezm::theme;

namespace {

constexpr int kOtherId = 10000; // the timeout box's "Other" (the presets' ids are their minutes)

void setUpLabel(juce::Label& label, const juce::String& text, bool muted = true)
{
    label.setText(text, juce::dontSendNotification);
    label.setColour(juce::Label::textColourId, muted ? theme::textMuted : theme::text);
    label.setFont(juce::FontOptions(13.0f));
}

bool isPreset(int minutes)
{
    return std::find(std::begin(away::kPresetMinutes), std::end(away::kPresetMinutes), minutes) != std::end(away::kPresetMinutes);
}

} // namespace

AwaySettings::AwaySettings(CameraOutput& camera, bool embedded) : camera_(camera)
{
    setUpLabel(imageLabel_, "Away image");
    setUpLabel(file_, {}, false);
    setUpLabel(timeoutLabel_, "After");
    setUpLabel(minutesUnit_, "minutes without input");
    setUpLabel(testLabel_, "Test");
    setUpLabel(statusLabel_, "Status");
    setUpLabel(status_, {}, false);
    setUpLabel(hint_, "Keyboard, mouse and the MCU count as input. Fit, Mirror and the ticker apply to the away image too.");
    hint_.setFont(juce::FontOptions(12.0f));
    file_.setMinimumHorizontalScale(0.7f);
    for (auto* l : { &imageLabel_, &file_, &timeoutLabel_, &minutesUnit_, &testLabel_, &statusLabel_, &status_, &hint_ })
        addAndMakeVisible(*l);

    on_.setToggleState(camera_.awayOn(), juce::dontSendNotification);
    on_.onClick = [this] {
        camera_.setAwayOn(on_.getToggleState());
        timerCallback();
    };
    addAndMakeVisible(on_);

    for (const int m : away::kPresetMinutes) timeout_.addItem(juce::String(m) + (m == 1 ? " minute" : " minutes"), m);
    timeout_.addItem("Other...", kOtherId);
    const int minutes = camera_.awayMinutes();
    timeout_.setSelectedId(isPreset(minutes) ? minutes : kOtherId, juce::dontSendNotification);
    timeout_.onChange = [this] {
        const int id = timeout_.getSelectedId();
        minutes_.setVisible(id == kOtherId);
        minutesUnit_.setVisible(id == kOtherId);
        if (id == kOtherId) {
            minutes_.setText(juce::String(camera_.awayMinutes()), false);
            minutes_.grabKeyboardFocus();
        } else if (id > 0) {
            camera_.setAwayMinutes(id);
        }
        timerCallback();
    };
    addAndMakeVisible(timeout_);
    minutes_.setInputRestrictions(4, "0123456789");
    minutes_.setJustification(juce::Justification::centredRight);
    minutes_.setText(juce::String(minutes), false);
    minutes_.onReturnKey = [this] { applyMinutes(); };
    minutes_.onFocusLost = [this] { applyMinutes(); };
    addChildComponent(minutes_);
    addChildComponent(minutesUnit_);
    minutes_.setVisible(!isPreset(minutes));
    minutesUnit_.setVisible(!isPreset(minutes));

    test_.setToggleState(camera_.awayTest(), juce::dontSendNotification);
    test_.onClick = [this] {
        camera_.setAwayTest(test_.getToggleState());
        timerCallback();
    };
    addAndMakeVisible(test_);

    choose_.onClick = [this] { chooseImage(); };
    clear_.onClick = [this] {
        camera_.setAwayImage({});
        showFile();
    };
    close_.onClick = [this] {
        if (auto* dialog = findParentComponentOfClass<juce::DialogWindow>()) dialog->exitModalState(0);
    };
    for (auto* b : { &choose_, &clear_, &close_ }) addAndMakeVisible(*b);

    showFile();
    close_.setVisible(!embedded);
    setSize(520, 276);
    timerCallback();
    startTimer(500);
}

AwaySettings::~AwaySettings()
{
    stopTimer();
    camera_.setAwayTest(false); // the test is for while the dialog is open
}

void AwaySettings::chooseImage()
{
    chooser_ = std::make_unique<juce::FileChooser>("Away image for EZM Camera", camera_.awayImage(), "*.png;*.jpg;*.jpeg;*.bmp;*.gif");
    chooser_->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
                          [weak = juce::Component::SafePointer<AwaySettings>(this)](const juce::FileChooser& chooser) {
                              const auto file = chooser.getResult();
                              if (weak == nullptr || file == juce::File()) return;
                              if (const auto error = weak->camera_.setAwayImage(file); error.isNotEmpty())
                                  juce::AlertWindow::showMessageBoxAsync(juce::MessageBoxIconType::WarningIcon, "EZM Camera", error);
                              weak->showFile();
                              weak->timerCallback();
                          });
}

void AwaySettings::showFile()
{
    const auto& file = camera_.awayImage();
    file_.setText(file == juce::File() ? juce::String("(none)") : file.getFileName(), juce::dontSendNotification);
    file_.setColour(juce::Label::textColourId, file == juce::File() ? theme::textMuted : theme::text);
    file_.setTooltip(file.getFullPathName());
    clear_.setEnabled(file != juce::File());
}

void AwaySettings::applyMinutes()
{
    if (timeout_.getSelectedId() != kOtherId) return;
    const int typed = minutes_.getText().getIntValue();
    if (typed > 0) camera_.setAwayMinutes(typed);
    minutes_.setText(juce::String(camera_.awayMinutes()), false); // as clamped
    timerCallback();
}

void AwaySettings::timerCallback()
{
    juce::String text;
    juce::Colour colour = theme::text;
    if (camera_.manualAway() && camera_.showingAway()) {
        text = "On air by hand (the Away button)";
        colour = theme::warn;
    } else if (camera_.source() == VirtualCamera::Source::Browser) {
        text = "Not used with browser video";
        colour = theme::textMuted;
    } else if (!camera_.awayOn() && !camera_.awayTest()) {
        text = "Off";
        colour = theme::textMuted;
    } else if (camera_.awayImage() == juce::File()) {
        text = "No away image chosen";
        colour = theme::warn;
    } else if (camera_.awayTest()) {
        text = "Showing the away image (test)";
        colour = theme::warn;
    } else if (camera_.away()) {
        const auto since = camera_.awaySince();
        text = since.toMilliseconds() != 0 ? "Away since " + since.formatted("%H:%M") : juce::String("Away");
        colour = theme::warn;
    } else {
        text = "Present";
        colour = theme::accent;
    }
    if (!camera_.enabled() && camera_.source() == VirtualCamera::Source::Image) text << " (EZM Camera is off)";
    status_.setText(text, juce::dontSendNotification);
    status_.setColour(juce::Label::textColourId, colour);
    if (on_.getToggleState() != camera_.awayOn()) on_.setToggleState(camera_.awayOn(), juce::dontSendNotification); // (the menu)
}

void AwaySettings::paint(juce::Graphics& g) { g.fillAll(theme::background); }

void AwaySettings::resized()
{
    auto area = getLocalBounds().reduced(16, 14);
    const int labelWidth = 96, rowHeight = 26, gap = 8;
    auto row = [&] {
        auto r = area.removeFromTop(rowHeight);
        area.removeFromTop(gap);
        return r;
    };
    auto r = row();
    r.removeFromLeft(labelWidth);
    on_.setBounds(r);
    r = row();
    imageLabel_.setBounds(r.removeFromLeft(labelWidth));
    clear_.setBounds(r.removeFromRight(70));
    r.removeFromRight(6);
    choose_.setBounds(r.removeFromRight(90));
    r.removeFromRight(8);
    file_.setBounds(r);
    r = row();
    timeoutLabel_.setBounds(r.removeFromLeft(labelWidth));
    timeout_.setBounds(r.removeFromLeft(130));
    r.removeFromLeft(8);
    minutes_.setBounds(r.removeFromLeft(56));
    r.removeFromLeft(6);
    minutesUnit_.setBounds(r);
    r = row();
    testLabel_.setBounds(r.removeFromLeft(labelWidth));
    test_.setBounds(r);
    r = area.removeFromTop(20);
    statusLabel_.setBounds(r.removeFromLeft(labelWidth));
    status_.setBounds(r);
    area.removeFromTop(6);
    hint_.setBounds(area.removeFromTop(32));
    auto buttons = getLocalBounds().reduced(16, 12).removeFromBottom(28);
    close_.setBounds(buttons.removeFromRight(90));
}
