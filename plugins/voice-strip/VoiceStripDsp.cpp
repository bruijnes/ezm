// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#include "VoiceStripDsp.h"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace ezm::fx {

namespace {

constexpr float kPi = std::numbers::pi_v<float>;

void fft(std::complex<float>* a, int n, bool inverse) noexcept
{
    for (int i = 1, j = 0; i < n; ++i) {
        int bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) std::swap(a[i], a[j]);
    }
    for (int len = 2; len <= n; len <<= 1) {
        const float ang = 2.0f * kPi / static_cast<float>(len) * (inverse ? 1.0f : -1.0f);
        const std::complex<float> wl(std::cos(ang), std::sin(ang));
        for (int i = 0; i < n; i += len) {
            std::complex<float> w(1.0f);
            for (int k = 0; k < len / 2; ++k) {
                const auto u = a[i + k], v = a[i + k + len / 2] * w;
                a[i + k] = u + v;
                a[i + k + len / 2] = u - v;
                w *= wl;
            }
        }
    }
}

float dbToGain(float db) { return std::pow(10.0f, db / 20.0f); }
float gainToDb(float g) { return 20.0f * std::log10(std::max(g, 1e-9f)); }

} // namespace

// --- SpectralDenoiser --------------------------------------------------------------

void SpectralDenoiser::prepare(double fs)
{
    fs_ = fs;
    for (int n = 0; n < kSize; ++n) // sqrt periodic Hann: analysis x synthesis = Hann
        window_[static_cast<std::size_t>(n)] = std::sqrt(0.5f - 0.5f * std::cos(2.0f * kPi * n / kSize));
    input_.fill(0.0f);
    output_.fill(0.0f);
    power_.fill(0.0f);
    noise_.fill(0.0f);
    minimum_.fill(0.0f);
    cleanPrev_.fill(0.0f);
    gain_.fill(1.0f);
    minNow_.fill(1e9f);
    for (auto& h : minHistory_) h.fill(1e9f);
    // Minimum statistics over ~1.5 s in kSubWindows sub-windows.
    framesPerSub_ = std::max(1, static_cast<int>(fs / kHop * 1.5 / kSubWindows));
    gainGlide_ = 1.0f - std::exp(-static_cast<float>(kHop / fs) / 0.008f);
    subFrames_ = subIndex_ = hopPos_ = frames_ = inputPos_ = 0;
    presence_ = 0.0f;
}

float SpectralDenoiser::process(float x) noexcept
{
    // Input ring; emit the oldest finished output sample.
    input_[static_cast<std::size_t>(inputPos_)] = x;
    inputPos_ = (inputPos_ + 1) % kSize;
    const float y = output_[static_cast<std::size_t>(hopPos_)];
    if (++hopPos_ == kHop) {
        hopPos_ = 0;
        processFrame();
    }
    return y;
}

