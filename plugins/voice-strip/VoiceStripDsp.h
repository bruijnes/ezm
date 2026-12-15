// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#pragma once

#include "ArenaVoiceDsp.h"  // Biquad
#include "VoiceCleanDsp.h"  // RNNoise stage

#include <array>
#include <cmath>
#include <complex>
#include <memory>
#include <vector>

// "Voice strip": an all-in-one microphone channel in two stages.
//  1. Clean: low cut, noise suppression and a voice-band expander. Two modes:
//     Live   - spectral noise suppression, 5 ms: strong on steady noise (fans, hum, hiss).
//     Studio - RNNoise neural suppression, 30 ms: also non-steady noise (keys, traffic).
//  2. Broadcast voice, in the manner of classic radio voice processors (a warm, close
//     "radio" voice): de-esser, soft-knee compressor, a touch of even-harmonic warmth,
//     EQ (low body, boxy low-mid cut, two narrow room-resonance cuts, presence, air) and
//     a peak limiter.
// Mono or stereo; the dynamics are linked across channels.
namespace ezm::fx {

struct VoiceStripParams
{
    bool studio = false;       // false: Live (5 ms), true: Studio (RNNoise, 30 ms)
    float clean = 0.7f;        // noise suppression strength (0 .. 1)
    float gate = 0.75f;        // expander depth in pauses (0 .. 1 -> 0 .. -30 dB)
    float gateThresholdDb = -32.0f; // expander opens above this voice-band level (dBFS peak)
    float lowCutHz = 80.0f;
    float deEss = 0.5f;        // 0 .. 1
    float comp = 0.6f;         // 0 .. 1 (threshold and ratio together; 0.6: -34 dB, 3:1)
    float warmth = 0.4f;       // even-harmonic saturation (0 .. 1)
    float bodyDb = 4.5f;       // bell at bodyHz
    float bodyHz = 110.0f;     // 60 .. 300 Hz
    float lowMidDb = -3.0f;    // bell at lowMidHz (boxiness)
    float lowMidHz = 380.0f;   // 200 .. 800 Hz
    float res1Db = 0.0f;       // narrow cut at res1Hz (a room resonance), 0 .. -12 dB; 0: off
    float res1Hz = 400.0f;     // 150 .. 1000 Hz
    float res2Db = 0.0f;       // a second one
    float res2Hz = 600.0f;
    float presenceDb = 2.5f;   // bell ~4 kHz
    float airDb = 1.5f;        // high shelf ~10 kHz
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

// Downward expander keyed on the voice band. Headphone bleed and keyboard clicks can
// peak near -40 dBFS, the voice of the person at the microphone near -20: the level
// decides, measured where a voice has its energy: band-pass 100 Hz .. 8 kHz (no rumble,
// but s, f and sh still count), then RMS over ~3 ms (a click of a few ms barely moves it),
// expressed as the peak of a sine with that RMS. Opens when that level stays above the
// threshold for 0.5 ms, closes 5 dB lower (hysteresis) after a 150 ms hold, with a
// 1 ms ramp up and a 200 ms ramp down (linear in dB). The caller applies the gain to a
// signal delayed by lookahead samples or more, so the ramp is done before a word starts.
class VoiceGate
{
public:
    void prepare(double fs, int numChannels);
    void setParams(float thresholdDb, float depthDb) noexcept; // depth: attenuation when closed, dB
    float process(const float* const* channels, int index) noexcept; // -> gain for this sample
    bool isOpen() const noexcept { return open_; }
    float levelDb() const noexcept { return 10.0f * std::log10(2.0f * meanSquare_ + 1e-20f); }
    static constexpr float kHysteresisDb = 5.0f;

private:
    double fs_ = 48000.0;
    int channels_ = 1;
    Biquad hp_[2], lp_[2][2]; // per channel: 2nd order high-pass (rumble), 4th order low-pass
    float openLevel_ = 0.0f, closeLevel_ = 0.0f, floorGain_ = 1.0f; // squared levels; gain
    float meanSquare_ = 0.0f, rmsCoef_ = 0.0f, gain_ = 1.0f, attackStep_ = 0.0f, releaseFactor_ = 1.0f;
    int confirm_ = 0, confirmSamples_ = 0, hold_ = 0, holdSamples_ = 0;
    bool open_ = false;
};

// The broadcast EQ after the dynamics: body, low-mid, two narrow room-resonance cuts,
// presence and air, per channel. A parameter change glides (~20 ms; frequencies on a log
// scale) and the coefficients follow every kStep samples, so sweeping a deep, narrow cut
// or typing a new frequency does not click.
class BroadcastEq
{
public:
    static constexpr int kBands = 6, kStep = 16;
    static constexpr double kResonanceQ = 12.0;
    void prepare(double fs, int numChannels);
    void setParams(const VoiceStripParams& p) noexcept; // the targets
    // Call once per sample frame, before process() for each channel.
    void tick() noexcept
    {
        if (moving_ && ++count_ >= kStep) glide();
    }
    float process(int channel, float x) noexcept
    {
        auto& b = bands_[static_cast<std::size_t>(channel)];
        for (auto& f : b) x = f.process(x);
        return x;
    }
    // The bands for a parameter set, for responses (tests, displays).
    static std::array<Biquad, kBands> design(double fs, const VoiceStripParams& p);

private:
    // bodyHz, bodyDb, lowMidHz, lowMidDb, res1Hz, res1Db, res2Hz, res2Db, presenceDb, airDb
    using Settings = std::array<float, 10>;
    static Settings settingsOf(const VoiceStripParams& p) noexcept;
    static std::array<Biquad, kBands> design(double fs, const Settings& s);
    void glide() noexcept;
    void apply() noexcept;

