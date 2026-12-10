// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#include "DebugRecorder.h"

DebugRecorder::DebugRecorder()
{
    thread_.startThread();
}

DebugRecorder::~DebugRecorder()
{
    stop();
    thread_.stopThread(2000);
}

juce::File DebugRecorder::folder() const
{
#if JUCE_WINDOWS
    // A folder in the root of the system drive inherits read access for all local users,
    // so recordings can be fetched and analysed remotely (e.g. by the build account).
    return juce::File::getSpecialLocation(juce::File::windowsSystemDirectory) // C:\Windows\System32
        .getParentDirectory()
        .getParentDirectory()
        .getChildFile("EZM-Recordings");
#else
    return juce::File::getSpecialLocation(juce::File::userDocumentsDirectory).getChildFile("EZM-Recordings");
#endif
}

double DebugRecorder::seconds() const noexcept
{
    return static_cast<double>(samples_.load()) / rate_;
}

std::unique_ptr<juce::AudioFormatWriter::ThreadedWriter> DebugRecorder::open(const juce::File& file, double rate,
                                                                              int channels)
{
    std::unique_ptr<juce::OutputStream> stream = std::make_unique<juce::FileOutputStream>(file);
    if (!static_cast<juce::FileOutputStream&>(*stream).openedOk()) return nullptr;
    juce::WavAudioFormat wav;
    const auto options = juce::AudioFormatWriterOptions{}
                             .withSampleRate(rate)
                             .withNumChannels(channels)
                             .withBitsPerSample(32)
                             .withSampleFormat(juce::AudioFormatWriterOptions::SampleFormat::floatingPoint);
    auto writer = wav.createWriterFor(stream, options);
    if (writer == nullptr) return nullptr;
    // ~2 s of buffering: generous for a disk hiccup.
    return std::make_unique<juce::AudioFormatWriter::ThreadedWriter>(writer.release(), thread_,
                                                                      static_cast<int>(rate * 2));
}

juce::String DebugRecorder::start(double sampleRate, int numInputs, int numOutputs)
{
    stop();
    const auto dir = folder();
    if (!dir.createDirectory()) return "Cannot create " + dir.getFullPathName();
    const auto stamp = juce::Time::getCurrentTime().formatted("%Y-%m-%d %H-%M-%S");
    inputsFile_ = dir.getChildFile(stamp + " inputs.wav");
    auto in = numInputs > 0 ? open(inputsFile_, sampleRate, numInputs) : nullptr;
    auto out = numOutputs > 0 ? open(dir.getChildFile(stamp + " outputs.wav"), sampleRate, numOutputs) : nullptr;
    if ((numInputs > 0 && in == nullptr) || (numOutputs > 0 && out == nullptr))
        return "Cannot write recordings to " + dir.getFullPathName();

    const juce::SpinLock::ScopedLockType sl(lock_);
    inputs_ = std::move(in);
    outputs_ = std::move(out);
    numInputs_ = numInputs;
    numOutputs_ = numOutputs;
    rate_ = sampleRate;
    samples_ = 0;
    recording_ = true;
    return {};
}

void DebugRecorder::stop()
{
    std::unique_ptr<juce::AudioFormatWriter::ThreadedWriter> in, out;
    {
        const juce::SpinLock::ScopedLockType sl(lock_);
        recording_ = false;
        in = std::move(inputs_);
        out = std::move(outputs_);
    }
    // Deleting the writers flushes their buffers and closes the files (outside the lock).
}

void DebugRecorder::write(const float* const* inputs, int numInputs, const float* const* outputs, int numOutputs,
                          int numSamples) noexcept
{
    if (!recording_.load(std::memory_order_relaxed)) return;
    const juce::SpinLock::ScopedTryLockType sl(lock_);
    if (!sl.isLocked()) return; // start/stop in progress: skip this block
    // Only as many channels as the files were opened with (the device may change under us).
    if (inputs_ != nullptr && numInputs >= numInputs_) inputs_->write(inputs, numSamples);
    if (outputs_ != nullptr && numOutputs >= numOutputs_) outputs_->write(outputs, numSamples);
    samples_ += numSamples;
}
