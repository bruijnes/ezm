// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#include "../Test.h"

#include "Updater.h"

namespace {

// A scratch install folder with spaces in its path, removed afterwards.
struct ScratchInstall
{
    juce::File dir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                         .getNonexistentChildFile("ezm reload test", "", false);
    ScratchInstall() { dir.createDirectory(); }
    ~ScratchInstall() { dir.deleteRecursively(); }

    juce::File installed(const juce::String& path) const { return dir.getChildFile(path); }
    juce::File staged(const juce::String& path) const { return Updater::stagingDirectory(dir).getChildFile(path); }
};

void write(const juce::File& f, const juce::String& text)
{
    f.getParentDirectory().createDirectory();
    f.replaceWithText(text);
}

const char* kBundleDll = "EZM Arena Voice.vst3/Contents/x86_64-win/EZM Arena Voice.vst3";

} // namespace

TEST_CASE("updater: nothing staged is a plain restart")
{
    ScratchInstall s;
    write(s.installed("EZM.exe"), "old exe");
    CHECK(!Updater::hasPendingUpdate(s.dir));
    juce::StringArray lines;
    const auto result = Updater::applyStagedUpdate(s.dir, [&](const juce::String& l) { lines.add(l); }, 0);
    CHECK(result.replaced == 0);
    CHECK(result.failed.isEmpty());
    CHECK(s.installed("EZM.exe").loadFileAsString() == "old exe");
}

TEST_CASE("updater: staged exe and bundle replace the installed ones")
{
    ScratchInstall s;
    write(s.installed("EZM.exe"), "old exe");
    write(s.installed(kBundleDll), "old dll");
    write(s.installed("EZM Arena Voice.vst3/Contents/Resources/stale.txt"), "only in the old bundle");
    write(s.installed("EZM Voice Strip.vst3/Contents/x86_64-win/EZM Voice Strip.vst3"), "untouched");

    write(s.staged("EZM.exe"), "new exe, rebuilt"); // size and time tell builds apart
    write(s.staged(kBundleDll), "new dll, rebuilt");
    CHECK(Updater::hasPendingUpdate(s.dir));

    juce::StringArray lines;
    const auto result = Updater::applyStagedUpdate(s.dir, [&](const juce::String& l) { lines.add(l); }, 0);
    CHECK(result.replaced == 2);
    CHECK(result.failed.isEmpty());
    CHECK(s.installed("EZM.exe").loadFileAsString() == "new exe, rebuilt");
    CHECK(s.installed(Updater::kPreviousExe).loadFileAsString() == "old exe");
    CHECK(s.installed(kBundleDll).loadFileAsString() == "new dll, rebuilt");
    CHECK(!s.installed("EZM Arena Voice.vst3/Contents/Resources/stale.txt").exists()); // whole bundle replaced
    CHECK(!s.installed("EZM Arena Voice.vst3.reload-old").exists());
    CHECK(s.installed("EZM Voice Strip.vst3/Contents/x86_64-win/EZM Voice Strip.vst3").loadFileAsString() == "untouched");
    CHECK(Updater::stagingDirectory(s.dir).isDirectory()); // kept for the next build
    CHECK(Updater::stagingDirectory(s.dir).getNumberOfChildFiles(juce::File::findFilesAndDirectories) == 0);
    CHECK(!Updater::hasPendingUpdate(s.dir));
    CHECK(lines.size() >= 3);
}

TEST_CASE("updater: a staged copy identical to the install is not pending")
{
    ScratchInstall s;
    write(s.installed(kBundleDll), "same");
    s.installed("EZM Arena Voice.vst3").copyDirectoryTo(s.staged("EZM Arena Voice.vst3"));
    s.staged(kBundleDll).setLastModificationTime(s.installed(kBundleDll).getLastModificationTime());
    CHECK(!Updater::hasPendingUpdate(s.dir));

    write(s.staged("EZM Arena Voice.vst3/Contents/Resources/new.txt"), "added");
    CHECK(Updater::hasPendingUpdate(s.dir));
}

