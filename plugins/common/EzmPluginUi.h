// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
// Shared parameter text and editor for EZM's own plugins.
#pragma once

#include "EzmTheme.h"

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_audio_utils/juce_audio_utils.h>

namespace ezm::ui {

// The number in what someone typed: "70", "70 %", "-6 dB", "2,5", "−3" (Unicode minus).
inline float parseNumber(const juce::String& text)
{
    auto t = text.trim().replaceCharacter(',', '.').replace(juce::String::fromUTF8("\xe2\x88\x92"), "-");
    return t.retainCharacters("0123456789.-+eE").getFloatValue();
}

// Parameters stored as 0..1 but shown as percent: typing "70" means 70 %.
inline juce::AudioParameterFloatAttributes percent()
{
    return juce::AudioParameterFloatAttributes()
        .withStringFromValueFunction([](float v, int) { return juce::String(juce::roundToInt(v * 100.0f)) + " %"; })
        .withValueFromStringFunction([](const juce::String& t) { return parseNumber(t) / 100.0f; });
}

// Parameters shown in their own unit (dB, Hz, st): the number is the value.
inline juce::AudioParameterFloatAttributes unit(const juce::String& label, int decimals = 1)
{
    return juce::AudioParameterFloatAttributes()
        .withLabel(label)
        .withStringFromValueFunction([decimals](float v, int) { return juce::String(v, decimals); })
        .withValueFromStringFunction([](const juce::String& t) { return parseNumber(t); });
}

// Sets every parameter of the processor back to its default value. Each change is one
// host gesture (begin, set, end), so hosts record it like a user edit and the editor's
// attachments follow. Parameters already at their default are left alone, and so is the
// processor's bypass parameter (resetting the sound must not switch the effect on or off).
// Call on the message thread. Returns how many parameters changed.
inline int resetToDefaults(juce::AudioProcessor& processor)
{
    int changed = 0;
    auto* bypass = processor.getBypassParameter();
    for (auto* p : processor.getParameters()) {
        if (p == nullptr || p == bypass) continue;
        const float def = p->getDefaultValue();
        if (p->getValue() == def) continue;
        p->beginChangeGesture();
        p->setValueNotifyingHost(def);
        p->endChangeGesture();
        ++changed;
    }
    return changed;
}

// One row per parameter: name, slider, a value box you can type into (click, type,
// Enter) and the unit. Choice parameters get a drop-down. Double-click a slider to reset
// that one; "Reset to defaults" at the bottom resets all of them.
//
// The reset button needs two clicks: the first arms it ("Click again to reset", for a few
// seconds), the second resets. No modal dialog: these plugins run live, where a dialog
// in the plugin window is easy to lose behind the host and blocks the other controls,
// while a single stray click must not change the sound on air. Hosts can undo the reset.
//
// A processor with more than one program (preset) gets a preset menu left of the reset
// button: choosing one loads it (setCurrentProgram). The reset goes to the plugin's
// defaults, not to the chosen preset, and the menu then shows the first program.
//
// The editor brings EZM's look (EzmTheme.h) along: it sets it on itself, so it looks the
// same in any host, whatever the host's default look is.
class ParameterEditor final : public juce::AudioProcessorEditor, private juce::Timer, private juce::AudioProcessorListener
{
public:
    static constexpr const char* kResetText = "Reset to defaults";
    static constexpr const char* kArmedText = "Click again to reset";
    static constexpr int kArmMs = 3000;

