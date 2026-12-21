// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#include "AudioHost.h"

#include "Legacy.h"

namespace {

constexpr int kMaxChannels = 256; // open every channel the device offers

} // namespace

AudioHost::AudioHost() : settings_(std::make_unique<juce::PropertiesFile>(Legacy::settingsOptions()))
{
    bridgeNames_ = juce::StringArray::fromLines(settings_->getValue("bridges"));
    bridgeNames_.removeEmptyStrings();
    // The person's last device setup if there is one; otherwise the lowest-latency driver available.
    const auto saved = settings_->getXmlValue("audioDevice");
    deviceManager_.initialise(kMaxChannels, kMaxChannels, saved.get(), true);
    if (saved == nullptr) selectLowLatencyDefaults();
    deviceManager_.addChangeListener(this);
    restart();
    startTimerHz(10);
}

AudioHost::~AudioHost()
{
    deviceManager_.removeChangeListener(this);
    deviceManager_.removeAudioCallback(this);
    bridges_.clear();
    mics_.clear();
    saveSession();
    engine_.collectGarbage(true);
}

void AudioHost::saveSession()
{
    if (sessionKey_.isEmpty()) return;
    session_.capture(graph_, monitorOutput_);
    session_.save(*settings_, sessionKey_);
}

bool AudioHost::setRoute(ezm::NodeId from, ezm::NodeId to, bool enabled)
{
    const bool ok = enabled ? static_cast<bool>(graph_.connect(from, to)) : graph_.disconnect(from, to);
    if (ok) {
        commit();
        saveSession();
    }
    return ok;
}

void AudioHost::rebuildSession()
{
    auto* device = deviceManager_.getCurrentAudioDevice();
    if (device == nullptr) return;
    deviceManager_.removeAudioCallback(this);
    engine_.collectGarbage(true);
    saveSession();
    buildGraph(*device);
    startEngine(*device);
}

juce::String AudioHost::deviceKey() const
{
    auto* device = deviceManager_.getCurrentAudioDevice();
    return device ? device->getTypeName() + "/" + device->getName() : juce::String();
}

bool AudioHost::commit()
{
    return engine_.commit(graph_);
}

void AudioHost::selectLowLatencyDefaults()
{
    juce::StringArray available;
    for (auto* type : deviceManager_.getAvailableDeviceTypes()) available.add(type->getTypeName());

    for (const auto* preferred : { "ASIO", "Windows Audio (Low Latency Mode)" }) {
        if (!available.contains(preferred)) continue;
        deviceManager_.setCurrentAudioDeviceType(preferred, true);
        if (deviceManager_.getCurrentAudioDevice() != nullptr) break;
    }

    // ASIO uses the buffer size set in the driver's own panel; WASAPI gets its smallest one.
    auto* device = deviceManager_.getCurrentAudioDevice();
    if (device == nullptr || device->getTypeName() == "ASIO") return;
    const auto sizes = device->getAvailableBufferSizes();
    if (sizes.isEmpty()) return;
    auto setup = deviceManager_.getAudioDeviceSetup();
    setup.bufferSize = sizes[0];
    deviceManager_.setAudioDeviceSetup(setup, true);
}

void AudioHost::changeListenerCallback(juce::ChangeBroadcaster*)
{
    if (const auto state = deviceManager_.createStateXml()) {
        settings_->setValue("audioDevice", state.get());
        settings_->saveIfNeeded();
    }
    restart();
}

void AudioHost::timerCallback()
{
    engine_.collectGarbage();
    if (++ticks_ % 300 == 0) saveSession(); // every 30 s, so a crash loses little

    // Right after boot the driver creates its shared memory a few seconds late (it cannot
    // before Windows has set up its object namespace), possibly after EZM started. Every
    // 3 s: if a section that was missing exists now, reopen so the devices appear.
    if (ticks_ % 30 == 0 && !virtualSuspended_ && deviceManager_.getCurrentAudioDevice() != nullptr
        && (virtualCount_ == 0 || micCount_ < 0)) {
        const auto devices = virtualCount_ == 0 ? VirtualDevices::Mapping::open() : nullptr;
        const auto mics = micCount_ < 0 ? VirtualDevices::MicMapping::open() : nullptr;
        if ((devices != nullptr && devices->endpointCount() > 0) || mics != nullptr) restart();
    }
}