TEST_CASE("updater: a start hands a staged set over once")
{
    ScratchInstall s;
    const auto record = s.installed(Updater::kStartAttemptFile);
    write(s.installed("EZM.exe"), "old exe");
    write(s.installed(kBundleDll), "old dll");
    CHECK(!Updater::claimUpdateAtStart(s.dir)); // nothing staged: normal start
    CHECK(!record.exists());

    write(s.staged("EZM.exe"), "new exe, rebuilt");
    write(s.staged(kBundleDll), "new dll, rebuilt");
    CHECK(Updater::claimUpdateAtStart(s.dir));  // first start: hand over
    CHECK(record.existsAsFile());
    CHECK(!Updater::claimUpdateAtStart(s.dir)); // the swap failed (still staged): no second attempt

    // Partly installed: what is left was tried already.
    s.staged("EZM.exe").moveFileTo(s.installed("EZM.exe"));
    CHECK(Updater::hasPendingUpdate(s.dir));
    CHECK(!Updater::claimUpdateAtStart(s.dir));

    // A new build of one of them is a new attempt.
    write(s.staged(kBundleDll), "new dll, rebuilt again");
    CHECK(Updater::claimUpdateAtStart(s.dir));
    CHECK(!Updater::claimUpdateAtStart(s.dir));

    // Installed: the record goes, the next staged set gets its own attempt.
    const auto result = Updater::applyStagedUpdate(s.dir, [](const juce::String&) {}, 0);
    CHECK(result.failed.isEmpty());
    CHECK(!Updater::claimUpdateAtStart(s.dir));
    CHECK(!record.exists());
    write(s.staged("EZM.exe"), "next exe");
    CHECK(Updater::claimUpdateAtStart(s.dir));
}

namespace {

// An installed copy: program folder, VST3 folder and the person's folder apart.
struct ScratchInstalled
{
    juce::File root = juce::File::getSpecialLocation(juce::File::tempDirectory)
                          .getNonexistentChildFile("ezm installed test", "", false);
    Updater::Layout layout = Updater::installedLayout(root.getChildFile("Program Files/Deep Media/EZM"),
                                                      root.getChildFile("LocalAppData/Deep Media/EZM"),
                                                      root.getChildFile("Common Files/VST3"));
    ScratchInstalled()
    {
        layout.installDir.createDirectory();
        layout.vst3Dir.createDirectory();
        layout.stagingDir.createDirectory();
    }
    ~ScratchInstalled() { root.deleteRecursively(); }
};

} // namespace

TEST_CASE("updater: installed copy stages per user and installs plugins into the VST3 folder")
{
    ScratchInstalled s;
    const auto& l = s.layout;
    CHECK(l.installed);
    CHECK(l.targetFor("EZM.exe") == l.installDir.getChildFile("EZM.exe"));
    CHECK(l.targetFor("EZM Voice Strip.vst3") == l.vst3Dir.getChildFile("EZM Voice Strip.vst3"));

    write(l.installDir.getChildFile("EZM.exe"), "old exe");
    write(l.vst3Dir.getChildFile(kBundleDll), "old dll");
    write(l.stagingDir.getChildFile("EZM.exe"), "new exe, rebuilt");
    write(l.stagingDir.getChildFile(kBundleDll), "new dll, rebuilt");
    write(l.stagingDir.getChildFile("evil.dll"), "not EZM's");                       // never installed
    write(l.stagingDir.getChildFile("Other Plugin.vst3/Contents/x.vst3"), "foreign"); // not EZM's bundle
    CHECK(Updater::hasPendingUpdate(l));

    const auto result = Updater::applyStagedUpdate(l, [](const juce::String&) {}, 0);
    CHECK(result.failed.isEmpty());
    CHECK(result.replaced == 2);
    CHECK(result.installed.contains("EZM.exe"));
    CHECK(l.installDir.getChildFile("EZM.exe").loadFileAsString() == "new exe, rebuilt");
    CHECK(l.installDir.getChildFile(Updater::kPreviousExe).loadFileAsString() == "old exe");
    CHECK(l.vst3Dir.getChildFile(kBundleDll).loadFileAsString() == "new dll, rebuilt");
    CHECK(!l.installDir.getChildFile("evil.dll").exists());
    CHECK(!l.installDir.getChildFile("Other Plugin.vst3").exists());
    CHECK(!l.vst3Dir.getChildFile("Other Plugin.vst3").exists());
    // Copied, not moved: the elevated step leaves the person's folder alone ...
    CHECK(l.stagingDir.getChildFile("EZM.exe").existsAsFile());
    CHECK(!Updater::hasPendingUpdate(l)); // ... with the same size and time as installed
    // ... and the non-elevated side removes what was installed.
    Updater::removeInstalledFromStaging(l, [](const juce::String&) {});
    CHECK(!l.stagingDir.getChildFile("EZM.exe").exists());
    CHECK(!l.stagingDir.getChildFile("EZM Arena Voice.vst3").exists());
    CHECK(l.stagingDir.getChildFile("evil.dll").existsAsFile()); // not ours: not touched
}

