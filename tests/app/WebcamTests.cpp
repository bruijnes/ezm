// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#include "../Test.h"

#include "VirtualCamera.h"
#include "Webcam.h"

#include <chrono>
#include <cstdio>

using webcam::Device;
using webcam::Format;
using webcam::Pixels;
using VirtualCamera::Fit;

namespace {

Format fmt(Pixels p, int w, int h, std::uint32_t num, std::uint32_t den = 1)
{
    static const char* names[] = { "NV12", "YUY2", "MJPG", "RGB32", "H264" };
    Format f;
    f.pixels = p;
    f.subtype = names[static_cast<int>(p)];
    f.width = w;
    f.height = h;
    f.rateNum = num;
    f.rateDen = den;
    return f;
}

std::uint32_t pixelAt(const std::vector<std::uint8_t>& bgra, int w, int x, int y)
{
    const auto* p = bgra.data() + (static_cast<std::size_t>(y) * static_cast<std::size_t>(w) + static_cast<std::size_t>(x)) * 4;
    return static_cast<std::uint32_t>(p[0]) | static_cast<std::uint32_t>(p[1]) << 8 | static_cast<std::uint32_t>(p[2]) << 16
           | static_cast<std::uint32_t>(p[3]) << 24;
}

int channel(std::uint32_t p, int shift) { return static_cast<int>((p >> shift) & 0xff); }
bool near(std::uint32_t p, int r, int g, int b, int tolerance = 3)
{
    return std::abs(channel(p, 16) - r) <= tolerance && std::abs(channel(p, 8) - g) <= tolerance && std::abs(channel(p, 0) - b) <= tolerance
           && channel(p, 24) == 255;
}

// A BGRX test image: left half red, right half blue (top-down).
std::vector<std::uint8_t> halves(int w, int h)
{
    std::vector<std::uint8_t> img(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            auto* p = img.data() + (static_cast<std::size_t>(y) * static_cast<std::size_t>(w) + static_cast<std::size_t>(x)) * 4;
            const bool left = x < w / 2;
            p[0] = left ? 0 : 255;
            p[1] = 0;
            p[2] = left ? 255 : 0;
            p[3] = 0; // X
        }
    return img;
}

webcam::Planes bgrx(const std::vector<std::uint8_t>& img, int w, int h)
{
    webcam::Planes in;
    in.pixels = Pixels::RGB32;
    in.width = w;
    in.height = h;
    in.plane0 = img.data();
    in.pitch0 = w * 4;
    return in;
}

} // namespace

TEST_CASE("webcam: EZM Camera itself is never offered")
{
    const std::vector<Device> all = {
        { "Integrated Camera", "\\\\?\\usb#vid_04f2&pid_b6dd&mi_00#6&1a2b#0000#{e5323777-f976-4f5b-9b55-b94699c46e44}\\global" },
        { "EZM Camera", "\\\\?\\swd#vcamdevapi#{e5323777-f976-4f5b-9b55-b94699c46e44}" },
        { "ezm camera", "x" },
        { "Some name", "\\\\?\\SWD#VCAMDEVAPI#{08F3E5FA-C731-4385-8264-40E2E175AEA4}#0000" }, // EZM's CLSID in the link
        { "OBS Virtual Camera", "\\\\?\\root#image#0000#{65e8773d-8f56-11d0-a3b9-00a0c9223196}" },
        { "EZM Camera Pro", "y" }, // another product's name that only starts the same: allowed
    };
    CHECK(!webcam::isOwnCamera(all[0]));
    CHECK(webcam::isOwnCamera(all[1]));
    CHECK(webcam::isOwnCamera(all[2]));
    CHECK(webcam::isOwnCamera(all[3]));
    CHECK(!webcam::isOwnCamera(all[4]));
    CHECK(!webcam::isOwnCamera(all[5]));
    CHECK(webcam::isOwnCamera({ "EZM Camera (2)", "z" }));
    // As Windows lists virtual cameras: "(Windows Virtual Camera)" in the system's language
    // after the name, and a hash rather than the CLSID in the link.
    CHECK(webcam::isOwnCamera({ "EZM Camera (Windows Virtual Camera)", "\\\\?\\swd#vcamdevapi#4fdd4e4a455f#{e5323777-f976-4f5b-9b55-b94699c46e44}" }));
    CHECK(webcam::isOwnCamera({ "EZM Camera (Virtuele Windows-camera)", "x" }));
    CHECK(!webcam::isOwnCamera({ "Logitech BRIO (Windows Virtual Camera)", "x" }));
    const auto list = webcam::usable(all);
    CHECK(list.size() == 3);
    CHECK(list[0].name == "Integrated Camera");
    CHECK(list[1].name == "OBS Virtual Camera");
    CHECK(list[2].name == "EZM Camera Pro");
}

