// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#pragma once

#include "ArenaVoiceDsp.h"  // Biquad
#include "VoiceCleanDsp.h"  // RNNoise stage

#include <array>
#include <complex>
#include <memory>
#include <vector>

// "Voice strip": an all-in-one microphone channel in two stages.
//  1. Clean: low cut, noise suppression and a voice-keyed expander. Two modes:
//     Live   - spectral noise suppression, 5 ms: strong on steady noise (fans, hum, hiss).
//     Studio - RNNoise neural suppression, 30 ms: also non-steady noise (keys, traffic).
//  2. Broadcast voice, in the manner of classic radio voice processors: de-esser,
//     soft-knee compressor, three-band EQ (body, presence, air), and a peak limiter.
// Mono or stereo; the dynamics are linked across channels.
namespace ezm::fx {

struct VoiceStripParams
{
    bool studio = false;     // false: Live (5 ms), true: Studio (RNNoise, 30 ms)
    float clean = 0.7f;      // noise suppression strength (0 .. 1)
    float gate = 0.5f;       // expander depth in pauses (0 .. 1 -> 0 .. -30 dB)
    float lowCutHz = 80.0f;
    float deEss = 0.5f;      // 0 .. 1
    float comp = 0.5f;       // 0 .. 1 (threshold and ratio together)
    float bodyDb = 3.0f;     // low shelf ~130 Hz
    float presenceDb = 3.0f; // peak ~3.6 kHz
    float airDb = 2.0f;      // high shelf ~10 kHz
    float outputDb = 0.0f;
};

// Short-window spectral noise suppression (STFT 256 / hop 64). The noise is learned per
// frequency with minima-controlled recursive averaging: the running minimum (over ~1.5 s)
// tells when a bin holds no speech, and only then does the bin's mean noise power adapt.
// It is removed with a Wiener gain on the decision-directed a-priori SNR (Ephraim-Malah),
// which is smooth over time, with a floor: no "musical noise".
class SpectralDenoiser
{
public:
    static constexpr int kSize = 256, kHop = 64;
    void prepare(double fs);
    void setAmount(float amount) noexcept { amount_ = amount; }
    float process(float x) noexcept;
    float speechPresence() const noexcept { return presence_; } // 0 .. 1
    float meanGain() const noexcept { return meanGain_; }       // last frame, speech band, for metering
    static constexpr int latency() noexcept { return kSize; }

private:
    void processFrame() noexcept;

    double fs_ = 48000.0;
    float amount_ = 0.7f;
    std::array<float, kSize> window_{}, input_{}, output_{}; // input_ is a ring (inputPos_)
    std::array<std::complex<float>, kSize> spectrum_{};
    std::array<float, kSize / 2 + 1> power_{}, noise_{}, gain_{}, minNow_{}, minimum_{}, cleanPrev_{};
    static constexpr int kSubWindows = 8;
    std::array<std::array<float, kSize / 2 + 1>, kSubWindows> minHistory_{};
    int subFrames_ = 0, subIndex_ = 0, framesPerSub_ = 1, hopPos_ = 0, frames_ = 0, inputPos_ = 0;
    float presence_ = 0.0f, meanGain_ = 1.0f, gainGlide_ = 0.15f;
};

// Is someone speaking? A voice has a pitch: normalised autocorrelation at pitch lags
// (70 .. 500 Hz) over 30 ms, every 10 ms, plus a level well above the room. Breath, hiss
// and fans have no pitch, so they do not open the gate.
class VoicingDetector
{
public:
    void prepare(double fs);
    bool process(float x) noexcept; // per input sample; true while voiced

private:
    std::vector<float> ring_; // decimated samples
    int decimation_ = 4, minLag_ = 0, maxLag_ = 0, window_ = 0, hop_ = 0;
    int pos_ = 0, acc_ = 0, count_ = 0, sinceHop_ = 0;
    float accSum_ = 0.0f, floor_ = 1e9f;
    bool voiced_ = false;
};

class VoiceStrip
{
public:
    void prepare(double sampleRate, int numChannels);
    void setParams(const VoiceStripParams& p) noexcept { params_ = p; }
    void process(float* const* channels, int numSamples) noexcept;
    int latencySamples() const noexcept;
    float gainReductionDb() const noexcept { return grDb_; } // compressor, for metering
    float expanderGain() const noexcept { return expander_; } // Live mode gate, for metering
    float denoiseGain() const noexcept { return channels_.empty() ? 1.0f : channels_[0].denoiser.meanGain(); }

private:
    struct Channel
    {
        Biquad lowCut, body, mud, presence, air;
        Biquad splitLow[2], splitHigh[2]; // Linkwitz-Riley 4th order at 4.5 kHz (de-esser)
        SpectralDenoiser denoiser;
    };

    double fs_ = 48000.0;
    VoiceStripParams params_;
    std::vector<Channel> channels_;
    VoicingDetector voicing_;
    std::unique_ptr<VoiceClean> studio_;
    float lowCutApplied_ = -1.0f, eqApplied_[3] = { -99, -99, -99 };
    float expander_ = 1.0f, hold_ = 0.0f;
    float sibilance_ = 0.0f, level_ = 0.0f, compGain_ = 1.0f, limiter_ = 0.0f, grDb_ = 0.0f;
};

} // namespace ezm::fx