TEST_CASE("updater: installed copy keeps its start-attempt record in the person's folder")
{
    ScratchInstalled s;
    const auto& l = s.layout;
    write(l.installDir.getChildFile("EZM.exe"), "old exe");
    write(l.stagingDir.getChildFile("EZM.exe"), "new exe, rebuilt");
    CHECK(Updater::claimUpdateAtStart(l));
    CHECK(l.stateDir.getChildFile(Updater::kStartAttemptFile).existsAsFile());
    CHECK(!l.installDir.getChildFile(Updater::kStartAttemptFile).exists());
    CHECK(!Updater::claimUpdateAtStart(l));
}

TEST_CASE("updater: only EZM's own entries are installable")
{
    ScratchInstalled s;
    const auto dir = s.layout.stagingDir;
    write(dir.getChildFile("EZM.exe"), "x");
    write(dir.getChildFile("EZMCamera.dll"), "x");
    write(dir.getChildFile("browser-extension/manifest.json"), "x");
    write(dir.getChildFile("EZM Voice Strip.vst3/Contents/a"), "x");
    write(dir.getChildFile("version.dll"), "x");
    write(dir.getChildFile("EZM.vst3"), "a file, not a bundle");
    CHECK(Updater::isInstallableEntry(dir.getChildFile("EZM.exe")));
    CHECK(Updater::isInstallableEntry(dir.getChildFile("EZMCamera.dll")));
    CHECK(Updater::isInstallableEntry(dir.getChildFile("browser-extension")));
    CHECK(Updater::isInstallableEntry(dir.getChildFile("EZM Voice Strip.vst3")));
    CHECK(!Updater::isInstallableEntry(dir.getChildFile("version.dll")));
    CHECK(!Updater::isInstallableEntry(dir.getChildFile("EZM.vst3")));
}

#if JUCE_WINDOWS
TEST_CASE("updater: installed copy refuses a staging folder that is a junction")
{
    ScratchInstalled s;
    const auto& l = s.layout;
    const auto elsewhere = s.root.getChildFile("elsewhere");
    write(elsewhere.getChildFile("EZM.exe"), "planted");
    write(l.installDir.getChildFile("EZM.exe"), "old exe");
    l.stagingDir.deleteRecursively();
    const auto cmd = "cmd /c mklink /J \"" + l.stagingDir.getFullPathName() + "\" \"" + elsewhere.getFullPathName() + "\"";
    juce::ChildProcess p;
    if (!p.start(cmd) || (p.waitForProcessToFinish(10000), !l.stagingDir.isDirectory())) return; // no mklink: skip
    const auto result = Updater::applyStagedUpdate(l, [](const juce::String&) {}, 0);
    CHECK(result.replaced == 0);
    CHECK(l.installDir.getChildFile("EZM.exe").loadFileAsString() == "old exe");
    l.stagingDir.deleteFile(); // the junction only
}
#endif