void SpectralDenoiser::processFrame() noexcept
{
    constexpr int bins = kSize / 2 + 1;
    for (int n = 0; n < kSize; ++n) // oldest sample first
        spectrum_[static_cast<std::size_t>(n)] = input_[static_cast<std::size_t>((inputPos_ + n) % kSize)] * window_[static_cast<std::size_t>(n)];
    fft(spectrum_.data(), kSize, false);

    const float over = 1.0f + 1.5f * amount_;               // over-subtraction
    const float floorGain = dbToGain(-(6.0f + 18.0f * amount_)); // never below this: no musical noise
    float speechSnr = 0.0f;
    int speechBins = 0;
    for (int k = 0; k < bins; ++k) {
        const auto kk = static_cast<std::size_t>(k);
        const float p = std::norm(spectrum_[kk]);
        power_[kk] = frames_ == 0 ? p : 0.7f * power_[kk] + 0.3f * p;

        // Running minimum over ~1.5 s (sub-windows), then: is there speech in this bin?
        minNow_[kk] = std::min(minNow_[kk], power_[kk]);
        float m = minNow_[kk];
        for (const auto& h : minHistory_) m = std::min(m, h[kk]);
        minimum_[kk] = m;
        const bool speech = power_[kk] > 5.0f * m;
        // Only without speech does the mean noise power follow (time constant ~70 ms);
        // the first frames seed it directly.
        if (frames_ < 4) noise_[kk] = power_[kk];
        else if (!speech) noise_[kk] = 0.98f * noise_[kk] + 0.02f * p;

        // Decision-directed a-priori SNR: mostly last frame's clean estimate, a little of
        // this frame's excess power. Both from the smoothed power: the raw periodogram of
        // noise-like sound (breath) jumps every frame and would make the gain flutter.
        const float n = std::max(noise_[kk], 1e-20f);
        const float post = power_[kk] / n;
        const float prio = 0.98f * cleanPrev_[kk] / n + 0.02f * std::max(post - 1.0f, 0.0f);
        const float eff = prio / over; // stronger setting = demand more SNR before passing
        const float g = std::max(floorGain, eff / (1.0f + eff));
        // And the gain itself glides (~8 ms) instead of stepping each 1.3 ms frame.
        gain_[kk] += gainGlide_ * (g - gain_[kk]);
        cleanPrev_[kk] = g * g * power_[kk];

        const float hz = static_cast<float>(k * fs_ / kSize);
        if (hz > 250.0f && hz < 3500.0f) {
            speechSnr += power_[kk] / std::max(noise_[kk], 1e-20f);
            ++speechBins;
        }
    }
    if (++subFrames_ >= framesPerSub_) {
        subFrames_ = 0;
        minHistory_[static_cast<std::size_t>(subIndex_)] = minNow_;
        subIndex_ = (subIndex_ + 1) % kSubWindows;
        minNow_.fill(1e9f);
    }
    ++frames_;
    float gsum = 0.0f;
    int gn = 0;
    for (int k = 0; k < bins; ++k)
        if (const float hz = static_cast<float>(k * fs_ / kSize); hz > 250.0f && hz < 3500.0f) {
            gsum += gain_[static_cast<std::size_t>(k)];
            ++gn;
        }
    meanGain_ = gn ? gsum / static_cast<float>(gn) : 1.0f;
    // Voice present when the speech band stands well (8 dB+) above the learned floor.
    const float snr = speechBins ? speechSnr / static_cast<float>(speechBins) : 0.0f;
    presence_ = snr > 6.3f ? 1.0f : 0.0f;

    // Smooth the gains across frequency over about 1/6 octave (wider towards the highs, as
    // hearing groups frequencies): noise-like sound such as breath then changes as a whole
    // instead of flickering bin by bin ("warble").
    std::array<float, kSize / 2 + 2> prefix{};
    for (int k = 0; k < bins; ++k) prefix[static_cast<std::size_t>(k + 1)] = prefix[static_cast<std::size_t>(k)] + gain_[static_cast<std::size_t>(k)];
    for (int k = 0; k < bins; ++k) {
        const int w = std::max(1, static_cast<int>(std::lround(k * 0.06)));
        const int lo = std::max(0, k - w), hi = std::min(bins - 1, k + w);
        const float g = (prefix[static_cast<std::size_t>(hi + 1)] - prefix[static_cast<std::size_t>(lo)]) / static_cast<float>(hi - lo + 1);
        spectrum_[static_cast<std::size_t>(k)] *= g; // mirrored onto the negative frequencies
        if (k > 0 && k < kSize / 2) spectrum_[static_cast<std::size_t>(kSize - k)] *= g;
    }
    fft(spectrum_.data(), kSize, true);

    // Overlap-add: shift out the finished hop, add this frame (Hann sum at hop N/4 is 2).
    std::copy(output_.begin() + kHop, output_.end(), output_.begin());
    std::fill(output_.end() - kHop, output_.end(), 0.0f);
    const float scale = 1.0f / (static_cast<float>(kSize) * 2.0f);
    for (int n = 0; n < kSize; ++n)
        output_[static_cast<std::size_t>(n)] += spectrum_[static_cast<std::size_t>(n)].real() * window_[static_cast<std::size_t>(n)] * scale;
}

// --- VoicingDetector -----------------------------------------------------------------

void VoicingDetector::prepare(double fs)
{
    decimation_ = std::max(1, static_cast<int>(std::lround(fs / 12000.0))); // analyse at ~12 kHz
    const double rate = fs / decimation_;
    minLag_ = static_cast<int>(rate / 500.0); // pitch 70 .. 500 Hz
    maxLag_ = static_cast<int>(rate / 70.0);
    window_ = static_cast<int>(rate * 0.030);
    hop_ = static_cast<int>(rate * 0.010);
    ring_.assign(static_cast<std::size_t>(window_ + maxLag_ + 1), 0.0f);
    pos_ = acc_ = count_ = sinceHop_ = 0;
    accSum_ = 0.0f;
    floor_ = 1e9f;
    voiced_ = false;
}

