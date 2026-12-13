// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#include "../Test.h"

#include "CameraPreview.h"
#include "LevelMeter.h"
#include "MeterScale.h"

#include <EzmTheme.h>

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

TEST_CASE("meter: the peak hold is choosable, also until reset")
{
    meter::Ballistics b;
    b.holdSeconds = 1.5;
    b.update(dbToGain(-6.0f), 0.0);
    auto held = run(b, meter::kSilenceDb, 1.4, 60.0);
    CHECK_NEAR(held.peakDb, -6.0, 1e-3);
    auto gone = run(b, meter::kSilenceDb, 1.6, 60.0);
    CHECK(gone.peakDb == meter::kSilenceDb);

    meter::Ballistics forever;
    forever.holdSeconds = 0.0;
    forever.update(dbToGain(-6.0f), 0.0);
    auto still = run(forever, -40.0f, 600.0, 30.0);
    CHECK_NEAR(still.peakDb, -6.0, 1e-3);
    still.update(dbToGain(-3.0f), 0.1); // a higher one replaces it
    CHECK_NEAR(still.peakDb, -3.0, 1e-3);
}

TEST_CASE("meter: the peak is the highest of the last 0.8 s and leaves exactly then")
{
    meter::PeakWindow w;
    CHECK(w.maxDb() == meter::kSilenceDb);
    w.add(-6.0f, 0.0);
    CHECK(w.maxDb() == -6.0f);
    w.add(-20.0f, 0.5);
    CHECK(w.maxDb() == -6.0f);
    w.add(-30.0f, 0.2999); // 0.7999 s after the -6
    CHECK(w.maxDb() == -6.0f);
    w.add(-30.0f, 0.0001); // 0.8 s: the -6 has left, the -20 (0.3 s old) is the highest
    CHECK(w.maxDb() == -20.0f);
    w.add(meter::kSilenceDb, 0.5); // 0.8 s after the -20
    CHECK(w.maxDb() == -30.0f);
    w.add(meter::kSilenceDb, 0.8);
    CHECK(w.maxDb() == meter::kSilenceDb);

    // The same at any tick rate, also with irregular ticks: a peak counts for 0.8 s
    // (to within a tick), never longer, never shorter.
    for (double rate : { 15.0, 30.0, 60.0, 144.0 }) {
        meter::Ballistics b;
        b.update(dbToGain(-3.0f), 0.0);
        auto held = run(b, meter::kSilenceDb, 0.8 - 1.5 / rate, rate);
        CHECK_NEAR(held.peakDb, -3.0, 1e-3);
        auto gone = run(b, meter::kSilenceDb, 0.8 + 0.5 / rate, rate);
        CHECK(gone.peakDb == meter::kSilenceDb);
        auto floor = run(b, -10.0f, 5.0, rate);
        CHECK_NEAR(floor.peakDb, -10.0, 1e-3);
    }
    meter::PeakWindow irregular;
    const double steps[] = { 0.0, 0.013, 0.051, 0.002, 0.120, 0.033, 0.200, 0.017, 0.090, 0.004, 0.070, 0.150, 0.011 };
    const float peaks[] = { -40.0f, -12.0f, -30.0f, -50.0f, -25.0f, -8.0f, -45.0f, -35.0f, -60.0f, -20.0f, -55.0f, -70.0f, -65.0f };
    std::vector<std::pair<double, float>> history; // brute force: every peak with its time
    double now = 0.0;
    for (int round = 0; round < 6; ++round)
        for (std::size_t i = 0; i < std::size(steps); ++i) {
            now += steps[i];
            irregular.add(peaks[i], steps[i]);
            history.emplace_back(now, peaks[i]);
            float expected = meter::kSilenceDb;
            for (const auto& [t, db] : history)
                if (now - t < meter::kPeakWindowSeconds - 1e-6) expected = std::max(expected, db);
            CHECK(irregular.maxDb() == expected);
        }

    // A new, higher peak replaces the old one at once and counts for its own 0.8 s.
    meter::Ballistics b;
    b.update(dbToGain(-10.0f), 0.0);
    b = run(b, meter::kSilenceDb, 0.5, 30.0);
    b.update(dbToGain(-1.0f), 1.0 / 30.0);
    CHECK_NEAR(b.peakDb, -1.0, 1e-3);
    b = run(b, meter::kSilenceDb, 0.7, 30.0);
    CHECK_NEAR(b.peakDb, -1.0, 1e-3);
}

