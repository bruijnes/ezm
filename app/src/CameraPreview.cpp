// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#include "CameraPreview.h"

#include <EzmTheme.h>
#include <ezm/CameraFrame.h>

namespace theme = ezm::theme;

namespace {

// The camera's own idle frame (camera/: the media source draws the same one), at the
// view's size.
juce::Image idleFrame(int width, int height)
{
    juce::Image image(juce::Image::ARGB, width, height, false, juce::SoftwareImageType());
    const juce::Image::BitmapData data(image, juce::Image::BitmapData::writeOnly);
    // PixelARGB is B, G, R, A in memory on little-endian machines: the BGRA the camera uses.
    ezm::camera::renderIdleFrame(data.getLinePointer(0), static_cast<std::size_t>(data.lineStride), width, height);
    return image;
}

template <typename Pixel>
juce::Image downscaleFrom(const juce::Image::BitmapData& src, int sw, int sh, int width, int height)
{
    juce::Image out(juce::Image::ARGB, width, height, false, juce::SoftwareImageType());
    const juce::Image::BitmapData dst(out, juce::Image::BitmapData::writeOnly);
    const int kx = juce::jlimit(1, 4, (sw + width - 1) / width);
    const int ky = juce::jlimit(1, 4, (sh + height - 1) / height);
    // The source columns and rows each output pixel samples (the centres of a kx x ky grid
    // over its area), worked out once.
    std::vector<int> xs(static_cast<std::size_t>(width * kx)), ys(static_cast<std::size_t>(height * ky));
    for (int x = 0; x < width; ++x)
        for (int j = 0; j < kx; ++j)
            xs[static_cast<std::size_t>(x * kx + j)] = juce::jmin(sw - 1, static_cast<int>((x + (j + 0.5) / kx) * sw / width));
    for (int y = 0; y < height; ++y)
        for (int j = 0; j < ky; ++j)
            ys[static_cast<std::size_t>(y * ky + j)] = juce::jmin(sh - 1, static_cast<int>((y + (j + 0.5) / ky) * sh / height));
    const int count = kx * ky;
    for (int y = 0; y < height; ++y) {
        auto* line = reinterpret_cast<juce::PixelARGB*>(dst.getLinePointer(y));
        for (int x = 0; x < width; ++x) {
            int a = 0, r = 0, g = 0, b = 0;
            for (int j = 0; j < ky; ++j) {
                const auto* row = src.getLinePointer(ys[static_cast<std::size_t>(y * ky + j)]);
                for (int i = 0; i < kx; ++i) {
                    const auto* p = reinterpret_cast<const Pixel*>(row + xs[static_cast<std::size_t>(x * kx + i)] * src.pixelStride);
                    a += p->getAlpha();
                    r += p->getRed();
                    g += p->getGreen();
                    b += p->getBlue();
                }
            }
            line[x].setARGB(static_cast<juce::uint8>(a / count), static_cast<juce::uint8>(r / count),
                            static_cast<juce::uint8>(g / count), static_cast<juce::uint8>(b / count));
        }
    }
    return out;
}

} // namespace

CameraPreview::CameraPreview(std::function<CameraPreviewState()> query) : query_(std::move(query))
{
    setTooltip("What EZM Camera sends to the apps now");
}

juce::Image CameraPreview::downscale(const juce::Image& source, int width, int height)
{
    if (!source.isValid() || width <= 0 || height <= 0) return {};
    const juce::Image::BitmapData src(source, juce::Image::BitmapData::readOnly);
    switch (source.getFormat()) {
    case juce::Image::ARGB: return downscaleFrom<juce::PixelARGB>(src, source.getWidth(), source.getHeight(), width, height);
    case juce::Image::RGB: return downscaleFrom<juce::PixelRGB>(src, source.getWidth(), source.getHeight(), width, height);
    case juce::Image::SingleChannel:
    case juce::Image::UnknownFormat: break;
    }
    return {};
}

void CameraPreview::refresh()
{
    if (!query_) return;
    auto next = query_();
    const auto area = videoArea();
    // Physical pixels: the monitor's scale (e.g. 1.5 at 150 %) times any transforms.
    float scale = juce::Component::getApproximateScaleFactorForComponent(this);
    if (auto* peer = getPeer()) scale *= static_cast<float>(peer->getPlatformScaleFactor());
    const int w = juce::jmax(1, juce::roundToInt(static_cast<float>(area.getWidth()) * scale));
    const int h = juce::jmax(1, juce::roundToInt(static_cast<float>(area.getHeight()) * scale));
    const bool idle = next.on && !next.frame.isValid();
    const bool sizeChanged = scaled_.isNull() || scaled_.getWidth() != w || scaled_.getHeight() != h;
    bool repaintVideo = next.on != state_.on;
    if (!next.on) {
        scaled_ = {};
    } else if (sizeChanged || idle != scaledIdle_ || (!idle && next.serial != scaledSerial_)) {
        scaled_ = idle ? idleFrame(w, h) : downscale(next.frame, w, h);
        scaledIdle_ = idle;
        scaledSerial_ = next.serial;
        repaintVideo = true;
    }
    const bool repaintLabel = repaintVideo || next.label != state_.label;
    state_ = std::move(next);
    state_.frame = {}; // keep only the scaled copy
    if (repaintVideo) repaint();
    else if (repaintLabel) repaint(labelArea());
}

