// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#pragma once

#include <juce_core/juce_core.h>

// Where EZM is installed. The installer (installer/ezm.nsi) installs EZM per machine in
// "%ProgramFiles%\Deep Media\EZM", its VST3 plugins in "%CommonProgramFiles%\VST3", and
// writes HKLM\SOFTWARE\Deep Media\EZM (64-bit view):
//
//   InstallDir           the install folder (EZM.exe)
//   Version, Build       "0.2.0", "2026-12-11 10:00 abc1234"
//   VST3Dir              where the plugin bundles went
//   InstalledComponents  "camera;driver" (what was ticked)
//
// An EZM.exe in that InstallDir is an installed copy: it cannot write its own folder, so
// Reload stages updates per user (Updater.h) and installs them elevated. Any other
// folder (a copied build) is a portable copy, as before.
namespace InstallInfo {

inline constexpr const char* kRegistryKey = "HKEY_LOCAL_MACHINE\\SOFTWARE\\Deep Media\\EZM\\";
// Per-user data of an installed copy (staged updates, the update log), not settings:
// those stay in %APPDATA%\Deep Media\EZM (Legacy.h).
inline constexpr const char* kUserDataSubfolder = "Deep Media\\EZM";

// A value under kRegistryKey (64-bit view); empty when absent or not on Windows.
juce::String registryValue(const juce::String& name);

// The registered InstallDir, or an invalid File when EZM is not installed.
juce::File registeredInstallDir();

// True when `exeDir` is the registered InstallDir.
bool isRegisteredInstall(const juce::File& exeDir);

// The registered VST3Dir, else the standard "%CommonProgramFiles%\VST3".
juce::File vst3Directory();

#if JUCE_WINDOWS
// "C:\Program Files\Common Files" (the 64-bit known folder).
juce::File commonProgramFiles();
#endif

// "%LOCALAPPDATA%\Deep Media\EZM".
juce::File userDataDirectory();

// True when a file can be created in `dir` (a quick probe, removed again).
bool canWriteTo(const juce::File& dir);

} // namespace InstallInfo
