// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#include "GifCompose.h"

#include <algorithm>
#include <limits>

namespace anim {

Disposal disposalFromCode(int code) noexcept
{
    switch (code) {
    case 2: return Disposal::Background;
    case 3: return Disposal::Previous;
    default: return Disposal::Keep;
    }
}

int delayMs(int centiseconds) noexcept { return centiseconds <= 1 ? 100 : centiseconds * 10; }

int playsFromLoopCount(bool present, int loopCount) noexcept
{
    if (!present || loopCount <= 0) return 0;
    return loopCount + 1;
}

// --- Canvas ------------------------------------------------------------------------------

Canvas::Canvas(int width, int height)
    : width_(std::max(0, width)), height_(std::max(0, height)),
      pixels_(static_cast<std::size_t>(width_) * static_cast<std::size_t>(height_), 0u)
{
}

namespace {

// Premultiplied "source over destination", per channel (alpha included).
inline std::uint32_t over(std::uint32_t s, std::uint32_t d) noexcept
{
    const std::uint32_t sa = s >> 24;
    if (sa == 255) return s;
    if (sa == 0 && (s & 0x00ffffffu) == 0) return d;
    const std::uint32_t k = 255 - sa;
    std::uint32_t out = 0;
    for (int shift = 0; shift < 32; shift += 8) {
        const std::uint32_t c = ((s >> shift) & 0xffu) + (((d >> shift) & 0xffu) * k + 127) / 255;
        out |= std::min<std::uint32_t>(c, 255u) << shift;
    }
    return out;
}

} // namespace

void Canvas::draw(const std::uint32_t* framePixels, int stride, Rect rect, Disposal disposal)
{
    const auto index = [this](int x, int y) {
        return static_cast<std::size_t>(y) * static_cast<std::size_t>(width_) + static_cast<std::size_t>(x);
    };

    // The previous frame's disposal.
    if (last_.w > 0 && last_.h > 0) {
        if (lastDisposal_ == Disposal::Background) {
            for (int y = last_.y; y < last_.y + last_.h; ++y)
                std::fill_n(pixels_.begin() + static_cast<std::ptrdiff_t>(index(last_.x, y)), last_.w, 0u);
        } else if (lastDisposal_ == Disposal::Previous && saved_.size() == static_cast<std::size_t>(last_.w) * static_cast<std::size_t>(last_.h)) {
            for (int y = 0; y < last_.h; ++y)
                std::copy_n(saved_.begin() + static_cast<std::ptrdiff_t>(y) * last_.w, last_.w,
                            pixels_.begin() + static_cast<std::ptrdiff_t>(index(last_.x, last_.y + y)));
        }
    }

    // This frame's area on the canvas.
    const int x0 = std::max(0, rect.x), y0 = std::max(0, rect.y);
    const int x1 = std::min(width_, rect.x + std::max(0, rect.w)), y1 = std::min(height_, rect.y + std::max(0, rect.h));
    Rect clipped{ x0, y0, std::max(0, x1 - x0), std::max(0, y1 - y0) };
    if (framePixels == nullptr) clipped = {};

    if (disposal == Disposal::Previous) {
        saved_.resize(static_cast<std::size_t>(clipped.w) * static_cast<std::size_t>(clipped.h));
        for (int y = 0; y < clipped.h; ++y)
            std::copy_n(pixels_.begin() + static_cast<std::ptrdiff_t>(index(clipped.x, clipped.y + y)), clipped.w,
                        saved_.begin() + static_cast<std::ptrdiff_t>(y) * clipped.w);
    } else {
        saved_.clear();
    }

    for (int y = 0; y < clipped.h; ++y) {
        const std::uint32_t* src = framePixels + static_cast<std::ptrdiff_t>(clipped.y + y - rect.y) * stride + (clipped.x - rect.x);
        std::uint32_t* dst = pixels_.data() + index(clipped.x, clipped.y + y);
        for (int x = 0; x < clipped.w; ++x) dst[x] = over(src[x], dst[x]);
    }

    last_ = clipped;
    lastDisposal_ = disposal;
}

// --- Timeline ----------------------------------------------------------------------------

Timeline::Timeline(std::vector<int> durationsMs, int plays) : durations_(std::move(durationsMs)), plays_(std::max(0, plays))
{
    ends_.reserve(durations_.size());
    std::int64_t t = 0;
    for (auto& d : durations_) {
        d = std::max(1, d);
        t += d;
        ends_.push_back(t);
    }
}

std::size_t Timeline::frameAt(std::int64_t elapsedMs) const noexcept
{
    if (durations_.empty()) return 0;
    const std::int64_t length = ends_.back();
    if (elapsedMs <= 0) return 0;
    if (plays_ > 0 && elapsedMs >= length * plays_) return durations_.size() - 1;
    const std::int64_t t = elapsedMs % length;
    // The first frame that ends after t.
    return static_cast<std::size_t>(std::upper_bound(ends_.begin(), ends_.end(), t) - ends_.begin());
}

// --- Thinning ----------------------------------------------------------------------------

Thinned thinOut(const std::vector<int>& durationsMs, std::size_t maxFrames)
{
    Thinned out;
    maxFrames = std::max<std::size_t>(2, maxFrames);
    if (durationsMs.size() <= maxFrames) {
        for (std::size_t i = 0; i < durationsMs.size(); ++i) {
            out.sourceIndex.push_back(i);
            out.durationsMs.push_back(durationsMs[i]);
        }
        return out;
    }
    std::int64_t total = 0;
    for (const int d : durationsMs) total += std::max(1, d);
    // Runs of at least `target` ms; a frame that long on its own starts a run of its own
    // (so that a pause on a frame keeps showing that frame). Grows until it fits.
    for (double target = static_cast<double>(total) / static_cast<double>(maxFrames);; target *= 1.25) {
        out = {};
        std::int64_t run = 0;
        for (std::size_t i = 0; i < durationsMs.size(); ++i) {
            const int d = std::max(1, durationsMs[i]);
            if (run > 0 && (static_cast<double>(run) >= target || d >= target)) {
                out.durationsMs.push_back(static_cast<int>(std::min<std::int64_t>(run, std::numeric_limits<int>::max())));
                run = 0;
            }
            if (run == 0) out.sourceIndex.push_back(i);
            run += d;
        }
        out.durationsMs.push_back(static_cast<int>(std::min<std::int64_t>(run, std::numeric_limits<int>::max())));
        if (out.sourceIndex.size() <= maxFrames) return out;
    }
}

} // namespace anim
