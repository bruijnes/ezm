// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#include "../Test.h"

#include "Overlay.h"
#include "Ticker.h"

#include <chrono>
#include <cstdio>

namespace {

std::uint32_t opaque(juce::Colour c) { return c.withAlpha(1.0f).getPixelARGB().getNativeARGB(); }
int alphaOf(std::uint32_t p) { return static_cast<int>(p >> 24); }
int red(std::uint32_t p) { return static_cast<int>((p >> 16) & 0xff); }
int green(std::uint32_t p) { return static_cast<int>((p >> 8) & 0xff); }
int blue(std::uint32_t p) { return static_cast<int>(p & 0xff); }

juce::Image solid(int w, int h, juce::Colour c)
{
    juce::Image image(juce::Image::ARGB, w, h, false, juce::SoftwareImageType());
    image.clear(image.getBounds(), c);
    return image;
}

} // namespace

TEST_CASE("overlay: the key colour is transparent, far colours stay opaque")
{
    for (const auto keyColour : { overlay::kGreen, overlay::kBlue, overlay::kMagenta }) {
        overlay::KeySettings s;
        s.colour = keyColour;
        const overlay::Keyer k(s);
        CHECK(k.key(opaque(keyColour)) == 0);
        // Neutral colours (and skin) are far from every key.
        for (const auto c : { juce::Colours::white, juce::Colours::black, juce::Colour(0xff808080), juce::Colour(0xffe0ac8a) })
            CHECK(alphaOf(k.key(opaque(c))) == 255);
    }
    overlay::KeySettings green;
    const overlay::Keyer k(green);
    CHECK(alphaOf(k.key(opaque(juce::Colours::red))) == 255);
    CHECK(alphaOf(k.key(opaque(juce::Colour(0xff0000ff)))) == 255);
    // Darker and lighter greens are keyed too (a background's shading).
    CHECK(alphaOf(k.key(opaque(juce::Colour(0xff10c818)))) == 0);
    CHECK(alphaOf(k.key(opaque(juce::Colour(0xff40ff40)))) == 0);
    // A fully opaque colour, keyed, stays fully opaque and unchanged when far from the key.
    CHECK(k.key(opaque(juce::Colour(0xff336699))) == opaque(juce::Colour(0xff336699)));
}

TEST_CASE("overlay: the soft edge rises monotonically from the key colour")
{
    overlay::KeySettings s;
    s.smoothness = 0.15f;
    const overlay::Keyer k(s);
    // From green to white in small steps: the alpha never drops, starts at 0, ends at 255,
    // and passes through partial values (a soft edge, not a hard cut).
    int last = -1, partial = 0;
    for (int i = 0; i <= 255; ++i) {
        const int a = alphaOf(k.key(opaque(juce::Colour(static_cast<juce::uint8>(i), 255, static_cast<juce::uint8>(i)))));
        CHECK(a >= last);
        if (a > 0 && a < 255) ++partial;
        last = a;
    }
    CHECK(alphaOf(k.key(opaque(overlay::kGreen))) == 0);
    CHECK(last == 255);
    CHECK(partial > 10);
    // Less smoothness: a harder edge (fewer partial steps).
    s.smoothness = 0.02f;
    const overlay::Keyer hard(s);
    int hardPartial = 0;
    for (int i = 0; i <= 255; ++i)
        if (const int a = alphaOf(hard.key(opaque(juce::Colour(static_cast<juce::uint8>(i), 255, static_cast<juce::uint8>(i)))));
            a > 0 && a < 255)
            ++hardPartial;
    CHECK(hardPartial < partial);
    // More similarity keys more.
    s = {};
    const auto greenish = opaque(juce::Colour(0xff70c070));
    s.similarity = 0.25f;
    const int low = alphaOf(overlay::Keyer(s).key(greenish));
    s.similarity = 0.33f;
    const int high = alphaOf(overlay::Keyer(s).key(greenish));
    CHECK(low > high);
}

TEST_CASE("overlay: spill suppression takes the key's tint off")
{
    // A greenish grey, opaque after keying: with spill its green comes down to the others.
    const auto c = opaque(juce::Colour(0xff60d060));
    overlay::KeySettings s;
    s.similarity = 0.15f;
    s.smoothness = 0.02f;
    s.spill = 0.001f; // (practically) none
    const auto none = overlay::Keyer(s).key(c);
    s.spill = 1.0f;
    const auto strong = overlay::Keyer(s).key(c);
    CHECK(alphaOf(none) == 255);
    CHECK(alphaOf(strong) == 255);
    CHECK(green(none) == 0xd0);
    CHECK(green(strong) < green(none) - 20);
    CHECK(red(strong) > red(none)); // towards the luma
    CHECK(std::abs(green(strong) - red(strong)) < std::abs(green(none) - red(none)));
    // With a magenta key, magenta's channels (red and blue) come down instead.
    s.colour = overlay::kMagenta;
    const auto m = overlay::Keyer(s).key(opaque(juce::Colour(0xffb080b0)));
    CHECK(alphaOf(m) == 255);
    CHECK(red(m) < 0xb0);
    CHECK(blue(m) < 0xb0);
    CHECK(green(m) > 0x80);
}

