// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#include "VoiceCleanDsp.h"

#include <rnnoise.h>

#include <algorithm>
#include <cmath>

namespace ezm::fx {

VoiceClean::VoiceClean() = default;

VoiceClean::~VoiceClean()
{
    for (auto& c : channels_)
        if (c.state) rnnoise_destroy(c.state);
}

void VoiceClean::prepare(double sampleRate, int numChannels)
{
    for (auto& c : channels_)
        if (c.state) rnnoise_destroy(c.state);
    fs_ = sampleRate;
    active_ = std::abs(sampleRate - 48000.0) < 1.0; // RNNoise is trained for 48 kHz
    channels_ = std::vector<Channel>(static_cast<std::size_t>(std::max(1, numChannels)));
    for (auto& c : channels_) {
        c.state = rnnoise_create(nullptr); // built-in model
        c.lowCut = Biquad::highpass(fs_, params_.lowCutHz);
    }
    lowCutApplied_ = params_.lowCutHz;
    pos_ = 0;
    vad_ = hold_ = 0.0f;
    gain_ = 1.0f;
}

void VoiceClean::process(float* const* io, int numSamples) noexcept
{
    if (!active_) return;
    const auto& p = params_;
    if (p.lowCutHz != lowCutApplied_) {
        for (auto& c : channels_) c.lowCut = Biquad::highpass(fs_, std::clamp(p.lowCutHz, 20.0f, 300.0f));
        lowCutApplied_ = p.lowCutHz;
    }
    const float amount = std::clamp(p.amount, 0.0f, 1.0f);
    const float floorGain = std::pow(10.0f, -30.0f * std::clamp(p.gate, 0.0f, 1.0f) / 20.0f);
    const float outGain = std::pow(10.0f, p.outputDb / 20.0f);
    const float attack = 1.0f - std::exp(-1.0f / static_cast<float>(fs_ * 0.005));  // open within ~5 ms
    const float release = 1.0f - std::exp(-1.0f / static_cast<float>(fs_ * 0.120)); // close over ~120 ms
    const int nch = static_cast<int>(channels_.size());

    for (int i = 0; i < numSamples; ++i) {
        for (int ch = 0; ch < nch; ++ch) {
            auto& c = channels_[static_cast<std::size_t>(ch)];
            const float x = c.lowCut.process(io[ch][i]);
            // Output the previous frame while collecting this one (kLatency samples).
            const float wet = c.out[pos_], dry = c.dryOut[pos_];
            c.in[pos_] = x;
            io[ch][i] = (wet * amount + dry * (1.0f - amount)) * gain_ * outGain;
        }

        // Expander: open while RNNoise hears a voice (plus a 200 ms hold), else sink to the floor.
        const float target = (vad_ > 0.5f || hold_ > 0.0f) ? 1.0f : floorGain;
        gain_ += (target > gain_ ? attack : release) * (target - gain_);
        hold_ = std::max(0.0f, hold_ - 1.0f);

        if (++pos_ == kFrame) {
            pos_ = 0;
            float vad = 0.0f;
            for (auto& c : channels_) {
                // RNNoise works on 16-bit-scaled samples.
                float scaled[kFrame];
                for (int k = 0; k < kFrame; ++k) scaled[k] = c.in[k] * 32768.0f;
                vad = std::max(vad, rnnoise_process_frame(c.state, c.out, scaled));
                for (int k = 0; k < kFrame; ++k) {
                    c.out[k] *= 1.0f / 32768.0f;
                    // The dry path waits as long as RNNoise does, so `amount` mixes aligned signals.
                    c.dryOut[k] = c.dryDelay[c.dryPos];
                    c.dryDelay[c.dryPos] = c.in[k];
                    c.dryPos = (c.dryPos + 1) % kRnnoiseDelay;
                }
            }
            vad_ = vad;
            if (vad > 0.5f) hold_ = static_cast<float>(fs_ * 0.2);
        }
    }
}

} // namespace ezm::fx
