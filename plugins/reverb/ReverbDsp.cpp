// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#include "ReverbDsp.h"

#include <algorithm>
#include <cmath>
#include <complex>
#include <numbers>

namespace ezm::fx {

namespace {

// Line lengths at size 1 (ms): spread over 40 .. 125 ms, no two in a simple ratio.
constexpr std::array<float, Reverb::kLines> kLineMs{ 41.3f, 44.9f, 48.7f, 52.1f, 56.9f, 60.7f, 65.3f, 70.1f,
                                                     75.7f, 81.1f, 87.4f, 93.7f, 100.9f, 108.3f, 116.6f, 125.3f };
// Input diffusers (Dattorro's lengths, in ms) and their gains.
constexpr std::array<float, 4> kDiffuserMs{ 4.77f, 3.59f, 12.73f, 9.31f };
constexpr std::array<float, 4> kDiffuserG{ 0.75f, 0.75f, 0.625f, 0.625f };

// Early reflections at size 1: time (ms) and gain, per side.
struct Tap { float ms, gain; };
constexpr std::array<Tap, 8> kEarlyL{ { { 6.1f, 0.84f }, { 13.7f, 0.72f }, { 19.3f, -0.63f }, { 27.1f, 0.55f },
                                        { 33.9f, -0.47f }, { 41.7f, 0.41f }, { 52.3f, -0.35f }, { 63.1f, 0.29f } } };
constexpr std::array<Tap, 8> kEarlyR{ { { 7.9f, 0.80f }, { 11.1f, -0.70f }, { 22.3f, 0.62f }, { 25.7f, -0.53f },
                                        { 36.1f, 0.46f }, { 45.3f, -0.40f }, { 49.9f, 0.34f }, { 67.7f, -0.30f } } };
constexpr float kMaxPreDelayMs = 100.0f;
constexpr float kMaxModMs = 0.4f;
constexpr float kMinScale = 0.2f;
constexpr float kMaxGlide = 0.03f; // samples of delay change per sample (a bend of at most ~50 cents)

// Sign of the Hadamard matrix entry (row, column): (-1)^popcount(row & column).
constexpr float hadamard(int row, int column)
{
    int bits = row & column, parity = 0;
    while (bits != 0) {
        parity ^= bits & 1;
        bits >>= 1;
    }
    return parity != 0 ? -1.0f : 1.0f;
}
// Rows used to feed the lines and to tap the left and right outputs: mutually orthogonal.
constexpr std::array<float, Reverb::kLines> signs(int row)
{
    std::array<float, Reverb::kLines> s{};
    for (int i = 0; i < Reverb::kLines; ++i) s[static_cast<std::size_t>(i)] = hadamard(row, i);
    return s;
}
constexpr auto kInSigns = signs(7), kLeftSigns = signs(11), kRightSigns = signs(13);

std::uint32_t powerOfTwoAtLeast(std::size_t n)
{
    std::uint32_t size = 1;
    while (size < n) size <<= 1;
    return size;
}

float scaleFor(float size)
{
    return kMinScale + (1.0f - kMinScale) * std::clamp(size, 0.0f, 1.0f);
}

float wetGain(const ReverbParams& p)
{
    return p.wetDb <= Reverb::kWetOffDb ? 0.0f : std::pow(10.0f, std::min(p.wetDb, 24.0f) / 20.0f);
}

// Moves `value` towards `target` by at most `step`.
float approach(float value, float target, float step) noexcept
{
    return value < target ? std::min(value + step, target) : std::max(value - step, target);
}

// One-pole glide that lands exactly on the target.
float smooth(float value, float target, float coef) noexcept
{
    const float next = value + (target - value) * coef;
    return std::abs(target - next) < 1e-6f ? target : next;
}

// In-place fast Walsh-Hadamard transform of 16 values, scaled to be orthonormal.
void hadamard16(float* v) noexcept
{
    for (int h = 1; h < 16; h <<= 1)
        for (int i = 0; i < 16; i += 2 * h)
            for (int j = i; j < i + h; ++j) {
                const float a = v[j], b = v[j + h];
                v[j] = a + b;
                v[j + h] = a - b;
            }
    for (int i = 0; i < 16; ++i) v[i] *= 0.25f;
}

} // namespace

void Reverb::prepare(double sampleRate)
{
    fs_ = sampleRate;
    const auto ms = [this](float m) { return static_cast<double>(m) * fs_ / 1000.0; };

    const auto preSize = static_cast<std::size_t>(ms(kMaxPreDelayMs + kEarlyR.back().ms + 2.0f)) + 8;
    preMask_ = powerOfTwoAtLeast(preSize) - 1;
    pre_.assign(preMask_ + 1, 0.0f);

    for (std::size_t i = 0; i < diffusers_.size(); ++i) {
        auto& d = diffusers_[i];
        d.delay = static_cast<std::uint32_t>(std::max(1.0, std::round(ms(kDiffuserMs[i]))));
        d.mask = powerOfTwoAtLeast(d.delay + 1) - 1;
        d.buffer.assign(d.mask + 1, 0.0f);
        d.g = kDiffuserG[i];
    }

    for (int i = 0; i < kLines; ++i) {
        auto& l = lines_[static_cast<std::size_t>(i)];
        l.baseSamples = static_cast<float>(ms(kLineMs[static_cast<std::size_t>(i)]));
        l.mask = powerOfTwoAtLeast(static_cast<std::size_t>(l.baseSamples + ms(2.0f * kMaxModMs)) + 8) - 1;
        l.buffer.assign(l.mask + 1, 0.0f);
        // LFO rates 0.11 .. 1.0 Hz, phases a golden angle apart.
        const double w = 2.0 * std::numbers::pi * 0.11 * std::pow(1.16, i) / fs_;
        l.lfoCos = static_cast<float>(std::cos(w));
        l.lfoSin = static_cast<float>(std::sin(w));
    }
    sizeStep_ = kMaxGlide / lines_.back().baseSamples;
    levelCoef_ = static_cast<float>(1.0 - std::exp(-1.0 / (0.015 * fs_)));
    controlCoef_ = static_cast<float>(1.0 - std::exp(-kStep / (0.05 * fs_)));
    prepared_ = true;
    reset();
    jumpToParams();
}

void Reverb::reset() noexcept
{
    std::fill(pre_.begin(), pre_.end(), 0.0f);
    preWrite_ = 0;
    lowCut_.reset();
    highCut_.reset();
    for (auto& d : diffusers_) {
        std::fill(d.buffer.begin(), d.buffer.end(), 0.0f);
        d.write = 0;
    }
    for (int i = 0; i < kLines; ++i) {
        auto& l = lines_[static_cast<std::size_t>(i)];
        std::fill(l.buffer.begin(), l.buffer.end(), 0.0f);
        l.write = 0;
        l.lpX = l.lpY = 0.0f;
        const double phase = 2.39996 * i;
        l.lfoC = static_cast<float>(std::cos(phase));
        l.lfoS = static_cast<float>(std::sin(phase));
    }
    count_ = 0;
}

void Reverb::jumpToParams() noexcept
{
    current_ = target_;
    sizeScale_ = scaleFor(target_.size);
    preDelay_ = static_cast<float>(std::clamp(target_.preDelayMs, 0.0f, kMaxPreDelayMs) * fs_ / 1000.0);
    wet_ = wetGain(target_);
    dry_ = target_.dry ? 1.0f : 0.0f;
    early_ = std::clamp(target_.early, 0.0f, 1.0f);
    width_ = std::clamp(target_.width, 0.0f, 1.0f);
    lowCutApplied_ = highCutApplied_ = 0.0f; // recompute
    control();
}

void Reverb::updateLineFilters() noexcept
{
    const float decay = std::clamp(current_.decayS, 0.1f, 30.0f);
    const float hf = std::clamp(current_.hfDecay, 0.05f, 1.0f);
    const double fc = std::clamp(static_cast<double>(current_.dampHz), 200.0, 0.45 * fs_);
    const double k = std::tan(std::numbers::pi * fc / fs_);
    const auto b = static_cast<float>(k / (1.0 + k));
    const auto a = static_cast<float>((1.0 - k) / (1.0 + k));
    float energy = 0.0f;
    for (auto& l : lines_) {
        const float delay = l.baseSamples * sizeScale_ + modDepth_; // mean length
        const float perSecond = -3.0f * delay / static_cast<float>(fs_);
        l.gDc = std::pow(10.0f, perSecond / decay);
        l.gHf = std::pow(10.0f, perSecond / (decay * hf));
        l.lpB = b;
        l.lpA = a;
        energy += l.gDc * l.gDc;
    }
    // A long decay sums more passes: its steady level rises with 1 / (1 - g^2). Half of
    // that (in dB) is taken back, so a long hall is somewhat louder than a small room at
    // the same wet level, but not 9 dB louder.
    const float meanSquare = energy / static_cast<float>(kLines);
    tankGain_ = 0.7f * std::pow(std::max(1.0f - meanSquare, 1e-4f), 0.25f);
}

void Reverb::control() noexcept
{
    auto glideLog = [this](float& value, float target) {
        const float lv = std::log(std::max(value, 1e-3f)), lt = std::log(std::max(target, 1e-3f));
        value = std::abs(lt - lv) < 1e-4f ? target : std::exp(lv + (lt - lv) * controlCoef_);
    };
    auto glide = [this](float& value, float target) { value = smooth(value, target, controlCoef_); };
    glideLog(current_.decayS, std::clamp(target_.decayS, 0.1f, 30.0f));
    glide(current_.hfDecay, std::clamp(target_.hfDecay, 0.05f, 1.0f));
    glideLog(current_.dampHz, target_.dampHz);
    glideLog(current_.lowCutHz, target_.lowCutHz);
    glideLog(current_.highCutHz, target_.highCutHz);
    glide(current_.modulation, std::clamp(target_.modulation, 0.0f, 1.0f));
    modDepth_ = current_.modulation * kMaxModMs * 0.001f * static_cast<float>(fs_);
    updateLineFilters();

    const float nyquistSafe = 0.45f * static_cast<float>(fs_);
    if (std::abs(current_.lowCutHz - lowCutApplied_) > 1e-3f * lowCutApplied_) {
        lowCutApplied_ = current_.lowCutHz;
        lowCut_.setCoefficients(Biquad::highpass(fs_, std::clamp(lowCutApplied_, 10.0f, nyquistSafe)));
    }
    if (std::abs(current_.highCutHz - highCutApplied_) > 1e-3f * highCutApplied_) {
        highCutApplied_ = current_.highCutHz;
        highCut_.setCoefficients(Biquad::lowpass(fs_, std::clamp(highCutApplied_, 200.0f, nyquistSafe)));
    }

    // Keep the LFOs on the unit circle.
    for (auto& l : lines_) {
        const float r = 1.0f / std::sqrt(l.lfoC * l.lfoC + l.lfoS * l.lfoS);
        l.lfoC *= r;
        l.lfoS *= r;
    }
}

float Reverb::readCubic(const Line& l, float delay) noexcept
{
    // Third-order Lagrange on taps delay-1 .. delay+2, used in its central interval
    // (fraction + 1 in [1, 2)), where its gain never exceeds 1: the loop stays stable.
    const auto whole = static_cast<std::uint32_t>(delay);
    const float d = 1.0f + (delay - static_cast<float>(whole));
    const float* buf = l.buffer.data();
    const std::uint32_t at = l.write - whole + 1; // the tap at delay - 1
    const float x0 = buf[at & l.mask], x1 = buf[(at - 1) & l.mask], x2 = buf[(at - 2) & l.mask], x3 = buf[(at - 3) & l.mask];
    const float dm1 = d - 1.0f, dm2 = d - 2.0f, dm3 = d - 3.0f;
    const float h0 = -dm1 * dm2 * dm3 * (1.0f / 6.0f);
    const float h1 = d * dm2 * dm3 * 0.5f;
    const float h2 = -d * dm1 * dm3 * 0.5f;
    const float h3 = d * dm1 * dm2 * (1.0f / 6.0f);
    return h0 * x0 + h1 * x1 + h2 * x2 + h3 * x3;
}

void Reverb::process(float* const* channels, int numChannels, int numSamples) noexcept
{
    if (!prepared_ || numChannels < 1) return;
    const bool stereo = numChannels > 1;
    float* left = channels[0];
    float* right = stereo ? channels[1] : nullptr;

    const float wetTarget = wetGain(target_);
    const float dryTarget = target_.dry ? 1.0f : 0.0f;
    const float earlyTarget = std::clamp(target_.early, 0.0f, 1.0f);
    const float widthTarget = std::clamp(target_.width, 0.0f, 1.0f);
    const float scaleTarget = scaleFor(target_.size);
    const float preTarget = static_cast<float>(std::clamp(target_.preDelayMs, 0.0f, kMaxPreDelayMs) * fs_ / 1000.0);
    const float msToSamples = static_cast<float>(fs_ / 1000.0);

    // A NaN or inf would circulate in the tank for ever: the input is checked per sample
    // (below), and should one get in anyway, the tail is cleared.
    const auto& probe = lines_[0];
    if (!std::isfinite(probe.buffer[(probe.write - 1) & probe.mask])) reset();

    for (int n = 0; n < numSamples; ++n) {
        if (count_ == 0) control();
        if (++count_ == kStep) count_ = 0;
        sizeScale_ = approach(sizeScale_, scaleTarget, sizeStep_);
        preDelay_ = approach(preDelay_, preTarget, kMaxGlide);
        wet_ = smooth(wet_, wetTarget, levelCoef_);
        dry_ = smooth(dry_, dryTarget, levelCoef_);
        early_ = smooth(early_, earlyTarget, levelCoef_);
        width_ = smooth(width_, widthTarget, levelCoef_);

        const float inL = left[n];
        const float inR = stereo ? right[n] : inL;
        float x = 0.5f * (inL + inR);
        if (!std::isfinite(x)) x = 0.0f;
        x = highCut_.process(lowCut_.process(x));

        // Pre-delay and early reflections (linear interpolation: these move only while
        // size or pre-delay glide).
        pre_[preWrite_] = x;
        auto readPre = [this](float delay) {
            const auto whole = static_cast<std::uint32_t>(delay);
            const float frac = delay - static_cast<float>(whole);
            const float a = pre_[(preWrite_ - whole) & preMask_], b = pre_[(preWrite_ - whole - 1) & preMask_];
            return a + (b - a) * frac;
        };
        float erL = 0.0f, erR = 0.0f;
        const float tapScale = msToSamples * sizeScale_;
        for (std::size_t t = 0; t < kEarlyL.size(); ++t) {
            erL += kEarlyL[t].gain * readPre(preDelay_ + kEarlyL[t].ms * tapScale);
            erR += kEarlyR[t].gain * readPre(preDelay_ + kEarlyR[t].ms * tapScale);
        }
        float in = readPre(preDelay_);
        preWrite_ = (preWrite_ + 1) & preMask_;

        for (auto& d : diffusers_) {
            const float delayed = d.buffer[(d.write - d.delay) & d.mask];
            const float w = in + d.g * delayed;
            in = delayed - d.g * w;
            d.buffer[d.write] = w;
            d.write = (d.write + 1) & d.mask;
        }

        float y[kLines];
        float tl = 0.0f, tr = 0.0f;
        for (int i = 0; i < kLines; ++i) {
            auto& l = lines_[static_cast<std::size_t>(i)];
            const float c = l.lfoC, s = l.lfoS;
            l.lfoC = c * l.lfoCos - s * l.lfoSin;
            l.lfoS = s * l.lfoCos + c * l.lfoSin;
            const float v = readCubic(l, l.baseSamples * sizeScale_ + modDepth_ * (1.0f + s));
            // Shelf: gDc below the damping frequency, gHf above it.
            const float lp = l.lpB * (v + l.lpX) + l.lpA * l.lpY;
            l.lpX = v;
            l.lpY = lp;
            y[i] = l.gHf * v + (l.gDc - l.gHf) * lp;
            tl += kLeftSigns[static_cast<std::size_t>(i)] * y[i];
            tr += kRightSigns[static_cast<std::size_t>(i)] * y[i];
        }
        hadamard16(y);
        for (int i = 0; i < kLines; ++i) {
            auto& l = lines_[static_cast<std::size_t>(i)];
            // (+1e-20: keeps the decaying tail out of denormal numbers; inaudible)
            l.buffer[l.write] = y[i] + kInSigns[static_cast<std::size_t>(i)] * in + 1e-20f;
            l.write = (l.write + 1) & l.mask;
        }

        const float lateGain = 0.25f * tankGain_;
        float wetL = early_ * erL + lateGain * tl;
        float wetR = early_ * erR + lateGain * tr;
        const float mid = 0.5f * (wetL + wetR), side = 0.5f * (wetL - wetR) * width_;
        wetL = mid + side;
        wetR = mid - side;

        if (wet_ == 0.0f) { // off: the dry input as it came (also -0, NaN or inf)
            left[n] = dry_ == 1.0f ? inL : dry_ * inL;
            if (stereo) right[n] = dry_ == 1.0f ? inR : dry_ * inR;
        } else if (stereo) {
            left[n] = dry_ * inL + wet_ * wetL;
            right[n] = dry_ * inR + wet_ * wetR;
        } else {
            left[n] = dry_ * inL + wet_ * mid;
        }
    }
}

double Reverb::designedDecaySeconds(double hz) const noexcept
{
    const std::complex<double> z1 = std::polar(1.0, -2.0 * std::numbers::pi * hz / fs_);
    double sum = 0.0;
    for (const auto& l : lines_) {
        const auto lp = static_cast<double>(l.lpB) * (1.0 + z1) / (1.0 - static_cast<double>(l.lpA) * z1);
        const double g = std::abs(static_cast<double>(l.gHf) + static_cast<double>(l.gDc - l.gHf) * lp);
        const double delay = static_cast<double>(l.baseSamples * sizeScale_ + modDepth_);
        sum += -3.0 * delay / (fs_ * std::log10(g));
    }
    return sum / kLines;
}

} // namespace ezm::fx
