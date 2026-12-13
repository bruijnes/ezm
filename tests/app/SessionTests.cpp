// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#include "../Test.h"

#include "Session.h"

using namespace ezm;

namespace {

const juce::StringArray kInputs{ "Input 1", "Input 2", "Loop 1", "Loop 2" };
const juce::StringArray kOutputs{ "Output 1", "Output 2", "Output 3", "Output 4" };

Session::Strip* strip(Session& s, const juce::String& key)
{
    for (auto& st : s.strips())
        if (st.key == key) return &st;
    return nullptr;
}

NodeId output(const Session& s, const juce::String& key)
{
    for (const auto& d : s.destinations())
        if (d.key == key) return d.id;
    return kInvalidNode;
}

} // namespace

TEST_CASE("session: default build routes every strip to Main")
{
    Session s;
    RoutingGraph g;
    const auto main = s.build(g, kInputs, kOutputs);
    CHECK(main != kInvalidNode);
    CHECK(g.nodesOfKind(NodeKind::Strip).size() == 4);
    CHECK(output(s, "Main") == main);
    CHECK(output(s, "Output 3-4") != kInvalidNode);
    for (auto* st : s.present()) CHECK(g.route(st->id, main) != nullptr);
}

TEST_CASE("session: capture + rebuild keeps faders, routes and mic guard")
{
    Session s;
    RoutingGraph g;
    auto main = s.build(g, kInputs, kOutputs);
    auto* in1 = strip(s, "Input 1");
    g.state(in1->id)->gainDb.store(-6.0f);
    g.state(in1->id)->pan.store(-0.5f);
    g.state(in1->id)->trimDb.store(4.5f);
    g.state(strip(s, "Input 2")->id)->mute.store(true);
    g.state(main)->gainDb.store(-3.0f);
    g.addCoupling(main, in1->inputId, LoopPolicy::Dim, -20.0f);
    g.connect(strip(s, "Loop 1")->id, output(s, "Output 3-4"));
    s.capture(g, main);

    RoutingGraph g2;
    main = s.build(g2, kInputs, kOutputs);
    CHECK_NEAR(g2.state(strip(s, "Input 1")->id)->gainDb.load(), -6.0, 1e-6);
    CHECK_NEAR(g2.state(strip(s, "Input 1")->id)->pan.load(), -0.5, 1e-6);
    CHECK_NEAR(g2.state(strip(s, "Input 1")->id)->trimDb.load(), 4.5, 1e-6);
    CHECK(g2.state(strip(s, "Input 2")->id)->mute.load());
    CHECK_NEAR(g2.state(main)->gainDb.load(), -3.0, 1e-6);
    CHECK(g2.couplings().size() == 1);
    CHECK(g2.route(strip(s, "Loop 1")->id, output(s, "Output 3-4")) != nullptr);
    CHECK(g2.route(strip(s, "Loop 1")->id, main) != nullptr);
}

TEST_CASE("session: xml round trip keeps everything")
{
    Session s;
    RoutingGraph g;
    auto main = s.build(g, kInputs, kOutputs);
    g.state(strip(s, "Input 2")->id)->gainDb.store(-12.5f);
    g.state(strip(s, "Input 2")->id)->trimDb.store(-3.0f);
    g.state(strip(s, "Input 2")->id)->meterPost.store(true);
    g.disconnect(strip(s, "Input 2")->id, main);
    strip(s, "Loop 1")->stereo = true;
    strip(s, "Input 1")->onSurface = false;
    s.addBus("Phones");
    s.capture(g, main);

    const auto xml = s.toXml();
    Session loaded;
    loaded.fromXml(*xml);
    RoutingGraph g2;
    main = loaded.build(g2, kInputs, kOutputs);

    CHECK(g2.nodesOfKind(NodeKind::Strip).size() == 3); // Loop 1-2 is one stereo strip
    CHECK_NEAR(g2.state(strip(loaded, "Input 2")->id)->gainDb.load(), -12.5, 1e-4);
    CHECK_NEAR(g2.state(strip(loaded, "Input 2")->id)->trimDb.load(), -3.0, 1e-4);
    CHECK(g2.state(strip(loaded, "Input 2")->id)->meterPost.load());
    CHECK(!g2.state(strip(loaded, "Input 1")->id)->meterPost.load()); // pre-fader by default
    CHECK(g2.route(strip(loaded, "Input 2")->id, main) == nullptr);
    CHECK(g2.route(strip(loaded, "Input 1")->id, main) != nullptr);
    CHECK(!strip(loaded, "Input 1")->onSurface);
    CHECK(strip(loaded, "Loop 1")->displayName == "Loop 1-2");
    CHECK(g2.node(strip(loaded, "Loop 1")->id)->numChannels == 2);
    CHECK(strip(loaded, "Loop 2")->id == kInvalidNode);
    CHECK(loaded.buses().size() == 1);
    CHECK(g2.route(loaded.buses()[0].id, main) != nullptr);
}

