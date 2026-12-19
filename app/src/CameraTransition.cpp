// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#include "CameraTransition.h"

#include <algorithm>

#if defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
#include <emmintrin.h>
#define EZM_TRANSITION_SSE2 1
#endif

namespace transition {

int sanitize(int ms) noexcept { return std::clamp(ms, 0, kMaxMs); }

void blendScalar(const std::uint32_t* a, const std::uint32_t* b, std::uint32_t* out, std::size_t pixels, int weight) noexcept
{
    // Two channels per multiply (blue and red, then green and alpha): each lane's sum stays
    // under 255 * 256, so it never carries into the next.
    const auto wb = static_cast<std::uint32_t>(std::clamp(weight, 0, kOne));
    const auto wa = static_cast<std::uint32_t>(kOne) - wb;
    for (std::size_t i = 0; i < pixels; ++i) {
        const std::uint32_t x = a[i], y = b[i];
        const std::uint32_t rb = (((x & 0x00ff00ffu) * wa + (y & 0x00ff00ffu) * wb) >> 8) & 0x00ff00ffu;
        const std::uint32_t ag = (((x >> 8) & 0x00ff00ffu) * wa + ((y >> 8) & 0x00ff00ffu) * wb) & 0xff00ff00u;
        out[i] = rb | ag;
    }
}

void blend(const std::uint32_t* a, const std::uint32_t* b, std::uint32_t* out, std::size_t pixels, int weight) noexcept
{
#if EZM_TRANSITION_SSE2
    // Four pixels at a time, each byte widened to 16 bits: a * (256 - w) + b * w fits in an
    // unsigned 16-bit lane (wrapping as signed in between does not matter), then >> 8.
    const int w = std::clamp(weight, 0, kOne);
    const __m128i wa = _mm_set1_epi16(static_cast<short>(kOne - w));
    const __m128i wb = _mm_set1_epi16(static_cast<short>(w));
    const __m128i zero = _mm_setzero_si128();
    std::size_t i = 0;
    for (; i + 4 <= pixels; i += 4) {
        const __m128i va = _mm_loadu_si128(reinterpret_cast<const __m128i*>(a + i));
        const __m128i vb = _mm_loadu_si128(reinterpret_cast<const __m128i*>(b + i));
        const __m128i lo = _mm_srli_epi16(_mm_add_epi16(_mm_mullo_epi16(_mm_unpacklo_epi8(va, zero), wa),
                                                        _mm_mullo_epi16(_mm_unpacklo_epi8(vb, zero), wb)),
                                          8);
        const __m128i hi = _mm_srli_epi16(_mm_add_epi16(_mm_mullo_epi16(_mm_unpackhi_epi8(va, zero), wa),
                                                        _mm_mullo_epi16(_mm_unpackhi_epi8(vb, zero), wb)),
                                          8);
        _mm_storeu_si128(reinterpret_cast<__m128i*>(out + i), _mm_packus_epi16(lo, hi));
    }
    blendScalar(a + i, b + i, out + i, pixels - i, w);
#else
    blendScalar(a, b, out, pixels, weight);
#endif
}

Fade::From Fade::start(std::int64_t nowMs, int durationMs, bool targetReady) noexcept
{
    const From from = phase_ == Phase::Idle ? From::Shown : weight_ == 0 ? From::Held : From::Mix;
    if (durationMs <= 0) {
        cancel();
        return from;
    }
    durationMs_ = durationMs;
    weight_ = 0;
    since_ = nowMs;
    phase_ = targetReady ? Phase::Fading : Phase::Waiting;
    return from;
}

void Fade::targetReady(std::int64_t nowMs) noexcept
{
    if (phase_ != Phase::Waiting) return;
    phase_ = Phase::Fading;
    since_ = nowMs;
}

int Fade::update(std::int64_t nowMs) noexcept
{
    if (phase_ == Phase::Waiting) {
        if (nowMs - since_ < kFirstFrameWaitMs) return weight_;
        // Waited long enough: the mix begins where the wait ended.
        phase_ = Phase::Fading;
        since_ += kFirstFrameWaitMs;
    }
    if (phase_ == Phase::Fading) {
        const auto elapsed = std::max<std::int64_t>(0, nowMs - since_);
        if (elapsed >= durationMs_) {
            cancel();
        } else {
            weight_ = static_cast<int>(elapsed * kOne / durationMs_);
        }
    }
    return weight_;
}

void Fade::cancel() noexcept
{
    phase_ = Phase::Idle;
    weight_ = kOne;
}

} // namespace transition
