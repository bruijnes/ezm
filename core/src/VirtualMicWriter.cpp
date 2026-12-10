// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#include "ezm/VirtualMicWriter.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace ezm {

namespace {

constexpr std::int64_t kRingFrames = EZM_MIC_RING_FRAMES;
constexpr std::uint64_t kRingMask = EZM_MIC_RING_FRAMES - 1;
constexpr int kHalfTaps = SincKernel::kHalfTaps;
constexpr std::int64_t kPeriodFrames = EZM_PERIOD_FRAMES; // the driver reads about this many frames at a time

std::uint64_t nextPowerOfTwo(std::uint64_t n)
{
    std::uint64_t p = 1;
    while (p < n) p <<= 1;
    return p;
}

std::int32_t toPcm32(float v) noexcept
{
    // Clip in EZM: the driver copies bytes only.
    const double x = std::clamp(static_cast<double>(v), -1.0, 1.0) * 2147483647.0;
    return static_cast<std::int32_t>(std::lrint(x));
}

} // namespace

void VirtualMicWriter::prepare(EZM_MIC_SHARED* shared, int mic, double engineRate, int maxBlock)
{
    shared_ = shared;
    mic_ = std::clamp(mic, 0, EZM_MAX_MICS - 1);
    engineRate_ = engineRate > 0 ? engineRate : 48000.0;
    nominalStep_ = engineRate_ / kDriverRate;
    qpcFrequency_ = shared != nullptr && shared->qpcFrequency > 0 ? static_cast<double>(shared->qpcFrequency) : 1.0;
    kernel_.build(nominalStep_);

    const auto capacity = nextPowerOfTwo(static_cast<std::uint64_t>(std::max(1, maxBlock)) * 4 + 4 * kHalfTaps + 64);
    historyMask_ = capacity - 1;
    for (auto& h : history_) h.assign(capacity, 0.0f);
    inWritten_ = static_cast<std::uint64_t>(2 * kHalfTaps); // zeros before the first block
    readPos_ = 0.0;

    // Lead (frames queued ahead of the driver just before a write): two driver periods
    // and half a millisecond. Within one engine block the lead then runs from this up to
    // this plus a block; the driver's reads (1 ms steps, the timer a little late) and the
    // engine's callback jitter eat into the margin. Each underrun adds a millisecond,
    // up to ten; after half a minute without one, a quarter of a millisecond comes off
    // again (slowly, through the control loop), so one bad moment does not cost latency
    // for the rest of the session.
    const double period = shared != nullptr && shared->mics[mic_].periodFrames > 0 && shared->mics[mic_].periodFrames <= 480
                              ? static_cast<double>(shared->mics[mic_].periodFrames)
                              : 48.0;
    initialTarget_ = 2.0 * period + 0.0005 * kDriverRate;
    growStep_ = 0.001 * kDriverRate;
    maxTarget_ = initialTarget_ + 0.010 * kDriverRate;
    target_ = initialTarget_;
    // Beyond this the lead is re-set at once instead of slewed (a step: a late block, a
    // stalled driver timer): a block or two driver periods, whichever is more.
    threshold_ = std::max(2.0 * period, static_cast<double>(maxBlock) / nominalStep_);

    driverDll_ = {};
    engineDll_ = {};
    lastBlock_ = 0;
    anchorFrames_ = anchorTime_ = 0.0;
    lastReadFrames_ = 0;
    lastStartCount_ = 0;
    last_ = {};
    written_ = 0;
    active_ = everLocked_ = false;
    integral_ = lock_ = lead_ = calm_ = 0.0;
    drift_ = nominalStep_;
    streaming_.store(false);
    ratio_.store(nominalStep_);
    leadAverage_.store(0.0);
    targetLead_.store(target_);
    resyncs_.store(0);
    underruns_.store(0);
    restarts_.store(0);
}

double VirtualMicWriter::latency() const noexcept
{
    return (leadFrames() + kHalfTaps / nominalStep_) / kDriverRate;
}

bool VirtualMicWriter::readState(Snapshot& s) const noexcept
{
    const auto& st = shared_->mics[mic_];
    for (int attempt = 0; attempt < 4; ++attempt) {
        const std::int32_t seq = st.seq;
        std::atomic_thread_fence(std::memory_order_acquire);
        if (seq & 1) continue; // the driver is updating
        s.active = st.active;
        s.readFrames = st.readFrames;
        s.stampQpc = st.stampQpc;
        s.startCount = st.startCount;
        std::atomic_thread_fence(std::memory_order_acquire); // the reads above before the re-check
        if (st.seq == seq) return true;
    }
    return false;
}

void VirtualMicWriter::publish(std::int64_t frames) noexcept
{
    // Audio before the count that makes it visible.
    std::atomic_thread_fence(std::memory_order_release);
    shared_->mics[mic_].writeFrames = frames;
}