TEST_CASE("session: older saves without routes still route to Main")
{
    juce::XmlElement xml("session");
    auto* e = xml.createNewChildElement("strip");
    e->setAttribute("key", "Input 1");
    e->setAttribute("stereo", false);
    Session s;
    s.fromXml(xml);
    RoutingGraph g;
    const auto main = s.build(g, kInputs, kOutputs);
    CHECK(g.route(strip(s, "Input 1")->id, main) != nullptr);
    CHECK_NEAR(g.state(strip(s, "Input 1")->id)->gainDb.load(), 0.0, 1e-6);
}

TEST_CASE("session: bus routing and removal")
{
    Session s;
    RoutingGraph g;
    auto main = s.build(g, kInputs, kOutputs);
    const auto name = s.addBus("Phones");
    CHECK(name == "Phones");
    CHECK(s.addBus("Phones") == "Phones 2");
    s.removeBus("Phones 2");
    strip(s, "Input 1")->destinations.add("Phones");
    s.capture(g, main); // note: capture rewrites destinations from the graph
    strip(s, "Input 1")->destinations.addIfNotAlreadyThere("Phones");

    RoutingGraph g2;
    main = s.build(g2, kInputs, kOutputs);
    const auto bus = s.buses()[0].id;
    CHECK(g2.route(strip(s, "Input 1")->id, bus) != nullptr);
    CHECK(g2.route(bus, main) != nullptr);

    s.removeBus("Phones");
    CHECK(!strip(s, "Input 1")->destinations.contains("Phones"));
}

TEST_CASE("session: routes survive a start where the outputs were missing")
{
    Session s;
    RoutingGraph g;
    s.build(g, kInputs, {}); // e.g. another program held the device's outputs
    s.capture(g, kInvalidNode);
    const auto xml = s.toXml();

    Session loaded;
    loaded.fromXml(*xml);
    RoutingGraph g2;
    const auto main = loaded.build(g2, kInputs, kOutputs);
    for (auto* st : loaded.present()) CHECK(g2.route(st->id, main) != nullptr);
}

TEST_CASE("session: monitor output and outputs on the surface")
{
    Session s;
    RoutingGraph g;
    CHECK(s.build(g, kInputs, kOutputs) == output(s, "Main"));

    s.setMonitorKey("Output 3-4");
    strip(s, "Input 1")->micGuard = true;
    s.setOnSurface("Output 3-4", true);
    s.addBus("Phones");
    s.setOnSurface("Phones", true);
    const auto xml = s.toXml();

    Session loaded;
    loaded.fromXml(*xml);
    RoutingGraph g2;
    const auto monitor = loaded.build(g2, kInputs, kOutputs);
    CHECK(monitor == output(loaded, "Output 3-4"));
    CHECK(g2.couplings().size() == 1 && g2.couplings()[0].output == monitor); // MIC dims the monitors
    const auto order = loaded.surfaceOrder();
    CHECK(order.size() == 6); // 4 channels, then Phones and Output 3-4
    CHECK(order[4] == loaded.buses()[0].id);
    CHECK(order[5] == monitor);

    loaded.setMonitorKey("Gone"); // unknown key: back to Main
    RoutingGraph g3;
    CHECK(loaded.build(g3, kInputs, kOutputs) == output(loaded, "Main"));
}

TEST_CASE("session: the MCU follows the mixer's visible channels")
{
    Session s;
    RoutingGraph g;
    s.build(g, kInputs, kOutputs);
    CHECK(s.mcuFollowsMixer()); // on for new sessions
    s.setOnSurface("Main", true);
    const auto in1 = strip(s, "Input 1")->id, in2 = strip(s, "Input 2")->id;
    const auto loop1 = strip(s, "Loop 1")->id, loop2 = strip(s, "Loop 2")->id;

    // Hidden in the mixer: gone from the surface, the rest close up; Main stays after them.
    strip(s, "Input 2")->inMixer = false;
    strip(s, "Loop 2")->onSurface = false; // the person's own MCU choice: ignored while following
    s.move(*strip(s, "Loop 1"), -1);       // mixer order: Input 1, Loop 1, Input 2, Loop 2
    CHECK((s.surfaceOrder() == std::vector<NodeId>{ in1, loop1, loop2, output(s, "Main") }));
    CHECK(s.surfaceOrder().size() == s.mixerOrder().size() + 1);
    CHECK(!strip(s, "Loop 2")->onSurface); // kept untouched
    CHECK(strip(s, "Input 2")->onSurface);

    // Off: the per-strip MCU choices again.
    s.setMcuFollowsMixer(false);
    CHECK((s.surfaceOrder() == std::vector<NodeId>{ in1, loop1, in2, output(s, "Main") }));

    // Saved with the session; older saves without the setting follow the mixer.
    Session loaded;
    loaded.fromXml(*s.toXml());
    CHECK(!loaded.mcuFollowsMixer());
    CHECK(!strip(loaded, "Loop 2")->onSurface);
    CHECK(!strip(loaded, "Input 2")->inMixer);
    s.setMcuFollowsMixer(true);
    loaded.fromXml(*s.toXml());
    CHECK(loaded.mcuFollowsMixer());
    Session old;
    old.setMcuFollowsMixer(false);
    old.fromXml(juce::XmlElement("session"));
    CHECK(old.mcuFollowsMixer());
}

