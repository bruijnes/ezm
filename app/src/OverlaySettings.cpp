// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#include "OverlaySettings.h"

#include "CameraPreview.h"
#include "VirtualCamera.h"

#include <EzmTheme.h>
#include <ezm/CameraFrame.h>
#include <juce_gui_extra/juce_gui_extra.h>

#include <cmath>
#include <utility>

namespace theme = ezm::theme;

namespace {

// The key colour box's items.
enum PresetId
{
    kGreenId = 1,
    kBlueId,
    kMagentaId,
    kCustomId,
    kNoneId, // no keying: the image's own transparency (a PNG with alpha)
};

void setUpLabel(juce::Label& label, const juce::String& text, bool muted = true)
{
    label.setText(text, juce::dontSendNotification);
    label.setColour(juce::Label::textColourId, muted ? theme::textMuted : theme::text);
    label.setFont(juce::FontOptions(13.0f));
}

// Similarity, smoothness and spill on OBS's scale (1..1000), opacity in percent.
void setUpSlider(juce::Slider& slider, double max, const juce::String& suffix)
{
    slider.setSliderStyle(juce::Slider::LinearHorizontal);
    slider.setTextBoxStyle(juce::Slider::TextBoxRight, false, 64, 22);
    slider.setRange(0.0, max, 1.0);
    slider.setTextValueSuffix(suffix);
}

int presetFor(juce::Colour c)
{
    const auto rgb = c.withAlpha(1.0f);
    if (rgb == overlay::kGreen) return kGreenId;
    if (rgb == overlay::kBlue) return kBlueId;
    if (rgb == overlay::kMagenta) return kMagentaId;
    return kCustomId;
}

// A colour picker that reports each change.
class ColourPicker final : public juce::ColourSelector, private juce::ChangeListener
{
public:
    ColourPicker(juce::Colour initial, std::function<void(juce::Colour)> changed)
        : juce::ColourSelector(juce::ColourSelector::showColourAtTop | juce::ColourSelector::editableColour
                               | juce::ColourSelector::showSliders | juce::ColourSelector::showColourspace),
          changed_(std::move(changed))
    {
        setCurrentColour(initial, juce::dontSendNotification);
        addChangeListener(this);
        setSize(300, 320);
    }
    ~ColourPicker() override { removeChangeListener(this); }

private:
    void changeListenerCallback(juce::ChangeBroadcaster*) override { changed_(getCurrentColour().withAlpha(1.0f)); }
    std::function<void(juce::Colour)> changed_;
};

} // namespace

// The keyed overlay, small, over a checkerboard (or over what the camera shows under it);
// while picking, a click takes the overlay's colour there as the key colour.
class OverlaySettings::Preview final : public juce::Component
{
public:
    explicit Preview(OverlaySettings& owner) : owner_(owner) {}

    void setPicking(bool on)
    {
        picking_ = on;
        setMouseCursor(on ? juce::MouseCursor::CrosshairCursor : juce::MouseCursor::NormalCursor);
    }
    bool picking() const noexcept { return picking_; }

    // Scales the images again when they changed (the overlay is keyed anew on every change,
    // the camera's serial changes with what it shows).
    void refresh()
    {
        auto& camera = owner_.camera_;
        const bool over = owner_.overCamera_.getToggleState();
        const auto keyed = camera.overlaySerial();
        const auto serial = over ? camera.shownSerial() : 0;
        if (keyed == keyedSerial_ && serial == serial_ && over == over_ && getWidth() == width_) return;
        keyedSerial_ = keyed;
        serial_ = serial;
        over_ = over;
        width_ = getWidth();
        const auto area = videoArea();
        overlay_ = CameraPreview::downscale(camera.overlayKeyed(), area.getWidth(), area.getHeight());
        under_ = over ? CameraPreview::downscale(camera.underlayFrame(), area.getWidth(), area.getHeight()) : juce::Image();
        repaint();
    }