TEST_CASE("webcam: the saved device is found by link, else by name (another USB port)")
{
    const std::vector<Device> devices = {
        { "EZM Camera", "own" },
        { "Logitech BRIO", "usb#port2" },
        { "Logitech BRIO", "usb#port3" },
        { "Elgato Cam Link 4K", "usb#port4" },
    };
    CHECK(webcam::find(devices, "usb#port3", "Logitech BRIO") == 2);
    CHECK(webcam::find(devices, "USB#PORT3", "") == 2);              // links compare without case
    CHECK(webcam::find(devices, "usb#port9", "Logitech BRIO") == 1); // moved: the first by that name
    CHECK(webcam::find(devices, "usb#port9", "Unplugged cam") == -1);
    CHECK(webcam::find(devices, "own", "EZM Camera") == -1); // never EZM Camera, not even when saved
    CHECK(webcam::find({}, "usb#port2", "Logitech BRIO") == -1);
}

TEST_CASE("webcam: format names")
{
    CHECK(webcam::describe(fmt(Pixels::NV12, 1280, 720, 30)) == "1280x720 30 fps NV12");
    CHECK(webcam::describe(fmt(Pixels::MJPG, 1920, 1080, 30000, 1001)) == "1920x1080 29.97 fps MJPG");
    CHECK(webcam::describe(fmt(Pixels::YUY2, 640, 480, 10000000, 333333)) == "640x480 30 fps YUY2");
}

TEST_CASE("webcam: Auto picks the smallest format that fills 1280x720 at 30 fps")
{
    // A typical USB 2 webcam: YUY2 is slow at the large sizes, MJPG is not.
    const std::vector<Format> brio = {
        fmt(Pixels::YUY2, 640, 480, 30),  fmt(Pixels::YUY2, 1280, 720, 10), fmt(Pixels::YUY2, 1920, 1080, 5),
        fmt(Pixels::MJPG, 640, 480, 30),  fmt(Pixels::MJPG, 1280, 720, 30), fmt(Pixels::MJPG, 1920, 1080, 30),
        fmt(Pixels::MJPG, 1280, 720, 60), fmt(Pixels::Other, 1280, 720, 30),
    };
    CHECK(webcam::chooseAuto(brio) == 4); // MJPG 1280x720 30, not 60, not the slow YUY2

    // NV12 before YUY2 before MJPG at the same size and rate.
    const std::vector<Format> same = { fmt(Pixels::MJPG, 1280, 720, 30), fmt(Pixels::YUY2, 1280, 720, 30), fmt(Pixels::NV12, 1280, 720, 30) };
    CHECK(webcam::chooseAuto(same) == 2);

    // A capture card with only 1080p and 4K: the smaller of the two.
    const std::vector<Format> card = { fmt(Pixels::NV12, 3840, 2160, 30), fmt(Pixels::NV12, 1920, 1080, 60), fmt(Pixels::NV12, 1920, 1080, 30) };
    CHECK(webcam::chooseAuto(card) == 2);

    // Nothing as large as 1280x720 at 30 fps: the largest at 30 fps.
    const std::vector<Format> old = { fmt(Pixels::YUY2, 320, 240, 30), fmt(Pixels::YUY2, 640, 480, 30), fmt(Pixels::YUY2, 1280, 1024, 15, 2) };
    CHECK(webcam::chooseAuto(old) == 1);

    // Only slow formats: the fastest.
    const std::vector<Format> slow = { fmt(Pixels::YUY2, 1920, 1080, 5), fmt(Pixels::YUY2, 1280, 720, 10) };
    CHECK(webcam::chooseAuto(slow) == 1);

    // 29.97 counts as 30.
    const std::vector<Format> ntsc = { fmt(Pixels::NV12, 640, 480, 30), fmt(Pixels::NV12, 1280, 720, 30000, 1001) };
    CHECK(webcam::chooseAuto(ntsc) == 1);

    // Nothing EZM can convert.
    CHECK(webcam::chooseAuto({ fmt(Pixels::Other, 1280, 720, 30) }) == -1);
    CHECK(webcam::chooseAuto({}) == -1);
}