juce::StringArray AudioHost::instantiatePlugins(double sampleRate, int blockSize)
{
    juce::StringArray failed;
    const auto folders = standardPluginFolders();
    for (auto& strip : session_.strips()) {
        std::vector<Session::Strip::PluginRef> missing;
        for (const auto& ref : strip.pluginRefs) {
            juce::String error;
            // A path that moved (e.g. to the VST3 folder) is found by name; the session saves the new path.
            auto insert = plugins_.load(locatePlugin(ref.path, folders), sampleRate, blockSize, error);
            if (insert == nullptr) {
                failed.add(juce::File(ref.path).getFileNameWithoutExtension() + " (" + strip.key + ")");
                missing.push_back(ref);
                continue;
            }
            juce::MemoryBlock state;
            if (state.fromBase64Encoding(ref.state) && state.getSize() > 0)
                insert->plugin().setStateInformation(state.getData(), static_cast<int>(state.getSize()));
            insert->setBypassed(ref.bypassed);
            insert->faderLink().fader = ref.fader;
            insert->faderLink().param = ref.param;
            strip.inserts.push_back(std::move(insert));
        }
        strip.pluginRefs = std::move(missing);
    }
    return failed;
}

bool AudioHost::saveSessionAs(const juce::File& file)
{
    session_.capture(graph_, monitorOutput_);
    auto xml = session_.toXml();
    xml->setAttribute("device", sessionKey_);
    return xml->writeTo(file);
}

juce::String AudioHost::openSession(const juce::File& file)
{
    const auto xml = juce::XmlDocument::parse(file);
    if (xml == nullptr || !xml->hasTagName("session")) return "Not an EZM session file.";
    auto* device = deviceManager_.getCurrentAudioDevice();
    if (device == nullptr) return "No audio device.";

    deviceManager_.removeAudioCallback(this);
    engine_.collectGarbage(true);
    session_.fromXml(*xml);
    const auto failed = instantiatePlugins(device->getCurrentSampleRate(), device->getCurrentBufferSizeSamples());
    buildGraph(*device);
    startEngine(*device);
    saveSession();
    return failed.isEmpty() ? juce::String() : "Plugins not found: " + failed.joinIntoString(", ");
}

void AudioHost::restart()
{
    // The engine may only be re-prepared while no audio callback is running. A device
    // change ends a recording: the channel layout of the files no longer matches.
    deviceManager_.removeAudioCallback(this);
    recorder_.stop();
    engine_.collectGarbage(true);

    auto* device = deviceManager_.getCurrentAudioDevice();
    if (device == nullptr) {
        mics_.clear();
        return;
    }
    openBridges(*device);
    openVirtualMics(*device);

    auto id = device->getTypeName() + "/" + device->getName() + "/"
            + device->getActiveInputChannels().toString(2) + "/" + device->getActiveOutputChannels().toString(2);
    for (const auto& b : bridges_) id << "/" << b->channelNames().joinIntoString(",");
    for (const auto& m : mics_) id << "/" << m->name();
    if (id != sessionDevice_) {
        saveSession(); // the outgoing device's session, or the same device's before its channels change
        if (const auto key = deviceKey(); key != sessionKey_) {
            session_.load(*settings_, key);
            sessionKey_ = key;
            instantiatePlugins(device->getCurrentSampleRate(), device->getCurrentBufferSizeSamples());
        }
        sessionDevice_ = id;
        buildGraph(*device);
    }
    startEngine(*device);
}

void AudioHost::startEngine(juce::AudioIODevice& device)
{
    engine_.prepare(device.getCurrentSampleRate(), device.getCurrentBufferSizeSamples());
    commit();
    deviceManager_.addAudioCallback(this);
    if (onSessionRebuilt) onSessionRebuilt();
}

juce::String AudioHost::startRecording()
{
    auto* device = deviceManager_.getCurrentAudioDevice();
    if (device == nullptr) return "No audio device.";
    int bridgeChannels = 0;
    for (const auto& b : bridges_) bridgeChannels += b->numChannels();
    return recorder_.start(device->getCurrentSampleRate(),
                           device->getActiveInputChannels().countNumberOfSetBits() + bridgeChannels,
                           device->getActiveOutputChannels().countNumberOfSetBits());
}

juce::StringArray AudioHost::availableBridgeDevices()
{
    if (wasapi_ == nullptr) wasapi_.reset(juce::AudioIODeviceType::createAudioIODeviceType_WASAPI(juce::WASAPIDeviceMode::shared));
    if (wasapi_ == nullptr) return {};
    wasapi_->scanForDevices();
    return wasapi_->getDeviceNames(true);
}

