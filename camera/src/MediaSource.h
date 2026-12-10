// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
// Portions derived from VCamSample (Copyright (c) 2024-2026 Simon Mourier, MIT License);
// see camera/NOTICE.md.
#pragma once

#include "Common.h"
#include "MediaStream.h"

namespace ezmcam {

// The media source the Frame Server activates for "EZM Camera": one video stream.
class MediaSource final : public AttributesImpl<IMFAttributes>,
                          public IMFMediaSourceEx,
                          public IMFGetService,
                          public IKsControl,
                          public IMFSampleAllocatorControl
{
public:
    // attributes: the activator's, copied into the source's own (may be null).
    static HRESULT create(IMFAttributes* attributes, MediaSource** out);
    bool isShutDown();

    // IUnknown
    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override;
    EZMCAM_REFCOUNT

    // IMFMediaEventGenerator
    STDMETHODIMP BeginGetEvent(IMFAsyncCallback* callback, IUnknown* state) override;
    STDMETHODIMP EndGetEvent(IMFAsyncResult* result, IMFMediaEvent** event) override;
    STDMETHODIMP GetEvent(DWORD flags, IMFMediaEvent** event) override;
    STDMETHODIMP QueueEvent(MediaEventType type, REFGUID extended, HRESULT status, const PROPVARIANT* value) override;

    // IMFMediaSource
    STDMETHODIMP CreatePresentationDescriptor(IMFPresentationDescriptor** descriptor) override;
    STDMETHODIMP GetCharacteristics(DWORD* characteristics) override;
    STDMETHODIMP Pause() override { return MF_E_INVALID_STATE_TRANSITION; }
    STDMETHODIMP Shutdown() override;
    STDMETHODIMP Start(IMFPresentationDescriptor* descriptor, const GUID* timeFormat, const PROPVARIANT* position) override;
    STDMETHODIMP Stop() override;

    // IMFMediaSourceEx
    STDMETHODIMP GetSourceAttributes(IMFAttributes** attributes) override;
    STDMETHODIMP GetStreamAttributes(DWORD streamId, IMFAttributes** attributes) override;
    STDMETHODIMP SetD3DManager(IUnknown*) override { return S_OK; } // frames are made on the CPU

    // IMFGetService
    STDMETHODIMP GetService(REFGUID, REFIID, LPVOID* object) override
    {
        if (object != nullptr) *object = nullptr;
        return MF_E_UNSUPPORTED_SERVICE;
    }

    // IKsControl
    STDMETHODIMP KsProperty(PKSPROPERTY, ULONG, LPVOID, ULONG, ULONG*) override { return ksNotFound(); }
    STDMETHODIMP KsMethod(PKSMETHOD, ULONG, LPVOID, ULONG, ULONG*) override { return ksNotFound(); }
    STDMETHODIMP KsEvent(PKSEVENT, ULONG, LPVOID, ULONG, ULONG*) override { return ksNotFound(); }

    // IMFSampleAllocatorControl
    STDMETHODIMP SetDefaultAllocator(DWORD streamId, IUnknown* allocator) override;
    STDMETHODIMP GetAllocatorUsage(DWORD streamId, DWORD* inputStreamId, MFSampleAllocatorUsage* usage) override;

private:
    MediaSource() = default;
    ~MediaSource() = default;
    HRESULT initialize(IMFAttributes* attributes);

    ObjectCount count_;
    LONG refs_ = 1;
    std::recursive_mutex lock_;
    ComPtr<IMFMediaEventQueue> queue_;
    ComPtr<IMFPresentationDescriptor> descriptor_;
    ComPtr<MediaStream> stream_; // stream id 0
};

} // namespace ezmcam
