// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#pragma once

#include "Updater.h"

#include <juce_gui_basics/juce_gui_basics.h>

// Top-bar button that restarts EZM, installing a staged build (update\ next to EZM.exe)
// if there is one. Lights up while such a build is waiting. `onReload` runs after the
// person confirmed; it saves, starts the updater and quits.
class ReloadButton final : public juce::TextButton, private juce::Timer
{
public:
    // The highlight uses buttonOnColourId / textColourOnId: set them to the accent colour.
    ReloadButton() : juce::TextButton("Reload")
    {
        Button::onClick = [this] { confirm(); };
        refresh();
        startTimer(3000); // a directory listing of a few entries: cheap
    }

    std::function<void()> onReload;

private:
    void timerCallback() override { refresh(); }

    void refresh()
    {
        const bool pending = Updater::hasPendingUpdate(Updater::installDirectory());
        if (initialised_ && pending == pending_) return;
        initialised_ = true;
        pending_ = pending;
        setToggleState(pending, juce::dontSendNotification);
        setButtonText(pending ? "Reload (update)" : "Reload");
        const auto staging = Updater::stagingDirectory(Updater::installDirectory()).getFullPathName();
        setTooltip(pending ? "A new build is waiting in " + staging
                                 + ".\nReload installs it and restarts EZM. The mix, routing and plugins with their "
                                   "settings are saved and come back as they are. Audio stops for a few seconds."
                           : "Restart EZM. The mix, routing and plugins with their settings are saved and come back "
                             "as they are. Audio stops for a few seconds.\nNew builds copied to "
                                 + staging + " are installed on reload.");
    }

    void confirm()
    {
        refresh();
        const auto question = pending_ ? juce::String("Install the new build and restart EZM?")
                                   : juce::String("Restart EZM?");
        juce::AlertWindow::showOkCancelBox(
            juce::MessageBoxIconType::QuestionIcon, "Reload",
            question + "\n\nAudio stops for a few seconds. The session is saved and restored.", "Reload", "Cancel", this,
            juce::ModalCallbackFunction::create([safe = juce::Component::SafePointer<ReloadButton>(this)](int result) {
                if (result != 0 && safe != nullptr && safe->onReload) safe->onReload();
            }));
    }

    bool pending_ = false;
    bool initialised_ = false;
};
