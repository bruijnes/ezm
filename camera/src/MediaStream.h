// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
// Portions derived from VCamSample (Copyright (c) 2024-2026 Simon Mourier, MIT License);
// see camera/NOTICE.md.
#pragma once

#include "Common.h"
#include "FrameSource.h"

#include <deque>

namespace ezmcam {

// The camera's one video stream: 1280x720 at 30 fps, NV12 (preferred) or RGB32.
// Delivers a sample per request, paced to the frame rate.
class MediaStream final : public AttributesImpl<IMFAttributes>, public IMFMediaStream2, public IKsControl
{
public:
    static HRESULT create(IMFMediaSource* source, DWORD id, MediaStream** out);

    // IUnknown
    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override;
    EZMCAM_REFCOUNT

    // IMFMediaEventGenerator
    STDMETHODIMP BeginGetEvent(IMFAsyncCallback* callback, IUnknown* state) override;
    STDMETHODIMP EndGetEvent(IMFAsyncResult* result, IMFMediaEvent** event) override;
    STDMETHODIMP GetEvent(DWORD flags, IMFMediaEvent** event) override;
    STDMETHODIMP QueueEvent(MediaEventType type, REFGUID extended, HRESULT status, const PROPVARIANT* value) override;

    // IMFMediaStream
    STDMETHODIMP GetMediaSource(IMFMediaSource** source) override;
    STDMETHODIMP GetStreamDescriptor(IMFStreamDescriptor** descriptor) override;
    STDMETHODIMP RequestSample(IUnknown* token) override;

    // IMFMediaStream2
    STDMETHODIMP SetStreamState(MF_STREAM_STATE state) override;
    STDMETHODIMP GetStreamState(MF_STREAM_STATE* state) override;

    // IKsControl
    STDMETHODIMP KsProperty(PKSPROPERTY, ULONG, LPVOID, ULONG, ULONG*) override { return ksNotFound(); }
    STDMETHODIMP KsMethod(PKSMETHOD, ULONG, LPVOID, ULONG, ULONG*) override { return ksNotFound(); }
    STDMETHODIMP KsEvent(PKSEVENT, ULONG, LPVOID, ULONG, ULONG*) override { return ksNotFound(); }

    // From the source.
    HRESULT start(IMFMediaType* type);
    HRESULT stop();
    void shutdown();
    HRESULT setAllocator(IUnknown* allocator);

private:
    MediaStream() = default;
    ~MediaStream();
    HRESULT initialize(IMFMediaSource* source, DWORD id);
    HRESULT deliver(IUnknown* token); // under lock_
    HRESULT newSample(IMFSample** sample);
    void cancelPending(); // under lock_
    class Pacer;
    friend class Pacer;
    void onPaced(std::uint64_t generation); // a paced request is due
    HRESULT schedule(IUnknown* token, LONGLONG wait, bool front); // under lock_

    ObjectCount count_;
    LONG refs_ = 1;
    std::recursive_mutex lock_;
    DWORD id_ = 0;
    MF_STREAM_STATE state_ = MF_STREAM_STATE_STOPPED;
    FrameSource::Format format_ = FrameSource::Format::Nv12;
    FrameSource frames_;
    ComPtr<IMFMediaSource> source_; // released at shutdown (the source owns the stream)
    ComPtr<IMFStreamDescriptor> descriptor_;
    ComPtr<IMFMediaEventQueue> queue_;
    ComPtr<IMFVideoSampleAllocatorEx> allocator_; // the Frame Server's
    ComPtr<IMFMediaType> type_;
    LONGLONG nextDue_ = 0; // MFGetSystemTime of the next frame
    struct Pending
    {
        ComPtr<IUnknown> token;
        MFWORKITEM_KEY key = 0;
        std::uint64_t generation = 0;
    };
    std::uint64_t generation_ = 0; // counts cancelPending()
    std::deque<Pending> pending_;
};

} // namespace ezmcam
