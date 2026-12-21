// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#pragma once

#include <juce_core/juce_core.h>
#include <juce_graphics/juce_graphics.h>

#include <cstddef>
#include <cstdint>
#include <vector>

// EZM Camera's webcam source: a physical video capture device (USB webcam, capture card)
// whose frames EZM Camera shows, with Mirror, the overlay and the ticker on top as for
// browser video (the away image does not apply). The capture itself is Windows only
// (WebcamCapture.h); this is the part without the platform: which devices may be used,
// which of a device's formats to capture, and turning a captured frame (NV12, YUY2 or
// RGB32) into the camera's 1280x720 BGRA frame, placed by Fit / Fill and mirrored.
namespace VirtualCamera {
enum class Fit; // VirtualCamera.h
}

namespace webcam {

// A video capture device as Windows lists it.
struct Device
{
    juce::String name; // friendly name: "Logitech BRIO"
    juce::String link; // symbolic link: unique, but changes with the USB port
};

// EZM Camera itself: never a source, its frames are EZM's own (a feedback loop). Known by
// its name, which Windows lists with "(Windows Virtual Camera)" in the system's language
// after it, or by EZMCamera.dll's CLSID in the link (a virtual camera's link holds a hash
// instead on Windows 11 today; the CLSID is checked in case that changes).
bool isOwnCamera(const Device& device);
// The devices EZM may capture from, in Windows' order.
std::vector<Device> usable(const std::vector<Device>& devices);
// The saved choice in a fresh list: the same link, else (another USB port) the first with
// the same name; never EZM Camera. -1: not there (unplugged).
int find(const std::vector<Device>& devices, const juce::String& link, const juce::String& name);

// The same device: by its link (which tells two of the same model apart), by name only when
// either has no link.
bool sameDevice(const Device& a, const Device& b);

// The numbers the buttons under the preview give the webcams ("Webcam 1", "Webcam 2"), kept
// by device (its link) and saved, so that a number always means the same camera: a camera
// unplugged keeps its number (its button goes, the others keep theirs) and gets it back when
// plugged in again; a new one gets the lowest number never given. Only when all kMax are
// given does a new camera take the number of one that is not connected (the lowest).
class Numbers
{
public:
    static constexpr int kMax = 16;
    Numbers() = default;
    explicit Numbers(const juce::StringArray& saved); // (as keys() gave them)

    // Numbers the connected devices that have none yet; whether the table changed.
    bool assign(const std::vector<Device>& connected);
    int numberOf(const Device& device) const; // 0: none
    const juce::StringArray& keys() const noexcept { return keys_; }

    static juce::String keyOf(const Device& device); // the link (lower case), else "name:" + the name

private:
    juce::StringArray keys_; // number - 1 -> key ("": never given)
};

// Opening a webcam that is to go on air: the old picture stays on air (live) until the new
// one's first frame comes, then the switch fades. A capture that says it cannot (busy,
// blocked, not connected, failed), or sends nothing for kTimeoutMs, is given up: the old
// picture stays and the reason is told. Times in milliseconds on any steady clock.
class Opening
{
public:
    static constexpr int kTimeoutMs = 8000;
    enum class Verdict
    {
        Wait,   // still opening
        Ready,  // the first frame came: switch now
        Failed, // give up (the old picture stays)
    };
    enum class Capture
    {
        Opening,
        Running,
        Problem, // Disconnected, Busy, Blocked, Failed
    };
    void start(std::int64_t nowMs) noexcept
    {
        active_ = true;
        since_ = nowMs;
    }
    void stop() noexcept { active_ = false; }
    bool active() const noexcept { return active_; }
    // Each tick while active: whether a frame came, and what the capture says.
    Verdict update(std::int64_t nowMs, bool frameCame, Capture capture) noexcept;

private:
    bool active_ = false;
    std::int64_t since_ = 0;
};

// When the devices are listed. Listing them (MFEnumDeviceSources) blocks the thread that
// does it for as long as Windows' camera stack takes: usually a moment, but seconds (or
// for good) when a camera driver or the Frame Server is stuck, so it is done on a thread
// of its own, never on the message thread, which only ever shows the list as it last
// came. One listing at a time; a fresh one is asked for when the last was asked for
// longer than an interval ago (so that a menu opened twice does not list twice).
class Listing
{
public:
    bool received() const noexcept { return received_; } // a list came (the first one may still be on its way)
    bool inFlight() const noexcept { return inFlight_; }
    // Whether to ask now: nothing in flight (or in flight for over staleAfterMs: Windows is
    // not answering that one; another may still get a list), and the last asked for over
    // minIntervalMs ago, or never.
    bool due(juce::uint32 nowMs, juce::uint32 minIntervalMs, juce::uint32 staleAfterMs = kStaleAfterMs) const noexcept;
    static constexpr juce::uint32 kStaleAfterMs = 30000;
    // Asked now; returns the request's number, for arrived().
    juce::uint64 asked(juce::uint32 nowMs) noexcept;
    // That request's list came. False: a later request was made meanwhile (the list is
    // stale: not to be used; the later one is still awaited).
    bool arrived(juce::uint64 request) noexcept;

private:
    bool received_ = false, inFlight_ = false;
    juce::uint64 requests_ = 0; // the latest request's number (0: never asked)
    juce::uint32 askedAt_ = 0;
};

enum class Pixels
{
    NV12,
    YUY2,
    MJPG, // decoded by Windows (to YUY2, NV12 or RGB32)
    RGB32,
    Other, // not offered
};

// One of a device's native formats.
struct Format
{
    Pixels pixels = Pixels::Other;
    juce::String subtype; // FourCC for display: "NV12", "H264", ...
    int width = 0, height = 0;
    std::uint32_t rateNum = 0, rateDen = 1;

