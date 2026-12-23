// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#include "TickerSettings.h"

#include "VirtualCamera.h"

#include <EzmTheme.h>

namespace theme = ezm::theme;

namespace {

void setUpLabel(juce::Label& label, const juce::String& text, bool muted = true)
{
    label.setText(text, juce::dontSendNotification);
    label.setColour(juce::Label::textColourId, muted ? theme::textMuted : theme::text);
    label.setFont(juce::FontOptions(13.0f));
}

juce::String ago(juce::Time when)
{
    if (when.toMilliseconds() == 0) return "never";
    const auto seconds = (juce::Time::getCurrentTime() - when).inSeconds();
    const auto clock = when.formatted("%H:%M:%S");
    if (seconds < 60) return clock + " (" + juce::String(juce::jmax(0, static_cast<int>(seconds))) + " s ago)";
    if (seconds < 3600) return clock + " (" + juce::String(static_cast<int>(seconds / 60)) + " min ago)";
    return when.formatted("%Y-%m-%d %H:%M:%S");
}

} // namespace

TickerSettings::TickerSettings(CameraOutput& camera, bool embedded) : camera_(camera)
{
    setUpLabel(portalLabel_, "Portal");
    setUpLabel(tokenLabel_, "Access token");
    setUpLabel(standardLabel_, "Standard message");
    setUpLabel(hoursLabel_, "Show messages");
    setUpLabel(speedLabel_, "Scroll speed");
    setUpLabel(statusLabel_, "Status");
    setUpLabel(status_, {}, false);
    setUpLabel(updated_, {});
    setUpLabel(hint_, {});
    hint_.setFont(juce::FontOptions(12.0f));
    for (auto* l : { &portalLabel_, &tokenLabel_, &standardLabel_, &hoursLabel_, &speedLabel_, &statusLabel_, &status_, &updated_, &hint_ }) addAndMakeVisible(*l);

    portal_.setText(camera_.tickerPortal(), false);
    portal_.setTextToShowWhenEmpty("For example: " + juce::String(ticker::kDefaultPortal), theme::textDim);
    portal_.onReturnKey = [this] { save(); };
    addAndMakeVisible(portal_);

    // The saved token is never shown: typing here replaces it.
    token_.setPasswordCharacter(static_cast<juce::juce_wchar>(0x2022));
    token_.onReturnKey = [this] { save(); };
    addAndMakeVisible(token_);
    updateTokenHint();

    // Shown first in every round, also when the portal has no messages.
    standard_.setText(camera_.tickerStandard(), false);
    standard_.setTextToShowWhenEmpty("For example: type your message at example.com", theme::textDim);
    standard_.onReturnKey = [this] { save(); };
    standard_.onFocusLost = [this] { camera_.setTickerStandard(standard_.getText()); };
    addAndMakeVisible(standard_);

    // How long a message from the portal stays in the ticker after it was posted.
    for (const int hours : ticker::kMaxAgeChoices) {
        const int id = hours == 0 ? 1000 : hours;
        hours_.addItem(hours == 0 ? juce::String("Until removed in the portal")
                                  : "For " + juce::String(hours) + (hours == 1 ? " hour" : " hours"),
                       id);
        if (hours == camera_.tickerHours()) hours_.setSelectedId(id, juce::dontSendNotification);
    }
    if (hours_.getSelectedId() == 0) hours_.setSelectedId(ticker::kDefaultMaxAgeHours, juce::dontSendNotification);
    hours_.onChange = [this] {
        const int id = hours_.getSelectedId();
        camera_.setTickerHours(id == 1000 ? 0 : id);
    };
    addAndMakeVisible(hours_);

    speed_.addItem("Slow", 1);
    speed_.addItem("Normal", 2);
    speed_.addItem("Fast", 3);
    speed_.setSelectedId(camera_.tickerSpeed() == ticker::Speed::Slow   ? 1
                         : camera_.tickerSpeed() == ticker::Speed::Fast ? 3
                                                                         : 2,
                         juce::dontSendNotification);
    speed_.onChange = [this] {
        const int id = speed_.getSelectedId();
        camera_.setTickerSpeed(id == 1 ? ticker::Speed::Slow : id == 3 ? ticker::Speed::Fast : ticker::Speed::Normal);
    };
    addAndMakeVisible(speed_);

    save_.onClick = [this] { save(); };
    forget_.onClick = [this] {
        camera_.forgetTickerToken();
        token_.clear();
        updateTokenHint();
        timerCallback();
    };
    close_.onClick = [this] {
        if (auto* dialog = findParentComponentOfClass<juce::DialogWindow>()) dialog->exitModalState(0);
    };
    for (auto* b : { &save_, &forget_, &close_ }) addAndMakeVisible(*b);

    close_.setVisible(!embedded);
    setSize(480, 304);
    timerCallback();
    startTimer(500);
}

