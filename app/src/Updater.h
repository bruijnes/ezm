// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#pragma once

#include <juce_core/juce_core.h>

#include <functional>

// Reload: restart EZM, installing a new build that was staged first.
//
// Portable copy (EZM.exe in a folder the person can write, e.g. a copied build):
//
//   <install dir>\EZM.exe, <install dir>\EZM Arena Voice.vst3\..., ...
//   <install dir>\update\EZM.exe, <install dir>\update\EZM Arena Voice.vst3\...   (staged)
//
//   EZM copies its own exe to %TEMP% and starts that copy with kApplyFlag. The copy waits
//   for EZM to exit (so no file is locked any more), moves every entry of update\ over the
//   installed one (whole folders for .vst3 bundles), keeps the previous EZM.exe as
//   EZM.previous.exe, logs to <install dir>\update-log.txt and starts EZM again.
//
// Installed copy (InstallInfo.h: "%ProgramFiles%\Deep Media\EZM", only administrators can
// write there; the plugins are in "%CommonProgramFiles%\VST3"):
//
//   %LOCALAPPDATA%\Deep Media\EZM\update\EZM.exe, ...\update\EZM Arena Voice.vst3\...  (staged)
//   %LOCALAPPDATA%\Deep Media\EZM\update-log.txt   (the updater's own steps)
//   <install dir>\update-log.txt                  (what the elevated step installed)
//
//   The same %TEMP% copy (not elevated) waits for EZM to exit and then starts the
//   installed EZM.exe elevated (UAC prompt) with kInstallFlag and no other argument. That
//   process works out every path itself (its own folder, the registry, its user's
//   %LOCALAPPDATA%), installs only EZM's own entries (EZM.exe, EZMCamera.dll,
//   browser-extension, "EZM *.vst3"), refuses links and junctions, and copies (never
//   moves) so the installed files get the ACL of Program Files. It never writes to the
//   person's folders. Back in the non-elevated copy, what was installed is removed from
//   update\, and EZM is started again as the person (not elevated).
//
// Per user rather than %ProgramData%: only the person who approves the UAC prompt can put
// files in the folder that the elevated step installs from, so a second account on the
// PC cannot slip a build into Program Files through someone else's Reload. An approval
// with another administrator's credentials (a standard account) runs the elevated step as
// that administrator, who has nothing staged: Reload then just restarts EZM.
namespace Updater {

inline constexpr const char* kApplyFlag = "--ezm-apply-update";
inline constexpr const char* kInstallFlag = "--ezm-install-update"; // elevated, installed copy only
inline constexpr const char* kStagingFolder = "update";
inline constexpr const char* kLogFile = "update-log.txt";
inline constexpr const char* kPreviousExe = "EZM.previous.exe";
// The staged files a start-up hand-over was last tried with (one "path|size|time" per line).
inline constexpr const char* kStartAttemptFile = "update-start-attempt.txt";

// Where the pieces of one EZM are.
struct Layout
{
    juce::File installDir; // EZM.exe and its files
    juce::File stagingDir; // staged builds
    juce::File stateDir;   // the updater's log and start-attempt record (written by the person)
    juce::File vst3Dir;    // where the "*.vst3" bundles are installed
    bool installed = false; // installed copy (see above): elevated, whitelisted, copied

    juce::File targetFor(const juce::String& entryName) const;
};

// Everything in one folder, staging in <dir>\update (a portable copy).
Layout portableLayout(const juce::File& installDir);
// An installed copy: staging and state in `userDir`, plugins in `vst3Dir`.
Layout installedLayout(const juce::File& installDir, const juce::File& userDir, const juce::File& vst3Dir);
// The layout of the EZM in `installDir`: installed when it is the registered InstallDir
// or EZM cannot write there; portable otherwise.
Layout layoutFor(const juce::File& installDir);
// The layout of the running EZM.
Layout currentLayout();

// True when an installed copy accepts a staged entry with this name (EZM's own files only).
bool isInstallableEntry(const juce::File& staged);

// Folder of the running EZM.exe.
juce::File installDirectory();
// Portable layout's staging folder (<dir>\update).
juce::File stagingDirectory(const juce::File& installDir);

// True when the staging folder holds an entry that differs from (or is missing in) the
// install: a file with another size or modification time, or a folder with such a file in it.
bool hasPendingUpdate(const Layout& layout);
bool hasPendingUpdate(const juce::File& installDir); // portable layout

// Starts the detached updater for this process. Returns an empty string, or what went
// wrong (then nothing was started and EZM should keep running).
juce::String launchReload();

// At a normal start, before any window, audio or plugin: true when the staging folder
// holds a pending update that was not handed to the updater at an earlier start yet.
// Records the staged files as tried, so a swap that fails (files left staged) is not
// retried on every start: only a newly staged file allows the next automatic attempt.
// Removes the record when nothing is pending.
bool claimUpdateAtStart(const Layout& layout);
bool claimUpdateAtStart(const juce::File& installDir); // portable layout

// At a normal start of a portable copy: when claimUpdateAtStart allows it, starts the
// updater for this process (as launchReload) and returns true: EZM must then quit without
// opening anything, the updater swaps the files in and starts EZM again. False: start
// normally. An installed copy always starts normally: it installs a staged build only
// when the person clicks Reload (the Reload button lights up).
bool handOverPendingUpdateAtStart();

// The updater (EZM started with kApplyFlag): waits for `pid` to exit, applies the
// staged update (elevated for an installed copy), starts EZM again. Returns the exit code.
int runUpdater(const juce::StringArray& args);

// The elevated step (EZM started with kInstallFlag from its install folder). Installs what
// is staged for the user it runs as. `afterApply` gets the names of the installed entries.
// Returns the process exit code: 0 all installed, 2 refused (not an installed copy or an
// unsafe staging folder), 3 some entries failed.
int runInstallUpdate(const std::function<void(const juce::StringArray&)>& afterApply);

// The steps of runUpdater, separately for tests. `log` receives one line per event.
struct ApplyResult
{
    int replaced = 0;
    juce::StringArray installed; // names of the entries that were installed
    juce::StringArray failed;    // entries left staged because they could not be installed
};
ApplyResult applyStagedUpdate(const Layout& layout, const std::function<void(const juce::String&)>& log,
                              int retryMs = 15000);
ApplyResult applyStagedUpdate(const juce::File& installDir, const std::function<void(const juce::String&)>& log,
                              int retryMs = 15000); // portable layout

// Installed copy, after the elevated step: removes the staged entries that are now
// installed (same size and time), so that Reload no longer shows an update.
void removeInstalledFromStaging(const Layout& layout, const std::function<void(const juce::String&)>& log);

// At a normal start: removes leftovers of an earlier reload (updater copies in %TEMP%,
// *.reload-old folders that were still locked).
void cleanUpAfterReload();

} // namespace Updater