    void paint(juce::Graphics& g) override
    {
        const auto area = videoArea();
        g.setColour(theme::well);
        g.fillRect(getLocalBounds());
        if (under_.isValid()) {
            g.drawImageAt(under_, area.getX(), area.getY());
        } else if (over_) { // the camera shows its idle frame
            g.setColour(juce::Colours::black);
            g.fillRect(area);
        } else {
            g.setColour(juce::Colour(0xff3a3d42));
            g.fillRect(area);
            g.setColour(juce::Colour(0xff55585e));
            const int cell = 10;
            for (int y = area.getY(), row = 0; y < area.getBottom(); y += cell, ++row)
                for (int x = area.getX() + (row % 2) * cell; x < area.getRight(); x += 2 * cell)
                    g.fillRect(juce::Rectangle<int>(x, y, cell, cell).getIntersection(area));
        }
        if (overlay_.isValid()) g.drawImageAt(overlay_, area.getX(), area.getY());
        else {
            g.setColour(theme::textMuted);
            g.setFont(juce::FontOptions(13.0f));
            g.drawText(owner_.camera_.overlayImage() == juce::File() ? "No overlay chosen" : "Nothing left after keying", area,
                       juce::Justification::centred);
        }
        g.setColour(picking_ ? theme::accent : theme::border);
        g.drawRect(area.expanded(1), 1);
    }

    void mouseDown(const juce::MouseEvent& e) override
    {
        const auto area = videoArea();
        if (!picking_ || !area.contains(e.getPosition())) return;
        const auto p = e.getPosition() - area.getPosition();
        owner_.picked({ p.x * static_cast<int>(ezm::camera::kWidth) / area.getWidth(),
                        p.y * static_cast<int>(ezm::camera::kHeight) / area.getHeight() });
    }

private:
    juce::Rectangle<int> videoArea() const
    {
        // 16:9, centred.
        auto r = getLocalBounds().reduced(1);
        const int w = juce::jmin(r.getWidth(), r.getHeight() * 16 / 9);
        return r.withSizeKeepingCentre(w, w * 9 / 16);
    }

    OverlaySettings& owner_;
    bool picking_ = false, over_ = false;
    juce::uint64 keyedSerial_ = ~juce::uint64{ 0 }, serial_ = 0;
    int width_ = -1;
    juce::Image overlay_, under_;
};

