// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#include "PluginInsert.h"

#include "InstallInfo.h"

namespace {

class EditorWindow final : public juce::DocumentWindow
{
public:
    explicit EditorWindow(juce::AudioPluginInstance& plugin)
        : DocumentWindow(plugin.getName(), juce::Colours::black, DocumentWindow::closeButton)
    {
        setUsingNativeTitleBar(true);
        setContentOwned(plugin.createEditorIfNeeded(), true);
        setResizable(false, false);
        centreWithSize(getWidth(), getHeight());
    }

    void closeButtonPressed() override { setVisible(false); }
};

} // namespace

PluginInsert::PluginInsert(std::unique_ptr<juce::AudioPluginInstance> plugin) : plugin_(std::move(plugin))
{
    midi_.ensureSize(256);
}

PluginInsert::~PluginInsert()
{
    editorWindow_.reset();
    plugin_->releaseResources();
}

void PluginInsert::prepare(double sampleRate, int maxBlockSize, int numChannels)
{
    plugin_->releaseResources();
    const auto set = juce::AudioChannelSet::canonicalChannelSet(numChannels);
    juce::AudioProcessor::BusesLayout layout;
    layout.inputBuses.add(set);
    layout.outputBuses.add(set);
    if (!plugin_->setBusesLayout(layout)) // e.g. stereo-only plugin on a mono strip
        plugin_->enableAllBuses();
    pluginChannels_ = std::max(plugin_->getTotalNumInputChannels(), plugin_->getTotalNumOutputChannels());
    scratch_.setSize(std::max(pluginChannels_, 1), maxBlockSize);
    plugin_->setRateAndBufferSizeDetails(sampleRate, maxBlockSize);
    plugin_->setProcessingPrecision(juce::AudioProcessor::singlePrecision);
    plugin_->prepareToPlay(sampleRate, maxBlockSize);
}

void PluginInsert::process(float* const* channels, int numChannels, int numSamples) noexcept
{
    midi_.clear();
    if (pluginChannels_ == 0) return;
    if (pluginChannels_ == numChannels) {
        // Wraps the strip buffers without copying or allocating.
        juce::AudioBuffer<float> buffer(channels, numChannels, numSamples);
        plugin_->processBlock(buffer, midi_);
        return;
    }

    // Channel count mismatch (typically mono strip, stereo plugin): fan out, process, fold back.
    juce::AudioBuffer<float> buffer(scratch_.getArrayOfWritePointers(), pluginChannels_, numSamples);
    for (int c = 0; c < pluginChannels_; ++c)
        buffer.copyFrom(c, 0, channels[std::min(c, numChannels - 1)], numSamples);
    plugin_->processBlock(buffer, midi_);
    if (numChannels == 1) {
        juce::FloatVectorOperations::copy(channels[0], buffer.getReadPointer(0), numSamples);
        if (pluginChannels_ > 1) {
            juce::FloatVectorOperations::add(channels[0], buffer.getReadPointer(1), numSamples);
            juce::FloatVectorOperations::multiply(channels[0], 0.5f, numSamples);
        }
    } else {
        for (int c = 0; c < numChannels; ++c)
            juce::FloatVectorOperations::copy(channels[c], buffer.getReadPointer(std::min(c, pluginChannels_ - 1)),
                                              numSamples);
    }
}

int PluginInsert::latencySamples() const noexcept
{
    return plugin_->getLatencySamples();
}

void PluginInsert::showEditor()
{
    if (!plugin_->hasEditor()) return;
    if (editorWindow_ == nullptr) editorWindow_ = std::make_unique<EditorWindow>(*plugin_);
    editorWindow_->setVisible(true);
    editorWindow_->toFront(true);
}

juce::File locatePlugin(const juce::String& savedPath, const juce::Array<juce::File>& folders)
{
    if (!juce::File::isAbsolutePath(savedPath)) return {};
    const juce::File saved(savedPath);
    if (saved.exists()) return saved;
    // The file name of a Windows path, also where '\' is not the separator (tests).
    const auto name = savedPath.fromLastOccurrenceOf("\\", false, false).fromLastOccurrenceOf("/", false, false);
    if (name.isEmpty()) return saved;
    for (const auto& folder : folders) {
        if (const auto direct = folder.getChildFile(name); direct.exists()) return direct;
    }
    for (const auto& folder : folders) {
        if (!folder.isDirectory()) continue;
        for (const auto& sub : folder.findChildFiles(juce::File::findDirectories, false, "*"))
            if (const auto nested = sub.getChildFile(name); nested.exists()) return nested;
    }
    return saved;
}

juce::Array<juce::File> standardPluginFolders()
{
    juce::Array<juce::File> folders;
    auto add = [&folders](const juce::File& f) {
        for (const auto& existing : folders)
            if (existing.getFullPathName().equalsIgnoreCase(f.getFullPathName())) return;
        folders.add(f);
    };
    add(juce::File::getSpecialLocation(juce::File::currentExecutableFile).getParentDirectory());
    add(InstallInfo::vst3Directory()); // the registered VST3Dir, else %CommonProgramFiles%\VST3
#if JUCE_WINDOWS
    add(juce::File(juce::SystemStats::getEnvironmentVariable("CommonProgramW6432", "C:\\Program Files\\Common Files"))
            .getChildFile("VST3"));
    add(juce::File::getSpecialLocation(juce::File::windowsLocalAppData).getChildFile("Programs\\Common\\VST3"));
#endif
    return folders;
}

PluginHost::PluginHost()
{
    formats_.addDefaultFormats();
}

std::shared_ptr<PluginInsert> PluginHost::load(const juce::File& file, double sampleRate, int blockSize,
                                               juce::String& error)
{
    for (auto* format : formats_.getFormats()) {
        juce::OwnedArray<juce::PluginDescription> types;
        format->findAllTypesForFile(types, file.getFullPathName());
        if (types.isEmpty()) continue;
        if (auto instance = formats_.createPluginInstance(*types[0], sampleRate, blockSize, error)) {
            auto insert = std::make_shared<PluginInsert>(std::move(instance));
            insert->setFilePath(file.getFullPathName());
            return insert;
        }
    }
    if (error.isEmpty()) error = "No supported plugin found in " + file.getFileName();
    return nullptr;
}
