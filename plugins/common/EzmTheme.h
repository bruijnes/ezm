// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
// EZM's look: one dark palette and a LookAndFeel, shared by the app (set as the default)
// and EZM's own plugins (each editor sets it on itself, as the hosts have their own).
// Header-only, juce_gui_basics only, so that a plugin stays self-contained.
#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

namespace ezm::theme {

// Contrast (WCAG 2) on `background`: text 14:1, textMuted 6.2:1, accent and warn 7.7:1,
// textDim 2.9:1 (disabled only); on `control` (buttons): text 11:1, textMuted 4.9:1.
inline const juce::Colour background{ 0xff111317 };  // window
inline const juce::Colour topBar{ 0xff15181c };      // the button bar at the top
inline const juce::Colour panel{ 0xff181b20 };       // channel strips
inline const juce::Colour panelRaised{ 0xff1d2026 }; // bus and output strips, dialogs' wells
inline const juce::Colour control{ 0xff252930 };     // buttons, knob bodies, boxes
inline const juce::Colour controlHover{ 0xff2d323a };
inline const juce::Colour border{ 0xff2c3139 };
inline const juce::Colour well{ 0xff0b0c0f };        // meter and fader-track background
inline const juce::Colour text{ 0xffdce0e5 };
inline const juce::Colour textMuted{ 0xff8e96a1 };
inline const juce::Colour textDim{ 0xff59606a };
inline const juce::Colour accent{ 0xff3cb9ac };      // the one accent: selection, "on", values
inline const juce::Colour onAccent{ 0xff0d1012 };    // text on accent-coloured fills
inline const juce::Colour warn{ 0xffd99a3e };        // amber: trim, MIC, buses, loop guard
inline const juce::Colour mute{ 0xffc9453c };
inline const juce::Colour solo{ 0xffd8b73a };
inline const juce::Colour danger{ 0xff8a2c2c };      // armed destructive buttons

// Level meter segments (LevelMeter.h).
inline const juce::Colour meterGreen{ 0xff3dbe5b };
inline const juce::Colour meterYellow{ 0xffd9c53a };
inline const juce::Colour meterOrange{ 0xffe58a2e };
inline const juce::Colour meterRed{ 0xffe0392f };
// An unlit segment: its colour, dimmed into the well.
inline juce::Colour unlit(juce::Colour lit) { return well.interpolatedWith(lit, 0.17f); }

class LookAndFeel : public juce::LookAndFeel_V4
{
public:
    LookAndFeel()
        : juce::LookAndFeel_V4(juce::LookAndFeel_V4::ColourScheme(background, control, panelRaised, border, text, accent,
                                                                  onAccent, accent.withAlpha(0.28f), text))
    {
        using namespace juce;
        setColour(ResizableWindow::backgroundColourId, background);
        setColour(DocumentWindow::backgroundColourId, background);
        setColour(TextButton::buttonColourId, control);
        setColour(TextButton::buttonOnColourId, accent);
        setColour(TextButton::textColourOffId, text);
        setColour(TextButton::textColourOnId, onAccent);
        setColour(ToggleButton::textColourId, text);
        setColour(ToggleButton::tickColourId, accent);
        setColour(ToggleButton::tickDisabledColourId, textDim);
        setColour(Label::textColourId, text);
        setColour(Label::textWhenEditingColourId, text);
        setColour(Label::backgroundWhenEditingColourId, well);
        setColour(Label::outlineWhenEditingColourId, accent);
        setColour(TextEditor::backgroundColourId, well);
        setColour(TextEditor::textColourId, text);
        setColour(TextEditor::outlineColourId, border);
        setColour(TextEditor::focusedOutlineColourId, accent);
        setColour(TextEditor::highlightColourId, accent.withAlpha(0.35f));
        setColour(TextEditor::highlightedTextColourId, text);
        setColour(CaretComponent::caretColourId, accent);
        setColour(ComboBox::backgroundColourId, control);
        setColour(ComboBox::textColourId, text);
        setColour(ComboBox::outlineColourId, border);
        setColour(ComboBox::arrowColourId, textMuted);
        setColour(ComboBox::focusedOutlineColourId, accent);
        setColour(PopupMenu::backgroundColourId, panelRaised);
        setColour(PopupMenu::textColourId, text);
        setColour(PopupMenu::headerTextColourId, textMuted);
        setColour(PopupMenu::highlightedBackgroundColourId, accent.withAlpha(0.22f));
        setColour(PopupMenu::highlightedTextColourId, text);
        setColour(Slider::backgroundColourId, well);
        setColour(Slider::trackColourId, accent);
        setColour(Slider::thumbColourId, text);
        setColour(Slider::rotarySliderFillColourId, accent);
        setColour(Slider::rotarySliderOutlineColourId, well);
        setColour(Slider::textBoxTextColourId, text);
        setColour(Slider::textBoxBackgroundColourId, well);
        setColour(Slider::textBoxOutlineColourId, juce::Colours::transparentBlack);
        setColour(Slider::textBoxHighlightColourId, accent.withAlpha(0.35f));
        setColour(TooltipWindow::backgroundColourId, panelRaised.brighter(0.05f));
        setColour(TooltipWindow::textColourId, text);
        setColour(TooltipWindow::outlineColourId, border);
        setColour(ScrollBar::backgroundColourId, juce::Colours::transparentBlack);
        setColour(ScrollBar::thumbColourId, controlHover.brighter(0.15f));
        setColour(ScrollBar::trackColourId, juce::Colours::transparentBlack);
        setColour(AlertWindow::backgroundColourId, panelRaised);
        setColour(AlertWindow::textColourId, text);
        setColour(AlertWindow::outlineColourId, border);
        setColour(ListBox::backgroundColourId, well);
        setColour(ListBox::outlineColourId, border);
        setColour(ListBox::textColourId, text);
        setColour(GroupComponent::outlineColourId, border);
        setColour(GroupComponent::textColourId, textMuted);
        setColour(HyperlinkButton::textColourId, accent);
    }