TEST_CASE("webcam: a saved format is used while the device offers it, else Auto")
{
    const std::vector<Format> formats = { fmt(Pixels::MJPG, 1920, 1080, 30), fmt(Pixels::MJPG, 1280, 720, 30), fmt(Pixels::Other, 640, 480, 30) };
    CHECK(webcam::choose(formats, "1920x1080 30 fps MJPG") == 0);
    CHECK(webcam::choose(formats, "") == 1);
    CHECK(webcam::choose(formats, "3840x2160 30 fps NV12") == 1);
    CHECK(webcam::choose(formats, "640x480 30 fps H264") == 1); // never one EZM cannot convert

    const auto menu = webcam::menuFormats({ fmt(Pixels::MJPG, 640, 480, 30), fmt(Pixels::MJPG, 1920, 1080, 30), fmt(Pixels::MJPG, 1920, 1080, 30),
                                            fmt(Pixels::NV12, 1920, 1080, 60), fmt(Pixels::Other, 3840, 2160, 30) });
    CHECK(menu.size() == 3);
    CHECK(webcam::describe(menu[0]) == "1920x1080 60 fps NV12");
    CHECK(webcam::describe(menu[1]) == "1920x1080 30 fps MJPG");
    CHECK(webcam::describe(menu[2]) == "640x480 30 fps MJPG");
}

TEST_CASE("webcam: NV12 and YUY2 to BGRA (BT.709 and BT.601, limited and full range)")
{
    // 4 x 2 pixels: limited-range white, black, and the BT.709 / BT.601 codes of pure red.
    struct Case
    {
        webcam::Matrix matrix;
        bool full;
        int y, u, v;
        int r, g, b;
    };
    const Case cases[] = {
        { webcam::Matrix::BT709, false, 235, 128, 128, 255, 255, 255 },
        { webcam::Matrix::BT709, false, 16, 128, 128, 0, 0, 0 },
        { webcam::Matrix::BT709, false, 63, 102, 240, 255, 0, 0 },
        { webcam::Matrix::BT601, false, 81, 90, 240, 255, 0, 0 },
        { webcam::Matrix::BT601, true, 76, 85, 255, 254, 0, 0 },
        { webcam::Matrix::BT709, true, 255, 128, 128, 255, 255, 255 },
    };
    for (const auto& c : cases) {
        const int w = 4, h = 2;
        std::vector<std::uint8_t> y(static_cast<std::size_t>(w * h), static_cast<std::uint8_t>(c.y));
        std::vector<std::uint8_t> uv(static_cast<std::size_t>(w), 0);
        for (int i = 0; i < w; i += 2) {
            uv[static_cast<std::size_t>(i)] = static_cast<std::uint8_t>(c.u);
            uv[static_cast<std::size_t>(i + 1)] = static_cast<std::uint8_t>(c.v);
        }
        webcam::Planes in;
        in.pixels = Pixels::NV12;
        in.width = w;
        in.height = h;
        in.plane0 = y.data();
        in.pitch0 = w;
        in.plane1 = uv.data();
        in.pitch1 = w;
        in.matrix = c.matrix;
        in.fullRange = c.full;
        std::vector<std::uint8_t> out(static_cast<std::size_t>(w * h * 4));
        webcam::nv12ToBgra(in, out.data(), w * 4);
        CHECK(near(pixelAt(out, w, 0, 0), c.r, c.g, c.b));
        CHECK(near(pixelAt(out, w, 3, 1), c.r, c.g, c.b));

        std::vector<std::uint8_t> yuy2;
        for (int i = 0; i < w * h / 2; ++i)
            for (const int v : { c.y, c.u, c.y, c.v }) yuy2.push_back(static_cast<std::uint8_t>(v));
        webcam::Planes packed = in;
        packed.pixels = Pixels::YUY2;
        packed.plane0 = yuy2.data();
        packed.pitch0 = w * 2;
        packed.plane1 = nullptr;
        std::vector<std::uint8_t> out2(out.size());
        webcam::yuy2ToBgra(packed, out2.data(), w * 4);
        CHECK(out2 == out);
    }
}

