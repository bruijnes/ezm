// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#include "../Test.h"

#include "Away.h"
#include "CameraSwitch.h"
#include "CameraTransition.h"
#include "VirtualCamera.h"

#include <juce_gui_basics/juce_gui_basics.h>

#include <memory>

// What EZM Camera sends: Primary, Secondary or the away image (automatic or by hand, the
// Away button and Ctrl+3), and the fades between them.

namespace {

using camswitch::Action;
using transition::Fade;
using VirtualCamera::Source;

constexpr std::int64_t kMinute = 60'000;

camswitch::Facts twoImages()
{
    camswitch::Facts f;
    f.cameraOn = true;
    for (auto& s : f.slots) {
        s.kind = Source::Image;
        s.hasImage = true;
    }
    f.slots[0].label = "a.png";
    f.slots[1].label = "b.png";
    f.hasAwayImage = true;
    return f;
}

} // namespace

TEST_CASE("away fade: the automatic away fades in; input during the fade turns it around")
{
    // As CameraOutput runs them: each change of the away state starts a fade over the
    // profile's transition time, from the picture as it is.
    away::Detector d;
    const std::int64_t t0 = 1'000'000;
    d.setEnabled(true, t0);
    d.setTimeoutMinutes(1, t0);
    d.update(t0, 0);
    Fade fade;
    const int ms = 500;

    const std::int64_t gone = t0 + kMinute;
    CHECK(d.update(gone, kMinute)); // away now
    CHECK(d.away());
    CHECK(fade.start(gone, ms, true) == Fade::From::Shown); // from the source's own picture
    CHECK(fade.update(gone) == 0);
    CHECK(fade.update(gone + 250) == 128); // half way to the away image

    // A key press half way: back, from the mix as it shows (no jump), over the full time.
    CHECK(d.noteActivity(gone + 250));
    CHECK(!d.away());
    CHECK(fade.start(gone + 250, ms, true) == Fade::From::Mix);
    CHECK(fade.weight() == 0);
    CHECK(fade.update(gone + 500) == 128);
    CHECK(fade.update(gone + 750) == transition::kOne);
    CHECK(!fade.active());

    // A cut (transition 0) switches at once.
    CHECK(d.update(gone + 750 + kMinute, kMinute));
    CHECK(fade.start(gone + 750 + kMinute, 0, true) == Fade::From::Shown);
    CHECK(!fade.active());
}

TEST_CASE("away by hand: any source, input does not end it, only taking it off does")
{
    away::Detector d;
    const std::int64_t t0 = 5'000'000;
    d.setEnabled(false, t0);
    d.setImageSource(false, t0); // a webcam or browser video: never away by itself
    d.update(t0, 0);
    CHECK(!d.away());
    CHECK(d.setManual(true, t0 + 10));
    CHECK(d.away() && d.manual());
    CHECK(!d.noteActivity(t0 + 20)); // a key press: still away
    CHECK(!d.update(t0 + 30, 0));
    CHECK(d.away());
    CHECK(d.setManual(false, t0 + 40));
    CHECK(!d.away());

    // Over an automatic away: off by hand, the automatic one still holds until input.
    away::Detector a;
    a.setEnabled(true, t0);
    a.setTimeoutMinutes(1, t0);
    a.update(t0, 0);
    CHECK(a.update(t0 + kMinute, kMinute));
    CHECK(!a.setManual(true, t0 + kMinute)); // away already
    CHECK(!a.setManual(false, t0 + kMinute));
    CHECK(a.away());
    CHECK(a.noteActivity(t0 + kMinute + 1));
    CHECK(!a.away());
}

TEST_CASE("on air: the buttons light the one being sent; Away greyed without an image")
{
    auto f = twoImages();
    f.shown = 1;
    CHECK(camswitch::onAir(f) == camswitch::kSecondary);
    auto b = camswitch::describe(f);
    CHECK(!b[camswitch::kPrimary].lit && b[camswitch::kSecondary].lit && !b[camswitch::kAway].lit);
    CHECK(b[camswitch::kAway].usable && b[camswitch::kAway].label == "Away");
    CHECK(b[camswitch::kAway].tooltip.contains("Ctrl+3"));

    // The away image on air (during the fade to it too: the target is lit).
    f.away = true;
    CHECK(camswitch::onAir(f) == camswitch::kAway);
    b = camswitch::describe(f);
    CHECK(!b[camswitch::kPrimary].lit && !b[camswitch::kSecondary].lit && b[camswitch::kAway].lit);
    CHECK(b[camswitch::kSecondary].tooltip.contains("back on air"));
    CHECK(b[camswitch::kAway].tooltip.contains("nobody has used"));
    f.manualAway = true;
    CHECK(camswitch::describe(f)[camswitch::kAway].tooltip.contains("go back"));

    // No away image: greyed, says so (never lit: nothing to show).
    f = twoImages();
    f.hasAwayImage = false;
    b = camswitch::describe(f);
    CHECK(!b[camswitch::kAway].usable && !b[camswitch::kAway].lit);
    CHECK(b[camswitch::kAway].tooltip.contains("no away image chosen"));
    CHECK(b[camswitch::kPrimary].lit);
    f.cameraOn = false;
    CHECK(camswitch::describe(f)[camswitch::kAway].tooltip.contains("EZM Camera is off"));
}

