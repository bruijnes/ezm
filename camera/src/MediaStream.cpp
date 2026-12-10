// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
// Portions derived from VCamSample (Copyright (c) 2024-2026 Simon Mourier, MIT License);
// see camera/NOTICE.md.
#include "MediaStream.h"

#include <ezm/CameraFrame.h>

namespace ezmcam {

using namespace ezm::camera;

namespace {

constexpr LONGLONG kFrameDuration = 10'000'000 / kFrameRate; // 100 ns units

HRESULT makeType(const GUID& subtype, IMFMediaType** out)
{
    ComPtr<IMFMediaType> type;
    HRESULT hr = MFCreateMediaType(&type);
    const bool nv12 = subtype == MFVideoFormat_NV12;
    const UINT32 stride = nv12 ? kWidth : kStride;
    if (SUCCEEDED(hr)) hr = type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    if (SUCCEEDED(hr)) hr = type->SetGUID(MF_MT_SUBTYPE, subtype);
    if (SUCCEEDED(hr)) hr = MFSetAttributeSize(type.Get(), MF_MT_FRAME_SIZE, kWidth, kHeight);
    if (SUCCEEDED(hr)) hr = MFSetAttributeRatio(type.Get(), MF_MT_FRAME_RATE, kFrameRate, 1);
    if (SUCCEEDED(hr)) hr = MFSetAttributeRatio(type.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    if (SUCCEEDED(hr)) hr = type->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    if (SUCCEEDED(hr)) hr = type->SetUINT32(MF_MT_ALL_SAMPLES_INDEPENDENT, TRUE);
    if (SUCCEEDED(hr)) hr = type->SetUINT32(MF_MT_DEFAULT_STRIDE, stride);
    if (SUCCEEDED(hr)) hr = type->SetUINT32(MF_MT_FIXED_SIZE_SAMPLES, TRUE);
    if (SUCCEEDED(hr)) hr = type->SetUINT32(MF_MT_SAMPLE_SIZE, nv12 ? kWidth * kHeight * 3 / 2 : kStride * kHeight);
    if (SUCCEEDED(hr))
        hr = type->SetUINT32(MF_MT_AVG_BITRATE, (nv12 ? kWidth * kHeight * 12 : kWidth * kHeight * 32) * kFrameRate);
    if (SUCCEEDED(hr) && nv12) {
        // What FrameSource's conversion does.
        hr = type->SetUINT32(MF_MT_YUV_MATRIX, MFVideoTransferMatrix_BT709);
        if (SUCCEEDED(hr)) hr = type->SetUINT32(MF_MT_VIDEO_NOMINAL_RANGE, MFNominalRange_16_235);
        if (SUCCEEDED(hr)) hr = type->SetUINT32(MF_MT_VIDEO_PRIMARIES, MFVideoPrimaries_BT709);
        if (SUCCEEDED(hr)) hr = type->SetUINT32(MF_MT_TRANSFER_FUNCTION, MFVideoTransFunc_709);
    }
    if (SUCCEEDED(hr)) *out = type.Detach();
    return hr;
}

} // namespace

// Calls the stream back when a paced request is due (MFScheduleWorkItem).
class MediaStream::Pacer final : public IMFAsyncCallback
{
public:
    Pacer(MediaStream* stream, std::uint64_t generation) : stream_(stream), generation_(generation) {}
    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override
    {
        if (ppv == nullptr) return E_POINTER;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IMFAsyncCallback)) {
            *ppv = static_cast<IMFAsyncCallback*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    EZMCAM_REFCOUNT
    STDMETHODIMP GetParameters(DWORD*, DWORD*) override { return E_NOTIMPL; }
    STDMETHODIMP Invoke(IMFAsyncResult*) override
    {
        stream_->onPaced(generation_);
        return S_OK;
    }

private:
    ~Pacer() = default;
    ObjectCount count_;
    LONG refs_ = 1;
    ComPtr<MediaStream> stream_;
    std::uint64_t generation_;
};

HRESULT MediaStream::create(IMFMediaSource* source, DWORD id, MediaStream** out)
{
    if (out == nullptr) return E_POINTER;
    *out = nullptr;
    ComPtr<MediaStream> stream;
    try {
        stream.Attach(new MediaStream()); // FrameSource allocates its idle frame
    } catch (...) {
        return E_OUTOFMEMORY;
    }
    const HRESULT hr = stream->initialize(source, id);
    if (FAILED(hr)) return hr;
    *out = stream.Detach();
    return S_OK;
}

MediaStream::~MediaStream() = default;

HRESULT MediaStream::initialize(IMFMediaSource* source, DWORD id)
{
    if (!attrs_) return E_OUTOFMEMORY;
    source_ = source;
    id_ = id;
    HRESULT hr = SetGUID(MF_DEVICESTREAM_STREAM_CATEGORY, PINNAME_VIDEO_CAPTURE);
    if (SUCCEEDED(hr)) hr = SetUINT32(MF_DEVICESTREAM_STREAM_ID, id);
    if (SUCCEEDED(hr)) hr = SetUINT32(MF_DEVICESTREAM_FRAMESERVER_SHARED, 1);
    if (SUCCEEDED(hr)) hr = SetUINT32(MF_DEVICESTREAM_ATTRIBUTE_FRAMESOURCE_TYPES, MFFrameSourceTypes_Color);
    if (SUCCEEDED(hr)) hr = MFCreateEventQueue(&queue_);

    // NV12 first: what most apps and the Frame Server prefer.
    ComPtr<IMFMediaType> nv12, rgb32;
    if (SUCCEEDED(hr)) hr = makeType(MFVideoFormat_NV12, &nv12);
    if (SUCCEEDED(hr)) hr = makeType(MFVideoFormat_RGB32, &rgb32);
    if (FAILED(hr)) return hr;
    IMFMediaType* types[] = { nv12.Get(), rgb32.Get() };
    hr = MFCreateStreamDescriptor(id, 2, types, &descriptor_);
    ComPtr<IMFMediaTypeHandler> handler;
    if (SUCCEEDED(hr)) hr = descriptor_->GetMediaTypeHandler(&handler);
    if (SUCCEEDED(hr)) hr = handler->SetCurrentMediaType(nv12.Get());
    return hr;
}

STDMETHODIMP MediaStream::QueryInterface(REFIID riid, void** ppv)
{
    if (ppv == nullptr) return E_POINTER;
    if (riid == __uuidof(IUnknown) || riid == __uuidof(IMFMediaEventGenerator) || riid == __uuidof(IMFMediaStream)
        || riid == __uuidof(IMFMediaStream2))
        *ppv = static_cast<IMFMediaStream2*>(this);
    else if (riid == __uuidof(IMFAttributes))
        *ppv = static_cast<IMFAttributes*>(this);
    else if (riid == __uuidof(IKsControl))
        *ppv = static_cast<IKsControl*>(this);
    else {
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    AddRef();
    return S_OK;
}

// IMFMediaEventGenerator

STDMETHODIMP MediaStream::BeginGetEvent(IMFAsyncCallback* callback, IUnknown* state)
{
    std::lock_guard lock(lock_);
    return queue_ ? queue_->BeginGetEvent(callback, state) : MF_E_SHUTDOWN;
}

STDMETHODIMP MediaStream::EndGetEvent(IMFAsyncResult* result, IMFMediaEvent** event)
{
    std::lock_guard lock(lock_);
    return queue_ ? queue_->EndGetEvent(result, event) : MF_E_SHUTDOWN;
}

STDMETHODIMP MediaStream::GetEvent(DWORD flags, IMFMediaEvent** event)
{
    // May block (without MF_EVENT_FLAG_NO_WAIT): not under the lock.
    ComPtr<IMFMediaEventQueue> queue;
    {
        std::lock_guard lock(lock_);
        queue = queue_;
    }
    return queue ? queue->GetEvent(flags, event) : MF_E_SHUTDOWN;
}

STDMETHODIMP MediaStream::QueueEvent(MediaEventType type, REFGUID extended, HRESULT status, const PROPVARIANT* value)
{
    std::lock_guard lock(lock_);
    return queue_ ? queue_->QueueEventParamVar(type, extended, status, value) : MF_E_SHUTDOWN;
}

// IMFMediaStream

STDMETHODIMP MediaStream::GetMediaSource(IMFMediaSource** source)
{
    if (source == nullptr) return E_POINTER;
    std::lock_guard lock(lock_);
    *source = nullptr;
    if (!source_) return MF_E_SHUTDOWN;
    return source_.CopyTo(source);
}

STDMETHODIMP MediaStream::GetStreamDescriptor(IMFStreamDescriptor** descriptor)
{
    if (descriptor == nullptr) return E_POINTER;
    std::lock_guard lock(lock_);
    *descriptor = nullptr;
    if (!descriptor_) return MF_E_SHUTDOWN;
    return descriptor_.CopyTo(descriptor);
}

STDMETHODIMP MediaStream::RequestSample(IUnknown* token)
{
    std::lock_guard lock(lock_);
    if (!queue_) return MF_E_SHUTDOWN;
    if (state_ != MF_STREAM_STATE_RUNNING) return MF_E_INVALIDREQUEST;

    // One frame per frame period: deliver now if this one is due, else when it is.
    const LONGLONG now = MFGetSystemTime();
    if (nextDue_ < now - kFrameDuration) nextDue_ = now; // fell behind (or first frame): no burst
    const LONGLONG wait = nextDue_ - now;
    nextDue_ += kFrameDuration;
    try {
        if (wait < 10'000 && pending_.empty()) { // under 1 ms early
            const HRESULT hr = deliver(token);
            // All samples still with the app: try again a frame later instead of failing.
            return hr == MF_E_SAMPLEALLOCATOR_EMPTY ? schedule(token, kFrameDuration, false) : hr;
        }
        return schedule(token, wait, false);
    } catch (...) {
        return E_OUTOFMEMORY;
    }
}

HRESULT MediaStream::schedule(IUnknown* token, LONGLONG wait, bool front)
{
    Pending item;
    item.token = token;
    item.generation = generation_;
    ComPtr<IMFAsyncResult> result;
    auto* pacer = new (std::nothrow) Pacer(this, generation_);
    if (pacer == nullptr) return E_OUTOFMEMORY;
    HRESULT hr = MFCreateAsyncResult(nullptr, pacer, nullptr, &result);
    if (SUCCEEDED(hr)) hr = MFScheduleWorkItemEx(result.Get(), -std::max<LONGLONG>(1, wait / 10'000), &item.key);
    pacer->Release();
    if (FAILED(hr)) return front ? hr : deliver(token);
    if (front)
        pending_.push_front(std::move(item));
    else
        pending_.push_back(std::move(item));
    return S_OK;
}

void MediaStream::onPaced(std::uint64_t generation)
{
    std::lock_guard lock(lock_);
    // A callback from before a stop or pause (cancelled too late): not for this run.
    if (generation != generation_ || pending_.empty()) return;
    try {
        auto item = std::move(pending_.front());
        pending_.pop_front();
        if (queue_ && state_ == MF_STREAM_STATE_RUNNING) {
            HRESULT hr = deliver(item.token.Get());
            if (hr == MF_E_SAMPLEALLOCATOR_EMPTY) hr = schedule(item.token.Get(), kFrameDuration, true);
            if (FAILED(hr)) queue_->QueueEventParamVar(MEError, GUID_NULL, hr, nullptr);
        }
    } catch (...) {
        if (queue_) queue_->QueueEventParamVar(MEError, GUID_NULL, E_OUTOFMEMORY, nullptr);
    }
}

void MediaStream::cancelPending()
{
    for (auto& item : pending_) MFCancelWorkItem(item.key);
    pending_.clear();
    ++generation_;
}

HRESULT MediaStream::newSample(IMFSample** sample)
{
    if (allocator_) {
        const HRESULT hr = allocator_->AllocateSample(sample);
        if (hr != MF_E_NOT_INITIALIZED) return hr;
    }
    // No allocator from the Frame Server (a test that loads the source itself): our own.
    ComPtr<IMFSample> own;
    ComPtr<IMFMediaBuffer> buffer;
    HRESULT hr = MFCreateSample(&own);
    if (SUCCEEDED(hr))
        hr = MFCreate2DMediaBuffer(kWidth, kHeight,
                                   format_ == FrameSource::Format::Nv12 ? MFVideoFormat_NV12.Data1 : MFVideoFormat_RGB32.Data1,
                                   FALSE, &buffer);
    if (SUCCEEDED(hr)) hr = own->AddBuffer(buffer.Get());
    if (SUCCEEDED(hr)) *sample = own.Detach();
    return hr;
}

HRESULT MediaStream::deliver(IUnknown* token)
{
    ComPtr<IMFSample> sample;
    HRESULT hr = newSample(&sample);
    ComPtr<IMFMediaBuffer> buffer;
    if (SUCCEEDED(hr)) hr = sample->GetBufferByIndex(0, &buffer);
    if (FAILED(hr)) return hr;

    ComPtr<IMF2DBuffer2> buffer2d;
    if (SUCCEEDED(buffer.As(&buffer2d))) {
        BYTE *scanline = nullptr, *start = nullptr;
        LONG pitch = 0;
        DWORD length = 0;
        hr = buffer2d->Lock2DSize(MF2DBuffer_LockFlags_Write, &scanline, &pitch, &start, &length);
        if (SUCCEEDED(hr)) {
            hr = frames_.copyTo(format_, scanline, pitch, length);
            buffer2d->Unlock2D();
        }
    } else {
        BYTE* data = nullptr;
        DWORD max = 0;
        hr = buffer->Lock(&data, &max, nullptr);
        if (SUCCEEDED(hr)) {
            const LONG pitch = format_ == FrameSource::Format::Nv12 ? static_cast<LONG>(kWidth) : static_cast<LONG>(kStride);
            hr = frames_.copyTo(format_, data, pitch, max);
            buffer->Unlock();
        }
    }
    if (SUCCEEDED(hr))
        hr = buffer->SetCurrentLength(format_ == FrameSource::Format::Nv12 ? kWidth * kHeight * 3 / 2 : kStride * kHeight);
    if (SUCCEEDED(hr)) hr = sample->SetSampleTime(MFGetSystemTime());
    if (SUCCEEDED(hr)) hr = sample->SetSampleDuration(kFrameDuration);
    // Samples are recycled: never leave the previous request's token on one.
    if (SUCCEEDED(hr)) hr = token != nullptr ? sample->SetUnknown(MFSampleExtension_Token, token) : S_OK;
    if (SUCCEEDED(hr) && token == nullptr) sample->DeleteItem(MFSampleExtension_Token);
    if (SUCCEEDED(hr)) hr = queue_->QueueEventParamUnk(MEMediaSample, GUID_NULL, S_OK, sample.Get());
    return hr;
}

// IMFMediaStream2

STDMETHODIMP MediaStream::SetStreamState(MF_STREAM_STATE state)
{
    std::lock_guard lock(lock_);
    if (!queue_) return MF_E_SHUTDOWN;
    if (state == state_) return S_OK;
    switch (state) {
    case MF_STREAM_STATE_PAUSED:
        if (state_ != MF_STREAM_STATE_RUNNING) return MF_E_INVALID_STATE_TRANSITION;
        cancelPending();
        state_ = state;
        return S_OK;
    case MF_STREAM_STATE_RUNNING:
        return start(nullptr);
    case MF_STREAM_STATE_STOPPED:
        return stop();
    default:
        return MF_E_INVALID_STATE_TRANSITION;
    }
}

STDMETHODIMP MediaStream::GetStreamState(MF_STREAM_STATE* state)
{
    if (state == nullptr) return E_POINTER;
    std::lock_guard lock(lock_);
    *state = state_;
    return S_OK;
}

// From the source

HRESULT MediaStream::start(IMFMediaType* type)
{
    std::lock_guard lock(lock_);
    if (!queue_) return MF_E_SHUTDOWN;
    if (type != nullptr) type_ = type;
    if (type_) {
        GUID subtype = GUID_NULL;
        if (SUCCEEDED(type_->GetGUID(MF_MT_SUBTYPE, &subtype)))
            format_ = subtype == MFVideoFormat_RGB32 ? FrameSource::Format::Rgb32 : FrameSource::Format::Nv12;
    }
    trace(L"MediaStream: start (%s)", format_ == FrameSource::Format::Nv12 ? L"NV12" : L"RGB32");
    if (allocator_ && type_) {
        allocator_->UninitializeSampleAllocator();
        const HRESULT hr = allocator_->InitializeSampleAllocator(10, type_.Get());
        if (FAILED(hr)) return hr;
    }
    nextDue_ = 0;
    state_ = MF_STREAM_STATE_RUNNING;
    return queue_->QueueEventParamVar(MEStreamStarted, GUID_NULL, S_OK, nullptr);
}

HRESULT MediaStream::stop()
{
    std::lock_guard lock(lock_);
    if (!queue_) return MF_E_SHUTDOWN;
    trace(L"MediaStream: stop");
    cancelPending();
    if (allocator_) allocator_->UninitializeSampleAllocator();
    state_ = MF_STREAM_STATE_STOPPED;
    return queue_->QueueEventParamVar(MEStreamStopped, GUID_NULL, S_OK, nullptr);
}

void MediaStream::shutdown()
{
    std::lock_guard lock(lock_);
    cancelPending();
    if (queue_) queue_->Shutdown();
    queue_.Reset();
    if (allocator_) allocator_->UninitializeSampleAllocator();
    allocator_.Reset();
    descriptor_.Reset();
    source_.Reset();
    type_.Reset();
    state_ = MF_STREAM_STATE_STOPPED;
}

HRESULT MediaStream::setAllocator(IUnknown* allocator)
{
    if (allocator == nullptr) return E_POINTER;
    std::lock_guard lock(lock_);
    if (allocator_) allocator_->UninitializeSampleAllocator();
    allocator_.Reset();
    const HRESULT hr = allocator->QueryInterface(IID_PPV_ARGS(&allocator_));
    // Arrived after the start: set it up for the running type now.
    if (SUCCEEDED(hr) && state_ == MF_STREAM_STATE_RUNNING && type_) return allocator_->InitializeSampleAllocator(10, type_.Get());
    return hr;
}

} // namespace ezmcam
