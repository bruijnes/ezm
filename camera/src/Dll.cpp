// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
// Portions derived from VCamSample (Copyright (c) 2024-2026 Simon Mourier, MIT License);
// see camera/NOTICE.md.
//
// EZMCamera.dll: the in-process COM server behind "EZM Camera". The Windows Camera Frame
// Server creates the class (CLSID in EzmCamera.h), asks for IMFActivate and activates the
// media source; the source serves the frames EZM shares (ezm/CameraFrame.h).
#include "Common.h"
#include "MediaSource.h"

#include <cstdarg>
#include <cstdio>
#include <string>

namespace ezmcam {

std::atomic<long> g_objects{ 0 };

namespace {

HMODULE g_module = nullptr;
std::atomic<long> g_locks{ 0 };

// Trace file: HKLM\SOFTWARE\Deep Media\EZM\Camera, string value TraceFile (absent: no tracing).
std::wstring traceFile()
{
    wchar_t path[MAX_PATH] = {};
    DWORD size = sizeof path;
    if (RegGetValueW(HKEY_LOCAL_MACHINE, EZM_CAMERA_REGISTRY_KEY, L"TraceFile", RRF_RT_REG_SZ, nullptr, path, &size)
        != ERROR_SUCCESS)
        return {};
    return path;
}

// The activation object: IMFActivate (with its attribute store) that makes the source.
class Activator final : public AttributesImpl<IMFActivate>
{
public:
    Activator()
    {
        if (attrs_) SetGUID(MFT_TRANSFORM_CLSID_Attribute, kClsid);
    }

    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override
    {
        if (ppv == nullptr) return E_POINTER;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IMFAttributes) || riid == __uuidof(IMFActivate)) {
            *ppv = static_cast<IMFActivate*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    EZMCAM_REFCOUNT

    STDMETHODIMP ActivateObject(REFIID riid, void** ppv) override
    {
        if (ppv == nullptr) return E_POINTER;
        *ppv = nullptr;
        std::lock_guard lock(lock_);
        // The Frame Server may shut the source down itself and activate again.
        if (source_ && source_->isShutDown()) source_.Reset();
        if (!source_) {
            const HRESULT hr = MediaSource::create(attrs_.Get(), &source_);
            trace(L"Activator: activate (process %lu): 0x%08X", GetCurrentProcessId(), hr);
            if (FAILED(hr)) return hr;
        }
        return source_->QueryInterface(riid, ppv);
    }
    STDMETHODIMP ShutdownObject() override
    {
        std::lock_guard lock(lock_);
        if (source_) source_->Shutdown();
        source_.Reset();
        return S_OK;
    }
    STDMETHODIMP DetachObject() override
    {
        std::lock_guard lock(lock_);
        source_.Reset();
        return S_OK;
    }

private:
    ~Activator() = default;
    ObjectCount count_;
    LONG refs_ = 1;
    std::mutex lock_;
    ComPtr<MediaSource> source_;
};

class ClassFactory final : public IClassFactory
{
public:
    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override
    {
        if (ppv == nullptr) return E_POINTER;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IClassFactory)) {
            *ppv = static_cast<IClassFactory*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    EZMCAM_REFCOUNT

    STDMETHODIMP CreateInstance(IUnknown* outer, REFIID riid, void** ppv) override
    {
        if (ppv == nullptr) return E_POINTER;
        *ppv = nullptr;
        if (outer != nullptr) return CLASS_E_NOAGGREGATION;
        auto* activator = new (std::nothrow) Activator();
        if (activator == nullptr) return E_OUTOFMEMORY;
        const HRESULT hr = activator->QueryInterface(riid, ppv);
        activator->Release();
        return hr;
    }
    STDMETHODIMP LockServer(BOOL lock) override
    {
        if (lock)
            ++g_locks;
        else
            --g_locks;
        return S_OK;
    }

private:
    ~ClassFactory() = default;
    ObjectCount count_;
    LONG refs_ = 1;
};

std::wstring clsidKey() { return std::wstring(L"Software\\Classes\\CLSID\\") + EZM_CAMERA_CLSID_STRING; }

} // namespace

void trace(const wchar_t* format, ...) noexcept
{
    static const std::wstring file = traceFile();
    if (file.empty()) return;
    wchar_t line[1024];
    SYSTEMTIME t;
    GetLocalTime(&t);
    int n = swprintf_s(line, L"%02u:%02u:%02u.%03u [%lu] ", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds,
                       GetCurrentProcessId());
    if (n < 0) return;
    va_list args;
    va_start(args, format);
    const int m = _vsnwprintf_s(line + n, std::size(line) - n - 2, _TRUNCATE, format, args);
    va_end(args);
    n += m < 0 ? static_cast<int>(wcslen(line + n)) : m;
    line[n++] = L'\r';
    line[n++] = L'\n';
    char utf8[3 * std::size(line)];
    const int bytes = WideCharToMultiByte(CP_UTF8, 0, line, n, utf8, sizeof utf8, nullptr, nullptr);
    HANDLE h = CreateFileW(file.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;
    DWORD written = 0;
    WriteFile(h, utf8, static_cast<DWORD>(bytes), &written, nullptr);
    CloseHandle(h);
}

} // namespace ezmcam

using namespace ezmcam;

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID)
{
    if (reason == DLL_PROCESS_ATTACH) {
        g_module = module;
        DisableThreadLibraryCalls(module);
    }
    return TRUE;
}

