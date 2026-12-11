// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#include "../Test.h"

#include "CameraPreview.h"
#include "LevelMeter.h"
#include "MeterScale.h"

namespace {

float dbToGain(float db) { return std::pow(10.0f, db / 20.0f); }

// Runs a meter for `seconds` at `rateHz` with the same peak each tick.
meter::Ballistics run(meter::Ballistics b, float peakDb, double seconds, double rateHz)
{
    const int ticks = static_cast<int>(seconds * rateHz + 0.5);
    for (int i = 0; i < ticks; ++i) b.update(peakDb <= meter::kSilenceDb ? 0.0f : dbToGain(peakDb), 1.0 / rateHz);
    return b;
}

} // namespace

TEST_CASE("meter: colour zones at -18, -9 and -3 dBFS")
{
    using meter::Zone;
    CHECK(meter::zoneOf(-60.0f) == Zone::Green);
    CHECK(meter::zoneOf(-18.0f) == Zone::Green);
    CHECK(meter::zoneOf(-17.9f) == Zone::Yellow);
    CHECK(meter::zoneOf(-9.0f) == Zone::Yellow);
    CHECK(meter::zoneOf(-8.9f) == Zone::Orange);
    CHECK(meter::zoneOf(-3.0f) == Zone::Orange);
    CHECK(meter::zoneOf(-2.9f) == Zone::Red);
    CHECK(meter::zoneOf(0.0f) == Zone::Red);
}

TEST_CASE("meter: gain to dB, silence and NaN read as silence, clamped above")
{
    CHECK_NEAR(meter::gainToDb(1.0f), 0.0, 1e-4);
    CHECK_NEAR(meter::gainToDb(0.5f), -6.0206, 1e-3);
    CHECK(meter::gainToDb(0.0f) == meter::kSilenceDb);
    CHECK(meter::gainToDb(std::nanf("")) == meter::kSilenceDb);
    CHECK(meter::gainToDb(1000.0f) == 12.0f);
}

TEST_CASE("meter: segments run from -60 to 0 dB and zone borders are segment borders")
{
    for (int count : { 8, 19, 40, 75, 120 }) {
        const auto segments = meter::layoutSegments(count);
        CHECK(std::abs(static_cast<int>(segments.size()) - count) <= 3);
        CHECK_NEAR(segments.front().bottomDb, -60.0, 1e-4);
        CHECK_NEAR(segments.back().topDb, 0.0, 1e-4);
        int borders = 0;
        for (std::size_t i = 0; i < segments.size(); ++i) {
            const auto& s = segments[i];
            CHECK(s.topDb > s.bottomDb);
            if (i > 0) CHECK_NEAR(segments[i - 1].topDb, s.bottomDb, 1e-4);
            CHECK(meter::zoneOf(s.topDb) == s.zone); // every segment lies inside its zone
            if (i > 0 && segments[i - 1].zone != s.zone) {
                ++borders;
                CHECK(s.bottomDb == -18.0f || s.bottomDb == -9.0f || s.bottomDb == -3.0f);
            }
        }
        CHECK(borders == 3);
        CHECK(segments.front().zone == meter::Zone::Green);
        CHECK(segments.back().zone == meter::Zone::Red);
    }
}

TEST_CASE("meter: a level lights the segments below it")
{
    const auto segments = meter::layoutSegments(40);
    CHECK(meter::litSegments(segments, meter::kSilenceDb) == 0);
    CHECK(meter::litSegments(segments, -60.0f) == 0);
    CHECK(meter::litSegments(segments, 0.0f) == static_cast<int>(segments.size()));
    const int atGreenTop = meter::litSegments(segments, -18.0f);
    CHECK(segments[static_cast<std::size_t>(atGreenTop - 1)].zone == meter::Zone::Green);
    const int aboveGreen = meter::litSegments(segments, -17.0f);
    CHECK(segments[static_cast<std::size_t>(aboveGreen - 1)].zone == meter::Zone::Yellow);
}

