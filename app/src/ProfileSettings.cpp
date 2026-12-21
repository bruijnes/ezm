// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#include "ProfileSettings.h"

#include "AwaySettings.h"
#include "OverlaySettings.h"
#include "TickerSettings.h"
#include "VirtualCamera.h"

#include <EzmTheme.h>

#include <algorithm>
#include <array>
#include <memory>

namespace theme = ezm::theme;

namespace {

void setUpLabel(juce::Label& label, const juce::String& text, bool muted = true)
{
    label.setText(text, juce::dontSendNotification);
    label.setColour(juce::Label::textColourId, muted ? theme::textMuted : theme::text);
    label.setFont(juce::FontOptions(13.0f));
}

// The kind box's ids (the secondary's has None too).
enum KindId
{
    kNoneId = 1,
    kImageId,
    kBrowserId,
    kWebcamId,
};

int idFor(VirtualCamera::Source kind)
{
    using VirtualCamera::Source;
    return kind == Source::Browser ? kBrowserId : kind == Source::Webcam ? kWebcamId : kImageId;
}

} // namespace

// The Picture tab: the two sources (what each is: an image, browser video with an image
// while no video comes, or a webcam): the first is what the profile starts with, the second
// an optional other one (an image there gets a button of its own under the preview; a
// webcam there keeps its format); the transition, fit and mirror.
class ProfileSettings::PicturePage final : public juce::Component, private juce::Timer
{
public:
    PicturePage(CameraOutput& camera, std::function<void()> slotsChanged) : camera_(camera), slotsChanged_(std::move(slotsChanged))
    {
        for (int i = 0; i < 2; ++i) {
            auto& row = rows_[static_cast<std::size_t>(i)];
            setUpLabel(row.label, i == 0 ? "Starts with" : "Second source");
            setUpLabel(row.file, {}, false);
            row.file.setMinimumHorizontalScale(0.7f);
            if (i == 1) row.kind.addItem("None", kNoneId);
            row.kind.addItem("Image", kImageId);
            row.kind.addItem("Browser video", kBrowserId);
            row.kind.addItem("Webcam", kWebcamId);
            row.kind.onChange = [this, i] { kindChosen(i); };
            row.choose.setButtonText("Choose...");
            row.choose.onClick = [this, i] { chooseImage(i); };
            row.webcam.onChange = [this, i] { webcamChosen(i); };
            row.webcam.setTextWhenNoChoicesAvailable("(no webcam found)");
            for (juce::Component* c : { static_cast<juce::Component*>(&row.label), static_cast<juce::Component*>(&row.kind),
                                        static_cast<juce::Component*>(&row.file), static_cast<juce::Component*>(&row.choose),
                                        static_cast<juce::Component*>(&row.webcam) })
                addAndMakeVisible(*c);
        }
        setUpLabel(transitionLabel_, "Transition");
        for (const int ms : transition::kChoicesMs)
            transition_.addItem(ms == 0 ? juce::String("Cut") : juce::String(ms / 1000.0) + " s", ms + 1);
        transition_.onChange = [this] { camera_.setTransitionMs(transition_.getSelectedId() - 1); };
        setUpLabel(fitLabel_, "Picture");
        fit_.addItem("Fill (crop the edges)", 1);
        fit_.addItem("Fit (black bars)", 2);
        fit_.onChange = [this] { camera_.setFit(fit_.getSelectedId() == 2 ? VirtualCamera::Fit::Fit : VirtualCamera::Fit::Fill); };
        mirror_.onClick = [this] { camera_.setMirror(mirror_.getToggleState()); };
        setUpLabel(hint_, "The profile starts with the first source. The buttons under the preview (Ctrl+1..9, Away Ctrl+0) put "
                          "any image here, the browser or any connected webcam on air, fading over the transition time; "
                          "Ctrl+Shift+1..9 choose a profile. A webcam's format: right-click its button.");
        hint_.setFont(juce::FontOptions(12.0f));
        hint_.setJustificationType(juce::Justification::topLeft);
        for (auto* c : std::initializer_list<juce::Component*>{ &transitionLabel_, &transition_, &fitLabel_, &fit_, &mirror_, &hint_ })
            addAndMakeVisible(*c);
        camera_.listWebcamsInBackground();
        setSize(560, 330);
        timerCallback();
        startTimer(500);
    }

