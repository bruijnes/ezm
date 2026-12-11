// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#include "AnimatedImage.h"

#include <algorithm>
#include <cstring>

#if JUCE_WINDOWS
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <wincodec.h>
#pragma comment(lib, "windowscodecs.lib")
#pragma comment(lib, "ole32.lib")
#endif

namespace anim {

// --- Decoding ----------------------------------------------------------------------------

bool looksLikeGif(const juce::File& file)
{
    juce::FileInputStream in(file);
    if (!in.openedOk()) return false;
    char head[6] = {};
    if (in.read(head, 6) != 6) return false;
    return std::memcmp(head, "GIF87a", 6) == 0 || std::memcmp(head, "GIF89a", 6) == 0;
}

#if JUCE_WINDOWS

namespace {

template <typename T>
struct ComPtr
{
    T* p = nullptr;
    ~ComPtr()
    {
        if (p != nullptr) p->Release();
    }
    T** operator&() noexcept { return &p; }
    T* operator->() const noexcept { return p; }
    explicit operator bool() const noexcept { return p != nullptr; }
};

// An unsigned integer metadata value (VT_UI1 / VT_UI2 / VT_UI4), or `fallback`.
int readUInt(IWICMetadataQueryReader* reader, const wchar_t* name, int fallback)
{
    if (reader == nullptr) return fallback;
    PROPVARIANT value;
    PropVariantInit(&value);
    int result = fallback;
    if (SUCCEEDED(reader->GetMetadataByName(name, &value))) {
        switch (value.vt) {
        case VT_UI1: result = value.bVal; break;
        case VT_UI2: result = value.uiVal; break;
        case VT_UI4: result = static_cast<int>(std::min<ULONG>(value.ulVal, 0x7fffffff)); break;
        default: break;
        }
    }
    PropVariantClear(&value);
    return result;
}

// The NETSCAPE2.0 (or ANIMEXTS1.0) application extension's loop count.
bool readLoopCount(IWICMetadataQueryReader* reader, int& loopCount)
{
    if (reader == nullptr) return false;
    bool found = false;
    PROPVARIANT app;
    PropVariantInit(&app);
    if (SUCCEEDED(reader->GetMetadataByName(L"/appext/Application", &app)) && app.vt == (VT_UI1 | VT_VECTOR)
        && app.caub.cElems == 11
        && (std::memcmp(app.caub.pElems, "NETSCAPE2.0", 11) == 0 || std::memcmp(app.caub.pElems, "ANIMEXTS1.0", 11) == 0)) {
        PROPVARIANT data;
        PropVariantInit(&data);
        // The data sub-blocks: size (3), 1, loop count (little-endian), ...
        if (SUCCEEDED(reader->GetMetadataByName(L"/appext/Data", &data)) && data.vt == (VT_UI1 | VT_VECTOR)
            && data.caub.cElems >= 4 && data.caub.pElems[0] >= 3 && data.caub.pElems[1] == 1) {
            loopCount = data.caub.pElems[2] | (data.caub.pElems[3] << 8);
            found = true;
        }
        PropVariantClear(&data);
    }
    PropVariantClear(&app);
    return found;
}

struct FrameMeta
{
    Rect rect;
    int delayMs = 100;
    Disposal disposal = Disposal::Keep;
};

bool loadWithCom(const juce::File& file, std::size_t maxFrames, const std::function<juce::Image(const juce::Image&)>& render,
                 const std::atomic<bool>& cancel, Animation& out)
{
    ComPtr<IWICImagingFactory> factory;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)))) return false;
    ComPtr<IWICBitmapDecoder> decoder;
    if (FAILED(factory->CreateDecoderFromFilename(file.getFullPathName().toWideCharPointer(), nullptr, GENERIC_READ,
                                                  WICDecodeMetadataCacheOnDemand, &decoder)))
        return false;
    GUID format{};
    if (FAILED(decoder->GetContainerFormat(&format)) || format != GUID_ContainerFormatGif) return false;
    UINT count = 0;
    if (FAILED(decoder->GetFrameCount(&count)) || count < 2 || count > kMaxSourceFrames) return false;

    ComPtr<IWICMetadataQueryReader> global;
    decoder->GetMetadataQueryReader(&global); // may fail: no global metadata
    int width = readUInt(global.p, L"/logscrdesc/Width", 0);
    int height = readUInt(global.p, L"/logscrdesc/Height", 0);
    int loopCount = 0;
    const bool hasLoop = readLoopCount(global.p, loopCount);

    // Pass 1: every frame's place, delay and disposal (no pixels yet).
    std::vector<FrameMeta> metas(count);
    for (UINT i = 0; i < count; ++i) {
        if (cancel.load()) return false;
        ComPtr<IWICBitmapFrameDecode> frame;
        if (FAILED(decoder->GetFrame(i, &frame))) return false;
        ComPtr<IWICMetadataQueryReader> reader;
        frame->GetMetadataQueryReader(&reader);
        UINT fw = 0, fh = 0;
        frame->GetSize(&fw, &fh);
        auto& m = metas[i];
        m.rect = { readUInt(reader.p, L"/imgdesc/Left", 0), readUInt(reader.p, L"/imgdesc/Top", 0), static_cast<int>(fw),
                   static_cast<int>(fh) };
        m.delayMs = delayMs(readUInt(reader.p, L"/grctlext/Delay", 0));
        m.disposal = disposalFromCode(readUInt(reader.p, L"/grctlext/Disposal", 0));
        // A frame larger than any canvas we accept (a damaged or hostile file): not decoded,
        // so that its pixels are never allocated; it still counts with its delay and disposal.
        if (static_cast<std::int64_t>(m.rect.w) * m.rect.h > kMaxCanvasPixels) m.rect.w = m.rect.h = 0;
    }
    // No (or a zero) logical screen size: the first frame's extent.
    if (width <= 0 || height <= 0) {
        width = metas[0].rect.x + metas[0].rect.w;
        height = metas[0].rect.y + metas[0].rect.h;
    }
    if (width <= 0 || height <= 0 || width > kMaxCanvasSide || height > kMaxCanvasSide
        || static_cast<std::int64_t>(width) * height > kMaxCanvasPixels)
        return false;

    std::vector<int> delays;
    for (const auto& m : metas) delays.push_back(m.delayMs);
    const auto thinned = thinOut(delays, maxFrames);

    // Pass 2: compose every frame (each one builds on the ones before), keep the chosen ones.
    Canvas canvas(width, height);
    std::vector<std::uint32_t> pixels;
    std::vector<juce::Image> frames;
    frames.reserve(thinned.sourceIndex.size());
    std::size_t next = 0; // in thinned.sourceIndex
    for (UINT i = 0; i < count && next < thinned.sourceIndex.size(); ++i) {
        if (cancel.load()) return false;
        ComPtr<IWICBitmapFrameDecode> frame;
        ComPtr<IWICBitmapSource> converted;
        const auto& m = metas[i];
        bool drawn = false;
        if (SUCCEEDED(decoder->GetFrame(i, &frame))
            && SUCCEEDED(WICConvertBitmapSource(GUID_WICPixelFormat32bppPBGRA, frame.p, &converted)) && m.rect.w > 0 && m.rect.h > 0) {
            pixels.resize(static_cast<std::size_t>(m.rect.w) * static_cast<std::size_t>(m.rect.h));
            const UINT stride = static_cast<UINT>(m.rect.w) * 4;
            if (SUCCEEDED(converted->CopyPixels(nullptr, stride, stride * static_cast<UINT>(m.rect.h),
                                                reinterpret_cast<BYTE*>(pixels.data())))) {
                canvas.draw(pixels.data(), m.rect.w, m.rect, m.disposal);
                drawn = true;
            }
        }
        // A frame that does not decode (truncated file): its disposal still applies, as an empty frame.
        if (!drawn) canvas.draw(nullptr, 0, {}, m.disposal);

        if (i != thinned.sourceIndex[next]) continue;
        ++next;
        juce::Image image(juce::Image::ARGB, width, height, false, juce::SoftwareImageType());
        {
            const juce::Image::BitmapData data(image, juce::Image::BitmapData::writeOnly);
            for (int y = 0; y < height; ++y)
                std::memcpy(data.getLinePointer(y), canvas.pixels() + static_cast<std::size_t>(y) * static_cast<std::size_t>(width),
                            static_cast<std::size_t>(width) * 4);
        }
        auto rendered = render ? render(image) : image;
        if (!rendered.isValid()) return false;
        frames.push_back(std::move(rendered));
    }
    if (frames.size() != thinned.sourceIndex.size() || frames.size() < 2) return false;

    out.frames = std::move(frames);
    out.timeline = Timeline(thinned.durationsMs, playsFromLoopCount(hasLoop, loopCount));
    out.canvasWidth = width;
    out.canvasHeight = height;
    out.sourceFrames = count;
    return true;
}

} // namespace

bool loadAnimation(const juce::File& file, std::size_t maxFrames, const std::function<juce::Image(const juce::Image&)>& render,
                   const std::atomic<bool>& cancel, Animation& out)
{
    if (!looksLikeGif(file)) return false;
    const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool ok = loadWithCom(file, maxFrames, render, cancel, out);
    if (SUCCEEDED(com)) CoUninitialize();
    return ok;
}

#else

bool loadAnimation(const juce::File&, std::size_t, const std::function<juce::Image(const juce::Image&)>&, const std::atomic<bool>&,
                   Animation&)
{
    return false;
}

#endif

} // namespace anim
