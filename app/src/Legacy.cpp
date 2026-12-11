// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#include "Legacy.h"

#include "InstallInfo.h"

#include <regex>

#if JUCE_WINDOWS
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <cstdio>
#endif

namespace Legacy {
namespace {

constexpr int kMaxRememberedFolders = 16;

bool sameFolder(const juce::File& a, const juce::File& b)
{
    return a.getFullPathName().equalsIgnoreCase(b.getFullPathName());
}

void addUnique(juce::Array<juce::File>& list, const juce::File& dir)
{
    for (const auto& f : list)
        if (sameFolder(f, dir)) return;
    list.add(dir);
}

juce::File systemDrive()
{
#if JUCE_WINDOWS
    return juce::File::getSpecialLocation(juce::File::windowsSystemDirectory).getParentDirectory().getParentDirectory();
#else
    return juce::File("/");
#endif
}

void print(const juce::String& line)
{
    const auto text = (line + "\r\n").toStdString();
#if JUCE_WINDOWS
    const HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD written = 0;
    if (out != nullptr && out != INVALID_HANDLE_VALUE)
        WriteFile(out, text.data(), static_cast<DWORD>(text.size()), &written, nullptr);
#else
    std::fputs(text.c_str(), stdout);
#endif
}

} // namespace

juce::PropertiesFile::Options settingsOptions()
{
    juce::PropertiesFile::Options o;
    o.applicationName = "EZM";
    o.folderName = juce::String("Deep Media") + juce::File::getSeparatorString() + "EZM";
    o.filenameSuffix = ".settings";
    o.osxLibrarySubFolder = "Application Support";
    return o;
}

juce::File userSettingsFolder()
{
    return settingsOptions().getDefaultFile().getParentDirectory();
}

juce::File oldUserSettingsFolder()
{
    return userSettingsFolder().getParentDirectory().getSiblingFile("EZM");
}

SettingsMove moveSettingsFolder(const juce::File& from, const juce::File& to)
{
    SettingsMove result;
    if (!from.isDirectory() || sameFolder(from, to)) return result;
    if (!to.exists()) {
        // The usual case: the whole folder at once (same volume: a rename).
        to.getParentDirectory().createDirectory();
        if (from.moveFileTo(to)) {
            result.moved = 1;
            result.folderRemoved = true;
            return result;
        }
    }
    if (!to.createDirectory()) return result;
    for (const auto& f : from.findChildFiles(juce::File::findFilesAndDirectories, false, "*")) {
        const auto target = to.getChildFile(f.getFileName());
        if (target.exists()) { // the new folder's data is the newer: never overwritten
            result.skipped.add(f.getFileName());
            continue;
        }
        if (f.moveFileTo(target))
            ++result.moved;
        else
            result.skipped.add(f.getFileName());
    }
    if (from.findChildFiles(juce::File::findFilesAndDirectories, false, "*").isEmpty()) result.folderRemoved = from.deleteFile();
    return result;
}

void rememberExeFolder(juce::PropertiesFile& settings)
{
    const auto folder = juce::File::getSpecialLocation(juce::File::currentExecutableFile).getParentDirectory().getFullPathName();
    auto folders = juce::StringArray::fromLines(settings.getValue(kExeFoldersKey));
    folders.removeEmptyStrings();
    for (const auto& f : folders)
        if (f.equalsIgnoreCase(folder)) return;
    folders.insert(0, folder);
    while (folders.size() > kMaxRememberedFolders) folders.remove(folders.size() - 1);
    settings.setValue(kExeFoldersKey, folders.joinIntoString("\n"));
    settings.saveIfNeeded();
}

bool isPortableEntry(const juce::File& f)
{
    const auto name = f.getFileName();
    if (name.endsWithIgnoreCase(".reload-old")) return true;
    if (f.isDirectory()) {
        if (name.startsWithIgnoreCase("EZM ") && name.endsWithIgnoreCase(".vst3")) return true;
        if (name == "browser-extension") // EZM's, by its manifest
            return f.getChildFile("manifest.json").loadFileAsString().contains("EZM");
        if (name.equalsIgnoreCase("update")) { // a staging folder: only with EZM's entries in it
            for (const auto& child : f.findChildFiles(juce::File::findFilesAndDirectories, false, "*"))
                if (child.getFileName().equalsIgnoreCase("update") || !isPortableEntry(child)) return false;
            return true;
        }
        return false;
    }
    static const juce::StringArray files{ "EZM.exe",          "EZM.previous.exe",        "EZM.failed.exe",
                                          "EZM.pdb",          "EZMCamera.dll",           "EZMCamera.pdb",
                                          "update-log.txt",   "update-start-attempt.txt", "ezm-camera-probe.exe",
                                          "ezm-virtual-probe.exe", "ezm-virtual-mic-probe.exe" };
    for (const auto& known : files)
        if (name.equalsIgnoreCase(known)) return true;
    return false;
}

bool looksLikePortableEzm(const juce::File& dir)
{
    if (!dir.isDirectory() || !dir.getChildFile("EZM.exe").existsAsFile()) return false;
    int ours = 0;
    for (const auto& f : dir.findChildFiles(juce::File::findFilesAndDirectories, false, "*"))
        if (isPortableEntry(f) && !f.getFileName().equalsIgnoreCase("EZM.exe")) ++ours;
    return ours > 0;
}

Cleanup cleanPortableFolder(const juce::File& dir)
{
    Cleanup result;
    if (!looksLikePortableEzm(dir)) return result;
    for (const auto& f : dir.findChildFiles(juce::File::findFilesAndDirectories, false, "*")) {
        if (!isPortableEntry(f)) {
            result.kept.add(f.getFileName());
            continue;
        }
        if (f.isDirectory())
            f.deleteRecursively();
        else
            f.deleteFile();
        (f.exists() ? result.kept : result.removed).add(f.getFileName());
    }
    if (dir.findChildFiles(juce::File::findFilesAndDirectories, false, "*").isEmpty())
        result.folderRemoved = dir.deleteFile();
    return result;
}

juce::Array<juce::File> foldersMentionedIn(const juce::String& text)
{
    juce::Array<juce::File> folders;
    static const std::regex path(R"(([A-Za-z]:\\(?:[^"<>|?*\r\n&;:\\]+\\)*)(?:[^"<>|?*\r\n&;:\\]+\.vst3|EZM\.exe))",
                                 std::regex::icase);
    const auto s = text.toStdString();
    for (auto it = std::sregex_iterator(s.begin(), s.end(), path); it != std::sregex_iterator(); ++it) {
        auto folder = juce::String::fromUTF8((*it)[1].str().c_str());
        if (folder.length() > 3) folder = folder.dropLastCharacters(1); // the trailing backslash, not of "C:\"
        addUnique(folders, juce::File(folder));
    }
    return folders;
}

