// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#include "../Test.h"

#include "CameraProfiles.h"
#include "CameraSwitch.h"
#include "VirtualCamera.h"

#include <juce_gui_basics/juce_gui_basics.h>

#include <algorithm>
#include <memory>

namespace {

using camprofile::Profile;
using camprofile::SourceSpec;
using camprofile::Store;
using VirtualCamera::Fit;
using VirtualCamera::Source;

// A settings file and a profiles folder of their own, removed afterwards.
// (The store's save timer wants JUCE's message system.)
struct Sandbox
{
    const juce::ScopedJuceInitialiser_GUI gui;
    const juce::File dir = juce::File::createTempFile("ezm-camprofiles");
    std::unique_ptr<juce::PropertiesFile> settings;

    Sandbox()
    {
        dir.createDirectory();
        juce::PropertiesFile::Options o;
        o.millisecondsBeforeSaving = -1;
        settings = std::make_unique<juce::PropertiesFile>(root().getChildFile("EZM.settings"), o);
    }
    ~Sandbox()
    {
        settings.reset();
        root().deleteRecursively();
    }
    juce::File root() const { return dir; }
    juce::File folder() const { return Store::defaultFolder(*settings); }
    juce::File image(const juce::String& name) const { return root().getChildFile(name); }
};

// Every field away from its default.
Profile sample(const Sandbox& box)
{
    Profile p;
    p.primary.kind = Source::Webcam;
    p.primary.image = box.image("primary.png");
    p.primary.webcam = { "HD Pro Webcam C920", "\\\\?\\usb#vid_046d&pid_082d#1" };
    p.primary.webcamFormat = "1920x1080 30 fps MJPG";
    p.hasSecondary = true;
    p.secondary.kind = Source::Browser;
    p.secondary.image = box.image("while no video.jpg");
    p.fit = Fit::Fit;
    p.mirror = true;
    p.transitionMs = 1000;
    p.awayOn = true;
    p.awayImage = box.image("away.gif");
    p.awayMinutes = 15;
    p.overlayOn = true;
    p.overlayImage = box.image("lower third.png");
    p.overlayFit = Fit::Fill;
    p.overlayKey.keyed = false;
    p.overlayKey.colour = juce::Colour(0xff123456);
    p.overlayKey.similarity = 0.5f;
    p.overlayKey.smoothness = 0.25f;
    p.overlayKey.spill = 0.75f;
    p.overlayKey.opacity = 0.5f;
    p.tickerOn = true;
    p.tickerPortal = "https://portal.example";
    p.tickerToken = "SECRET-TOKEN-123";
    p.tickerStandard = "Welcome";
    p.tickerSpeed = ticker::Speed::Fast;
    p.tickerHours = 4;
    return p;
}

} // namespace

TEST_CASE("camera profiles: a profile's JSON holds every setting but the token")
{
    Sandbox box;
    auto p = sample(box);
    p.id = "0123456789abcdef";
    p.name = "Show";
    const auto text = juce::JSON::toString(camprofile::toJson(p));
    CHECK(!text.contains("SECRET-TOKEN-123"));
    CHECK(!text.containsIgnoreCase("token"));
    Profile back;
    juce::String error;
    CHECK(camprofile::fromJson(juce::JSON::parse(text), back, error));
    CHECK(back.id == p.id && back.name == p.name);
    CHECK(back.tickerToken.isEmpty());
    back.tickerToken = p.tickerToken;
    CHECK(back.sameSettings(p));
    // No secondary: null, and back.
    p.hasSecondary = false;
    CHECK(camprofile::fromJson(camprofile::toJson(p), back, error));
    CHECK(!back.hasSecondary);
    // Not a profile, and nonsense values made sane.
    CHECK(!camprofile::fromJson(juce::JSON::parse("[1,2]"), back, error));
    CHECK(!camprofile::fromJson(juce::JSON::parse("{\"name\":\"x\"}"), back, error));
    CHECK(camprofile::fromJson(juce::JSON::parse("{\"ezmCameraProfile\":1,\"transitionMs\":99999,\"away\":{\"minutes\":-4},"
                                                 "\"overlay\":{\"opacity\":7,\"image\":\"relative.png\"},\"primary\":{\"source\":\"x\"}}"),
                               back, error));
    CHECK(back.transitionMs == transition::kMaxMs);
    CHECK(back.awayMinutes == away::kMinMinutes);
    CHECK(juce::exactlyEqual(back.overlayKey.opacity, 1.0f));
    CHECK(back.overlayImage == juce::File());
    CHECK(back.primary.kind == Source::Image);
    CHECK(back.tickerPortal == ticker::kDefaultPortal);
}

