// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#include "Test.h"

#include "ezm/FaderLaw.h"
#include "ezm/mcu/McuSurface.h"

#include <algorithm>

using namespace ezm;
using namespace ezm::mcu;

namespace {

bool contains(const std::vector<Message>& msgs, const Message& m)
{
    return std::find(msgs.begin(), msgs.end(), m) != msgs.end();
}

void send(McuSurface& s, Message m)
{
    s.handleMidi(m.data(), m.size());
}

} // namespace

TEST_CASE("fader law: unity at 75%, round trip")
{
    CHECK_NEAR(fader::positionToDb(0.75f), 0.0, 1e-5);
    CHECK_NEAR(fader::positionToDb(1.0f), 10.0, 1e-5);
    CHECK(fader::positionToDb(0.0f) <= fader::kMinDb);
    for (float p = 0.01f; p < 1.0f; p += 0.07f) CHECK_NEAR(fader::dbToPosition(fader::positionToDb(p)), p, 1e-4);
}

TEST_CASE("mcu: parse fader, touch, buttons and v-pots")
{
    const Message f = faderPosition(3, 1.0f);
    auto e = parse(f.data(), f.size());
    CHECK(e.type == EventType::Fader && e.strip == 3);
    CHECK_NEAR(e.position, 1.0, 1e-6);

    const std::uint8_t touch[] = { 0x90, 0x70, 0x7F };
    e = parse(touch, 3);
    CHECK(e.type == EventType::FaderTouch && e.strip == kMasterFader && e.pressed);

    const std::uint8_t mute[] = { 0x90, 0x12, 0x7F };
    e = parse(mute, 3);
    CHECK(e.type == EventType::Button && e.note == 0x12 && e.strip == 2 && e.pressed);

    const std::uint8_t ccw[] = { 0xB0, 0x15, 0x43 };
    e = parse(ccw, 3);
    CHECK(e.type == EventType::VPot && e.strip == 5 && e.delta == -3);
}

TEST_CASE("mcu: encode lcd, meter and leds")
{
    const Message l = lcd(56, "Hi");
    const Message expected{ 0xF0, 0x00, 0x00, 0x66, 0x14, 0x12, 56, 'H', 'i', 0xF7 };
    CHECK(l == expected);
    CHECK((meter(2, 12) == Message{ 0xD0, 0x2C }));
    CHECK(meterLevelFromPeak(1.0f) == 12);
    CHECK(meterLevelFromPeak(0.0f) == 0);
    CHECK((led(0x10, true) == Message{ 0x90, 0x10, 0x7F }));
    CHECK((channelMeterMode(3, true, true, true) == Message{ 0xF0, 0x00, 0x00, 0x66, 0x14, 0x20, 0x03, 0x07, 0xF7 }));
    CHECK((lcdMeterOrientation(true) == Message{ 0xF0, 0x00, 0x00, 0x66, 0x14, 0x21, 0x01, 0xF7 }));
}

TEST_CASE("mcu surface: faders, mute, banking and motor sync")
{
    RoutingGraph g;
    std::vector<NodeId> strips;
    for (int i = 0; i < 10; ++i) strips.push_back(g.addStrip("Ch " + std::to_string(i + 1), 1));
    const auto main = g.addOutput("Main", { 0, 1 });

    McuSurface s(g);
    s.setMasterOutput(main);

    auto first = s.refresh();
    CHECK(contains(first, channelMeterMode(0, true, true, true)));
    CHECK(contains(first, channelMeterMode(7, true, true, true)));
    CHECK(!contains(s.refresh(), channelMeterMode(0, true, true, true))); // only once per connection
    CHECK(contains(first, faderPosition(0, fader::dbToPosition(0.0f))));
    CHECK(contains(first, lcd(0, "Ch 1   ")));

    send(s, faderPosition(0, 0.5f));
    CHECK_NEAR(g.state(strips[0])->gainDb.load(), -10.0, 0.01);

    send(s, { 0x90, note::Mute + 1, 0x7F });
    CHECK(g.state(strips[1])->mute.load());
    CHECK(contains(s.refresh(), led(note::Mute + 1, true)));

    // GUI moves a fader: motor follows unless the fader is touched.
    send(s, { 0x90, note::FaderTouch + 2, 0x7F });
    g.state(strips[2])->gainDb.store(-30.0f);
    CHECK(!contains(s.refresh(), faderPosition(2, fader::dbToPosition(-30.0f))));
    send(s, { 0x90, note::FaderTouch + 2, 0x00 });
    CHECK(contains(s.refresh(), faderPosition(2, fader::dbToPosition(-30.0f))));

    send(s, { 0x90, note::BankRight, 0x7F });
    CHECK(s.bankOffset() == 2); // clamped: only 10 strips
    send(s, faderPosition(0, 0.75f));
    CHECK_NEAR(g.state(strips[2])->gainDb.load(), 0.0, 0.01);

    send(s, faderPosition(kMasterFader, 0.0f));
    CHECK(g.state(main)->gainDb.load() <= fader::kMinDb);
}

