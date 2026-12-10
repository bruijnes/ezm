// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#include "VirtualDevices.h"

#include <algorithm>

#if JUCE_WINDOWS
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>
#include <setupapi.h>
#include <mmdeviceapi.h>
#include <propsys.h>
#include <propvarutil.h>
#pragma comment(lib, "setupapi.lib")
#pragma comment(lib, "propsys.lib")
#pragma comment(lib, "shlwapi.lib")
#endif

VirtualInput::VirtualInput(std::shared_ptr<VirtualDevices::Mapping> mapping, int endpoint, double targetRate,
                           int maxTargetBlock)
    : mapping_(std::move(mapping)), name_("EZM Virtual " + juce::String(endpoint + 1))
{
    reader_.prepare(mapping_ ? mapping_->shared() : nullptr, endpoint, targetRate, maxTargetBlock);
}

VirtualMicOutput::VirtualMicOutput(std::shared_ptr<VirtualDevices::MicMapping> mapping, int mic, double engineRate,
                                   int maxBlock)
    : mapping_(std::move(mapping)), name_("EZM Virtual Mic " + juce::String(mic + 1))
{
    writer_.prepare(mapping_ ? mapping_->shared() : nullptr, mic, engineRate, maxBlock);
}

namespace VirtualDevices {

int MicMapping::micCount() const noexcept
{
    return shared_ != nullptr ? std::clamp(static_cast<int>(shared_->micCount), 0, EZM_MAX_MICS) : 0;
}

int Mapping::endpointCount() const noexcept
{
    return shared_ != nullptr ? std::clamp(static_cast<int>(shared_->endpointCount), 0, EZM_MAX_ENDPOINTS) : 0;
}

juce::String describeHelperExitCode(int code)
{
    switch (code) {
    case 0: return {};
    case 2: return "The EZM Virtual Audio driver is not installed.";
    case 3: return "Could not save the number of devices for the driver.";
    case 7: return "The installed EZM Virtual Audio driver has no EZM Virtual mics yet. Install the new driver.";
    case 4: return "The driver could not be restarted. Restart Windows to apply the new number of devices.";
    case 5: return "The devices were set up, but not all of them could be renamed to \"EZM Virtual (Mic) n\".";
    case 6: return "Windows did not allow EZM to change the driver (administrator permission was refused).";
    default: return "Configuring EZM Virtual devices failed (code " + juce::String(code) + ").";
    }
}

#if JUCE_WINDOWS

namespace {

constexpr const wchar_t* kHardwareId = L"ROOT\\EZMVirtualAudio";

// PKEY_Device_DeviceDesc: the endpoint name ("Speakers" -> "EZM Virtual 1"), the property
// the Sound control panel writes when a person renames a device.
const PROPERTYKEY kDeviceDesc = { { 0xa45c254e, 0xdf1c, 0x4efd, { 0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0 } }, 2 };
// The endpoint's KS filter interface path, ending in "\waveezm<n>" for our endpoints.
const PROPERTYKEY kFilterPath = { { 0x233164c8, 0x1b2c, 0x4c7d, { 0xbc, 0x68, 0xb6, 0x71, 0x68, 0x7a, 0x25, 0x67 } }, 1 };

// Finds the driver's device node; the caller destroys the list.
bool findDevice(HDEVINFO& set, SP_DEVINFO_DATA& info)
{
    set = SetupDiGetClassDevsW(nullptr, L"ROOT", nullptr, DIGCF_ALLCLASSES | DIGCF_PRESENT);
    if (set == INVALID_HANDLE_VALUE) return false;
    info = {};
    info.cbSize = sizeof info;
    for (DWORD i = 0; SetupDiEnumDeviceInfo(set, i, &info); ++i) {
        wchar_t ids[1024] = {};
        if (!SetupDiGetDeviceRegistryPropertyW(set, &info, SPDRP_HARDWAREID, nullptr, reinterpret_cast<BYTE*>(ids),
                                               sizeof ids - sizeof(wchar_t) * 2, nullptr))
            continue;
        for (const wchar_t* id = ids; *id != 0; id += wcslen(id) + 1)
            if (_wcsicmp(id, kHardwareId) == 0) return true;
    }
    SetupDiDestroyDeviceInfoList(set);
    set = INVALID_HANDLE_VALUE;
    return false;
}

// The endpoint index in a filter path tail: "waveezm3" -> 3 for playback, "waveezmmic3" ->
// 3 for recording; anything else (other drivers, the other kind) -> 0.
int endpointIndex(const juce::String& tail, bool mic)
{
    const juce::String prefix = mic ? "waveezmmic" : "waveezm";
    const auto digits = tail.substring(prefix.length());
    if (!tail.startsWith(prefix) || digits.isEmpty() || !digits.containsOnly("0123456789")) return 0;
    return digits.getIntValue();
}

// Renames active endpoints "...\waveezm<n>" to "EZM Virtual <n>" (playback) or
// "...\waveezmmic<n>" to "EZM Virtual Mic <n>" (recording). Returns how many of the
// first `count` endpoints carry their name.
int renameEndpoints(bool mic, int count)
{
    IMMDeviceEnumerator* enumerator = nullptr;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator)))) return 0;
    IMMDeviceCollection* devices = nullptr;
    int named = 0;
    if (SUCCEEDED(enumerator->EnumAudioEndpoints(mic ? eCapture : eRender, DEVICE_STATE_ACTIVE, &devices))) {
        UINT n = 0;
        devices->GetCount(&n);
        for (UINT i = 0; i < n; ++i) {
            IMMDevice* device = nullptr;
            if (FAILED(devices->Item(i, &device))) continue;
            IPropertyStore* store = nullptr;
            if (SUCCEEDED(device->OpenPropertyStore(STGM_READWRITE, &store))) {
                PROPVARIANT path;
                PropVariantInit(&path);
                if (SUCCEEDED(store->GetValue(kFilterPath, &path)) && path.vt == VT_LPWSTR) {
                    const juce::String filter(path.pwszVal);
                    const auto tail = filter.fromLastOccurrenceOf("\\", false, false).toLowerCase();
                    const int index = endpointIndex(tail, mic);
                    if (index >= 1 && index <= count) {
                        const auto wanted = (mic ? "EZM Virtual Mic " : "EZM Virtual ") + juce::String(index);
                        PROPVARIANT current;
                        PropVariantInit(&current);
                        bool ok = SUCCEEDED(store->GetValue(kDeviceDesc, &current)) && current.vt == VT_LPWSTR
                               && wanted == juce::String(current.pwszVal);
                        PropVariantClear(&current);
                        if (!ok) {
                            PROPVARIANT value;
                            ok = SUCCEEDED(InitPropVariantFromString(wanted.toWideCharPointer(), &value));
                            if (ok) {
                                ok = SUCCEEDED(store->SetValue(kDeviceDesc, value)) && SUCCEEDED(store->Commit());
                                PropVariantClear(&value);
                            }
                        }
                        if (ok) ++named;
                    }
                }
                PropVariantClear(&path);
                store->Release();
            }
            device->Release();
        }
        devices->Release();
    }
    enumerator->Release();
    return named;
}

} // namespace

