// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#pragma once

#include <juce_data_structures/juce_data_structures.h>

#include <functional>

// Leftovers of EZM from before the installer, and how they are cleaned up.
//
// The installer runs EZM.exe kRemoveFlag (elevated) once it has installed EZM. That removes:
//  - old portable copies (a folder with EZM.exe and EZM's own files, e.g. a copied test
//    build): only EZM's own entries are deleted (isPortableEntry); the folder itself goes
//    only when nothing else is left in it. Candidates are the folders EZM recorded in the
//    installing account's settings (kExeFoldersKey), the folders of plugin paths saved in
//    its sessions, and "EZM-test" / "EZM" in its profile. Never the installed EZM's own
//    folder, a build tree (CMake/JUCE output) or a path through a link or junction.
//  - the old driver package folder <system drive>\EZM-driver, only when it holds nothing
//    but the driver package and its install scripts (isOldDriverFolder).
//  - the old camera installation "%ProgramFiles%\EZM\Camera" and HKLM\SOFTWARE\EZM
//    (VirtualCamera::removeOldInstallation, passed in as `removeOldCamera`).
// Settings and sessions are the person's data and stay: EZM moves them from %APPDATA%\EZM to
// %APPDATA%\Deep Media\EZM at its first start (moveSettingsFolder).
//
// EZM itself (as the person) moves recordings from the old <system drive>\EZM-Recordings to
// Documents\EZM\Recordings (moveRecordings) at start.
namespace Legacy {

inline constexpr const char* kRemoveFlag = "--ezm-remove-legacy";
inline constexpr const char* kExeFoldersKey = "exeFolders"; // folders EZM.exe ran from, one per line

// The settings file (sessions, camera, window...): %APPDATA%\Deep Media\EZM\EZM.settings.
juce::PropertiesFile::Options settingsOptions();
// %APPDATA%\Deep Media\EZM, and %APPDATA%\EZM of versions before the installer.
juce::File userSettingsFolder();
juce::File oldUserSettingsFolder();

struct SettingsMove
{
    int moved = 0;             // entries moved (1 when the whole folder was moved)
    juce::StringArray skipped; // already in the new folder (kept there), or could not be moved
    bool folderRemoved = false;
};
// At a normal start, before the settings are opened: moves `from` (the old folder) to
// `to`. When `to` does not exist the folder moves as a whole; otherwise each entry that
// `to` does not have yet moves, and nothing in `to` is overwritten. `from` is removed
// when it ends up empty.
SettingsMove moveSettingsFolder(const juce::File& from, const juce::File& to);

// At a normal start: records the running EZM's folder in the settings.
void rememberExeFolder(juce::PropertiesFile& settings);

// True for an entry a portable EZM folder gets from EZM or its build: EZM.exe and its
// previous/failed copies, EZMCamera.dll, the "EZM *.vst3" bundles, browser-extension\,
// update\, the update log and record, *.reload-old, EZM's probe tools and symbol files.
bool isPortableEntry(const juce::File& f);
// A folder with EZM.exe and at least one other of EZM's own entries.
bool looksLikePortableEzm(const juce::File& dir);

struct Cleanup
{
    juce::StringArray removed; // entries deleted
    juce::StringArray kept;    // entries left: not EZM's, or could not be deleted
    bool folderRemoved = false;
};
// Deletes EZM's own entries in `dir`; the folder too when nothing else is left.
Cleanup cleanPortableFolder(const juce::File& dir);

// Folders of absolute "*.vst3" and "EZM.exe" paths that occur in `text` (a settings file).
juce::Array<juce::File> foldersMentionedIn(const juce::String& text);

// Folders that may hold an old portable EZM (see above), without the excluded ones.
juce::Array<juce::File> portableCandidates(const juce::Array<juce::File>& settingsFiles, const juce::File& profileDir,
                                           const juce::Array<juce::File>& exclude);

// True when `dir` holds an EZMVirtualAudio.inf and nothing but the old driver package
// files (EZMVirtualAudio.inf/.sys/.cat, package.cer, devcon.exe and the install scripts).
bool isOldDriverFolder(const juce::File& dir);

// <system drive>\EZM-driver, <system drive>\EZM-Recordings.
juce::File oldDriverFolder();
juce::File oldRecordingsFolder();

struct MoveResult
{
    int moved = 0;
    juce::StringArray skipped; // already in the new folder, or could not be moved
    bool folderRemoved = false;
};
// Moves the *.wav files of `from` into `to` (names kept; a name that already exists in
// `to` is skipped), then removes `from` when it is empty.
MoveResult moveRecordings(const juce::File& from, const juce::File& to);

// At a normal start: moveRecordings from the old folder to DebugRecorder's. Returns a
// message for the person when something was moved, else empty.
juce::String moveOldRecordings(const juce::File& newFolder);

// The elevated cleanup (kRemoveFlag). Prints one line per action to standard output (the
// installer shows them). Returns 0.
int runRemoveLegacy(const std::function<juce::StringArray()>& removeOldCamera);

} // namespace Legacy
