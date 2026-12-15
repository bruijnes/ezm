// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
// EZM Voice Strip: VST3 wrapper around ezm::fx::VoiceStrip.
#include "VoiceStripDsp.h"
#include "EzmPluginUi.h"

#include <juce_audio_processors/juce_audio_processors.h>

namespace {

// A frequency range in whole Hz on a log-like scale (the geometric middle at the centre).
juce::NormalisableRange<float> hzRange(float from, float to)
{
    juce::NormalisableRange<float> r(from, to, 1.0f);
    r.setSkewForCentre(std::sqrt(from * to));
    return r;
}

juce::AudioProcessorValueTreeState::ParameterLayout parameterLayout()
{
    using F = juce::AudioParameterFloat;
    using juce::NormalisableRange;
    using ezm::ui::percent;
    const auto db = ezm::ui::unit("dB");
    const auto hz = ezm::ui::unit("Hz", 0);
    std::vector<std::unique_ptr<juce::RangedAudioParameter>> p;
    p.push_back(std::make_unique<juce::AudioParameterChoice>(juce::ParameterID{ "mode", 1 }, "Clean mode",
                                                             juce::StringArray{ "Live (5 ms)", "Studio (30 ms)" }, 0));
    p.push_back(std::make_unique<F>(juce::ParameterID{ "clean", 1 }, "Clean", NormalisableRange<float>(0.0f, 1.0f), 0.7f,
                                    percent()));
    p.push_back(std::make_unique<F>(juce::ParameterID{ "gate", 1 }, "Gate", NormalisableRange<float>(0.0f, 1.0f), 0.75f,
                                    percent()));
    // Voice-band level (dBFS peak) above which the expander opens; it closes 5 dB lower.
    // -32: speech near -20 dBFS opens it, headphone bleed and typing near -40 do not.
    p.push_back(std::make_unique<F>(juce::ParameterID{ "gatethreshold", 1 }, "Gate threshold",
                                    NormalisableRange<float>(-60.0f, -10.0f, 0.5f), -32.0f, db));
    p.push_back(std::make_unique<F>(juce::ParameterID{ "lowcut", 1 }, "Low cut", NormalisableRange<float>(20.0f, 300.0f, 1.0f, 0.5f), 80.0f,
                                    ezm::ui::unit("Hz", 0)));
    p.push_back(std::make_unique<F>(juce::ParameterID{ "deess", 1 }, "De-ess", NormalisableRange<float>(0.0f, 1.0f), 0.5f,
                                    percent()));
    p.push_back(std::make_unique<F>(juce::ParameterID{ "comp", 1 }, "Compress", NormalisableRange<float>(0.0f, 1.0f), 0.6f,
                                    percent()));
    p.push_back(std::make_unique<F>(juce::ParameterID{ "warmth", 1 }, "Warmth", NormalisableRange<float>(0.0f, 1.0f), 0.4f,
                                    percent()));
    p.push_back(std::make_unique<F>(juce::ParameterID{ "body", 1 }, "Body", NormalisableRange<float>(-6.0f, 9.0f, 0.1f), 4.5f, db));
    p.push_back(std::make_unique<F>(juce::ParameterID{ "bodyfreq", 1 }, "Body freq", hzRange(60.0f, 300.0f), 110.0f, hz));
    p.push_back(std::make_unique<F>(juce::ParameterID{ "lowmid", 1 }, "Low-mid", NormalisableRange<float>(-9.0f, 6.0f, 0.1f), -3.0f, db));
    p.push_back(std::make_unique<F>(juce::ParameterID{ "lowmidfreq", 1 }, "Low-mid freq", hzRange(200.0f, 800.0f), 380.0f, hz));
    // Narrow cuts for a bare room's resonances (Q 8); 0 dB: off.
    p.push_back(std::make_unique<F>(juce::ParameterID{ "res1", 1 }, "Room notch 1", NormalisableRange<float>(-12.0f, 0.0f, 0.1f), 0.0f, db));
    p.push_back(std::make_unique<F>(juce::ParameterID{ "res1freq", 1 }, "Notch 1 freq", hzRange(150.0f, 1000.0f), 400.0f, hz));
    p.push_back(std::make_unique<F>(juce::ParameterID{ "res2", 1 }, "Room notch 2", NormalisableRange<float>(-12.0f, 0.0f, 0.1f), 0.0f, db));
    p.push_back(std::make_unique<F>(juce::ParameterID{ "res2freq", 1 }, "Notch 2 freq", hzRange(150.0f, 1000.0f), 600.0f, hz));
    p.push_back(std::make_unique<F>(juce::ParameterID{ "presence", 1 }, "Presence", NormalisableRange<float>(-6.0f, 9.0f, 0.1f), 2.5f, db));
    p.push_back(std::make_unique<F>(juce::ParameterID{ "air", 1 }, "Air", NormalisableRange<float>(-6.0f, 9.0f, 0.1f), 1.5f, db));
    p.push_back(std::make_unique<F>(juce::ParameterID{ "output", 1 }, "Output", NormalisableRange<float>(-24.0f, 12.0f, 0.1f), 0.0f, db));
    return { p.begin(), p.end() };
}

// Presets: plain parameter values; a parameter a preset leaves out goes to its default.
// "Man" and "Woman" are tuned for one bare, untreated room (resonances near 390 and 440 Hz,
// a 500 .. 630 Hz bump, some reverb) and a microphone gain where normal speech peaks near
// -30 dBFS and typing or headphone bleed stays under about -41 dBFS.
struct Preset
{
    const char* name;
    std::vector<std::pair<const char*, float>> values;
};

const std::vector<Preset>& presets()
{
    static const std::vector<Preset> list{
        { "Default", {} },
        // A thick, deep broadcast voice: weight at 100 Hz, full warmth and denser compression,
        // the room's resonances and the low-mid bump cut out; output -1.5 dB for the limiter.
        { "Man", { { "clean", 0.4f }, { "gate", 0.45f }, { "gatethreshold", -46.0f }, { "lowcut", 80.0f }, { "deess", 0.5f },
                   { "comp", 0.75f }, { "warmth", 1.0f }, { "body", 8.0f }, { "bodyfreq", 100.0f }, { "lowmid", -3.0f },
                   { "lowmidfreq", 650.0f }, { "res1", -6.0f }, { "res1freq", 390.0f }, { "res2", -5.0f }, { "res2freq", 439.0f },
                   { "presence", 4.0f }, { "air", 1.5f }, { "output", -1.5f } } },
        // Full and warm but very clear: body near the fundamental of a higher voice
        // (210 Hz), a higher low cut, more presence and air, the room cuts shallower
        // (they lie near her second harmonic).
        { "Woman", { { "clean", 0.4f }, { "gate", 0.45f }, { "gatethreshold", -46.0f }, { "lowcut", 110.0f }, { "deess", 0.5f },
                     { "comp", 0.6f }, { "warmth", 0.5f }, { "body", 4.0f }, { "bodyfreq", 200.0f }, { "lowmid", -3.0f },
                     { "lowmidfreq", 640.0f }, { "res1", -4.0f }, { "res1freq", 390.0f }, { "res2", -4.0f }, { "res2freq", 439.0f },
                     { "presence", 3.0f }, { "air", 3.0f }, { "output", 1.5f } } },
    };
    return list;
}

} // namespace