TEST_CASE("session: stereo pair names")
{
    CHECK(stereoPairName("Loop 1", "Loop 2") == "Loop 1-2");
    CHECK(stereoPairName("Input 10", "Input 11") == "Input 10-11");
    CHECK(stereoPairName("Left", "Right") == "Left/Right");
    CHECK(stereoPairName("EZM Virtual 1 L", "EZM Virtual 1 R") == "EZM Virtual 1");
}

TEST_CASE("session: EZM Virtual L/R channels start as one stereo strip")
{
    Session s;
    RoutingGraph g;
    s.build(g, { "Input 1", "EZM Virtual 1 L", "EZM Virtual 1 R" }, kOutputs);
    CHECK(g.nodesOfKind(NodeKind::Strip).size() == 2);
    auto* v = strip(s, "EZM Virtual 1 L");
    CHECK(v != nullptr && v->stereo && v->displayName == "EZM Virtual 1");

    // Unlinked by the person: stays two strips after a rebuild.
    v->stereo = false;
    s.capture(g, kInvalidNode);
    RoutingGraph g2;
    s.build(g2, { "Input 1", "EZM Virtual 1 L", "EZM Virtual 1 R" }, kOutputs);
    CHECK(g2.nodesOfKind(NodeKind::Strip).size() == 3);
}

TEST_CASE("session: a mono mic strip is processed in stereo, at the mono level")
{
    Session s;
    RoutingGraph g;
    s.build(g, kInputs, kOutputs);
    strip(s, "Input 1")->micGuard = true;
    RoutingGraph g2;
    s.build(g2, kInputs, kOutputs);
    const auto* mic = g2.node(strip(s, "Input 1")->id);
    const auto* other = g2.node(strip(s, "Input 2")->id);
    CHECK(mic != nullptr && mic->numChannels == 2 && mic->monoSource);
    CHECK(other != nullptr && other->numChannels == 1 && !other->monoSource);
}

TEST_CASE("session: custom channel names are shown and saved")
{
    Session s;
    RoutingGraph g;
    s.build(g, kInputs, kOutputs);
    strip(s, "Input 1")->customName = "Host mic";
    RoutingGraph g2;
    s.build(g2, kInputs, kOutputs);
    CHECK(g2.node(strip(s, "Input 1")->id)->name == "Host mic");
    CHECK(strip(s, "Input 1")->displayName == "Host mic");
    CHECK(strip(s, "Input 1")->deviceName == "Input 1");

    Session restored;
    restored.fromXml(*s.toXml());
    RoutingGraph g3;
    restored.build(g3, kInputs, kOutputs);
    CHECK(strip(restored, "Input 1")->displayName == "Host mic");
    CHECK(strip(restored, "Input 2")->displayName == "Input 2");
}

TEST_CASE("session: EZM Virtual Mic outputs pair after the device's, unrouted")
{
    Session s;
    RoutingGraph g;
    const juce::StringArray outputs{ "Output 1", "Output 2", "Output 3" }; // odd: the mics must not pair with Output 3
    const juce::StringArray mics{ "EZM Virtual Mic 1 L", "EZM Virtual Mic 1 R", "EZM Virtual Mic 2 L", "EZM Virtual Mic 2 R" };
    const auto main = s.build(g, kInputs, outputs, mics);
    CHECK(output(s, "Main") == main);
    CHECK(output(s, "Output 3") != kInvalidNode);
    const auto mic1 = output(s, "EZM Virtual Mic 1"), mic2 = output(s, "EZM Virtual Mic 2");
    CHECK(mic1 != kInvalidNode && mic2 != kInvalidNode);
    CHECK(g.node(mic1)->deviceChannels == std::vector<int>({ 3, 4 }));
    CHECK(g.node(mic2)->deviceChannels == std::vector<int>({ 5, 6 }));
    for (auto* st : s.present()) {
        CHECK(g.route(st->id, mic1) == nullptr); // nothing goes to a mic unasked
        CHECK(g.route(st->id, mic2) == nullptr);
    }

    // A route to a mic survives a rebuild.
    const auto first = s.present().front()->id;
    CHECK(static_cast<bool>(g.connect(first, mic1)));
    s.capture(g, main);
    RoutingGraph g2;
    s.build(g2, kInputs, outputs, mics);
    CHECK(g2.route(s.present().front()->id, output(s, "EZM Virtual Mic 1")) != nullptr);
}
