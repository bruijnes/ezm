// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#include "LevelMeter.h"

#include <EzmTheme.h>

namespace {

constexpr float kSegmentPitch = 4.0f; // px per segment: 3 lit, 1 gap
constexpr float kClipLight = 4.0f;    // the clip light's length along the meter
constexpr float kClipGap = 2.0f;

juce::Colour zoneColour(meter::Zone zone)
{
    switch (zone) {
    case meter::Zone::Green: return ezm::theme::meterGreen;
    case meter::Zone::Yellow: return ezm::theme::meterYellow;
    case meter::Zone::Orange: return ezm::theme::meterOrange;
    case meter::Zone::Red: break;
    }
    return ezm::theme::meterRed;
}

double gPeakHold = meter::kDefaultPeakHoldSeconds; // message thread only

juce::String holdName(double seconds)
{
    return seconds <= 0.0 ? juce::String("until clicked") : juce::String(seconds, 1) + " s";
}

} // namespace

PeakReadout::PeakReadout()
{
    setOpaque(true);
    setRepaintsOnMouseActivity(false);
}

juce::String PeakReadout::getTooltip()
{
    // What the owner set (e.g. pre/post) follows the part about the hold.
    const auto hold = LevelMeter::peakHold();
    const auto more = SettableTooltipClient::getTooltip();
    return (hold <= 0.0 ? juce::String("Highest peak since the meter was last clicked")
                        : "Highest peak of the last " + holdName(hold))
           + " (dBFS). " + (more.isNotEmpty() ? more + " " : juce::String()) + "Right click: peak hold.";
}

void PeakReadout::setDb(float db)
{
    const int tenths = meter::readoutTenths(db);
    if (tenths == tenths_) return;
    tenths_ = tenths;
    repaint();
}

juce::Colour PeakReadout::colourFor(int tenths)
{
    if (tenths <= meter::kSilentTenths) return ezm::theme::textDim;
    return zoneColour(meter::zoneOf(static_cast<float>(tenths) / 10.0f));
}

void PeakReadout::mouseDown(const juce::MouseEvent& e)
{
    if (e.mods.isPopupMenu()) {
        if (onMenu) onMenu();
        return;
    }
    if (onClick) onClick();
}

void PeakReadout::paint(juce::Graphics& g)
{
    g.fillAll(ezm::theme::well);
    g.setColour(colourFor(tenths_));
    g.setFont(juce::FontOptions(std::min(11.0f, static_cast<float>(getHeight()) - 1.0f)));
    g.drawText(text(), getLocalBounds().reduced(2, 0), juce::Justification::centredRight, false);
}

LevelMeter::LevelMeter(Orientation orientation, int channels) : orientation_(orientation), channels_(juce::jlimit(1, 2, channels))
{
    setOpaque(true);
    setRepaintsOnMouseActivity(false);
    readout_.onClick = [this] { onClick ? onClick() : resetClip(); };
    readout_.onMenu = [this] { showPeakHoldMenu(*this); };
}

double LevelMeter::peakHold() noexcept { return gPeakHold; }

void LevelMeter::setPeakHold(double seconds) { gPeakHold = std::max(seconds, 0.0); }

void LevelMeter::showPeakHoldMenu(juce::Component& target)
{
    juce::PopupMenu menu;
    menu.addSectionHeader("Peak hold (all meters)");
    for (const double s : meter::kPeakHoldChoices)
        menu.addItem(s <= 0.0 ? juce::String("Until clicked") : holdName(s), true, std::abs(s - gPeakHold) < 1e-6, [s] {
            setPeakHold(s);
            if (onPeakHoldChosen) onPeakHoldChosen(s);
        });
    menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&target));
}

void LevelMeter::setNumChannels(int channels)
{
    channels = juce::jlimit(1, 2, channels);
    if (channels == channels_) return;
    channels_ = channels;
    readout_.setDb(peakDb());
    resized();
    repaint();
}

void LevelMeter::update(float peakLeft, float peakRight)
{
    updateAt(juce::Time::getMillisecondCounterHiRes() * 0.001, peakLeft, peakRight);
}

void LevelMeter::updateAt(double nowSeconds, float peakLeft, float peakRight)
{
    const double elapsed = lastTime_ < 0.0 ? 0.0 : nowSeconds - lastTime_;
    lastTime_ = nowSeconds;
    for (auto& m : meters_) m.ballistics.holdSeconds = gPeakHold;
    meters_[0].ballistics.update(peakLeft, elapsed);
    if (channels_ > 1) meters_[1].ballistics.update(peakRight, elapsed);
    refresh();
}

