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

// --- VoiceGate -----------------------------------------------------------------------

void VoiceGate::prepare(double fs, int numChannels)
{
    fs_ = fs;
    channels_ = std::clamp(numChannels, 1, 2);
    for (int ch = 0; ch < 2; ++ch) {
        hp_[ch] = Biquad::highpass(fs, 100.0, 0.7071);
        for (auto& lp : lp_[ch]) lp = Biquad::lowpass(fs, 8000.0, 0.7071);
    }
    rmsCoef_ = 1.0f - std::exp(-1.0f / static_cast<float>(fs * 0.003));
    confirmSamples_ = std::max(1, static_cast<int>(fs * 0.0005));
    holdSamples_ = static_cast<int>(fs * 0.150);
    attackStep_ = 1.0f / static_cast<float>(fs * 0.001);
    releaseFactor_ = dbToGain(-30.0f / static_cast<float>(fs * 0.200)); // 30 dB in 200 ms
    meanSquare_ = 0.0f;
    gain_ = 1.0f;
    confirm_ = hold_ = 0;
    open_ = true; // start open: the first word is never cut; closes after the hold
    hold_ = holdSamples_;
}

void VoiceGate::setParams(float thresholdDb, float depthDb) noexcept
{
    openLevel_ = dbToGain(2.0f * thresholdDb);
    closeLevel_ = dbToGain(2.0f * (thresholdDb - kHysteresisDb));
    floorGain_ = dbToGain(-std::max(0.0f, depthDb));
}

float VoiceGate::process(const float* const* x, int i) noexcept
{
    float e = 0.0f;
    for (int ch = 0; ch < channels_; ++ch) {
        const float v = lp_[ch][1].process(lp_[ch][0].process(hp_[ch].process(x[ch][i])));
        e = std::max(e, v * v);
    }
    meanSquare_ += rmsCoef_ * (e - meanSquare_);
    // Compare the squared levels (sine peak = sqrt(2) x RMS); no log per sample.
    const float level = 2.0f * meanSquare_;
    if (!open_) {
        confirm_ = level > openLevel_ ? confirm_ + 1 : 0;
        if (confirm_ >= confirmSamples_) {
            open_ = true;
            hold_ = holdSamples_;
        }
    } else if (level > closeLevel_) {
        hold_ = holdSamples_;
    } else if (--hold_ <= 0) {
        open_ = false;
        confirm_ = 0;
    }
    if (open_) gain_ = std::min(1.0f, gain_ + attackStep_ * (1.0f - floorGain_)); // linear: no click
    else gain_ = std::max(floorGain_, gain_ * releaseFactor_);
    return gain_;
}

// --- BroadcastEq ---------------------------------------------------------------------

// Body is a bell, not a shelf: warmth around 110 Hz without lifting the rumble below the
// low cut (proximity-effect warmth without boom); the boxy 300 .. 500 Hz goes down a
// little; presence sits where a voice cuts through (~4 kHz). The two resonance cuts are
// narrow (Q 8, about 1/6 octave): a bare room's modes stand a few dB above the voice's own
// spectrum over a few tens of Hz, and a cut that narrow takes them out without thinning
// the voice around them.
BroadcastEq::Settings BroadcastEq::settingsOf(const VoiceStripParams& p) noexcept
{
    return { std::clamp(p.bodyHz, 40.0f, 300.0f), p.bodyDb, std::clamp(p.lowMidHz, 100.0f, 1500.0f), p.lowMidDb,
             std::clamp(p.res1Hz, 80.0f, 2000.0f), std::min(0.0f, p.res1Db), std::clamp(p.res2Hz, 80.0f, 2000.0f), std::min(0.0f, p.res2Db),
             p.presenceDb, p.airDb };
}

std::array<Biquad, BroadcastEq::kBands> BroadcastEq::design(double fs, const Settings& s)
{
    return { Biquad::peak(fs, s[0], 1.1, s[1]), Biquad::peak(fs, s[2], 1.1, s[3]),
             Biquad::peak(fs, s[4], kResonanceQ, s[5]), Biquad::peak(fs, s[6], kResonanceQ, s[7]),
             Biquad::peak(fs, 4000.0, 0.9, s[8]), Biquad::highShelf(fs, 10000.0, s[9]) };
}