    void paint(juce::Graphics& g) override { g.fillAll(theme::background); }

    void resized() override
    {
        auto area = getLocalBounds().reduced(16, 14);
        const int labelWidth = 96, rowHeight = 26, gap = 8;
        auto row = [&] {
            auto r = area.removeFromTop(rowHeight);
            area.removeFromTop(gap);
            return r;
        };
        for (auto& slot : rows_) {
            auto r = row();
            slot.label.setBounds(r.removeFromLeft(labelWidth));
            slot.kind.setBounds(r.removeFromLeft(140));
            r.removeFromLeft(8);
            const bool webcam = slot.kind.getSelectedId() == kWebcamId;
            slot.webcam.setVisible(webcam);
            slot.file.setVisible(!webcam && slot.kind.getSelectedId() > kNoneId);
            slot.choose.setVisible(slot.file.isVisible());
            slot.webcam.setBounds(r);
            slot.choose.setBounds(r.removeFromRight(90));
            r.removeFromRight(6);
            slot.file.setBounds(r);
        }
        area.removeFromTop(6);
        auto r = row();
        transitionLabel_.setBounds(r.removeFromLeft(labelWidth));
        transition_.setBounds(r.removeFromLeft(140));
        r = row();
        fitLabel_.setBounds(r.removeFromLeft(labelWidth));
        fit_.setBounds(r.removeFromLeft(180));
        r.removeFromLeft(12);
        mirror_.setBounds(r);
        area.removeFromTop(4);
        hint_.setBounds(area.removeFromTop(48));
    }

private:
    struct Row
    {
        juce::Label label, file;
        juce::ComboBox kind, webcam;
        juce::TextButton choose;
        std::vector<webcam::Device> devices; // webcam's items
    };

    bool present(int slot) const { return slot == 0 || camera_.hasSecondary(); }
    camprofile::SourceSpec specFor(int slot) const { return present(slot) ? camera_.slot(slot) : camprofile::SourceSpec(); }

    void apply(int slot, const camprofile::SourceSpec& spec)
    {
        if (const auto error = camera_.setSlot(slot, spec); error.isNotEmpty())
            juce::AlertWindow::showMessageBoxAsync(juce::MessageBoxIconType::WarningIcon, "EZM Camera", error);
        changed();
    }

    void changed()
    {
        if (slotsChanged_) slotsChanged_();
        timerCallback();
    }

    void kindChosen(int slot)
    {
        using VirtualCamera::Source;
        const int id = rows_[static_cast<std::size_t>(slot)].kind.getSelectedId();
        if (id == kNoneId) {
            camera_.clearSecondary();
            changed();
            return;
        }
        auto spec = specFor(slot);
        spec.kind = id == kBrowserId ? Source::Browser : id == kWebcamId ? Source::Webcam : Source::Image;
        if (spec.kind == Source::Image && spec.image == juce::File()) { // first the image
            chooseImage(slot);
            return;
        }
        if (spec.kind == Source::Webcam && spec.webcam.name.isEmpty() && spec.webcam.link.isEmpty()) {
            const auto devices = camera_.webcamDevices();
            if (!devices.empty()) spec.webcam = devices.front();
        }
        apply(slot, spec);
        resized();
    }

    void webcamChosen(int slot)
    {
        auto& row = rows_[static_cast<std::size_t>(slot)];
        const int index = row.webcam.getSelectedId() - 1;
        if (index < 0 || index >= static_cast<int>(row.devices.size())) return;
        auto spec = specFor(slot);
        const auto& device = row.devices[static_cast<std::size_t>(index)];
        if (spec.webcam.link == device.link && spec.kind == VirtualCamera::Source::Webcam) return;
        spec.kind = VirtualCamera::Source::Webcam;
        spec.webcam = device;
        spec.webcamFormat.clear(); // another device: Auto
        apply(slot, spec);
    }

