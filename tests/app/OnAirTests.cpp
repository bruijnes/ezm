// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#include "../Test.h"

#include "Away.h"
#include "CameraSwitch.h"
#include "CameraTransition.h"
#include "VirtualCamera.h"

#include <juce_gui_basics/juce_gui_basics.h>

#include <memory>

// What EZM Camera sends: a source picked with the buttons under the preview (each image of
// the profile, the browser, each connected webcam) or the away image (automatic or by hand),
// and the fades between them.

namespace {

using camswitch::Action;
using transition::Fade;
using VirtualCamera::Source;

constexpr std::int64_t kMinute = 60'000;

// A profile with two images, the extension connected, the first image on air; webcams as
// connected (two of the same model among them in the tests).
struct Setup
{
    camprofile::Profile profile;
    webcam::Device brioA{ "Logitech BRIO", "\\\\?\\usb#vid_046d&pid_085e&mi_00#7&1a2b&0&0000#{e5323777}\\global" };
    webcam::Device brioB{ "Logitech BRIO", "\\\\?\\usb#vid_046d&pid_085e&mi_00#7&3c4d&0&0000#{e5323777}\\global" };
    webcam::Device c920{ "HD Pro Webcam C920", "\\\\?\\usb#vid_046d&pid_082d&mi_00#8&aaaa&0&0000#{e5323777}\\global" };
    webcam::Numbers numbers;