std::shared_ptr<Mapping> Mapping::open()
{
    HANDLE section = OpenFileMappingW(FILE_MAP_READ, FALSE, EZM_SHARED_NAME_USER);
    if (section == nullptr) return {};
    const void* view = MapViewOfFile(section, FILE_MAP_READ, 0, 0, sizeof(EZM_SHARED));
    const auto* shared = static_cast<const EZM_SHARED*>(view);
    if (shared == nullptr || shared->magic != EZM_SHARED_MAGIC || shared->version != EZM_SHARED_VERSION
        || shared->ringFrames != EZM_RING_FRAMES) {
        if (view != nullptr) UnmapViewOfFile(view);
        CloseHandle(section);
        return {};
    }
    std::shared_ptr<Mapping> mapping(new Mapping());
    mapping->handle_ = section;
    mapping->shared_ = shared;
    return mapping;
}

Mapping::~Mapping()
{
    if (shared_ != nullptr) UnmapViewOfFile(shared_);
    if (handle_ != nullptr) CloseHandle(handle_);
}

std::shared_ptr<MicMapping> MicMapping::open()
{
    HANDLE section = OpenFileMappingW(FILE_MAP_READ | FILE_MAP_WRITE, FALSE, EZM_MIC_NAME_USER);
    if (section == nullptr) return {};
    void* view = MapViewOfFile(section, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, sizeof(EZM_MIC_SHARED));
    auto* shared = static_cast<EZM_MIC_SHARED*>(view);
    if (shared == nullptr || shared->magic != EZM_MIC_MAGIC || shared->version != EZM_MIC_VERSION
        || shared->ringFrames != EZM_MIC_RING_FRAMES) {
        if (view != nullptr) UnmapViewOfFile(view);
        CloseHandle(section);
        return {};
    }
    std::shared_ptr<MicMapping> mapping(new MicMapping());
    mapping->handle_ = section;
    mapping->shared_ = shared;
    return mapping;
}

MicMapping::~MicMapping()
{
    if (shared_ != nullptr) UnmapViewOfFile(shared_);
    if (handle_ != nullptr) CloseHandle(handle_);
}

