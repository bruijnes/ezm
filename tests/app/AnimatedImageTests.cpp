// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#include "../Test.h"

#include "GifCompose.h"

#ifdef _WIN32
#include "AnimatedImage.h"
#endif

#include <cstdint>
#include <vector>

namespace {

constexpr std::uint32_t kRed = 0xffff0000u, kGreen = 0xff00ff00u, kBlue = 0xff0000ffu, kWhite = 0xffffffffu, kClear = 0;

std::vector<std::uint32_t> solid(int w, int h, std::uint32_t pixel)
{
    return std::vector<std::uint32_t>(static_cast<std::size_t>(w) * static_cast<std::size_t>(h), pixel);
}

// Every pixel of the canvas inside `r` is `inside`, every other one `outside`.
bool canvasIs(const anim::Canvas& c, anim::Rect r, std::uint32_t inside, std::uint32_t outside)
{
    for (int y = 0; y < c.height(); ++y)
        for (int x = 0; x < c.width(); ++x) {
            const bool in = x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h;
            if (c.at(x, y) != (in ? inside : outside)) return false;
        }
    return true;
}

} // namespace

TEST_CASE("gif: delays, disposal codes and loop counts")
{
    CHECK(anim::delayMs(0) == 100);
    CHECK(anim::delayMs(1) == 100);
    CHECK(anim::delayMs(2) == 20);
    CHECK(anim::delayMs(7) == 70);
    CHECK(anim::delayMs(250) == 2500);
    CHECK(anim::disposalFromCode(0) == anim::Disposal::Keep);
    CHECK(anim::disposalFromCode(1) == anim::Disposal::Keep);
    CHECK(anim::disposalFromCode(2) == anim::Disposal::Background);
    CHECK(anim::disposalFromCode(3) == anim::Disposal::Previous);
    CHECK(anim::disposalFromCode(5) == anim::Disposal::Keep);
    CHECK(anim::playsFromLoopCount(false, 0) == 0); // no extension: forever
    CHECK(anim::playsFromLoopCount(true, 0) == 0);  // 0: forever
    CHECK(anim::playsFromLoopCount(true, 2) == 3);  // first play + 2 repeats
}

TEST_CASE("gif: timeline with mixed delays loops forever")
{
    const anim::Timeline t({ 100, 20, 300, 50 }, 0);
    CHECK(t.lengthMs() == 470);
    CHECK(t.frameAt(-5) == 0);
    CHECK(t.frameAt(0) == 0);
    CHECK(t.frameAt(99) == 0);
    CHECK(t.frameAt(100) == 1);
    CHECK(t.frameAt(119) == 1);
    CHECK(t.frameAt(120) == 2);
    CHECK(t.frameAt(419) == 2);
    CHECK(t.frameAt(420) == 3);
    CHECK(t.frameAt(469) == 3);
    CHECK(t.frameAt(470) == 0);           // second play
    CHECK(t.frameAt(470 * 1000 + 125) == 2); // long after: still in step
}

TEST_CASE("gif: timeline with a loop count stops on the last frame")
{
    const anim::Timeline t({ 100, 100, 100 }, 2);
    CHECK(t.frameAt(250) == 2);
    CHECK(t.frameAt(300) == 0); // second play
    CHECK(t.frameAt(450) == 1);
    CHECK(t.frameAt(599) == 2);
    CHECK(t.frameAt(600) == 2); // done: the last frame stays
    CHECK(t.frameAt(100000) == 2);
    const anim::Timeline empty;
    CHECK(empty.frameAt(1234) == 0);
}

TEST_CASE("gif: frames shorter than the camera's tick are shown at the nearest tick")
{
    // 10 ms frames sampled every 33 ms: each tick shows the frame due then (some never show).
    const anim::Timeline t(std::vector<int>(10, 10), 0);
    CHECK(t.frameAt(33) == 3);
    CHECK(t.frameAt(66) == 6);
    CHECK(t.frameAt(99) == 9);
    CHECK(t.frameAt(132) == 3);
}

