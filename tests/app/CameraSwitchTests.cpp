// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#include "../Test.h"

#include "CameraSwitch.h"
#include "CameraTransition.h"

#include <chrono>
#include <cstdio>
#include <random>
#include <vector>

namespace {

using transition::Fade;

int channel(std::uint32_t p, int i) { return static_cast<int>((p >> (8 * i)) & 0xff); }

// Premultiplied BGRA: every colour channel at most the alpha.
std::vector<std::uint32_t> randomPremultiplied(std::size_t n, std::uint32_t seed)
{
    std::mt19937 rng(seed);
    std::vector<std::uint32_t> v(n);
    for (auto& p : v) {
        const auto a = rng() % 256;
        const auto c = [&] { return a == 0 ? 0u : rng() % (a + 1); };
        p = (a << 24) | (c() << 16) | (c() << 8) | c();
    }
    return v;
}

} // namespace

TEST_CASE("transition: the blend's ends are exact, its middle the mean")
{
    const std::size_t n = 1283; // not a multiple of 4: the SIMD loop's tail too
    const auto a = randomPremultiplied(n, 1), b = randomPremultiplied(n, 2);
    std::vector<std::uint32_t> out(n);
    transition::blend(a.data(), b.data(), out.data(), n, 0);
    CHECK(out == a);
    transition::blend(a.data(), b.data(), out.data(), n, transition::kOne);
    CHECK(out == b);
    transition::blend(a.data(), b.data(), out.data(), n, transition::kOne / 2);
    bool mean = true;
    for (std::size_t i = 0; i < n; ++i)
        for (int c = 0; c < 4; ++c) mean = mean && channel(out[i], c) == (channel(a[i], c) + channel(b[i], c)) / 2;
    CHECK(mean);
    // Out of range weights are clamped.
    transition::blend(a.data(), b.data(), out.data(), n, -5);
    CHECK(out == a);
    transition::blend(a.data(), b.data(), out.data(), n, 999);
    CHECK(out == b);
}

TEST_CASE("transition: the SIMD blend gives the portable one's bytes, in place too")
{
    const std::size_t n = 4099;
    const auto a = randomPremultiplied(n, 3), b = randomPremultiplied(n, 4);
    std::vector<std::uint32_t> fast(n), slow(n);
    bool same = true;
    for (int w = 0; w <= transition::kOne; w += 7) {
        transition::blend(a.data(), b.data(), fast.data(), n, w);
        transition::blendScalar(a.data(), b.data(), slow.data(), n, w);
        same = same && fast == slow;
        // Each channel between its two ends, and at a + (b - a) * w / 256 rounded down.
        for (std::size_t i = 0; i < n; i += 97)
            for (int c = 0; c < 4; ++c) {
                const int x = channel(a[i], c), y = channel(b[i], c);
                same = same && channel(fast[i], c) == (x * (transition::kOne - w) + y * w) / transition::kOne;
            }
    }
    CHECK(same);
    auto inPlace = a;
    transition::blend(inPlace.data(), b.data(), inPlace.data(), n, 77);
    transition::blendScalar(a.data(), b.data(), slow.data(), n, 77);
    CHECK(inPlace == slow);
}

TEST_CASE("transition: a mix of premultiplied pixels stays premultiplied; opaque stays opaque")
{
    const std::size_t n = 2048;
    const auto a = randomPremultiplied(n, 5), b = randomPremultiplied(n, 6);
    std::vector<std::uint32_t> out(n);
    bool valid = true;
    for (int w = 1; w < transition::kOne; w += 13) {
        transition::blend(a.data(), b.data(), out.data(), n, w);
        for (const auto p : out) valid = valid && channel(p, 0) <= channel(p, 3) && channel(p, 1) <= channel(p, 3) && channel(p, 2) <= channel(p, 3);
    }
    CHECK(valid);
    std::vector<std::uint32_t> black(n, 0xff000000u), white(n, 0xffffffffu);
    bool opaque = true;
    for (int w = 0; w <= transition::kOne; ++w) {
        transition::blend(black.data(), white.data(), out.data(), n, w);
        for (const auto p : out) opaque = opaque && (p >> 24) == 0xff;
    }
    CHECK(opaque);
}