STDAPI DllCanUnloadNow()
{
    return g_objects.load() == 0 && g_locks.load() == 0 ? S_OK : S_FALSE;
}

_Check_return_ STDAPI DllGetClassObject(_In_ REFCLSID clsid, _In_ REFIID riid, _Outptr_ LPVOID* ppv)
{
    if (ppv == nullptr) return E_POINTER;
    *ppv = nullptr;
    if (clsid != kClsid) return CLASS_E_CLASSNOTAVAILABLE;
    auto* factory = new (std::nothrow) ClassFactory();
    if (factory == nullptr) return E_OUTOFMEMORY;
    const HRESULT hr = factory->QueryInterface(riid, ppv);
    factory->Release();
    return hr;
}

// For regsvr32 (EZM registers the DLL itself, see app/src/VirtualCamera.cpp). Machine-wide
// only: the Frame Server services do not see a user's classes.
STDAPI DllRegisterServer()
{
    wchar_t path[MAX_PATH];
    const DWORD length = GetModuleFileNameW(g_module, path, MAX_PATH);
    if (length == 0 || length >= MAX_PATH) return E_FAIL;
    HKEY key = nullptr;
    LSTATUS status = RegCreateKeyExW(HKEY_LOCAL_MACHINE, (clsidKey() + L"\\InprocServer32").c_str(), 0, nullptr, 0,
                                     KEY_WRITE, nullptr, &key, nullptr);
    if (status != ERROR_SUCCESS) return HRESULT_FROM_WIN32(status);
    status = RegSetValueExW(key, nullptr, 0, REG_SZ, reinterpret_cast<const BYTE*>(path), (length + 1) * sizeof(wchar_t));
    if (status == ERROR_SUCCESS)
        status = RegSetValueExW(key, L"ThreadingModel", 0, REG_SZ, reinterpret_cast<const BYTE*>(L"Both"), 5 * sizeof(wchar_t));
    RegCloseKey(key);
    return HRESULT_FROM_WIN32(status);
}

STDAPI DllUnregisterServer()
{
    const LSTATUS status = RegDeleteTreeW(HKEY_LOCAL_MACHINE, clsidKey().c_str());
    return status == ERROR_SUCCESS || status == ERROR_FILE_NOT_FOUND ? S_OK : HRESULT_FROM_WIN32(status);
}
