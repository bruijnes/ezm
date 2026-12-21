// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#include "../Test.h"

#include "FxFaders.h"

#include <ezm/FaderLaw.h>

using namespace ezm;

namespace {

// A plugin as EZM hosts one: "Wet" in dB (-80 = -inf .. +6, as EZM Reverb) and "Mix" (0..1).
class FakePlugin final : public juce::AudioPluginInstance
{
public:
    explicit FakePlugin(juce::String name) : name_(std::move(name))
    {
        auto wet = juce::AudioParameterFloatAttributes()
                       .withLabel("dB")
                       .withStringFromValueFunction([](float v, int) { return v <= -80.0f ? juce::String("-inf") : juce::String(v, 1); })
                       .withValueFromStringFunction([](const juce::String& t) { return t.containsIgnoreCase("inf") ? -80.0f : t.getFloatValue(); });
        addHostedParameter(std::make_unique<juce::AudioParameterFloat>(juce::ParameterID{ "wet", 1 }, "Wet",
                                                                       juce::NormalisableRange<float>(-80.0f, 6.0f, 0.1f), -12.0f, wet));
        addHostedParameter(std::make_unique<juce::AudioParameterFloat>(juce::ParameterID{ "mix", 1 }, "Mix",
                                                                       juce::NormalisableRange<float>(0.0f, 1.0f), 0.5f));
        // A "dB" parameter whose text cannot be parsed back (as a host sees a plugin without
        // string parsing: the value 0).
        auto broken = juce::AudioParameterFloatAttributes().withLabel("dB").withValueFromStringFunction([](const juce::String&) {
            return -24.0f;
        });
        addHostedParameter(std::make_unique<juce::AudioParameterFloat>(juce::ParameterID{ "gain", 1 }, "Gain",
                                                                       juce::NormalisableRange<float>(-24.0f, 24.0f), 0.0f, broken));
    }
    juce::AudioProcessorParameter& wet() { return *getParameters()[0]; }
    juce::AudioProcessorParameter& mix() { return *getParameters()[1]; }
    float wetDb() { return dynamic_cast<juce::AudioParameterFloat&>(wet()).get(); }

