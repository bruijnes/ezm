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

    // The FX fader that moves one of this plugin's parameters (FxFaders.h). Message thread.
    struct FaderLink
    {
        juce::String fader; // the FX fader's Session key ("fx:1"); empty: none
        juce::String param; // fxfader::parameterKey of the parameter
        float sent = -1.0f; // the parameter's value (0..1) as last set or seen; -1: not yet
        juce::AudioProcessorParameter* cached = nullptr; // `param`, found (fxfader::linksOf)
        juce::String cachedFor;                          // the key `cached` was found for
        int decibels = -1;                               // fxfader::isDecibels, checked once; -1: not yet
    };
    FaderLink& faderLink() noexcept { return faderLink_; }
    const FaderLink& faderLink() const noexcept { return faderLink_; }

protected:
    void prepare(double sampleRate, int maxBlockSize, int numChannels) override;

private:
    std::unique_ptr<juce::AudioPluginInstance> plugin_;
    juce::MidiBuffer midi_;
    juce::AudioBuffer<float> scratch_; // used when the plugin's channel count differs from the strip's
    int pluginChannels_ = 0;
    std::unique_ptr<juce::DocumentWindow> editorWindow_;
    juce::String filePath_;
    FaderLink faderLink_;
};

// Sessions keep a plugin by its absolute path. When that path no longer exists (EZM was
// moved, e.g. from a copied build to Program Files with its plugins in the standard VST3
// folder), the bundle with the same file name in `folders` (or one subfolder deep, as
// vendors use) is taken. Returns the saved path when it exists, else the first match, else
// the saved path (which then fails to load and is kept in the session as missing).
juce::File locatePlugin(const juce::String& savedPath, const juce::Array<juce::File>& folders);

// Where locatePlugin looks: next to EZM.exe, the installer's VST3 folder, the standard
// "%CommonProgramFiles%\VST3" and the per-user "%LOCALAPPDATA%\Programs\Common\VST3".
juce::Array<juce::File> standardPluginFolders();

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