bool VoicingDetector::process(float x) noexcept
{
    accSum_ += x;
    if (++acc_ < decimation_) return voiced_;
    const float d = accSum_ / static_cast<float>(decimation_); // crude low-pass + decimate
    acc_ = 0;
    accSum_ = 0.0f;
    ring_[static_cast<std::size_t>(pos_)] = d;
    pos_ = (pos_ + 1) % static_cast<int>(ring_.size());
    if (++sinceHop_ < hop_) return voiced_;
    sinceHop_ = 0;

    // Normalised autocorrelation over the last 30 ms, pitch lags only.
    const int n = static_cast<int>(ring_.size());
    auto at = [&](int back) { return ring_[static_cast<std::size_t>(((pos_ - 1 - back) % n + n) % n)]; };
    float e0 = 0.0f;
    for (int t = 0; t < window_; ++t) e0 += at(t) * at(t);
    float best = 0.0f;
    for (int lag = minLag_; lag <= maxLag_; ++lag) {
        float r = 0.0f, el = 0.0f;
        for (int t = 0; t < window_; ++t) {
            r += at(t) * at(t + lag);
            el += at(t + lag) * at(t + lag);
        }
        best = std::max(best, r / std::sqrt(e0 * el + 1e-20f));
    }
    // Level gate: well above the quietest recent frames (the room), so a hum is no voice.
    const float energy = e0 / static_cast<float>(window_);
    floor_ = std::min(floor_ * 1.002f, energy + 1e-12f);
    voiced_ = best > 0.55f && energy > floor_ * 16.0f; // > 12 dB above the floor
    return voiced_;
}

// --- VoiceStrip ----------------------------------------------------------------------

void VoiceStrip::prepare(double sampleRate, int numChannels)
{
    fs_ = sampleRate;
    channels_.assign(static_cast<std::size_t>(std::clamp(numChannels, 1, 2)), Channel{});
    for (auto& c : channels_) {
        c.denoiser.prepare(fs_);
        for (int k = 0; k < 2; ++k) { // two Butterworth stages each = Linkwitz-Riley 4th order
            c.splitLow[k] = Biquad::lowpass(fs_, 4500.0, 0.7071);
            c.splitHigh[k] = Biquad::highpass(fs_, 4500.0, 0.7071);
        }
    }
    voicing_.prepare(fs_);
    studio_ = std::make_unique<VoiceClean>();
    studio_->prepare(fs_, static_cast<int>(channels_.size()));
    lowCutApplied_ = -1.0f;
    for (float& e : eqApplied_) e = -99.0f;
    expander_ = 1.0f;
    hold_ = sibilance_ = level_ = limiter_ = grDb_ = 0.0f;
    compGain_ = 1.0f;
}

int VoiceStrip::latencySamples() const noexcept
{
    if (params_.studio && studio_ && studio_->active()) return studio_->latencySamples();
    return SpectralDenoiser::latency();
}