void CameraPreview::updateTimer()
{
    // Runs while visible in a window; the ticks skip the work while it is not on screen
    // (e.g. minimised, which changes no visibility here).
    if (isVisible() && getParentComponent() != nullptr) {
        if (!isTimerRunning()) startTimerHz(kRateHz);
        timerCallback();
    } else {
        stopTimer();
    }
}

void CameraPreview::timerCallback()
{
    if (isShowing() && !getBounds().isEmpty()) refresh();
}

void CameraPreview::visibilityChanged() { updateTimer(); }
void CameraPreview::parentHierarchyChanged() { updateTimer(); }

void CameraPreview::resized()
{
    scaled_ = {}; // rebuilt at the new size
    if (isShowing()) refresh();
}

juce::Rectangle<int> CameraPreview::videoArea() const
{
    const int w = getWidth();
    return { 0, 0, w, juce::jmin(getHeight() - kLabelHeight, w * 9 / 16) };
}

juce::Rectangle<int> CameraPreview::labelArea() const { return getLocalBounds().withTop(videoArea().getBottom()); }

juce::Rectangle<int> CameraPreview::closeArea() const
{
    return videoArea().removeFromTop(22).removeFromRight(22).reduced(3);
}

void CameraPreview::paint(juce::Graphics& g)
{
    const auto video = videoArea();
    if (state_.on && scaled_.isValid()) {
        g.drawImage(scaled_, video.toFloat(), juce::RectanglePlacement::stretchToFit);
    } else {
        g.setColour(theme::well);
        g.fillRect(video);
        auto text = video.reduced(8);
        g.setColour(theme::textMuted);
        g.setFont(juce::FontOptions(13.0f));
        g.drawText(state_.on ? juce::String() : juce::String("EZM Camera off"),
                   text.withTrimmedBottom(text.getHeight() / 2).withTrimmedBottom(2), juce::Justification::centredBottom);
        g.setColour(theme::textDim.brighter(0.25f));
        g.setFont(juce::FontOptions(11.5f));
        g.drawFittedText(state_.on ? juce::String() : juce::String("Camera menu: Enable EZM Camera"),
                         text.withTrimmedTop(text.getHeight() / 2 + 2), juce::Justification::centredTop, 2);
    }
    g.setColour(theme::border);
    g.drawRect(video, 1);

    // Hide button: a small x, clearer under the mouse.
    const auto x = closeArea().toFloat();
    g.setColour(theme::background.withAlpha(hoverClose_ ? 0.85f : 0.55f));
    g.fillRoundedRectangle(x, 3.0f);
    g.setColour(hoverClose_ ? theme::text : theme::textMuted);
    const auto cross = x.reduced(4.5f);
    g.drawLine({ cross.getTopLeft(), cross.getBottomRight() }, 1.4f);
    g.drawLine({ cross.getBottomLeft(), cross.getTopRight() }, 1.4f);

    auto line = labelArea().withTrimmedTop(4);
    const auto dot = line.removeFromLeft(10).toFloat().withSizeKeepingCentre(6.0f, 6.0f);
    g.setColour(state_.on ? theme::accent : theme::textDim);
    g.fillEllipse(dot);
    line.removeFromLeft(4);
    g.setColour(theme::textMuted);
    g.setFont(juce::FontOptions(12.0f));
    g.drawText(state_.label, line, juce::Justification::centredLeft, true);
}

void CameraPreview::mouseMove(const juce::MouseEvent& e)
{
    const bool over = closeArea().contains(e.getPosition());
    if (over == hoverClose_) return;
    hoverClose_ = over;
    repaint(closeArea());
}

void CameraPreview::mouseExit(const juce::MouseEvent&)
{
    if (!hoverClose_) return;
    hoverClose_ = false;
    repaint(closeArea());
}

void CameraPreview::mouseDown(const juce::MouseEvent& e)
{
    if (closeArea().contains(e.getPosition()) && onClose) onClose();
}
