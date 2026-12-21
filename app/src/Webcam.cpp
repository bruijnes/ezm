// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#include "Webcam.h"

#include "VirtualCamera.h"

#include <EzmCamera.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <tuple>

namespace webcam {

namespace {

juce::String ownName() { return juce::String(EZM_CAMERA_FRIENDLY_NAME); }

// The CLSID without braces, lower case: how it appears in a link, if it does.
juce::String ownClsid() { return juce::String(EZM_CAMERA_CLSID_STRING).removeCharacters("{}").toLowerCase(); }

// Cheaper to convert first: NV12 (no chroma upsampling per row pair), then YUY2, then
// MJPG (Windows decodes it), then RGB32 (four bytes a pixel over USB: rarely at a usable rate).
int pixelRank(Pixels p) noexcept
{
    switch (p) {
    case Pixels::NV12: return 0;
    case Pixels::YUY2: return 1;
    case Pixels::MJPG: return 2;
    case Pixels::RGB32: return 3;
    case Pixels::Other: break;
    }
    return 4;
}

constexpr double kMinFps = 29.0; // 29.97 counts as 30

std::int64_t area(const Format& f) noexcept { return static_cast<std::int64_t>(f.width) * f.height; }

std::uint8_t clamp8(int v) noexcept { return static_cast<std::uint8_t>(v < 0 ? 0 : v > 255 ? 255 : v); }

// YUV to RGB in 8.8 fixed point: R = Y' + rv V, G = Y' - gu U - gv V, B = Y' + bu U, with
// Y' = (Y - yOffset) * yScale.
struct Coefficients
{
    int yOffset, yScale, rv, gu, gv, bu;
};

Coefficients coefficients(Matrix matrix, bool fullRange) noexcept
{
    if (fullRange)
        return matrix == Matrix::BT709 ? Coefficients{ 0, 256, 403, 48, 120, 475 } : Coefficients{ 0, 256, 359, 88, 183, 454 };
    return matrix == Matrix::BT709 ? Coefficients{ 16, 298, 459, 55, 136, 541 } : Coefficients{ 16, 298, 409, 100, 208, 516 };
}

inline void yuvPixel(const Coefficients& k, int y, int u, int v, std::uint8_t* d) noexcept
{
    const int c = (y - k.yOffset) * k.yScale + 128;
    d[0] = clamp8((c + k.bu * u) >> 8);
    d[1] = clamp8((c - k.gu * u - k.gv * v) >> 8);
    d[2] = clamp8((c + k.rv * v) >> 8);
    d[3] = 255;
}

// Two BGRA pixels mixed: (256 - w) of p and w of q (w 0..256), two channels per multiply.
inline std::uint32_t mix(std::uint32_t p, std::uint32_t q, std::uint32_t w) noexcept
{
    const std::uint32_t rb = (((p & 0x00ff00ffu) * (256 - w) + (q & 0x00ff00ffu) * w) >> 8) & 0x00ff00ffu;
    const std::uint32_t ag = (((p >> 8) & 0x00ff00ffu) * (256 - w) + ((q >> 8) & 0x00ff00ffu) * w) & 0xff00ff00u;
    return rb | ag;
}

constexpr std::uint32_t kBlack = 0xff000000u;

} // namespace

bool isOwnCamera(const Device& device)
{
    const auto name = device.name.trim();
    if (name.equalsIgnoreCase(ownName()) || name.startsWithIgnoreCase(ownName() + " (")) return true;
    return device.link.toLowerCase().contains(ownClsid());
}

std::vector<Device> usable(const std::vector<Device>& devices)
{
    std::vector<Device> result;
    for (const auto& d : devices)
        if (!isOwnCamera(d)) result.push_back(d);
    return result;
}

int find(const std::vector<Device>& devices, const juce::String& link, const juce::String& name)
{
    const int n = static_cast<int>(devices.size());
    if (link.isNotEmpty())
        for (int i = 0; i < n; ++i)
            if (!isOwnCamera(devices[static_cast<std::size_t>(i)]) && devices[static_cast<std::size_t>(i)].link.equalsIgnoreCase(link))
                return i;
    if (name.isNotEmpty())
        for (int i = 0; i < n; ++i)
            if (!isOwnCamera(devices[static_cast<std::size_t>(i)]) && devices[static_cast<std::size_t>(i)].name == name) return i;
    return -1;
}

bool sameDevice(const Device& a, const Device& b)
{
    if (a.link.isNotEmpty() && b.link.isNotEmpty()) return a.link.equalsIgnoreCase(b.link);
    return a.name.isNotEmpty() && a.name == b.name;
}

juce::String Numbers::keyOf(const Device& device)
{
    return device.link.isNotEmpty() ? device.link.toLowerCase() : "name:" + device.name;
}

Numbers::Numbers(const juce::StringArray& saved)
{
    for (const auto& key : saved) {
        if (keys_.size() >= kMax) break;
        keys_.add(keys_.contains(key) ? juce::String() : key); // (never one key twice)
    }
}

bool Numbers::assign(const std::vector<Device>& connected)
{
    bool changed = false;
    juce::StringArray present;
    for (const auto& d : connected)
        if (!isOwnCamera(d)) present.add(keyOf(d));
    for (const auto& key : present) {
        if (key == "name:" || keys_.contains(key)) continue;
        int slot = keys_.indexOf(juce::String()); // a number never given
        if (slot < 0 && keys_.size() < kMax) {
            keys_.add({});
            slot = keys_.size() - 1;
        }
        for (int i = 0; slot < 0 && i < keys_.size(); ++i) // all given: one not connected
            if (!present.contains(keys_[i])) slot = i;
        if (slot < 0) continue; // (more than kMax connected)
        keys_.set(slot, key);
        changed = true;
    }
    return changed;
}

int Numbers::numberOf(const Device& device) const
{
    const int i = keys_.indexOf(keyOf(device));
    return i >= 0 ? i + 1 : 0;
}

Opening::Verdict Opening::update(std::int64_t nowMs, bool frameCame, Capture capture) noexcept
{
    if (!active_) return Verdict::Wait;
    Verdict v = Verdict::Wait;
    if (frameCame) v = Verdict::Ready;
    else if (capture == Capture::Problem || nowMs - since_ >= kTimeoutMs) v = Verdict::Failed;
    if (v != Verdict::Wait) active_ = false;
    return v;
}

bool Listing::due(juce::uint32 nowMs, juce::uint32 minIntervalMs, juce::uint32 staleAfterMs) const noexcept
{
    if (requests_ == 0) return true;
    const auto since = nowMs - askedAt_;
    return inFlight_ ? since >= staleAfterMs : since >= minIntervalMs;
}

juce::uint64 Listing::asked(juce::uint32 nowMs) noexcept
{
    inFlight_ = true;
    askedAt_ = nowMs;
    return ++requests_;
}

bool Listing::arrived(juce::uint64 request) noexcept
{
    if (request != requests_) return false; // (an older request's: the latest is awaited)
    inFlight_ = false;
    received_ = true;
    return true;
}

juce::String describe(const Format& format)
{
    const double fps = format.fps();
    const auto rate = std::abs(fps - std::round(fps)) < 0.01 ? juce::String(juce::roundToInt(fps)) : juce::String(fps, 2);
    return juce::String(format.width) + "x" + juce::String(format.height) + " " + rate + " fps " + format.subtype;
}

int chooseAuto(const std::vector<Format>& formats)
{
    // Lower is better: the tier, then within it.
    const auto score = [](const Format& f) {
        const bool fast = f.fps() >= kMinFps;
        const bool large = f.width >= 1280 && f.height >= 720;
        if (fast && large) // the smallest that fills 1280x720 (least to convert), the rate nearest 30
            return std::make_tuple(0, area(f), pixelRank(f.pixels), f.fps());
        if (fast) // smaller than 1280x720: the largest
            return std::make_tuple(1, -area(f), pixelRank(f.pixels), f.fps());
        return std::make_tuple(2, -static_cast<std::int64_t>(f.fps() * 1000), pixelRank(f.pixels), -static_cast<double>(area(f)));
    };
    int best = -1;
    for (int i = 0; i < static_cast<int>(formats.size()); ++i) {
        const auto& f = formats[static_cast<std::size_t>(i)];
        if (f.pixels == Pixels::Other || f.width < 2 || f.height < 2) continue;
        if (best < 0 || score(f) < score(formats[static_cast<std::size_t>(best)])) best = i;
    }
    return best;
}

int choose(const std::vector<Format>& formats, const juce::String& wanted)
{
    if (wanted.isNotEmpty())
        for (int i = 0; i < static_cast<int>(formats.size()); ++i)
            if (const auto& f = formats[static_cast<std::size_t>(i)]; f.pixels != Pixels::Other && describe(f) == wanted) return i;
    return chooseAuto(formats);
}

std::vector<Format> menuFormats(const std::vector<Format>& formats)
{
    std::vector<Format> result;
    for (const auto& f : formats) {
        if (f.pixels == Pixels::Other || f.width < 2 || f.height < 2) continue;
        const auto name = describe(f);
        if (std::none_of(result.begin(), result.end(), [&](const Format& r) { return describe(r) == name; })) result.push_back(f);
    }
    std::stable_sort(result.begin(), result.end(), [](const Format& a, const Format& b) {
        return std::make_tuple(-area(a), -a.fps(), pixelRank(a.pixels)) < std::make_tuple(-area(b), -b.fps(), pixelRank(b.pixels));
    });
    return result;
}

void nv12ToBgra(const Planes& in, std::uint8_t* bgra, std::ptrdiff_t stride) noexcept
{
    const auto k = coefficients(in.matrix, in.fullRange);
    for (int row = 0; row < in.height; ++row) {
        const std::uint8_t* ys = in.plane0 + row * in.pitch0;
        const std::uint8_t* uvs = in.plane1 + (row / 2) * in.pitch1;
        std::uint8_t* d = bgra + row * stride;
        for (int x = 0; x + 1 < in.width; x += 2, d += 8) {
            const int u = uvs[x] - 128, v = uvs[x + 1] - 128;
            yuvPixel(k, ys[x], u, v, d);
            yuvPixel(k, ys[x + 1], u, v, d + 4);
        }
    }
}

void yuy2ToBgra(const Planes& in, std::uint8_t* bgra, std::ptrdiff_t stride) noexcept
{
    const auto k = coefficients(in.matrix, in.fullRange);
    for (int row = 0; row < in.height; ++row) {
        const std::uint8_t* s = in.plane0 + row * in.pitch0;
        std::uint8_t* d = bgra + row * stride;
        for (int x = 0; x + 1 < in.width; x += 2, s += 4, d += 8) { // Y0 U Y1 V
            const int u = s[1] - 128, v = s[3] - 128;
            yuvPixel(k, s[0], u, v, d);
            yuvPixel(k, s[2], u, v, d + 4);
        }
    }
}

void bgrxToBgra(const Planes& in, std::uint8_t* bgra, std::ptrdiff_t stride) noexcept
{
    for (int row = 0; row < in.height; ++row) {
        const auto* s = in.plane0 + row * in.pitch0;
        auto* d = bgra + row * stride;
        for (int x = 0; x < in.width; ++x) {
            std::memcpy(d + 4 * x, s + 4 * x, 3);
            d[4 * x + 3] = 255; // X: undefined
        }
    }
}

void Converter::Image::resize(int w, int h)
{
    width = w;
    height = h;
    pixels.resize(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4); // (keeps its capacity when smaller)
}

bool Converter::convert(const Planes& in, VirtualCamera::Fit fit, bool mirror, std::uint8_t* out, std::ptrdiff_t outStride, int outWidth,
                        int outHeight)
{
    if (in.width < 2 || in.height < 2 || in.plane0 == nullptr || outWidth < 1 || outHeight < 1) return false;
    if (in.pixels == Pixels::NV12 && in.plane1 == nullptr) return false;
    const auto toBgra = [&in](std::uint8_t* d, std::ptrdiff_t stride) {
        switch (in.pixels) {
        case Pixels::NV12: nv12ToBgra(in, d, stride); return true;
        case Pixels::YUY2: yuy2ToBgra(in, d, stride); return true;
        case Pixels::RGB32: bgrxToBgra(in, d, stride); return true;
        case Pixels::MJPG:
        case Pixels::Other: break;
        }
        return false;
    };
    // The frame's own size, filling it: straight in (mirrored row by row).
    const auto target = VirtualCamera::placement(in.width, in.height, fit, outWidth, outHeight);
    if (in.width == outWidth && in.height == outHeight
        && target == juce::Rectangle<float>(0.0f, 0.0f, static_cast<float>(outWidth), static_cast<float>(outHeight))) {
        if (!toBgra(out, outStride)) return false;
        if (mirror)
            for (int y = 0; y < outHeight; ++y) {
                auto* row = reinterpret_cast<std::uint32_t*>(out + y * outStride);
                std::reverse(row, row + outWidth);
            }
        return true;
    }
    native_.resize(in.width, in.height);
    if (!toBgra(native_.pixels.data(), native_.stride())) return false;
    scale(native_, fit, mirror, out, outStride, outWidth, outHeight);
    return true;
}

void Converter::scale(const Image& source, VirtualCamera::Fit fit, bool mirror, std::uint8_t* out, std::ptrdiff_t outStride, int outWidth,
                      int outHeight)
{
    const auto target = VirtualCamera::placement(source.width, source.height, fit, outWidth, outHeight);
    // Halved until the bilinear step shrinks at most 2:1 (it would alias beyond that).
    const Image* src = &source;
    for (int i = 0; src->width > 2 * target.getWidth() + 2 && src->height > 2 * target.getHeight() + 2 && src->width >= 4 && src->height >= 4;
         ++i) {
        Image& half = halves_[i % 2];
        half.resize(src->width / 2, src->height / 2);
        for (int y = 0; y < half.height; ++y) {
            const auto* a = reinterpret_cast<const std::uint32_t*>(src->pixels.data() + 2 * y * src->stride());
            const auto* b = reinterpret_cast<const std::uint32_t*>(src->pixels.data() + (2 * y + 1) * src->stride());
            auto* d = reinterpret_cast<std::uint32_t*>(half.pixels.data() + y * half.stride());
            for (int x = 0; x < half.width; ++x)
                d[x] = mix(mix(a[2 * x], a[2 * x + 1], 128), mix(b[2 * x], b[2 * x + 1], 128), 128);
        }
        src = &half;
    }

    // Each output column's and row's source taps, made again only when something changed.
    const int key[6] = { src->width, src->height, outWidth, outHeight, static_cast<int>(fit), mirror ? 1 : 0 };
    if (!std::equal(std::begin(key), std::end(key), std::begin(tableKey_))) {
        std::copy(std::begin(key), std::end(key), std::begin(tableKey_));
        const auto taps = [](std::vector<Tap>& table, int outCount, float start, float length, int sourceCount, bool reversed) {
            table.resize(static_cast<std::size_t>(outCount));
            for (int o = 0; o < outCount; ++o) {
                const int p = reversed ? outCount - 1 - o : o; // the unmirrored position
                const float centre = static_cast<float>(p) + 0.5f;
                Tap& t = table[static_cast<std::size_t>(o)];
                if (centre < start || centre >= start + length) {
                    t = { -1, 0 };
                    continue;
                }
                const float s = juce::jlimit(0.0f, static_cast<float>(sourceCount - 1),
                                             (centre - start) * static_cast<float>(sourceCount) / length - 0.5f);
                int index = static_cast<int>(s);
                auto weight = static_cast<std::uint32_t>(std::lround((s - static_cast<float>(index)) * 256.0f));
                if (index >= sourceCount - 1) { // the last pixel: as the pair before it, all of the second
                    index = sourceCount - 2;
                    weight = 256;
                }
                t = { index, weight };
            }
        };
        taps(columns_, outWidth, target.getX(), target.getWidth(), src->width, mirror);
        taps(rows_, outHeight, target.getY(), target.getHeight(), src->height, false);
    }

    for (int y = 0; y < outHeight; ++y) {
        auto* d = reinterpret_cast<std::uint32_t*>(out + y * outStride);
        const Tap row = rows_[static_cast<std::size_t>(y)];
        if (row.index < 0) {
            std::fill(d, d + outWidth, kBlack);
            continue;
        }
        const auto* r0 = reinterpret_cast<const std::uint32_t*>(src->pixels.data() + row.index * src->stride());
        const auto* r1 = reinterpret_cast<const std::uint32_t*>(src->pixels.data() + (row.index + 1) * src->stride());
        for (int x = 0; x < outWidth; ++x) {
            const Tap col = columns_[static_cast<std::size_t>(x)];
            if (col.index < 0) {
                d[x] = kBlack;
                continue;
            }
            d[x] = mix(mix(r0[col.index], r0[col.index + 1], col.w), mix(r1[col.index], r1[col.index + 1], col.w), row.w);
        }
    }
}

} // namespace webcam