    double fps() const noexcept { return rateDen != 0 ? static_cast<double>(rateNum) / rateDen : 0.0; }
};

// "1280x720 30 fps NV12": shown in the menu and saved as the choice.
juce::String describe(const Format& format);
// The format Auto picks: the smallest at least 1280x720 at about 30 fps (or more), NV12
// before YUY2 before MJPG; else the largest at about 30 fps; else the largest. -1: none
// that EZM can convert.
int chooseAuto(const std::vector<Format>& formats);
// The saved choice (describe()) when the device still offers it, else Auto.
int choose(const std::vector<Format>& formats, const juce::String& wanted);
// The formats for the menu: those EZM can convert, each once, largest and fastest first.
std::vector<Format> menuFormats(const std::vector<Format>& formats);

// YUV to RGB: the matrix and the range the media type declares.
enum class Matrix
{
    BT601,
    BT709,
};

// One captured frame, as locked from its buffer. A negative pitch is a bottom-up image.
struct Planes
{
    Pixels pixels = Pixels::Other; // NV12, YUY2 or RGB32
    int width = 0, height = 0;
    const std::uint8_t* plane0 = nullptr; // Y, YUY2 or BGRX
    std::ptrdiff_t pitch0 = 0;
    const std::uint8_t* plane1 = nullptr; // NV12's interleaved UV
    std::ptrdiff_t pitch1 = 0;
    Matrix matrix = Matrix::BT709;
    bool fullRange = false;
};

// Opaque BGRA rows (premultiplied as JUCE's ARGB is: alpha 255).
void nv12ToBgra(const Planes& in, std::uint8_t* bgra, std::ptrdiff_t stride) noexcept;
void yuy2ToBgra(const Planes& in, std::uint8_t* bgra, std::ptrdiff_t stride) noexcept;
void bgrxToBgra(const Planes& in, std::uint8_t* bgra, std::ptrdiff_t stride) noexcept;

// Turns captured frames into camera frames: converts to BGRA at the capture size, halves
// a large frame until at most 2:1 remains (each step averages 2 x 2 pixels, as renderFrame
// does), then scales bilinearly into the frame where VirtualCamera::placement puts it,
// mirrored if asked, black where it does not reach. A 1280x720 capture without Fit bars is converted straight into the frame. The
// buffers and tables are kept between frames: no allocation while the size stays.
// One thread at a time.
class Converter
{
public:
    // false: nothing converted (unsupported pixels or sizes).
    bool convert(const Planes& in, VirtualCamera::Fit fit, bool mirror, std::uint8_t* out, std::ptrdiff_t outStride, int outWidth,
                 int outHeight);

private:
    struct Image
    {
        std::vector<std::uint8_t> pixels;
        int width = 0, height = 0;
        std::ptrdiff_t stride() const noexcept { return static_cast<std::ptrdiff_t>(width) * 4; }
        void resize(int w, int h);
    };
    void scale(const Image& src, VirtualCamera::Fit fit, bool mirror, std::uint8_t* out, std::ptrdiff_t outStride, int outWidth,
               int outHeight);

    Image native_, halves_[2];
    // The scaler's tables, for the size, fit and mirror they were made for.
    struct Tap
    {
        int index;       // the first source pixel (the second: index + 1); -1: outside the source (black)
        std::uint32_t w; // the second's weight, 0..256
    };
    std::vector<Tap> columns_, rows_;
    int tableKey_[6] = {};
};

} // namespace webcam