TEST_CASE("meter: the readout in tenths of a dB, -inf for silence")
{
    CHECK(meter::readoutTenths(meter::kSilenceDb) == meter::kSilentTenths);
    CHECK(meter::readoutTenths(std::nanf("")) == meter::kSilentTenths);
    CHECK(meter::formatReadout(meter::readoutTenths(meter::kSilenceDb)) == "-inf");
    CHECK(meter::formatReadout(meter::readoutTenths(-12.34f)) == "-12.3");
    CHECK(meter::formatReadout(meter::readoutTenths(-12.36f)) == "-12.4");
    CHECK(meter::formatReadout(meter::readoutTenths(-0.04f)) == "0.0");
    CHECK(meter::formatReadout(meter::readoutTenths(-0.06f)) == "-0.1");
    CHECK(meter::formatReadout(meter::readoutTenths(-0.5f)) == "-0.5");
    CHECK(meter::formatReadout(meter::readoutTenths(1.5f)) == "+1.5");
    CHECK(meter::formatReadout(meter::readoutTenths(-72.0f)) == "-72.0");
    CHECK(meter::formatReadout(meter::readoutTenths(-99.95f)) == "-100.0");

    // Coloured by the meter's zones; silence is dim.
    CHECK(PeakReadout::colourFor(meter::readoutTenths(-40.0f)) == ezm::theme::meterGreen);
    CHECK(PeakReadout::colourFor(-180) == ezm::theme::meterGreen);
    CHECK(PeakReadout::colourFor(-179) == ezm::theme::meterYellow);
    CHECK(PeakReadout::colourFor(-90) == ezm::theme::meterYellow);
    CHECK(PeakReadout::colourFor(-89) == ezm::theme::meterOrange);
    CHECK(PeakReadout::colourFor(-30) == ezm::theme::meterOrange);
    CHECK(PeakReadout::colourFor(-29) == ezm::theme::meterRed);
    CHECK(PeakReadout::colourFor(5) == ezm::theme::meterRed);
    CHECK(PeakReadout::colourFor(meter::kSilentTenths) == ezm::theme::textDim);
}

TEST_CASE("meter: the readout shows the higher channel and changes only by 0.1 dB")
{
    const double hold = LevelMeter::peakHold();
    LevelMeter::setPeakHold(0.8);
    LevelMeter m(LevelMeter::Orientation::Vertical, 2);
    m.setSize(14, 300);
    CHECK(m.readout().text() == "-inf");
    m.updateAt(0.0, dbToGain(-20.0f), dbToGain(-6.0f));
    CHECK(m.readout().text() == "-6.0");
    m.updateAt(0.3, dbToGain(-3.0f), dbToGain(-30.0f));
    CHECK(m.readout().text() == "-3.0");
    m.updateAt(0.6, dbToGain(-3.04f), 0.0f); // the same tenth: no change
    CHECK(m.readout().text() == "-3.0");
    m.updateAt(1.11, dbToGain(-14.0f), 0.0f); // the -3 left at 1.1 s, -3.04 is still in
    CHECK(m.readout().text() == "-3.0");
    m.updateAt(1.4, 0.0f, dbToGain(-14.0f));
    CHECK(m.readout().text() == "-14.0");
    m.updateAt(3.0, 0.0f, 0.0f);
    CHECK(m.readout().text() == "-inf");
    CHECK(m.channel(0).peakDb == meter::kSilenceDb);

    // A mono meter ignores the right channel.
    LevelMeter mono(LevelMeter::Orientation::Horizontal, 1);
    mono.setSize(80, 6);
    mono.updateAt(0.0, dbToGain(-24.0f), dbToGain(-1.0f));
    CHECK(mono.readout().text() == "-24.0");
    LevelMeter::setPeakHold(hold);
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