juce::String AudioHost::setBridgeDevice(const juce::String& name, bool enabled)
{
    if (enabled)
        bridgeNames_.addIfNotAlreadyThere(name);
    else
        bridgeNames_.removeString(name);
    settings_->setValue("bridges", bridgeNames_.joinIntoString("\n"));
    settings_->saveIfNeeded();

    sessionDevice_.clear(); // the inputs change: restart() reopens the bridges and rebuilds the graph
    restart();
    juce::StringArray errors;
    for (const auto& wanted : bridgeNames_)
        if (std::none_of(bridges_.begin(), bridges_.end(), [&](const auto& b) { return b->name() == wanted; }))
            errors.add(wanted + " could not be opened.");
    return errors.joinIntoString("\n");
}

void AudioHost::setVirtualDeviceCount(int count, std::function<void(const juce::String&)> done)
{
    configureDriver(VirtualDevices::Kind::Devices, count, std::move(done));
}

void AudioHost::setVirtualMicCount(int count, std::function<void(const juce::String&)> done)
{
    configureDriver(VirtualDevices::Kind::Mics, count, std::move(done));
}

void AudioHost::configureDriver(VirtualDevices::Kind kind, int count, std::function<void(const juce::String&)> done)
{
    // Release the driver's shared memory first (both sections): the driver recreates it
    // when it restarts.
    virtualSuspended_ = true;
    sessionDevice_.clear();
    restart();
    juce::Thread::launch([weak = juce::WeakReference<AudioHost>(this), kind, count, done = std::move(done)] {
        const auto error = VirtualDevices::configureElevated(kind, count);
        juce::MessageManager::callAsync([weak, error, done] {
            if (auto* host = weak.get()) {
                host->virtualSuspended_ = false;
                host->sessionDevice_.clear();
                host->restart();
            }
            if (done) done(error);
        });
    });
}

juce::StringArray AudioHost::openBridges(juce::AudioIODevice& device)
{
    // Audio is stopped by the caller; the callback never sees a half-built list.
    bridges_.clear();
    juce::StringArray errors;
    const int block = std::max(1, device.getCurrentBufferSizeSamples());
    int channels = 0;
    auto allocateScratch = [&] {
        // Scratch for the audio thread, sized generously so a larger driver block still fits.
        bridgeBuffers_.assign(static_cast<std::size_t>(channels), std::vector<float>(static_cast<std::size_t>(block * 4)));
        inputPointers_.assign(static_cast<std::size_t>(device.getActiveInputChannels().countNumberOfSetBits() + channels),
                              nullptr);
    };

    // EZM Virtual devices: all of them, whenever the driver is installed.
    virtualCount_ = 0;
    if (auto mapping = virtualSuspended_ ? nullptr : VirtualDevices::Mapping::open()) {
        virtualCount_ = mapping->endpointCount();
        for (int e = 0; e < virtualCount_; ++e) {
            bridges_.push_back(std::make_unique<VirtualInput>(mapping, e, device.getCurrentSampleRate(), block));
            channels += bridges_.back()->numChannels();
        }
    }

    if (bridgeNames_.isEmpty()) {
        allocateScratch();
        return errors;
    }
    availableBridgeDevices(); // creates and scans the WASAPI type
    if (wasapi_ == nullptr) {
        allocateScratch();
        return { "Windows audio (WASAPI) is not available." };
    }

    for (const auto& name : bridgeNames_) {
        auto bridge = std::make_unique<BridgeInput>();
        if (auto error = bridge->open(*wasapi_, name, device.getCurrentSampleRate(), block); error.isNotEmpty()) {
            errors.add(error);
            continue;
        }
        channels += bridge->numChannels();
        bridges_.push_back(std::move(bridge));
    }
    allocateScratch();
    return errors;
}

void AudioHost::openVirtualMics(juce::AudioIODevice& device)
{
    // Audio is stopped by the caller. All mics the driver exposes, whenever it is installed.
    mics_.clear();
    micCount_ = -1;
    const int block = std::max(1, device.getCurrentBufferSizeSamples());
    if (auto mapping = virtualSuspended_ ? nullptr : VirtualDevices::MicMapping::open()) {
        micCount_ = mapping->micCount();
        for (int m = 0; m < micCount_; ++m)
            mics_.push_back(std::make_unique<VirtualMicOutput>(mapping, m, device.getCurrentSampleRate(), block));
    }
    // Scratch for the engine's mic channels, sized generously like the bridges'.
    micBufferFrames_ = block * 4;
    micBuffers_.assign(mics_.size() * VirtualMicOutput::numChannels(), std::vector<float>(static_cast<std::size_t>(micBufferFrames_)));
    const auto deviceOutputs = static_cast<std::size_t>(device.getActiveOutputChannels().countNumberOfSetBits());
    outputPointers_.assign(deviceOutputs + micBuffers_.size(), nullptr);
    for (std::size_t c = 0; c < micBuffers_.size(); ++c) outputPointers_[deviceOutputs + c] = micBuffers_[c].data();
}