void VirtualMicWriter::zero(std::int64_t from, std::int64_t to) noexcept
{
    from = std::max(from, to - kRingFrames);
    ezm_i32* ring = shared_->rings[mic_];
    for (std::int64_t f = from; f < to; ++f) {
        const auto index = (static_cast<std::uint64_t>(f) & kRingMask) * kChannels;
        for (int c = 0; c < kChannels; ++c) ring[index + static_cast<std::uint64_t>(c)] = 0;
    }
}

void VirtualMicWriter::resync(Resync kind, double driverNow, std::int64_t notBefore) noexcept
{
    // The lead is measured on the smooth timelines, so that is where it is re-set; but
    // never before frames the driver has already taken.
    const auto old = written_;
    const auto next = std::max<std::int64_t>(notBefore, static_cast<std::int64_t>(std::ceil(driverNow + target_)));
    switch (kind) {
    case Resync::Restart:
        // A new stream: whatever the ring holds is from before. Hide it all, clear it.
        publish(0);
        zero(next - kRingFrames, next);
        break;
    case Resync::TooLittle:
        // The driver caught up (or read silence): leave a gap of silence, never stale audio.
        publish(std::min(old, next));
        if (next > old) zero(old, next);
        break;
    case Resync::TooMuch:
        // Skip back: frames from `next` on are rewritten from now on.
        publish(std::min(old, next));
        break;
    }
    written_ = next;
    // The loop goes on from the lead as it now is (more than the target when the driver's
    // published position forced a later start); only a new stream re-learns from scratch.
    lead_ = static_cast<double>(next) - driverNow;
    if (kind == Resync::Restart) lock_ = 0.0;
    resyncs_.fetch_add(1, std::memory_order_relaxed);
}