TEST_CASE("camera profiles: short names for the buttons")
{
    SourceSpec s;
    CHECK(camprofile::shortName(s) == "Image");
    s.image = juce::File::getCurrentWorkingDirectory().getChildFile("logo.png");
    CHECK(camprofile::shortName(s) == "logo.png");
    s.kind = Source::Browser;
    CHECK(camprofile::shortName(s) == "Browser");
    s.kind = Source::Webcam;
    s.webcam.name = "C920";
    CHECK(camprofile::shortName(s) == juce::String::fromUTF8("Webcam \xc2\xb7 C920"));
    Profile p;
    CHECK(camprofile::shortName(p, 1) == "(none)");
}

TEST_CASE("camera profiles: the first start makes the old settings the active Default profile")
{
    Sandbox box;
    auto& s = *box.settings;
    s.setValue("cameraSource", "webcam");
    s.setValue("cameraImage", box.image("me.png").getFullPathName());
    s.setValue("cameraWebcamName", "C920");
    s.setValue("cameraWebcamLink", "link-1");
    s.setValue("cameraWebcamFormat", "1280x720 30 fps NV12");
    s.setValue("cameraFit", "fit");
    s.setValue("cameraMirror", true);
    s.setValue("cameraTransition", 250);
    s.setValue("cameraAway", true);
    s.setValue("cameraAwayImage", box.image("away.png").getFullPathName());
    s.setValue("cameraAwayMinutes", 10);
    s.setValue("cameraOverlay", true);
    s.setValue("cameraOverlayImage", box.image("ov.png").getFullPathName());
    s.setValue("cameraOverlayFit", "fill");
    s.setValue("cameraOverlayKeyed", false);
    s.setValue("cameraOverlayColour", "0000ff");
    s.setValue("cameraOverlaySimilarity", 0.4);
    s.setValue("cameraOverlayOpacity", 0.6);
    s.setValue("cameraTicker", true);
    s.setValue("tickerPortal", "https://portal.example");
    s.setValue("tickerToken", ticker::protectToken("OLD-TOKEN"));
    s.setValue("tickerSpeed", "slow");
    s.setValue("tickerStandard", "Hello");
    s.setValue("tickerHours", 12);

    Store store(s, box.folder());
    const auto warnings = store.load();
    CHECK(warnings.isEmpty());
    CHECK(store.profiles().size() == 1);
    const auto& p = store.active();
    CHECK(p.name == "Default");
    CHECK(box.folder().getChildFile("Default.json").existsAsFile());
    CHECK(s.getValue(Store::kActiveKey) == p.id);
    CHECK(p.primary.kind == Source::Webcam && p.primary.webcam.name == "C920" && p.primary.webcam.link == "link-1"
          && p.primary.webcamFormat == "1280x720 30 fps NV12");
    CHECK(p.hasSecondary && p.secondary.kind == Source::Image && p.secondary.image == box.image("me.png")); // the image a click away
    CHECK(p.fit == Fit::Fit && p.mirror && p.transitionMs == 250);
    CHECK(p.awayOn && p.awayImage == box.image("away.png") && p.awayMinutes == 10);
    CHECK(p.overlayOn && p.overlayImage == box.image("ov.png") && p.overlayFit == Fit::Fill && !p.overlayKey.keyed);
    CHECK(p.overlayKey.colour == overlay::kBlue && std::abs(p.overlayKey.similarity - 0.4f) < 1e-6f);
    CHECK(p.tickerOn && p.tickerPortal == "https://portal.example" && p.tickerToken == "OLD-TOKEN" && p.tickerStandard == "Hello");
    CHECK(p.tickerSpeed == ticker::Speed::Slow && p.tickerHours == 12);
    CHECK(!box.folder().getChildFile("Default.json").loadFileAsString().contains("OLD-TOKEN"));
    CHECK(!s.containsKey("tickerToken")); // (its copy is the profile's: forgetting it there forgets it)

    // Once: later starts read the files, not the old keys.
    s.setValue("cameraMirror", false);
    Store again(s, box.folder());
    CHECK(again.load().isEmpty());
    CHECK(again.profiles().size() == 1 && again.active().mirror && again.active().tickerToken == "OLD-TOKEN");
}

