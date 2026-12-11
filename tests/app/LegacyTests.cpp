// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#include "../Test.h"

#include "Legacy.h"
#include "PluginInsert.h"

namespace {

struct Scratch
{
    juce::File dir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                         .getNonexistentChildFile("ezm legacy test", "", false);
    Scratch() { dir.createDirectory(); }
    ~Scratch() { dir.deleteRecursively(); }
};

void write(const juce::File& f, const juce::String& text)
{
    f.getParentDirectory().createDirectory();
    f.replaceWithText(text);
}

} // namespace

TEST_CASE("legacy: a portable EZM folder loses only EZM's own entries")
{
    Scratch s;
    const auto ezm = s.dir.getChildFile("EZM-test");
    write(ezm.getChildFile("EZM.exe"), "exe");
    write(ezm.getChildFile("EZM.previous.exe"), "exe");
    write(ezm.getChildFile("EZMCamera.dll"), "dll");
    write(ezm.getChildFile("update-log.txt"), "log");
    write(ezm.getChildFile("EZM Voice Strip.vst3/Contents/x86_64-win/EZM Voice Strip.vst3"), "dll");
    write(ezm.getChildFile("browser-extension/manifest.json"), "{\"name\": \"EZM Camera\"}");
    write(ezm.getChildFile("update/EZM.exe"), "staged");
    write(ezm.getChildFile("tunnel-fix.ps1"), "someone else's script");
    CHECK(Legacy::looksLikePortableEzm(ezm));

    const auto r = Legacy::cleanPortableFolder(ezm);
    CHECK(r.removed.size() == 7);
    CHECK(r.kept.size() == 1 && r.kept[0] == "tunnel-fix.ps1");
    CHECK(!r.folderRemoved);
    CHECK(ezm.getChildFile("tunnel-fix.ps1").existsAsFile());
    CHECK(!ezm.getChildFile("EZM.exe").exists());
    CHECK(!ezm.getChildFile("update").exists());

    // Without the foreign file the folder goes too.
    const auto clean = s.dir.getChildFile("EZM");
    write(clean.getChildFile("EZM.exe"), "exe");
    write(clean.getChildFile("EZMCamera.dll"), "dll");
    CHECK(Legacy::cleanPortableFolder(clean).folderRemoved);
    CHECK(!clean.exists());
}

TEST_CASE("legacy: folders that are not a portable EZM are left alone")
{
    Scratch s;
    const auto lone = s.dir.getChildFile("Downloads");
    write(lone.getChildFile("EZM.exe"), "just an exe among other files");
    write(lone.getChildFile("holiday.jpg"), "x");
    CHECK(!Legacy::looksLikePortableEzm(lone)); // EZM.exe alone is no proof
    CHECK(Legacy::cleanPortableFolder(lone).removed.isEmpty());
    CHECK(lone.getChildFile("EZM.exe").existsAsFile());

    const auto noExe = s.dir.getChildFile("Plugins");
    write(noExe.getChildFile("EZMCamera.dll"), "x");
    CHECK(!Legacy::looksLikePortableEzm(noExe));
}
TEST_CASE("legacy: candidates come from the settings and the profile, not from build trees")
{
    Scratch s;
    const auto profile = s.dir.getChildFile("Users/someone");
    const auto portable = profile.getChildFile("EZM-test");
    write(portable.getChildFile("EZM.exe"), "exe");
    write(portable.getChildFile("EZMCamera.dll"), "dll");
    const auto installed = s.dir.getChildFile("Program Files/Deep Media/EZM");
    write(installed.getChildFile("EZM.exe"), "exe");
    write(installed.getChildFile("EZMCamera.dll"), "dll");
    const auto recorded = s.dir.getChildFile("Elsewhere/ezm build");
    write(recorded.getChildFile("EZM.exe"), "exe");
    write(recorded.getChildFile("update-log.txt"), "log");
    const auto buildTree = s.dir.getChildFile("src/build/app/EZM_artefacts/Release"); // a developer's build output
    write(buildTree.getChildFile("EZM.exe"), "exe");
    write(buildTree.getChildFile("EZMCamera.dll"), "dll");
    write(s.dir.getChildFile("src/build/CMakeCache.txt"), "cache");

    const auto settingsFile = s.dir.getChildFile("EZM.settings");
    {
        juce::PropertiesFile settings(settingsFile, Legacy::settingsOptions());
        settings.setValue(Legacy::kExeFoldersKey, recorded.getFullPathName() + "\n" + installed.getFullPathName() + "\n"
                                                      + buildTree.getFullPathName());
        settings.saveIfNeeded();
    }
    const auto found = Legacy::portableCandidates({ settingsFile, s.dir.getChildFile("missing.settings") }, profile,
                                                  { installed });
    CHECK(found.size() == 2);
    CHECK(!found.contains(buildTree));
    CHECK(found.contains(recorded));
    CHECK(found.contains(portable));
    CHECK(!found.contains(installed));
}

TEST_CASE("legacy: folders of plugin paths in a settings text")
{
    const juce::String text = "<VALUE name=\"session\" val=\"&lt;plugin path=&quot;C:\\Users\\x\\EZM-test\\EZM Voice "
                              "Strip.vst3&quot; state=&quot;abc&quot;/&gt;\"/> D:\\EZM.exe C:\\Program Files\\Common "
                              "Files\\VST3\\Other.vst3";
#if JUCE_WINDOWS // Windows paths
    const auto folders = Legacy::foldersMentionedIn(text);
    juce::StringArray names;
    for (const auto& f : folders) names.add(f.getFullPathName());
    CHECK(names.contains("C:\\Users\\x\\EZM-test"));
    CHECK(names.contains(juce::File("D:\\").getFullPathName())); // JUCE's spelling of a drive root
    CHECK(names.contains("C:\\Program Files\\Common Files\\VST3"));
    CHECK(folders.size() == 3);
#else
    juce::ignoreUnused(text);
#endif
}