TEST_CASE("transition: a 1280x720 mix is cheap")
{
    const std::size_t n = 1280 * 720;
    const auto a = randomPremultiplied(n, 7), b = randomPremultiplied(n, 8);
    std::vector<std::uint32_t> out(n);
    const auto start = std::chrono::steady_clock::now();
    for (int i = 0; i < 30; ++i) transition::blend(a.data(), b.data(), out.data(), n, i * 8);
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count() / 30.0;
    std::printf("  transition: 1280x720 mix %.2f ms\n", ms);
#if defined(NDEBUG)
    CHECK(ms < 8.0); // a fade adds 30 of these a second: well under a quarter of a core
#endif
}

TEST_CASE("transition: the fade runs from the old picture to the new by time")
{
    Fade fade;
    CHECK(!fade.active());
    CHECK(fade.weight() == transition::kOne);
    CHECK(fade.start(1000, 500, true) == Fade::From::Shown);
    CHECK(fade.phase() == Fade::Phase::Fading);
    CHECK(fade.showsOldOnly());
    CHECK(fade.update(1000) == 0);
    CHECK(fade.update(1125) == 64);
    CHECK(fade.update(1250) == 128);
    CHECK(fade.update(1499) < transition::kOne);
    CHECK(fade.active());
    CHECK(fade.update(1500) == transition::kOne);
    CHECK(!fade.active());
    // A clock that seems to go back never mixes backwards past the start.
    fade.start(2000, 500, true);
    CHECK(fade.update(1990) == 0);
    // The weight never falls while time goes on.
    int last = 0;
    bool rising = true;
    for (std::int64_t t = 2000; t <= 2600; t += 7) {
        const int w = fade.update(t);
        rising = rising && w >= last;
        last = w;
    }
    CHECK(rising);
    CHECK(last == transition::kOne);
}