    Setup()
    {
        const auto dir = juce::File::getCurrentWorkingDirectory();
        profile.primary.image = dir.getChildFile("logo.png");
        profile.hasSecondary = true;
        profile.secondary.image = dir.getChildFile("pause.png");
        profile.awayImage = dir.getChildFile("away.png");
    }
    camswitch::Facts facts(const std::vector<webcam::Device>& connected)
    {
        numbers.assign(connected);
        auto f = camswitch::factsFor(profile, profile.primary, true);
        f.browserConnected = true;
        for (const auto& d : connected) f.webcams.push_back({ d, numbers.numberOf(d) });
        return f;
    }
};

std::vector<juce::String> labels(const std::vector<camswitch::Button>& row)
{
    std::vector<juce::String> v;
    for (const auto& b : row) v.push_back(b.state.label);
    return v;
}

using Labels = std::vector<juce::String>;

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

TEST_CASE("on air: one button per source; a webcam each, numbered, named in the tooltip")
{
    Setup s;
    // No webcam: the two images, the browser, Away.
    auto row = camswitch::sources(s.facts({}));
    CHECK((labels(row) == Labels{ "Image 1", "Image 2", "Browser", "Away" }));
    CHECK(row[0].state.lit && !row[1].state.lit && !row[3].state.lit);
    CHECK(row[0].key == 1 && row[1].key == 2 && row[2].key == 3 && row[3].key == 0);
    CHECK(row[0].state.tooltip.contains("logo.png") && row[0].state.tooltip.contains("Ctrl+1"));
    CHECK(row[3].state.tooltip.contains("Ctrl+0"));
    // One webcam.
    row = camswitch::sources(s.facts({ s.c920 }));
    CHECK((labels(row) == Labels{ "Image 1", "Image 2", "Browser", "Webcam 1", "Away" }));
    CHECK(row[3].kind == camswitch::Kind::Webcam && row[3].source.webcam.link == s.c920.link);
    CHECK(row[3].state.tooltip.contains("HD Pro Webcam C920") && row[3].state.tooltip.contains("Ctrl+4"));
    CHECK(row[3].state.usable && !row[3].state.lit);
    // Two of the same model (the C920 numbered already): each its own button.
    row = camswitch::sources(s.facts({ s.brioA, s.c920, s.brioB }));
    CHECK((labels(row) == Labels{ "Image 1", "Image 2", "Browser", "Webcam 1", "Webcam 2", "Webcam 3", "Away" }));
    CHECK(row[3].source.webcam.link == s.c920.link);
    CHECK(row[4].source.webcam.link == s.brioA.link && row[5].source.webcam.link == s.brioB.link);
    CHECK(!camprofile::sameSource(row[4].source, row[5].source));
    // A single image is just "Image"; the browser only while connected (or used, or on air).
    s.profile.hasSecondary = false;
    auto f = s.facts({});
    f.browserConnected = false;
    CHECK((labels(camswitch::sources(f)) == Labels{ "Image", "Away" }));
    // A webcam's format is the profile's for that device.
    s.profile.hasSecondary = true;
    s.profile.secondary.kind = Source::Webcam;
    s.profile.secondary.webcam = { "Logitech BRIO", s.brioB.link };
    s.profile.secondary.webcamFormat = "1920x1080 30 fps MJPG";
    Setup fresh;
    fresh.profile = s.profile;
    row = camswitch::sources(fresh.facts({ s.brioA, s.brioB }));
    CHECK((labels(row) == Labels{ "Image", "Browser", "Webcam 1", "Webcam 2", "Away" }));
    CHECK(row[2].source.webcamFormat.isEmpty() && row[3].source.webcamFormat == "1920x1080 30 fps MJPG");
    // An image that cannot be read: greyed, says so.
    f = s.facts({});
    f.unreadable.push_back(s.profile.primary.image);
    row = camswitch::sources(f);
    CHECK(!row[0].state.usable && row[0].state.tooltip.contains("cannot be read"));
}

TEST_CASE("on air: webcam numbers stay with the camera through unplug and replug")
{
    const webcam::Device a{ "Cam", "link-a" }, b{ "Cam", "link-b" }, c{ "Other", "link-c" };
    webcam::Numbers n;
    CHECK(n.assign({ a, b }));
    CHECK(n.numberOf(a) == 1 && n.numberOf(b) == 2); // same model, apart by link
    CHECK(!n.assign({ b }));                           // a unplugged: b keeps 2
    CHECK(n.numberOf(b) == 2 && n.numberOf(a) == 1);
    CHECK(n.assign({ b, c }));                         // a new one: the next number, not a's
    CHECK(n.numberOf(c) == 3);
    CHECK(!n.assign({ c, b, a }));                     // a back: 1 again, whatever the order
    CHECK(n.numberOf(a) == 1);
    // Saved and read back.
    const webcam::Numbers saved(n.keys());
    CHECK(saved.numberOf(a) == 1 && saved.numberOf(b) == 2 && saved.numberOf(c) == 3);
    // The link is the identity (case aside); no link: the name.
    CHECK(n.numberOf({ "Renamed", "LINK-A" }) == 1);
    webcam::Numbers byName;
    byName.assign({ { "NoLink", "" } });
    CHECK(byName.numberOf({ "NoLink", "" }) == 1);
    // All numbers given: a new one takes the lowest of one not connected.
    webcam::Numbers full;
    std::vector<webcam::Device> many;
    for (int i = 0; i < webcam::Numbers::kMax; ++i) many.push_back({ "Cam", "l" + juce::String(i) });
    full.assign(many);
    std::vector<webcam::Device> some(many.begin() + 3, many.end());
    some.push_back({ "New", "new" });
    CHECK(full.assign(some));
    CHECK(full.numberOf({ "New", "new" }) == 1 && full.numberOf(many[4]) == 5);
    // The row: with Webcam 1 unplugged, Webcam 2's button stays Webcam 2 and its camera.
    Setup s;
    camswitch::sources(s.facts({ s.brioA, s.brioB }));
    const auto row = camswitch::sources(s.facts({ s.brioB }));
    CHECK((labels(row) == Labels{ "Image 1", "Image 2", "Browser", "Webcam 2", "Away" }));
    CHECK(row[3].source.webcam.link == s.brioB.link);
    const auto back = camswitch::sources(s.facts({ s.brioB, s.brioA }));
    CHECK((labels(back) == Labels{ "Image 1", "Image 2", "Browser", "Webcam 1", "Webcam 2", "Away" }));
    CHECK(back[3].source.webcam.link == s.brioA.link);
}

TEST_CASE("on air: EZM Camera itself never gets a number or a button")
{
    const webcam::Device own{ "EZM Camera", "\\\\?\\swd#vcamdevapi#{08f3e5fa-c731-4385-8264-40e2e175aea4}" };
    const webcam::Device ownLocalised{ "EZM Camera (Virtuele Windows-camera)", "\\\\?\\swd#vcamdevapi#xyz" };
    const webcam::Device real{ "Cam", "real" };
    CHECK((webcam::usable({ own, real, ownLocalised }).size() == 1));
    webcam::Numbers n;
    n.assign({ own, ownLocalised, real });
    CHECK(n.numberOf(own) == 0 && n.numberOf(ownLocalised) == 0 && n.numberOf(real) == 1);
}

TEST_CASE("on air: any source to any other, Away over any; the one on air does nothing")
{
    Setup s;
    auto f = s.facts({ s.brioA, s.brioB });
    const auto row = camswitch::sources(f);
    // Each source on air in turn: lit alone; every other one switches, it does nothing.
    for (const auto& onAir : row) {
        if (onAir.kind == camswitch::Kind::Away) continue;
        f.live = onAir.source;
        int lit = 0;
        for (const auto& b : camswitch::sources(f)) {
            lit += b.state.lit ? 1 : 0;
            if (b.kind == camswitch::Kind::Away) CHECK(camswitch::clickAction(b, f) == Action::AwayOn);
            else CHECK(camswitch::clickAction(b, f) == (camprofile::sameSource(b.source, onAir.source) ? Action::None : Action::Show));
        }
        CHECK(lit == 1);
    }
    // The away image on air (by hand): Away lit alone; Away takes it off, any source too.
    f.live = s.profile.primary;
    f.away = f.manualAway = f.hasAwayImage = true;
    const auto away = camswitch::sources(f);
    CHECK(away.back().state.lit);
    for (std::size_t i = 0; i + 1 < away.size(); ++i) {
        CHECK(!away[i].state.lit);
        CHECK(camswitch::clickAction(away[i], f) == Action::Show);
    }
    CHECK(away[0].state.tooltip.contains("back on air"));
    CHECK(camswitch::clickAction(away.back(), f) == Action::AwayOff);
    f.manualAway = false; // automatic: Away keeps it on by hand
    CHECK(camswitch::clickAction(away.back(), f) == Action::AwayOn);
    f.away = f.hasAwayImage = false;
    const auto noAway = camswitch::sources(f);
    CHECK(!noAway.back().state.usable && noAway.back().state.tooltip.contains("no away image chosen"));
    CHECK(camswitch::clickAction(noAway.back(), f) == Action::ChooseAway);

    // A webcam being opened: outlined, not lit; clicking it again does nothing; the one on
    // air gives the opening up; another source switches.
    f.opening = true;
    f.openingSource = row[4].source; // (Webcam 2)
    const auto opening = camswitch::sources(f);
    CHECK(opening[4].state.pending && !opening[4].state.lit && opening[0].state.lit);
    CHECK(camswitch::clickAction(opening[4], f) == Action::None);
    CHECK(camswitch::clickAction(opening[0], f) == Action::Show);
    CHECK(camswitch::clickAction(opening[3], f) == Action::Show);
}

TEST_CASE("on air: a webcam on air that is unplugged, busy, or one that could not be opened")
{
    Setup s;
    auto f = s.facts({ s.brioA, s.brioB });
    f.live.kind = Source::Webcam;
    f.live.webcam = s.brioB;
    f.liveWebcamNumber = 2;
    // Unplugged: not listed any more; its button stays (marked), lit (the idle frame is on air).
    f.webcams.erase(f.webcams.begin() + 1);
    auto row = camswitch::sources(f);
    CHECK((labels(row) == Labels{ "Image 1", "Image 2", "Browser", "Webcam 1", "Webcam 2", "Away" }));
    CHECK(row[4].state.lit && row[4].state.warn && !row[4].state.usable && row[4].state.tooltip.contains("not connected"));
    CHECK(!row[3].state.warn && row[3].state.usable);
    // Listed, but its capture says it is gone, or busy.
    f = s.facts({ s.brioA, s.brioB });
    f.live.kind = Source::Webcam;
    f.live.webcam = s.brioB;
    f.liveWebcamMissing = true;
    CHECK(camswitch::sources(f)[4].state.warn);
    f.liveWebcamMissing = false;
    f.liveWebcamProblem = "in use by another app";
    row = camswitch::sources(f);
    CHECK(row[4].state.warn && row[4].state.tooltip.contains("in use by another app"));
    // A switch to Webcam 1 given up: its button says why (and can be tried again).
    f.liveWebcamProblem.clear();
    f.switchError = "Logitech BRIO: in use by another app";
    f.switchErrorDevice = s.brioA;
    row = camswitch::sources(f);
    CHECK(row[3].state.warn && row[3].state.tooltip.contains("Could not switch"));
    CHECK(camswitch::clickAction(row[3], f) == Action::Show);
    CHECK(!row[4].state.warn);
}

TEST_CASE("on air: opening a webcam waits for its first frame; gives up on a problem or no picture")
{
    using V = webcam::Opening::Verdict;
    using C = webcam::Opening::Capture;
    webcam::Opening o;
    CHECK(o.update(0, true, C::Running) == V::Wait); // (not started)
    o.start(1000);
    CHECK(o.update(1100, false, C::Opening) == V::Wait);
    CHECK(o.update(2900, false, C::Running) == V::Wait); // open, no frame yet: the old picture stays
    CHECK(o.update(3000, true, C::Running) == V::Ready); // a late first frame: switch now
    CHECK(!o.active());
    o.start(0);
    CHECK(o.update(500, false, C::Problem) == V::Failed); // busy, blocked, unplugged
    o.start(0);
    CHECK(o.update(webcam::Opening::kTimeoutMs - 1, false, C::Opening) == V::Wait);
    CHECK(o.update(webcam::Opening::kTimeoutMs, false, C::Opening) == V::Failed); // nothing came
    o.start(0);
    CHECK(o.update(webcam::Opening::kTimeoutMs + 50, true, C::Running) == V::Ready); // (a frame wins)
}

TEST_CASE("on air: Ctrl+1..9 click the buttons in order, Ctrl+0 Away; Ctrl+Shift+digit a profile")
{
    Setup s;
    const auto row = camswitch::sources(s.facts({ s.brioA, s.brioB }));
    for (int d = 1; d <= 5; ++d) CHECK(camswitch::buttonForKey(row, d) == d - 1);
    CHECK(row[static_cast<std::size_t>(camswitch::buttonForKey(row, 0))].kind == camswitch::Kind::Away);
    CHECK(camswitch::buttonForKey(row, 6) == -1);
    CHECK(camswitch::shortcut(3, false).button == 3 && camswitch::shortcut(3, false).profile == -1);
    CHECK(camswitch::shortcut(0, false).button == 0);
    CHECK(camswitch::shortcut(3, true).profile == 2 && camswitch::shortcut(3, true).button == -1);
    CHECK(camswitch::shortcut(9, true).profile == 8);
    CHECK(camswitch::shortcut(0, true).profile == -1 && camswitch::shortcut(-1, false).button == -1);
    // More than nine sources: the tenth on has no key.
    std::vector<webcam::Device> many;
    for (int i = 0; i < 9; ++i) many.push_back({ "Cam", "l" + juce::String(i) });
    const auto big = camswitch::sources(s.facts(many));
    CHECK(big.size() == 13 && big[9].key == -1 && big.back().key == 0);
}

TEST_CASE("on air: the row wraps to fit; no button narrower than the minimum")
{
    // The preview's column is 240 px (160 in a narrow window).
    CHECK(camswitch::rowsFor(4, 240, 2) == 1);
    CHECK(camswitch::rowsFor(5, 240, 2) == 2);
    CHECK(camswitch::rowsFor(6, 240, 2) == 2);
    CHECK(camswitch::rowsFor(9, 240, 2) == 3);
    CHECK(camswitch::rowsFor(6, 160, 2) == 3);
    CHECK(camswitch::rowsFor(1, 10, 2) == 1);
    for (int w = 100; w <= 400; w += 7)
        for (int n = 1; n <= 8; ++n) {
            const int rows = camswitch::rowsFor(n, w, 2);
            const int perRow = (n + rows - 1) / rows;
            CHECK(perRow == 1 || perRow * camswitch::kMinButtonWidth + (perRow - 1) * 2 <= w);
        }
}

TEST_CASE("on air: the camera switches any source live without changing the profile; away by hand over any")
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
        p.hasSecondary = true;
        p.secondary.image = png("b.png", juce::Colours::green);
        p.awayImage = png("away.png", juce::Colours::blue);
        p.awayOn = false;
        p.transitionMs = 500;
        const auto centre = [](const juce::Image& frame) { return frame.getPixelAt(frame.getWidth() / 2, frame.getHeight() / 2); };