TEST_CASE("legacy: the old driver folder only when it holds the driver package alone")
{
    Scratch s;
    const auto drv = s.dir.getChildFile("EZM-driver");
    for (const auto* name : { "EZMVirtualAudio.inf", "EZMVirtualAudio.sys", "ezmvirtualaudio.cat", "package.cer",
                              "devcon.exe", "Installeer EZM driver.cmd" })
        write(drv.getChildFile(name), "x");
    CHECK(Legacy::isOldDriverFolder(drv));
    write(drv.getChildFile("notes.txt"), "mine");
    CHECK(!Legacy::isOldDriverFolder(drv));
    drv.getChildFile("notes.txt").deleteFile();
    drv.getChildFile("EZMVirtualAudio.inf").deleteFile();
    CHECK(!Legacy::isOldDriverFolder(drv)); // no driver in it: not ours to judge
}

TEST_CASE("legacy: recordings move to the new folder without overwriting")
{
    Scratch s;
    const auto from = s.dir.getChildFile("EZM-Recordings");
    const auto to = s.dir.getChildFile("Documents/EZM/Recordings");
    write(from.getChildFile("2026-12-01 10-00-00 inputs.wav"), "a");
    write(from.getChildFile("2026-12-01 10-00-00 outputs.wav"), "b");
    write(to.getChildFile("2026-12-01 10-00-00 outputs.wav"), "already here");
    write(from.getChildFile("readme.txt"), "not a recording");

    auto r = Legacy::moveRecordings(from, to);
    CHECK(r.moved == 1);
    CHECK(r.skipped.size() == 1);
    CHECK(to.getChildFile("2026-12-01 10-00-00 inputs.wav").loadFileAsString() == "a");
    CHECK(to.getChildFile("2026-12-01 10-00-00 outputs.wav").loadFileAsString() == "already here");
    CHECK(from.isDirectory()); // still holds the skipped file and readme

    from.getChildFile("readme.txt").deleteFile();
    from.getChildFile("2026-12-01 10-00-00 outputs.wav").deleteFile();
    r = Legacy::moveRecordings(from, to);
    CHECK(r.folderRemoved);
    CHECK(!from.exists());
}

TEST_CASE("legacy: the settings folder moves to Deep Media\\EZM, never over newer data")
{
    Scratch s;
    const auto old = s.dir.getChildFile("AppData/EZM");
    const auto fresh = s.dir.getChildFile("AppData/Deep Media/EZM");
    write(old.getChildFile("EZM.settings"), "old settings");
    write(old.getChildFile("sessions/a.xml"), "session");

    // Nothing new yet: the whole folder moves.
    auto r = Legacy::moveSettingsFolder(old, fresh);
    CHECK(r.folderRemoved);
    CHECK(!old.exists());
    CHECK(fresh.getChildFile("EZM.settings").loadFileAsString() == "old settings");
    CHECK(fresh.getChildFile("sessions/a.xml").loadFileAsString() == "session");

    // An old folder again (an old EZM ran meanwhile): only what the new one lacks moves.
    write(old.getChildFile("EZM.settings"), "older settings");
    write(old.getChildFile("extra.txt"), "extra");
    r = Legacy::moveSettingsFolder(old, fresh);
    CHECK(r.moved == 1);
    CHECK(r.skipped.size() == 1);
    CHECK(fresh.getChildFile("EZM.settings").loadFileAsString() == "old settings");
    CHECK(fresh.getChildFile("extra.txt").existsAsFile());
    CHECK(old.getChildFile("EZM.settings").existsAsFile());
    CHECK(!r.folderRemoved);

    // Nothing old: nothing happens.
    r = Legacy::moveSettingsFolder(s.dir.getChildFile("AppData/none"), fresh);
    CHECK(r.moved == 0);
}

TEST_CASE("plugins: a saved path that moved is found by name")
{
    Scratch s;
    const auto oldPath = s.dir.getChildFile("EZM-test/EZM Voice Strip.vst3");
    const auto vst3 = s.dir.getChildFile("Common Files/VST3");
    const auto installed = vst3.getChildFile("EZM Voice Strip.vst3");
    write(installed.getChildFile("Contents/x86_64-win/EZM Voice Strip.vst3"), "dll");
    const auto vendor = vst3.getChildFile("Vendor/Other.vst3");
    write(vendor.getChildFile("Contents/x"), "dll");
    const juce::Array<juce::File> folders{ s.dir.getChildFile("exe dir"), vst3 };

    CHECK(locatePlugin(oldPath.getFullPathName(), folders) == installed);         // moved: found by name
    CHECK(locatePlugin(installed.getFullPathName(), folders) == installed);       // exists: as saved
    CHECK(locatePlugin(s.dir.getChildFile("x/Other.vst3").getFullPathName(), folders) == vendor); // a vendor subfolder
    const auto missing = s.dir.getChildFile("x/Gone.vst3");
    CHECK(locatePlugin(missing.getFullPathName(), folders) == missing);           // not found: the saved path
    write(oldPath.getChildFile("Contents/x"), "the old copy still exists");
    CHECK(locatePlugin(oldPath.getFullPathName(), folders) == oldPath);
}
