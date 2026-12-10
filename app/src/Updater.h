// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#pragma once

#include <juce_core/juce_core.h>

#include <functional>

// Reload: restart EZM, installing a new build that was staged next to the exe first.
//
//   <install dir>\EZM.exe, <install dir>\EZM Arena Voice.vst3\..., ...
//   <install dir>\update\EZM.exe, <install dir>\update\EZM Arena Voice.vst3\...   (staged)
//
// EZM copies its own exe to %TEMP% and starts that copy with kApplyFlag. The copy waits
// for EZM to exit (so no file is locked any more), moves every entry of update\ over the
// installed one (whole folders for .vst3 bundles), keeps the previous EZM.exe as
// EZM.previous.exe, logs to <install dir>\update-log.txt and starts EZM again.
namespace Updater {

inline constexpr const char* kApplyFlag = "--ezm-apply-update";
inline constexpr const char* kStagingFolder = "update";
inline constexpr const char* kLogFile = "update-log.txt";
inline constexpr const char* kPreviousExe = "EZM.previous.exe";
// The staged files a start-up hand-over was last tried with (one "path|size|time" per line).
inline constexpr const char* kStartAttemptFile = "update-start-attempt.txt";

// Folder of the running EZM.exe.
juce::File installDirectory();
juce::File stagingDirectory(const juce::File& installDir);

// True when update\ holds an entry that differs from (or is missing in) the install:
// a file with another size or modification time, or a folder with such a file in it.
bool hasPendingUpdate(const juce::File& installDir);

// Starts the detached updater for this process. Returns an empty string, or what went
// wrong (then nothing was started and EZM should keep running).
juce::String launchReload();

// At a normal start, before any window, audio or plugin: true when update\ holds a
// pending update that was not handed to the updater at an earlier start yet. Records the
// staged files as tried, so a swap that fails (files left in update\) is not retried on
// every start: only a newly staged file allows the next automatic attempt. Removes the
// record when nothing is pending.
bool claimUpdateAtStart(const juce::File& installDir);

// At a normal start: when claimUpdateAtStart allows it, starts the updater for this
// process (as launchReload) and returns true: EZM must then quit without opening anything,
// the updater swaps the files in and starts EZM again. False: start normally.
bool handOverPendingUpdateAtStart();

// The updater (EZM started with kApplyFlag): waits for `pid` to exit, applies the
// staged update, starts EZM again. Returns the process exit code.
int runUpdater(const juce::StringArray& args);

// The steps of runUpdater, separately for tests. `log` receives one line per event.
struct ApplyResult
{
    int replaced = 0;
    juce::StringArray failed; // entries left in update\ because they could not be installed
};
ApplyResult applyStagedUpdate(const juce::File& installDir, const std::function<void(const juce::String&)>& log,
                              int retryMs = 15000);

// At a normal start: removes leftovers of an earlier reload (updater copies in %TEMP%,
// *.reload-old folders that were still locked).
void cleanUpAfterReload();

} // namespace Updater