std::array<Biquad, BroadcastEq::kBands> BroadcastEq::design(double fs, const VoiceStripParams& p)
{
    return design(fs, settingsOf(p));
}

void BroadcastEq::prepare(double fs, int numChannels)
{
    fs_ = fs;
    channels_ = std::clamp(numChannels, 1, 2);
    for (auto& b : bands_)
        for (auto& f : b) f.reset();
    glideCoef_ = 1.0f - std::exp(-static_cast<float>(kStep / (fs * 0.020)));
    current_ = target_;
    apply();
    moving_ = primed_ = false;
    count_ = 0;
}

void BroadcastEq::setParams(const VoiceStripParams& p) noexcept
{
    target_ = settingsOf(p);
    if (!primed_) { // the first parameters after prepare() apply at once
        current_ = target_;
        apply();
        primed_ = true;
    }
    moving_ = current_ != target_;
}

void BroadcastEq::glide() noexcept
{
    count_ = 0;
    bool done = true;
    for (std::size_t k = 0; k < current_.size(); ++k) {
        float& c = current_[k];
        const float t = target_[k];
        if (k % 2 == 0 && k < 8) { // a frequency: glide on a log scale
            c = std::exp(std::log(c) + glideCoef_ * (std::log(t) - std::log(c)));
            if (std::abs(c - t) < 0.0005f * t) c = t;
        } else {
            c += glideCoef_ * (t - c);
            if (std::abs(c - t) < 0.005f) c = t;
        }
        done = done && c == t;
    }
    apply();
    moving_ = !done;
}

void BroadcastEq::apply() noexcept
{
    const auto d = design(fs_, current_);
    for (int ch = 0; ch < channels_; ++ch) // new coefficients, the filters' state carries on
        for (std::size_t k = 0; k < d.size(); ++k) bands_[static_cast<std::size_t>(ch)][k].setCoefficients(d[k]);
}

// --- VoiceStrip ----------------------------------------------------------------------

namespace {

Biquad makeLowCut(double fs, float hz) { return Biquad::highpass(fs, std::clamp(hz, 20.0f, 300.0f)); }

} // namespace

double VoiceStrip::eqResponseDb(double sampleRate, const VoiceStripParams& p, double hz)
{
    double db = makeLowCut(sampleRate, p.lowCutHz).magnitudeDb(sampleRate, hz);
    for (const auto& f : BroadcastEq::design(sampleRate, p)) db += f.magnitudeDb(sampleRate, hz);
    return db;
}

