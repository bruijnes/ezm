// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#pragma once

// "EZM Camera": the memory EZM shares with the camera's media source (EZMCamera.dll,
// which the Windows Camera Frame Server loads, see camera/).
//
// One named section holds a small header and the latest frame: BGRA, 8 bits per channel,
// top-down rows, kWidth x kHeight. EZM is the only writer and publishes a frame with a
// sequence lock (odd while it writes). The media source copies the frame out when the
// sequence changed and converts it to the format the app asked for (NV12 or RGB32).
// EZM also stamps a heartbeat (wall clock) about once a second; when it stops (EZM closed
// or crashed) or EZM has no image to show, the camera shows the idle frame instead.
//
// Plain C++ without platform types: the core tests run it on Linux; on Windows both EZM
// and EZMCamera.dll map the section and use these helpers.

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace ezm::camera {

inline constexpr std::uint32_t kMagic = 0x4D435A45u; // "EZCM"
inline constexpr std::uint32_t kVersion = 1;
inline constexpr std::uint32_t kWidth = 1280;
inline constexpr std::uint32_t kHeight = 720;
inline constexpr std::uint32_t kFrameRate = 30;
inline constexpr std::uint32_t kStride = kWidth * 4;
inline constexpr std::size_t kFrameOffset = 4096;
inline constexpr std::size_t kFrameBytes = std::size_t{ kStride } * kHeight;
inline constexpr std::size_t kSectionBytes = kFrameOffset + kFrameBytes;
// The section's name (Windows). The version is part of it, so that a different layout
// never meets an old peer. Global: the Frame Server runs in session 0, EZM in the user's.
inline constexpr const wchar_t* kSectionName = L"Global\\EZMCamera1";

// Heartbeat clock: 100 ns units (Windows FILETIME). After this long without a heartbeat
// the media source treats EZM as gone.
inline constexpr std::uint64_t kHeartbeatTimeout = 3ull * 10'000'000ull;

struct SharedHeader
{
    std::uint32_t magic;   // kMagic once EZM has written the header
    std::uint32_t version; // kVersion
    std::uint32_t width, height, stride;
    std::uint32_t frameOffset; // from the start of the section
    std::atomic<std::uint32_t> sequence; // odd while EZM writes; 0: never written
    std::atomic<std::uint32_t> hasFrame; // 0: EZM has nothing to show (written inside the lock)
    std::atomic<std::uint64_t> heartbeat; // EZM's wall clock at its last heartbeat (100 ns)
    std::atomic<std::uint32_t> writerProcess; // EZM's process id, for diagnostics
    std::uint32_t reserved[7];
};
static_assert(std::atomic<std::uint32_t>::is_always_lock_free && std::atomic<std::uint64_t>::is_always_lock_free);
static_assert(sizeof(SharedHeader) <= kFrameOffset);

// EZM's side. `section` points at kSectionBytes of mapped memory.
class FrameWriter
{
public:
    explicit FrameWriter(void* section) noexcept;
    // Publishes a frame (top-down BGRA rows of kWidth pixels, srcStride bytes apart).
    void write(const std::uint8_t* bgra, std::size_t srcStride, std::uint64_t now) noexcept;
    // Nothing to show: the camera shows its idle frame.
    void clear(std::uint64_t now) noexcept;
    void heartbeat(std::uint64_t now, std::uint32_t processId = 0) noexcept;

private:
    SharedHeader* header_;
    std::uint8_t* frame_;
};

// The media source's side. Not thread-safe: one reader per stream.
class FrameReader
{
public:
    struct Poll
    {
        bool live = false;    // EZM is there and has a frame: `frame` holds it
        bool changed = false; // `live` or the frame changed since the previous poll (first poll: true)
    };
    // section: the mapped memory or null (no section yet). Copies a new frame into frame().
    Poll poll(const void* section, std::uint64_t now);
    const std::vector<std::uint8_t>& frame() const noexcept { return frame_; }
    // A different section from now on (mapped afresh): forget what was seen.
    void reset() noexcept;

private:
    std::vector<std::uint8_t> frame_, scratch_;
    std::uint32_t lastSequence_ = 0;
    bool hasFrame_ = false;
    bool live_ = false;
    bool first_ = true;
};

// Colour conversions (BT.709, limited range, as the media types declare).
// NV12: a Y plane of width x height, then interleaved U/V at half resolution.
void bgraToNv12(const std::uint8_t* bgra, std::size_t stride, int width, int height, std::uint8_t* y, std::size_t yPitch,
                std::uint8_t* uv, std::size_t uvPitch) noexcept;
void nv12ToBgra(const std::uint8_t* y, std::size_t yPitch, const std::uint8_t* uv, std::size_t uvPitch, int width, int height,
                std::uint8_t* bgra, std::size_t stride) noexcept;

// The frame shown while EZM is not there or has no image: dark grey with a small "EZM".
void renderIdleFrame(std::uint8_t* bgra, std::size_t stride, int width, int height) noexcept;

} // namespace ezm::camera