TEST_CASE("camera profiles: the old image source without a webcam has no secondary")
{
    Sandbox box;
    box.settings->setValue("cameraSource", "image");
    box.settings->setValue("cameraImage", box.image("me.png").getFullPathName());
    const auto p = camprofile::fromFlatSettings(*box.settings);
    CHECK(p.primary.kind == Source::Image && !p.hasSecondary);
    box.settings->setValue("cameraWebcamName", "Cam");
    CHECK(camprofile::fromFlatSettings(*box.settings).hasSecondary);
}

TEST_CASE("camera profiles: a corrupt or missing file is set aside, the rest still loads")
{
    Sandbox box;
    {
        Store store(*box.settings, box.folder());
        store.load();
        CHECK(store.create("Show", sample(box)).isEmpty());
        CHECK(store.active().name == "Show");
    }
    box.folder().getChildFile("Show.json").replaceWithText("{ this is not json");
    {
        Store store(*box.settings, box.folder());
        const auto warnings = store.load();
        CHECK(warnings.size() >= 1 && warnings.joinIntoString(" ").contains("Show"));
        CHECK(store.profiles().size() == 1 && store.active().name == "Default"); // the active one was the broken one
        CHECK(box.folder().getChildFile("Show.json.corrupt").existsAsFile());
        CHECK(!box.folder().getChildFile("Show.json").exists());
    }
    // Told once: the next start is quiet.
    {
        Store store(*box.settings, box.folder());
        CHECK(store.load().isEmpty());
    }
    // Every file gone: a fresh Default (not the old settings again).
    box.settings->setValue("cameraMirror", true);
    box.folder().getChildFile("Default.json").deleteFile();
    {
        Store store(*box.settings, box.folder());
        const auto warnings = store.load();
        CHECK(!warnings.isEmpty());
        CHECK(store.profiles().size() == 1 && store.active().name == "Default" && !store.active().mirror);
    }
}

TEST_CASE("camera profiles: files of a newer EZM, a rename cut short, tokens of gone profiles, a folder that cannot be written")
{
    Sandbox box;
    {
        Store store(*box.settings, box.folder());
        store.load();
    }
    // A newer format: left alone (not set aside), its token kept.
    box.folder().getChildFile("Future.json").replaceWithText("{\"ezmCameraProfile\":2,\"name\":\"Future\",\"id\":\"f00\"}");
    box.settings->setValue(juce::String(Store::kTokenKeyPrefix) + "f00", ticker::protectToken("F"));
    // A case-only rename that stopped after parking the file.
    Profile parked = sample(box);
    parked.id = "abc";
    parked.name = "Stage";
    box.folder().getChildFile("abc.renaming").replaceWithText(juce::JSON::toString(camprofile::toJson(parked)));
    // A token whose profile file was deleted by hand.
    box.settings->setValue(juce::String(Store::kTokenKeyPrefix) + "gone", ticker::protectToken("G"));
    Store store(*box.settings, box.folder());
    const auto warnings = store.load();
    CHECK(warnings.joinIntoString(" ").contains("newer EZM"));
    CHECK(box.folder().getChildFile("Future.json").existsAsFile());
    CHECK(box.settings->containsKey(juce::String(Store::kTokenKeyPrefix) + "f00"));
    CHECK(!box.settings->containsKey(juce::String(Store::kTokenKeyPrefix) + "gone"));
    CHECK(store.indexOf("abc") >= 0 && box.folder().getChildFile("Stage.json").existsAsFile());
    CHECK(store.profiles().size() == 2);

    // The first start, the folder not writable (a file in its place): the old settings stay
    // the source until a profile could be written.
    Sandbox blocked;
    blocked.settings->setValue("cameraMirror", true);
    blocked.folder().replaceWithText("in the way");
    {
        Store s(*blocked.settings, blocked.folder());
        CHECK(!s.load().isEmpty());
        CHECK(s.active().mirror);
    }
    CHECK(!blocked.settings->getBoolValue(Store::kMigratedKey, false));
    blocked.folder().deleteFile();
    Store s(*blocked.settings, blocked.folder());
    CHECK(s.load().isEmpty());
    CHECK(s.active().mirror && blocked.settings->getBoolValue(Store::kMigratedKey, false));
}