        CameraOutput camera(settings);
        camera.applyProfile(p, false);
        CHECK(camera.enabled() && camera.awayAvailable());
        CHECK(!camera.showingAway() && !camera.fading() && camera.shownSlot() == 0);

        // Image 2, the browser: live, fading; the profile as it was.
        camprofile::SourceSpec image2;
        image2.image = p.secondary.image;
        camera.showSource(image2);
        CHECK(camera.shownSlot() == 1 && camera.image() == p.secondary.image && camera.fading());
        camprofile::SourceSpec browser;
        browser.kind = Source::Browser;
        browser.image = p.primary.image;
        camera.showSource(browser);
        CHECK(camera.source() == Source::Browser && camera.shownSlot() == -1);
        CHECK(camera.profile().sameSettings(p));
        camera.showSource(browser); // (on air: nothing)
        CHECK(camera.source() == Source::Browser);

        // A webcam: opened first, the browser stays on air; this one is not there: given up,
        // the browser stays, the reason told.
        camprofile::SourceSpec cam;
        cam.kind = Source::Webcam;
        cam.webcam = { "Test Cam", "test-link" };
        camera.showSource(cam);
        CHECK(camera.opening() && camera.source() == Source::Browser);
        camera.showSource(cam); // (being opened: nothing)
        CHECK(camera.opening());
        // (Windows: the capture finds it is not there on its own thread; elsewhere at once.)
        for (int i = 0; i < 200 && camera.opening(); ++i) {
            camera.poll();
            CHECK(camera.source() == Source::Browser);
            if (camera.opening()) juce::Thread::sleep(50);
        }
        CHECK(!camera.opening() && camera.source() == Source::Browser);
        CHECK(camera.switchError().contains("Test Cam") && webcam::sameDevice(camera.switchErrorDevice(), cam.webcam));
        CHECK(camera.profile().sameSettings(p));
        // A switch elsewhere while one opens gives the opening up.
        camera.showSource(cam);
        CHECK(camera.opening());
        camera.showSource(image2);
        CHECK(!camera.opening() && camera.image() == p.secondary.image);