TEST_CASE("transition: a new source without a frame is waited for, then faded to anyway")
{
    Fade fade;
    fade.start(0, 500, false);
    CHECK(fade.phase() == Fade::Phase::Waiting);
    CHECK(fade.update(100) == 0);
    CHECK(fade.update(transition::kFirstFrameWaitMs - 1) == 0);
    CHECK(fade.phase() == Fade::Phase::Waiting);
    // Not there in time: the fade starts where the wait ended.
    CHECK(fade.update(transition::kFirstFrameWaitMs + 250) == 128);
    CHECK(fade.phase() == Fade::Phase::Fading);
    CHECK(fade.update(transition::kFirstFrameWaitMs + 500) == transition::kOne);

    // The first frame comes during the wait: the fade starts then.
    fade.start(10'000, 1000, false);
    CHECK(fade.update(10'120) == 0);
    fade.targetReady(10'120);
    CHECK(fade.phase() == Fade::Phase::Fading);
    CHECK(fade.update(10'620) == 128);
    fade.targetReady(10'700); // (only while waiting)
    CHECK(fade.update(10'870) == 192);
}

TEST_CASE("transition: a switch during a fade starts from what shows; Cut switches at once")
{
    Fade fade;
    fade.start(0, 500, true);
    fade.update(250);
    // Mixing: the mix as it is becomes the old picture.
    CHECK(fade.start(250, 500, true) == Fade::From::Mix);
    CHECK(fade.weight() == 0);
    CHECK(fade.update(500) == 128);
    // Waiting (only the old picture shows): that picture stays the old one.
    CHECK(fade.start(500, 500, false) == Fade::From::Mix);
    CHECK(fade.start(510, 500, false) == Fade::From::Held);
    CHECK(fade.phase() == Fade::Phase::Waiting);
    // Begun but not yet mixed: held too.
    fade.start(600, 500, true);
    CHECK(fade.start(601, 500, true) == Fade::From::Held);
    // Cut: no fade (and one under way stops).
    CHECK(fade.start(700, 0, true) == Fade::From::Held);
    CHECK(!fade.active());
    CHECK(fade.weight() == transition::kOne);
    CHECK(fade.start(800, 0, false) == Fade::From::Shown);
    CHECK(!fade.active());
}

TEST_CASE("transition: saved fade times are made sane")
{
    CHECK(transition::sanitize(-1) == 0);
    CHECK(transition::sanitize(0) == 0);
    CHECK(transition::sanitize(250) == 250);
    CHECK(transition::sanitize(1'000'000) == transition::kMaxMs);
    bool listed = false;
    for (const int ms : transition::kChoicesMs) listed = listed || ms == transition::kDefaultMs;
    CHECK(listed);
}

TEST_CASE("camera switch: the current source is lit; unusable ones are greyed and say why")
{
    using camswitch::Source;
    camswitch::Facts f;
    f.cameraOn = true;
    f.source = Source::Browser;
    f.hasImage = true;
    auto b = camswitch::describe(f);
    CHECK(!b[camswitch::kImage].lit && b[camswitch::kBrowser].lit && !b[camswitch::kWebcam].lit);
    CHECK(b[camswitch::kImage].usable);
    CHECK(!b[camswitch::kBrowser].usable); // no extension connected
    CHECK(b[camswitch::kBrowser].tooltip.contains("no browser extension"));
    CHECK(!b[camswitch::kWebcam].usable);
    CHECK(b[camswitch::kWebcam].tooltip.startsWith("No webcam chosen"));
    CHECK(b[camswitch::kImage].tooltip.contains("Ctrl+1") && b[camswitch::kBrowser].tooltip.contains("Ctrl+2")
          && b[camswitch::kWebcam].tooltip.contains("Ctrl+3"));
    CHECK(!b[camswitch::kImage].tooltip.contains("is off"));

    f.browserConnected = true;
    f.webcamChosen = true;
    f.webcamName = "Cam";
    b = camswitch::describe(f);
    CHECK(b[camswitch::kBrowser].usable && b[camswitch::kWebcam].usable);
    f.webcamMissing = true;
    b = camswitch::describe(f);
    CHECK(!b[camswitch::kWebcam].usable);
    CHECK(b[camswitch::kWebcam].tooltip.contains("not connected"));
    f.webcamMissing = false;
    f.webcamProblem = "in use by another app";
    b = camswitch::describe(f);
    CHECK(!b[camswitch::kWebcam].usable);
    CHECK(b[camswitch::kWebcam].tooltip.contains("in use by another app"));

    f.hasImage = false;
    f.cameraOn = false;
    b = camswitch::describe(f);
    CHECK(!b[camswitch::kImage].usable);
    CHECK(b[camswitch::kImage].tooltip.contains("EZM Camera is off"));

    // The toggles: lit when on; the overlay greyed without an image.
    CHECK(!b[camswitch::kOverlay].lit && !b[camswitch::kOverlay].usable);
    f.overlayOn = f.hasOverlay = f.tickerOn = true;
    b = camswitch::describe(f);
    CHECK(b[camswitch::kOverlay].lit && b[camswitch::kOverlay].usable && b[camswitch::kTicker].lit);
}

TEST_CASE("camera switch: a click switches, or first asks for what the source lacks")
{
    using camswitch::Action;
    using camswitch::Source;
    camswitch::Facts f;
    f.source = Source::Image;
    f.hasImage = true;
    CHECK(camswitch::clickAction(Source::Image, f, true) == Action::None);
    CHECK(camswitch::clickAction(Source::Browser, f, true) == Action::Switch); // not connected: switches all the same
    CHECK(camswitch::clickAction(Source::Webcam, f, true) == Action::ChooseWebcam);
    CHECK(camswitch::clickAction(Source::Webcam, f, false) == Action::ChooseWebcam);
    f.webcamChosen = true;
    CHECK(camswitch::clickAction(Source::Webcam, f, true) == Action::Switch);
    f.webcamMissing = true; // greyed, still switches (it shows when plugged in)
    CHECK(camswitch::clickAction(Source::Webcam, f, false) == Action::Switch);
    f.source = Source::Webcam;
    CHECK(camswitch::clickAction(Source::Webcam, f, true) == Action::ChooseWebcam); // another one
    CHECK(camswitch::clickAction(Source::Webcam, f, false) == Action::None);
    f.hasImage = false;
    CHECK(camswitch::clickAction(Source::Image, f, false) == Action::ChooseImage);
    CHECK(camswitch::sourceAt(camswitch::kImage) == Source::Image && camswitch::sourceAt(camswitch::kBrowser) == Source::Browser
          && camswitch::sourceAt(camswitch::kWebcam) == Source::Webcam);
}