TEST_CASE("camera profiles: the token is kept encrypted in the settings, never in the file")
{
    Sandbox box;
    Store store(*box.settings, box.folder());
    store.load();
    auto p = sample(box);
    store.changed(p);
    store.flush();
    const auto id = store.active().id;
    const auto file = box.folder().getChildFile(store.active().name + ".json");
    CHECK(!file.loadFileAsString().contains("SECRET-TOKEN-123"));
    const auto stored = box.settings->getValue(Store::kTokenKeyPrefix + id);
    CHECK(stored.isNotEmpty() && !stored.contains("SECRET-TOKEN-123"));
    CHECK(ticker::unprotectToken(stored) == "SECRET-TOKEN-123");
    // Back on the next start; forgotten with the profile's token.
    Store again(*box.settings, box.folder());
    again.load();
    CHECK(again.active().tickerToken == "SECRET-TOKEN-123");
    p.tickerToken.clear();
    again.changed(p);
    again.flush();
    CHECK(!box.settings->containsKey(Store::kTokenKeyPrefix + id));
}

TEST_CASE("camera profiles: names, rename, duplicate and delete")
{
    Sandbox box;
    Store store(*box.settings, box.folder());
    store.load();
    const auto defaultId = store.active().id;
    CHECK(store.checkName("").isNotEmpty());
    CHECK(store.checkName("a/b").isNotEmpty());
    CHECK(store.checkName("x?").isNotEmpty());
    CHECK(store.checkName(" padded").isNotEmpty());
    CHECK(store.checkName("dots.").isNotEmpty());
    CHECK(store.checkName("default").isNotEmpty()); // taken (in any case)
    CHECK(store.checkName("Studio A").isEmpty());
    CHECK(store.checkName("con").isNotEmpty() && store.checkName("LPT1.x").isNotEmpty()); // Windows' device names
    CHECK(store.checkName("Concert").isEmpty());

    auto p = sample(box);
    CHECK(store.create("Studio A", p).isEmpty());
    const auto studioId = store.active().id;
    CHECK(store.active().name == "Studio A" && store.active().sameSettings(p));
    CHECK(store.create("studio a", p).isNotEmpty());

    // Rename: the file moves, the id (and so the token) stays; only the case also works.
    CHECK(store.rename(studioId, "Default").isNotEmpty());
    CHECK(store.rename(studioId, "Stage").isEmpty());
    CHECK(box.folder().getChildFile("Stage.json").existsAsFile() && !box.folder().getChildFile("Studio A.json").exists());
    CHECK(store.active().id == studioId && store.active().tickerToken == "SECRET-TOKEN-123");
    CHECK(store.rename(studioId, "STAGE").isEmpty());
    CHECK(store.active().name == "STAGE");
    CHECK(box.folder().findChildFiles(juce::File::findFiles, false, "*.json").size() == 2);

    // Duplicate: "<name> copy", active, the token too.
    CHECK(store.duplicate(studioId).isEmpty());
    CHECK(store.active().name == "STAGE copy" && store.active().id != studioId && store.active().sameSettings(p));
    CHECK(store.duplicate(studioId).isEmpty());
    CHECK(store.active().name == "STAGE copy 2");
    CHECK(store.profiles().size() == 4);
    // In name order.
    CHECK(store.profiles()[0].name == "Default" && store.profiles()[1].name == "STAGE");

    // Delete: the active one's place goes to the first; never the last one.
    const auto copyId = store.active().id;
    CHECK(store.remove(copyId).isEmpty());
    CHECK(store.indexOf(copyId) < 0 && store.active().id == defaultId);
    CHECK(!box.settings->containsKey(Store::kTokenKeyPrefix + copyId));
    for (const auto& name : { "STAGE copy", "STAGE" }) {
        const auto& all = store.profiles();
        const auto it = std::find_if(all.begin(), all.end(), [&](const Profile& q) { return q.name == name; });
        CHECK(it != all.end());
        if (it != all.end()) CHECK(store.remove(it->id).isEmpty());
    }
    CHECK(store.profiles().size() == 1);
    CHECK(store.remove(defaultId).isNotEmpty());
    CHECK(box.folder().getChildFile("Default.json").existsAsFile());
}