void VirtualMicWriter::write(const float* const* in, int numFrames, double now) noexcept
{
    if (shared_ == nullptr || numFrames <= 0) return;

    // Keep the interpolator's history, streaming or not.
    for (int c = 0; c < kChannels; ++c) {
        float* h = history_[c].data();
        const float* src = in != nullptr ? in[c] : nullptr;
        for (int i = 0; i < numFrames; ++i) h[(inWritten_ + static_cast<std::uint64_t>(i)) & historyMask_] = src ? src[i] : 0.0f;
    }
    inWritten_ += static_cast<std::uint64_t>(numFrames);
    const double engineNow = engineDll_.update(now, lastBlock_ > 0 ? lastBlock_ : numFrames, 1.0 / engineRate_);
    lastBlock_ = numFrames;

    Snapshot s;
    if (!readState(s)) s = last_; // the driver kept updating (rare): use what we saw last
    last_ = s;
    // Anyone may write this memory: take only a plausible driver state (a position below
    // 2^40 frames, about 260 days, and a stamp within ten seconds of now).
    const double stampTime = static_cast<double>(s.stampQpc) / qpcFrequency_;
    const bool plausible = s.readFrames >= 0 && s.readFrames < (std::int64_t{ 1 } << 40) && std::abs(stampTime - now) < 10.0;
    if (s.active == 0 || !plausible) {
        if (active_) publish(std::min(written_, std::max<std::int64_t>(0, s.readFrames))); // nothing stale on a resume
        active_ = false;
        streaming_.store(false, std::memory_order_relaxed);
        return;
    }

    // A new driver stream (or the first one we see): lock on afresh.
    const bool restarted = !active_ || s.startCount != lastStartCount_ || s.readFrames < lastReadFrames_;
    if (restarted) {
        driverDll_ = {};
        lastReadFrames_ = s.readFrames;
        lastStartCount_ = s.startCount;
        anchorTime_ = driverDll_.update(stampTime, 0.0, 1.0 / kDriverRate);
        anchorFrames_ = static_cast<double>(s.readFrames);
        if (!everLocked_) integral_ = 0.0; // the engine's clock drift is kept across driver restarts
        target_ = initialTarget_;
        targetLead_.store(target_, std::memory_order_relaxed);
        restarts_.fetch_add(1, std::memory_order_relaxed);
        // This block's audio goes out first.
        readPos_ = static_cast<double>(inWritten_ - static_cast<std::uint64_t>(numFrames) - static_cast<std::uint64_t>(kHalfTaps) - 1);
        resync(Resync::Restart, driverPosition(engineNow), std::max<std::int64_t>(0, s.readFrames));
        active_ = everLocked_ = true;
        streaming_.store(true, std::memory_order_relaxed);
    } else if (s.readFrames != lastReadFrames_) {
        // The driver read on: a new point on its timeline (stamps jitter by up to a
        // millisecond, the DLL smooths them).
        if (s.readFrames > written_) {
            // It took frames we had not written yet: they went out as silence.
            underruns_.fetch_add(1, std::memory_order_relaxed);
            target_ = std::min(maxTarget_, target_ + growStep_);
            targetLead_.store(target_, std::memory_order_relaxed);
            calm_ = 0.0;
        }
        // The DLL starts wide (3 Hz) to learn a new stream's timeline within seconds and
        // narrows to 0.1 Hz, where the stamps' millisecond jitter no longer shows.
        const double bandwidth = std::max(0.1, 3.0 * std::exp(-lock_ / 3.0));
        anchorTime_ = driverDll_.update(stampTime, static_cast<double>(s.readFrames - lastReadFrames_), 1.0 / kDriverRate, bandwidth);
        anchorFrames_ = static_cast<double>(s.readFrames);
        lastReadFrames_ = s.readFrames;
        if (!std::isfinite(anchorTime_) || !(driverDll_.e2 > 0.5 / kDriverRate && driverDll_.e2 < 2.0 / kDriverRate)) {
            // Nonsense stamps: start the timeline afresh from this one.
            driverDll_ = {};
            anchorTime_ = driverDll_.update(stampTime, 0.0, 1.0 / kDriverRate);
        }
    }

    // Lead now, on the smooth timelines of both clocks.
    const double driverNow = driverPosition(engineNow);
    const double leadNow = static_cast<double>(written_) - driverNow;
    // Hard check on the real clocks too: a late block or a driver that ran ahead.
    const double leadReal = static_cast<double>(written_) - std::max(driverPosition(now), static_cast<double>(s.readFrames));
    if (!restarted) {
        if (leadNow < target_ - threshold_ || leadReal < 0.0)
            // The published position can be a millisecond (plus the stamp's age) behind the
            // driver's real one: start a little after it.
            resync(Resync::TooLittle, driverNow, s.readFrames + kPeriodFrames);
        else if (leadNow > target_ + 2.0 * threshold_)
            resync(Resync::TooMuch, driverNow, s.readFrames);
    }

    // PI control of the resampling ratio on the lead (as in ClockBridge::pull). With
    // x = lead - target and the drift fed forward, x' = -Fs * (kP*x + I), I' = kI*x: a
    // second-order loop with natural frequency w and damping z. Too much lead -> larger
    // steps -> fewer frames per block. Gain scheduling: w starts at 0.2 rad/s and glides
    // down to 0.1 rad/s; the lead is measured on smooth timelines, so even the final
    // loop moves the ratio by only a few ppm (no audible pitch change).
    const double dt = numFrames / engineRate_;
    lock_ += dt;
    calm_ += dt;
    if (calm_ > 30.0 && target_ > initialTarget_) {
        target_ = std::max(initialTarget_, target_ - 0.25 * growStep_);
        targetLead_.store(target_, std::memory_order_relaxed);
        calm_ = 0.0;
    }
    const double w = std::max(0.1, 0.2 * std::exp(-lock_ / 20.0));
    constexpr double z = 1.0;
    const double kP = 2.0 * z * w / kDriverRate;
    const double kI = w * w / kDriverRate;
    lead_ += (1.0 - std::exp(-dt * 8.0 * w)) * (static_cast<double>(written_) - driverPosition(engineNow) - lead_);
    const double x = lead_ - target_;
    integral_ = std::clamp(integral_ + kI * x * dt, -0.002, 0.002);
    const double correction = std::clamp(kP * x + integral_, -0.003, 0.003);
    // Feed-forward: the two DLLs measure both clocks against QPC, so their ratio is the
    // drift; the PI loop only trims what is left (and the lead itself).
    double measured = nominalStep_;
    if (driverDll_.started && engineDll_.started && engineDll_.e2 > 0.0) {
        measured = driverDll_.e2 / engineDll_.e2;
        if (std::abs(measured / nominalStep_ - 1.0) > 0.002) measured = nominalStep_; // not plausible (yet)
    }
    // Callback jitter leaves a little noise on the DLLs' periods: smooth over seconds.
    drift_ += (1.0 - std::exp(-dt / 2.0)) * (measured - drift_);
    const double step = drift_ * (1.0 + correction);

    // Resample into the ring: every driver frame needs kHalfTaps engine frames after it.
    if (static_cast<double>(inWritten_) - readPos_ > static_cast<double>(historyMask_ + 1) - kHalfTaps)
        readPos_ = static_cast<double>(inWritten_ - static_cast<std::uint64_t>(kHalfTaps) - 1); // cannot happen; stay safe
    ezm_i32* ring = shared_->rings[mic_];
    const auto limit = static_cast<double>(inWritten_ - static_cast<std::uint64_t>(kHalfTaps));
    std::int64_t frame = written_;
    while (std::floor(readPos_) < limit) {
        const auto index = (static_cast<std::uint64_t>(frame) & kRingMask) * kChannels;
        for (int c = 0; c < kChannels; ++c)
            ring[index + static_cast<std::uint64_t>(c)] = toPcm32(kernel_.sample(history_[c].data(), historyMask_, readPos_));
        ++frame;
        readPos_ += step;
    }
    written_ = frame;
    publish(written_);

    ratio_.store(step, std::memory_order_relaxed);
    leadAverage_.store(lead_, std::memory_order_relaxed);
}

} // namespace ezm
