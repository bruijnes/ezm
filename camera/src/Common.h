// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
// Portions derived from VCamSample (Copyright (c) 2024-2026 Simon Mourier, MIT License)
// and Microsoft's Windows-Camera VirtualCamera sample (Copyright (c) Microsoft
// Corporation, MIT License); see camera/NOTICE.md.
#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfvirtualcamera.h>
#include <ks.h>
#include <ksmedia.h>
#include <ksproxy.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <mutex>

#include "EzmCamera.h"

namespace ezmcam {

using Microsoft::WRL::ComPtr;

inline constexpr CLSID kClsid = EZM_CAMERA_CLSID_INIT;

// Live COM objects of this DLL, for DllCanUnloadNow.
extern std::atomic<long> g_objects;

struct ObjectCount
{
    ObjectCount() noexcept { ++g_objects; }
    ~ObjectCount() { --g_objects; }
    ObjectCount(const ObjectCount&) = delete;
    ObjectCount& operator=(const ObjectCount&) = delete;
};

// AddRef/Release for a class with a `LONG refs_ = 1` member; QueryInterface is its own.
#define EZMCAM_REFCOUNT                                                                            \
    STDMETHODIMP_(ULONG) AddRef() override { return static_cast<ULONG>(InterlockedIncrement(&refs_)); } \
    STDMETHODIMP_(ULONG) Release() override                                                        \
    {                                                                                              \
        const LONG n = InterlockedDecrement(&refs_);                                               \
        if (n == 0) delete this;                                                                   \
        return static_cast<ULONG>(n);                                                              \
    }

// IMFAttributes, kept in an MF attribute store and forwarded to it.
template <class Base>
class AttributesImpl : public Base
{
public:
    STDMETHODIMP GetItem(REFGUID k, PROPVARIANT* v) override { return attrs_->GetItem(k, v); }
    STDMETHODIMP GetItemType(REFGUID k, MF_ATTRIBUTE_TYPE* t) override { return attrs_->GetItemType(k, t); }
    STDMETHODIMP CompareItem(REFGUID k, REFPROPVARIANT v, BOOL* r) override { return attrs_->CompareItem(k, v, r); }
    STDMETHODIMP Compare(IMFAttributes* a, MF_ATTRIBUTES_MATCH_TYPE m, BOOL* r) override { return attrs_->Compare(a, m, r); }
    STDMETHODIMP GetUINT32(REFGUID k, UINT32* v) override { return attrs_->GetUINT32(k, v); }
    STDMETHODIMP GetUINT64(REFGUID k, UINT64* v) override { return attrs_->GetUINT64(k, v); }
    STDMETHODIMP GetDouble(REFGUID k, double* v) override { return attrs_->GetDouble(k, v); }
    STDMETHODIMP GetGUID(REFGUID k, GUID* v) override { return attrs_->GetGUID(k, v); }
    STDMETHODIMP GetStringLength(REFGUID k, UINT32* n) override { return attrs_->GetStringLength(k, n); }
    STDMETHODIMP GetString(REFGUID k, LPWSTR s, UINT32 n, UINT32* len) override { return attrs_->GetString(k, s, n, len); }
    STDMETHODIMP GetAllocatedString(REFGUID k, LPWSTR* s, UINT32* n) override { return attrs_->GetAllocatedString(k, s, n); }
    STDMETHODIMP GetBlobSize(REFGUID k, UINT32* n) override { return attrs_->GetBlobSize(k, n); }
    STDMETHODIMP GetBlob(REFGUID k, UINT8* b, UINT32 n, UINT32* len) override { return attrs_->GetBlob(k, b, n, len); }
    STDMETHODIMP GetAllocatedBlob(REFGUID k, UINT8** b, UINT32* n) override { return attrs_->GetAllocatedBlob(k, b, n); }
    STDMETHODIMP GetUnknown(REFGUID k, REFIID iid, LPVOID* p) override { return attrs_->GetUnknown(k, iid, p); }
    STDMETHODIMP SetItem(REFGUID k, REFPROPVARIANT v) override { return attrs_->SetItem(k, v); }
    STDMETHODIMP DeleteItem(REFGUID k) override { return attrs_->DeleteItem(k); }
    STDMETHODIMP DeleteAllItems() override { return attrs_->DeleteAllItems(); }
    STDMETHODIMP SetUINT32(REFGUID k, UINT32 v) override { return attrs_->SetUINT32(k, v); }
    STDMETHODIMP SetUINT64(REFGUID k, UINT64 v) override { return attrs_->SetUINT64(k, v); }
    STDMETHODIMP SetDouble(REFGUID k, double v) override { return attrs_->SetDouble(k, v); }
    STDMETHODIMP SetGUID(REFGUID k, REFGUID v) override { return attrs_->SetGUID(k, v); }
    STDMETHODIMP SetString(REFGUID k, LPCWSTR v) override { return attrs_->SetString(k, v); }
    STDMETHODIMP SetBlob(REFGUID k, const UINT8* b, UINT32 n) override { return attrs_->SetBlob(k, b, n); }
    STDMETHODIMP SetUnknown(REFGUID k, IUnknown* u) override { return attrs_->SetUnknown(k, u); }
    STDMETHODIMP LockStore() override { return attrs_->LockStore(); }
    STDMETHODIMP UnlockStore() override { return attrs_->UnlockStore(); }
    STDMETHODIMP GetCount(UINT32* n) override { return attrs_->GetCount(n); }
    STDMETHODIMP GetItemByIndex(UINT32 i, GUID* k, PROPVARIANT* v) override { return attrs_->GetItemByIndex(i, k, v); }
    STDMETHODIMP CopyAllItems(IMFAttributes* dest) override { return attrs_->CopyAllItems(dest); }

protected:
    // Throws nothing: a failed store leaves attrs_ null and creation fails in Initialize.
    AttributesImpl() noexcept { MFCreateAttributes(&attrs_, 8); }
    ComPtr<IMFAttributes> attrs_;
};

// For the KS property sets that apps and the Frame Server ask about: none supported.
inline HRESULT ksNotFound() noexcept { return HRESULT_FROM_WIN32(ERROR_SET_NOT_FOUND); }

// Optional tracing to OutputDebugString (DebugView), enabled by the registry value
// HKLM\SOFTWARE\Deep Media\EZM\Camera, string value TraceFile. Off: nothing is formatted.
void trace(const wchar_t* format, ...) noexcept;

} // namespace ezmcam