TEST_CASE("camera profiles: the active profile and pending changes persist")
{
    Sandbox box;
    juce::String showId;
    {
        Store store(*box.settings, box.folder());
        store.load();
        store.create("Show", sample(box));
        showId = store.active().id;
        auto p = store.active();
        p.mirror = false;
        p.tickerStandard = "Changed";
        store.changed(p); // written when the store goes (or a second later)
    }
    Store store(*box.settings, box.folder());
    store.load();
    CHECK(store.active().id == showId && store.active().name == "Show");
    CHECK(!store.active().mirror && store.active().tickerStandard == "Changed");
    // A switch writes the old one's changes first.
    auto p = store.active();
    p.transitionMs = 0;
    store.changed(p);
    CHECK(store.setActive(store.profiles()[0].id));
    Store again(*box.settings, box.folder());
    again.load();
    CHECK(again.active().name == "Default");
    CHECK(again.profiles()[static_cast<std::size_t>(again.indexOf(showId))].transitionMs == 0);
    CHECK(!again.setActive("no such id"));
}

TEST_CASE("camera profiles: a copied file is a profile of its own")
{
    Sandbox box;
    {
        Store store(*box.settings, box.folder());
        store.load();
        store.create("Show", sample(box));
    }
    box.folder().getChildFile("Show.json").copyFileTo(box.folder().getChildFile("Show backup.json"));
    Store store(*box.settings, box.folder());
    store.load();
    CHECK(store.profiles().size() == 3);
    const auto& show = store.profiles()[1];
    const auto& backup = store.profiles()[2];
    CHECK(show.name == "Show" && backup.name == "Show backup");
    CHECK(backup.id != show.id);
    CHECK(show.tickerToken == "SECRET-TOKEN-123" && backup.tickerToken.isEmpty()); // the token is the original's
    CHECK(juce::JSON::parse(box.folder().getChildFile("Show backup.json").loadFileAsString())["name"].toString() == "Show backup");
}

TEST_CASE("camera profiles: switching profiles changes the controls under the preview")
{
    Sandbox box;
    Store store(*box.settings, box.folder());
    store.load();
    Profile a;
    a.primary.image = box.image("a.png");
    a.overlayOn = false;
    a.tickerOn = true;
    store.changed(a);
    Profile b;
    b.primary.kind = Source::Webcam;
    b.primary.webcam = { "C920", "link" };
    b.hasSecondary = true;
    b.secondary.kind = Source::Browser;
    b.overlayOn = true;
    b.overlayImage = box.image("ov.png");
    CHECK(store.create("B", b).isEmpty());

    const auto buttons = [&] { return camswitch::describe(camswitch::factsFor(store.active(), 0, true)); };
    auto s = buttons();
    CHECK(s[camswitch::kPrimary].label == juce::String::fromUTF8("Webcam \xc2\xb7 C920") && s[camswitch::kPrimary].lit);
    CHECK(s[camswitch::kSecondary].label == "Browser" && !s[camswitch::kSecondary].lit);
    CHECK(s[camswitch::kOverlay].lit && s[camswitch::kOverlay].usable && !s[camswitch::kTicker].lit);

    CHECK(store.profiles()[0].name == "B");
    CHECK(store.setActive(store.profiles()[1].id));
    CHECK(store.active().name == "Default");
    s = buttons();
    CHECK(s[camswitch::kPrimary].label == "a.png" && s[camswitch::kPrimary].lit);
    CHECK(s[camswitch::kSecondary].label == "+ Secondary" && !s[camswitch::kSecondary].usable);
    CHECK(!s[camswitch::kOverlay].lit && !s[camswitch::kOverlay].usable && s[camswitch::kTicker].lit);
}