TEST_CASE("on air: what Primary, Secondary and Away do in each state")
{
    // Primary on air.
    auto f = twoImages();
    CHECK(camswitch::clickAction(camswitch::kPrimary, f, true) == Action::None); // on air already: nothing
    CHECK(camswitch::clickAction(camswitch::kPrimary, f, false) == Action::None);
    CHECK(camswitch::clickAction(camswitch::kSecondary, f, true) == Action::Switch);
    CHECK(camswitch::clickAction(camswitch::kAway, f, true) == Action::AwayOn);
    CHECK(camswitch::clickAction(camswitch::kAway, f, false) == Action::AwayOn);

    // Away by hand on air (over the primary): Away again or either source goes back.
    f.away = f.manualAway = true;
    CHECK(camswitch::clickAction(camswitch::kAway, f, true) == Action::AwayOff);
    CHECK(camswitch::clickAction(camswitch::kPrimary, f, true) == Action::Switch); // back to the one under it
    CHECK(camswitch::clickAction(camswitch::kSecondary, f, false) == Action::Switch);

    // The automatic away on air: Away keeps it (by hand), a source goes back.
    f.manualAway = false;
    CHECK(camswitch::clickAction(camswitch::kAway, f, true) == Action::AwayOn);
    CHECK(camswitch::clickAction(camswitch::kPrimary, f, false) == Action::Switch);

    // The webcam on air offers the other devices; under the away image it goes back instead.
    f = twoImages();
    f.slots[0].kind = Source::Webcam;
    f.slots[0].webcamChosen = true;
    CHECK(camswitch::clickAction(camswitch::kPrimary, f, true) == Action::ChooseWebcam);
    f.away = f.manualAway = true;
    CHECK(camswitch::clickAction(camswitch::kPrimary, f, true) == Action::Switch);

    // No away image: its settings, to choose one.
    f.hasAwayImage = f.away = f.manualAway = false;
    CHECK(camswitch::clickAction(camswitch::kAway, f, true) == Action::ChooseAway);
    CHECK(camswitch::clickAction(camswitch::kAway, f, false) == Action::ChooseAway);
}

TEST_CASE("on air: Ctrl+1/2/3 click Primary, Secondary, Away; Ctrl+Shift+digit a profile")
{
    CHECK(camswitch::shortcut(1, false).button == camswitch::kPrimary);
    CHECK(camswitch::shortcut(2, false).button == camswitch::kSecondary);
    CHECK(camswitch::shortcut(3, false).button == camswitch::kAway);
    CHECK(camswitch::shortcut(3, false).profile == -1);
    CHECK(camswitch::shortcut(4, false).button == -1 && camswitch::shortcut(4, false).profile == -1);
    CHECK(camswitch::shortcut(3, true).profile == 2 && camswitch::shortcut(3, true).button == -1);
    CHECK(camswitch::shortcut(9, true).profile == 8);
    CHECK(camswitch::shortcut(0, false).button == -1 && camswitch::shortcut(0, true).profile == -1);
}

TEST_CASE("on air: the camera fades to the away image by hand and back, over any source")
{
    const juce::ScopedJuceInitialiser_GUI gui;
    const auto dir = juce::File::createTempFile("ezm-onair");
    dir.createDirectory();
    {
        juce::PropertiesFile::Options o;
        o.millisecondsBeforeSaving = -1;
        juce::PropertiesFile settings(dir.getChildFile("EZM.settings"), o);
        settings.setValue("cameraEnabled", true); // (fades only while on; no camera on this OS)
        settings.setValue("browserVideoPort", 40000 + juce::Random::getSystemRandom().nextInt(20000));
        const auto png = [&](const juce::String& name, juce::Colour colour) {
            juce::Image image(juce::Image::ARGB, 64, 36, true);
            juce::Graphics(image).fillAll(colour);
            const auto file = dir.getChildFile(name);
            juce::FileOutputStream out(file);
            juce::PNGImageFormat().writeImageToStream(image, out);
            return file;
        };
        camprofile::Profile p;
        p.primary.image = png("a.png", juce::Colours::red);
        p.awayImage = png("away.png", juce::Colours::blue);
        p.awayOn = false;
        p.transitionMs = 500;
        const auto centre = [](const juce::Image& frame) { return frame.getPixelAt(frame.getWidth() / 2, frame.getHeight() / 2); };

        CameraOutput camera(settings);
        camera.applyProfile(p, false);
        CHECK(camera.enabled() && camera.awayAvailable());
        CHECK(!camera.showingAway() && !camera.fading());

        camera.setManualAway(true);
        CHECK(camera.manualAway() && camera.showingAway() && camera.fading());
        CHECK(centre(camera.underlayFrame()) == juce::Colours::red); // the fade starts from what showed
        camera.noteActivity(); // input: by hand it stays
        CHECK(camera.showingAway());

        // Back (Primary, already the slot): fades from where the fade is.
        camera.putOnAir(0);
        CHECK(!camera.manualAway() && !camera.showingAway() && camera.fading());

        // Over browser video too (the automatic away never is).
        auto browser = camera.slot(0);
        browser.kind = Source::Browser;
        CHECK(camera.setSlot(0, browser).isEmpty());
        camera.setManualAway(true);
        CHECK(camera.showingAway());
        camera.setManualAway(false);
        CHECK(!camera.showingAway());

        // A cut: at once, the away image as rendered for the camera.
        camera.setTransitionMs(0);
        camera.setManualAway(true);
        CHECK(camera.showingAway() && !camera.fading());
        CHECK(centre(camera.underlayFrame()) == juce::Colours::blue);

        // Another profile takes it off; no away image: nothing to put on air.
        camera.applyProfile(p);
        CHECK(!camera.manualAway() && !camera.showingAway());
        camera.setAwayImage({});
        camera.setManualAway(true);
        CHECK(!camera.manualAway() && !camera.showingAway() && !camera.awayAvailable());
    }
    dir.deleteRecursively();
}