TEST_CASE("gif: thinning keeps the play length and long frames")
{
    std::vector<int> delays(300, 20);
    delays[150] = 2000; // a pause in the middle
    const auto th = anim::thinOut(delays, 100);
    CHECK(th.sourceIndex.size() <= 100);
    CHECK(th.sourceIndex.size() >= 50);
    CHECK(th.sourceIndex.size() == th.durationsMs.size());
    long total = 0;
    for (const int d : th.durationsMs) total += d;
    CHECK(total == 299 * 20 + 2000);
    CHECK(th.sourceIndex.front() == 0);
    bool pauseKept = false;
    for (std::size_t i = 0; i < th.sourceIndex.size(); ++i) {
        if (i > 0) CHECK(th.sourceIndex[i] > th.sourceIndex[i - 1]);
        if (th.sourceIndex[i] == 150) pauseKept = th.durationsMs[i] == 2000;
    }
    CHECK(pauseKept);

    // Within the budget: unchanged.
    const auto same = anim::thinOut({ 10, 20, 30 }, 100);
    CHECK(same.sourceIndex == (std::vector<std::size_t>{ 0, 1, 2 }));
    CHECK(same.durationsMs == (std::vector<int>{ 10, 20, 30 }));

    // Every frame long: still within the budget.
    const auto longOnes = anim::thinOut(std::vector<int>(1000, 500), 100);
    CHECK(longOnes.sourceIndex.size() <= 100);
}

TEST_CASE("gif: composing with each disposal method")
{
    anim::Canvas c(8, 8);
    CHECK(canvasIs(c, {}, kClear, kClear));

    // 0: full red, keep.
    const auto red = solid(8, 8, kRed);
    c.draw(red.data(), 8, { 0, 0, 8, 8 }, anim::Disposal::Keep);
    CHECK(canvasIs(c, {}, kClear, kRed));

    // 1: green 4x4 at 2,2, then restore to background.
    const auto green = solid(4, 4, kGreen);
    c.draw(green.data(), 4, { 2, 2, 4, 4 }, anim::Disposal::Background);
    CHECK(canvasIs(c, { 2, 2, 4, 4 }, kGreen, kRed));

    // 2: blue 2x2 at 0,0 (after the green area cleared), then restore to previous.
    const auto blue = solid(2, 2, kBlue);
    c.draw(blue.data(), 2, { 0, 0, 2, 2 }, anim::Disposal::Previous);
    CHECK(c.at(0, 0) == kBlue && c.at(1, 1) == kBlue);
    CHECK(c.at(2, 2) == kClear && c.at(5, 5) == kClear);
    CHECK(c.at(7, 7) == kRed && c.at(6, 1) == kRed);

    // 3: white 2x2 at 6,6; the blue area is back to red.
    const auto white = solid(2, 2, kWhite);
    c.draw(white.data(), 2, { 6, 6, 2, 2 }, anim::Disposal::Keep);
    CHECK(c.at(0, 0) == kRed && c.at(1, 1) == kRed);
    CHECK(c.at(3, 3) == kClear);
    CHECK(c.at(6, 6) == kWhite && c.at(7, 7) == kWhite);

    // 4: transparent pixels leave the canvas as it is.
    const std::vector<std::uint32_t> row{ kClear, kBlue, kClear, kBlue };
    c.draw(row.data(), 4, { 0, 7, 4, 1 }, anim::Disposal::Keep);
    CHECK(c.at(0, 7) == kRed && c.at(1, 7) == kBlue && c.at(2, 7) == kRed && c.at(3, 7) == kBlue);
}

TEST_CASE("gif: restore to previous after restore to previous, and clipping")
{
    anim::Canvas c(4, 4);
    const auto red = solid(4, 4, kRed);
    c.draw(red.data(), 4, { 0, 0, 4, 4 }, anim::Disposal::Previous); // first frame, previous: back to clear
    const auto green = solid(2, 2, kGreen);
    c.draw(green.data(), 2, { 1, 1, 2, 2 }, anim::Disposal::Previous);
    CHECK(canvasIs(c, { 1, 1, 2, 2 }, kGreen, kClear));
    // Partly outside the canvas: only the inside part, and the disposal restores just that.
    const auto blue = solid(3, 3, kBlue);
    c.draw(blue.data(), 3, { 2, 2, 3, 3 }, anim::Disposal::Background);
    CHECK(canvasIs(c, { 2, 2, 2, 2 }, kBlue, kClear));
    c.draw(nullptr, 0, {}, anim::Disposal::Keep); // an empty frame: the disposal still happens
    CHECK(canvasIs(c, {}, kClear, kClear));
    // Wholly outside: nothing drawn.
    c.draw(blue.data(), 3, { 10, -5, 3, 3 }, anim::Disposal::Keep);
    CHECK(canvasIs(c, {}, kClear, kClear));
}

