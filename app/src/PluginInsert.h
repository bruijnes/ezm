// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#pragma once

#include <ezm/InsertProcessor.h>

#include <juce_audio_processors/juce_audio_processors.h>

// A hosted VST3 plugin as a strip insert.
class PluginInsert final : public ezm::InsertProcessor
{
public:
    explicit PluginInsert(std::unique_ptr<juce::AudioPluginInstance> plugin);
    ~PluginInsert() override;

    void process(float* const* channels, int numChannels, int numSamples) noexcept override;
    int latencySamples() const noexcept override;

    juce::AudioPluginInstance& plugin() noexcept { return *plugin_; }
    const juce::String& filePath() const noexcept { return filePath_; }
    void setFilePath(juce::String path) { filePath_ = std::move(path); }
    void showEditor();

protected:
    void prepare(double sampleRate, int maxBlockSize, int numChannels) override;

private:
    std::unique_ptr<juce::AudioPluginInstance> plugin_;
    juce::MidiBuffer midi_;
    juce::AudioBuffer<float> scratch_; // used when the plugin's channel count differs from the strip's
    int pluginChannels_ = 0;
    std::unique_ptr<juce::DocumentWindow> editorWindow_;
    juce::String filePath_;
};

// Finds and instantiates plugins. Message thread only.
class PluginHost
{
public:
    PluginHost();

    // Instantiates the first plugin in a .vst3 bundle; returns nullptr + error on failure.
    std::shared_ptr<PluginInsert> load(const juce::File& file, double sampleRate, int blockSize, juce::String& error);

private:
    juce::AudioPluginFormatManager formats_;
};
