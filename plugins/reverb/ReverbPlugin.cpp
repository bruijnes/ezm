// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
// EZM Reverb: VST3 wrapper around ezm::fx::Reverb.
#include "ReverbDsp.h"
#include "EzmPluginUi.h"

#include <juce_audio_processors/juce_audio_processors.h>

namespace {

using ezm::fx::Reverb;

// A range in whole units on a log-like scale (the geometric middle at the centre).
juce::NormalisableRange<float> logRange(float from, float to, float interval)
{
    juce::NormalisableRange<float> r(from, to, interval);
    r.setSkewForCentre(std::sqrt(from * to));
    return r;
}

// The wet level in dB; the bottom of the range is "-inf" (off). EZM's FX faders set it by
// text ("-12.5"), so the text is the plain number.
juce::AudioParameterFloatAttributes wetText()
{
    return juce::AudioParameterFloatAttributes()
        .withLabel("dB")
        .withStringFromValueFunction([](float v, int) { return v <= Reverb::kWetOffDb ? juce::String("-inf") : juce::String(v, 1); })
        .withValueFromStringFunction([](const juce::String& t) {
            return t.containsIgnoreCase("inf") ? Reverb::kWetOffDb : ezm::ui::parseNumber(t);
        });
}

juce::AudioProcessorValueTreeState::ParameterLayout parameterLayout()
{
    using F = juce::AudioParameterFloat;
    using juce::NormalisableRange;
    using ezm::ui::percent;
    using ezm::ui::unit;
    const ezm::fx::ReverbParams d;
    std::vector<std::unique_ptr<juce::RangedAudioParameter>> p;
    NormalisableRange<float> wet(Reverb::kWetOffDb, 6.0f, 0.1f);
    wet.setSkewForCentre(-18.0f);
    p.push_back(std::make_unique<F>(juce::ParameterID{ "wet", 1 }, "Wet", wet, d.wetDb, wetText()));
    // On: an insert (voice + reverb). Off: only the reverb, for a send or a bus.
    p.push_back(std::make_unique<juce::AudioParameterChoice>(juce::ParameterID{ "dry", 1 }, "Dry",
                                                             juce::StringArray{ "On", "Off" }, d.dry ? 0 : 1));
    p.push_back(std::make_unique<F>(juce::ParameterID{ "predelay", 1 }, "Pre-delay", NormalisableRange<float>(0.0f, 100.0f, 1.0f),
                                    d.preDelayMs, unit("ms", 0)));
    p.push_back(std::make_unique<F>(juce::ParameterID{ "size", 1 }, "Size", NormalisableRange<float>(0.0f, 1.0f), d.size, percent()));
    p.push_back(std::make_unique<F>(juce::ParameterID{ "decay", 1 }, "Decay", logRange(0.3f, 8.0f, 0.01f), d.decayS, unit("s", 2)));
    p.push_back(std::make_unique<F>(juce::ParameterID{ "hfdecay", 1 }, "HF decay", NormalisableRange<float>(0.1f, 1.0f), d.hfDecay,
                                    percent()));
    p.push_back(std::make_unique<F>(juce::ParameterID{ "damping", 1 }, "Damping freq", logRange(1000.0f, 16000.0f, 10.0f),
                                    d.dampHz, unit("Hz", 0)));
    p.push_back(std::make_unique<F>(juce::ParameterID{ "early", 1 }, "Early", NormalisableRange<float>(0.0f, 1.0f), d.early, percent()));
    p.push_back(std::make_unique<F>(juce::ParameterID{ "lowcut", 1 }, "Low cut", logRange(20.0f, 1000.0f, 1.0f), d.lowCutHz,
                                    unit("Hz", 0)));
    p.push_back(std::make_unique<F>(juce::ParameterID{ "highcut", 1 }, "High cut", logRange(1000.0f, 20000.0f, 10.0f), d.highCutHz,
                                    unit("Hz", 0)));
    p.push_back(std::make_unique<F>(juce::ParameterID{ "width", 1 }, "Width", NormalisableRange<float>(0.0f, 1.0f), d.width, percent()));
    p.push_back(std::make_unique<F>(juce::ParameterID{ "modulation", 1 }, "Modulation", NormalisableRange<float>(0.0f, 1.0f),
                                    d.modulation, percent()));
    return { p.begin(), p.end() };
}

// Presets: the sound only. Wet and Dry stay as they are (an FX fader or the mix sets them);
// a parameter a preset leaves out goes to its default ("Vocal plate").
struct Preset
{
    const char* name;
    std::vector<std::pair<const char*, float>> values;
};

const std::vector<Preset>& presets()
{
    static const std::vector<Preset> list{
        // Bright, dense and short enough to keep words clear; the low cut keeps it out of
        // the voice's body.
        { "Vocal plate", {} },
        // A small, lively room: strong early reflections, short decay.
        { "Room", { { "predelay", 4.0f }, { "size", 0.22f }, { "decay", 0.7f }, { "hfdecay", 0.45f }, { "damping", 5000.0f },
                    { "early", 0.6f }, { "lowcut", 120.0f }, { "highcut", 8000.0f }, { "width", 0.8f }, { "modulation", 0.3f } } },
        // A classic plate: no early reflections, bright and smooth.
        { "Plate", { { "predelay", 10.0f }, { "size", 0.6f }, { "decay", 2.2f }, { "hfdecay", 0.7f }, { "damping", 8000.0f },
                     { "early", 0.0f }, { "lowcut", 150.0f }, { "highcut", 12000.0f }, { "width", 1.0f }, { "modulation", 0.6f } } },
        // A concert hall: later onset, darker tail.
        { "Hall", { { "predelay", 30.0f }, { "size", 0.8f }, { "decay", 2.8f }, { "hfdecay", 0.45f }, { "damping", 4500.0f },
                    { "early", 0.35f }, { "lowcut", 120.0f }, { "highcut", 8000.0f }, { "width", 1.0f }, { "modulation", 0.5f } } },
        // A stadium, for an announcer (with EZM Arena Voice): long pre-delay, very long and
        // dark tail, the lows kept out so the voice stays on top.
        { "Arena", { { "predelay", 60.0f }, { "size", 1.0f }, { "decay", 5.5f }, { "hfdecay", 0.35f }, { "damping", 3500.0f },
                     { "early", 0.4f }, { "lowcut", 200.0f }, { "highcut", 6000.0f }, { "width", 1.0f }, { "modulation", 0.6f } } },
    };
    return list;
}

} // namespace