TEST_CASE("gif: half-transparent pixels blend over the canvas")
{
    anim::Canvas c(1, 1);
    const std::uint32_t red = kRed;
    c.draw(&red, 1, { 0, 0, 1, 1 }, anim::Disposal::Keep);
    const std::uint32_t halfBlue = 0x80000080u; // premultiplied 50 % blue
    c.draw(&halfBlue, 1, { 0, 0, 1, 1 }, anim::Disposal::Keep);
    CHECK(c.at(0, 0) == 0xff7f0080u);
}

#ifdef _WIN32

namespace {

// ImageMagick: an 8x8 GIF, loop count 2 (3 plays), five frames:
//  0: 8x8 red, 10/100 s, none; 1: 4x4 lime at 2,2, delay 0, background;
//  2: 2x2 blue at 0,0, 30/100 s, previous; 3: 2x2 white at 6,6, 5/100 s, none;
//  4: 4x1 at 0,7 transparent/yellow/transparent/yellow, 1/100 s.
const unsigned char kTestGif[] = {
    0x47, 0x49, 0x46, 0x38, 0x39, 0x61, 0x08, 0x00, 0x08, 0x00, 0xf0, 0x00, 0x00, 0xff, 0x00, 0x00, 0x00, 0x00, 0x00, 0x21, 0xff,
    0x0b, 0x4e, 0x45, 0x54, 0x53, 0x43, 0x41, 0x50, 0x45, 0x32, 0x2e, 0x30, 0x03, 0x01, 0x02, 0x00, 0x00, 0x21, 0xf9, 0x04, 0x04,
    0x0a, 0x00, 0x00, 0x00, 0x2c, 0x00, 0x00, 0x00, 0x00, 0x08, 0x00, 0x08, 0x00, 0x00, 0x02, 0x07, 0x84, 0x8f, 0xa9, 0xcb, 0xed,
    0x5d, 0x00, 0x00, 0x21, 0xf9, 0x04, 0x08, 0x00, 0x00, 0x00, 0x00, 0x2c, 0x02, 0x00, 0x02, 0x00, 0x04, 0x00, 0x04, 0x00, 0x80,
    0x00, 0xff, 0x00, 0x00, 0x00, 0x00, 0x02, 0x04, 0x84, 0x8f, 0x09, 0x05, 0x00, 0x21, 0xf9, 0x04, 0x0c, 0x1e, 0x00, 0x00, 0x00,
    0x2c, 0x00, 0x00, 0x00, 0x00, 0x02, 0x00, 0x02, 0x00, 0x80, 0x00, 0x00, 0xff, 0x00, 0x00, 0x00, 0x02, 0x02, 0x84, 0x51, 0x00,
    0x21, 0xf9, 0x04, 0x04, 0x05, 0x00, 0x00, 0x00, 0x2c, 0x06, 0x00, 0x06, 0x00, 0x02, 0x00, 0x02, 0x00, 0x80, 0xff, 0xff, 0xff,
    0x00, 0x00, 0x00, 0x02, 0x02, 0x84, 0x51, 0x00, 0x21, 0xf9, 0x04, 0x01, 0x01, 0x00, 0x00, 0x00, 0x2c, 0x00, 0x00, 0x07, 0x00,
    0x04, 0x00, 0x01, 0x00, 0x80, 0x00, 0x00, 0x00, 0xff, 0xff, 0x00, 0x02, 0x02, 0x44, 0x5c, 0x00, 0x3b,
};

// A single 4x4 red frame.
const unsigned char kStillGif[] = {
    0x47, 0x49, 0x46, 0x38, 0x39, 0x61, 0x04, 0x00, 0x04, 0x00, 0xf0, 0x00, 0x00, 0xff, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x21, 0xf9, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0x2c, 0x00, 0x00, 0x00, 0x00, 0x04, 0x00, 0x04, 0x00, 0x00, 0x02,
    0x04, 0x84, 0x8f, 0x09, 0x05, 0x00, 0x3b,
};

juce::File writeTemp(const unsigned char* bytes, std::size_t size)
{
    auto file = juce::File::createTempFile(".gif");
    file.replaceWithData(bytes, size);
    return file;
}

juce::uint32 argb(const juce::Image& image, int x, int y) { return image.getPixelAt(x, y).getARGB(); }

} // namespace

