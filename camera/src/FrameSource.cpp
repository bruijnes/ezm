// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#include "FrameSource.h"

#include <sddl.h>

#include <cstdlib>
#include <cstring>

namespace ezmcam {

using namespace ezm::camera;

FrameSource::FrameSource() : idle_(kFrameBytes)
{
    renderIdleFrame(idle_.data(), kStride, static_cast<int>(kWidth), static_cast<int>(kHeight));
    bgra_ = idle_.data();
}

FrameSource::~FrameSource() { closeSection(); }

void FrameSource::closeSection()
{
    if (view_ != nullptr) UnmapViewOfFile(view_);
    if (section_ != nullptr) CloseHandle(section_);
    view_ = nullptr;
    section_ = nullptr;
}

void FrameSource::openSection()
{
    const ULONGLONG now = GetTickCount64();
    if (now < nextOpenAttempt_) return;
    nextOpenAttempt_ = now + 500;

    HANDLE section = OpenFileMappingW(FILE_MAP_READ, FALSE, kSectionName);
    if (section == nullptr) {
        // EZM (a user process) may not create a global section, but the Frame Server's
        // Local Service account may: create it here, for EZM to open and write. Access:
        // the system and services, administrators, and the signed-in (interactive) user.
        PSECURITY_DESCRIPTOR sd = nullptr;
        if (ConvertStringSecurityDescriptorToSecurityDescriptorW(L"D:P(A;;GA;;;SY)(A;;GA;;;BA)(A;;GA;;;LS)(A;;GRGW;;;IU)",
                                                                 SDDL_REVISION_1, &sd, nullptr)) {
            SECURITY_ATTRIBUTES sa = { sizeof sa, sd, FALSE };
            section = CreateFileMappingW(INVALID_HANDLE_VALUE, &sa, PAGE_READWRITE, 0, static_cast<DWORD>(kSectionBytes),
                                         kSectionName);
            const DWORD error = GetLastError();
            LocalFree(sd);
            trace(L"FrameSource: create section: %p (error %lu)", section, section != nullptr ? 0ul : error);
        }
    }
    if (section == nullptr) return;
    const void* view = MapViewOfFile(section, FILE_MAP_READ, 0, 0, kSectionBytes);
    if (view == nullptr) {
        CloseHandle(section);
        return;
    }
    section_ = section;
    view_ = view;
    reader_.reset();
    trace(L"FrameSource: section mapped");
}

void FrameSource::refresh()
{
    if (view_ == nullptr) openSection();
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    const std::uint64_t now = (static_cast<std::uint64_t>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
    const auto poll = reader_.poll(view_, now);
    if (poll.changed) {
        if (poll.live != live_) trace(L"FrameSource: %s", poll.live ? L"EZM frame" : L"idle frame");
        live_ = poll.live;
        bgra_ = live_ ? reader_.frame().data() : idle_.data();
        nv12Valid_ = false;
    }
}

HRESULT FrameSource::copyTo(Format format, BYTE* dest, LONG pitch, DWORD length)
{
    if (dest == nullptr) return E_POINTER;
    refresh();
    const std::size_t rowBytes = format == Format::Rgb32 ? kStride : kWidth;
    const std::size_t absPitch = static_cast<std::size_t>(std::labs(pitch));
    const std::size_t rows = format == Format::Rgb32 ? kHeight : kHeight * 3 / 2;
    if (absPitch < rowBytes || static_cast<std::size_t>(length) < absPitch * rows) return MF_E_BUFFERTOOSMALL;

    if (format == Format::Rgb32) {
        for (std::uint32_t row = 0; row < kHeight; ++row)
            std::memcpy(dest + static_cast<std::ptrdiff_t>(row) * pitch, bgra_ + std::size_t{ row } * kStride, kStride);
        return S_OK;
    }
    if (!nv12Valid_) {
        nv12_.resize(std::size_t{ kWidth } * kHeight * 3 / 2);
        bgraToNv12(bgra_, kStride, static_cast<int>(kWidth), static_cast<int>(kHeight), nv12_.data(), kWidth,
                   nv12_.data() + std::size_t{ kWidth } * kHeight, kWidth);
        nv12Valid_ = true;
    }
    // Y rows, then the UV rows straight after them in the buffer.
    for (std::size_t row = 0; row < rows; ++row)
        std::memcpy(dest + static_cast<std::ptrdiff_t>(row) * pitch, nv12_.data() + row * kWidth, kWidth);
    return S_OK;
}

} // namespace ezmcam