TEST_CASE("camera switch: the source showing is lit; unusable ones are greyed and say why")
{
    camswitch::Facts f;
    f.cameraOn = true;
    f.shown = 1;
    f.slots[0].kind = Source::Image;
    f.slots[0].hasImage = true;
    f.slots[0].label = "logo.png";
    f.slots[1].kind = Source::Browser;
    f.slots[1].label = "Browser";
    auto b = camswitch::describe(f);
    CHECK(!b[camswitch::kPrimary].lit && b[camswitch::kSecondary].lit);
    CHECK(b[camswitch::kPrimary].usable && b[camswitch::kPrimary].label == "logo.png");
    CHECK(!b[camswitch::kSecondary].usable); // no extension connected
    CHECK(b[camswitch::kSecondary].tooltip.contains("no browser extension"));
    CHECK(b[camswitch::kPrimary].tooltip.contains("Ctrl+1") && b[camswitch::kSecondary].tooltip.contains("Ctrl+2"));
    CHECK(!b[camswitch::kPrimary].tooltip.contains("is off"));
    f.browserConnected = true;
    CHECK(camswitch::describe(f)[camswitch::kSecondary].usable);

    f.slots[1].kind = Source::Webcam;
    b = camswitch::describe(f);
    CHECK(!b[camswitch::kSecondary].usable && b[camswitch::kSecondary].tooltip.contains("no webcam chosen"));
    f.slots[1].webcamChosen = true;
    f.slots[1].webcamName = "Cam";
    CHECK(camswitch::describe(f)[camswitch::kSecondary].usable);
    f.slots[1].webcamMissing = true;
    b = camswitch::describe(f);
    CHECK(!b[camswitch::kSecondary].usable && b[camswitch::kSecondary].tooltip.contains("not connected"));
    f.slots[1].webcamMissing = false;
    f.slots[1].webcamProblem = "in use by another app";
    b = camswitch::describe(f);
    CHECK(!b[camswitch::kSecondary].usable && b[camswitch::kSecondary].tooltip.contains("in use by another app"));

    f.slots[1].present = false;
    f.shown = 0;
    f.cameraOn = false;
    b = camswitch::describe(f);
    CHECK(!b[camswitch::kSecondary].usable && !b[camswitch::kSecondary].lit && b[camswitch::kSecondary].label == "+ Secondary");
    CHECK(b[camswitch::kPrimary].tooltip.contains("EZM Camera is off"));

    // The toggles: lit when on; the overlay greyed without an image.
    CHECK(!b[camswitch::kOverlay].lit && !b[camswitch::kOverlay].usable);
    f.overlayOn = f.hasOverlay = f.tickerOn = true;
    b = camswitch::describe(f);
    CHECK(b[camswitch::kOverlay].lit && b[camswitch::kOverlay].usable && b[camswitch::kTicker].lit);
}

