// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
// Tests for the shared plugin editor: reset to defaults, without showing a window.
#include "Test.h"

#include "EzmPluginUi.h"

namespace {

juce::AudioProcessorValueTreeState::ParameterLayout layout()
{
    std::vector<std::unique_ptr<juce::RangedAudioParameter>> p;
    p.push_back(std::make_unique<juce::AudioParameterChoice>(juce::ParameterID{ "mode", 1 }, "Mode",
                                                             juce::StringArray{ "Live", "Studio" }, 0));
    p.push_back(std::make_unique<juce::AudioParameterFloat>(juce::ParameterID{ "mix", 1 }, "Mix",
                                                            juce::NormalisableRange<float>(0.0f, 1.0f), 0.7f,
                                                            ezm::ui::percent()));
    p.push_back(std::make_unique<juce::AudioParameterFloat>(juce::ParameterID{ "gain", 1 }, "Gain",
                                                            juce::NormalisableRange<float>(-24.0f, 12.0f, 0.1f), 0.0f,
                                                            ezm::ui::unit("dB")));
    p.push_back(std::make_unique<juce::AudioParameterFloat>(juce::ParameterID{ "cut", 1 }, "Low cut",
                                                            juce::NormalisableRange<float>(20.0f, 300.0f, 1.0f, 0.5f), 80.0f,
                                                            ezm::ui::unit("Hz", 0)));
    p.push_back(std::make_unique<juce::AudioParameterBool>(juce::ParameterID{ "bypass", 1 }, "Bypass", false));
    return { p.begin(), p.end() };
}

class TestProcessor final : public juce::AudioProcessor
{
public:
    TestProcessor()
        : AudioProcessor(BusesProperties()
                             .withInput("In", juce::AudioChannelSet::mono(), true)
                             .withOutput("Out", juce::AudioChannelSet::mono(), true))
    {
    }

    const juce::String getName() const override { return "Test"; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    double getTailLengthSeconds() const override { return 0.0; }
    int getNumPrograms() override { return programs; }
    int getCurrentProgram() override { return current; }
    void setCurrentProgram(int index) override
    {
        current = index;
        if (index == 1) set("mix", 0.1f);
    }
    const juce::String getProgramName(int index) override { return index == 0 ? "Default" : "Low mix"; }
    void changeProgramName(int, const juce::String&) override {}
    void prepareToPlay(double, int) override {}
    void releaseResources() override {}
    void processBlock(juce::AudioBuffer<float>&, juce::MidiBuffer&) override {}
    bool hasEditor() const override { return true; }
    juce::AudioProcessorEditor* createEditor() override { return new ezm::ui::ParameterEditor(*this); }
    void getStateInformation(juce::MemoryBlock&) override {}
    void setStateInformation(const void*, int) override {}
    juce::AudioProcessorParameter* getBypassParameter() const override { return state.getParameter("bypass"); }

    juce::AudioProcessorValueTreeState state{ *this, nullptr, "STATE", layout() };
    int programs = 1, current = 0;

    float value(const char* id) const { return state.getRawParameterValue(id)->load(); }
    void set(const char* id, float plain)
    {
        auto* p = state.getParameter(id);
        p->setValueNotifyingHost(p->convertTo0to1(plain));
    }
};

// Records what a host would see.
struct HostLog final : juce::AudioProcessorListener
{
    std::vector<juce::String> events;