OverlaySettings::OverlaySettings(CameraOutput& camera, bool embedded) : camera_(camera), preview_(std::make_unique<Preview>(*this))
{
    setUpLabel(fileLabel_, "Overlay");
    setUpLabel(file_, {}, false);
    setUpLabel(fitLabel_, "Scale");
    setUpLabel(colourLabel_, "Key colour");
    setUpLabel(similarityLabel_, "Similarity");
    setUpLabel(smoothnessLabel_, "Smoothness");
    setUpLabel(spillLabel_, "Spill");
    setUpLabel(opacityLabel_, "Opacity");
    setUpLabel(statusLabel_, "Status");
    setUpLabel(status_, {}, false);
    setUpLabel(hint_, "A PNG, JPG, BMP or animated GIF on a green, blue or magenta background. Similarity, smoothness "
                      "and spill are on the same scale as OBS's chroma key. Mirror applies to the overlay too.");
    hint_.setFont(juce::FontOptions(12.0f));
    hint_.setJustificationType(juce::Justification::topLeft);
    file_.setMinimumHorizontalScale(0.7f);
    for (auto* l : { &fileLabel_, &file_, &fitLabel_, &colourLabel_, &similarityLabel_, &smoothnessLabel_, &spillLabel_, &opacityLabel_,
                     &statusLabel_, &status_, &hint_ })
        addAndMakeVisible(*l);

    on_.setToggleState(camera_.overlayOn(), juce::dontSendNotification);
    on_.onClick = [this] {
        camera_.setOverlayOn(on_.getToggleState());
        timerCallback();
    };
    addAndMakeVisible(on_);
    webcamOnly_.setToggleState(camera_.overlayWebcamOnly(), juce::dontSendNotification);
    webcamOnly_.onClick = [this] {
        camera_.setOverlayWebcamOnly(webcamOnly_.getToggleState());
        timerCallback();
    };
    addAndMakeVisible(webcamOnly_);

    choose_.onClick = [this] { chooseFile(); };
    clear_.onClick = [this] {
        camera_.setOverlayImage({});
        showFile();
        timerCallback();
    };
    close_.onClick = [this] {
        if (auto* dialog = findParentComponentOfClass<juce::DialogWindow>()) dialog->exitModalState(0);
    };
    for (auto* b : { &choose_, &clear_, &close_ }) addAndMakeVisible(*b);

    fit_.addItem("Fit (the whole overlay)", 1);
    fit_.addItem("Fill (crop the edges)", 2);
    fit_.setSelectedId(camera_.overlayFit() == VirtualCamera::Fit::Fill ? 2 : 1, juce::dontSendNotification);
    fit_.onChange = [this] { camera_.setOverlayFit(fit_.getSelectedId() == 2 ? VirtualCamera::Fit::Fill : VirtualCamera::Fit::Fit); };
    addAndMakeVisible(fit_);

    preset_.addItem("Green", kGreenId);
    preset_.addItem("Blue", kBlueId);
    preset_.addItem("Magenta", kMagentaId);
    preset_.addItem("Custom", kCustomId);
    preset_.addSeparator();
    preset_.addItem("None (the PNG's own transparency)", kNoneId);
    preset_.onChange = [this] {
        switch (preset_.getSelectedId()) {
        case kGreenId: setColour(overlay::kGreen); break;
        case kBlueId: setColour(overlay::kBlue); break;
        case kMagentaId: setColour(overlay::kMagenta); break;
        case kNoneId: setKeyed(false); break;
        default: chooseColour(); break;
        }
    };
    addAndMakeVisible(preset_);
    swatch_.setTooltip("Choose any key colour");
    swatch_.onClick = [this] { chooseColour(); };
    addAndMakeVisible(swatch_);
    pick_.setTooltip("Click in the preview to take the overlay's colour there as the key colour");
    pick_.setClickingTogglesState(true);
    pick_.onClick = [this] { preview_->setPicking(pick_.getToggleState()); };
    addAndMakeVisible(pick_);

    setUpSlider(similarity_, 1000, {});
    setUpSlider(smoothness_, 1000, {});
    setUpSlider(spill_, 1000, {});
    setUpSlider(opacity_, 100, " %");
    similarity_.setTooltip("How close to the key colour a pixel must be to become transparent");
    smoothness_.setTooltip("The soft edge between transparent and opaque");
    spill_.setTooltip("Takes the key colour's tint off edges and reflections");
    for (auto* s : { &similarity_, &smoothness_, &spill_, &opacity_ }) {
        // While dragging: keyed at once, the settings file written when it is let go.
        s->onValueChange = [this, s] { applyKey(!s->isMouseButtonDown()); };
        s->onDragEnd = [this] { applyKey(true); };
        addAndMakeVisible(*s);
    }

    overCamera_.onClick = [this] { preview_->refresh(); };
    addAndMakeVisible(overCamera_);
    addAndMakeVisible(*preview_);

    showFile();
    showKey();
    close_.setVisible(!embedded);
    setSize(560, 718);
    timerCallback();
    startTimer(100);
}

OverlaySettings::~OverlaySettings() { stopTimer(); }

void OverlaySettings::chooseFile()
{
    chooser_ = std::make_unique<juce::FileChooser>("Overlay for EZM Camera", camera_.overlayImage(), "*.png;*.jpg;*.jpeg;*.bmp;*.gif");
    chooser_->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
                          [weak = juce::Component::SafePointer<OverlaySettings>(this)](const juce::FileChooser& chooser) {
                              const auto file = chooser.getResult();
                              if (weak == nullptr || file == juce::File()) return;
                              if (const auto error = weak->camera_.setOverlayImage(file); error.isNotEmpty())
                                  juce::AlertWindow::showMessageBoxAsync(juce::MessageBoxIconType::WarningIcon, "EZM Camera", error);
                              weak->showFile();
                              weak->timerCallback();
                          });
}

