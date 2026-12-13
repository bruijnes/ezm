// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
// EZM Voice Strip: VST3 wrapper around ezm::fx::VoiceStrip.
#include "VoiceStripDsp.h"
#include "EzmPluginUi.h"

#include <juce_audio_processors/juce_audio_processors.h>

namespace {

juce::AudioProcessorValueTreeState::ParameterLayout parameterLayout()
{
    using F = juce::AudioParameterFloat;
    using juce::NormalisableRange;
    using ezm::ui::percent;
    const auto db = ezm::ui::unit("dB");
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
    p.push_back(std::make_unique<F>(juce::ParameterID{ "lowmid", 1 }, "Low-mid", NormalisableRange<float>(-9.0f, 6.0f, 0.1f), -3.0f, db));
    p.push_back(std::make_unique<F>(juce::ParameterID{ "presence", 1 }, "Presence", NormalisableRange<float>(-6.0f, 9.0f, 0.1f), 2.5f, db));
    p.push_back(std::make_unique<F>(juce::ParameterID{ "air", 1 }, "Air", NormalisableRange<float>(-6.0f, 9.0f, 0.1f), 1.5f, db));
    p.push_back(std::make_unique<F>(juce::ParameterID{ "output", 1 }, "Output", NormalisableRange<float>(-24.0f, 12.0f, 0.1f), 0.0f, db));
    return { p.begin(), p.end() };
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
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram(int) override {}
    const juce::String getProgramName(int) override { return "Warm broadcast"; }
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
            if (xml->hasTagName(state_.state.getType())) state_.replaceState(juce::ValueTree::fromXml(*xml));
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
        p.lowMidDb = v("lowmid");
        p.presenceDb = v("presence");
        p.airDb = v("air");
        p.outputDb = v("output");
        return p;
    }

    juce::AudioProcessorValueTreeState state_{ *this, nullptr, "VoiceStrip", parameterLayout() };
    ezm::fx::VoiceStrip dsp_;
};

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new VoiceStripProcessor();
}