    void audioProcessorParameterChanged(juce::AudioProcessor* p, int index, float) override
    {
        events.push_back("set " + id(p, index));
    }
    void audioProcessorChanged(juce::AudioProcessor*, const ChangeDetails&) override {}
    void audioProcessorParameterChangeGestureBegin(juce::AudioProcessor* p, int index) override
    {
        events.push_back("begin " + id(p, index));
    }
    void audioProcessorParameterChangeGestureEnd(juce::AudioProcessor* p, int index) override
    {
        events.push_back("end " + id(p, index));
    }
    static juce::String id(juce::AudioProcessor* p, int index)
    {
        return dynamic_cast<juce::RangedAudioParameter*>(p->getParameters()[index])->getParameterID();
    }
};

void mess(TestProcessor& proc)
{
    proc.set("mode", 1.0f);
    proc.set("mix", 0.2f);
    proc.set("gain", -6.0f);
    proc.set("bypass", 1.0f);
}

} // namespace

TEST_CASE("plugin ui: resetToDefaults restores every parameter, one gesture each")
{
    juce::ScopedJuceInitialiser_GUI gui;
    TestProcessor proc;
    mess(proc);
    HostLog log;
    proc.addListener(&log);
    const int changed = ezm::ui::resetToDefaults(proc);
    proc.removeListener(&log);

    CHECK(changed == 3);
    CHECK_NEAR(proc.value("mode"), 0.0, 1e-6);
    CHECK_NEAR(proc.value("mix"), 0.7, 1e-6);
    CHECK_NEAR(proc.value("gain"), 0.0, 1e-4);
    CHECK_NEAR(proc.value("cut"), 80.0, 1e-3);
    CHECK_NEAR(proc.value("bypass"), 1.0, 1e-6); // bypass is not a sound setting: untouched
    const std::vector<juce::String> expected{ "begin mode", "set mode", "end mode", "begin mix", "set mix",
                                              "end mix",    "begin gain", "set gain", "end gain" };
    CHECK(log.events == expected);
    CHECK(ezm::ui::resetToDefaults(proc) == 0); // nothing left to do: no empty gestures
}

TEST_CASE("plugin ui: reset button needs two clicks and updates the controls")
{
    juce::ScopedJuceInitialiser_GUI gui;
    TestProcessor proc;
    mess(proc);
    std::unique_ptr<juce::AudioProcessorEditor> editor(proc.createEditor());
    auto* ed = dynamic_cast<ezm::ui::ParameterEditor*>(editor.get());
    CHECK(ed != nullptr);
    if (ed == nullptr) return;

    std::vector<juce::Slider*> sliders;
    std::vector<juce::ComboBox*> combos;
    for (auto* c : ed->getChildren()) {
        if (auto* s = dynamic_cast<juce::Slider*>(c); s != nullptr && s->isVisible()) sliders.push_back(s);
        if (auto* b = dynamic_cast<juce::ComboBox*>(c); b != nullptr && b->isVisible()) combos.push_back(b);
    }
    CHECK(sliders.size() == 4); // mix, gain, cut, bypass
    CHECK(combos.size() == 1);  // mode
    CHECK(ed->resetButton().isVisible());
    CHECK(ed->resetButton().getButtonText() == "Reset to defaults");
    CHECK(ed->resetButton().getTooltip().startsWith("Sets all controls back to their default values"));

    ed->resetButton().onClick();
    CHECK(ed->resetArmed());
    CHECK(ed->resetButton().getButtonText() == "Click again to reset");
    CHECK_NEAR(proc.value("mix"), 0.2, 1e-6); // the first click changes nothing

    ed->resetButton().onClick();
    CHECK(!ed->resetArmed());
    CHECK(ed->resetButton().getButtonText() == "Reset to defaults");
    CHECK_NEAR(proc.value("mix"), 0.7, 1e-6);
    CHECK_NEAR(proc.value("mode"), 0.0, 1e-6);
    CHECK_NEAR(proc.value("cut"), 80.0, 1e-3);

    // The attachments follow on the message thread: the controls show the defaults.
    CHECK_NEAR(sliders[0]->getValue(), 0.7, 1e-6);
    CHECK_NEAR(sliders[1]->getValue(), 0.0, 1e-4);
    CHECK_NEAR(sliders[2]->getValue(), 80.0, 1e-3);
    CHECK_NEAR(sliders[3]->getValue(), 1.0, 1e-6);
    CHECK(combos[0]->getSelectedItemIndex() == 0);
}

TEST_CASE("plugin ui: preset menu loads a program; reset goes back to the defaults")
{
    juce::ScopedJuceInitialiser_GUI gui;
    TestProcessor proc;
    proc.programs = 2;
    std::unique_ptr<juce::AudioProcessorEditor> editor(proc.createEditor());
    auto* ed = dynamic_cast<ezm::ui::ParameterEditor*>(editor.get());
    CHECK(ed != nullptr);
    if (ed == nullptr) return;
    CHECK(ed->presetMenu().isVisible());
    CHECK(ed->presetMenu().getNumItems() == 2);
    CHECK(ed->presetMenu().getText() == "Default");

    ed->presetMenu().setSelectedId(2, juce::sendNotificationSync); // as a user choosing "Low mix"
    CHECK(proc.current == 1);
    CHECK_NEAR(proc.value("mix"), 0.1, 1e-6);

    ed->resetButton().onClick();
    ed->resetButton().onClick();
    CHECK_NEAR(proc.value("mix"), 0.7, 1e-6);
    CHECK(proc.current == 0);
    CHECK(ed->presetMenu().getText() == "Default");
}

TEST_CASE("plugin ui: no preset menu for a single program")
{
    juce::ScopedJuceInitialiser_GUI gui;
    TestProcessor proc;
    std::unique_ptr<juce::AudioProcessorEditor> editor(proc.createEditor());
    auto* ed = dynamic_cast<ezm::ui::ParameterEditor*>(editor.get());
    CHECK(ed != nullptr);
    if (ed != nullptr) CHECK(!ed->presetMenu().isVisible());
}