void AudioHost::buildGraph(juce::AudioIODevice& device)
{
    // JUCE hands the callback only the active channels, so the engine's flat device
    // channel index is the index among active channels.
    auto activeNames = [](const juce::StringArray& names, const juce::BigInteger& active) {
        juce::StringArray list;
        for (int ch = 0; ch < names.size(); ++ch)
            if (active[ch]) list.add(names[ch]);
        return list;
    };
    auto inputs = activeNames(device.getInputChannelNames(), device.getActiveInputChannels());
    for (const auto& b : bridges_) inputs.addArray(b->channelNames()); // bridge channels follow the device's
    juce::StringArray micChannels;
    for (const auto& m : mics_) micChannels.addArray(m->channelNames()); // after the device's outputs
    graph_ = {};
    monitorOutput_ = session_.build(graph_, inputs,
                                 activeNames(device.getOutputChannelNames(), device.getActiveOutputChannels()), micChannels);
}

void AudioHost::audioDeviceIOCallbackWithContext(const float* const* inputs, int numInputs, float* const* outputs,
                                                 int numOutputs, int numSamples,
                                                 const juce::AudioIODeviceCallbackContext&)
{
    juce::ScopedNoDenormals noDenormals;
    if (bridges_.empty() && mics_.empty()) {
        engine_.process(inputs, numInputs, outputs, numOutputs, numSamples);
        recorder_.write(inputs, numInputs, outputs, numOutputs, numSamples);
        return;
    }

    // EZM Virtual Mics: their channels follow the device's outputs in the engine.
    const double time = ExternalInput::now();
    const int micChannels = static_cast<int>(micBuffers_.size());
    const bool mics = micChannels > 0 && numSamples <= micBufferFrames_
                   && numOutputs + micChannels == static_cast<int>(outputPointers_.size());
    float* const* engineOutputs = outputs;
    int engineOutputCount = numOutputs;
    if (mics) {
        for (int c = 0; c < numOutputs; ++c) outputPointers_[static_cast<std::size_t>(c)] = outputs[c];
        engineOutputs = outputPointers_.data();
        engineOutputCount = numOutputs + micChannels;
    }
    auto writeMics = [&] {
        if (!mics) return;
        for (std::size_t m = 0; m < mics_.size(); ++m)
            mics_[m]->write(outputPointers_.data() + numOutputs + m * VirtualMicOutput::numChannels(), numSamples, time);
    };
    if (bridges_.empty()) {
        engine_.process(inputs, numInputs, engineOutputs, engineOutputCount, numSamples);
        recorder_.write(inputs, numInputs, outputs, numOutputs, numSamples); // device outputs only
        writeMics();
        return;
    }

    // Append the virtual and bridge channels, clock-corrected into this device's timing.
    std::size_t n = 0;
    for (int c = 0; c < numInputs && n < inputPointers_.size(); ++c) inputPointers_[n++] = inputs[c];
    std::size_t scratch = 0;
    for (auto& bridge : bridges_) {
        float* channels[ezm::kMaxChannelsPerNode * 4] = {};
        const int count = std::min(bridge->numChannels(), static_cast<int>(std::size(channels)));
        for (int c = 0; c < count; ++c) channels[c] = bridgeBuffers_[scratch + static_cast<std::size_t>(c)].data();
        const int frames = std::min(numSamples, static_cast<int>(bridgeBuffers_[scratch].size()));
        bridge->pull(channels, frames, time);
        for (int c = 0; c < count && n < inputPointers_.size(); ++c) inputPointers_[n++] = channels[c];
        scratch += static_cast<std::size_t>(bridge->numChannels());
    }
    engine_.process(inputPointers_.data(), static_cast<int>(n), engineOutputs, engineOutputCount, numSamples);
    recorder_.write(inputPointers_.data(), static_cast<int>(n), outputs, numOutputs, numSamples); // device outputs only
    writeMics();
}
