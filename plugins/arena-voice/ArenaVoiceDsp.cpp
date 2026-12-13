// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#include "ArenaVoiceDsp.h"

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdlib>
#include <numbers>

namespace ezm::fx {

namespace {

constexpr double kPi = std::numbers::pi;

unsigned nextPow2(unsigned n)
{
    unsigned p = 1;
    while (p < n) p <<= 1;
    return p;
}

float dbToGain(float db) { return std::pow(10.0f, db / 20.0f); }

// Level-match gain before the first words have been measured: about what the defaults need.
constexpr float kInitialMatchGain = 0.35f;

// The tone constants below were matched (third-octave bands, 63 Hz - 16 kHz, within
// ~4 dB, 2.3 dB rms) to a recording of the DEFQON.1 announcer voice, with a real mic voice
// through Voice Strip and this effect; the stereo doubling to its width (L/R correlation
// ~0.55, side/mid ~-5.5 dB).
#ifdef EZM_TUNE // tuning builds: constants overridable from the environment
double tune(const char* name, double fallback) { const char* v = std::getenv(name); return v ? std::atof(v) : fallback; }
#define TUNE(name, value) tune(#name, value)
#else
#define TUNE(name, value) (value)
#endif

} // namespace

// --- Biquad (RBJ cookbook) ----------------------------------------------------------

namespace {
struct Coeffs { double b0, b1, b2, a0, a1, a2; };
} // namespace

Biquad Biquad::fromCoeffs(double b0, double b1, double b2, double a0, double a1, double a2)
{
    Biquad bq;
    bq.b0 = static_cast<float>(b0 / a0);
    bq.b1 = static_cast<float>(b1 / a0);
    bq.b2 = static_cast<float>(b2 / a0);
    bq.a1 = static_cast<float>(a1 / a0);
    bq.a2 = static_cast<float>(a2 / a0);
    return bq;
}

double Biquad::magnitudeDb(double fs, double hz) const noexcept
{
    const std::complex<double> z1i = std::polar(1.0, -2 * kPi * hz / fs), z2i = z1i * z1i;
    const auto h = (double(b0) + double(b1) * z1i + double(b2) * z2i) / (1.0 + double(a1) * z1i + double(a2) * z2i);
    return 20 * std::log10(std::max(std::abs(h), 1e-12));
}

Biquad Biquad::highpass(double fs, double f, double q)
{
    const double w = 2 * kPi * f / fs, cw = std::cos(w), al = std::sin(w) / (2 * q);
    const Coeffs c{ (1 + cw) / 2, -(1 + cw), (1 + cw) / 2, 1 + al, -2 * cw, 1 - al };
    return fromCoeffs(c.b0, c.b1, c.b2, c.a0, c.a1, c.a2);
}

Biquad Biquad::lowpass(double fs, double f, double q)
{
    const double w = 2 * kPi * f / fs, cw = std::cos(w), al = std::sin(w) / (2 * q);
    const Coeffs c{ (1 - cw) / 2, 1 - cw, (1 - cw) / 2, 1 + al, -2 * cw, 1 - al };
    return fromCoeffs(c.b0, c.b1, c.b2, c.a0, c.a1, c.a2);
}

Biquad Biquad::peak(double fs, double f, double q, double gainDb)
{
    const double A = std::pow(10.0, gainDb / 40), w = 2 * kPi * f / fs, cw = std::cos(w), al = std::sin(w) / (2 * q);
    const Coeffs c{ 1 + al * A, -2 * cw, 1 - al * A, 1 + al / A, -2 * cw, 1 - al / A };
    return fromCoeffs(c.b0, c.b1, c.b2, c.a0, c.a1, c.a2);
}

Biquad Biquad::lowShelf(double fs, double f, double gainDb)
{
    const double A = std::pow(10.0, gainDb / 40), w = 2 * kPi * f / fs, cw = std::cos(w);
    const double al = std::sin(w) / 2 * std::sqrt(2.0), sA = 2 * std::sqrt(A) * al;
    const Coeffs c{ A * ((A + 1) - (A - 1) * cw + sA), 2 * A * ((A - 1) - (A + 1) * cw), A * ((A + 1) - (A - 1) * cw - sA),
                    (A + 1) + (A - 1) * cw + sA, -2 * ((A - 1) + (A + 1) * cw), (A + 1) + (A - 1) * cw - sA };
    return fromCoeffs(c.b0, c.b1, c.b2, c.a0, c.a1, c.a2);
}

Biquad Biquad::highShelf(double fs, double f, double gainDb)
{
    const double A = std::pow(10.0, gainDb / 40), w = 2 * kPi * f / fs, cw = std::cos(w);
    const double al = std::sin(w) / 2 * std::sqrt(2.0), sA = 2 * std::sqrt(A) * al;
    const Coeffs c{ A * ((A + 1) + (A - 1) * cw + sA), -2 * A * ((A - 1) + (A + 1) * cw), A * ((A + 1) + (A - 1) * cw - sA),
                    (A + 1) - (A - 1) * cw + sA, 2 * ((A - 1) - (A + 1) * cw), (A + 1) - (A - 1) * cw - sA };
    return fromCoeffs(c.b0, c.b1, c.b2, c.a0, c.a1, c.a2);
}

// --- PitchShifter --------------------------------------------------------------------

void PitchShifter::prepare(double fs, double windowMs)
{
    window_ = static_cast<float>(fs * windowMs / 1000.0);
    corrLength_ = static_cast<int>(fs * 0.020); // compare 20 ms (a low voice period fits)
    search_ = static_cast<int>(fs * 0.020);     // one period of a 50 Hz voice
    minDelay_ = corrLength_ + 4;                // the heads only ever read the past
    buffer_.assign(nextPow2(static_cast<unsigned>(minDelay_ + search_ + window_ + corrLength_ + 16)), 0.0f);
    mask_ = static_cast<unsigned>(buffer_.size() - 1);
    reset();
}

void PitchShifter::reset() noexcept
{
    std::fill(buffer_.begin(), buffer_.end(), 0.0f);
    write_ = 0;
    heads_[0] = { 0.0f, static_cast<float>(minDelay_) };
    heads_[1] = { 0.5f, static_cast<float>(minDelay_) };
}

float PitchShifter::read(float position) const noexcept
{
    const float base = std::floor(position);
    const float frac = position - base;
    const auto i = static_cast<unsigned>(static_cast<long long>(base)) & mask_;
    return buffer_[i] + (buffer_[(i + 1) & mask_] - buffer_[i]) * frac;
}

void PitchShifter::respawn(Head& head, const Head& other) noexcept
{
    // Both heads advance through the input at `ratio_` samples per output sample, so the
    // other head's next corrLength_ samples are already known: read position
    // now - delay + k * ratio. Pick the new head's start delay (within search_) whose
    // samples line up best with them.
    const float now = static_cast<float>(write_);
    const float otherStart = now - (other.base + other.phase * window_);
    const float headOffset = head.phase * window_; // the phase has just wrapped past 0
    struct Match { float dot, energy; };
    auto match = [&](int candidate, int step) {
        const float start = now - (static_cast<float>(candidate) + headOffset);
        Match m{ 0.0f, 1e-12f };
        for (int k = 0; k < corrLength_; k += step) {
            const float t = static_cast<float>(k) * ratio_;
            const float c = read(start + t);
            m.dot += c * read(otherStart + t);
            m.energy += c * c;
        }
        return m;
    };
    auto score = [](const Match& m) { return m.dot / std::sqrt(m.energy); };

    // Coarse search on every 4th candidate (and sample), then refine around the best.
    int best = minDelay_;
    float bestScore = -1e30f;
    for (int d = minDelay_; d <= minDelay_ + search_; d += 4)
        if (const float sc = score(match(d, 4)); sc > bestScore) { bestScore = sc; best = d; }
    const int lo = std::max(minDelay_, best - 4), hi = std::min(minDelay_ + search_, best + 4);
    bestScore = -1e30f;
    Match bestMatch{ 0.0f, 1e-12f };
    for (int d = lo; d <= hi; ++d)
        if (const Match m = match(d, 1); score(m) > bestScore) { bestScore = score(m); best = d; bestMatch = m; }
    head.base = static_cast<float>(best);

    // How alike the two heads are decides the crossfade law (see process()).
    float otherEnergy = 1e-12f;
    for (int k = 0; k < corrLength_; ++k) {
        const float o = read(otherStart + static_cast<float>(k) * ratio_);
        otherEnergy += o * o;
    }
    // The best of ~200 candidates correlates ~0.2 even on pure noise: remove that bias.
    const float measured = bestMatch.dot / std::sqrt(bestMatch.energy * otherEnergy);
    rho_ = std::clamp((measured - 0.2f) / 0.8f, 0.0f, 1.0f);
}

float PitchShifter::process(float x) noexcept
{
    buffer_[write_ & mask_] = x;
    // A growing delay lowers the pitch: (1 - ratio) samples per sample over the sweep.
    const float step = (1.0f - ratio_) / window_;
    float sum = 0.0f, w[2];
    for (int h = 0; h < 2; ++h) {
        Head& head = heads_[h];
        head.phase += step;
        if (head.phase >= 1.0f) {
            head.phase -= 1.0f;
            respawn(head, heads_[1 - h]); // this head is silent now (gain ~0): realign it
        }
        const float g = std::sin(static_cast<float>(kPi) * head.phase);
        w[h] = g * g; // w[0] + w[1] == 1
        sum += read(static_cast<float>(write_) - (head.base + head.phase * window_)) * w[h];
    }
    ++write_;
    // Constant power for any correlation: E|w0 a + w1 b|^2 = w0^2 + w1^2 + 2 rho w0 w1.
    return sum / std::sqrt(w[0] * w[0] + w[1] * w[1] + 2.0f * rho_ * w[0] * w[1]);
}

// --- ArenaVoice ----------------------------------------------------------------------

void ArenaVoice::Delay::prepare(int maxSamples)
{
    data.assign(nextPow2(static_cast<unsigned>(maxSamples) + 4), 0.0f);
    mask = static_cast<unsigned>(data.size() - 1);
    pos = 0;
}

float ArenaVoice::Delay::tap(float delay) const noexcept
{
    const float p = static_cast<float>(pos) - 1.0f - delay;
    const float base = std::floor(p);
    const float frac = p - base;
    const auto i = static_cast<unsigned>(static_cast<long long>(base)) & mask;
    return data[i] + (data[(i + 1) & mask] - data[i]) * frac;
}

float ArenaVoice::Comb::process(float x, float feedback, float damp) noexcept
{
    const float out = data[pos];
    store = out * (1.0f - damp) + store * damp;
    data[pos] = x + store * feedback;
    if (++pos >= data.size()) pos = 0;
    return out;
}

float ArenaVoice::Allpass::process(float x) noexcept
{
    const float buffered = data[pos];
    const float out = buffered - x;
    data[pos] = x + buffered * 0.5f;
    if (++pos >= data.size()) pos = 0;
    return out;
}

void ArenaVoice::prepare(double sampleRate, int)
{
    fs_ = sampleRate;
    inputHp_ = Biquad::highpass(fs_, 80.0);
    main_.prepare(fs_, 45.0);
    sub_.prepare(fs_, 60.0);
    subLp_ = Biquad::lowpass(fs_, 900.0);
    eqLow_ = Biquad::lowShelf(fs_, TUNE(lowHz, 90.0), TUNE(lowDb, 2.0));        // chest
    eqMud_ = Biquad::peak(fs_, TUNE(mudHz, 420.0), 1.0, TUNE(mudDb, -5.0));                   // boxiness out
    eqPresence_ = Biquad::peak(fs_, TUNE(presHz, 2800.0), 0.9, TUNE(presDb, 3.5)); // intelligibility over a PA
    eqAir_ = Biquad::highShelf(fs_, TUNE(airHz, 6000.0), TUNE(airDb, 5.0));
    eqSibilance_ = Biquad::peak(fs_, TUNE(sibHz, 8500.0), TUNE(sibQ, 1.4), TUNE(sibDb, -7.0)); // tames the s-band
    // Rumble filter: 6th-order Butterworth high-pass. The sub-octave of a pitched-down voice
    // reaches ~25 Hz, which speakers and headphones turn into a hum; the reference voice has
    // its depth at 40-80 Hz and almost nothing below 30 Hz.
    const double rumbleHz = TUNE(rumbleHz, 40.0);
    rumble_[0] = Biquad::highpass(fs_, rumbleHz, 0.5176);
    rumble_[1] = Biquad::highpass(fs_, rumbleHz, 0.7071);
    rumble_[2] = Biquad::highpass(fs_, rumbleHz, 1.9319);
    exciterIn_ = Biquad::highpass(fs_, TUNE(exInHz, 2500.0));
    exciterOut_ = Biquad::highpass(fs_, TUNE(exOutHz, 6000.0));
    exciterAmount_ = static_cast<float>(TUNE(exAmt, 0.5));
    exciterDrive_ = static_cast<float>(TUNE(exDrive, 6.0));
    subBoost_ = static_cast<float>(TUNE(subBoost, 1.4));
    doublerAmount_ = static_cast<float>(TUNE(dblA, 0.45));
    doublerCross_ = static_cast<float>(TUNE(dblB, 0.25));
    airIn_ = Biquad::highpass(fs_, TUNE(hfHz, 4500.0));
    airIn2_ = Biquad::highpass(fs_, TUNE(hfHz, 4500.0));
    airAmount_ = static_cast<float>(TUNE(hfAmt, 1.6));
    airDelay_.prepare(static_cast<int>(fs_ * 0.05));
    airDelaySamples_ = static_cast<float>(fs_ * TUNE(hfDelayMs, 15.0) / 1000.0);
    decimate_ = std::max(1, static_cast<int>(std::lround(fs_ / 6000.0)));
    pitchRate_ = fs_ / decimate_;
    pitchLp1_ = Biquad::lowpass(fs_, 900.0, 0.5412); // 4th order before decimation
    pitchLp2_ = Biquad::lowpass(fs_, 900.0, 1.3066);
    pitchBuf_.assign(1024, 0.0f);
    doubler_.prepare(static_cast<int>(fs_ * 0.05));
    echoL_.prepare(static_cast<int>(fs_ * 0.6));
    echoR_.prepare(static_cast<int>(fs_ * 0.6));
    echoToneL_ = Biquad::lowpass(fs_, 3500.0);
    echoToneR_ = Biquad::lowpass(fs_, 3500.0);
    preDelay_.prepare(static_cast<int>(fs_ * 0.06));

    // Freeverb tunings (at 44.1 kHz), scaled to the sample rate; right channel spread 23.
    const int combs[8] = { 1116, 1188, 1277, 1356, 1422, 1491, 1557, 1617 };
    const int allpasses[4] = { 556, 441, 341, 225 };
    const double scale = fs_ / 44100.0;
    for (int i = 0; i < 8; ++i) {
        combsL_[i].data.assign(static_cast<std::size_t>(combs[i] * scale), 0.0f);
        combsR_[i].data.assign(static_cast<std::size_t>((combs[i] + 23) * scale), 0.0f);
    }
    for (int i = 0; i < 4; ++i) {
        allpassL_[i].data.assign(static_cast<std::size_t>(allpasses[i] * scale), 0.0f);
        allpassR_[i].data.assign(static_cast<std::size_t>((allpasses[i] + 23) * scale), 0.0f);
    }
    reset();
}

void ArenaVoice::reset() noexcept
{
    for (auto* b : { &inputHp_, &subLp_, &eqLow_, &eqMud_, &eqPresence_, &eqAir_, &exciterIn_, &exciterOut_, &airIn_, &airIn2_, &rumble_[0], &rumble_[1], &rumble_[2], &eqSibilance_, &echoToneL_, &echoToneR_ }) b->reset();
    main_.reset();
    sub_.reset();
    for (auto* d : { &doubler_, &echoL_, &echoR_, &preDelay_, &airDelay_ }) std::fill(d->data.begin(), d->data.end(), 0.0f);
    for (auto& c : combsL_) { std::fill(c.data.begin(), c.data.end(), 0.0f); c.store = 0; }
    for (auto& c : combsR_) { std::fill(c.data.begin(), c.data.end(), 0.0f); c.store = 0; }
    for (auto& a : allpassL_) std::fill(a.data.begin(), a.data.end(), 0.0f);
    for (auto& a : allpassR_) std::fill(a.data.begin(), a.data.end(), 0.0f);
    envelope_ = echoFbL_ = echoFbR_ = lfo_ = 0.0f;
    inPower_ = wetPower_ = voiceEnv_ = duckDb_ = 0.0f;
    pitchLp1_.reset();
    pitchLp2_.reset();
    std::fill(pitchBuf_.begin(), pitchBuf_.end(), 0.0f);
    pitchPos_ = 0;
    decimCount_ = hopCount_ = 0;
    logF0_ = std::log(105.0f);
    pitchLocked_ = false;
    firstCount_ = 0;
    semitones_ = params_.autoDepth ? 12.0f * std::log2(std::clamp(params_.targetHz, 40.0f, 200.0f) / 105.0f) : params_.semitones;
    matchGain_ = kInitialMatchGain;
}

void ArenaVoice::analysePitch() noexcept
{
    // Normalised autocorrelation over the last 40 ms, lags for 55..400 Hz. A frame counts
    // when it is loud enough and clearly periodic. The search runs from short to long
    // lags and keeps the first maximum, so a whole-period multiple never wins a tie.
    const int window = static_cast<int>(pitchRate_ * 0.04);
    const int minLag = static_cast<int>(pitchRate_ / 400.0), maxLag = static_cast<int>(pitchRate_ / 55.0);
    const unsigned end = pitchPos_;
    auto at = [&](int back) { return pitchBuf_[(end - 1u - static_cast<unsigned>(back)) & 1023u]; };
    double e0 = 0.0;
    for (int i = 0; i < window; ++i) e0 += static_cast<double>(at(i)) * at(i);
    if (std::sqrt(e0 / window) < pitchGate_ * 0.25 || e0 < 1e-12) return;
    auto corr = [&](int lag) {
        double r = 0.0, e1 = 0.0;
        for (int i = 0; i < window; ++i) {
            r += static_cast<double>(at(i)) * at(i + lag);
            e1 += static_cast<double>(at(i + lag)) * at(i + lag);
        }
        return r / std::sqrt(e0 * e1 + 1e-20);
    };
    double best = 0.0;
    int bestLag = 0;
    for (int lag = minLag; lag <= maxLag; ++lag)
        if (const double c = corr(lag); c > best) {
            best = c;
            bestLag = lag;
        }
    if (best < 0.6 || bestLag == 0) return;
    const float f0 = static_cast<float>(pitchRate_ / bestLag);
    const float lf = std::log(std::clamp(f0, 60.0f, 260.0f));
    if (!pitchLocked_) {
        // Lock on the median of the first 8 voiced frames: one octave error cannot set the register.
        firstEstimates_[firstCount_++] = lf;
        if (firstCount_ < static_cast<int>(std::size(firstEstimates_))) return;
        std::sort(std::begin(firstEstimates_), std::end(firstEstimates_));
        logF0_ = 0.5f * (firstEstimates_[3] + firstEstimates_[4]);
        pitchLocked_ = true;
        return;
    }
    // Follow the average over ~0.5 s of voiced frames; a frame far off (octave error, a
    // squeak) moves it at most a semitone.
    constexpr float kSemitone = 0.0578f; // ln(2) / 12
    logF0_ += 0.04f * std::clamp(lf - logF0_, -kSemitone * 25.0f, kSemitone * 25.0f);
}

float ArenaVoice::levelMatchDb() const noexcept
{
    return 20.0f * std::log10(std::max(matchGain_, 1e-6f));
}

void ArenaVoice::process(const float* in, float* outL, float* outR, int numSamples) noexcept
{
    const auto& p = params_;
    // Depth: manual, or the shift that puts the voice's tracked pitch on the target. The
    // tracker follows the average over ~0.5 s and the shift glides over ~0.3 s, so the
    // intonation of each word is kept; only the register moves.
    const float wanted = p.autoDepth
        ? std::clamp(12.0f * std::log2(std::clamp(p.targetHz, 40.0f, 200.0f) / trackedPitchHz()), -12.0f, 0.0f)
        : std::clamp(p.semitones, -24.0f, 12.0f);
    const float glide = 1.0f - std::exp(-static_cast<float>(numSamples) / static_cast<float>(fs_ * 0.3));
    semitones_ += glide * (wanted - semitones_);
    const float ratio = std::pow(2.0f, semitones_ / 12.0f);
    main_.setRatio(ratio);
    sub_.setRatio(ratio * 0.5f); // an octave below the main voice
    // Frames quieter than a third of the voice's usual level are not analysed (breath, noise).
    pitchGate_ = std::sqrt(std::max(inPower_, 1e-12f)) * 0.33f;
    const float drive = 1.0f + 7.0f * std::clamp(p.grit, 0.0f, 1.0f);
    const float driveNorm = 1.0f / std::tanh(drive);
    const float subGain = std::clamp(p.sub, 0.0f, 1.0f);
    const float echoAmt = std::clamp(p.echo, 0.0f, 1.0f);
    const float space = std::clamp(p.space, 0.0f, 1.0f);
    const float mix = std::clamp(p.mix, 0.0f, 1.0f);
    const float outGain = dbToGain(p.outputDb);
    const float attack = std::exp(-1.0f / static_cast<float>(fs_ * 0.004));
    const float release = std::exp(-1.0f / static_cast<float>(fs_ * 0.15));
    const float lfoStep = static_cast<float>(2 * kPi * 0.35 / fs_);
    // Reverb length follows the amount: ~1 s at 0 up to ~3 s at 1 (was 2-3.5 s).
    const float roomFeedback = 0.70f + 0.17f * space;
    // Level matching: power averages over ~2 s of speech; the gain glides over ~80 ms.
    const auto powerCoef = static_cast<float>(1.0 - std::exp(-1.0 / (fs_ * 2.0)));
    const auto gainCoef = static_cast<float>(1.0 - std::exp(-1.0 / (fs_ * 0.08)));
    // Ducking: follows the voice within 10 ms, lets go over 200 ms.
    const float duckAttack = std::exp(-1.0f / static_cast<float>(fs_ * 0.010));
    const float duckRelease = std::exp(-1.0f / static_cast<float>(fs_ * 0.200));
    constexpr float kActive = 0.003f; // -50 dBFS: below this the input counts as silence
    constexpr float kMaxDuckDb = 10.0f;
    const auto echoL = static_cast<float>(fs_ * 0.375), echoR = static_cast<float>(fs_ * 0.5);
    const auto preDelay = static_cast<float>(fs_ * 0.045);

    for (int i = 0; i < numSamples; ++i) {
        const float dry = in[i];
        const float x = inputHp_.process(dry);

        // Pitch tracking input (auto depth): low-passed, decimated to ~6 kHz.
        {
            const float lp = pitchLp2_.process(pitchLp1_.process(dry));
            if (++decimCount_ >= decimate_) {
                decimCount_ = 0;
                pitchBuf_[pitchPos_++ & 1023u] = lp;
                if (++hopCount_ >= static_cast<int>(pitchRate_ * 0.02)) { // every 20 ms
                    hopCount_ = 0;
                    if (p.autoDepth) analysePitch();
                }
            }
        }

        // Voice activity, for ducking and level matching.
        const float mag = std::abs(x);
        voiceEnv_ = mag > voiceEnv_ ? duckAttack * voiceEnv_ + (1 - duckAttack) * mag
                                    : duckRelease * voiceEnv_ + (1 - duckRelease) * mag;
        const bool active = voiceEnv_ > kActive;
        if (active) inPower_ += powerCoef * (dry * dry - inPower_); // the real input level, before any filter
        // Duck by up to 10 dB while the voice is at its usual level (relative to its own
        // average, so the mic gain does not matter).
        const float typical = std::sqrt(std::max(inPower_, 1e-12f)) * 1.41f; // ~ envelope of a typical word
        duckDb_ = kMaxDuckDb * std::clamp(voiceEnv_ / std::max(typical, kActive), 0.0f, 1.0f);
        const float duck = dbToGain(-duckDb_);

        // Pitch: main voice lowered, plus an octave-below layer for the "giant" body.
        float v = main_.process(x) + subLp_.process(sub_.process(x)) * subGain * subBoost_;
        // Air: the voice's own top octave (s, t, breath) unshifted. Pitching down moves the
        // whole spectrum down, leaving nothing above ~8 kHz; sibilants have no pitch to
        // shift, so their original keeps the voice crisp. Delayed by about the shifter's
        // average delay to stay with the shifted syllables.
        airDelay_.push(airIn2_.process(airIn_.process(x)));
        v += airAmount_ * airDelay_.tap(airDelaySamples_);

        // Grit, tone, then a fast compressor that keeps the voice in front.
        v = std::tanh(v * drive) * driveNorm;
        v = eqAir_.process(eqPresence_.process(eqMud_.process(eqLow_.process(v))));
        v = eqSibilance_.process(v);
        for (auto& f : rumble_) v = f.process(v);
        // Exciter: new harmonics above ~5 kHz from the upper voice band, for the crisp top of
        // a big-room announcer (a mic, and a voice pitched down, have little up there).
        const float band = exciterIn_.process(v);
        v += exciterAmount_ * exciterOut_.process(std::tanh(band * exciterDrive_) / exciterDrive_);
        const float level = std::abs(v);
        envelope_ = level > envelope_ ? attack * envelope_ + (1 - attack) * level : release * envelope_ + (1 - release) * level;
        const float envDb = 20.0f * std::log10(envelope_ + 1e-9f);
        const float overDb = std::max(0.0f, envDb + 20.0f); // threshold -20 dBFS, ratio 4:1
        v *= dbToGain(-overDb * 0.75f + 6.0f);

        // Stereo doubling: two slowly modulated short delays, one per side.
        doubler_.push(v);
        lfo_ += lfoStep;
        if (lfo_ > static_cast<float>(2 * kPi)) lfo_ -= static_cast<float>(2 * kPi);
        const float dL = doubler_.tap(static_cast<float>(fs_ * (0.012 + 0.0015 * std::sin(lfo_))));
        const float dR = doubler_.tap(static_cast<float>(fs_ * (0.017 + 0.0015 * std::cos(lfo_))));
        // Each side gets its own double and a little of the other's inverted: wide like the
        // reference, while the voice itself stays in the centre (mono-safe).
        float l = v + doublerAmount_ * dL - doublerCross_ * dR;
        float r = v + doublerAmount_ * dR - doublerCross_ * dL;

        // Echo: dotted-feel left/right repeats, darkened each round.
        echoL_.push(v + echoFbR_ * 0.45f);
        echoR_.push(v + echoFbL_ * 0.45f);
        echoFbL_ = echoToneL_.process(echoL_.tap(echoL));
        echoFbR_ = echoToneR_.process(echoR_.tap(echoR));
        l += echoAmt * 0.6f * echoFbL_ * duck;
        r += echoAmt * 0.6f * echoFbR_ * duck;

        // Arena reverb (Freeverb topology) behind a short pre-delay.
        preDelay_.push((l + r) * 0.5f);
        const float send = preDelay_.tap(preDelay) * 0.03f;
        float wl = 0.0f, wr = 0.0f;
        for (int c = 0; c < 8; ++c) {
            wl += combsL_[c].process(send, roomFeedback, 0.25f);
            wr += combsR_[c].process(send, roomFeedback, 0.25f);
        }
        for (int a = 0; a < 4; ++a) {
            wl = allpassL_[a].process(wl);
            wr = allpassR_[a].process(wr);
        }
        l += space * 1.2f * wl * duck;
        r += space * 1.2f * wr * duck;

        // Level matching: the effect as loud as the input while the voice speaks
        // (feed-forward: input power against effect power, both measured before this gain).
        if (active) wetPower_ += powerCoef * (0.5f * (l * l + r * r) - wetPower_);
        if (inPower_ > 1e-10f && wetPower_ > 1e-10f) {
            const float target = std::clamp(std::sqrt(inPower_ / wetPower_), 0.0625f, 2.0f); // -24 .. +6 dB
            matchGain_ += gainCoef * (target - matchGain_);
        }
        l *= matchGain_;
        r *= matchGain_;

        // Mix, output gain, and a soft ceiling so nothing hard-clips.
        const float ol = (dry * (1.0f - mix) + l * mix) * outGain;
        const float orr = (dry * (1.0f - mix) + r * mix) * outGain;
        outL[i] = std::tanh(ol * 0.9f) / 0.9f;
        outR[i] = std::tanh(orr * 0.9f) / 0.9f;
    }
}

} // namespace ezm::fx