    void chooseImage(int slot)
    {
        const int id = rows_[static_cast<std::size_t>(slot)].kind.getSelectedId();
        chooser_ = std::make_unique<juce::FileChooser>("Image for EZM Camera", specFor(slot).image, "*.png;*.jpg;*.jpeg;*.bmp;*.gif");
        chooser_->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
                              [weak = juce::Component::SafePointer<PicturePage>(this), slot, id](const juce::FileChooser& chooser) {
                                  if (weak == nullptr) return;
                                  const auto file = chooser.getResult();
                                  if (file == juce::File()) {
                                      weak->timerCallback(); // (back to what it is)
                                      return;
                                  }
                                  auto spec = weak->specFor(slot);
                                  spec.kind = id == kBrowserId ? VirtualCamera::Source::Browser : VirtualCamera::Source::Image;
                                  spec.image = file;
                                  weak->apply(slot, spec);
                                  weak->resized();
                              });
    }

    // Shows the camera's state (also changes made in the menu or under the preview).
    void timerCallback() override
    {
        bool layout = false;
        for (int i = 0; i < 2; ++i) {
            auto& row = rows_[static_cast<std::size_t>(i)];
            const auto spec = specFor(i);
            const int id = present(i) ? idFor(spec.kind) : kNoneId;
            if (row.kind.getSelectedId() != id) {
                row.kind.setSelectedId(id, juce::dontSendNotification);
                layout = true;
            }
            const bool browser = spec.kind == VirtualCamera::Source::Browser;
            const auto fileText = spec.image != juce::File() ? (browser ? "While no video: " : "") + spec.image.getFileName()
                                                             : juce::String(browser ? "(no image while no video)" : "(no image chosen)");
            row.file.setText(fileText, juce::dontSendNotification);
            row.file.setColour(juce::Label::textColourId, spec.image != juce::File() ? theme::text : theme::textMuted);
            row.file.setTooltip(spec.image.getFullPathName());
            // The webcams as last listed, the chosen one too when it is not connected.
            auto devices = camera_.listedWebcams();
            int chosen = -1;
            if (present(i) && spec.kind == VirtualCamera::Source::Webcam && (spec.webcam.name.isNotEmpty() || spec.webcam.link.isNotEmpty())) {
                chosen = webcam::find(devices, spec.webcam.link, spec.webcam.name);
                if (chosen < 0) {
                    devices.push_back(spec.webcam);
                    chosen = static_cast<int>(devices.size()) - 1;
                }
            }
            const bool same = devices.size() == row.devices.size()
                              && std::equal(devices.begin(), devices.end(), row.devices.begin(),
                                            [](const webcam::Device& a, const webcam::Device& b) { return a.link == b.link && a.name == b.name; });
            if (!same) {
                row.devices = devices;
                row.webcam.clear(juce::dontSendNotification);
                for (int d = 0; d < static_cast<int>(devices.size()); ++d) row.webcam.addItem(devices[static_cast<std::size_t>(d)].name, d + 1);
            }
            if (row.webcam.getSelectedId() != chosen + 1) row.webcam.setSelectedId(chosen + 1, juce::dontSendNotification);
        }
        transition_.setSelectedId(camera_.transitionMs() + 1, juce::dontSendNotification);
        fit_.setSelectedId(camera_.fit() == VirtualCamera::Fit::Fit ? 2 : 1, juce::dontSendNotification);
        mirror_.setToggleState(camera_.mirror(), juce::dontSendNotification);
        if (layout) resized();
    }

    CameraOutput& camera_;
    std::function<void()> slotsChanged_;
    std::array<Row, 2> rows_;
    juce::Label transitionLabel_, fitLabel_, hint_;
    juce::ComboBox transition_, fit_;
    juce::ToggleButton mirror_{ "Mirror (flip left-right)" };
    std::unique_ptr<juce::FileChooser> chooser_;
};

