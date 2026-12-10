// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
// Portions derived from VCamSample (Copyright (c) 2024-2026 Simon Mourier, MIT License);
// see camera/NOTICE.md.
#include "MediaSource.h"

#include <propvarutil.h>

namespace ezmcam {

HRESULT MediaSource::create(IMFAttributes* attributes, MediaSource** out)
{
    if (out == nullptr) return E_POINTER;
    *out = nullptr;
    ComPtr<MediaSource> source;
    source.Attach(new (std::nothrow) MediaSource());
    if (!source) return E_OUTOFMEMORY;
    const HRESULT hr = source->initialize(attributes);
    if (FAILED(hr)) {
        source->Shutdown();
        return hr;
    }
    *out = source.Detach();
    return S_OK;
}

HRESULT MediaSource::initialize(IMFAttributes* attributes)
{
    if (!attrs_) return E_OUTOFMEMORY;
    HRESULT hr = attributes != nullptr ? attributes->CopyAllItems(attrs_.Get()) : S_OK;

    // Sensor profiles, as camera-profile aware apps (Windows Camera, Teams) look for them.
    ComPtr<IMFSensorProfileCollection> profiles;
    ComPtr<IMFSensorProfile> profile;
    if (SUCCEEDED(hr)) hr = MFCreateSensorProfileCollection(&profiles);
    if (SUCCEEDED(hr)) hr = MFCreateSensorProfile(KSCAMERAPROFILE_Legacy, 0, nullptr, &profile);
    if (SUCCEEDED(hr)) hr = profile->AddProfileFilter(0, L"((RES==;FRT<=30,1;SUT==))");
    if (SUCCEEDED(hr)) hr = profiles->AddProfile(profile.Get());
    if (SUCCEEDED(hr)) hr = SetUnknown(MF_DEVICEMFT_SENSORPROFILE_COLLECTION, profiles.Get());

    if (SUCCEEDED(hr)) hr = MediaStream::create(this, 0, &stream_);
    ComPtr<IMFStreamDescriptor> streamDescriptor;
    if (SUCCEEDED(hr)) hr = stream_->GetStreamDescriptor(&streamDescriptor);
    IMFStreamDescriptor* descriptors[] = { streamDescriptor.Get() };
    if (SUCCEEDED(hr)) hr = MFCreatePresentationDescriptor(1, descriptors, &descriptor_);
    if (SUCCEEDED(hr)) hr = MFCreateEventQueue(&queue_);
    trace(L"MediaSource: initialize 0x%08X", hr);
    return hr;
}

bool MediaSource::isShutDown()
{
    std::lock_guard lock(lock_);
    return !queue_;
}

STDMETHODIMP MediaSource::QueryInterface(REFIID riid, void** ppv)
{
    if (ppv == nullptr) return E_POINTER;
    if (riid == __uuidof(IUnknown) || riid == __uuidof(IMFMediaEventGenerator) || riid == __uuidof(IMFMediaSource)
        || riid == __uuidof(IMFMediaSourceEx))
        *ppv = static_cast<IMFMediaSourceEx*>(this);
    else if (riid == __uuidof(IMFAttributes))
        *ppv = static_cast<IMFAttributes*>(this);
    else if (riid == __uuidof(IMFGetService))
        *ppv = static_cast<IMFGetService*>(this);
    else if (riid == __uuidof(IKsControl))
        *ppv = static_cast<IKsControl*>(this);
    else if (riid == __uuidof(IMFSampleAllocatorControl))
        *ppv = static_cast<IMFSampleAllocatorControl*>(this);
    else {
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    AddRef();
    return S_OK;
}

// IMFMediaEventGenerator

STDMETHODIMP MediaSource::BeginGetEvent(IMFAsyncCallback* callback, IUnknown* state)
{
    std::lock_guard lock(lock_);
    return queue_ ? queue_->BeginGetEvent(callback, state) : MF_E_SHUTDOWN;
}

STDMETHODIMP MediaSource::EndGetEvent(IMFAsyncResult* result, IMFMediaEvent** event)
{
    std::lock_guard lock(lock_);
    return queue_ ? queue_->EndGetEvent(result, event) : MF_E_SHUTDOWN;
}

STDMETHODIMP MediaSource::GetEvent(DWORD flags, IMFMediaEvent** event)
{
    ComPtr<IMFMediaEventQueue> queue;
    {
        std::lock_guard lock(lock_);
        queue = queue_;
    }
    return queue ? queue->GetEvent(flags, event) : MF_E_SHUTDOWN;
}

STDMETHODIMP MediaSource::QueueEvent(MediaEventType type, REFGUID extended, HRESULT status, const PROPVARIANT* value)
{
    std::lock_guard lock(lock_);
    return queue_ ? queue_->QueueEventParamVar(type, extended, status, value) : MF_E_SHUTDOWN;
}

// IMFMediaSource

STDMETHODIMP MediaSource::CreatePresentationDescriptor(IMFPresentationDescriptor** descriptor)
{
    if (descriptor == nullptr) return E_POINTER;
    std::lock_guard lock(lock_);
    *descriptor = nullptr;
    return descriptor_ ? descriptor_->Clone(descriptor) : MF_E_SHUTDOWN;
}

STDMETHODIMP MediaSource::GetCharacteristics(DWORD* characteristics)
{
    if (characteristics == nullptr) return E_POINTER;
    std::lock_guard lock(lock_);
    if (!queue_) return MF_E_SHUTDOWN;
    *characteristics = MFMEDIASOURCE_IS_LIVE;
    return S_OK;
}

STDMETHODIMP MediaSource::Shutdown()
{
    std::lock_guard lock(lock_);
    trace(L"MediaSource: shutdown");
    if (queue_) queue_->Shutdown();
    queue_.Reset();
    if (stream_) stream_->shutdown();
    stream_.Reset();
    descriptor_.Reset();
    return S_OK;
}

STDMETHODIMP MediaSource::Start(IMFPresentationDescriptor* descriptor, const GUID* timeFormat, const PROPVARIANT* position)
{
    if (descriptor == nullptr || position == nullptr) return E_POINTER;
    if (timeFormat != nullptr && *timeFormat != GUID_NULL) return MF_E_UNSUPPORTED_TIME_FORMAT;
    std::lock_guard lock(lock_);
    if (!queue_ || !descriptor_) return MF_E_SHUTDOWN;

    DWORD count = 0;
    HRESULT hr = descriptor->GetStreamDescriptorCount(&count);
    if (FAILED(hr)) return hr;
    if (count != 1) return E_INVALIDARG;
    BOOL selected = FALSE;
    ComPtr<IMFStreamDescriptor> streamDescriptor;
    hr = descriptor->GetStreamDescriptorByIndex(0, &selected, &streamDescriptor);
    DWORD id = 0;
    if (SUCCEEDED(hr)) hr = streamDescriptor->GetStreamIdentifier(&id);
    if (FAILED(hr)) return hr;
    if (id != 0) return E_INVALIDARG;

    MF_STREAM_STATE state = MF_STREAM_STATE_STOPPED;
    stream_->GetStreamState(&state);
    if (selected) {
        ComPtr<IMFMediaTypeHandler> handler;
        ComPtr<IMFMediaType> type;
        hr = descriptor_->SelectStream(0);
        if (SUCCEEDED(hr)) hr = streamDescriptor->GetMediaTypeHandler(&handler);
        if (SUCCEEDED(hr)) hr = handler->GetCurrentMediaType(&type);
        ComPtr<IUnknown> unknown;
        if (SUCCEEDED(hr)) hr = stream_.As(&unknown);
        if (SUCCEEDED(hr))
            hr = queue_->QueueEventParamUnk(state == MF_STREAM_STATE_STOPPED ? MENewStream : MEUpdatedStream, GUID_NULL, S_OK,
                                            unknown.Get());
        if (SUCCEEDED(hr)) hr = stream_->start(type.Get());
    } else {
        hr = descriptor_->DeselectStream(0);
        if (SUCCEEDED(hr) && state != MF_STREAM_STATE_STOPPED) hr = stream_->stop();
    }
    if (FAILED(hr)) return hr;

    PROPVARIANT time;
    InitPropVariantFromInt64(MFGetSystemTime(), &time);
    hr = queue_->QueueEventParamVar(MESourceStarted, GUID_NULL, S_OK, &time);
    PropVariantClear(&time);
    return hr;
}

STDMETHODIMP MediaSource::Stop()
{
    std::lock_guard lock(lock_);
    if (!queue_ || !descriptor_) return MF_E_SHUTDOWN;
    MF_STREAM_STATE state = MF_STREAM_STATE_STOPPED;
    stream_->GetStreamState(&state);
    HRESULT hr = state != MF_STREAM_STATE_STOPPED ? stream_->stop() : S_OK;
    if (SUCCEEDED(hr)) hr = descriptor_->DeselectStream(0);
    if (FAILED(hr)) return hr;
    PROPVARIANT time;
    InitPropVariantFromInt64(MFGetSystemTime(), &time);
    hr = queue_->QueueEventParamVar(MESourceStopped, GUID_NULL, S_OK, &time);
    PropVariantClear(&time);
    return hr;
}

// IMFMediaSourceEx

STDMETHODIMP MediaSource::GetSourceAttributes(IMFAttributes** attributes)
{
    if (attributes == nullptr) return E_POINTER;
    *attributes = static_cast<IMFAttributes*>(this);
    AddRef();
    return S_OK;
}

STDMETHODIMP MediaSource::GetStreamAttributes(DWORD streamId, IMFAttributes** attributes)
{
    if (attributes == nullptr) return E_POINTER;
    std::lock_guard lock(lock_);
    *attributes = nullptr;
    if (!stream_) return MF_E_SHUTDOWN;
    if (streamId != 0) return MF_E_INVALIDSTREAMNUMBER;
    return stream_->QueryInterface(IID_PPV_ARGS(attributes));
}

// IMFSampleAllocatorControl

STDMETHODIMP MediaSource::SetDefaultAllocator(DWORD streamId, IUnknown* allocator)
{
    std::lock_guard lock(lock_);
    if (!stream_) return MF_E_SHUTDOWN;
    if (streamId != 0) return MF_E_INVALIDSTREAMNUMBER;
    return stream_->setAllocator(allocator);
}

STDMETHODIMP MediaSource::GetAllocatorUsage(DWORD streamId, DWORD* inputStreamId, MFSampleAllocatorUsage* usage)
{
    if (inputStreamId == nullptr || usage == nullptr) return E_POINTER;
    if (streamId != 0) return MF_E_INVALIDSTREAMNUMBER;
    *inputStreamId = streamId;
    *usage = MFSampleAllocatorUsage_UsesProvidedAllocator;
    return S_OK;
}

} // namespace ezmcam
