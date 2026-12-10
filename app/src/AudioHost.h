// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#pragma once

#include "BridgeInput.h"
#include "DebugRecorder.h"
#include "PluginInsert.h"
#include "Session.h"
#include "VirtualDevices.h"

#include <ezm/MixEngine.h>
#include <ezm/RoutingGraph.h>

#include <juce_audio_devices/juce_audio_devices.h>
#include <juce_data_structures/juce_data_structures.h>

// Owns the audio device and the mixer engine. Message thread only, except for the
// audio callback itself.
class AudioHost final : private juce::AudioIODeviceCallback, private juce::ChangeListener, private juce::Timer
{
public:
    AudioHost();
    ~AudioHost() override;

    juce::AudioDeviceManager& deviceManager() noexcept { return deviceManager_; }
    ezm::RoutingGraph& graph() noexcept { return graph_; }
    const ezm::RoutingGraph& graph() const noexcept { return graph_; }
    ezm::MixEngine& engine() noexcept { return engine_; }
    // The monitor speakers: MCU master fader and loop guard target (Session::monitorKey).
    ezm::NodeId monitorOutput() const noexcept { return monitorOutput_; }
    Session& session() noexcept { return session_; }
    juce::PropertiesFile& settings() noexcept { return *settings_; }
    PluginHost& plugins() noexcept { return plugins_; }

    // Session files (.ezm): the whole mix, including plugins and their settings.
    bool saveSessionAs(const juce::File& file);
    // Returns an empty string, or what went wrong (e.g. plugins that could not be loaded).
    juce::String openSession(const juce::File& file);

    // Saves the session (layout and mix) for the current device.
    void saveSession();
    // Bridge inputs: Windows audio inputs (virtual cables, other interfaces) whose channels
    // join the main device's inputs, clock-corrected. Remembered across restarts.
    juce::StringArray availableBridgeDevices();
    const juce::StringArray& bridgeDevices() const noexcept { return bridgeNames_; }
    // Returns an empty string, or why the device could not be opened.
    juce::String setBridgeDevice(const juce::String& name, bool enabled);
    // EZM Virtual devices: playback devices of the EZM Virtual Audio driver whose audio
    // joins the inputs like the bridges do. 0 when the driver is not installed.
    int virtualDeviceCount() const noexcept { return virtualCount_; }
    // Changes the number of devices (asks for administrator permission, restarts the
    // driver). Asynchronous; `done` gets an empty string or what went wrong.
    void setVirtualDeviceCount(int count, std::function<void(const juce::String&)> done);
    // All inputs next to the main device: EZM Virtual devices, then bridges.
    const std::vector<std::unique_ptr<ExternalInput>>& bridges() const noexcept { return bridges_; }
    // EZM Virtual Mic devices: recording devices of the driver, each an output pair in EZM
    // ("EZM Virtual Mic n") that Windows apps record. -1 when the installed driver has none.
    int virtualMicCount() const noexcept { return micCount_; }
    // Changes the number of mics (0..8), like setVirtualDeviceCount.
    void setVirtualMicCount(int count, std::function<void(const juce::String&)> done);
    const std::vector<std::unique_ptr<VirtualMicOutput>>& virtualMics() const noexcept { return mics_; }

    // Debug recording of all inputs and outputs (REC button).
    DebugRecorder& recorder() noexcept { return recorder_; }
    juce::String startRecording();

    // Switches a route on or off without interrupting audio. Returns false (and
    // changes nothing) when the route would create a feedback loop.
    bool setRoute(ezm::NodeId from, ezm::NodeId to, bool enabled);

    // Rebuilds the graph from the session, e.g. after linking a stereo pair. Audio
    // stops briefly; fader values, plugins and loop guards carry over.
    void rebuildSession();

    // Publish graph changes (routes, couplings, inserts) to the audio thread.
    bool commit();

    // Listeners are told when the session is rebuilt (device change).
    std::function<void()> onSessionRebuilt;

private:
    void audioDeviceIOCallbackWithContext(const float* const* inputs, int numInputs, float* const* outputs,
                                          int numOutputs, int numSamples,
                                          const juce::AudioIODeviceCallbackContext&) override;
    void audioDeviceAboutToStart(juce::AudioIODevice*) override {}
    void audioDeviceStopped() override {}
    void changeListenerCallback(juce::ChangeBroadcaster*) override;
    void timerCallback() override;

    void restart();
    juce::StringArray instantiatePlugins(double sampleRate, int blockSize);
    void startEngine(juce::AudioIODevice& device);
    void buildGraph(juce::AudioIODevice& device);
    void selectLowLatencyDefaults();
    juce::String deviceKey() const;
    juce::StringArray openBridges(juce::AudioIODevice& device); // returns errors
    void openVirtualMics(juce::AudioIODevice& device);
    void configureDriver(VirtualDevices::Kind kind, int count, std::function<void(const juce::String&)> done);

    std::unique_ptr<juce::PropertiesFile> settings_;
    PluginHost plugins_;
    int ticks_ = 0;
    juce::AudioDeviceManager deviceManager_;
    ezm::RoutingGraph graph_;
    ezm::MixEngine engine_;
    Session session_;
    ezm::NodeId monitorOutput_ = ezm::kInvalidNode;
    juce::String sessionDevice_; // device + active channels the graph was built for
    juce::String sessionKey_;    // device the session belongs to

    std::unique_ptr<juce::AudioIODeviceType> wasapi_;
    juce::StringArray bridgeNames_;
    std::vector<std::unique_ptr<ExternalInput>> bridges_;
    int virtualCount_ = 0;
    bool virtualSuspended_ = false; // while the driver restarts: its shared memory must be released
    std::vector<std::vector<float>> bridgeBuffers_; // audio thread scratch, one per bridge channel
    std::vector<const float*> inputPointers_;       // device inputs followed by virtual and bridge channels
    std::vector<std::unique_ptr<VirtualMicOutput>> mics_;
    int micCount_ = -1;
    std::vector<std::vector<float>> micBuffers_;   // audio thread scratch, two per mic
    std::vector<float*> outputPointers_;            // device outputs followed by the mics' channels
    int micBufferFrames_ = 0;
    DebugRecorder recorder_;

    JUCE_DECLARE_WEAK_REFERENCEABLE(AudioHost)
};