    // Flat buttons with a thin border; "on" fills with the button's on-colour.
    void drawButtonBackground(juce::Graphics& g, juce::Button& button, const juce::Colour& backgroundColour,
                              bool highlighted, bool down) override
    {
        const auto r = button.getLocalBounds().toFloat().reduced(0.5f);
        const float corner = 3.0f;
        auto fill = backgroundColour;
        if (!button.isEnabled()) fill = fill.withMultipliedAlpha(0.5f);
        else if (down) fill = fill.brighter(0.12f);
        else if (highlighted) fill = fill.brighter(0.07f);
        g.setColour(fill);
        g.fillRoundedRectangle(r, corner);
        const bool on = button.getToggleState();
        g.setColour(on ? fill.brighter(0.2f) : border.brighter(highlighted ? 0.25f : 0.0f));
        g.drawRoundedRectangle(r, corner, 1.0f);
    }

    juce::Font getTextButtonFont(juce::TextButton&, int buttonHeight) override
    {
        return juce::FontOptions(juce::jmin(14.0f, static_cast<float>(buttonHeight) * 0.56f));
    }

    // Knobs: a dark body, a thin track, the value arc in rotarySliderFillColourId
    // (from the centre when the range is bipolar, e.g. pan and trim) and a pointer.
    void drawRotarySlider(juce::Graphics& g, int x, int y, int width, int height, float pos, float startAngle,
                          float endAngle, juce::Slider& slider) override
    {
        const auto bounds = juce::Rectangle<int>(x, y, width, height).toFloat().reduced(2.0f);
        const float radius = juce::jmin(bounds.getWidth(), bounds.getHeight()) * 0.5f;
        const auto centre = bounds.getCentre();
        const float arcRadius = radius - 2.0f;
        const float body = juce::jmax(1.0f, arcRadius - 4.0f);
        const float angle = startAngle + pos * (endAngle - startAngle);
        const bool enabled = slider.isEnabled();
        const auto fill = slider.findColour(juce::Slider::rotarySliderFillColourId).withMultipliedAlpha(enabled ? 1.0f : 0.4f);

        juce::Path track;
        track.addCentredArc(centre.x, centre.y, arcRadius, arcRadius, 0.0f, startAngle, endAngle, true);
        g.setColour(border);
        g.strokePath(track, juce::PathStrokeType(2.5f, juce::PathStrokeType::curved, juce::PathStrokeType::butt));

        const bool bipolar = slider.getMinimum() < 0.0 && slider.getMaximum() > 0.0;
        const float from = bipolar ? startAngle + static_cast<float>(slider.valueToProportionOfLength(0.0)) * (endAngle - startAngle)
                                   : startAngle;
        if (std::abs(angle - from) > 0.01f) {
            juce::Path value;
            value.addCentredArc(centre.x, centre.y, arcRadius, arcRadius, 0.0f, juce::jmin(from, angle), juce::jmax(from, angle), true);
            g.setColour(fill);
            g.strokePath(value, juce::PathStrokeType(2.5f, juce::PathStrokeType::curved, juce::PathStrokeType::butt));
        }

        g.setColour(control);
        g.fillEllipse(juce::Rectangle<float>(body * 2.0f, body * 2.0f).withCentre(centre));
        g.setColour(border.brighter(0.1f));
        g.drawEllipse(juce::Rectangle<float>(body * 2.0f, body * 2.0f).withCentre(centre), 1.0f);
        const auto tip = centre.getPointOnCircumference(body - 1.5f, angle);
        const auto inner = centre.getPointOnCircumference(body * 0.35f, angle);
        g.setColour(enabled ? text : textDim);
        g.drawLine({ inner, tip }, 2.0f);
    }