bool isBuildOutput(const juce::File& dir)
{
    if (dir.getFullPathName().containsIgnoreCase("_artefacts")) return true; // JUCE/CMake output
    auto d = dir;
    for (int level = 0; level < 8 && d.getParentDirectory() != d; ++level, d = d.getParentDirectory())
        if (d.getChildFile("CMakeCache.txt").existsAsFile()) return true;
    return false;
}

bool passesThroughLink(const juce::File& dir)
{
#if JUCE_WINDOWS
    for (auto d = dir; d.getParentDirectory() != d; d = d.getParentDirectory()) {
        const DWORD attributes = GetFileAttributesW(d.getFullPathName().toWideCharPointer());
        if (attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) return true;
    }
    return false;
#else
    for (auto d = dir; d.getParentDirectory() != d; d = d.getParentDirectory())
        if (d.isSymbolicLink()) return true;
    return false;
#endif
}

juce::Array<juce::File> portableCandidates(const juce::Array<juce::File>& settingsFiles, const juce::File& profileDir,
                                           const juce::Array<juce::File>& exclude)
{
    juce::Array<juce::File> candidates;
    for (const auto& settingsFile : settingsFiles) {
        if (!settingsFile.existsAsFile()) continue;
        juce::PropertiesFile settings(settingsFile, settingsOptions());
        for (const auto& line : juce::StringArray::fromLines(settings.getValue(kExeFoldersKey)))
            if (line.trim().isNotEmpty() && juce::File::isAbsolutePath(line.trim())) addUnique(candidates, juce::File(line.trim()));
        for (const auto& dir : foldersMentionedIn(settingsFile.loadFileAsString())) addUnique(candidates, dir);
    }
    if (profileDir.isDirectory())
        for (const auto* name : { "EZM-test", "EZM" }) addUnique(candidates, profileDir.getChildFile(name));

    juce::Array<juce::File> result;
    for (const auto& dir : candidates) {
        bool excluded = false;
        for (const auto& e : exclude) excluded = excluded || sameFolder(dir, e);
        // Not a build tree (a developer's output folder), not through a link or junction.
        if (!excluded && looksLikePortableEzm(dir) && !isBuildOutput(dir) && !passesThroughLink(dir)) result.add(dir);
    }
    return result;
}