    explicit ParameterEditor(juce::AudioProcessor& owner) : AudioProcessorEditor(owner)
    {
        setLookAndFeel(&lookAndFeel_);
        for (auto* p : owner.getParameters()) {
            auto* ranged = dynamic_cast<juce::RangedAudioParameter*>(p);
            if (ranged == nullptr) continue;
            auto row = std::make_unique<Row>();
            row->name.setText(ranged->getName(64), juce::dontSendNotification);
            row->name.setJustificationType(juce::Justification::centredRight);
            addAndMakeVisible(row->name);
            if (auto* choice = dynamic_cast<juce::AudioParameterChoice*>(ranged)) {
                row->combo.addItemList(choice->choices, 1);
                row->comboAttachment = std::make_unique<juce::ComboBoxParameterAttachment>(*choice, row->combo);
                addAndMakeVisible(row->combo);
            } else {
                row->slider.setSliderStyle(juce::Slider::LinearHorizontal);
                row->slider.setTextBoxStyle(juce::Slider::TextBoxRight, false, 80, 24);
                row->slider.setDoubleClickReturnValue(true, ranged->convertFrom0to1(ranged->getDefaultValue()));
                row->slider.setScrollWheelEnabled(false);
                row->slider.setTooltip("Click the value to type one; double-click the slider for the default.");
                row->sliderAttachment = std::make_unique<juce::SliderParameterAttachment>(*ranged, row->slider);
                addAndMakeVisible(row->slider);
                row->unit.setText(ranged->getLabel(), juce::dontSendNotification);
                row->unit.setColour(juce::Label::textColourId, ezm::theme::textMuted);
                addAndMakeVisible(row->unit);
            }
            rows_.push_back(std::move(row));
        }
        reset_.setButtonText(kResetText);
        reset_.setTooltip("Sets all controls back to their default values (click twice).");
        reset_.onClick = [this] { resetClicked(); };
        addAndMakeVisible(reset_);
        if (owner.getNumPrograms() > 1) {
            for (int i = 0; i < owner.getNumPrograms(); ++i) presets_.addItem(owner.getProgramName(i), i + 1);
            presets_.setSelectedId(owner.getCurrentProgram() + 1, juce::dontSendNotification);
            presets_.setTooltip("Loads a preset: all controls change to its values.");
            presets_.onChange = [this] {
                if (const int id = presets_.getSelectedId(); id > 0) processor.setCurrentProgram(id - 1);
            };
            addAndMakeVisible(presets_);
            owner.addListener(this);
        }
        // Many controls: rows a little closer, so the window still fits a laptop screen.
        rowHeight_ = rows_.size() > 14 ? 36 : 44;
        setSize(560, 24 + static_cast<int>(rows_.size()) * rowHeight_ + kFooterHeight);
    }

    ~ParameterEditor() override
    {
        processor.removeListener(this);
        setLookAndFeel(nullptr);
    }

    // The reset button and the preset menu, for tests.
    juce::TextButton& resetButton() noexcept { return reset_; }
    juce::ComboBox& presetMenu() noexcept { return presets_; }
    bool resetArmed() const noexcept { return armed_; }

    void paint(juce::Graphics& g) override { g.fillAll(getLookAndFeel().findColour(juce::ResizableWindow::backgroundColourId)); }

    void resized() override
    {
        auto area = getLocalBounds().reduced(12);
        for (auto& row : rows_) {
            auto r = area.removeFromTop(rowHeight_).reduced(0, rowHeight_ > 40 ? 5 : 4);
            row->name.setBounds(r.removeFromLeft(130));
            r.removeFromLeft(10);
            row->unit.setBounds(r.removeFromRight(36));
            row->combo.setBounds(r.withWidth(220));
            row->slider.setBounds(r);
        }
        auto footer = area.removeFromTop(kFooterHeight).withTrimmedTop(10);
        reset_.setBounds(footer.removeFromRight(170));
        footer.removeFromRight(10);
        presets_.setBounds(footer.removeFromRight(170));
    }

private:
    static constexpr int kFooterHeight = 40;

    void resetClicked()
    {
        if (!armed_) {
            setArmed(true);
            startTimer(kArmMs);
            return;
        }
        stopTimer();
        setArmed(false);
        resetToDefaults(processor);
        if (processor.getNumPrograms() > 1) processor.setCurrentProgram(0); // values already reset
        showProgram();
    }

    void showProgram()
    {
        if (processor.getNumPrograms() > 1) presets_.setSelectedId(processor.getCurrentProgram() + 1, juce::dontSendNotification);
    }

    // The host or a restored session may change the program: show it (on the message thread).
    void audioProcessorChanged(juce::AudioProcessor*, const ChangeDetails& details) override
    {
        if (!details.programChanged) return;
        juce::MessageManager::callAsync([safe = juce::Component::SafePointer<ParameterEditor>(this)] {
            if (safe != nullptr) safe->showProgram();
        });
    }
    void audioProcessorParameterChanged(juce::AudioProcessor*, int, float) override {}

    void timerCallback() override
    {
        stopTimer();
        setArmed(false);
    }

    void setArmed(bool armed)
    {
        armed_ = armed;
        reset_.setButtonText(armed ? kArmedText : kResetText);
        if (armed)
            reset_.setColour(juce::TextButton::buttonColourId, ezm::theme::danger);
        else
            reset_.removeColour(juce::TextButton::buttonColourId);
    }
    struct Row
    {
        juce::Label name, unit;
        juce::Slider slider;
        juce::ComboBox combo;
        std::unique_ptr<juce::SliderParameterAttachment> sliderAttachment;
        std::unique_ptr<juce::ComboBoxParameterAttachment> comboAttachment;
    };
    ezm::theme::LookAndFeel lookAndFeel_; // first: the children below go before it
    std::vector<std::unique_ptr<Row>> rows_;
    juce::TextButton reset_;
    juce::ComboBox presets_;
    int rowHeight_ = 44;
    bool armed_ = false;
    // Plugin windows have their own peer, so the host's tooltip window does not reach
    // them: the editor brings its own.
    juce::TooltipWindow tooltips_{ this, 600 };
};

} // namespace ezm::ui