void OverlaySettings::showFile()
{
    const auto& file = camera_.overlayImage();
    file_.setText(file == juce::File() ? juce::String("(none)") : file.getFileName(), juce::dontSendNotification);
    file_.setColour(juce::Label::textColourId, file == juce::File() ? theme::textMuted : theme::text);
    file_.setTooltip(file.getFullPathName());
    clear_.setEnabled(file != juce::File());
}

void OverlaySettings::showKey()
{
    const auto& key = camera_.overlayKey();
    preset_.setSelectedId(key.keyed ? presetFor(key.colour) : kNoneId, juce::dontSendNotification);
    // Without keying only the opacity applies.
    for (auto* c : std::initializer_list<juce::Component*>{ &swatch_, &pick_, &similarity_, &smoothness_, &spill_ })
        c->setEnabled(key.keyed);
    swatch_.setColour(juce::TextButton::buttonColourId, key.colour);
    swatch_.setButtonText("#" + overlay::colourToString(key.colour));
    swatch_.setColour(juce::TextButton::textColourOffId, key.colour.getPerceivedBrightness() > 0.5f ? juce::Colours::black : juce::Colours::white);
    similarity_.setValue(std::round(key.similarity * 1000.0f), juce::dontSendNotification);
    smoothness_.setValue(std::round(key.smoothness * 1000.0f), juce::dontSendNotification);
    spill_.setValue(std::round(key.spill * 1000.0f), juce::dontSendNotification);
    opacity_.setValue(std::round(key.opacity * 100.0f), juce::dontSendNotification);
}

void OverlaySettings::applyKey(bool save)
{
    auto key = camera_.overlayKey();
    key.similarity = static_cast<float>(similarity_.getValue() / 1000.0);
    key.smoothness = static_cast<float>(smoothness_.getValue() / 1000.0);
    key.spill = static_cast<float>(spill_.getValue() / 1000.0);
    key.opacity = static_cast<float>(opacity_.getValue() / 100.0);
    camera_.setOverlayKey(key, save);
    preview_->refresh();
}

void OverlaySettings::setColour(juce::Colour colour)
{
    auto key = camera_.overlayKey();
    key.keyed = true;
    key.colour = colour.withAlpha(1.0f);
    camera_.setOverlayKey(key);
    showKey();
    preview_->refresh();
}

void OverlaySettings::setKeyed(bool keyed)
{
    auto key = camera_.overlayKey();
    key.keyed = keyed;
    camera_.setOverlayKey(key);
    showKey();
    preview_->refresh();
}

void OverlaySettings::chooseColour()
{
    auto picker = std::make_unique<ColourPicker>(camera_.overlayKey().colour, [weak = juce::Component::SafePointer<OverlaySettings>(this)](juce::Colour c) {
        if (weak != nullptr) weak->setColour(c);
    });
    juce::CallOutBox::launchAsynchronously(std::unique_ptr<juce::Component>(std::move(picker)), swatch_.getScreenBounds(), nullptr);
}

void OverlaySettings::picked(juce::Point<int> p)
{
    const auto& frame = camera_.overlayFrame();
    pick_.setToggleState(false, juce::dontSendNotification);
    preview_->setPicking(false);
    if (!frame.isValid() || !frame.getBounds().contains(p)) return;
    // The average of a few pixels around it (JPEG noise, dithered GIFs), unpremultiplied.
    float r = 0, g = 0, b = 0, weight = 0;
    for (int dy = -2; dy <= 2; ++dy)
        for (int dx = -2; dx <= 2; ++dx) {
            const auto q = p.translated(dx, dy);
            if (!frame.getBounds().contains(q)) continue;
            const auto c = frame.getPixelAt(q.x, q.y);
            const float a = c.getFloatAlpha();
            r += c.getFloatRed() * a;
            g += c.getFloatGreen() * a;
            b += c.getFloatBlue() * a;
            weight += a;
        }
    if (weight <= 0.01f) return; // transparent there: nothing to key
    setColour(juce::Colour::fromFloatRGBA(r / weight, g / weight, b / weight, 1.0f));
}