void VoiceStrip::prepare(double sampleRate, int numChannels)
{
    fs_ = sampleRate;
    channels_.assign(static_cast<std::size_t>(std::clamp(numChannels, 1, 2)), Channel{});
    for (auto& c : channels_) {
        c.denoiser.prepare(fs_);
        for (int k = 0; k < 2; ++k) { // two Butterworth stages each = Linkwitz-Riley 4th order
            c.splitLow[k] = Biquad::lowpass(fs_, 5000.0, 0.7071);
            c.splitHigh[k] = Biquad::highpass(fs_, 5000.0, 0.7071);
            c.warmthHp[k] = Biquad::highpass(fs_, 60.0, 0.7071);
        }
    }
    gate_.prepare(fs_, static_cast<int>(channels_.size()));
    eq_.prepare(fs_, static_cast<int>(channels_.size()));
    studio_ = std::make_unique<VoiceClean>();
    studio_->prepare(fs_, static_cast<int>(channels_.size()));
    gateDelay_.assign(static_cast<std::size_t>(VoiceClean::kLatency + 1), 1.0f);
    gateDelayPos_ = 0;
    gateDelayApplied_ = -1;
    limHold_ = 0;
    lowCutApplied_ = -1.0f;
    expander_ = 1.0f;
    sibilance_ = voiceLevel_ = level_ = limiter_ = grDb_ = 0.0f;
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
        for (auto& c : channels_) c.lowCut.setCoefficients(makeLowCut(fs_, p.lowCutHz));
        lowCutApplied_ = p.lowCutHz;
    }

    // --- Stage 1: clean ---------------------------------------------------------------
    // The expander measures the input as it comes in; its gain meets the signal after the
    // cleaning's delay minus the look-ahead (Live: no delay, Studio: 30 ms - 5.3 ms).
    gate_.setParams(p.gateThresholdDb, 30.0f * std::clamp(p.gate, 0.0f, 1.0f));
    const bool studio = p.studio && studio_->active();
    const int delaySize = static_cast<int>(gateDelay_.size());
    const int gateDelay = std::clamp(latencySamples() - kGateLookahead, 0, delaySize - 1);
    if (gateDelay != gateDelayApplied_) { // mode switch: no stale gains from the other mode
        std::fill(gateDelay_.begin(), gateDelay_.end(), expander_);
        gateDelayApplied_ = gateDelay;
    }
    auto gateGain = [&](int i) {
        const float g = gate_.process(io, i);
        if (gateDelay == 0) return g;
        gateDelay_[static_cast<std::size_t>(gateDelayPos_)] = g;
        const float delayed = gateDelay_[static_cast<std::size_t>((gateDelayPos_ - gateDelay + delaySize) % delaySize)];
        gateDelayPos_ = (gateDelayPos_ + 1) % delaySize;
        return delayed;
    };
    if (studio) {
        VoiceCleanParams vc;
        vc.amount = 0.4f + 0.6f * p.clean;
        vc.gate = 0.0f; // RNNoise's voice detection would also open on a voice in the headphones
        vc.lowCutHz = p.lowCutHz;
        studio_->setParams(vc);
        for (int start = 0; start < numSamples;) { // in chunks: the gains first, then the audio
            constexpr int kChunk = 256;
            const int n = std::min(kChunk, numSamples - start);
            float gains[kChunk];
            for (int i = 0; i < n; ++i) gains[i] = gateGain(start + i);
            float* chunk[2] = { io[0] + start, nch > 1 ? io[1] + start : nullptr };
            studio_->process(chunk, n); // low cut, RNNoise
            for (int i = 0; i < n; ++i)
                for (int ch = 0; ch < nch; ++ch) chunk[ch][i] *= gains[i];
            expander_ = gains[n - 1];
            start += n;
        }
    } else {
        for (int ch = 0; ch < nch; ++ch) channels_[static_cast<std::size_t>(ch)].denoiser.setAmount(p.clean);
        for (int i = 0; i < numSamples; ++i) {
            expander_ = gateGain(i); // from the raw input, before it is overwritten below
            for (int ch = 0; ch < nch; ++ch) {
                auto& c = channels_[static_cast<std::size_t>(ch)];
                io[ch][i] = c.denoiser.process(c.lowCut.process(io[ch][i])) * expander_;
            }
        }
    }

    // --- Stage 2: broadcast voice -----------------------------------------------------
    const float deEss = std::clamp(p.deEss, 0.0f, 1.0f);
    // Sibilance is a loud high band, either in level (-18 .. -36 dBFS) or against the voice
    // below 5 kHz (9 .. -3 dB above it; +3 at 0.5: an s clearly above the voice): the latter
    // works at any microphone gain, also at a low one where the level alone never reaches the
    // threshold. Only above kSibilanceFloorDb, so the noise floor in pauses does not breathe.
    const float sThreshDb = -18.0f - 18.0f * deEss, sRelativeDb = 9.0f - 12.0f * deEss;
    constexpr float kSibilanceFloorDb = -54.0f;
    // Compress: 0 = -16 dB at 1.5:1 .. 0.6 = -34 dB at 3:1 .. 1 = -46 dB at 4:1 (RMS over
    // ~10 ms). At 0.6 a voice peaking at -19 dBFS gets a few dB of reduction, louder speech
    // more. The makeup is the reduction at about -5 dBFS RMS: normal speech (~-28 dBFS RMS)
    // comes out near -20 dBFS RMS for any setting from ~0.4 up, louder speech hits the limiter.
    const float comp = std::clamp(p.comp, 0.0f, 1.0f);
    const float threshold = -16.0f - 30.0f * comp, ratio = 1.5f + 2.5f * comp, knee = 6.0f;
    const float makeup = 0.85f * -threshold * (1.0f - 1.0f / ratio);
    const float detect = 1.0f - std::exp(-1.0f / static_cast<float>(fs_ * 0.010));
    const float attack = 1.0f - std::exp(-1.0f / static_cast<float>(fs_ * 0.008));
    const float release = 1.0f - std::exp(-1.0f / static_cast<float>(fs_ * 0.120));
    const float sDetect = 1.0f - std::exp(-1.0f / static_cast<float>(fs_ * 0.002));
    const float sRelease = 1.0f - std::exp(-1.0f / static_cast<float>(fs_ * 0.060));
    const float vRelease = 1.0f - std::exp(-1.0f / static_cast<float>(fs_ * 0.020)); // the voice before an s fades fast
    // Warmth: a little second harmonic (and the soft intermodulation that comes with it),
    // as from a transformer or tube stage. Made from the band below 5 kHz only, so the
    // harmonics stay below 10 kHz: no aliasing, no oversampling needed.
    const float warmth = 0.25f * std::clamp(p.warmth, 0.0f, 1.0f);
    const float ceiling = dbToGain(-1.0f);
    const float limRelease = std::exp(-1.0f / static_cast<float>(fs_ * 0.080));
    const int limHold = static_cast<int>(fs_ * 0.012); // longer than a low voice's pitch period
    const float outGain = dbToGain(p.outputDb);
    float maxGr = 0.0f;

    for (int i = 0; i < numSamples; ++i) {
        // De-esser: split at 5 kHz (Linkwitz-Riley: low + high sum flat), the sibilant
        // level in the high band turns down that band only.
        float sib = 0.0f, voice = 0.0f, lvl = 0.0f;
        float lows[2] = {}, highs[2] = {};
        for (int ch = 0; ch < nch; ++ch) {
            auto& c = channels_[static_cast<std::size_t>(ch)];
            lows[ch] = c.splitLow[1].process(c.splitLow[0].process(io[ch][i]));
            highs[ch] = c.splitHigh[1].process(c.splitHigh[0].process(io[ch][i]));
            sib = std::max(sib, std::abs(highs[ch]));
            voice = std::max(voice, std::abs(lows[ch]));
        }
        sibilance_ += (sib > sibilance_ ? sDetect : sRelease) * (sib - sibilance_);
        voiceLevel_ += (voice > voiceLevel_ ? sDetect : vRelease) * (voice - voiceLevel_);
        const float sibDb = gainToDb(sibilance_);
        const float relative = sibDb > kSibilanceFloorDb
                                   ? gainToDb(sibilance_ / std::max(voiceLevel_, 1e-9f)) - sRelativeDb : 0.0f;
        const float overS = std::max({ 0.0f, sibDb - sThreshDb, relative });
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
        eq_.tick();
        for (int ch = 0; ch < nch; ++ch) {
            auto& c = channels_[static_cast<std::size_t>(ch)];
            float v = io[ch][i] * compGain_;
            if (warmth > 0.0f) {
                const float low = lows[ch] * compGain_;
                v += c.warmthHp[1].process(c.warmthHp[0].process(warmth * low * low));
            }
            v = eq_.process(ch, v) * outGain;
            io[ch][i] = v;
            peak = std::max(peak, std::abs(v));
        }

        // Peak limiter at -1 dBFS: instant attack (no overshoot), a 12 ms hold, then an
        // 80 ms release: the gain does not follow the waveform within a pitch period
        // (which would distort a low voice), it rides the syllable.
        if (peak >= limiter_) {
            limiter_ = peak;
            limHold_ = limHold;
        } else if (limHold_ > 0) {
            --limHold_;
        } else {
            limiter_ = std::max(peak, limiter_ * limRelease);
        }
        const float lg = limiter_ > ceiling ? ceiling / limiter_ : 1.0f;
        for (int ch = 0; ch < nch; ++ch) io[ch][i] *= lg;
    }
    grDb_ = maxGr;
}

} // namespace ezm::fx