        // Away by hand over it; the fade starts from what showed.
        camera.putOnAir(camera.slot(0));
        camera.setManualAway(true);
        CHECK(camera.manualAway() && camera.showingAway() && camera.fading());
        camera.noteActivity(); // input: by hand it stays
        CHECK(camera.showingAway());
        // Back to the source under it (as the Away button does).
        camera.takeOffAway();
        CHECK(!camera.manualAway() && !camera.showingAway() && camera.fading());
        // Away, then a source: off the away image to it in one fade.
        camera.setManualAway(true);
        camera.putOnAir(browser);
        CHECK(!camera.showingAway() && camera.source() == Source::Browser);
        camera.setManualAway(true); // (over browser video too: the automatic away never is)
        CHECK(camera.showingAway());
        camera.takeOffAway();

        // A cut: at once, the away image as rendered for the camera.
        camera.setTransitionMs(0);
        camera.setManualAway(true);
        CHECK(camera.showingAway() && !camera.fading());
        CHECK(centre(camera.underlayFrame()) == juce::Colours::blue);

        // Another profile takes it off and starts with its first source; no away image:
        // nothing to put on air.
        camera.applyProfile(p);
        CHECK(!camera.manualAway() && !camera.showingAway() && camera.shownSlot() == 0 && camera.image() == p.primary.image);
        camera.setAwayImage({});
        camera.setManualAway(true);
        CHECK(!camera.manualAway() && !camera.showingAway() && !camera.awayAvailable());
    }
    dir.deleteRecursively();
}

