// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#pragma once

namespace ezm {

// An insert on a strip: a hosted VST3 plugin (see app/src/PluginInsert.h) or a built-in DSP block.
// process() runs on the audio thread and must be realtime-safe.
class InsertProcessor
{
public:
    virtual ~InsertProcessor() = default;

    // Called from the control thread, never while this insert is in a running plan
    // with a different configuration.
    void ensurePrepared(double sampleRate, int maxBlockSize, int numChannels)
    {
        if (sampleRate == preparedRate_ && maxBlockSize == preparedBlock_ && numChannels == preparedChannels_)
            return;
        prepare(sampleRate, maxBlockSize, numChannels);
        preparedRate_ = sampleRate;
        preparedBlock_ = maxBlockSize;
        preparedChannels_ = numChannels;
    }

    virtual void process(float* const* channels, int numChannels, int numSamples) noexcept = 0;
    virtual int latencySamples() const noexcept { return 0; }

    bool bypassed() const noexcept { return bypassed_; }
    void setBypassed(bool b) noexcept { bypassed_ = b; }

protected:
    virtual void prepare(double sampleRate, int maxBlockSize, int numChannels) = 0;

private:
    double preparedRate_ = 0.0;
    int preparedBlock_ = 0;
    int preparedChannels_ = 0;
    volatile bool bypassed_ = false;
};

} // namespace ezm