    void fillInPluginDescription(juce::PluginDescription& d) const override { d.name = name_; }
    const juce::String getName() const override { return name_; }
    void prepareToPlay(double, int) override {}
    void releaseResources() override {}
    void processBlock(juce::AudioBuffer<float>&, juce::MidiBuffer&) override {}
    double getTailLengthSeconds() const override { return 0.0; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    juce::AudioProcessorEditor* createEditor() override { return nullptr; }
    bool hasEditor() const override { return false; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram(int) override {}
    const juce::String getProgramName(int) override { return {}; }
    void changeProgramName(int, const juce::String&) override {}
    void getStateInformation(juce::MemoryBlock& dest) override
    {
        juce::MemoryOutputStream out(dest, false);
        out.writeFloat(wet().getValue());
        out.writeFloat(mix().getValue());
    }
    void setStateInformation(const void* data, int size) override
    {
        juce::MemoryInputStream in(data, static_cast<std::size_t>(size), false);
        wet().setValue(in.readFloat());
        mix().setValue(in.readFloat());
    }

private:
    juce::String name_;
};

const juce::StringArray kInputs{ "Mic 1", "Mic 2", "Loop 1" };
const juce::StringArray kOutputs{ "Out 1", "Out 2" };

struct Rig
{
    Session session;
    RoutingGraph graph;
    std::shared_ptr<PluginInsert> a, b; // EZM Reverb on Mic 1 and Mic 2
    FakePlugin *pa = nullptr, *pb = nullptr;

    Rig()
    {
        session.build(graph, kInputs, kOutputs);
        a = add("Mic 1", pa);
        b = add("Mic 2", pb);
    }

    std::shared_ptr<PluginInsert> add(const juce::String& key, FakePlugin*& raw, const juce::String& name = "EZM Reverb")
    {
        auto plugin = std::make_unique<FakePlugin>(name);
        raw = plugin.get();
        auto insert = std::make_shared<PluginInsert>(std::move(plugin));
        insert->setFilePath("C:\\VST3\\" + name + ".vst3");
        graph.state(session.find(key)->id)->inserts.push_back(insert);
        return insert;
    }

    NodeState& fader(const juce::String& key) { return *graph.state(session.find(key)->id); }
    void sync() { fxfader::sync(session, graph, 10.0f); }
};

juce::String wetKey(PluginInsert& insert)
{
    return fxfader::parameterKey(*fxfader::defaultParameter(insert.plugin()));
}

} // namespace

TEST_CASE("fx fader: dB parameters take the fader's dB, others its travel")
{
    FakePlugin p("EZM Reverb");
    using fxfader::toFaderDb;
    using fxfader::toParameter;
    CHECK(fxfader::isDecibels(p.wet()));
    CHECK(!fxfader::isDecibels(p.mix()));
    CHECK(fxfader::defaultParameter(p) == &p.wet());
    FakePlugin other("Other");
    CHECK(fxfader::defaultParameter(other) == nullptr);

    const float v = toParameter(p.wet(), -12.5f, false, 10.0f);
    CHECK(p.wet().getText(v, 32) == "-12.5");
    CHECK_NEAR(toFaderDb(p.wet(), v, 10.0f), -12.5, 0.05);
    CHECK(toParameter(p.wet(), -12.5f, true, 10.0f) == 0.0f);         // mute: wet off
    CHECK(toParameter(p.wet(), fader::kMinDb, false, 10.0f) == 0.0f); // -inf
    CHECK(toParameter(p.wet(), -95.0f, false, 10.0f) == 0.0f);        // below the wet range
    CHECK(toParameter(p.wet(), 10.0f, false, 10.0f) == 1.0f);         // above: the top (+6)
    CHECK(toFaderDb(p.wet(), 0.0f, 10.0f) <= fader::kMinDb);
    CHECK_NEAR(toFaderDb(p.wet(), 1.0f, 0.0f), 0.0, 1e-6);            // +6 on a 0 dB fader: its top

    // A dB parameter whose text does not round trip follows the travel instead of the bottom.
    auto& gain = *p.getParameters()[2];
    CHECK(!fxfader::isDecibels(gain));
    CHECK_NEAR(toParameter(gain, 0.0f, false, 10.0f), 0.75, 1e-5);

    CHECK_NEAR(toParameter(p.mix(), 0.0f, false, 10.0f), 0.75, 1e-5); // unity is 75 % travel
    CHECK(toParameter(p.mix(), 0.0f, true, 10.0f) == 0.0f);
    CHECK_NEAR(toFaderDb(p.mix(), 0.75f, 10.0f), 0.0, 1e-4);
    CHECK_NEAR(toFaderDb(p.mix(), 1.0f, 10.0f), 10.0, 1e-4);
}

TEST_CASE("fx fader: one fader moves the reverb on two channels")
{
    Rig rig;
    const auto key = rig.session.addFxFader("Reverb", rig.graph, -20.0f);
    CHECK(key == "fx:1");
    CHECK(rig.session.find(key)->displayName == "Reverb");
    CHECK(rig.graph.node(rig.session.find(key)->id)->kind == NodeKind::Control);
    fxfader::link(*rig.a, key, wetKey(*rig.a));
    fxfader::link(*rig.b, key, wetKey(*rig.b));
    CHECK(fxfader::linksOf(rig.session, rig.graph, key).size() == 2);

    rig.sync();
    CHECK_NEAR(rig.pa->wetDb(), -20.0, 0.01);
    CHECK_NEAR(rig.pb->wetDb(), -20.0, 0.01);
    rig.fader(key).gainDb.store(-6.0f); // the GUI fader or the MCU
    rig.sync();
    CHECK_NEAR(rig.pa->wetDb(), -6.0, 0.01);
    CHECK_NEAR(rig.pb->wetDb(), -6.0, 0.01);
    rig.fader(key).mute.store(true); // M: wet off
    rig.sync();
    CHECK(rig.pa->wet().getValue() == 0.0f);
    CHECK(rig.pb->wet().getValue() == 0.0f);
    rig.fader(key).mute.store(false);
    rig.sync();
    CHECK_NEAR(rig.pa->wetDb(), -6.0, 0.01);
    CHECK(fxfader::describe(rig.session, rig.graph, *rig.session.find(key)).contains("Mic 2: EZM Reverb, Wet"));
}

TEST_CASE("fx fader: the plugin's own knob moves the fader and the other insert, without echo")
{
    Rig rig;
    const auto key = rig.session.addFxFader("Reverb", rig.graph, -20.0f);
    fxfader::link(*rig.a, key, wetKey(*rig.a));
    fxfader::link(*rig.b, key, wetKey(*rig.b));
    rig.sync();

    rig.pa->wet().setValueNotifyingHost(rig.pa->wet().getValueForText("-9")); // the plugin's editor
    rig.sync();
    CHECK_NEAR(rig.fader(key).gainDb.load(), -9.0, 0.01);
    CHECK_NEAR(rig.pb->wetDb(), -9.0, 0.01);
    for (int i = 0; i < 3; ++i) rig.sync(); // settled: nothing moves back
    CHECK_NEAR(rig.fader(key).gainDb.load(), -9.0, 0.01);
    CHECK_NEAR(rig.pa->wetDb(), -9.0, 0.01);

    // Muted, then the knob moves: the fader opens at the knob's level.
    rig.fader(key).mute.store(true);
    rig.sync();
    rig.pb->wet().setValueNotifyingHost(rig.pb->wet().getValueForText("-15"));
    rig.sync();
    CHECK(!rig.fader(key).mute.load());
    CHECK_NEAR(rig.fader(key).gainDb.load(), -15.0, 0.01);
    CHECK_NEAR(rig.pa->wetDb(), -15.0, 0.01);
}

TEST_CASE("fx fader: own fader per channel, relink, generic parameter")
{
    Rig rig;
    const auto one = rig.session.addFxFader("Reverb", rig.graph, -10.0f);
    const auto two = rig.session.addFxFader("Reverb", rig.graph, -30.0f);
    CHECK(rig.session.find(two)->displayName == "Reverb 2");
    fxfader::link(*rig.a, one, wetKey(*rig.a));
    fxfader::link(*rig.b, two, wetKey(*rig.b));
    rig.sync();
    CHECK_NEAR(rig.pa->wetDb(), -10.0, 0.01);
    CHECK_NEAR(rig.pb->wetDb(), -30.0, 0.01);

    fxfader::link(*rig.b, one, wetKey(*rig.b)); // relink: b leaves fader 2
    CHECK(fxfader::linksOf(rig.session, rig.graph, two).empty());
    rig.sync();
    CHECK_NEAR(rig.pb->wetDb(), -10.0, 0.01);
    rig.fader(two).gainDb.store(-3.0f);
    rig.sync();
    CHECK_NEAR(rig.pb->wetDb(), -10.0, 0.01);

    // Any plugin: a 0..1 parameter follows the fader's travel.
    FakePlugin* raw = nullptr;
    const auto other = rig.add("Loop 1", raw, "Other");
    fxfader::link(*other, two, fxfader::parameterKey(raw->mix()));
    rig.sync();
    CHECK_NEAR(raw->mix().getValue(), fader::dbToPosition(-3.0f, 10.0f), 1e-4);
    raw->mix().setValueNotifyingHost(1.0f);
    rig.sync();
    CHECK_NEAR(rig.fader(two).gainDb.load(), 10.0, 1e-3);
}

TEST_CASE("fx fader: removing an insert or the fader unlinks")
{
    Rig rig;
    const auto key = rig.session.addFxFader("Reverb", rig.graph, -20.0f);
    fxfader::link(*rig.a, key, wetKey(*rig.a));
    fxfader::link(*rig.b, key, wetKey(*rig.b));
    rig.sync();

    auto& inserts = rig.graph.state(rig.session.find("Mic 1")->id)->inserts;
    inserts.clear(); // FX menu: Remove
    CHECK(fxfader::linksOf(rig.session, rig.graph, key).size() == 1);

    rig.fader(key).gainDb.store(-8.0f);
    rig.sync();
    const auto node = rig.session.find(key)->id;
    rig.session.removeFxFader(key, rig.graph);
    CHECK(rig.session.find(key) == nullptr);
    CHECK(rig.graph.node(node) == nullptr);
    CHECK(rig.b->faderLink().fader.isEmpty());
    CHECK_NEAR(rig.pb->wetDb(), -8.0, 0.01); // keeps its last value
    rig.sync();
    CHECK_NEAR(rig.pb->wetDb(), -8.0, 0.01);
}

TEST_CASE("fx fader: session round trip, mixer and MCU layout")
{
    Rig rig;
    const auto key = rig.session.addFxFader("Reverb", rig.graph, -20.0f);
    fxfader::link(*rig.a, key, wetKey(*rig.a));
    fxfader::link(*rig.b, key, wetKey(*rig.b));
    rig.fader(key).gainDb.store(-7.5f);
    rig.fader(key).mute.store(true);
    rig.sync();
    rig.session.find(key)->customName = "Mic reverb";
    rig.session.move(*rig.session.find(key), -1); // before Loop 1
    rig.session.capture(rig.graph, kInvalidNode);
    const auto xml = rig.session.toXml();

    Session restored;
    restored.fromXml(*xml);
    auto* fx = restored.find(key);
    CHECK(fx != nullptr && fx->fxFader);
    int refs = 0;
    for (auto& s : restored.strips())
        for (const auto& ref : s.pluginRefs) {
            CHECK(ref.fader == key);
            CHECK(ref.param == "wet");
            ++refs;
        }
    CHECK(refs == 2);

    RoutingGraph g;
    restored.build(g, kInputs, kOutputs);
    fx = restored.find(key);
    CHECK(fx->displayName == "Mic reverb");
    CHECK(g.node(fx->id)->kind == NodeKind::Control);
    CHECK(g.node(fx->id)->name == "Mic reverb");
    CHECK_NEAR(g.state(fx->id)->gainDb.load(), -7.5, 1e-6);
    CHECK(g.state(fx->id)->mute.load());
    CHECK(g.nodesOfKind(NodeKind::Strip).size() == 3); // no channel for it
    // Mixer and MCU: Mic 1, Mic 2, the FX fader, Loop 1.
    const std::vector<NodeId> order{ restored.find("Mic 1")->id, restored.find("Mic 2")->id, fx->id, restored.find("Loop 1")->id };
    CHECK(restored.mixerOrder() == order);
    CHECK(restored.surfaceOrder() == order);
    fx->inMixer = false; // "MCU follows mixer": hidden in the mixer, off the MCU
    CHECK(restored.surfaceOrder().size() == 3);
    restored.setMcuFollowsMixer(false);
    CHECK(restored.surfaceOrder().size() == 4);

    // A rebuild (another device) keeps it; a channel named like its key is a channel.
    RoutingGraph g2;
    restored.build(g2, juce::StringArray{ "fx:1", "Mic 1" }, kOutputs);
    CHECK(g2.nodesOfKind(NodeKind::Control).size() == 1);
    CHECK(g2.nodesOfKind(NodeKind::Strip).size() == 2);
}

// End to end with the real plugin, as EZM hosts it: two EZM Reverb VST3s (one per microphone)
// on one FX fader. Runs when EZM_TEST_REVERB_VST3 names the built EZM Reverb.vst3 bundle.
TEST_CASE("fx fader: one fader, two hosted EZM Reverb VST3s")
{
    const auto path = juce::SystemStats::getEnvironmentVariable("EZM_TEST_REVERB_VST3", {});
    if (path.isEmpty()) {
        std::cout << "    skipped: set EZM_TEST_REVERB_VST3 to the EZM Reverb.vst3 bundle\n";
        return;
    }
    juce::ScopedJuceInitialiser_GUI gui;
    constexpr double fs = 48000.0;
    constexpr int block = 128;
    PluginHost host;
    Session session;
    RoutingGraph graph;
    session.build(graph, kInputs, kOutputs);
    std::vector<std::shared_ptr<PluginInsert>> inserts;
    for (const auto* mic : { "Mic 1", "Mic 2" }) {
        juce::String error;
        auto insert = host.load(juce::File(path), fs, block, error);
        CHECK(insert != nullptr);
        if (insert == nullptr) {
            std::cout << "    " << error << "\n";
            return;
        }
        insert->ensurePrepared(fs, block, 2);
        graph.state(session.find(mic)->id)->inserts.push_back(insert);
        inserts.push_back(insert);
    }
    const auto key = session.addFxFader("Reverb", graph, -20.0f);
    for (auto& insert : inserts) {
        auto* wet = fxfader::defaultParameter(insert->plugin());
        CHECK(wet != nullptr);
        if (wet == nullptr) return;
        fxfader::link(*insert, key, fxfader::parameterKey(*wet));
    }

    // The reverb each insert adds to steady noise (dry on: output - input), in dB.
    std::uint32_t seed = 5;
    auto wetLevel = [&](PluginInsert& insert) {
        std::vector<float> l(block), r(block);
        double in = 0.0, diff = 0.0;
        for (int b = 0; b < static_cast<int>(fs / block); ++b) {
            for (int i = 0; i < block; ++i)
                l[static_cast<std::size_t>(i)] = r[static_cast<std::size_t>(i)] =
                    static_cast<float>((seed = seed * 1664525u + 1013904223u) >> 8) / 16777216.0f - 0.5f;
            const auto dry = l;
            float* ch[] = { l.data(), r.data() };
            insert.process(ch, 2, block);
            if (b < static_cast<int>(fs / block) / 2) continue; // let the tail build up
            for (int i = 0; i < block; ++i) {
                const auto k = static_cast<std::size_t>(i);
                in += static_cast<double>(dry[k]) * dry[k];
                diff += static_cast<double>(l[k] - dry[k]) * (l[k] - dry[k]);
            }
        }
        return diff <= 0.0 ? -200.0 : 10.0 * std::log10(diff / in);
    };
    auto wetParam = [&](PluginInsert& insert) { return fxfader::findParameter(insert.plugin(), insert.faderLink().param); };

    fxfader::sync(session, graph, 10.0f);
    for (auto& insert : inserts) CHECK(wetParam(*insert)->getCurrentValueAsText() == "-20.0");
    const double quiet[] = { wetLevel(*inserts[0]), wetLevel(*inserts[1]) };
    graph.state(session.find(key)->id)->gainDb.store(-6.0f); // the fader moves (GUI or MCU)
    fxfader::sync(session, graph, 10.0f);
    for (auto& insert : inserts) CHECK(wetParam(*insert)->getCurrentValueAsText() == "-6.0");
    const double loud[] = { wetLevel(*inserts[0]), wetLevel(*inserts[1]) };
    for (int i = 0; i < 2; ++i) {
        std::cout << "    insert " << i + 1 << ": reverb " << quiet[i] << " dB at fader -20, " << loud[i] << " dB at -6\n";
        CHECK(std::abs((loud[i] - quiet[i]) - 14.0) < 1.5);
    }
    graph.state(session.find(key)->id)->mute.store(true); // M: wet off, both
    fxfader::sync(session, graph, 10.0f);
    for (auto& insert : inserts) {
        CHECK(wetParam(*insert)->getCurrentValueAsText() == "-inf");
        CHECK(wetLevel(*insert) < -100.0);
    }
    // The plugin's own knob (as its editor sets it): the fader and the other insert follow.
    graph.state(session.find(key)->id)->mute.store(false);
    fxfader::sync(session, graph, 10.0f);
    auto* knob = wetParam(*inserts[1]);
    knob->setValueNotifyingHost(knob->getValueForText("-9"));
    fxfader::sync(session, graph, 10.0f);
    CHECK_NEAR(graph.state(session.find(key)->id)->gainDb.load(), -9.0, 0.05);
    CHECK(wetParam(*inserts[0])->getCurrentValueAsText() == "-9.0");
}