    double fs_ = 48000.0;
    int channels_ = 1, count_ = 0;
    bool moving_ = false, primed_ = false;
    float glideCoef_ = 1.0f;
    Settings target_ = settingsOf(VoiceStripParams{}), current_ = target_;
    std::array<std::array<Biquad, kBands>, 2> bands_{};
};

class VoiceStrip
{
public:
    void prepare(double sampleRate, int numChannels);
    void setParams(const VoiceStripParams& p) noexcept
    {
        params_ = p;
        eq_.setParams(p);
    }
    void process(float* const* channels, int numSamples) noexcept;
    int latencySamples() const noexcept;
    float gainReductionDb() const noexcept { return grDb_; } // compressor, for metering
    float expanderGain() const noexcept { return expander_; } // voice-band expander, for metering
    // Response of the low cut and the EQ (no dynamics), for tests and displays.
    static double eqResponseDb(double sampleRate, const VoiceStripParams& p, double hz);
    // The expander's look-ahead: its gain is applied this many samples after it was
    // measured (the Live denoiser's own delay; no extra latency): 5.3 ms at 48 kHz, enough
    // to open fully before a word; at 96 kHz only 2.7 ms, so onsets there open a little late.
    static constexpr int kGateLookahead = 256;
    float denoiseGain() const noexcept { return channels_.empty() ? 1.0f : channels_[0].denoiser.meanGain(); }

private:
    struct Channel
    {
        Biquad lowCut;
        Biquad splitLow[2], splitHigh[2]; // Linkwitz-Riley 4th order at 5 kHz (de-esser)
        Biquad warmthHp[2];                 // keeps the harmonics' slow envelope (sub-bass) out
        SpectralDenoiser denoiser;
    };

    double fs_ = 48000.0;
    VoiceStripParams params_;
    std::vector<Channel> channels_;
    VoiceGate gate_;
    BroadcastEq eq_;
    std::vector<float> gateDelay_; // gate gains, delayed to line up with the cleaned signal
    int gateDelayPos_ = 0, gateDelayApplied_ = -1, limHold_ = 0;
    std::unique_ptr<VoiceClean> studio_;
    float lowCutApplied_ = -1.0f;
    float expander_ = 1.0f;
    float sibilance_ = 0.0f, voiceLevel_ = 0.0f, level_ = 0.0f, compGain_ = 1.0f, limiter_ = 0.0f, grDb_ = 0.0f;
};

} // namespace ezm::fx