TickerSettings::~TickerSettings() { stopTimer(); }

void TickerSettings::updateTokenHint()
{
    token_.setTextToShowWhenEmpty(camera_.hasTickerToken() ? "Saved (type to replace)" : "Paste the token from the portal",
                                  theme::textDim);
    forget_.setEnabled(camera_.hasTickerToken());
    token_.repaint();
}

void TickerSettings::save()
{
    camera_.setTickerPortal(portal_.getText(), token_.getText());
    camera_.setTickerStandard(standard_.getText());
    portal_.setText(camera_.tickerPortal(), false);
    token_.clear();
    updateTokenHint();
    timerCallback();
}

void TickerSettings::timerCallback()
{
    const auto state = camera_.tickerState();
    auto text = ticker::describe(state.status);
    if (state.detail.isNotEmpty()) text << " (" << state.detail << ")";
    if (state.status == ticker::Status::Connected) {
        const int shown = camera_.tickerMessages();
        text << ": " << shown << (shown == 1 ? " message" : " messages") << " shown";
    }
    status_.setText(text, juce::dontSendNotification);
    const bool good = state.status == ticker::Status::Connected;
    const bool bad = state.status == ticker::Status::BadToken || state.status == ticker::Status::Unreachable
                     || state.status == ticker::Status::BadAnswer || state.status == ticker::Status::NoToken
                     || state.status == ticker::Status::NoPortal;
    status_.setColour(juce::Label::textColourId, good ? theme::accent : bad ? theme::warn : theme::text);
    updated_.setText("Last update: " + ago(state.lastUpdate), juce::dontSendNotification);
    if (camera_.tickerPortal().isEmpty()) {
        hint_.setText("No portal set yet: enter its address and press Save.", juce::dontSendNotification);
        return;
    }
    if (camera_.tickerPortal().startsWithIgnoreCase("http://")) {
        hint_.setText("Note: http:// sends the access token unencrypted; use https://.", juce::dontSendNotification);
        return;
    }
    hint_.setText(camera_.ticker() ? (camera_.enabled() ? juce::String("The ticker is on; the portal is asked every 10 seconds.")
                                                        : juce::String("The ticker is on; enable EZM Camera to send it."))
                                   : juce::String("The ticker is off: Camera menu > Ticker turns it on."),
                  juce::dontSendNotification);
}

void TickerSettings::paint(juce::Graphics& g) { g.fillAll(theme::background); }

void TickerSettings::resized()
{
    auto area = getLocalBounds().reduced(16, 14);
    const int labelWidth = 124, rowHeight = 26, gap = 8;
    auto row = [&] {
        auto r = area.removeFromTop(rowHeight);
        area.removeFromTop(gap);
        return r;
    };
    auto r = row();
    portalLabel_.setBounds(r.removeFromLeft(labelWidth));
    portal_.setBounds(r);
    r = row();
    tokenLabel_.setBounds(r.removeFromLeft(labelWidth));
    forget_.setBounds(r.removeFromRight(110));
    r.removeFromRight(6);
    token_.setBounds(r);
    r = row();
    standardLabel_.setBounds(r.removeFromLeft(labelWidth));
    standard_.setBounds(r);
    r = row();
    hoursLabel_.setBounds(r.removeFromLeft(labelWidth));
    hours_.setBounds(r.removeFromLeft(220));
    r = row();
    speedLabel_.setBounds(r.removeFromLeft(labelWidth));
    speed_.setBounds(r.removeFromLeft(140));
    r = area.removeFromTop(20);
    statusLabel_.setBounds(r.removeFromLeft(labelWidth));
    status_.setBounds(r);
    r = area.removeFromTop(20);
    r.removeFromLeft(labelWidth);
    updated_.setBounds(r);
    area.removeFromTop(4);
    hint_.setBounds(area.removeFromTop(20));
    auto buttons = getLocalBounds().reduced(16, 12).removeFromBottom(28);
    close_.setBounds(buttons.removeFromRight(90));
    buttons.removeFromRight(8);
    save_.setBounds(buttons.removeFromRight(90));
}
