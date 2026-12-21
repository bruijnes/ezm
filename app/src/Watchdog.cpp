// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#include "Watchdog.h"

#include <juce_events/juce_events.h>

#include <algorithm>

#if JUCE_WINDOWS
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <dbghelp.h>
#else
#include <unistd.h>
#endif

namespace {

juce::int64 currentProcessId()
{
#if JUCE_WINDOWS
    return static_cast<juce::int64>(GetCurrentProcessId());
#else
    return static_cast<juce::int64>(getpid());
#endif
}

} // namespace

namespace watchdog {

Monitor::Step Monitor::tick() noexcept
{
    if (!pending_) { // the last ping was answered (or there was none yet): the next
        stuck_ = false;
        unanswered_ = 0;
        pending_ = true;
        return Step::Ping;
    }
    ++unanswered_;
    if (unanswered_ >= limit_ && !stuck_) {
        stuck_ = true;
        ++stalls_;
        return Step::Stuck;
    }
    return Step::None;
}

juce::String dumpName(const juce::Time& when) { return "EZM-hang-" + when.formatted("%Y%m%d-%H%M%S"); }

std::vector<juce::String> toRemove(std::vector<juce::String> names, int keep)
{
    std::sort(names.begin(), names.end(), [](const juce::String& a, const juce::String& b) { return a.compare(b) < 0; });
    const auto room = static_cast<std::size_t>(std::max(0, keep - 1));
    if (names.size() <= room) return {};
    names.resize(names.size() - room);
    return names;
}

#if JUCE_WINDOWS

int runDumpHelper(const juce::StringArray& args)
{
    const int flag = args.indexOf(kDumpFlag);
    if (flag < 0 || flag + 2 >= args.size()) return 2;
    const auto pid = static_cast<DWORD>(args[flag + 1].getLargeIntValue());
    const juce::File dump(args[flag + 2]);
    if (pid == 0 || dump == juce::File()) return 2;

    using WriteDump = BOOL(WINAPI*)(HANDLE, DWORD, HANDLE, MINIDUMP_TYPE, PMINIDUMP_EXCEPTION_INFORMATION,
                                    PMINIDUMP_USER_STREAM_INFORMATION, PMINIDUMP_CALLBACK_INFORMATION);
    const HMODULE dbghelp = LoadLibraryExW(L"dbghelp.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    const auto write = dbghelp != nullptr ? reinterpret_cast<WriteDump>(GetProcAddress(dbghelp, "MiniDumpWriteDump")) : nullptr;
    if (write == nullptr) return 3;
    const HANDLE process = OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ | PROCESS_DUP_HANDLE, FALSE, pid);
    if (process == nullptr) return 4;
    dump.getParentDirectory().createDirectory();
    const HANDLE file = CreateFileW(dump.getFullPathName().toWideCharPointer(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                    FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        CloseHandle(process);
        return 5;
    }
    // Every thread's stack and what it refers to, the handles (locks held), the memory map
    // and the modules: enough to see who waits for whom, at some tens of megabytes.
    const auto type = static_cast<MINIDUMP_TYPE>(MiniDumpWithThreadInfo | MiniDumpWithIndirectlyReferencedMemory | MiniDumpWithHandleData
                                                 | MiniDumpWithUnloadedModules | MiniDumpWithFullMemoryInfo | MiniDumpWithProcessThreadData
                                                 | MiniDumpIgnoreInaccessibleMemory);
    const BOOL ok = write(process, pid, file, type, nullptr, nullptr, nullptr);
    CloseHandle(file);
    CloseHandle(process);
    if (!ok) dump.deleteFile();
    return ok ? 0 : 1;
}

#else

int runDumpHelper(const juce::StringArray&) { return 1; }

#endif

} // namespace watchdog

Watchdog::Watchdog(juce::File dumpDirectory, juce::String about)
    : juce::Thread("EZM watchdog"), directory_(std::move(dumpDirectory)), about_(std::move(about)),
      monitor_(std::make_shared<watchdog::Monitor>(kStuckAfterMs / kPeriodMs))
{
    startThread(juce::Thread::Priority::low);
}

Watchdog::~Watchdog()
{
    signalThreadShouldExit();
    notify();
    stopThread(10000); // (a dump being written is not cut short)
}

void Watchdog::shuttingDown() { monitor_->setLimit(kShutdownStuckAfterMs / kPeriodMs); }

void Watchdog::writeDump()
{
    if (!directory_.createDirectory()) return;
    // Room for this one: the oldest go.
    std::vector<juce::String> names;
    for (const auto& file : directory_.findChildFiles(juce::File::findFiles, false, "EZM-hang-*.dmp"))
        names.push_back(file.getFileNameWithoutExtension());
    for (const auto& name : watchdog::toRemove(names, kKeepDumps)) {
        directory_.getChildFile(name + ".dmp").deleteFile();
        directory_.getChildFile(name + ".txt").deleteFile();
    }
    const auto name = watchdog::dumpName(juce::Time::getCurrentTime());
    const auto dump = directory_.getChildFile(name + ".dmp");
    // A second EZM writes it (Watchdog.h); this thread waits for it, not for long.
    const auto exe = juce::File::getSpecialLocation(juce::File::currentExecutableFile);
    juce::StringArray command;
    command.add(exe.getFullPathName());
    command.add(watchdog::kDumpFlag);
    command.add(juce::String(currentProcessId()));
    command.add(dump.getFullPathName());
    juce::ChildProcess helper;
    if (!helper.start(command, 0)) return;
    if (!helper.waitForProcessToFinish(60000)) helper.kill();
    if (!dump.existsAsFile() || dump.getSize() == 0) {
        dump.deleteFile();
        return;
    }
    directory_.getChildFile(name + ".txt")
        .replaceWithText(about_ + "\r\nThe window (message thread) did not respond for " + juce::String(kStuckAfterMs / 1000)
                         + " s; this is a minidump of EZM as it was then (process "
                         + juce::String(currentProcessId()) + "), written by EZM's watchdog at "
                         + juce::Time::getCurrentTime().toString(true, true) + ".\r\n");
}

void Watchdog::run()
{
    while (!threadShouldExit()) {
        switch (monitor_->tick()) {
        case watchdog::Monitor::Step::Ping:
            // The monitor outlives this object if need be: a late answer is harmless.
            juce::MessageManager::callAsync([monitor = monitor_] { monitor->pong(); });
            break;
        case watchdog::Monitor::Step::Stuck:
            // Under a debugger the person is looking already (and a breakpoint is not a freeze).
            if (written_ < kMaxDumpsPerRun && !juce::juce_isRunningUnderDebugger()) {
                ++written_;
                writeDump();
            }
            break;
        case watchdog::Monitor::Step::None: break;
        }
        wait(kPeriodMs);
    }
}
