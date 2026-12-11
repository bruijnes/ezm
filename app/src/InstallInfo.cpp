// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#include "InstallInfo.h"

#if JUCE_WINDOWS
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <knownfolders.h>
#include <shlobj.h>
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "ole32.lib")
#endif

namespace InstallInfo {

#if JUCE_WINDOWS
juce::File commonProgramFiles()
{
    // The known folder, not the environment (which the process's parent controls).
    PWSTR path = nullptr;
    juce::File result("C:\\Program Files\\Common Files");
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_ProgramFilesCommonX64, 0, nullptr, &path)) && path != nullptr)
        result = juce::File(juce::String(path));
    CoTaskMemFree(path);
    return result;
}
#endif

juce::String registryValue(const juce::String& name)
{
#if JUCE_WINDOWS
    return juce::WindowsRegistry::getValue(juce::String(kRegistryKey) + name, {}, juce::WindowsRegistry::WoW64_64bit);
#else
    juce::ignoreUnused(name);
    return {};
#endif
}

juce::File registeredInstallDir()
{
    const auto dir = registryValue("InstallDir").trim();
    if (dir.isEmpty() || !juce::File::isAbsolutePath(dir)) return {};
    return juce::File(dir);
}

bool isRegisteredInstall(const juce::File& exeDir)
{
    const auto registered = registeredInstallDir();
    return registered != juce::File()
        && registered.getFullPathName().equalsIgnoreCase(exeDir.getFullPathName());
}

juce::File vst3Directory()
{
    const auto dir = registryValue("VST3Dir").trim();
    if (dir.isNotEmpty() && juce::File::isAbsolutePath(dir)) return juce::File(dir);
#if JUCE_WINDOWS
    return commonProgramFiles().getChildFile("VST3");
#else
    return juce::File::getSpecialLocation(juce::File::userHomeDirectory).getChildFile(".vst3");
#endif
}

juce::File userDataDirectory()
{
#if JUCE_WINDOWS
    return juce::File::getSpecialLocation(juce::File::windowsLocalAppData).getChildFile(kUserDataSubfolder);
#else
    return juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory).getChildFile("Deep Media/EZM");
#endif
}

bool canWriteTo(const juce::File& dir)
{
    if (!dir.isDirectory()) return false;
    const auto probe = dir.getNonexistentChildFile(".ezm-write-probe", ".tmp", false);
    if (!probe.create().wasOk()) return false;
    probe.deleteFile();
    return true;
}

} // namespace InstallInfo