bool isOldDriverFolder(const juce::File& dir)
{
    if (!dir.isDirectory() || !dir.getChildFile("EZMVirtualAudio.inf").existsAsFile()) return false;
    static const juce::StringArray known{ "EZMVirtualAudio.inf", "EZMVirtualAudio.sys", "EZMVirtualAudio.cat",
                                          "package.cer",         "devcon.exe",          "install-ezm-driver.ps1",
                                          "Installeer EZM driver.cmd" };
    for (const auto& f : dir.findChildFiles(juce::File::findFilesAndDirectories, false, "*")) {
        if (f.isDirectory()) return false;
        bool ok = false;
        for (const auto& k : known) ok = ok || f.getFileName().equalsIgnoreCase(k);
        if (!ok) return false;
    }
    return true;
}

juce::File oldDriverFolder()
{
    return systemDrive().getChildFile("EZM-driver");
}

juce::File oldRecordingsFolder()
{
    return systemDrive().getChildFile("EZM-Recordings");
}

MoveResult moveRecordings(const juce::File& from, const juce::File& to)
{
    MoveResult result;
    if (!from.isDirectory() || sameFolder(from, to)) return result;
    const auto wavs = from.findChildFiles(juce::File::findFiles, false, "*.wav");
    if (!wavs.isEmpty() && !to.createDirectory()) {
        for (const auto& f : wavs) result.skipped.add(f.getFileName());
        return result;
    }
    for (const auto& f : wavs) {
        const auto target = to.getChildFile(f.getFileName());
        if (target.exists()) {
            result.skipped.add(f.getFileName());
            continue;
        }
        // Another drive possibly: moveFileTo copies and deletes then.
        if (f.moveFileTo(target))
            ++result.moved;
        else
            result.skipped.add(f.getFileName());
    }
    if (from.findChildFiles(juce::File::findFilesAndDirectories, false, "*").isEmpty()) result.folderRemoved = from.deleteFile();
    return result;
}

juce::String moveOldRecordings(const juce::File& newFolder)
{
    const auto old = oldRecordingsFolder();
    if (!old.isDirectory()) return {};
    const auto result = moveRecordings(old, newFolder);
    if (result.moved == 0) return {};
    juce::String message;
    message << result.moved << (result.moved == 1 ? " recording was" : " recordings were") << " moved from "
            << old.getFullPathName() << " to " << newFolder.getFullPathName() << ".";
    if (!result.skipped.isEmpty())
        message << "\n\nLeft in " << old.getFullPathName() << " (already in the new folder or in use): "
                << result.skipped.joinIntoString(", ");
    return message;
}

int runRemoveLegacy(const std::function<juce::StringArray()>& removeOldCamera)
{
    const auto self = juce::File::getSpecialLocation(juce::File::currentExecutableFile).getParentDirectory();

    // Old portable copies.
    juce::Array<juce::File> exclude{ self };
    if (const auto registered = InstallInfo::registeredInstallDir(); registered != juce::File()) exclude.add(registered);
    const auto profileDir = juce::File::getSpecialLocation(juce::File::userHomeDirectory);
    // The settings of the account the installer runs as; before EZM's first start after
    // the install they are still in the old folder.
    const auto settingsFile = settingsOptions().getDefaultFile();
    const juce::Array<juce::File> settingsFiles{ settingsFile, oldUserSettingsFolder().getChildFile(settingsFile.getFileName()) };
    const auto candidates = portableCandidates(settingsFiles, profileDir, exclude);
    if (candidates.isEmpty()) print("No old portable EZM folder found.");
    for (const auto& dir : candidates) {
        const auto r = cleanPortableFolder(dir);
        print("Old portable EZM in " + dir.getFullPathName() + ": removed " + r.removed.joinIntoString(", "));
        if (r.folderRemoved)
            print("  folder removed");
        else if (!r.kept.isEmpty())
            print("  folder kept, it still holds: " + r.kept.joinIntoString(", "));
    }

    // The old driver package folder.
    const auto driver = oldDriverFolder();
    if (driver.isDirectory()) {
        if (isOldDriverFolder(driver)) {
            driver.deleteRecursively();
            print(driver.exists() ? "Could not remove " + driver.getFullPathName() : "Removed " + driver.getFullPathName());
        } else {
            print("Kept " + driver.getFullPathName() + ": it holds files other than the old driver package");
        }
    }

    // The old camera installation.
    if (removeOldCamera)
        for (const auto& line : removeOldCamera()) print(line);
    return 0;
}

} // namespace Legacy