void OverlaySettings::timerCallback()
{
    juce::String text;
    juce::Colour colour = theme::text;
    if (!camera_.overlayOn()) {
        text = "Off";
        colour = theme::textMuted;
    } else if (camera_.overlayImage() == juce::File()) {
        text = "No overlay chosen";
        colour = theme::warn;
    } else if (camera_.overlayKeyed().isNull()) {
        text = "Everything is keyed away: check the key colour and the similarity";
        colour = theme::warn;
    } else if (camera_.enabled() && !camera_.showingOverlay()) {
        text = "On, waiting: shows when a webcam is on air";
    } else {
        const auto frames = camera_.overlayAnimationFrames();
        text = frames > 0 ? "Showing (animated GIF, " + juce::String(static_cast<int>(frames)) + " frames)" : juce::String("Showing");
        colour = theme::accent;
    }
    if (camera_.overlayOn() && !camera_.enabled()) text << " (EZM Camera is off)";
    status_.setText(text, juce::dontSendNotification);
    status_.setColour(juce::Label::textColourId, colour);
    if (on_.getToggleState() != camera_.overlayOn()) on_.setToggleState(camera_.overlayOn(), juce::dontSendNotification); // (the menu)
    if (webcamOnly_.getToggleState() != camera_.overlayWebcamOnly())
        webcamOnly_.setToggleState(camera_.overlayWebcamOnly(), juce::dontSendNotification);
    preview_->refresh();
}

void OverlaySettings::paint(juce::Graphics& g) { g.fillAll(theme::background); }

void OverlaySettings::resized()
{
    auto area = getLocalBounds().reduced(16, 14);
    const int labelWidth = 96, rowHeight = 26, gap = 8;
    auto row = [&] {
        auto r = area.removeFromTop(rowHeight);
        area.removeFromTop(gap);
        return r;
    };
    auto r = row();
    r.removeFromLeft(labelWidth);
    on_.setBounds(r);
    r = row();
    r.removeFromLeft(labelWidth);
    webcamOnly_.setBounds(r);
    r = row();
    fileLabel_.setBounds(r.removeFromLeft(labelWidth));
    clear_.setBounds(r.removeFromRight(70));
    r.removeFromRight(6);
    choose_.setBounds(r.removeFromRight(90));
    r.removeFromRight(8);
    file_.setBounds(r);
    r = row();
    fitLabel_.setBounds(r.removeFromLeft(labelWidth));
    fit_.setBounds(r.removeFromLeft(200));
    r = row();
    colourLabel_.setBounds(r.removeFromLeft(labelWidth));
    preset_.setBounds(r.removeFromLeft(120));
    r.removeFromLeft(8);
    swatch_.setBounds(r.removeFromLeft(90));
    r.removeFromLeft(8);
    pick_.setBounds(r.removeFromLeft(60));
    for (auto [label, slider] : { std::pair{ &similarityLabel_, &similarity_ }, std::pair{ &smoothnessLabel_, &smoothness_ },
                                  std::pair{ &spillLabel_, &spill_ }, std::pair{ &opacityLabel_, &opacity_ } }) {
        r = row();
        label->setBounds(r.removeFromLeft(labelWidth));
        slider->setBounds(r);
    }
    r = row();
    r.removeFromLeft(labelWidth);
    overCamera_.setBounds(r);
    const int previewWidth = area.getWidth() - labelWidth;
    auto p = area.removeFromTop(previewWidth * 9 / 16 + 2);
    p.removeFromLeft(labelWidth);
    preview_->setBounds(p);
    area.removeFromTop(gap);
    r = area.removeFromTop(20);
    statusLabel_.setBounds(r.removeFromLeft(labelWidth));
    status_.setBounds(r);
    area.removeFromTop(6);
    hint_.setBounds(area.removeFromTop(32));
    auto buttons = getLocalBounds().reduced(16, 12).removeFromBottom(28);
    close_.setBounds(buttons.removeFromRight(90));
}
