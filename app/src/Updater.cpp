// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#include "Updater.h"

#if JUCE_WINDOWS
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <csignal>
#include <unistd.h>
#endif

namespace Updater {
namespace {

constexpr const char* kExeName = "EZM.exe";
constexpr const char* kAsideSuffix = ".reload-old";
constexpr const char* kHelperPrefix = "ezm-reload-"; // no "update"/"setup" in the name: no installer heuristics
constexpr int kExitWaitMs = 60000;                    // EZM saves and releases its plugins before it exits
constexpr juce::int64 kMaxLogBytes = 1024 * 1024;

int currentProcessId()
{
#if JUCE_WINDOWS
    return static_cast<int>(GetCurrentProcessId());
#else
    return static_cast<int>(getpid());
#endif
}

juce::String timeText(juce::Time t)
{
    return t.formatted("%Y-%m-%d %H:%M:%S");
}

bool deleteAll(const juce::File& f)
{
    if (f.isDirectory())
        f.deleteRecursively();
    else
        f.deleteFile();
    return !f.exists();
}

// Size, time and (for binaries) version of a file, or a summary of a bundle folder.
juce::String describe(const juce::File& f)
{
    if (!f.exists()) return "(none)";
    auto binary = [](const juce::File& file) {
        return file.hasFileExtension("exe;dll;vst3");
    };
    auto one = [](const juce::File& file) {
        juce::String s;
        s << file.getSize() << " bytes, " << timeText(file.getLastModificationTime());
#if JUCE_WINDOWS
        if (const auto v = file.getVersion(); v.isNotEmpty()) s << ", version " << v;
#endif
        return s;
    };
    if (!f.isDirectory()) return one(f);

    juce::String s;
    juce::Time newest;
    int count = 0;
    for (const auto& entry : juce::RangedDirectoryIterator(f, true, "*", juce::File::findFiles)) {
        ++count;
        const auto file = entry.getFile();
        newest = std::max(newest, file.getLastModificationTime());
        if (binary(file)) s << "; " << file.getRelativePathFrom(f) << ": " << one(file);
    }
    return juce::String(count) + " files, newest " + timeText(newest) + s;
}

bool sameFile(const juce::File& staged, const juce::File& installed)
{
    return installed.existsAsFile() && staged.getSize() == installed.getSize()
        && staged.getLastModificationTime() == installed.getLastModificationTime();
}

bool differs(const juce::File& staged, const juce::File& installed)
{
    if (!staged.isDirectory()) return !sameFile(staged, installed);
    if (!installed.isDirectory()) return true;
    for (const auto& entry : juce::RangedDirectoryIterator(staged, true, "*", juce::File::findFiles)) {
        const auto file = entry.getFile();
        if (!sameFile(file, installed.getChildFile(file.getRelativePathFrom(staged)))) return true;
    }
    return false;
}

std::vector<juce::File> stagedEntries(const juce::File& staging)
{
    std::vector<juce::File> list;
    if (!staging.isDirectory()) return list;
    for (const auto& f : staging.findChildFiles(juce::File::findFilesAndDirectories, false, "*"))
        if (!f.getFileName().endsWith(kAsideSuffix)) list.push_back(f);
    return list;
}

// One attempt: the installed entry goes aside, the staged one takes its place.
bool tryReplace(const juce::File& staged, const juce::File& target, const juce::File& aside, juce::String& error)
{
    if (target.exists()) {
        if (aside.exists() && !deleteAll(aside)) {
            error = "cannot remove " + aside.getFullPathName();
            return false;
        }
        if (!target.moveFileTo(aside)) {
            error = "cannot move " + target.getFileName() + " aside (still in use?)";
            return false;
        }
    }
    if (staged.moveFileTo(target)) return true;

    // Not on the same volume (or a moved folder is locked): copy instead.
    const bool copied = staged.isDirectory() ? staged.copyDirectoryTo(target) : staged.copyFileTo(target);
    if (copied) {
        deleteAll(staged);
        return true;
    }
    deleteAll(target);
    if (aside.exists()) aside.moveFileTo(target); // put the installed one back
    error = "cannot move " + staged.getFileName() + " into place (in use?)";
    return false;
}

// Waits for the EZM that asked for the reload; ends it if it hangs on the way out.
void waitForExit(int pid, const std::function<void(const juce::String&)>& log)
{
    if (pid <= 0) return;
#if JUCE_WINDOWS
    HANDLE process = OpenProcess(SYNCHRONIZE | PROCESS_TERMINATE, FALSE, static_cast<DWORD>(pid));
    if (process == nullptr) {
        log("EZM (pid " + juce::String(pid) + ") has already exited");
        return;
    }
    const auto start = juce::Time::getMillisecondCounter();
    if (WaitForSingleObject(process, kExitWaitMs) == WAIT_TIMEOUT) {
        log("EZM did not exit within " + juce::String(kExitWaitMs / 1000) + " s: ending it (its session was saved)");
        TerminateProcess(process, 1);
        WaitForSingleObject(process, 10000);
    }
    CloseHandle(process);
    log("EZM exited after " + juce::String(juce::Time::getMillisecondCounter() - start) + " ms");
#else
    const auto start = juce::Time::getMillisecondCounter();
    while (kill(pid, 0) == 0) {
        if (juce::Time::getMillisecondCounter() - start > static_cast<juce::uint32>(kExitWaitMs)) {
            log("EZM did not exit in time: ending it");
            kill(pid, SIGKILL);
            juce::Thread::sleep(500);
            break;
        }
        juce::Thread::sleep(50);
    }
    log("EZM exited after " + juce::String(juce::Time::getMillisecondCounter() - start) + " ms");
#endif
}

void appendLog(const juce::File& installDir, const juce::String& line)
{
    const auto logFile = installDir.getChildFile(kLogFile);
    logFile.appendText(timeText(juce::Time::getCurrentTime()) + "  " + line + "\r\n", false, false, "\r\n");
}

// One line per staged file (bundles file by file): what a start-up attempt was made with.
juce::StringArray stagedFingerprint(const juce::File& installDir)
{
    const auto staging = stagingDirectory(installDir);
    juce::StringArray lines;
    auto add = [&](const juce::File& f) {
        lines.add(f.getRelativePathFrom(staging).replaceCharacter('\\', '/') + "|" + juce::String(f.getSize()) + "|"
                  + juce::String(f.getLastModificationTime().toMilliseconds()));
    };
    for (const auto& staged : stagedEntries(staging)) {
        if (!staged.isDirectory()) {
            add(staged);
            continue;
        }
        for (const auto& entry : juce::RangedDirectoryIterator(staged, true, "*", juce::File::findFiles))
            add(entry.getFile());
    }
    lines.sort(true);
    return lines;
}

bool startEzm(const juce::File& installDir, const std::function<void(const juce::String&)>& log)
{
    const auto exe = installDir.getChildFile(kExeName);
    const auto previous = installDir.getChildFile(kPreviousExe);
    installDir.setAsCurrentWorkingDirectory(); // as when started from Explorer
    if (exe.existsAsFile() && exe.startAsProcess()) {
        log("Started " + exe.getFullPathName());
        return true;
    }
    log("ERROR: could not start " + exe.getFullPathName());
    if (!previous.existsAsFile()) return false;

    // The new build does not even start: go back to the previous one.
    const auto failed = installDir.getChildFile("EZM.failed.exe");
    deleteAll(failed);
    if (exe.exists()) exe.moveFileTo(failed);
    if (!previous.moveFileTo(exe)) {
        log("ERROR: could not restore " + juce::String(kPreviousExe));
        return false;
    }
    log("Rolled back to the previous EZM.exe (the new one is kept as EZM.failed.exe)");
    if (exe.startAsProcess()) {
        log("Started " + exe.getFullPathName());
        return true;
    }
    log("ERROR: could not start the previous EZM.exe either");
    return false;
}

} // namespace

juce::File installDirectory()
{
    return juce::File::getSpecialLocation(juce::File::currentExecutableFile).getParentDirectory();
}

juce::File stagingDirectory(const juce::File& installDir)
{
    return installDir.getChildFile(kStagingFolder);
}

bool hasPendingUpdate(const juce::File& installDir)
{
    for (const auto& staged : stagedEntries(stagingDirectory(installDir)))
        if (differs(staged, installDir.getChildFile(staged.getFileName()))) return true;
    return false;
}

juce::String launchReload()
{
    const auto exe = juce::File::getSpecialLocation(juce::File::currentExecutableFile);
    const int pid = currentProcessId();
    // A copy outside the install folder, so the updater does not lock the EZM.exe it replaces.
    const auto helper = juce::File::getSpecialLocation(juce::File::tempDirectory)
                            .getChildFile(kHelperPrefix + juce::String(pid) + ".exe");
    if (!exe.copyFileTo(helper)) return "Could not copy EZM to " + helper.getFullPathName() + ".";

    auto dir = exe.getParentDirectory().getFullPathName();
    if (dir.endsWithChar('\\') || dir.endsWithChar('/')) dir << "."; // a trailing backslash would escape the quote
    const auto params = juce::String(kApplyFlag) + " " + dir.quoted() + " " + juce::String(pid);
    if (!helper.startAsProcess(params)) return "Could not start " + helper.getFullPathName() + ".";
    return {};
}

bool claimUpdateAtStart(const juce::File& installDir)
{
    const auto record = installDir.getChildFile(kStartAttemptFile);
    if (!hasPendingUpdate(installDir)) {
        record.deleteFile(); // installed (or nothing staged): a later set gets its own attempt
        return false;
    }
    juce::StringArray tried;
    record.readLines(tried);
    const auto staged = stagedFingerprint(installDir);
    bool anythingNew = false;
    for (const auto& line : staged)
        if (!tried.contains(line)) anythingNew = true;
    if (!anythingNew) return false; // what is left was tried before (and failed): start normally

    for (const auto& line : staged) tried.addIfNotAlreadyThere(line);
    tried.removeEmptyStrings();
    return record.replaceWithText(tried.joinIntoString("\n") + "\n"); // not recorded: no attempt (no loop)
}

bool handOverPendingUpdateAtStart()
{
    const auto installDir = installDirectory();
    if (!claimUpdateAtStart(installDir)) return false;
    appendLog(installDir, "---- Start: staged update in " + stagingDirectory(installDir).getFullPathName()
                              + ", handing over to the updater before opening EZM");
    if (const auto error = launchReload(); error.isNotEmpty()) {
        appendLog(installDir, "ERROR: " + error + " Starting the installed EZM.");
        return false;
    }
    return true;
}

ApplyResult applyStagedUpdate(const juce::File& installDir, const std::function<void(const juce::String&)>& log,
                              int retryMs)
{
    ApplyResult result;
    const auto entries = stagedEntries(stagingDirectory(installDir));
    if (entries.empty()) {
        log("Nothing staged in " + stagingDirectory(installDir).getFullPathName() + ": plain restart");
        return result;
    }

    for (const auto& staged : entries) {
        const auto name = staged.getFileName();
        const auto target = installDir.getChildFile(name);
        const bool isExe = name.equalsIgnoreCase(kExeName);
        // The previous EZM.exe stays as EZM.previous.exe; other entries only until they are replaced.
        const auto aside = isExe ? installDir.getChildFile(kPreviousExe) : installDir.getChildFile(name + kAsideSuffix);
        log(name + ": " + describe(target) + "  ->  " + describe(staged));

        const auto deadline = juce::Time::getMillisecondCounter() + static_cast<juce::uint32>(std::max(0, retryMs));
        juce::String error;
        bool ok = false;
        for (int attempt = 1;; ++attempt) {
            if (tryReplace(staged, target, aside, error)) {
                ok = true;
                if (attempt > 1) log("  succeeded on attempt " + juce::String(attempt));
                break;
            }
            if (juce::Time::getMillisecondCounter() >= deadline) break;
            if (attempt == 1) log("  " + error + ": retrying");
            juce::Thread::sleep(250);
        }
        if (!ok) {
            log("  ERROR: " + error + "; left in " + kStagingFolder + "\\ for the next reload");
            result.failed.add(name);
            continue;
        }
        ++result.replaced;
        if (isExe)
            log("  previous version kept as " + juce::String(kPreviousExe));
        else if (aside.exists() && !deleteAll(aside))
            log("  note: could not remove " + aside.getFileName() + " (removed at the next start)");
    }
    log(juce::String(result.replaced) + " replaced, " + juce::String(result.failed.size()) + " failed");
    return result;
}

int runUpdater(const juce::StringArray& args)
{
    const int flag = args.indexOf(kApplyFlag);
    if (flag < 0 || flag + 1 >= args.size()) return 2;
    const juce::File installDir(args[flag + 1].unquoted());
    const int pid = args[flag + 2].getIntValue();
    if (!juce::File::isAbsolutePath(args[flag + 1].unquoted()) || !installDir.isDirectory()) return 2;

    // Do not hold the install folder as the working directory while replacing its contents.
    juce::File::getSpecialLocation(juce::File::tempDirectory).setAsCurrentWorkingDirectory();

    const auto logFile = installDir.getChildFile(kLogFile);
    if (logFile.getSize() > kMaxLogBytes) logFile.deleteFile();
    auto log = [&installDir](const juce::String& line) { appendLog(installDir, line); };
    log("---- Reload: updater " + juce::File::getSpecialLocation(juce::File::currentExecutableFile).getFullPathName()
        + " for EZM pid " + juce::String(pid) + " in " + installDir.getFullPathName());

    waitForExit(pid, log);
    const auto result = applyStagedUpdate(installDir, log);
    const bool started = startEzm(installDir, log);
    return started ? (result.failed.isEmpty() ? 0 : 3) : 4;
}

void cleanUpAfterReload()
{
    const int pid = currentProcessId();
    const auto temp = juce::File::getSpecialLocation(juce::File::tempDirectory);
    for (const auto& f : temp.findChildFiles(juce::File::findFiles, false, juce::String(kHelperPrefix) + "*.exe"))
        if (f.getFileNameWithoutExtension() != kHelperPrefix + juce::String(pid)) f.deleteFile(); // fails while running: fine

    const auto installDir = installDirectory();
    for (const auto& f : installDir.findChildFiles(juce::File::findFilesAndDirectories, false,
                                                   juce::String("*") + kAsideSuffix))
        deleteAll(f);
}

} // namespace Updater
