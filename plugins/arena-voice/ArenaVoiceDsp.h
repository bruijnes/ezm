// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#pragma once

#include <cmath>
#include <cstdint>
#include <vector>

// "Arena voice": the big, deep festival-announcer sound of hardstyle event trailers.
// Pure C++ DSP, no framework: pitch down + sub octave, the voice's own unshifted top
// octave (crisp consonants), saturation, EQ and exciter, compression, stereo doubling,
// echo and a large reverb. Mono in, stereo out. Realtime-safe after
// prepare().
//
// Two things keep it usable live: the output is level-matched to the input (the effect
// adds character, not loudness; Output trims from there), and echo and reverb duck while
// the voice speaks and bloom in the pauses, so the words stay clear.
namespace ezm::fx {

struct ArenaVoiceParams
{
    bool autoDepth = true;   // follow the voice: shift so its average pitch lands on targetHz
    float targetHz = 66.0f;  // auto depth target (the DEFQON.1 announcer: ~66 Hz)
    float semitones = -8.0f; // manual pitch shift (-12 .. 0); -8: a ~105 Hz voice lands near 66 Hz
    float sub = 0.35f;       // octave-down layer (0 .. 1)
    float grit = 0.4f;       // saturation (0 .. 1)
    float echo = 0.1f;       // echo amount (0 .. 1)
    float space = 0.15f;     // reverb amount and length (0 .. 1)
    float mix = 1.0f;        // dry/wet (0 .. 1)
    float outputDb = 0.0f;   // output gain, relative to the input level (0 dB: as loud as the input)
};

class Biquad
{
public:
    static Biquad highpass(double fs, double f, double q = 0.707);
    static Biquad lowpass(double fs, double f, double q = 0.707);
    static Biquad peak(double fs, double f, double q, double gainDb);
    static Biquad lowShelf(double fs, double f, double gainDb);
    static Biquad highShelf(double fs, double f, double gainDb);

    float process(float x) noexcept
    {
        const float y = b0 * x + z1;
        z1 = b1 * x - a1 * y + z2;
        z2 = b2 * x - a2 * y;
        return y;
    }
    void reset() noexcept { z1 = z2 = 0.0f; }
    // Takes another filter's coefficients and keeps this one's state: a parameter change
    // while audio runs then does not restart the filter from zero (no click).
    void setCoefficients(const Biquad& o) noexcept { b0 = o.b0; b1 = o.b1; b2 = o.b2; a1 = o.a1; a2 = o.a2; }
    double magnitudeDb(double fs, double hz) const noexcept; // frequency response, for tests

private:
    static Biquad fromCoeffs(double b0, double b1, double b2, double a0, double a1, double a2);
    float b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0, z1 = 0, z2 = 0;
};

// Two-head delay-line pitch shifter (downward, ratio <= 1): two read heads sweep through a
// short window, crossfaded with complementary sin^2 windows. Plain heads restart at fixed
// moments, and where their waveforms are out of phase they cancel: an audible volume
// "flutter" at the head rate (~11 Hz at -5 semitones). Here each head that restarts
// searches, within one pitch period, the start point whose signal best matches the other
// head (normalised cross-correlation), so the crossfade adds in phase (as in SOLA / the
// classic "de-glitch" shifters). Noise and breath have nothing to align, so the crossfade
// law follows the measured correlation rho: amplitude-complementary for rho = 1,
// power-complementary for rho = 0, keeping the level steady either way.
class PitchShifter
{
public:
    void prepare(double fs, double windowMs);
    void setRatio(float ratio) noexcept { ratio_ = ratio < 0.25f ? 0.25f : (ratio > 1.0f ? 1.0f : ratio); }
    float process(float x) noexcept;
    void reset() noexcept;

private:
    struct Head
    {
        float phase = 0.0f; // 0..1 through the sweep
        float base = 0.0f;  // delay at phase 0, in samples
    };

    float read(float position) const noexcept; // absolute (fractional) sample position
    void respawn(Head& head, const Head& other) noexcept;