    int getSliderThumbRadius(juce::Slider& slider) override
    {
        if (slider.getSliderStyle() == juce::Slider::LinearVertical) return 13; // fader cap: 26 px high
        return juce::LookAndFeel_V4::getSliderThumbRadius(slider);
    }

    // Vertical faders: a narrow slot and a rectangular cap with a centre line, as on a
    // console. Horizontal sliders (plugin editors): a track filled up to a round thumb.
    void drawLinearSlider(juce::Graphics& g, int x, int y, int width, int height, float sliderPos, float minSliderPos,
                          float maxSliderPos, juce::Slider::SliderStyle style, juce::Slider& slider) override
    {
        if (style != juce::Slider::LinearVertical && style != juce::Slider::LinearHorizontal) {
            juce::LookAndFeel_V4::drawLinearSlider(g, x, y, width, height, sliderPos, minSliderPos, maxSliderPos, style, slider);
            return;
        }
        const bool enabled = slider.isEnabled();
        const auto area = juce::Rectangle<int>(x, y, width, height).toFloat();
        if (style == juce::Slider::LinearVertical) {
            // The area is the cap's travel (the slider insets it by the thumb radius).
            const auto slot = juce::Rectangle<float>(4.0f, area.getHeight()).withCentre(area.getCentre());
            g.setColour(well);
            g.fillRoundedRectangle(slot, 2.0f);
            g.setColour(border);
            g.drawRoundedRectangle(slot.expanded(0.5f), 2.0f, 1.0f);
            const float capWidth = juce::jmin(30.0f, area.getWidth() - 4.0f);
            const float capHeight = 26.0f;
            const auto cap = juce::Rectangle<float>(capWidth, capHeight).withCentre({ area.getCentreX(), sliderPos });
            g.setColour(juce::Colours::black.withAlpha(0.35f));
            g.fillRoundedRectangle(cap.translated(0.0f, 1.5f), 2.5f);
            juce::ColourGradient grad(juce::Colour(0xff3a4049), cap.getX(), cap.getY(), juce::Colour(0xff2a2f36), cap.getX(),
                                      cap.getBottom(), false);
            g.setGradientFill(grad);
            g.fillRoundedRectangle(cap, 2.5f);
            g.setColour(border.brighter(0.2f));
            g.drawRoundedRectangle(cap.reduced(0.5f), 2.5f, 1.0f);
            g.setColour(enabled ? text : textDim);
            g.fillRect(juce::Rectangle<float>(capWidth - 8.0f, 2.0f).withCentre(cap.getCentre()));
            return;
        }
        const float trackHeight = 4.0f;
        const auto track = juce::Rectangle<float>(area.getX(), area.getCentreY() - trackHeight * 0.5f, area.getWidth(), trackHeight);
        g.setColour(well);
        g.fillRoundedRectangle(track, 2.0f);
        const auto fill = slider.findColour(juce::Slider::trackColourId).withMultipliedAlpha(enabled ? 1.0f : 0.4f);
        g.setColour(fill);
        g.fillRoundedRectangle(track.withRight(sliderPos), 2.0f);
        const float thumb = 14.0f;
        const auto t = juce::Rectangle<float>(thumb, thumb).withCentre({ sliderPos, area.getCentreY() });
        g.setColour(enabled ? text : textDim);
        g.fillEllipse(t);
        g.setColour(well);
        g.drawEllipse(t, 1.0f);
    }
};

} // namespace ezm::theme