juce::String configureElevated(Kind kind, int count)
{
    const auto exe = juce::File::getSpecialLocation(juce::File::currentExecutableFile).getFullPathName();
    const auto parameters = juce::String(kind == Kind::Mics ? "--ezm-mic-count " : "--ezm-virtual-count ") + juce::String(count);
    SHELLEXECUTEINFOW info = {};
    info.cbSize = sizeof info;
    info.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC;
    info.lpVerb = L"runas";
    info.lpFile = exe.toWideCharPointer();
    info.lpParameters = parameters.toWideCharPointer();
    info.nShow = SW_HIDE;
    if (!ShellExecuteExW(&info) || info.hProcess == nullptr) return describeHelperExitCode(6);
    WaitForSingleObject(info.hProcess, 60'000);
    DWORD code = 1;
    GetExitCodeProcess(info.hProcess, &code);
    CloseHandle(info.hProcess);
    return describeHelperExitCode(static_cast<int>(code));
}

int runConfigureHelper(Kind kind, int count)
{
    const bool mics = kind == Kind::Mics;
    count = mics ? std::clamp(count, 0, EZM_MAX_MICS) : std::clamp(count, 1, EZM_MAX_ENDPOINTS);
    HDEVINFO set = INVALID_HANDLE_VALUE;
    SP_DEVINFO_DATA info;
    if (!findDevice(set, info)) return 2;

    int result = 0;
    HKEY key = SetupDiCreateDevRegKeyW(set, &info, DICS_FLAG_GLOBAL, 0, DIREG_DEV, nullptr, nullptr);
    const DWORD value = static_cast<DWORD>(count);
    if (key == INVALID_HANDLE_VALUE
        || RegSetValueExW(key, mics ? L"MicCount" : L"EndpointCount", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&value),
                          sizeof value) != ERROR_SUCCESS)
        result = 3;
    // The other count, to name those devices too (the driver's defaults when never set).
    DWORD other = mics ? 2 : 1, size = sizeof other;
    if (key != INVALID_HANDLE_VALUE) {
        RegQueryValueExW(key, mics ? L"EndpointCount" : L"MicCount", nullptr, nullptr, reinterpret_cast<BYTE*>(&other), &size);
        RegCloseKey(key);
    }
    const int devices = mics ? static_cast<int>(std::clamp<DWORD>(other, 1, EZM_MAX_ENDPOINTS)) : count;
    const int micCount = mics ? count : static_cast<int>(std::min<DWORD>(other, EZM_MAX_MICS));

    if (result == 0) {
        // Restart the device (as Device Manager's "disable/enable" would): the driver reads
        // EndpointCount when it starts.
        SP_PROPCHANGE_PARAMS change = {};
        change.ClassInstallHeader.cbSize = sizeof(SP_CLASSINSTALL_HEADER);
        change.ClassInstallHeader.InstallFunction = DIF_PROPERTYCHANGE;
        change.StateChange = DICS_PROPCHANGE;
        change.Scope = DICS_FLAG_CONFIGSPECIFIC;
        SP_DEVINSTALL_PARAMS_W params = {};
        params.cbSize = sizeof params;
        if (!SetupDiSetClassInstallParamsW(set, &info, &change.ClassInstallHeader, sizeof change)
            || !SetupDiCallClassInstaller(DIF_PROPERTYCHANGE, set, &info))
            result = 4;
        else if (SetupDiGetDeviceInstallParamsW(set, &info, &params) && (params.Flags & (DI_NEEDREBOOT | DI_NEEDRESTART)) != 0)
            result = 4;
    }
    SetupDiDestroyDeviceInfoList(set);
    if (result != 0) return result;

    // The endpoints appear a moment after the restart; name them as they do.
    // JUCE's message thread may already have COM initialised (RPC_E_CHANGED_MODE): fine.
    const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (FAILED(com) && com != RPC_E_CHANGED_MODE) return 5;
    bool named = false;
    for (int attempt = 0; attempt < 30 && !named; ++attempt) {
        named = renameEndpoints(false, devices) >= devices && renameEndpoints(true, micCount) >= micCount;
        if (!named) Sleep(500);
    }
    if (SUCCEEDED(com)) CoUninitialize();
    if (!named) return 5;
    // A driver from before the mics ignores MicCount: say so instead of silently doing nothing.
    if (mics && count > 0 && MicMapping::open() == nullptr) return 7;
    return 0;
}

#else // not Windows: no driver

std::shared_ptr<Mapping> Mapping::open() { return {}; }
Mapping::~Mapping() = default;
std::shared_ptr<MicMapping> MicMapping::open() { return {}; }
MicMapping::~MicMapping() = default;
juce::String configureElevated(Kind, int) { return describeHelperExitCode(2); }
int runConfigureHelper(Kind, int) { return 2; }

#endif

} // namespace VirtualDevices