TEST_CASE("webcam: chroma is shared by pixel pairs, rows by pairs (NV12), and a bottom-up pitch works")
{
    const int w = 4, h = 4;
    // Y ramps; the left UV pair is neutral, the right one pure-blue-ish.
    std::vector<std::uint8_t> y = { 16, 235, 16, 235, 16, 235, 16, 235, 235, 16, 235, 16, 235, 16, 235, 16 };
    std::vector<std::uint8_t> uv = { 128, 128, 240, 110, 128, 128, 128, 128 };
    webcam::Planes in;
    in.pixels = Pixels::NV12;
    in.width = w;
    in.height = h;
    in.plane0 = y.data();
    in.pitch0 = w;
    in.plane1 = uv.data();
    in.pitch1 = w;
    std::vector<std::uint8_t> out(static_cast<std::size_t>(w * h * 4));
    webcam::nv12ToBgra(in, out.data(), w * 4);
    CHECK(near(pixelAt(out, w, 0, 0), 0, 0, 0));
    CHECK(near(pixelAt(out, w, 1, 0), 255, 255, 255));
    CHECK(channel(pixelAt(out, w, 2, 1), 0) > 200); // the right pair of rows 0-1 is blue
    CHECK(near(pixelAt(out, w, 2, 2), 255, 255, 255)); // rows 2-3: neutral again
    CHECK(near(pixelAt(out, w, 3, 3), 0, 0, 0));

    // RGB32 bottom-up (negative pitch from the last row's start): rows come out flipped.
    std::vector<std::uint8_t> img(static_cast<std::size_t>(2 * 2 * 4), 0);
    img[0 * 8 + 2] = 255; // stored row 0 (bottom): red
    img[1 * 8 + 0] = 255; // stored row 1 (top): blue
    webcam::Planes up;
    up.pixels = Pixels::RGB32;
    up.width = 2;
    up.height = 2;
    up.plane0 = img.data() + 8;
    up.pitch0 = -8;
    std::vector<std::uint8_t> o(img.size());
    webcam::bgrxToBgra(up, o.data(), 8);
    CHECK(near(pixelAt(o, 2, 0, 0), 0, 0, 255));
    CHECK(near(pixelAt(o, 2, 0, 1), 255, 0, 0));
}

TEST_CASE("webcam: frames are placed by Fit and Fill, mirrored, as renderFrame places images")
{
    const int ow = 1280, oh = 720;
    std::vector<std::uint8_t> out(static_cast<std::size_t>(ow * oh * 4));
    webcam::Converter converter;

    // The frame's own size: straight in (red left, blue right).
    auto img = halves(ow, oh);
    CHECK(converter.convert(bgrx(img, ow, oh), Fit::Fill, false, out.data(), ow * 4, ow, oh));
    CHECK(near(pixelAt(out, ow, 10, 10), 255, 0, 0, 0));
    CHECK(near(pixelAt(out, ow, ow - 10, oh - 10), 0, 0, 255, 0));
    // Mirrored: blue left.
    CHECK(converter.convert(bgrx(img, ow, oh), Fit::Fill, true, out.data(), ow * 4, ow, oh));
    CHECK(near(pixelAt(out, ow, 10, 10), 0, 0, 255, 0));
    CHECK(near(pixelAt(out, ow, ow - 10, 10), 255, 0, 0, 0));

    // 4:3 at 640x480, Fit: black bars left and right (160 px each at 720 high).
    img = halves(640, 480);
    const auto bars = VirtualCamera::placement(640, 480, Fit::Fit, ow, oh);
    CHECK(bars == juce::Rectangle<float>(160.0f, 0.0f, 960.0f, 720.0f));
    CHECK(converter.convert(bgrx(img, 640, 480), Fit::Fit, false, out.data(), ow * 4, ow, oh));
    CHECK(near(pixelAt(out, ow, 100, 360), 0, 0, 0, 0));
    CHECK(near(pixelAt(out, ow, 170, 360), 255, 0, 0));
    CHECK(near(pixelAt(out, ow, 1100, 360), 0, 0, 255));
    CHECK(near(pixelAt(out, ow, 1200, 360), 0, 0, 0, 0));
    // Fill: the whole frame, cropped top and bottom.
    CHECK(converter.convert(bgrx(img, 640, 480), Fit::Fill, false, out.data(), ow * 4, ow, oh));
    CHECK(near(pixelAt(out, ow, 0, 0), 255, 0, 0));
    CHECK(near(pixelAt(out, ow, ow - 1, oh - 1), 0, 0, 255));
    // The split between the halves stays in the middle (no shift from the scaling).
    CHECK(channel(pixelAt(out, ow, ow / 2 - 3, 360), 16) > 200);
    CHECK(channel(pixelAt(out, ow, ow / 2 + 2, 360), 0) > 200);

    // 4K: halved first, still split in the middle; mirrored too.
    img = halves(3840, 2160);
    CHECK(converter.convert(bgrx(img, 3840, 2160), Fit::Fill, true, out.data(), ow * 4, ow, oh));
    CHECK(near(pixelAt(out, ow, 5, 5), 0, 0, 255));
    CHECK(near(pixelAt(out, ow, ow - 5, oh - 5), 255, 0, 0));
    CHECK(channel(pixelAt(out, ow, ow / 2 + 2, 360), 16) > 200);
    CHECK(channel(pixelAt(out, ow, ow / 2 - 3, 360), 0) > 200);

    // Nothing to convert.
    webcam::Planes none;
    CHECK(!converter.convert(none, Fit::Fill, false, out.data(), ow * 4, ow, oh));
    auto mjpg = bgrx(img, 3840, 2160);
    mjpg.pixels = Pixels::MJPG;
    CHECK(!converter.convert(mjpg, Fit::Fill, false, out.data(), ow * 4, ow, oh));
}

