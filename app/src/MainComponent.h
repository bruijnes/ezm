// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#pragma once

#include "AudioHost.h"
#include "CameraPreview.h"
#include "CameraSwitch.h"
#include "ChannelActivity.h"
#include "PluginInsert.h"
#include "ReloadButton.h"
#include "SurfaceLink.h"
#include "VirtualCamera.h"

#include <ezm/FaderInterlock.h>

#include <juce_gui_basics/juce_gui_basics.h>

class MixerStrip;
class OutputStripComponent;

class MainComponent final : public juce::Component, private juce::Timer
{
public:
    MainComponent();
    ~MainComponent() override;

    void paint(juce::Graphics&) override;
    void resized() override;
    bool keyPressed(const juce::KeyPress&) override; // Ctrl+1..9, 0: EZM Camera's source buttons, Away; Ctrl+Shift+1..9: its profile

    AudioHost& host() noexcept { return host_; }
    PluginHost& plugins() noexcept { return host_.plugins(); }
    SurfaceLink& surfaceLink() noexcept { return surfaceLink_; }

    // Gain at the top of every fader: +10 dB, or 0 dB with "Faders max 0 dB".
    float faderMaxDb() const noexcept { return faderMaxDb_; }
    void setFaderMaxDb(float maxDb);

    // Marks the strip's input as a microphone that hears the monitor speakers.
    void setMicLoopGuard(ezm::NodeId strip, bool enabled);
    // The person's own name for a channel; empty (or the device's name) restores the default.
    void renameStrip(ezm::NodeId strip, const juce::String& name);
    // Rebuilds the graph from the session after the current event (a strip's own button
    // may be the caller, and rebuilding replaces the strips).
    void rebuildSessionLater();
    bool hasMicLoopGuard(ezm::NodeId strip) const;

    // FX faders (FxFaders.h). The "Control with fader" menu of a channel's insert; the
    // FX fader strip's description (its tooltip) and removal.
    juce::PopupMenu fxFaderMenu(std::shared_ptr<PluginInsert> insert);
    juce::String describeFxFader(ezm::NodeId fader);
    void deleteFxFader(ezm::NodeId fader);

private:
    void timerCallback() override;
    void rebuildStrips();
    void applyLayout(); // after the person changed the arrangement
    void newFxFader(std::shared_ptr<PluginInsert> insert, const juce::String& paramKey);
    void fxFadersChanged(); // an FX fader or link added or removed: save, redraw the mixer
    void showAudioSettings();
    void showAudioMenu();
    void setVirtualDeviceCount(int count);
    void setVirtualMicCount(int count);
    void showLayoutEditor();
    void showRoutingMatrix();
    void showSessionMenu();
    void showSurfaceMenu();
    void showCameraMenu();
    // EZM Camera's sources (0 primary, 1 secondary): what each is, and which shows.
    juce::PopupMenu slotMenu(int slot);
    juce::PopupMenu webcamMenu(int slot); // the devices to capture
    void chooseSlotImage(int slot, bool makeImage = true); // makeImage false: browser video's fallback
    camprofile::SourceSpec slotSpec(int slot) const;
    void setSlot(int slot, const camprofile::SourceSpec& spec);
    void pressSource(const camswitch::Button& button); // a button under the preview (or its shortcut)
    bool pressSourceKey(int digit);                     // Ctrl+digit: the button with that key (false: none)
    void showSourceMenu(const camswitch::Button& button); // ... right-clicked
    camswitch::Facts cameraFacts();
    // Its profiles.
    juce::PopupMenu profilesMenu();
    void switchProfile(int index);
    void newProfile();
    void renameProfile();
    void deleteProfile();
    void showProfileSettings();
    void askProfileName(const juce::String& title, const juce::String& message, const juce::String& initial,
                        std::function<void(const juce::String&)> ok);
    void cameraControlsChanged(); // the controls under the preview show it at once
    void showBrowserExtensionHelp();
    void showTickerSettings();
    void showAwaySettings();
    void showOverlaySettings();
    void setPreviewShown(bool shown); // saved in the settings
    void updateStatus();

    // Which channels are in use, for "Hide inactive" in the Faders dialog.
    static double activityClock();
    void trackActivity();
    activity::Reason inactivity(const Session::Strip& strip) const;
    activity::Tracker activity_;
    const double activityStart_ = activityClock();

    AudioHost host_;
    SurfaceLink surfaceLink_{ host_.graph() };
    camprofile::Store profiles_{ host_.settings(), camprofile::Store::defaultFolder(host_.settings()) }; // EZM Camera's
    CameraOutput camera_{ host_.settings() }; // "EZM Camera" (in EZM's settings, not per device)
    juce::String profileWriteError_;          // told once
    CameraPreview preview_; // what EZM Camera shows (Camera menu: Show preview)
    CameraSwitch cameraSwitch_; // its sources, under it (shown with it)
    juce::uint32 webcamsListedAt_ = 0; // when the webcams were last listed for cameraSwitch_
    static constexpr const char* kPreviewKey = "cameraPreview";
    static constexpr int kTopBarHeight = 44;

    float faderMaxDb_ = 10.0f;
    ezm::FaderInterlock interlock_; // MIC channels <-> monitor fader
    juce::TooltipWindow tooltips_{ this, 600 };
    juce::Label title_, version_, status_, loopWarning_;
    juce::TextButton audioButton_{ "Audio" }, fadersButton_{ "Faders" }, routingButton_{ "Routing" },
        sessionButton_{ "Session" }, surfaceButton_{ "MCU" },
        recordButton_{ "REC" }, cameraButton_{ "Camera" };
    void toggleRecording();
    ReloadButton reloadButton_; // restart, installing a staged build (Updater.h)
    void reload();
    std::unique_ptr<juce::FileChooser> sessionChooser_, cameraChooser_;
    juce::Viewport viewport_;
    juce::Component stripHolder_;
    std::vector<std::unique_ptr<MixerStrip>> strips_; // channels and FX faders, in mixer order
    juce::Component::SafePointer<juce::Component> layoutEditor_; // the Faders dialog, while open
    std::vector<std::unique_ptr<OutputStripComponent>> outputs_; // fixed section on the right
};
