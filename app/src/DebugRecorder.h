// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#pragma once

#include <juce_audio_formats/juce_audio_formats.h>

// Records everything EZM hears and plays, for debugging: one multichannel WAV with all
// inputs (device + bridges, unprocessed) and one with all device outputs (processed).
// 32-bit float. Disk writes happen on a background thread; the audio thread only hands
// samples to a lock-free FIFO.
class DebugRecorder
{
public:
    DebugRecorder();
    ~DebugRecorder();

    // Message thread. Returns an empty string, or why recording could not start.
    juce::String start(double sampleRate, int numInputs, int numOutputs);
    void stop();
    bool isRecording() const noexcept { return recording_.load(); }
    double seconds() const noexcept;
    juce::File folder() const;
    static juce::File defaultFolder(); // Documents\EZM\Recordings
    const juce::File& lastInputsFile() const noexcept { return inputsFile_; }

    // Audio thread.
    void write(const float* const* inputs, int numInputs, const float* const* outputs, int numOutputs,
               int numSamples) noexcept;

private:
    std::unique_ptr<juce::AudioFormatWriter::ThreadedWriter> open(const juce::File& file, double rate, int channels);

    juce::TimeSliceThread thread_{ "EZM recorder" };
    juce::SpinLock lock_; // held by the audio thread only with tryEnter
    std::unique_ptr<juce::AudioFormatWriter::ThreadedWriter> inputs_, outputs_;
    int numInputs_ = 0, numOutputs_ = 0;
    std::atomic<bool> recording_{ false };
    std::atomic<std::int64_t> samples_{ 0 };
    double rate_ = 48000.0;
    juce::File inputsFile_;
};