TEST_CASE("mcu surface: custom layout picks and orders the faders")
{
    RoutingGraph g;
    std::vector<NodeId> strips;
    for (int i = 0; i < 12; ++i) strips.push_back(g.addStrip("Ch " + std::to_string(i + 1), 1));

    McuSurface s(g);
    s.setLayout({ strips[9], strips[0], strips[4] }); // three faders, custom order

    send(s, faderPosition(0, 0.5f));
    CHECK_NEAR(g.state(strips[9])->gainDb.load(), -10.0, 0.01);
    send(s, faderPosition(2, 0.5f));
    CHECK_NEAR(g.state(strips[4])->gainDb.load(), -10.0, 0.01);

    // Fader 4 has no strip: moving it changes nothing, and the LCD cell is blank.
    send(s, faderPosition(3, 0.5f));
    for (int i = 0; i < 12; ++i)
        if (i != 9 && i != 4) CHECK_NEAR(g.state(strips[static_cast<std::size_t>(i)])->gainDb.load(), 0.0, 1e-6);
    s.invalidate();
    CHECK(contains(s.refresh(), lcd(3 * 7, "       ")));

    // An explicit empty layout means no strips on the surface (not "all strips").
    s.setLayout({});
    send(s, faderPosition(1, 0.5f));
    CHECK_NEAR(g.state(strips[1])->gainDb.load(), 0.0, 1e-6);
    s.setLayout({ strips[9], strips[0], strips[4] });

    // Banking stays within the layout; a removed strip simply drops out.
    send(s, { 0x90, note::BankRight, 0x7F });
    CHECK(s.bankOffset() == 0);
    g.removeNode(strips[9]);
    send(s, faderPosition(0, 0.75f));
    CHECK_NEAR(g.state(strips[0])->gainDb.load(), 0.0, 0.01);
}

TEST_CASE("fader law: 0 dB maximum uses the full travel")
{
    CHECK_NEAR(fader::positionToDb(1.0f, 0.0f), 0.0, 1e-4);
    CHECK(fader::positionToDb(0.0f, 0.0f) <= fader::kMinDb);
    CHECK_NEAR(fader::dbToPosition(0.0f, 0.0f), 1.0, 1e-6);
    CHECK_NEAR(fader::dbToPosition(6.0f, 0.0f), 1.0, 1e-6); // above the maximum: top of travel
    for (float p = 0.02f; p < 1.0f; p += 0.07f) CHECK_NEAR(fader::dbToPosition(fader::positionToDb(p, 0.0f), 0.0f), p, 1e-4);
    CHECK_NEAR(fader::positionToDb(0.5f, 10.0f), fader::positionToDb(0.5f), 1e-6);
}

TEST_CASE("mcu surface: fader maximum 0 dB")
{
    RoutingGraph g;
    const auto a = g.addStrip("A", 1);
    McuSurface s(g);
    s.setFaderMaxDb(0.0f);
    send(s, faderPosition(0, 1.0f));
    CHECK_NEAR(g.state(a)->gainDb.load(), 0.0, 1e-3);
    g.state(a)->gainDb.store(-10.0f);
    CHECK(contains(s.refresh(), faderPosition(0, fader::dbToPosition(-10.0f, 0.0f))));
}