class ReverbProcessor final : public juce::AudioProcessor
{
public:
    ReverbProcessor()
        : AudioProcessor(BusesProperties()
                             .withInput("Input", juce::AudioChannelSet::stereo(), true)
                             .withOutput("Output", juce::AudioChannelSet::stereo(), true))
    {
    }

    const juce::String getName() const override { return "EZM Reverb"; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    double getTailLengthSeconds() const override { return 10.0; }
    int getNumPrograms() override { return static_cast<int>(presets().size()); }
    int getCurrentProgram() override { return program_; }
    // As EZM Voice Strip: loads a preset as host gestures; the current one changes nothing.
    void setCurrentProgram(int index) override
    {
        index = juce::jlimit(0, getNumPrograms() - 1, index);
        if (index == program_) return;
        program_ = index;
        state_.state.setProperty("program", index, nullptr);
        const auto& preset = presets()[static_cast<std::size_t>(index)];
        for (auto* p : getParameters()) {
            auto* ranged = dynamic_cast<juce::RangedAudioParameter*>(p);
            if (ranged == nullptr || ranged->getParameterID() == "wet" || ranged->getParameterID() == "dry") continue;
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
        dsp_.prepare(sampleRate);
    }

    void releaseResources() override {}

    void processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override
    {
        juce::ScopedNoDenormals noDenormals;
        dsp_.setParams(read());
        dsp_.process(buffer.getArrayOfWritePointers(), buffer.getNumChannels(), buffer.getNumSamples());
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
                program_ = juce::jlimit(0, getNumPrograms() - 1, static_cast<int>(state_.state.getProperty("program", 0)));
                updateHostDisplay(ChangeDetails().withProgramChanged(true));
            }
    }

private:
    ezm::fx::ReverbParams read() const
    {
        auto v = [this](const char* id) { return state_.getRawParameterValue(id)->load(); };
        ezm::fx::ReverbParams p;
        p.wetDb = v("wet");
        p.dry = v("dry") < 0.5f;
        p.preDelayMs = v("predelay");
        p.size = v("size");
        p.decayS = v("decay");
        p.hfDecay = v("hfdecay");
        p.dampHz = v("damping");
        p.early = v("early");
        p.lowCutHz = v("lowcut");
        p.highCutHz = v("highcut");
        p.width = v("width");
        p.modulation = v("modulation");
        return p;
    }

    juce::AudioProcessorValueTreeState state_{ *this, nullptr, "Reverb", parameterLayout() };
    int program_ = 0;
    ezm::fx::Reverb dsp_;
};

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new ReverbProcessor();
}