TEST_CASE("overlay: existing alpha is kept and the result is premultiplied")
{
    overlay::KeySettings s;
    const overlay::Keyer k(s);
    // Half-transparent white (premultiplied: 0x80808080): far from the key, stays as it is.
    const std::uint32_t halfWhite = 0x80808080u;
    CHECK(k.key(halfWhite) == halfWhite);
    // A half-transparent key colour is gone.
    CHECK(k.key(0x80008000u) == 0);
    CHECK(k.key(0) == 0);
    // Opacity multiplies the alpha, and the colour channels with it (premultiplied).
    s.opacity = 0.5f;
    const auto p = overlay::Keyer(s).key(opaque(juce::Colour(0xffff4020)));
    CHECK(std::abs(alphaOf(p) - 128) <= 1);
    CHECK(std::abs(red(p) - 128) <= 1);
    CHECK(std::abs(green(p) - 32) <= 1);
    CHECK(red(p) <= alphaOf(p) && green(p) <= alphaOf(p) && blue(p) <= alphaOf(p));
    // Every keyed pixel of a soft edge is a valid premultiplied pixel.
    s = {};
    s.smoothness = 0.4f;
    s.spill = 0.5f;
    const overlay::Keyer soft(s);
    for (int i = 0; i < 256; i += 3)
        for (int a = 1; a < 256; a += 37) {
            const juce::Colour c(static_cast<juce::uint8>(i), 255, static_cast<juce::uint8>(255 - i), static_cast<juce::uint8>(a));
            const auto q = soft.key(c.getPixelARGB().getNativeARGB());
            CHECK(red(q) <= alphaOf(q) && green(q) <= alphaOf(q) && blue(q) <= alphaOf(q));
            CHECK(alphaOf(q) <= a);
        }
}

TEST_CASE("overlay: keying an image finds the runs, blending draws only them")
{
    // A 64 x 8 green image with a white box (x 10..29, rows 2..4) and a half-transparent red
    // pixel at (40, 6).
    juce::Image src = solid(64, 8, overlay::kGreen);
    src.clear({ 10, 2, 20, 3 }, juce::Colours::white);
    src.setPixelAt(40, 6, juce::Colour(0x80ff0000));
    const auto keyed = overlay::key(src, {});
    CHECK(!keyed.empty());
    CHECK(keyed.rowStart.size() == 9);
    CHECK(keyed.rowStart[2 + 1] - keyed.rowStart[2] == 1);
    const auto& run = keyed.runs[keyed.rowStart[2]];
    CHECK(run.x == 10 && run.length == 20 && run.opaque && run.y == 2);
    CHECK(keyed.rowStart[1] == keyed.rowStart[0]); // nothing in rows 0, 1
    CHECK(keyed.rowStart[7] - keyed.rowStart[6] == 1 && !keyed.runs[keyed.rowStart[6]].opaque);

    juce::Image frame = solid(64, 8, juce::Colour(0xff204060));
    overlay::blend(frame, keyed, 0, 8);
    CHECK(frame.getPixelAt(5, 3) == juce::Colour(0xff204060)); // keyed away: the frame shows
    CHECK(frame.getPixelAt(15, 3) == juce::Colours::white);
    // Half red over (0x20, 0x40, 0x60): about (0x8f, 0x20, 0x30).
    const auto mixed = frame.getPixelAt(40, 6);
    CHECK(mixed.getAlpha() == 255);
    CHECK(std::abs(mixed.getRed() - 0x8f) <= 2 && std::abs(mixed.getGreen() - 0x20) <= 2 && std::abs(mixed.getBlue() - 0x30) <= 2);

    // Only the rows asked for.
    juce::Image part = solid(64, 8, juce::Colour(0xff204060));
    overlay::blend(part, keyed, 4, 8);
    CHECK(part.getPixelAt(15, 3) == juce::Colour(0xff204060));
    CHECK(part.getPixelAt(15, 4) == juce::Colours::white);

    // Half of it (a fade): opaque white half way, the half red a quarter; nothing at 0.
    juce::Image half = solid(64, 8, juce::Colour(0xff204060));
    overlay::blend(half, keyed, 0, 8, 0);
    CHECK(half.getPixelAt(15, 3) == juce::Colour(0xff204060));
    overlay::blend(half, keyed, 0, 8, overlay::kFull / 2);
    const auto white = half.getPixelAt(15, 3), red = half.getPixelAt(40, 6);
    CHECK(white.getAlpha() == 255 && red.getAlpha() == 255);
    CHECK(std::abs(white.getRed() - 0x8f) <= 2 && std::abs(white.getGreen() - 0x9f) <= 2 && std::abs(white.getBlue() - 0xaf) <= 2);
    CHECK(std::abs(red.getRed() - 0x58) <= 2 && std::abs(red.getGreen() - 0x30) <= 2 && std::abs(red.getBlue() - 0x48) <= 2);
    CHECK(half.getPixelAt(5, 3) == juce::Colour(0xff204060));

    // All green: nothing to draw.
    CHECK(overlay::key(solid(16, 4, overlay::kGreen), {}).empty());
    // A JPEG-like RGB image is converted first.
    CHECK(!overlay::key(solid(16, 4, juce::Colours::white).convertedToFormat(juce::Image::RGB), {}).empty());
}