    std::vector<float> buffer_;
    unsigned mask_ = 0;
    std::uint64_t write_ = 0;
    float window_ = 1.0f; // sweep length, samples
    float ratio_ = 1.0f;
    int corrLength_ = 0;  // samples compared when aligning
    int minDelay_ = 0;
    int search_ = 0;      // alignment search range (>= longest voice period)
    float rho_ = 1.0f;    // correlation between the two heads since the last respawn
    Head heads_[2];
};

class ArenaVoice
{
public:
    void prepare(double sampleRate, int maxBlockSize);
    void setParams(const ArenaVoiceParams& p) noexcept { params_ = p; }
    void reset() noexcept;
    // `in` may alias outL.
    void process(const float* in, float* outL, float* outR, int numSamples) noexcept;
    int latencySamples() const noexcept { return 0; } // the shifter's delay is part of the effect

    // For tests and meters: the shift in use (semitones) and the voice's tracked pitch (Hz).
    float currentSemitones() const noexcept { return semitones_; }
    float trackedPitchHz() const noexcept { return std::exp(logF0_); }
    // For tests and meters: current level-match gain and echo/reverb ducking, in dB.
    float levelMatchDb() const noexcept;
    float duckDb() const noexcept { return duckDb_; }

private:
    struct Delay
    {
        std::vector<float> data;
        unsigned mask = 0, pos = 0;
        void prepare(int maxSamples);
        void push(float x) noexcept { data[pos++ & mask] = x; }
        float tap(float delay) const noexcept; // samples, fractional
    };
    struct Comb
    {
        std::vector<float> data;
        std::size_t pos = 0;
        float store = 0.0f;
        float process(float x, float feedback, float damp) noexcept;
    };
    struct Allpass
    {
        std::vector<float> data;
        std::size_t pos = 0;
        float process(float x) noexcept;
    };

    double fs_ = 48000.0;
    ArenaVoiceParams params_;

    Biquad inputHp_;
    PitchShifter main_, sub_;
    Biquad eqLow_, eqMud_, eqPresence_, eqAir_, subLp_;
    Biquad exciterIn_, exciterOut_;
    Biquad rumble_[3];
    Biquad eqSibilance_;
    float exciterAmount_ = 0.0f, exciterDrive_ = 4.0f, subBoost_ = 0.8f;
    float doublerAmount_ = 0.45f, doublerCross_ = 0.0f;
    Biquad airIn_, airIn2_;
    float airAmount_ = 0.0f, airDelaySamples_ = 0.0f;
    float envelope_ = 0.0f;
    Delay doubler_, echoL_, echoR_;
    float echoFbL_ = 0.0f, echoFbR_ = 0.0f;
    Biquad echoToneL_, echoToneR_;
    float lfo_ = 0.0f;
    Comb combsL_[8], combsR_[8];
    Allpass allpassL_[4], allpassR_[4];
    Delay preDelay_;
    Delay airDelay_;

    // Auto depth: a light pitch tracker on the input, decimated to fs/8.
    void analysePitch() noexcept;
    Biquad pitchLp1_, pitchLp2_;
    std::vector<float> pitchBuf_; // decimated input, circular
    unsigned pitchPos_ = 0;
    int decimate_ = 8, decimCount_ = 0, hopCount_ = 0;
    double pitchRate_ = 6000.0;
    float logF0_ = 4.6539f;  // ln(105 Hz): a typical male voice until measured
    bool pitchLocked_ = false;
    float firstEstimates_[8] = {};
    int firstCount_ = 0;
    float semitones_ = -8.0f; // shift in use, glides towards its target
    float pitchGate_ = 0.0f;  // set per block: decimated level below which frames are not analysed

    // Level matching: smoothed input and effect power while the voice is active.
    float inPower_ = 0.0f, wetPower_ = 0.0f;
    float matchGain_ = 1.0f; // smoothed gain applied to the effect
    // Ducking of echo and reverb returns.
    float voiceEnv_ = 0.0f;  // fast envelope of the input
    float duckDb_ = 0.0f;
};

} // namespace ezm::fx