void VoiceStrip::process(float* const* io, int numSamples) noexcept
{
    const auto& p = params_;
    const int nch = static_cast<int>(channels_.size());

    // Filters that follow parameters (recomputed only on change).
    if (p.lowCutHz != lowCutApplied_) {
        for (auto& c : channels_) c.lowCut = Biquad::highpass(fs_, std::clamp(p.lowCutHz, 20.0f, 300.0f));
        lowCutApplied_ = p.lowCutHz;
    }
    if (p.bodyDb != eqApplied_[0] || p.presenceDb != eqApplied_[1] || p.airDb != eqApplied_[2]) {
        for (auto& c : channels_) {
            c.body = Biquad::lowShelf(fs_, 130.0, p.bodyDb);
            c.mud = Biquad::peak(fs_, 320.0, 1.0, -0.6 * std::max(0.0f, p.bodyDb)); // body without boom
            c.presence = Biquad::peak(fs_, 3600.0, 0.9, p.presenceDb);
            c.air = Biquad::highShelf(fs_, 10000.0, p.airDb);
        }
        eqApplied_[0] = p.bodyDb;
        eqApplied_[1] = p.presenceDb;
        eqApplied_[2] = p.airDb;
    }

    // --- Stage 1: clean ---------------------------------------------------------------
    bool voice = false;
    if (p.studio && studio_->active()) {
        VoiceCleanParams vc;
        vc.amount = 0.4f + 0.6f * p.clean;
        vc.gate = p.gate;
        vc.lowCutHz = p.lowCutHz;
        studio_->setParams(vc);
        studio_->process(io, numSamples); // low cut, RNNoise, voice-keyed expander
    } else {
        for (int ch = 0; ch < nch; ++ch) channels_[static_cast<std::size_t>(ch)].denoiser.setAmount(p.clean);
        const float floorGain = dbToGain(-30.0f * std::clamp(p.gate, 0.0f, 1.0f));
        const float open = 1.0f - std::exp(-1.0f / static_cast<float>(fs_ * 0.004));
        const float close = 1.0f - std::exp(-1.0f / static_cast<float>(fs_ * 0.15));
        for (int i = 0; i < numSamples; ++i) {
            for (int ch = 0; ch < nch; ++ch) {
                auto& c = channels_[static_cast<std::size_t>(ch)];
                const float x = c.lowCut.process(io[ch][i]);
                if (ch == 0) voice = voicing_.process(x);
                io[ch][i] = c.denoiser.process(x);
            }
            // The gate opens on a voice (a pitch), not on level: breath and other noise-like
            // sounds stay down instead of making the gate and the denoiser flutter.
            if (voice) hold_ = static_cast<float>(fs_ * 0.30);
            const float target = hold_ > 0.0f ? 1.0f : floorGain;
            expander_ += (target > expander_ ? open : close) * (target - expander_);
            hold_ = std::max(0.0f, hold_ - 1.0f);
            for (int ch = 0; ch < nch; ++ch) io[ch][i] *= expander_;
            voice = false;
        }
    }

    // --- Stage 2: broadcast voice -----------------------------------------------------
    const float deEss = std::clamp(p.deEss, 0.0f, 1.0f);
    const float sThreshDb = -18.0f - 18.0f * deEss;
    const float comp = std::clamp(p.comp, 0.0f, 1.0f);
    const float threshold = -12.0f - 18.0f * comp, ratio = 1.5f + 4.5f * comp, knee = 6.0f;
    const float makeup = 0.5f * -threshold * (1.0f - 1.0f / ratio);
    const float detect = 1.0f - std::exp(-1.0f / static_cast<float>(fs_ * 0.010));
    const float attack = 1.0f - std::exp(-1.0f / static_cast<float>(fs_ * 0.005));
    const float release = 1.0f - std::exp(-1.0f / static_cast<float>(fs_ * 0.180));
    const float sDetect = 1.0f - std::exp(-1.0f / static_cast<float>(fs_ * 0.002));
    const float sRelease = 1.0f - std::exp(-1.0f / static_cast<float>(fs_ * 0.060));
    const float ceiling = dbToGain(-1.0f);
    const float limRelease = std::exp(-1.0f / static_cast<float>(fs_ * 0.050));
    const float outGain = dbToGain(p.outputDb);
    float maxGr = 0.0f;

    for (int i = 0; i < numSamples; ++i) {
        // De-esser: split at 4.5 kHz (Linkwitz-Riley: low + high sum flat), the sibilant
        // level in the high band turns down that band only.
        float sib = 0.0f, lvl = 0.0f;
        float lows[2] = {}, highs[2] = {};
        for (int ch = 0; ch < nch; ++ch) {
            auto& c = channels_[static_cast<std::size_t>(ch)];
            lows[ch] = c.splitLow[1].process(c.splitLow[0].process(io[ch][i]));
            highs[ch] = c.splitHigh[1].process(c.splitHigh[0].process(io[ch][i]));
            sib = std::max(sib, std::abs(highs[ch]));
        }
        sibilance_ += (sib > sibilance_ ? sDetect : sRelease) * (sib - sibilance_);
        const float overS = std::max(0.0f, gainToDb(sibilance_) - sThreshDb);
        const float sGain = deEss > 0.0f ? dbToGain(-std::min(12.0f, overS * 0.7f)) : 1.0f;
        for (int ch = 0; ch < nch; ++ch) {
            // LR4 sums to an all-pass: with sGain = 1 the signal is unchanged in level.
            io[ch][i] = lows[ch] + sGain * highs[ch];
            lvl = std::max(lvl, io[ch][i] * io[ch][i]);
        }

        // Compressor: RMS-ish detector, soft knee, smooth attack/release, linked.
        level_ += detect * (lvl - level_);
        const float inDb = 10.0f * std::log10(level_ + 1e-12f);
        float grDb = 0.0f;
        const float over = inDb - threshold;
        if (over > knee / 2) grDb = over * (1.0f - 1.0f / ratio);
        else if (over > -knee / 2) grDb = (1.0f - 1.0f / ratio) * (over + knee / 2) * (over + knee / 2) / (2.0f * knee);
        const float target = dbToGain(-grDb + makeup);
        compGain_ += (target < compGain_ ? attack : release) * (target - compGain_);
        maxGr = std::max(maxGr, grDb);

        float peak = 0.0f;
        for (int ch = 0; ch < nch; ++ch) {
            auto& c = channels_[static_cast<std::size_t>(ch)];
            float v = io[ch][i] * compGain_;
            v = c.air.process(c.presence.process(c.mud.process(c.body.process(v)))) * outGain;
            io[ch][i] = v;
            peak = std::max(peak, std::abs(v));
        }

        // Peak limiter at -1 dBFS: instant attack (no overshoot), 50 ms release.
        limiter_ = std::max(peak, limiter_ * limRelease);
        const float lg = limiter_ > ceiling ? ceiling / limiter_ : 1.0f;
        for (int ch = 0; ch < nch; ++ch) io[ch][i] *= lg;
    }
    grDb_ = maxGr;
}

} // namespace ezm::fx
