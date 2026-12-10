// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
// EZM Arena Voice: VST3 wrapper around ezm::fx::ArenaVoice.
#include "ArenaVoiceDsp.h"
#include "EzmPluginUi.h"

#include <juce_audio_processors/juce_audio_processors.h>

namespace {

juce::AudioProcessorValueTreeState::ParameterLayout parameterLayout()
{
    using P = juce::AudioParameterFloat;
    using juce::NormalisableRange;
    using ezm::ui::percent;
    using ezm::ui::unit;
    std::vector<std::unique_ptr<juce::RangedAudioParameter>> params;
    params.push_back(std::make_unique<juce::AudioParameterChoice>(juce::ParameterID{ "depthmode", 1 }, "Depth mode",
                                                                  juce::StringArray{ "Auto", "Manual" }, 0));
    params.push_back(std::make_unique<P>(juce::ParameterID{ "target", 1 }, "Target pitch", NormalisableRange<float>(45.0f, 120.0f, 0.5f), 66.0f,
                                         unit("Hz", 0)));
    params.push_back(std::make_unique<P>(juce::ParameterID{ "depth", 1 }, "Depth (manual)", NormalisableRange<float>(-12.0f, 0.0f, 0.1f), -8.0f,
                                         unit("st")));
    params.push_back(std::make_unique<P>(juce::ParameterID{ "sub", 1 }, "Sub octave", NormalisableRange<float>(0.0f, 1.0f), 0.35f,
                                         percent()));
    params.push_back(std::make_unique<P>(juce::ParameterID{ "grit", 1 }, "Grit", NormalisableRange<float>(0.0f, 1.0f), 0.4f,
                                         percent()));
    params.push_back(std::make_unique<P>(juce::ParameterID{ "echo", 1 }, "Echo", NormalisableRange<float>(0.0f, 1.0f), 0.1f,
                                         percent()));
    params.push_back(std::make_unique<P>(juce::ParameterID{ "space", 1 }, "Arena", NormalisableRange<float>(0.0f, 1.0f), 0.15f,
                                         percent()));
    params.push_back(std::make_unique<P>(juce::ParameterID{ "mix", 1 }, "Mix", NormalisableRange<float>(0.0f, 1.0f), 1.0f,
                                         percent()));
    params.push_back(std::make_unique<P>(juce::ParameterID{ "output", 1 }, "Output", NormalisableRange<float>(-24.0f, 12.0f, 0.1f), 0.0f,
                                         unit("dB")));
    return { params.begin(), params.end() };
}

} // namespace

class ArenaVoiceProcessor final : public juce::AudioProcessor
{
public:
    ArenaVoiceProcessor()
        : AudioProcessor(BusesProperties()
                             .withInput("Input", juce::AudioChannelSet::stereo(), true)
                             .withOutput("Output", juce::AudioChannelSet::stereo(), true))
    {
    }

    const juce::String getName() const override { return "EZM Arena Voice"; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    double getTailLengthSeconds() const override { return 6.0; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram(int) override {}
    const juce::String getProgramName(int) override { return "Default"; }
    void changeProgramName(int, const juce::String&) override {}

    bool isBusesLayoutSupported(const BusesLayout& layout) const override
    {
        // Mono or stereo in, stereo (or mono) out: EZM strips are mono or stereo.
        const auto in = layout.getMainInputChannelSet(), out = layout.getMainOutputChannelSet();
        const bool inOk = in == juce::AudioChannelSet::mono() || in == juce::AudioChannelSet::stereo();
        const bool outOk = out == juce::AudioChannelSet::mono() || out == juce::AudioChannelSet::stereo();
        return inOk && outOk;
    }

    void prepareToPlay(double sampleRate, int maxBlock) override
    {
        dsp_.prepare(sampleRate, maxBlock);
        mono_.assign(static_cast<std::size_t>(maxBlock), 0.0f);
        right_.assign(static_cast<std::size_t>(maxBlock), 0.0f);
    }

    void releaseResources() override {}

    void processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override
    {
        juce::ScopedNoDenormals noDenormals;
        const int n = buffer.getNumSamples();
        if (n > static_cast<int>(mono_.size())) { // a host exceeding its promised block size
            mono_.resize(static_cast<std::size_t>(n));
            right_.resize(static_cast<std::size_t>(n));
        }

        ezm::fx::ArenaVoiceParams p;
        p.autoDepth = state_.getRawParameterValue("depthmode")->load() < 0.5f;
        p.targetHz = state_.getRawParameterValue("target")->load();
        p.semitones = state_.getRawParameterValue("depth")->load();
        p.sub = state_.getRawParameterValue("sub")->load();
        p.grit = state_.getRawParameterValue("grit")->load();
        p.echo = state_.getRawParameterValue("echo")->load();
        p.space = state_.getRawParameterValue("space")->load();
        p.mix = state_.getRawParameterValue("mix")->load();
        p.outputDb = state_.getRawParameterValue("output")->load();
        dsp_.setParams(p);

        // A voice is mono: sum the input, process, write stereo (or fold back to mono).
        const int inChannels = getTotalNumInputChannels();
        for (int i = 0; i < n; ++i) {
            float s = 0.0f;
            for (int c = 0; c < inChannels; ++c) s += buffer.getReadPointer(c)[i];
            mono_[static_cast<std::size_t>(i)] = inChannels > 0 ? s / static_cast<float>(inChannels) : 0.0f;
        }
        float* left = buffer.getWritePointer(0);
        dsp_.process(mono_.data(), left, right_.data(), n);
        if (buffer.getNumChannels() > 1)
            buffer.copyFrom(1, 0, right_.data(), n);
        else
            for (int i = 0; i < n; ++i) left[i] = 0.5f * (left[i] + right_[static_cast<std::size_t>(i)]);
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
    juce::AudioProcessorValueTreeState state_{ *this, nullptr, "ArenaVoice", parameterLayout() };
    ezm::fx::ArenaVoice dsp_;
    std::vector<float> mono_, right_;
};

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new ArenaVoiceProcessor();
}
