// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#pragma once

#include "AudioHost.h"
#include "CameraPreview.h"
#include "ChannelActivity.h"
#include "PluginInsert.h"
#include "ReloadButton.h"
#include "SurfaceLink.h"
#include "VirtualCamera.h"

#include <ezm/FaderInterlock.h>

#include <juce_gui_basics/juce_gui_basics.h>

class StripComponent;
class OutputStripComponent;

class MainComponent final : public juce::Component, private juce::Timer
{
public:
    MainComponent();
    ~MainComponent() override;

    void paint(juce::Graphics&) override;
    void resized() override;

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

private:
    void timerCallback() override;
    void rebuildStrips();
    void applyLayout(); // after the person changed the arrangement
    void showAudioSettings();
    void showAudioMenu();
    void setVirtualDeviceCount(int count);
    void setVirtualMicCount(int count);
    void showLayoutEditor();
    void showRoutingMatrix();
    void showSessionMenu();
    void showSurfaceMenu();
    void showCameraMenu();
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
    CameraOutput camera_{ host_.settings() }; // "EZM Camera" (in EZM's settings, not per device)
    CameraPreview preview_; // what EZM Camera shows (Camera menu: Show preview)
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
    std::vector<std::unique_ptr<StripComponent>> strips_;
    std::vector<std::unique_ptr<OutputStripComponent>> outputs_; // fixed section on the right
};
