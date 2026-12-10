// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#pragma once

#include "ExternalInput.h"

#include <ezm/VirtualEndpointReader.h>
#include <ezm/VirtualMicWriter.h>
#include <ezm/VirtualMicWriter.h>

#include <memory>

// The EZM Virtual Audio driver's playback devices ("EZM Virtual 1..n"): what Windows apps
// play to them becomes EZM input channels. And its recording devices ("EZM Virtual Mic
// 1..n"): what EZM routes to them, Windows apps record as a microphone. And its recording devices ("EZM Virtual Mic
// 1..n"): what EZM routes to them, Windows apps record as a microphone.
namespace VirtualDevices {

// The driver's shared memory, mapped read-only. Null when the driver is not installed
// (or not on Windows). Every VirtualInput keeps the mapping alive; release them all
// before the driver restarts, or it cannot create the memory afresh.
class Mapping
{
public:
    static std::shared_ptr<Mapping> open();
    ~Mapping();
    const EZM_SHARED* shared() const noexcept { return shared_; }
    int endpointCount() const noexcept;

private:
    Mapping() = default;
    void* handle_ = nullptr;
    const EZM_SHARED* shared_ = nullptr;
};

// The driver's mic memory, mapped read-write (EZM writes the audio). Null when the driver
// is not installed or predates the mics. Same lifetime rule as Mapping.
class MicMapping
{
public:
    static std::shared_ptr<MicMapping> open();
    ~MicMapping();
    EZM_MIC_SHARED* shared() const noexcept { return shared_; }
    int micCount() const noexcept;

private:
    MicMapping() = default;
    void* handle_ = nullptr;
    EZM_MIC_SHARED* shared_ = nullptr;
};

// Which number the elevated helper changes.
enum class Kind
{
    Devices, // "EndpointCount": EZM Virtual 1..8
    Mics,    // "MicCount": EZM Virtual Mic 0..8
};

// Asks Windows (UAC prompt) to run EZM elevated with --ezm-virtual-count (or
// --ezm-mic-count), which sets the number of devices, restarts the driver and names the
// devices "EZM Virtual n" / "EZM Virtual Mic n". Blocks until done; call it off the
// message thread. Empty string on success.
juce::String configureElevated(Kind kind, int count);

// The elevated side, run from main() for those flags. Returns a process exit code.
int runConfigureHelper(Kind kind, int count);
juce::String describeHelperExitCode(int code);

} // namespace VirtualDevices

// One EZM Virtual device as two input channels ("EZM Virtual n L/R").
class VirtualInput final : public ExternalInput
{
public:
    VirtualInput(std::shared_ptr<VirtualDevices::Mapping> mapping, int endpoint, double targetRate, int maxTargetBlock);

    const juce::String& name() const noexcept override { return name_; }
    juce::StringArray channelNames() const override { return { name_ + " L", name_ + " R" }; }
    int numChannels() const noexcept override { return ezm::VirtualEndpointReader::kChannels; }
    void pull(float* const* out, int numFrames, double time) noexcept override { reader_.pull(out, numFrames, time); }
    const ezm::ClockBridge& clock() const noexcept override { return reader_.clock(); }

private:
    std::shared_ptr<VirtualDevices::Mapping> mapping_;
    juce::String name_;
    ezm::VirtualEndpointReader reader_;
};

// One EZM Virtual Mic as two engine output channels ("EZM Virtual Mic n L/R"). The audio
// thread hands it those channels after every engine block.
class VirtualMicOutput
{
public:
    VirtualMicOutput(std::shared_ptr<VirtualDevices::MicMapping> mapping, int mic, double engineRate, int maxBlock);

    const juce::String& name() const noexcept { return name_; }
    juce::StringArray channelNames() const { return { name_ + " L", name_ + " R" }; }
    static constexpr int numChannels() noexcept { return ezm::VirtualMicWriter::kChannels; }
    // Audio thread: `time` is ExternalInput::now() at the start of the block.
    void write(const float* const* channels, int numFrames, double time) noexcept { writer_.write(channels, numFrames, time); }
    const ezm::VirtualMicWriter& writer() const noexcept { return writer_; }

private:
    std::shared_ptr<VirtualDevices::MicMapping> mapping_;
    juce::String name_;
    ezm::VirtualMicWriter writer_;
};