TEST_CASE("overlay: under the ticker band, mirrored with the frame")
{
    juce::ScopedJuceInitialiser_GUI gui;
    // As CameraOutput composes: the image, then the overlay, then the band.
    const int w = 1280, h = 720, band = ticker::bandHeight(h);
    juce::Image frame = solid(w, h, juce::Colour(0xff404040));
    // The overlay: a white bar along the bottom (under the band too) at the left, on green;
    // with Mirror on it is rendered mirrored, i.e. at the right.
    juce::Image ov = solid(w, h, overlay::kGreen);
    ov.clear({ w - 200, h - 150, 200, 150 }, juce::Colours::white);
    const auto keyed = overlay::key(ov, {});
    overlay::blend(frame, keyed, 0, h);
    CHECK(frame.getPixelAt(w - 100, h - 120) == juce::Colours::white);
    ticker::drawBand(frame, {}, 0, [](juce::uint64) { return juce::Image(); }, true);
    // In the band's rows the overlay is covered by the band (darker), above it it is as it was.
    CHECK(frame.getPixelAt(w - 100, h - band / 2).getRed() < 0x80);
    CHECK(frame.getPixelAt(w - 100, h - band - 5) == juce::Colours::white);
    // The band's rows are flipped back: the overlay's side stays (brighter at the right).
    CHECK(frame.getPixelAt(w - 100, h - band / 2).getRed() > frame.getPixelAt(100, h - band / 2).getRed());
}

TEST_CASE("overlay: key colour as stored")
{
    CHECK(overlay::colourToString(overlay::kGreen) == "00ff00");
    CHECK(overlay::colourFromString("ff00ff") == overlay::kMagenta);
    CHECK(overlay::colourFromString("#0000FF") == overlay::kBlue);
    CHECK(overlay::colourFromString("nonsense") == overlay::kGreen);
    CHECK(overlay::colourFromString("") == overlay::kGreen);
}

TEST_CASE("overlay: keying and blending at the camera's size are fast")
{
    // A lower third and a frame border: what an overlay typically is.
    juce::Image ov = solid(1280, 720, overlay::kGreen);
    {
        juce::Graphics g(ov);
        g.setColour(juce::Colours::white);
        g.drawRect(0, 0, 1280, 720, 24);
        g.setColour(juce::Colour(0xff1a3c80));
        g.fillRoundedRectangle(80.0f, 520.0f, 700.0f, 110.0f, 12.0f);
    }
    juce::Image frame = solid(1280, 720, juce::Colour(0xff404040));
    using clock = std::chrono::steady_clock;
    const auto t0 = clock::now();
    overlay::Keyed keyed;
    for (int i = 0; i < 10; ++i) keyed = overlay::key(ov, {});
    const auto t1 = clock::now();
    for (int i = 0; i < 100; ++i) overlay::blend(frame, keyed, 0, 720);
    const auto t2 = clock::now();
    const double keyMs = std::chrono::duration<double, std::milli>(t1 - t0).count() / 10;
    const double blendMs = std::chrono::duration<double, std::milli>(t2 - t1).count() / 100;
    std::printf("    overlay: key %.2f ms, blend %.3f ms per 1280x720 frame (%zu runs)\n", keyMs, blendMs, keyed.runs.size());
    CHECK(keyMs < 100); // generous: debug builds and slow machines
    CHECK(blendMs < 20);

    // A photographic one (hardly a colour repeats): the worst case, e.g. a dithered GIF scaled up.
    juce::Image photo(juce::Image::ARGB, 1280, 720, false, juce::SoftwareImageType());
    juce::Random random(42);
    for (int y = 0; y < 720; ++y)
        for (int x = 0; x < 1280; ++x)
            photo.setPixelAt(x, y, juce::Colour(static_cast<juce::uint8>(x / 5 + random.nextInt(8)), static_cast<juce::uint8>(y / 3 + random.nextInt(8)),
                                                static_cast<juce::uint8>((x + y) / 8 + random.nextInt(8))));
    const overlay::Keyer keyer({});
    const auto t3 = clock::now();
    for (int i = 0; i < 5; ++i) keyed = overlay::key(photo, keyer);
    const double photoMs = std::chrono::duration<double, std::milli>(clock::now() - t3).count() / 5;
    std::printf("    overlay: key %.2f ms for a noisy gradient\n", photoMs);
    CHECK(photoMs < 200);
}

TEST_CASE("overlay: without keying only the image's own transparency counts")
{
    overlay::KeySettings settings;
    settings.keyed = false;
    settings.opacity = 0.5f;
    const overlay::Keyer keyer(settings);
    CHECK(keyer.mask(0, 255, 0) == 255); // pure green stays
    CHECK(keyer.spillAmount(0, 255, 0) == 255);
    const auto green = keyer.key(0xff00ff00u);
    CHECK((green >> 24) == 128); // only the opacity
    CHECK(keyer.key(0x00000000u) == 0u);
}