TEST_CASE("gif: WIC decodes and composes an animated GIF")
{
    const auto file = writeTemp(kTestGif, sizeof kTestGif);
    std::atomic<bool> cancel{ false };
    anim::Animation a;
    CHECK(anim::looksLikeGif(file));
    const bool ok = anim::loadAnimation(file, anim::kMaxFrames, nullptr, cancel, a);
    CHECK(ok);
    if (ok) {
        CHECK(a.frames.size() == 5);
        CHECK(a.sourceFrames == 5);
        CHECK(a.canvasWidth == 8 && a.canvasHeight == 8);
        CHECK(a.timeline.durationsMs() == (std::vector<int>{ 100, 100, 300, 50, 100 }));
        CHECK(a.timeline.plays() == 3);
        if (a.frames.size() == 5) {
            const auto& f = a.frames;
            CHECK(argb(f[0], 0, 0) == kRed && argb(f[0], 7, 7) == kRed);
            CHECK(argb(f[1], 2, 2) == kGreen && argb(f[1], 5, 5) == kGreen && argb(f[1], 1, 1) == kRed && argb(f[1], 6, 6) == kRed);
            CHECK(argb(f[2], 0, 0) == kBlue && argb(f[2], 1, 1) == kBlue);
            CHECK(f[2].getPixelAt(3, 3).getAlpha() == 0); // background: transparent
            CHECK(argb(f[2], 7, 7) == kRed);
            CHECK(argb(f[3], 0, 0) == kRed && argb(f[3], 1, 1) == kRed); // previous: red again
            CHECK(f[3].getPixelAt(4, 4).getAlpha() == 0);
            CHECK(argb(f[3], 6, 6) == kWhite && argb(f[3], 7, 7) == kWhite);
            CHECK(argb(f[4], 0, 7) == kRed && argb(f[4], 1, 7) == 0xffffff00u && argb(f[4], 2, 7) == kRed
                  && argb(f[4], 3, 7) == 0xffffff00u);
            CHECK(argb(f[4], 6, 6) == kWhite);
        }
    }

    // Thinned to two frames: the play still lasts 650 ms.
    anim::Animation thin;
    CHECK(anim::loadAnimation(file, 2, nullptr, cancel, thin));
    CHECK(thin.frames.size() == 2);
    CHECK(thin.timeline.lengthMs() == 650);

    // Rendered: what `render` returns is kept.
    anim::Animation rendered;
    CHECK(anim::loadAnimation(
        file, anim::kMaxFrames, [](const juce::Image& canvas) { return canvas.rescaled(16, 16, juce::Graphics::lowResamplingQuality); },
        cancel, rendered));
    CHECK(rendered.frames.size() == 5 && rendered.frames[0].getWidth() == 16);

    // Cancelled: nothing.
    std::atomic<bool> cancelled{ true };
    anim::Animation none;
    CHECK(!anim::loadAnimation(file, anim::kMaxFrames, nullptr, cancelled, none));
    CHECK(none.frames.empty());
    file.deleteFile();
}

TEST_CASE("gif: a single-frame GIF and a non-GIF are not animations")
{
    std::atomic<bool> cancel{ false };
    const auto still = writeTemp(kStillGif, sizeof kStillGif);
    anim::Animation a;
    CHECK(anim::looksLikeGif(still));
    CHECK(!anim::loadAnimation(still, anim::kMaxFrames, nullptr, cancel, a));
    still.deleteFile();
    const unsigned char png[] = { 0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a };
    const auto other = writeTemp(png, sizeof png);
    CHECK(!anim::looksLikeGif(other));
    CHECK(!anim::loadAnimation(other, anim::kMaxFrames, nullptr, cancel, a));
    other.deleteFile();
}

#endif