TEST_CASE("meter: instant attack, 20 dB/s release, the same at any tick rate")
{
    meter::Ballistics b;
    b.update(dbToGain(-6.0f), 0.0);
    CHECK_NEAR(b.levelDb, -6.0, 1e-3);
    for (double rate : { 15.0, 30.0, 60.0, 144.0 }) {
        auto after = run(b, meter::kSilenceDb, 1.0, rate);
        CHECK_NEAR(after.levelDb, -26.0, 0.05);
        after = run(b, -40.0f, 3.0, rate); // releases down to the new level, not below
        CHECK_NEAR(after.levelDb, -40.0, 1e-3);
    }
}

TEST_CASE("meter: the peak holds for 1.5 s, then falls, never below the level")
{
    meter::Ballistics b;
    b.update(dbToGain(-3.0f), 0.0);
    for (double rate : { 30.0, 60.0 }) {
        auto held = run(b, meter::kSilenceDb, 1.4, rate);
        CHECK_NEAR(held.peakDb, -3.0, 1e-3);
        auto fallen = run(b, meter::kSilenceDb, 2.0, rate); // 0.5 s past the hold at 30 dB/s
        CHECK_NEAR(fallen.peakDb, -18.0, 0.2);
        auto floor = run(b, -10.0f, 5.0, rate);
        CHECK_NEAR(floor.peakDb, -10.0, 1e-3);
        CHECK(floor.peakDb >= floor.levelDb);
    }
    // A new, higher peak restarts the hold.
    auto again = run(b, meter::kSilenceDb, 1.0, 30.0);
    again.update(dbToGain(-1.0f), 1.0 / 30.0);
    again = run(again, meter::kSilenceDb, 1.4, 30.0);
    CHECK_NEAR(again.peakDb, -1.0, 1e-3);
}

TEST_CASE("meter: clip latches at -0.1 dBFS until it is reset")
{
    meter::Ballistics b;
    b.update(dbToGain(-0.2f), 0.03);
    CHECK(!b.clipped);
    b.update(dbToGain(-0.1f), 0.03);
    CHECK(b.clipped);
    b = run(b, meter::kSilenceDb, 10.0, 30.0);
    CHECK(b.clipped);

    LevelMeter m(LevelMeter::Orientation::Vertical, 2);
    m.setSize(14, 300);
    m.updateAt(0.0, 0.1f, dbToGain(0.0f));
    CHECK(m.clipped());
    CHECK(!m.channel(0).clipped);
    m.updateAt(5.0, 0.0f, 0.0f);
    CHECK(m.clipped());
    m.resetClip();
    CHECK(!m.clipped());
    CHECK(m.channel(0).levelDb < -60.0f);
}

TEST_CASE("camera preview: downscale averages and keeps the picture")
{
    juce::Image source(juce::Image::ARGB, 1280, 720, true, juce::SoftwareImageType());
    {
        juce::Graphics g(source);
        g.setColour(juce::Colour(0xff204080));
        g.fillRect(0, 0, 643, 720);
        g.setColour(juce::Colours::white);
        g.fillRect(643, 0, 637, 720);
    }
    const auto small = CameraPreview::downscale(source, 240, 135);
    CHECK(small.getWidth() == 240 && small.getHeight() == 135);
    CHECK(small.getPixelAt(10, 60) == juce::Colour(0xff204080));
    CHECK(small.getPixelAt(230, 60) == juce::Colours::white);
    const auto edge = small.getPixelAt(120, 60); // straddles the border: a mix
    CHECK(edge.getRed() > 0x20 && edge.getRed() < 0xff);
    CHECK(!CameraPreview::downscale({}, 240, 135).isValid());
    const auto same = CameraPreview::downscale(source, 1280, 720);
    CHECK(same.getPixelAt(642, 0) == juce::Colour(0xff204080));
    CHECK(same.getPixelAt(643, 0) == juce::Colours::white);
}
