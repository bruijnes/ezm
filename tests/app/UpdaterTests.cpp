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