ProfileSettings::ProfileSettings(CameraOutput& camera, camprofile::Store& profiles) : camera_(camera), profiles_(profiles)
{
    setUpLabel(nameLabel_, "Profile");
    setUpLabel(hint_, {});
    hint_.setFont(juce::FontOptions(12.0f));
    addAndMakeVisible(nameLabel_);
    addAndMakeVisible(hint_);
    name_.onReturnKey = [this] { rename(); };
    name_.onFocusLost = [this] { rename(); };
    addAndMakeVisible(name_);
    close_.onClick = [this] {
        if (auto* dialog = findParentComponentOfClass<juce::DialogWindow>()) dialog->exitModalState(0);
    };
    addAndMakeVisible(close_);
    tabs_.setTabBarDepth(28);
    tabs_.setOutline(0);
    tabs_.setColour(juce::TabbedComponent::backgroundColourId, theme::background);
    addAndMakeVisible(tabs_);
    build();
    const auto screen = juce::Desktop::getInstance().getDisplays().getPrimaryDisplay();
    const int maxHeight = screen != nullptr ? screen->userArea.getHeight() - 60 : kHeight;
    setSize(kWidth, juce::jmin(kHeight, maxHeight));
    startTimer(250);
}

ProfileSettings::~ProfileSettings() { stopTimer(); }

void ProfileSettings::build()
{
    // The pages anew (for the profile active now), on the same tab.
    const int tab = juce::jmax(0, tabs_.getCurrentTabIndex());
    tabs_.clearTabs();
    const auto page = [this](juce::Component* content) {
        auto* viewport = new juce::Viewport();
        viewport->setViewedComponent(content, true);
        viewport->setScrollBarsShown(true, false);
        return viewport;
    };
    tabs_.addTab("Picture", theme::background, page(new PicturePage(camera_, [this] {
                     if (onSlotsChanged) onSlotsChanged();
                 })),
                 true);
    tabs_.addTab("Away", theme::background, page(new AwaySettings(camera_, true)), true);
    tabs_.addTab("Overlay", theme::background, page(new OverlaySettings(camera_, true)), true);
    tabs_.addTab("Ticker", theme::background, page(new TickerSettings(camera_, true)), true);
    tabs_.setCurrentTabIndex(tab, false);
    shownId_ = profiles_.active().id;
    serial_ = profiles_.serial();
    name_.setText(profiles_.active().name, false);
    hint_.setText("Saved as " + profiles_.fileFor(profiles_.active().name).getFileName() + " in " + profiles_.folder().getFullPathName(),
                  juce::dontSendNotification);
    hint_.setTooltip(profiles_.folder().getFullPathName());
}

void ProfileSettings::rename()
{
    const auto name = name_.getText().trim();
    if (name == profiles_.active().name || !onRename) return;
    if (const auto error = onRename(name); error.isNotEmpty()) {
        name_.setText(profiles_.active().name, false);
        juce::AlertWindow::showMessageBoxAsync(juce::MessageBoxIconType::WarningIcon, "Camera profiles", error);
    }
    timerCallback();
}

void ProfileSettings::timerCallback()
{
    if (profiles_.serial() == serial_) return;
    if (profiles_.active().id != shownId_) { // another profile is active: show it
        build();
        resized();
        return;
    }
    serial_ = profiles_.serial(); // renamed
    if (!name_.hasKeyboardFocus(true)) name_.setText(profiles_.active().name, false);
    hint_.setText("Saved as " + profiles_.fileFor(profiles_.active().name).getFileName() + " in " + profiles_.folder().getFullPathName(),
                  juce::dontSendNotification);
}

void ProfileSettings::paint(juce::Graphics& g) { g.fillAll(theme::background); }

void ProfileSettings::resized()
{
    auto area = getLocalBounds().reduced(16, 12);
    auto r = area.removeFromTop(26);
    close_.setBounds(r.removeFromRight(90));
    nameLabel_.setBounds(r.removeFromLeft(96));
    name_.setBounds(r.removeFromLeft(260));
    area.removeFromTop(4);
    hint_.setBounds(area.removeFromTop(18));
    area.removeFromTop(6);
    tabs_.setBounds(getLocalBounds().withTop(area.getY()));
    // Each page as wide as the dialog (its own height; the viewport scrolls).
    for (int i = 0; i < tabs_.getNumTabs(); ++i)
        if (auto* viewport = dynamic_cast<juce::Viewport*>(tabs_.getTabContentComponent(i)))
            if (auto* content = viewport->getViewedComponent())
                content->setSize(tabs_.getWidth() - viewport->getScrollBarThickness(), content->getHeight());
}
