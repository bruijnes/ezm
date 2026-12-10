// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#pragma once

#include "Common.h"

#include <ezm/CameraFrame.h>

#include <cstdint>
#include <vector>

namespace ezmcam {

// The frames EZM shares (ezm/CameraFrame.h), in the format the stream delivers. Falls
// back to the idle frame while EZM is not there. Not thread-safe: the stream calls it
// under its lock.
class FrameSource
{
public:
    enum class Format { Nv12, Rgb32 };

    FrameSource();
    ~FrameSource();
    FrameSource(const FrameSource&) = delete;
    FrameSource& operator=(const FrameSource&) = delete;

    // Copies the current frame into a locked buffer (pitch: bytes per row of the buffer;
    // NV12: the UV plane follows the Y plane at pitch * height).
    HRESULT copyTo(Format format, BYTE* dest, LONG pitch, DWORD length);
    bool live() const noexcept { return live_; }

private:
    void refresh();
    void openSection();
    void closeSection();

    HANDLE section_ = nullptr;
    const void* view_ = nullptr;
    ULONGLONG nextOpenAttempt_ = 0;
    ezm::camera::FrameReader reader_;
    bool live_ = false;
    std::vector<std::uint8_t> idle_;  // BGRA
    std::vector<std::uint8_t> nv12_;  // the current frame converted, when asked for NV12
    bool nv12Valid_ = false;
    const std::uint8_t* bgra_ = nullptr; // the current frame (reader's or idle)
};

} // namespace ezmcam