void LevelMeter::resetClip()
{
    for (auto& m : meters_) {
        m.ballistics.clipped = false;
        m.ballistics.window = {};
        m.ballistics.peakDb = meter::kSilenceDb;
    }
    refresh();
}

float LevelMeter::peakDb() const noexcept
{
    float db = meters_[0].ballistics.peakDb;
    if (channels_ > 1) db = std::max(db, meters_[1].ballistics.peakDb);
    return db;
}

void LevelMeter::reset()
{
    for (auto& m : meters_) m.ballistics = {};
    refresh();
}

bool LevelMeter::clipped() const noexcept
{
    for (int c = 0; c < channels_; ++c)
        if (meters_[static_cast<std::size_t>(c)].ballistics.clipped) return true;
    return false;
}

void LevelMeter::mouseDown(const juce::MouseEvent& e)
{
    if (e.mods.isPopupMenu()) showPeakHoldMenu(*this);
    else onClick ? onClick() : resetClip();
}

void LevelMeter::refresh()
{
    bool changed = false;
    for (int c = 0; c < channels_; ++c) {
        auto& m = meters_[static_cast<std::size_t>(c)];
        const int lit = meter::litSegments(scale_, m.ballistics.levelDb);
        const int peakLit = meter::litSegments(scale_, m.ballistics.peakDb);
        const int peak = peakLit > lit ? peakLit - 1 : -1;
        if (lit != m.lit || peak != m.peak || m.ballistics.clipped != m.clip) {
            m.lit = lit;
            m.peak = peak;
            m.clip = m.ballistics.clipped;
            changed = true;
        }
    }
    if (changed) repaint();
    readout_.setDb(peakDb());
}

void LevelMeter::resized()
{
    const bool vertical = orientation_ == Orientation::Vertical;
    auto area = getLocalBounds().toFloat();
    const float length = vertical ? area.getHeight() : area.getWidth();
    // Small meters (the input meter under the knobs) keep their clip light too.
    auto clipArea = vertical ? area.removeFromTop(kClipLight) : area.removeFromRight(kClipLight);
    if (vertical) area.removeFromTop(kClipGap);
    else area.removeFromRight(kClipGap);

    const float barLength = std::max(1.0f, length - kClipLight - kClipGap);
    scale_ = meter::layoutSegments(static_cast<int>(barLength / kSegmentPitch));
    litColours_.clear();
    unlitColours_.clear();
    for (const auto& s : scale_) {
        litColours_.push_back(zoneColour(s.zone));
        unlitColours_.push_back(ezm::theme::unlit(zoneColour(s.zone)));
    }

    const auto n = static_cast<float>(scale_.size());
    const float pitch = barLength / n;
    const float gap = pitch >= 3.0f ? 1.0f : 0.0f;
    const float across = vertical ? area.getWidth() : area.getHeight();
    const float laneGap = channels_ > 1 ? 1.0f : 0.0f;
    const float lane = (across - laneGap * static_cast<float>(channels_ - 1)) / static_cast<float>(channels_);
    for (int c = 0; c < channels_; ++c) {
        auto& m = meters_[static_cast<std::size_t>(c)];
        const float offset = std::round(static_cast<float>(c) * (lane + laneGap));
        const float size = std::round(static_cast<float>(c + 1) * lane + static_cast<float>(c) * laneGap) - offset;
        m.segments.clear();
        for (std::size_t i = 0; i < scale_.size(); ++i) {
            const float from = std::round(static_cast<float>(i) * pitch);
            const float to = std::round(static_cast<float>(i + 1) * pitch) - gap;
            if (vertical)
                m.segments.emplace_back(area.getX() + offset, area.getBottom() - to, size, std::max(1.0f, to - from));
            else
                m.segments.emplace_back(area.getX() + from, area.getY() + offset, std::max(1.0f, to - from), size);
        }
        m.clipLight = vertical ? clipArea.withX(clipArea.getX() + offset).withWidth(size)
                               : clipArea.withY(clipArea.getY() + offset).withHeight(size);
        m.lit = meter::litSegments(scale_, m.ballistics.levelDb);
        m.peak = -1;
    }
}

void LevelMeter::paint(juce::Graphics& g)
{
    g.fillAll(ezm::theme::well);
    for (int c = 0; c < channels_; ++c) {
        const auto& m = meters_[static_cast<std::size_t>(c)];
        for (std::size_t i = 0; i < m.segments.size(); ++i) {
            const int index = static_cast<int>(i);
            g.setColour(index < m.lit || index == m.peak ? litColours_[i] : unlitColours_[i]);
            g.fillRect(m.segments[i]);
        }
        g.setColour(m.clip ? ezm::theme::meterRed : ezm::theme::unlit(ezm::theme::meterRed));
        g.fillRect(m.clipLight);
    }
}