TEST_CASE("camera switch: a click switches, or first asks for what the source lacks")
{
    using camswitch::Action;
    camswitch::Facts f;
    f.slots[0].kind = Source::Image;
    f.slots[0].hasImage = true;
    f.slots[1].present = false;
    CHECK(camswitch::clickAction(0, f, true) == Action::None);
    CHECK(camswitch::clickAction(1, f, true) == Action::ChooseSource);
    CHECK(camswitch::clickAction(1, f, false) == Action::None); // (a shortcut opens no menu)
    f.slots[1].present = true;
    f.slots[1].kind = Source::Browser;
    CHECK(camswitch::clickAction(1, f, true) == Action::Switch); // not connected: switches all the same
    f.slots[1].kind = Source::Webcam;
    CHECK(camswitch::clickAction(1, f, true) == Action::ChooseWebcam);
    CHECK(camswitch::clickAction(1, f, false) == Action::ChooseWebcam);
    f.slots[1].webcamChosen = true;
    CHECK(camswitch::clickAction(1, f, true) == Action::Switch);
    f.slots[1].webcamMissing = true; // greyed, still switches (it shows when plugged in)
    CHECK(camswitch::clickAction(1, f, false) == Action::Switch);
    f.shown = 1;
    CHECK(camswitch::clickAction(1, f, true) == Action::ChooseWebcam); // another one
    CHECK(camswitch::clickAction(1, f, false) == Action::None);
    f.slots[0].hasImage = false;
    CHECK(camswitch::clickAction(0, f, false) == Action::ChooseImage);
}

TEST_CASE("camera profiles: applying a profile sets the camera's state")
{
    const juce::ScopedJuceInitialiser_GUI gui;
    Sandbox box;
    // Two real images (a PNG each), so that the camera can read them.
    const auto png = [&](const juce::String& name, juce::Colour colour) {
        juce::Image image(juce::Image::ARGB, 64, 36, true);
        juce::Graphics(image).fillAll(colour);
        const auto file = box.image(name);
        juce::FileOutputStream out(file);
        juce::PNGImageFormat().writeImageToStream(image, out);
        return file;
    };
    Profile a;
    a.primary.image = png("a.png", juce::Colours::red);
    a.hasSecondary = true;
    a.secondary.image = png("b.png", juce::Colours::blue);
    a.secondary.kind = Source::Image;
    a.fit = Fit::Fit;
    a.transitionMs = 250;
    a.tickerOn = true;
    a.tickerStandard = "Hello";
    a.tickerToken = "T";
    Profile b = sample(box);
    b.primary = a.secondary;

    CameraOutput camera(*box.settings); // (off: switches cut)
    int changes = 0;
    camera.onProfileChanged = [&] { ++changes; };
    camera.applyProfile(a, false);
    CHECK(changes == 0);
    CHECK(camera.profile().sameSettings(a));
    CHECK(camera.shownSlot() == 0 && camera.source() == Source::Image && camera.image() == a.primary.image);
    CHECK(camera.hasImageFrame() && camera.fit() == Fit::Fit && camera.ticker() && camera.tickerStandard() == "Hello");
    camera.showSlot(1);
    CHECK(camera.shownSlot() == 1 && camera.image() == a.secondary.image && camera.hasImageFrame());
    CHECK(changes == 0); // (which shows is not the profile's)

    camera.applyProfile(b);
    CHECK(changes == 0);
    CHECK(camera.profile().sameSettings(b));
    CHECK(camera.shownSlot() == 0 && camera.image() == b.primary.image); // the new profile's primary
    CHECK(camera.transitionMs() == 1000 && camera.mirror() && camera.overlayOn() && camera.awayOn());
    CHECK(camera.tickerPortal() == "https://portal.example" && camera.hasTickerToken());
    CHECK(!camera.fading()); // off: a cut

    // A change by hand is reported; the profile has it.
    camera.setMirror(false);
    CHECK(changes == 1 && !camera.profile().mirror);
    auto spec = camera.slot(1);
    spec.kind = Source::Image;
    spec.image = box.image("missing.png");
    CHECK(camera.setSlot(1, spec).isNotEmpty()); // cannot be read: nothing changes
    CHECK(camera.slot(1).kind == Source::Browser && changes == 1);
    camera.clearSecondary();
    CHECK(!camera.profile().hasSecondary && changes == 2);
}
