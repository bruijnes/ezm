// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#include "Updater.h"

#include "InstallInfo.h"

#if JUCE_WINDOWS
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>
#else
#include <csignal>
#include <unistd.h>
#endif

namespace Updater {
namespace {

constexpr const char* kExeName = "EZM.exe";
constexpr const char* kCameraDll = "EZMCamera.dll";
constexpr const char* kBrowserExtension = "browser-extension";
constexpr const char* kAsideSuffix = ".reload-old";
constexpr const char* kHelperPrefix = "ezm-reload-"; // no "update"/"setup" in the name: no installer heuristics
constexpr int kExitWaitMs = 60000;                    // EZM saves and releases its plugins before it exits
constexpr int kElevatedWaitMs = 10 * 60 * 1000;       // the UAC prompt waits for the person
constexpr juce::int64 kMaxLogBytes = 1024 * 1024;

using Log = std::function<void(const juce::String&)>;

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

std::vector<juce::File> stagedEntries(const Layout& layout)
{
    std::vector<juce::File> list;
    if (!layout.stagingDir.isDirectory()) return list;
    for (const auto& f : layout.stagingDir.findChildFiles(juce::File::findFilesAndDirectories, false, "*")) {
        if (f.getFileName().endsWith(kAsideSuffix)) continue;
        if (layout.installed && !isInstallableEntry(f)) continue; // not EZM's own: never installed
        list.push_back(f);
    }
    return list;
}

#if JUCE_WINDOWS
// The path a handle really refers to ("\\?\C:\..."), links and junctions resolved.
juce::String finalPath(HANDLE h)
{
    std::vector<wchar_t> buffer(32768);
    const DWORD n = GetFinalPathNameByHandleW(h, buffer.data(), static_cast<DWORD>(buffer.size()),
                                              FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    if (n == 0 || n >= buffer.size()) return {};
    return juce::String(buffer.data());
}

HANDLE openNoFollow(const juce::File& f, bool directory)
{
    return CreateFileW(f.getFullPathName().toWideCharPointer(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                       FILE_FLAG_OPEN_REPARSE_POINT | (directory ? FILE_FLAG_BACKUP_SEMANTICS : 0u), nullptr);
}
#endif

// The real path of the staging folder, after checking that neither it nor its two parent
// folders ("Deep Media\EZM") is a link or junction. Empty (and `error`): unsafe.
juce::String checkedStagingRoot(const Layout& layout, juce::String& error)
{
#if JUCE_WINDOWS
    auto dir = layout.stagingDir;
    for (int level = 0; level < 3; ++level, dir = dir.getParentDirectory()) {
        const DWORD attributes = GetFileAttributesW(dir.getFullPathName().toWideCharPointer());
        if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0
            || (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
            error = dir.getFullPathName() + " is missing, not a folder, or a link/junction";
            return {};
        }
    }
    const HANDLE h = openNoFollow(layout.stagingDir, true);
    if (h == INVALID_HANDLE_VALUE) {
        error = "cannot open " + layout.stagingDir.getFullPathName();
        return {};
    }
    const auto path = finalPath(h);
    CloseHandle(h);
    if (path.isEmpty()) error = "cannot resolve " + layout.stagingDir.getFullPathName();
    return path;
#else
    juce::ignoreUnused(error);
    return layout.stagingDir.getFullPathName();
#endif
}

// Copies one staged file into an installed copy. Opened without following a link, it must
// be a plain file with a single name whose real path lies inside the staging folder
// (`root`); its bytes go into a new file (which gets the ACL of its new folder) with the
// staged file's modification time. Reading from the checked handle leaves no window to
// swap the file for something else.
bool copyCheckedFile(const juce::File& source, const juce::File& target, const juce::String& root, juce::String& error)
{
#if JUCE_WINDOWS
    const HANDLE in = openNoFollow(source, false);
    if (in == INVALID_HANDLE_VALUE) {
        error = "cannot open " + source.getFullPathName();
        return false;
    }
    bool ok = false;
    BY_HANDLE_FILE_INFORMATION info = {};
    if (!GetFileInformationByHandle(in, &info))
        error = "cannot read " + source.getFullPathName();
    else if ((info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) != 0)
        error = source.getFullPathName() + " is a link or folder: refused";
    else if (info.nNumberOfLinks != 1)
        error = source.getFullPathName() + " has more than one name (hard link): refused";
    else if (!finalPath(in).startsWithIgnoreCase(root + "\\"))
        error = source.getFullPathName() + " is not inside the staging folder: refused";
    else {
        const HANDLE out = CreateFileW(target.getFullPathName().toWideCharPointer(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                       FILE_ATTRIBUTE_NORMAL, nullptr);
        if (out == INVALID_HANDLE_VALUE)
            error = "cannot create " + target.getFullPathName();
        else {
            ok = true;
            std::vector<char> buffer(1 << 20);
            for (;;) {
                DWORD got = 0, put = 0;
                if (!ReadFile(in, buffer.data(), static_cast<DWORD>(buffer.size()), &got, nullptr)) {
                    ok = false;
                    break;
                }
                if (got == 0) break;
                if (!WriteFile(out, buffer.data(), got, &put, nullptr) || put != got) {
                    ok = false;
                    break;
                }
            }
            ok = ok && SetFileTime(out, nullptr, nullptr, &info.ftLastWriteTime);
            CloseHandle(out);
            if (!ok) {
                error = "cannot copy " + source.getFileName();
                target.deleteFile();
            }
        }
    }
    CloseHandle(in);
    return ok;
#else
    juce::ignoreUnused(root);
    if (source.copyFileTo(target)) {
        target.setLastModificationTime(source.getLastModificationTime());
        return true;
    }
    error = "cannot copy " + source.getFileName();
    return false;
#endif
}

bool copyChecked(const juce::File& source, const juce::File& target, const juce::String& root, juce::String& error)
{
#if JUCE_WINDOWS
    const DWORD attributes = GetFileAttributesW(source.getFullPathName().toWideCharPointer());
    if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
        error = source.getFullPathName() + " is a link or junction: refused";
        return false;
    }
    const bool isDirectory = (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
#else
    const bool isDirectory = source.isDirectory();
#endif
    if (!isDirectory) return copyCheckedFile(source, target, root, error);
    if (!target.createDirectory()) {
        error = "cannot create " + target.getFullPathName();
        return false;
    }
    for (const auto& child : source.findChildFiles(juce::File::findFilesAndDirectories,
                                                   false, "*"))
        if (!copyChecked(child, target.getChildFile(child.getFileName()), root, error)) return false;
    return true;
}

// One attempt: the installed entry goes aside, the staged one takes its place. `root`
// set (installed copy): the staged entry is copied with checks, never moved.
bool tryReplace(const juce::File& staged, const juce::File& target, const juce::File& aside, const juce::String& root,
                juce::String& error)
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
    if (root.isNotEmpty()) {
        if (copyChecked(staged, target, root, error)) return true;
        deleteAll(target);
        if (aside.exists()) aside.moveFileTo(target); // put the installed one back
        return false;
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
void waitForExit(int pid, const Log& log)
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

void appendLog(const juce::File& folder, const juce::String& line)
{
    folder.createDirectory();
    const auto logFile = folder.getChildFile(kLogFile);
    logFile.appendText(timeText(juce::Time::getCurrentTime()) + "  " + line + "\r\n", false, false, "\r\n");
}

void trimLog(const juce::File& folder)
{
    const auto logFile = folder.getChildFile(kLogFile);
    if (logFile.getSize() > kMaxLogBytes) logFile.deleteFile();
}

// One line per staged file (bundles file by file): what a start-up attempt was made with.
juce::StringArray stagedFingerprint(const Layout& layout)
{
    const auto& staging = layout.stagingDir;
    juce::StringArray lines;
    auto add = [&](const juce::File& f) {
        lines.add(f.getRelativePathFrom(staging).replaceCharacter('\\', '/') + "|" + juce::String(f.getSize()) + "|"
                  + juce::String(f.getLastModificationTime().toMilliseconds()));
    };
    for (const auto& staged : stagedEntries(layout)) {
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

// Starts EZM (not elevated: this process is not). A portable copy rolls back to
// EZM.previous.exe when the new exe does not start; an installed copy cannot (the
// folder is the administrators').
bool startEzm(const juce::File& installDir, const Log& log, bool canRollBack)
{
    const auto exe = installDir.getChildFile(kExeName);
    const auto previous = installDir.getChildFile(kPreviousExe);
    installDir.setAsCurrentWorkingDirectory(); // as when started from Explorer
    if (exe.existsAsFile() && exe.startAsProcess()) {
        log("Started " + exe.getFullPathName());
        return true;
    }
    log("ERROR: could not start " + exe.getFullPathName());
    if (!canRollBack || !previous.existsAsFile()) return false;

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

// Installed copy: runs <install dir>\EZM.exe kInstallFlag elevated and waits for it.
// Returns its exit code, or -1 when it did not start (prompt cancelled), -2 on timeout.
int runElevatedInstall(const juce::File& installDir)
{
#if JUCE_WINDOWS
    const auto exe = installDir.getChildFile(kExeName).getFullPathName();
    const juce::String parameters(kInstallFlag);
    const auto folder = installDir.getFullPathName();
    SHELLEXECUTEINFOW info = {};
    info.cbSize = sizeof info;
    info.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC;
    info.lpVerb = L"runas";
    info.lpFile = exe.toWideCharPointer();
    info.lpParameters = parameters.toWideCharPointer();
    info.lpDirectory = folder.toWideCharPointer();
    info.nShow = SW_HIDE;
    if (!ShellExecuteExW(&info) || info.hProcess == nullptr) return -1;
    DWORD code = 1;
    if (WaitForSingleObject(info.hProcess, kElevatedWaitMs) != WAIT_OBJECT_0)
        code = static_cast<DWORD>(-2);
    else
        GetExitCodeProcess(info.hProcess, &code);
    CloseHandle(info.hProcess);
    return static_cast<int>(code);
#else
    juce::ignoreUnused(installDir);
    return -1;
#endif
}

} // namespace

juce::File Layout::targetFor(const juce::String& entryName) const
{
    if (installed && entryName.endsWithIgnoreCase(".vst3")) return vst3Dir.getChildFile(entryName);
    return installDir.getChildFile(entryName);
}

Layout portableLayout(const juce::File& installDir)
{
    Layout l;
    l.installDir = installDir;
    l.stagingDir = installDir.getChildFile(kStagingFolder);
    l.stateDir = installDir;
    l.vst3Dir = installDir;
    return l;
}

Layout installedLayout(const juce::File& installDir, const juce::File& userDir, const juce::File& vst3Dir)
{
    Layout l;
    l.installDir = installDir;
    l.stagingDir = userDir.getChildFile(kStagingFolder);
    l.stateDir = userDir;
    l.vst3Dir = vst3Dir;
    l.installed = true;
    return l;
}

Layout layoutFor(const juce::File& installDir)
{
    if (InstallInfo::isRegisteredInstall(installDir) || !InstallInfo::canWriteTo(installDir))
        return installedLayout(installDir, InstallInfo::userDataDirectory(), InstallInfo::vst3Directory());
    return portableLayout(installDir);
}

Layout currentLayout()
{
    static const Layout layout = layoutFor(installDirectory()); // does not change while EZM runs
    return layout;
}

bool isInstallableEntry(const juce::File& staged)
{
    const auto name = staged.getFileName();
    if (staged.isDirectory())
        return name == kBrowserExtension || (name.startsWith("EZM ") && name.endsWithIgnoreCase(".vst3"));
    return name.equalsIgnoreCase(kExeName) || name.equalsIgnoreCase(kCameraDll);
}

juce::File installDirectory()
{
    return juce::File::getSpecialLocation(juce::File::currentExecutableFile).getParentDirectory();
}

juce::File stagingDirectory(const juce::File& installDir)
{
    return portableLayout(installDir).stagingDir;
}

bool hasPendingUpdate(const Layout& layout)
{
    for (const auto& staged : stagedEntries(layout))
        if (differs(staged, layout.targetFor(staged.getFileName()))) return true;
    return false;
}

bool hasPendingUpdate(const juce::File& installDir)
{
    return hasPendingUpdate(portableLayout(installDir));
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

bool claimUpdateAtStart(const Layout& layout)
{
    const auto record = layout.stateDir.getChildFile(kStartAttemptFile);
    if (!hasPendingUpdate(layout)) {
        record.deleteFile(); // installed (or nothing staged): a later set gets its own attempt
        return false;
    }
    juce::StringArray tried;
    record.readLines(tried);
    const auto staged = stagedFingerprint(layout);
    bool anythingNew = false;
    for (const auto& line : staged)
        if (!tried.contains(line)) anythingNew = true;
    if (!anythingNew) return false; // what is left was tried before (and failed): start normally

    for (const auto& line : staged) tried.addIfNotAlreadyThere(line);
    tried.removeEmptyStrings();
    return record.replaceWithText(tried.joinIntoString("\n") + "\n"); // not recorded: no attempt (no loop)
}

bool claimUpdateAtStart(const juce::File& installDir)
{
    return claimUpdateAtStart(portableLayout(installDir));
}

bool handOverPendingUpdateAtStart()
{
    const auto layout = currentLayout();
    // An installed copy installs staged builds only when the person clicks Reload (and
    // approves the UAC prompt then), never on its own at a start.
    if (layout.installed) return false;
    if (!claimUpdateAtStart(layout)) return false;
    appendLog(layout.stateDir, "---- Start: staged update in " + layout.stagingDir.getFullPathName()
                                   + ", handing over to the updater before opening EZM");
    if (const auto error = launchReload(); error.isNotEmpty()) {
        appendLog(layout.stateDir, "ERROR: " + error + " Starting the installed EZM.");
        return false;
    }
    return true;
}

ApplyResult applyStagedUpdate(const Layout& layout, const Log& log, int retryMs)
{
    ApplyResult result;
    const auto entries = stagedEntries(layout);
    if (entries.empty()) {
        log("Nothing staged in " + layout.stagingDir.getFullPathName() + ": plain restart");
        return result;
    }

    juce::String root;
    if (layout.installed) {
        juce::String error;
        root = checkedStagingRoot(layout, error);
        if (root.isEmpty()) {
            log("ERROR: " + error + "; nothing installed");
            for (const auto& staged : entries) result.failed.add(staged.getFileName());
            return result;
        }
    }

    for (const auto& staged : entries) {
        const auto name = staged.getFileName();
        const auto target = layout.targetFor(name);
        const bool isExe = name.equalsIgnoreCase(kExeName);
        // The previous EZM.exe stays as EZM.previous.exe; other entries only until they are replaced.
        const auto aside = isExe ? layout.installDir.getChildFile(kPreviousExe) : target.getSiblingFile(name + kAsideSuffix);
        if (layout.installed && !differs(staged, target)) { // removed from staging by the non-elevated side
            log(name + ": already installed");
            continue;
        }
        log(name + ": " + describe(target) + "  ->  " + describe(staged));

        const auto deadline = juce::Time::getMillisecondCounter() + static_cast<juce::uint32>(std::max(0, retryMs));
        juce::String error;
        bool ok = false;
        for (int attempt = 1;; ++attempt) {
            if (tryReplace(staged, target, aside, root, error)) {
                ok = true;
                if (attempt > 1) log("  succeeded on attempt " + juce::String(attempt));
                break;
            }
            if (error.contains("refused")) break; // checks do not change by waiting
            if (juce::Time::getMillisecondCounter() >= deadline) break;
            if (attempt == 1) log("  " + error + ": retrying");
            juce::Thread::sleep(250);
        }
        if (!ok) {
            log("  ERROR: " + error + "; left in " + layout.stagingDir.getFullPathName() + " for the next reload");
            result.failed.add(name);
            continue;
        }
        ++result.replaced;
        result.installed.add(name);
        if (isExe)
            log("  previous version kept as " + juce::String(kPreviousExe));
        else if (aside.exists() && !deleteAll(aside))
            log("  note: could not remove " + aside.getFileName() + " (removed at the next start)");
    }
    log(juce::String(result.replaced) + " replaced, " + juce::String(result.failed.size()) + " failed");
    return result;
}

ApplyResult applyStagedUpdate(const juce::File& installDir, const Log& log, int retryMs)
{
    return applyStagedUpdate(portableLayout(installDir), log, retryMs);
}

void removeInstalledFromStaging(const Layout& layout, const Log& log)
{
    for (const auto& staged : stagedEntries(layout)) {
        if (differs(staged, layout.targetFor(staged.getFileName()))) {
            log(staged.getFileName() + ": not installed, kept in " + layout.stagingDir.getFullPathName());
            continue;
        }
        if (!deleteAll(staged)) log("note: could not remove the installed copy " + staged.getFullPathName());
    }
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

    const auto layout = layoutFor(installDir);
    trimLog(layout.stateDir);
    auto log = [&layout](const juce::String& line) { appendLog(layout.stateDir, line); };
    log("---- Reload: updater " + juce::File::getSpecialLocation(juce::File::currentExecutableFile).getFullPathName()
        + " for EZM pid " + juce::String(pid) + " in " + installDir.getFullPathName());

    waitForExit(pid, log);
    if (!layout.installed) {
        const auto result = applyStagedUpdate(layout, log);
        const bool started = startEzm(installDir, log, true);
        return started ? (result.failed.isEmpty() ? 0 : 3) : 4;
    }

    int code = 0;
    if (!hasPendingUpdate(layout)) {
        log("Nothing new staged in " + layout.stagingDir.getFullPathName() + ": plain restart");
    } else if (!InstallInfo::isRegisteredInstall(installDir)) {
        // Only the installer's registered folder installs elevated (runInstallUpdate refuses others).
        log("ERROR: " + installDir.getFullPathName() + " cannot be written and is not the installed EZM: "
            + "nothing installed, plain restart");
        code = 2;
    } else {
        log("Installing the update from " + layout.stagingDir.getFullPathName() + " (administrator prompt)");
        code = runElevatedInstall(installDir);
        if (code == -1)
            log("The administrator prompt was cancelled (or Windows did not start it): nothing installed");
        else if (code == -2)
            log("ERROR: the elevated installer did not finish in time");
        else
            log("Elevated installer exit code " + juce::String(code) + " (details in "
                + installDir.getChildFile(kLogFile).getFullPathName() + ")");
        if (code == -2) return 4; // it may still be replacing files: do not start EZM into that
        removeInstalledFromStaging(layout, log);
    }
    const bool started = startEzm(installDir, log, false);
    return started ? (code == 0 ? 0 : 3) : 4;
}

int runInstallUpdate(const std::function<void(const juce::StringArray&)>& afterApply)
{
    const auto installDir = installDirectory();
    // Only the EZM that the installer put in its registered folder installs updates this way.
    if (!InstallInfo::isRegisteredInstall(installDir)) return 2;
    juce::File::getSpecialLocation(juce::File::tempDirectory).setAsCurrentWorkingDirectory();

    // All paths from this process itself: its own folder, the registry and its user's
    // profile. Nothing from the command line.
    const auto layout = installedLayout(installDir, InstallInfo::userDataDirectory(), InstallInfo::vst3Directory());
    trimLog(installDir);
    auto log = [&installDir](const juce::String& line) { appendLog(installDir, line); }; // never the user's folders
    log("---- Install update (elevated) from " + layout.stagingDir.getFullPathName() + " into " + installDir.getFullPathName()
        + " and " + layout.vst3Dir.getFullPathName());

    // Leftovers of earlier swaps that were still locked then.
    for (const auto& f : installDir.findChildFiles(juce::File::findFilesAndDirectories, false, juce::String("*") + kAsideSuffix))
        deleteAll(f);
    for (const auto& f : layout.vst3Dir.findChildFiles(juce::File::findDirectories, false,
                                                       juce::String("EZM *.vst3") + kAsideSuffix))
        deleteAll(f);

    const auto result = applyStagedUpdate(layout, log, 15000);
    if (afterApply && !result.installed.isEmpty()) afterApply(result.installed);
    if (result.failed.isEmpty()) return 0;
    juce::String ignored;
    return checkedStagingRoot(layout, ignored).isEmpty() ? 2 : 3;
}

void cleanUpAfterReload()
{
    const int pid = currentProcessId();
    const auto temp = juce::File::getSpecialLocation(juce::File::tempDirectory);
    for (const auto& f : temp.findChildFiles(juce::File::findFiles, false, juce::String(kHelperPrefix) + "*.exe"))
        if (f.getFileNameWithoutExtension() != kHelperPrefix + juce::String(pid)) f.deleteFile(); // fails while running: fine

    const auto layout = currentLayout();
    if (layout.installed) return; // the elevated step removes its own leftovers
    for (const auto& f : layout.installDir.findChildFiles(juce::File::findFilesAndDirectories, false,
                                                          juce::String("*") + kAsideSuffix))
        deleteAll(f);
}

} // namespace Updater
