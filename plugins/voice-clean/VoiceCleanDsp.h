// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#pragma once

#include "ArenaVoiceDsp.h" // Biquad

#include <vector>

struct DenoiseState;

// "Voice clean": makes a microphone input clean. Low cut, RNNoise neural noise
// suppression (fans, hum, keyboard, room noise) and an expander that follows RNNoise's
// voice detection rather than the level, so pauses go quiet without chopping words.
// Mono or stereo (one RNNoise state per channel). 48 kHz; other rates pass through.
namespace ezm::fx {

struct VoiceCleanParams
{
    float amount = 1.0f;   // 0 = original, 1 = fully denoised (dry is latency-aligned)
    float gate = 0.5f;     // depth of the voice-detection expander in pauses (0 .. 1 -> 0 .. -30 dB)
    float lowCutHz = 80.0f;
    float outputDb = 0.0f;
};

class VoiceClean
{
public:
    VoiceClean();
    ~VoiceClean();
    VoiceClean(const VoiceClean&) = delete;
    VoiceClean& operator=(const VoiceClean&) = delete;

    void prepare(double sampleRate, int numChannels);
    void setParams(const VoiceCleanParams& p) noexcept { params_ = p; }
    // In place. numChannels as prepared.
    void process(float* const* channels, int numSamples) noexcept;

    int latencySamples() const noexcept { return active_ ? kLatency : 0; }
    bool active() const noexcept { return active_; }       // false at rates other than 48 kHz
    float voiceProbability() const noexcept { return vad_; } // last frame, for metering

    static constexpr int kFrame = 480; // RNNoise: 10 ms at 48 kHz
    // Our framing (one frame) plus RNNoise's own delay (two frames, measured): 30 ms.
    static constexpr int kRnnoiseDelay = 2 * kFrame;
    static constexpr int kLatency = kFrame + kRnnoiseDelay;

private:
    struct Channel
    {
        DenoiseState* state = nullptr;
        Biquad lowCut;
        float in[kFrame] = {}, out[kFrame] = {}, dryOut[kFrame] = {};
        float dryDelay[kRnnoiseDelay] = {}; // aligns the dry path with RNNoise's output
        int dryPos = 0;
    };

    std::vector<Channel> channels_;
    VoiceCleanParams params_;
    bool active_ = false;
    double fs_ = 48000.0;
    int pos_ = 0;
    float lowCutApplied_ = -1.0f;
    float vad_ = 0.0f, hold_ = 0.0f, gain_ = 1.0f;
};

} // namespace ezm::fx
