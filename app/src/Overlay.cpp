// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#include "Overlay.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>

namespace overlay {

namespace {

// BT.709 Cb and Cr (limited range, as OBS's chroma key) in 1/65536 per 8-bit channel value,
// with 128 added: 16..240 for any colour.
constexpr int fixed(double v) { return static_cast<int>(v * 65536.0 + (v < 0 ? -0.5 : 0.5)); }
constexpr int kCbR = fixed(-0.100644), kCbG = fixed(-0.338572), kCbB = fixed(0.439216);
constexpr int kCrR = fixed(0.439216), kCrG = fixed(-0.398942), kCrB = fixed(-0.040274);
constexpr int kOffset = (128 << 16) + (1 << 15); // 128, and rounding

inline int chroma(int r, int g, int b, int cr, int cg, int cb) noexcept
{
    return std::clamp((cr * r + cg * g + cb * b + kOffset) >> 16, 0, 255);
}

// The colour cache in key(): 2^kCacheBits entries.
constexpr int kCacheBits = 12;
constexpr std::size_t kCacheSize = std::size_t{ 1 } << kCacheBits;

// Shorter opaque runs are blended with their neighbours rather than copied on their own.
constexpr int kMinOpaqueRun = 8;

} // namespace

std::size_t Keyer::index(int r, int g, int b) noexcept
{
    return static_cast<std::size_t>(chroma(r, g, b, kCbR, kCbG, kCbB)) * 256 + static_cast<std::size_t>(chroma(r, g, b, kCrR, kCrG, kCrB));
}

Keyer::Keyer(const KeySettings& s)
{
    // The key colour's own position on the same grid, so that it is exactly at distance 0.
    const int kr = s.colour.getRed(), kg = s.colour.getGreen(), kb = s.colour.getBlue();
    const double keyCb = chroma(kr, kg, kb, kCbR, kCbG, kCbB) / 255.0, keyCr = chroma(kr, kg, kb, kCrR, kCrG, kCrB) / 255.0;
    const double similarity = std::clamp(static_cast<double>(s.similarity), 0.0, 1.0);
    const double smoothness = std::clamp(static_cast<double>(s.smoothness), 0.001, 1.0);
    const double spill = std::clamp(static_cast<double>(s.spill), 0.001, 1.0);
    // x^1.5 of x clamped to 0..1, as a byte.
    const auto curve = [](double x) -> std::uint8_t {
        if (x <= 0) return 0;
        if (x >= 1) return 255;
        return static_cast<std::uint8_t>(std::lround(255.0 * x * std::sqrt(x)));
    };
    opacity_ = static_cast<int>(std::lround(255.0 * std::clamp(static_cast<double>(s.opacity), 0.0, 1.0)));
    if (!s.keyed) { // the image's own alpha only: everything opaque, no colour change
        mask_.fill(255);
        spill_.fill(255);
        return;
    }
    for (int cb = 0; cb < 256; ++cb) {
        const double dcb = cb / 255.0 - keyCb;
        for (int cr = 0; cr < 256; ++cr) {
            const double dcr = cr / 255.0 - keyCr;
            const double d = std::sqrt(dcb * dcb + dcr * dcr) - similarity;
            const auto at = static_cast<std::size_t>(cb) * 256 + static_cast<std::size_t>(cr);
            mask_[at] = curve(d / smoothness);
            spill_[at] = curve(d / spill);
        }
    }
}

std::uint32_t Keyer::key(std::uint32_t p) const noexcept
{
    const int a = static_cast<int>(p >> 24);
    if (a == 0) return 0;
    int r = static_cast<int>((p >> 16) & 0xff), g = static_cast<int>((p >> 8) & 0xff), b = static_cast<int>(p & 0xff);
    if (a < 255) { // the colour without the alpha it is premultiplied with
        r = std::min(255, (r * 255 + a / 2) / a);
        g = std::min(255, (g * 255 + a / 2) / a);
        b = std::min(255, (b * 255 + a / 2) / a);
    }
    const auto at = index(r, g, b);
    const int m = mask_[at];
    if (m == 0) return 0;
    const int alpha = (a * m * opacity_ + 32512) / 65025;
    if (alpha == 0) return 0;
    if (const int s = spill_[at]; s < 255) { // towards the luma (BT.709)
        const int luma = (54 * r + 183 * g + 19 * b + 128) >> 8;
        r = luma + (r - luma) * s / 255;
        g = luma + (g - luma) * s / 255;
        b = luma + (b - luma) * s / 255;
    }
    r = (r * alpha + 127) / 255;
    g = (g * alpha + 127) / 255;
    b = (b * alpha + 127) / 255;
    return (static_cast<std::uint32_t>(alpha) << 24) | (static_cast<std::uint32_t>(r) << 16) | (static_cast<std::uint32_t>(g) << 8)
           | static_cast<std::uint32_t>(b);
}

Keyed key(const juce::Image& source, const KeySettings& settings)
{
    return key(source, *std::make_unique<Keyer>(settings)); // (its tables are 128 KB: not on the stack)
}

Keyed key(const juce::Image& source, const Keyer& keyer)
{
    Keyed out;
    if (!source.isValid()) return out;
    const auto argb = source.getFormat() == juce::Image::ARGB ? source : source.convertedToFormat(juce::Image::ARGB);
    const int w = argb.getWidth(), h = argb.getHeight();
    juce::Image keyed(juce::Image::ARGB, w, h, false, juce::SoftwareImageType());
    out.rowStart.reserve(static_cast<std::size_t>(h) + 1);
    {
        const juce::Image::BitmapData src(argb, juce::Image::BitmapData::readOnly);
        const juce::Image::BitmapData dst(keyed, juce::Image::BitmapData::writeOnly);
        std::vector<Run> row;
        // Colours keyed so far (direct-mapped): graphics have large areas of one colour, and
        // scaled or dithered ones a limited palette. Entry 0 -> 0 is right for the empty slots.
        std::vector<std::uint64_t> cache(kCacheSize, 0);
        for (int y = 0; y < h; ++y) {
            out.rowStart.push_back(out.runs.size());
            const auto* in = reinterpret_cast<const std::uint32_t*>(src.getLinePointer(y));
            auto* o = reinterpret_cast<std::uint32_t*>(dst.getLinePointer(y));
            // Runs of the same kind (opaque, partly transparent), transparent pixels skipped.
            row.clear();
            for (int x = 0; x < w; ++x) {
                const std::uint32_t c = in[x];
                auto& slot = cache[(c * 2654435761u) >> (32 - kCacheBits)];
                if (static_cast<std::uint32_t>(slot >> 32) != c) slot = (static_cast<std::uint64_t>(c) << 32) | keyer.key(c);
                const auto p = static_cast<std::uint32_t>(slot);
                o[x] = p;
                const int kind = p == 0 ? 0 : (p >> 24) == 255 ? 2 : 1;
                if (kind == 0) continue;
                if (!row.empty() && row.back().x + row.back().length == x && row.back().opaque == (kind == 2))
                    ++row.back().length;
                else
                    row.push_back({ y, x, 1, kind == 2 });
            }
            // Short opaque runs join the partly transparent ones next to them.
            for (const auto& run : row) {
                Run r = run;
                if (r.opaque && r.length < kMinOpaqueRun) r.opaque = false;
                if (!out.runs.empty() && out.runs.size() > out.rowStart.back() && !r.opaque && !out.runs.back().opaque
                    && out.runs.back().x + out.runs.back().length == r.x)
                    out.runs.back().length += r.length;
                else
                    out.runs.push_back(r);
            }
        }
        out.rowStart.push_back(out.runs.size());
    }
    if (out.runs.empty()) return {};
    out.image = keyed;
    return out;
}

void blend(juce::Image& frame, const Keyed& overlay, int top, int bottom, int level)
{
    if (level <= 0 || overlay.empty() || !frame.isValid() || frame.getFormat() != juce::Image::ARGB) return;
    const int h = std::min(frame.getHeight(), overlay.image.getHeight());
    const int w = std::min(frame.getWidth(), overlay.image.getWidth());
    top = std::max(0, top);
    bottom = std::min(h, bottom);
    if (top >= bottom) return;
    const bool full = level >= kFull;
    const auto part = static_cast<std::uint32_t>(std::min(level, kFull));
    const juce::Image::BitmapData src(overlay.image, 0, top, w, bottom - top); // (read only)
    const juce::Image::BitmapData dst(frame, 0, top, w, bottom - top, juce::Image::BitmapData::readWrite);
    for (int y = top; y < bottom; ++y) {
        const auto* s = reinterpret_cast<const std::uint32_t*>(src.getLinePointer(y - top));
        auto* d = reinterpret_cast<std::uint32_t*>(dst.getLinePointer(y - top));
        for (auto i = overlay.rowStart[static_cast<std::size_t>(y)]; i < overlay.rowStart[static_cast<std::size_t>(y) + 1]; ++i) {
            const auto& run = overlay.runs[i];
            const int end = std::min(run.x + run.length, w);
            if (run.x >= end) continue;
            if (run.opaque && full) {
                std::memcpy(d + run.x, s + run.x, static_cast<std::size_t>(end - run.x) * 4);
                continue;
            }
            for (int x = run.x; x < end; ++x) {
                // Premultiplied "over": d = s + d * (255 - a) / 255, two channels at a time.
                std::uint32_t p = s[x];
                if (!full) // every channel (premultiplied) times part / 256
                    p = ((((p & 0x00ff00ffu) * part) >> 8) & 0x00ff00ffu) | ((((p >> 8) & 0x00ff00ffu) * part) & 0xff00ff00u);
                const std::uint32_t inv = 255 - (p >> 24);
                if (inv == 0) {
                    d[x] = p;
                    continue;
                }
                const std::uint32_t q = d[x];
                std::uint32_t rb = (q & 0x00ff00ffu) * inv, ag = ((q >> 8) & 0x00ff00ffu) * inv;
                rb += 0x00800080u; // x / 255, rounded: (x + 128 + ((x + 128) >> 8)) >> 8
                ag += 0x00800080u;
                rb = ((rb + ((rb >> 8) & 0x00ff00ffu)) >> 8) & 0x00ff00ffu;
                ag = (ag + ((ag >> 8) & 0x00ff00ffu)) & 0xff00ff00u;
                d[x] = p + (rb | ag);
            }
        }
    }
}

juce::String colourToString(juce::Colour colour) { return colour.toDisplayString(false).toLowerCase(); }

juce::Colour colourFromString(const juce::String& text)
{
    const auto t = text.trim().trimCharactersAtStart("#");
    if (t.length() != 6 || !t.containsOnly("0123456789abcdefABCDEF")) return kGreen;
    return juce::Colour(static_cast<juce::uint32>(0xff000000u | static_cast<juce::uint32>(t.getHexValue32())));
}

} // namespace overlay