TEST_CASE("webcam: converting a frame is fast enough for 30 fps")
{
    const int ow = 1280, oh = 720;
    std::vector<std::uint8_t> out(static_cast<std::size_t>(ow * oh * 4));
    // 1080p mirrored (converted, then scaled), 720p (straight in), 720p mirrored.
    struct Case
    {
        int w, h;
        bool mirror;
        double limitMs;
    };
    for (const auto c : { Case{ 1920, 1080, true, 20.0 }, Case{ 1280, 720, false, 8.0 }, Case{ 1280, 720, true, 8.0 } }) {
        std::vector<std::uint8_t> y(static_cast<std::size_t>(c.w * c.h), 120), uv(static_cast<std::size_t>(c.w * c.h / 2), 128);
        webcam::Planes in;
        in.pixels = Pixels::NV12;
        in.width = c.w;
        in.height = c.h;
        in.plane0 = y.data();
        in.pitch0 = c.w;
        in.plane1 = uv.data();
        in.pitch1 = c.w;
        webcam::Converter converter;
        converter.convert(in, Fit::Fill, c.mirror, out.data(), ow * 4, ow, oh); // the tables and buffers
        const auto start = std::chrono::steady_clock::now();
        const int frames = 20;
        for (int i = 0; i < frames; ++i) converter.convert(in, Fit::Fill, c.mirror, out.data(), ow * 4, ow, oh);
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count() / frames;
        std::printf("    webcam: %dx%d NV12 to 1280x720 BGRA%s: %.2f ms a frame\n", c.w, c.h, c.mirror ? ", mirrored" : "", ms);
#ifdef NDEBUG
        CHECK(ms < c.limitMs); // a frame every 33 ms, on a thread of its own
#else
        (void) c.limitMs;
#endif
    }
}

TEST_CASE("webcam: the devices are listed in the background, one listing at a time, not again right away")
{
    webcam::Listing listing;
    CHECK(!listing.received());
    CHECK(!listing.inFlight());
    CHECK(listing.due(1000, 2000)); // never asked: now
    const auto first = listing.asked(1000);
    CHECK(listing.inFlight());
    CHECK(!listing.received());       // (the menu says "listing..." meanwhile)
    CHECK(!listing.due(1500, 2000));  // one at a time
    CHECK(!listing.due(10000, 2000)); // however long Windows takes...
    CHECK(listing.due(31000, 2000));  // ...within reason: one that never answers does not block the rest
    CHECK(!listing.due(31000, 2000, 60000));
    CHECK(listing.arrived(first));
    CHECK(listing.received());
    CHECK(!listing.inFlight());
    CHECK(!listing.due(2999, 2000)); // the menu opened again right away: the list as it came
    CHECK(listing.due(3000, 2000));
    const auto second = listing.asked(3000);
    CHECK(second != first);
    CHECK(listing.arrived(second));
    CHECK(listing.received());
    // A stuck request answered after a newer one was made: its list is stale, the newer
    // one is still awaited.
    webcam::Listing stuck;
    const auto old = stuck.asked(0);
    const auto fresh = stuck.asked(40000); // (due: stale after 30 s)
    CHECK(!stuck.arrived(old));
    CHECK(stuck.inFlight());
    CHECK(!stuck.received());
    CHECK(stuck.arrived(fresh));
    CHECK(stuck.received());
    // The millisecond counter wraps: still due after the interval.
    webcam::Listing late;
    late.arrived(late.asked(0xFFFFFF00u));
    CHECK(!late.due(0xFFFFFF80u, 2000));
    CHECK(late.due(0x00000800u, 2000));
}
