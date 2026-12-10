// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#include "ezm/CameraFrame.h"

#include <algorithm>
#include <cstring>

namespace ezm::camera {

FrameWriter::FrameWriter(void* section) noexcept
    : header_(static_cast<SharedHeader*>(section)), frame_(static_cast<std::uint8_t*>(section) + kFrameOffset)
{
    // Constant fields: written by EZM every time (the media source may have created the
    // section, zeroed), read only after the first sequence change.
    header_->version = kVersion;
    header_->width = kWidth;
    header_->height = kHeight;
    header_->stride = kStride;
    header_->frameOffset = static_cast<std::uint32_t>(kFrameOffset);
    std::atomic_thread_fence(std::memory_order_release);
    header_->magic = kMagic;
}

void FrameWriter::write(const std::uint8_t* bgra, std::size_t srcStride, std::uint64_t now) noexcept
{
    const std::uint32_t seq = header_->sequence.load(std::memory_order_relaxed) | 1u; // odd: writing
    header_->sequence.store(seq, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);
    for (std::uint32_t row = 0; row < kHeight; ++row)
        std::memcpy(frame_ + std::size_t{ row } * kStride, bgra + row * srcStride, kStride);
    header_->hasFrame.store(1, std::memory_order_relaxed);
    header_->sequence.store(seq + 1, std::memory_order_release);
    header_->heartbeat.store(now, std::memory_order_release);
}

void FrameWriter::clear(std::uint64_t now) noexcept
{
    const std::uint32_t seq = header_->sequence.load(std::memory_order_relaxed) | 1u;
    header_->sequence.store(seq, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);
    header_->hasFrame.store(0, std::memory_order_relaxed);
    header_->sequence.store(seq + 1, std::memory_order_release);
    header_->heartbeat.store(now, std::memory_order_release);
}

void FrameWriter::heartbeat(std::uint64_t now, std::uint32_t processId) noexcept
{
    if (processId != 0) header_->writerProcess.store(processId, std::memory_order_relaxed);
    header_->heartbeat.store(now, std::memory_order_release);
}

FrameReader::Poll FrameReader::poll(const void* section, std::uint64_t now)
{
    Poll result;
    const auto* header = static_cast<const SharedHeader*>(section);
    bool alive = false, copied = false;
    if (header != nullptr && header->magic == kMagic && header->version == kVersion && header->width == kWidth
        && header->height == kHeight && header->stride == kStride && header->frameOffset == kFrameOffset) {
        const std::uint64_t beat = header->heartbeat.load(std::memory_order_acquire);
        // A heartbeat from the future (clock set back) counts as alive.
        alive = beat != 0 && (now < beat || now - beat <= kHeartbeatTimeout);
        const std::uint32_t seq = header->sequence.load(std::memory_order_acquire);
        if (alive && seq != 0 && seq != lastSequence_) {
            // Copy, then check that EZM did not write meanwhile; otherwise try again at the
            // next poll and keep showing the previous frame.
            const auto* frame = static_cast<const std::uint8_t*>(section) + kFrameOffset;
            const std::uint32_t before = header->sequence.load(std::memory_order_acquire);
            if ((before & 1u) == 0) {
                const bool hasFrame = header->hasFrame.load(std::memory_order_relaxed) != 0;
                if (hasFrame) {
                    scratch_.resize(kFrameBytes);
                    std::memcpy(scratch_.data(), frame, kFrameBytes);
                }
                std::atomic_thread_fence(std::memory_order_acquire);
                if (header->sequence.load(std::memory_order_relaxed) == before) {
                    lastSequence_ = before;
                    hasFrame_ = hasFrame;
                    if (hasFrame) frame_.swap(scratch_);
                    copied = hasFrame;
                }
            }
        }
    }
    const bool live = alive && hasFrame_ && !frame_.empty();
    result.changed = first_ || live != live_ || (live && copied);
    first_ = false;
    live_ = live;
    result.live = live;
    return result;
}

void FrameReader::reset() noexcept
{
    lastSequence_ = 0;
    hasFrame_ = false;
    live_ = false;
    first_ = true;
}

namespace {

inline std::uint8_t clamp8(int v) noexcept { return static_cast<std::uint8_t>(std::clamp(v, 0, 255)); }

// BT.709 limited range, 8-bit fixed point (x 256).
inline int lumaOf(int r, int g, int b) noexcept { return ((47 * r + 157 * g + 16 * b + 128) >> 8) + 16; }

} // namespace

void bgraToNv12(const std::uint8_t* bgra, std::size_t stride, int width, int height, std::uint8_t* y, std::size_t yPitch,
                std::uint8_t* uv, std::size_t uvPitch) noexcept
{
    for (int row = 0; row < height; ++row) {
        const std::uint8_t* s = bgra + static_cast<std::size_t>(row) * stride;
        std::uint8_t* d = y + static_cast<std::size_t>(row) * yPitch;
        for (int x = 0; x < width; ++x, s += 4) d[x] = clamp8(lumaOf(s[2], s[1], s[0]));
    }
    for (int row = 0; row < height / 2; ++row) {
        const std::uint8_t* s0 = bgra + static_cast<std::size_t>(2 * row) * stride;
        const std::uint8_t* s1 = s0 + stride;
        std::uint8_t* d = uv + static_cast<std::size_t>(row) * uvPitch;
        for (int x = 0; x < width / 2; ++x) {
            const std::uint8_t* a = s0 + 8 * x;
            const std::uint8_t* c = s1 + 8 * x;
            const int b = a[0] + a[4] + c[0] + c[4];
            const int g = a[1] + a[5] + c[1] + c[5];
            const int r = a[2] + a[6] + c[2] + c[6];
            // Sums of four pixels: divide by 4 * 256.
            d[2 * x] = clamp8(((-26 * r - 87 * g + 113 * b + 512) >> 10) + 128);
            d[2 * x + 1] = clamp8(((113 * r - 103 * g - 10 * b + 512) >> 10) + 128);
        }
    }
}

void nv12ToBgra(const std::uint8_t* y, std::size_t yPitch, const std::uint8_t* uv, std::size_t uvPitch, int width, int height,
                std::uint8_t* bgra, std::size_t stride) noexcept
{
    for (int row = 0; row < height; ++row) {
        const std::uint8_t* ys = y + static_cast<std::size_t>(row) * yPitch;
        const std::uint8_t* uvs = uv + static_cast<std::size_t>(row / 2) * uvPitch;
        std::uint8_t* d = bgra + static_cast<std::size_t>(row) * stride;
        for (int x = 0; x < width; ++x, d += 4) {
            const int c = (ys[x] - 16) * 298; // x 256 / 0.859
            const int u = uvs[2 * (x / 2)] - 128;
            const int v = uvs[2 * (x / 2) + 1] - 128;
            d[0] = clamp8((c + 541 * u + 128) >> 8);
            d[1] = clamp8((c - 55 * u - 136 * v + 128) >> 8);
            d[2] = clamp8((c + 459 * v + 128) >> 8);
            d[3] = 255;
        }
    }
}

void renderIdleFrame(std::uint8_t* bgra, std::size_t stride, int width, int height) noexcept
{
    // EZM's window background and a muted grey for the letters.
    constexpr std::uint8_t kBack[4] = { 0x26, 0x1f, 0x1c, 0xff };
    constexpr std::uint8_t kMark[4] = { 0x70, 0x6a, 0x64, 0xff };
    for (int row = 0; row < height; ++row) {
        std::uint8_t* d = bgra + static_cast<std::size_t>(row) * stride;
        for (int x = 0; x < width; ++x) std::memcpy(d + 4 * x, kBack, 4);
    }
    // 5 x 7 glyphs for E, Z and M.
    static constexpr std::uint8_t kGlyphs[3][7] = {
        { 0b11111, 0b10000, 0b10000, 0b11110, 0b10000, 0b10000, 0b11111 },
        { 0b11111, 0b00001, 0b00010, 0b00100, 0b01000, 0b10000, 0b11111 },
        { 0b10001, 0b11011, 0b10101, 0b10101, 0b10001, 0b10001, 0b10001 },
    };
    const int cell = std::max(1, height / 120); // 6 px at 720p: the word is 102 x 42 px
    const int wordWidth = (3 * 5 + 2 * 2) * cell;
    const int x0 = (width - wordWidth) / 2, y0 = (height - 7 * cell) / 2;
    for (int g = 0; g < 3; ++g)
        for (int gy = 0; gy < 7; ++gy)
            for (int gx = 0; gx < 5; ++gx) {
                if ((kGlyphs[g][gy] & (0b10000 >> gx)) == 0) continue;
                for (int py = 0; py < cell; ++py)
                    for (int px = 0; px < cell; ++px) {
                        const int x = x0 + (g * 7 + gx) * cell + px, yy = y0 + gy * cell + py;
                        if (x >= 0 && x < width && yy >= 0 && yy < height)
                            std::memcpy(bgra + static_cast<std::size_t>(yy) * stride + 4 * x, kMark, 4);
                    }
            }
}

} // namespace ezm::camera
