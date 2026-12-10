// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#include "ezm/VirtualEndpointReader.h"

#include <algorithm>
#include <atomic>
#include <cstring>

namespace ezm {

namespace {

constexpr int kScratchFrames = 4096;        // ~85 ms: far more than the driver writes between two engine blocks
constexpr int kLegacyPeriod = 480;          // drivers without periodFrames publish when Windows asks: every 10 ms
constexpr std::int64_t kMaxLag = EZM_RING_FRAMES / 2; // older frames may already be overwritten

float readSample(const unsigned char* p, std::uint32_t formatTag, std::uint32_t bytes) noexcept
{
    if (formatTag == EZM_FORMAT_FLOAT) {
        float f;
        std::memcpy(&f, p, sizeof f);
        return f;
    }
    switch (bytes) {
    case 2: {
        std::int16_t v;
        std::memcpy(&v, p, sizeof v);
        return static_cast<float>(v) * (1.0f / 32768.0f);
    }
    case 3: {
        const auto v = static_cast<std::int32_t>(static_cast<std::uint32_t>(p[0]) << 8 | static_cast<std::uint32_t>(p[1]) << 16
                                                 | static_cast<std::uint32_t>(p[2]) << 24);
        return static_cast<float>(v) * (1.0f / 2147483648.0f);
    }
    case 4: {
        std::int32_t v;
        std::memcpy(&v, p, sizeof v);
        return static_cast<float>(v) * (1.0f / 2147483648.0f);
    }
    default:
        return 0.0f;
    }
}

} // namespace

void VirtualEndpointReader::prepare(const EZM_SHARED* shared, int endpoint, double targetRate, int maxConsumerBlock)
{
    shared_ = shared;
    endpoint_ = std::clamp(endpoint, 0, EZM_MAX_ENDPOINTS - 1);
    qpcFrequency_ = shared != nullptr && shared->qpcFrequency > 0 ? static_cast<double>(shared->qpcFrequency) : 1.0;
    // The bridge buffers two of the driver's publishing periods: ~1 ms each with the
    // millisecond timer, so the input adds only a few milliseconds.
    const auto period = shared != nullptr ? static_cast<int>(shared->endpoints[endpoint_].periodFrames) : 0;
    bridge_.prepare(kChannels, kSourceRate, targetRate, maxConsumerBlock,
                    period > 0 && period <= kLegacyPeriod ? period : kLegacyPeriod);
    for (auto& s : scratch_) s.assign(kScratchFrames, 0.0f);
    streaming_ = false;
    readFrames_ = 0;
}

bool VirtualEndpointReader::readState(Snapshot& s) const noexcept
{
    const auto& st = shared_->endpoints[endpoint_];
    for (int attempt = 0; attempt < 4; ++attempt) {
        const std::int32_t seq = st.seq;
        std::atomic_thread_fence(std::memory_order_acquire);
        if (seq & 1) continue; // the driver is updating
        s.active = st.active;
        s.writeFrames = st.writeFrames;
        s.stampQpc = st.stampQpc;
        s.formatTag = st.formatTag;
        s.bitsPerSample = st.bitsPerSample;
        s.channels = st.channels;
        s.blockAlign = st.blockAlign;
        s.sampleRate = st.sampleRate;
        std::atomic_thread_fence(std::memory_order_acquire); // the reads above before the re-check
        if (st.seq == seq) return true;
    }
    return false;
}

bool VirtualEndpointReader::usable(const Snapshot& s) const noexcept
{
    if (s.active == 0 || s.sampleRate != static_cast<std::uint32_t>(kSourceRate)) return false;
    if (s.channels < 1 || s.channels > 2 || s.blockAlign == 0 || s.blockAlign > EZM_MAX_BLOCK_ALIGN) return false;
    if (s.blockAlign % s.channels != 0) return false;
    const auto bytes = s.blockAlign / s.channels;
    return s.formatTag == EZM_FORMAT_FLOAT ? bytes == 4 : (s.formatTag == EZM_FORMAT_PCM && bytes >= 2 && bytes <= 4);
}

void VirtualEndpointReader::convert(const Snapshot& s, std::int64_t first, int frames) noexcept
{
    const unsigned char* ring = shared_->rings[endpoint_];
    const auto bytes = s.blockAlign / s.channels;
    for (int i = 0; i < frames; ++i) {
        const auto index = static_cast<std::size_t>((first + i) % EZM_RING_FRAMES);
        const unsigned char* frame = ring + index * s.blockAlign;
        const float left = readSample(frame, s.formatTag, bytes);
        const float right = s.channels > 1 ? readSample(frame + bytes, s.formatTag, bytes) : left;
        scratch_[0][static_cast<std::size_t>(i)] = left;
        scratch_[1][static_cast<std::size_t>(i)] = right;
    }
}

void VirtualEndpointReader::pull(float* const* out, int numFrames, double now) noexcept
{
    Snapshot s;
    if (shared_ == nullptr || !readState(s) || !usable(s)) {
        // Nothing plays to this device: silence. The next stream starts from a clean bridge.
        streaming_ = false;
        for (int c = 0; c < kChannels; ++c) std::fill(out[c], out[c] + numFrames, 0.0f);
        return;
    }

    if (!streaming_) {
        bridge_.reset();
        readFrames_ = s.writeFrames;
        streaming_ = true;
    }

    if (s.writeFrames != readFrames_) {
        const std::int64_t available = s.writeFrames - readFrames_;
        if (available < 0 || available > kMaxLag) {
            // The stream restarted, or this reader fell far behind: start over at "now".
            bridge_.reset();
        } else {
            // A burst larger than the scratch keeps its newest part (the bridge re-syncs).
            const int frames = static_cast<int>(std::min<std::int64_t>(available, kScratchFrames));
            convert(s, s.writeFrames - frames, frames);
            const float* channels[kChannels] = { scratch_[0].data(), scratch_[1].data() };
            bridge_.push(channels, frames, static_cast<double>(s.stampQpc) / qpcFrequency_);
        }
        readFrames_ = s.writeFrames;
    }
    bridge_.pull(out, numFrames, now);
}

} // namespace ezm