class VoiceStripProcessor final : public juce::AudioProcessor
{
public:
    VoiceStripProcessor()
        : AudioProcessor(BusesProperties()
                             .withInput("Input", juce::AudioChannelSet::mono(), true)
                             .withOutput("Output", juce::AudioChannelSet::mono(), true))
    {
    }

    const juce::String getName() const override { return "EZM Voice Strip"; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    double getTailLengthSeconds() const override { return 0.0; }
    int getNumPrograms() override { return static_cast<int>(presets().size()); }
    int getCurrentProgram() override { return program_; }
    // Loads a preset into the parameters (each change a host gesture, like a user edit).
    // Choosing the preset that is already current changes nothing: a host that sets the
    // program while it restores a session does not overwrite the restored values.
    void setCurrentProgram(int index) override
    {
        index = juce::jlimit(0, getNumPrograms() - 1, index);
        if (index == program_) return;
        program_ = index;
        state_.state.setProperty("program", index, nullptr);
        const auto& preset = presets()[static_cast<std::size_t>(index)];
        for (auto* p : getParameters()) {
            auto* ranged = dynamic_cast<juce::RangedAudioParameter*>(p);
            // The clean mode changes the latency: a preset is about the sound, it keeps the mode.
            if (ranged == nullptr || ranged->getParameterID() == "mode") continue;
            float value = ranged->getDefaultValue();
            for (const auto& [id, plain] : preset.values)
                if (ranged->getParameterID() == id) value = ranged->convertTo0to1(plain);
            if (ranged->getValue() == value) continue;
            ranged->beginChangeGesture();
            ranged->setValueNotifyingHost(value);
            ranged->endChangeGesture();
        }
        updateHostDisplay(ChangeDetails().withProgramChanged(true));
    }
    const juce::String getProgramName(int index) override
    {
        return index >= 0 && index < getNumPrograms() ? presets()[static_cast<std::size_t>(index)].name : "";
    }
    void changeProgramName(int, const juce::String&) override {}

    bool isBusesLayoutSupported(const BusesLayout& layout) const override
    {
        const auto in = layout.getMainInputChannelSet();
        const bool ok = in == juce::AudioChannelSet::mono() || in == juce::AudioChannelSet::stereo();
        return ok && in == layout.getMainOutputChannelSet();
    }

    void prepareToPlay(double sampleRate, int) override
    {
        dsp_.setParams(read());
        dsp_.prepare(sampleRate, getTotalNumInputChannels());
        setLatencySamples(dsp_.latencySamples());
    }

    void releaseResources() override {}

    void processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override
    {
        juce::ScopedNoDenormals noDenormals;
        dsp_.setParams(read());
        if (const int latency = dsp_.latencySamples(); latency != getLatencySamples()) setLatencySamples(latency);
        dsp_.process(buffer.getArrayOfWritePointers(), buffer.getNumSamples());
    }

    bool hasEditor() const override { return true; }
    juce::AudioProcessorEditor* createEditor() override { return new ezm::ui::ParameterEditor(*this); }

    void getStateInformation(juce::MemoryBlock& dest) override
    {
        if (auto xml = state_.copyState().createXml()) copyXmlToBinary(*xml, dest);
    }

    void setStateInformation(const void* data, int size) override
    {
        if (auto xml = getXmlFromBinary(data, size))
            if (xml->hasTagName(state_.state.getType())) {
                state_.replaceState(juce::ValueTree::fromXml(*xml));
                // Only which preset was chosen last; the saved values stay as they are.
                program_ = juce::jlimit(0, getNumPrograms() - 1, static_cast<int>(state_.state.getProperty("program", 0)));
                updateHostDisplay(ChangeDetails().withProgramChanged(true));
            }
    }

private:
    ezm::fx::VoiceStripParams read() const
    {
        auto v = [this](const char* id) { return state_.getRawParameterValue(id)->load(); };
        ezm::fx::VoiceStripParams p;
        p.studio = v("mode") > 0.5f;
        p.clean = v("clean");
        p.gate = v("gate");
        p.gateThresholdDb = v("gatethreshold");
        p.lowCutHz = v("lowcut");
        p.deEss = v("deess");
        p.comp = v("comp");
        p.warmth = v("warmth");
        p.bodyDb = v("body");
        p.bodyHz = v("bodyfreq");
        p.lowMidDb = v("lowmid");
        p.lowMidHz = v("lowmidfreq");
        p.res1Db = v("res1");
        p.res1Hz = v("res1freq");
        p.res2Db = v("res2");
        p.res2Hz = v("res2freq");
        p.presenceDb = v("presence");
        p.airDb = v("air");
        p.outputDb = v("output");
        return p;
    }

    juce::AudioProcessorValueTreeState state_{ *this, nullptr, "VoiceStrip", parameterLayout() };
    int program_ = 0;
    ezm::fx::VoiceStrip dsp_;
};

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new VoiceStripProcessor();
}