TEST_CASE("on air: the overlay over the webcam only, unless it is to be over everything; it fades with the picture")
{
    const juce::ScopedJuceInitialiser_GUI gui;
    const auto dir = juce::File::createTempFile("ezm-overlay");
    dir.createDirectory();
    {
        juce::PropertiesFile::Options o;
        o.millisecondsBeforeSaving = -1;
        juce::PropertiesFile settings(dir.getChildFile("EZM.settings"), o);
        settings.setValue("cameraEnabled", true);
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
        p.hasSecondary = true;
        p.secondary.image = png("b.png", juce::Colours::red);
        p.awayImage = png("away.png", juce::Colours::red);
        p.overlayOn = true;
        p.overlayImage = png("overlay.png", juce::Colours::blue);
        p.overlayKey.keyed = false;
        p.transitionMs = 0;
        const auto centre = [](const CameraOutput& c) {
            const auto& frame = c.shownFrame();
            return frame.getPixelAt(frame.getWidth() / 2, frame.getHeight() / 2);
        };

        CameraOutput camera(settings);
        camera.applyProfile(p, false);
        camera.poll();
        // By default over none of these: the images, the away image, the browser.
        CHECK(camera.overlayWebcamOnly() && !camera.showingOverlay());
        CHECK(centre(camera) == juce::Colours::red);
        camera.setManualAway(true);
        camera.poll();
        CHECK(camera.showingAway() && !camera.showingOverlay() && centre(camera) == juce::Colours::red);
        camprofile::SourceSpec browser;
        browser.kind = Source::Browser;
        browser.image = p.primary.image;
        camera.putOnAir(browser);
        camera.poll();
        CHECK(!camera.showingOverlay() && centre(camera) == juce::Colours::red);

        // Over everything; and off again.
        camera.setOverlayWebcamOnly(false);
        camera.poll();
        CHECK(!camera.profile().overlayWebcamOnly);
        CHECK(camera.showingOverlay() && centre(camera) == juce::Colours::blue);
        camera.setOverlayWebcamOnly(true);
        camera.poll();
        CHECK(!camera.showingOverlay() && centre(camera) == juce::Colours::red);

        // From a picture with the overlay to one without: it goes with the fade.
        p.overlayWebcamOnly = false;
        p.transitionMs = 400;
        camera.applyProfile(p, false);
        camera.poll();
        CHECK(centre(camera) == juce::Colours::blue);
        p.overlayWebcamOnly = true;
        camera.applyProfile(p, true);
        CHECK(camera.fading() && camera.showingOverlay());
        int last = 255;
        bool between = false;
        for (int i = 0; i < 200 && camera.fading(); ++i) {
            camera.poll();
            const int blue = centre(camera).getBlue();
            CHECK(blue <= last);
            between = between || (blue > 20 && blue < 235);
            last = blue;
            juce::Thread::sleep(20);
        }
        CHECK(between && !camera.fading() && !camera.showingOverlay());
        CHECK(centre(camera) == juce::Colours::red);
    }
    dir.deleteRecursively();
}