TEST_CASE("mcu surface: TRACK switches the V-Pots to input trim")
{
    RoutingGraph g;
    const auto a = g.addStrip("A", 1);
    McuSurface s(g);
    CHECK(contains(s.refresh(), led(note::AssignPan, true)));

    send(s, { 0x90, note::AssignTrack, 0x7F });
    CHECK(s.vpotMode() == McuSurface::VPotMode::Trim);
    send(s, { 0xB0, 0x10, 0x04 }); // 4 ticks clockwise
    CHECK_NEAR(g.state(a)->trimDb.load(), 2.0, 1e-6);
    CHECK_NEAR(g.state(a)->pan.load(), 0.0, 1e-6);
    const auto msgs = s.refresh();
    CHECK(contains(msgs, led(note::AssignTrack, true)));
    CHECK(contains(msgs, lcd(kLcdWidth, "T+2.0  ")));

    send(s, { 0x90, note::VPotPush, 0x7F }); // push: trim back to 0 dB
    CHECK_NEAR(g.state(a)->trimDb.load(), 0.0, 1e-6);
    send(s, { 0x90, note::AssignPan, 0x7F });
    send(s, { 0xB0, 0x10, 0x45 }); // 5 ticks counter-clockwise
    CHECK_NEAR(g.state(a)->pan.load(), -0.1, 1e-5);
}

TEST_CASE("mcu surface: outputs and buses on faders, master on any output")
{
    RoutingGraph g;
    const auto a = g.addStrip("A", 1);
    const auto main = g.addOutput("Main", { 0, 1 });
    const auto monitors = g.addOutput("Output 15-16", { 14, 15 });
    McuSurface s(g);
    s.setLayout({ a, main });
    s.setMasterOutput(monitors);

    send(s, faderPosition(1, 0.5f));
    CHECK_NEAR(g.state(main)->gainDb.load(), -10.0, 0.01);
    send(s, { 0x90, note::Mute + 1, 0x7F });
    CHECK(g.state(main)->mute.load());
    send(s, { 0x90, note::Solo + 1, 0x7F }); // no solo on outputs
    CHECK(!g.state(main)->solo.load());
    send(s, faderPosition(kMasterFader, 0.5f));
    CHECK_NEAR(g.state(monitors)->gainDb.load(), -10.0, 0.01);
}

TEST_CASE("mcu surface: an FX fader (control node) has fader and mute, no V-Pot or solo")
{
    RoutingGraph g;
    const auto a = g.addStrip("A", 1);
    const auto fx = g.addControl("Reverb 1");
    McuSurface s(g);
    s.setLayout({ a, fx });
    auto msgs = s.refresh();
    CHECK(contains(msgs, lcd(7, "Reverb ")));
    CHECK(contains(msgs, lcd(kLcdWidth + 7, "  +0.0 ")));

    send(s, faderPosition(1, 0.5f));
    CHECK_NEAR(g.state(fx)->gainDb.load(), -10.0, 0.01);
    send(s, { 0x90, note::Mute + 1, 0x7F });
    CHECK(g.state(fx)->mute.load());
    send(s, { 0x90, note::Solo + 1, 0x7F });
    CHECK(!g.state(fx)->solo.load());
    send(s, { 0xB0, 0x11, 0x04 }); // V-Pot 2: nothing to turn
    CHECK_NEAR(g.state(fx)->pan.load(), 0.0, 1e-6);
    send(s, { 0x90, note::AssignTrack, 0x7F }); // trim mode: the FX fader still shows its level
    msgs = s.refresh();
    CHECK(contains(msgs, lcd(kLcdWidth, "T+0.0  ")));
    CHECK(!contains(msgs, lcd(kLcdWidth + 7, "T+0.0  ")));
    // Without a layout (every strip), control nodes are not on the surface.
    s.clearLayout();
    CHECK(contains(s.refresh(), lcd(7, "       ")));
}
