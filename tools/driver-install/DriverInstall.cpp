// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
//
// ezm-driver-install: installs or removes the EZM Virtual Audio driver for the installer
// (installer/ezm.nsi), so that the installer needs no devcon.exe. Run as administrator.
//
//   ezm-driver-install install <path to EZMVirtualAudio.inf>
//       Creates the root-enumerated device ROOT\EZMVirtualAudio when there is none yet and
//       installs the driver package on it (or updates the existing device).
//   ezm-driver-install remove
//       Removes every ROOT\EZMVirtualAudio device and the driver package(s) from the store.
//   ezm-driver-install status
//       Prints whether the device exists and whether test signing is on.
//
// Exit codes: 0 done, 1 bad arguments, 2 failed, 3010 done, restart needed.
// Kept apart from EZM so that it can be dropped once the driver is signed and Windows
// installs it like any other (e.g. pnputil /add-driver /install plus a device).
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <cfgmgr32.h>
#include <newdev.h>
#include <setupapi.h>

#include <cstdarg>
#include <cstdio>
#include <string>
#include <vector>

#pragma comment(lib, "setupapi.lib")
#pragma comment(lib, "newdev.lib")

namespace {

constexpr wchar_t kHardwareId[] = L"ROOT\\EZMVirtualAudio";
constexpr int kRebootRequired = 3010;

void say(const wchar_t* format, ...)
{
    va_list args;
    va_start(args, format);
    vfwprintf(stdout, format, args);
    va_end(args);
    fwprintf(stdout, L"\n");
    fflush(stdout);
}

bool hasHardwareId(HDEVINFO set, SP_DEVINFO_DATA& data)
{
    DWORD size = 0;
    SetupDiGetDeviceRegistryPropertyW(set, &data, SPDRP_HARDWAREID, nullptr, nullptr, 0, &size);
    if (size == 0) return false;
    std::vector<wchar_t> ids(size / sizeof(wchar_t) + 2, L'\0');
    if (!SetupDiGetDeviceRegistryPropertyW(set, &data, SPDRP_HARDWAREID, nullptr, reinterpret_cast<BYTE*>(ids.data()), size,
                                           nullptr))
        return false;
    for (const wchar_t* id = ids.data(); *id != L'\0'; id += wcslen(id) + 1)
        if (_wcsicmp(id, kHardwareId) == 0) return true;
    return false;
}

// Calls `fn` for every device (present or not) with our hardware ID. Returns how many.
template <typename Fn>
int forEachDevice(Fn fn)
{
    const HDEVINFO set = SetupDiGetClassDevsW(nullptr, nullptr, nullptr, DIGCF_ALLCLASSES);
    if (set == INVALID_HANDLE_VALUE) return 0;
    int count = 0;
    SP_DEVINFO_DATA data = {};
    data.cbSize = sizeof data;
    for (DWORD i = 0; SetupDiEnumDeviceInfo(set, i, &data); ++i)
        if (hasHardwareId(set, data)) {
            ++count;
            fn(set, data);
        }
    SetupDiDestroyDeviceInfoList(set);
    return count;
}

bool testSigningOn()
{
    wchar_t options[1024] = {};
    DWORD size = sizeof options;
    if (RegGetValueW(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Control", L"SystemStartOptions", RRF_RT_REG_SZ,
                     nullptr, options, &size)
        != ERROR_SUCCESS)
        return false;
    _wcsupr_s(options);
    return wcsstr(options, L"TESTSIGNING") != nullptr;
}

int install(const std::wstring& inf)
{
    wchar_t full[MAX_PATH] = {};
    if (GetFullPathNameW(inf.c_str(), MAX_PATH, full, nullptr) == 0 || GetFileAttributesW(full) == INVALID_FILE_ATTRIBUTES) {
        say(L"Driver package not found: %ls", inf.c_str());
        return 2;
    }
    const bool created = forEachDevice([](HDEVINFO, SP_DEVINFO_DATA&) {}) == 0;
    if (created) {
        // A root-enumerated device needs to be created (what "devcon install" does).
        GUID classGuid = {};
        wchar_t className[MAX_CLASS_NAME_LEN] = {};
        if (!SetupDiGetINFClassW(full, &classGuid, className, MAX_CLASS_NAME_LEN, nullptr)) {
            say(L"Cannot read the class of %ls (error %lu)", full, GetLastError());
            return 2;
        }
        const HDEVINFO set = SetupDiCreateDeviceInfoList(&classGuid, nullptr);
        if (set == INVALID_HANDLE_VALUE) return 2;
        SP_DEVINFO_DATA data = {};
        data.cbSize = sizeof data;
        bool ok = SetupDiCreateDeviceInfoW(set, className, &classGuid, nullptr, nullptr, DICD_GENERATE_ID, &data);
        if (ok) {
            // REG_MULTI_SZ: the ID and an extra terminating null.
            std::vector<wchar_t> ids(kHardwareId, kHardwareId + wcslen(kHardwareId) + 1);
            ids.push_back(L'\0');
            ok = SetupDiSetDeviceRegistryPropertyW(set, &data, SPDRP_HARDWAREID, reinterpret_cast<const BYTE*>(ids.data()),
                                                   static_cast<DWORD>(ids.size() * sizeof(wchar_t)))
                 && SetupDiCallClassInstaller(DIF_REGISTERDEVICE, set, &data);
        }
        const DWORD error = GetLastError();
        SetupDiDestroyDeviceInfoList(set);
        if (!ok) {
            say(L"Cannot create the device %ls (error %lu)", kHardwareId, error);
            return 2;
        }
        say(L"Created the device %ls", kHardwareId);
    }
    BOOL reboot = FALSE;
    if (!UpdateDriverForPlugAndPlayDevicesW(nullptr, kHardwareId, full, INSTALLFLAG_FORCE, &reboot)) {
        say(L"Installing the driver failed (error 0x%08lX). Is Windows in test mode (test signing)?", GetLastError());
        if (created) // no driverless device left behind
            forEachDevice([](HDEVINFO set, SP_DEVINFO_DATA& data) { DiUninstallDevice(nullptr, set, &data, 0, nullptr); });
        return 2;
    }
    say(L"Installed the EZM Virtual Audio driver%ls", reboot ? L" (restart Windows to finish)" : L"");
    return reboot ? kRebootRequired : 0;
}

// The copies of our package in the driver store (%WINDIR%\INF\oem*.inf naming our .sys).
std::vector<std::wstring> storedPackages()
{
    std::vector<std::wstring> names;
    wchar_t windows[MAX_PATH] = {};
    GetWindowsDirectoryW(windows, MAX_PATH);
    const std::wstring dir = std::wstring(windows) + L"\\INF\\";
    WIN32_FIND_DATAW find = {};
    const HANDLE h = FindFirstFileW((dir + L"oem*.inf").c_str(), &find);
    if (h == INVALID_HANDLE_VALUE) return names;
    do {
        const HINF inf = SetupOpenInfFileW((dir + find.cFileName).c_str(), nullptr, INF_STYLE_WIN4, nullptr);
        if (inf == INVALID_HANDLE_VALUE) continue;
        INFCONTEXT context = {};
        // Our INF copies EZMVirtualAudio.sys: [SourceDisksFiles] names it.
        if (SetupFindFirstLineW(inf, L"SourceDisksFiles", L"EZMVirtualAudio.sys", &context)) names.push_back(find.cFileName);
        SetupCloseInfFile(inf);
    } while (FindNextFileW(h, &find));
    FindClose(h);
    return names;
}

int remove()
{
    bool reboot = false, failed = false;
    const int devices = forEachDevice([&](HDEVINFO set, SP_DEVINFO_DATA& data) {
        BOOL needReboot = FALSE;
        if (DiUninstallDevice(nullptr, set, &data, 0, &needReboot))
            reboot = reboot || needReboot;
        else
            failed = true;
    });
    say(L"Removed %d device(s) %ls", devices, kHardwareId);
    for (const auto& name : storedPackages()) {
        if (SetupUninstallOEMInfW(name.c_str(), SUOI_FORCEDELETE, nullptr))
            say(L"Removed the driver package %ls from the driver store", name.c_str());
        else {
            say(L"Could not remove the driver package %ls (error %lu)", name.c_str(), GetLastError());
            failed = true;
        }
    }
    if (failed) return 2;
    return reboot ? kRebootRequired : 0;
}

} // namespace

int wmain(int argc, wchar_t** argv)
{
    if (argc >= 2 && _wcsicmp(argv[1], L"status") == 0) {
        const int devices = forEachDevice([](HDEVINFO, SP_DEVINFO_DATA&) {});
        say(L"device: %ls", devices > 0 ? L"present" : L"absent");
        say(L"test signing: %ls", testSigningOn() ? L"on" : L"off");
        return 0;
    }
    if (argc >= 3 && _wcsicmp(argv[1], L"install") == 0) return install(argv[2]);
    if (argc >= 2 && _wcsicmp(argv[1], L"remove") == 0) return remove();
    say(L"usage: ezm-driver-install install <EZMVirtualAudio.inf> | remove | status");
    return 1;
}
