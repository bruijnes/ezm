// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#include "WebcamCapture.h"

#include <ezm/CameraFrame.h>

#include <algorithm>
#include <atomic>
#include <deque>
#include <mutex>
#include <thread>

#if JUCE_WINDOWS
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <wrl/client.h>
#include <cfgmgr32.h>
#pragma comment(lib, "cfgmgr32.lib")
#pragma comment(lib, "mfplat.lib")
#pragma comment(lib, "mf.lib")
#pragma comment(lib, "mfreadwrite.lib")
#pragma comment(lib, "mfuuid.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "advapi32.lib")
#endif

namespace {

juce::uint32 nowMs() { return juce::Time::getMillisecondCounter(); }

constexpr int kFrameWidth = static_cast<int>(ezm::camera::kWidth);
constexpr int kFrameHeight = static_cast<int>(ezm::camera::kHeight);
// Frames kept for reuse: the newest, the one CameraOutput shows, the preview's, one to fill.
constexpr std::size_t kPoolSize = 6;

#if JUCE_WINDOWS
// One start(): what its thread works with. stop() does not wait for the thread (closing a
// device can take a while); a session that is no longer current only finishes releasing
// the device, and the next waits for that before opening (WebcamCapture::Impl::run).
struct CaptureSession
{
    juce::uint64 generation = 0;
    webcam::Device device;
    juce::String format;
    HANDLE stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    HANDLE done = CreateEventW(nullptr, TRUE, FALSE, nullptr); // the thread has finished
    std::vector<std::shared_ptr<CaptureSession>> previous; // stopped ones of the same device

    // Its frames: a few images, reused once nobody else refers to them.
    std::vector<juce::Image> pool;
    webcam::Converter converter;

    juce::Image freeImage()
    {
        for (auto& image : pool)
            if (image.getReferenceCount() == 1) return image; // only the pool has it
        juce::Image image(juce::Image::ARGB, kFrameWidth, kFrameHeight, false, juce::SoftwareImageType());
        if (pool.size() < kPoolSize) pool.push_back(image);
        return image;
    }

    ~CaptureSession()
    {
        CloseHandle(stop);
        CloseHandle(done);
    }
};

// Stopped, maybe still releasing their device (message thread). Of all captures together:
// a switch opens a webcam in another capture than the one that just let go of it.
std::vector<std::shared_ptr<CaptureSession>>& retiredSessions()
{
    static std::vector<std::shared_ptr<CaptureSession>> sessions;
    return sessions;
}
#endif

} // namespace

struct WebcamCapture::Impl
{
    // Settings, from any thread.
    std::atomic<int> fit{ 0 }; // VirtualCamera::Fit
    std::atomic<bool> mirror{ false };

    mutable std::mutex mutex; // guards everything below
    juce::uint64 generation = 0; // the current session's (an older one's results are dropped)
    Status status;
    std::deque<juce::uint32> arrivals; // when frames came, for the frame rate
    juce::Image latest;
    juce::uint64 latestSerial = 0;
    std::atomic<juce::uint32> lastFrameAt{ 0 };
    std::atomic<bool> anyFrame{ false };

    // Changes the status, unless an older session asks.
    template <typename Change>
    void update(juce::uint64 session, Change&& change)
    {
        const std::lock_guard lock(mutex);
        if (session == generation) change(status);
    }

    void setStatus(juce::uint64 session, State state, const juce::String& message = {})
    {
        update(session, [&](Status& s) {
            s.state = state;
            s.message = message;
            if (state != State::Running) s.format = {};
        });
    }

    void publish(juce::uint64 session, juce::Image frame)
    {
        const auto now = nowMs();
        const std::lock_guard lock(mutex);
        if (session != generation) return;
        lastFrameAt = now; // first, so that a reader that sees the new serial sees it too
        anyFrame = true;
        latest = std::move(frame);
        ++latestSerial;
        arrivals.push_back(now);
        while (!arrivals.empty() && now - arrivals.front() > 1000) arrivals.pop_front();
    }

#if JUCE_WINDOWS
    std::shared_ptr<CaptureSession> active;                // the current one (message thread)

    int captureOnce(CaptureSession& session); // the delay before trying again (ms)
    void run(const std::shared_ptr<CaptureSession>& session);
#endif
};

#if JUCE_WINDOWS

using Microsoft::WRL::ComPtr;

namespace {

juce::String hex(HRESULT hr) { return "0x" + juce::String::toHexString(static_cast<juce::uint32>(hr)).paddedLeft('0', 8); }

juce::String allocatedString(IMFAttributes* attributes, const GUID& key)
{
    wchar_t* text = nullptr;
    UINT32 length = 0;
    if (FAILED(attributes->GetAllocatedString(key, &text, &length)) || text == nullptr) return {};
    juce::String s(text);
    CoTaskMemFree(text);
    return s;
}

// All video capture devices (EZM Camera included), with their activation objects.
void enumerate(std::vector<webcam::Device>& devices, std::vector<ComPtr<IMFActivate>>& activates)
{
    ComPtr<IMFAttributes> attributes;
    IMFActivate** list = nullptr;
    UINT32 count = 0;
    if (FAILED(MFCreateAttributes(&attributes, 1))
        || FAILED(attributes->SetGUID(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE, MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID))
        || FAILED(MFEnumDeviceSources(attributes.Get(), &list, &count)))
        return;
    for (UINT32 i = 0; i < count; ++i) {
        devices.push_back({ allocatedString(list[i], MF_DEVSOURCE_ATTRIBUTE_FRIENDLY_NAME),
                            allocatedString(list[i], MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_SYMBOLIC_LINK) });
        activates.emplace_back(list[i]);
        list[i]->Release(); // (the ComPtr has its own reference)
    }
    CoTaskMemFree(list);
}

juce::String registryValue(HKEY root, const wchar_t* key)
{
    wchar_t value[32] = {};
    DWORD size = sizeof value;
    if (RegGetValueW(root, key, L"Value", RRF_RT_REG_SZ, nullptr, value, &size) != ERROR_SUCCESS) return {};
    return juce::String(value);
}

// Windows' camera privacy settings, when they keep desktop apps such as EZM from cameras.
juce::String privacyBlock()
{
    constexpr const wchar_t* kKey = L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\CapabilityAccessManager\\ConsentStore\\webcam";
    constexpr const wchar_t* kDesktopKey
        = L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\CapabilityAccessManager\\ConsentStore\\webcam\\NonPackaged";
    if (registryValue(HKEY_LOCAL_MACHINE, kKey) == "Deny")
        return "Windows blocks the camera for this computer: turn on Settings > Privacy & security > Camera > Camera access";
    if (registryValue(HKEY_CURRENT_USER, kKey) == "Deny")
        return "Windows blocks the camera for apps: turn on Settings > Privacy & security > Camera > Let apps access your camera";
    if (registryValue(HKEY_CURRENT_USER, kDesktopKey) == "Deny")
        return "Windows blocks the camera for desktop apps: turn on Settings > Privacy & security > Camera > "
               "Let desktop apps access your camera";
    return {};
}

// The reader's callback: keeps the newest sample (an older one not taken yet is dropped)
// and asks for the next at once, so that one request is always pending and the device never
// queues frames. Errors and device events are passed on; `wake` tells the capture thread.
// Shared with the thread through Shared, which outlives both (a late callback is harmless).
class ReaderCallback final : public IMFSourceReaderCallback
{
public:
    struct Shared
    {
        HANDLE wake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        std::mutex mutex; // the sample and the state
        ComPtr<IMFSample> sample;
        HRESULT error = S_OK;
        bool typeChanged = false; // the reader changed the output type (the capture thread reads it again)
        bool flushed = false;
        std::recursive_mutex readerMutex; // the reader, and each ReadSample (none once stopping)
        IMFSourceReader* reader = nullptr;
        bool stopping = false;
        ~Shared() { CloseHandle(wake); }
    };

    explicit ReaderCallback(std::shared_ptr<Shared> shared) : shared_(std::move(shared)) {}

    STDMETHODIMP QueryInterface(REFIID iid, void** object) override
    {
        if (object == nullptr) return E_POINTER;
        if (iid == IID_IUnknown || iid == IID_IMFSourceReaderCallback) {
            *object = static_cast<IMFSourceReaderCallback*>(this);
            AddRef();
            return S_OK;
        }
        *object = nullptr;
        return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return static_cast<ULONG>(++refs_); }
    STDMETHODIMP_(ULONG) Release() override
    {
        const auto n = --refs_;
        if (n == 0) delete this;
        return static_cast<ULONG>(n);
    }

    STDMETHODIMP OnReadSample(HRESULT hr, DWORD, DWORD flags, LONGLONG, IMFSample* sample) override
    {
        bool next = false;
        {
            const std::lock_guard lock(shared_->mutex);
            if (FAILED(hr)) shared_->error = hr;
            else if ((flags & MF_SOURCE_READERF_ERROR) != 0) shared_->error = E_FAIL;
            else if ((flags & MF_SOURCE_READERF_ENDOFSTREAM) != 0) shared_->error = MF_E_END_OF_STREAM;
            else {
                if ((flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED) != 0) shared_->typeChanged = true;
                if (sample != nullptr) shared_->sample = sample; // replaces one not converted yet
                next = true;
            }
        }
        if (next) {
            const std::lock_guard lock(shared_->readerMutex);
            if (!shared_->stopping && shared_->reader != nullptr) {
                const HRESULT r = shared_->reader->ReadSample(static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM), 0, nullptr,
                                                              nullptr, nullptr, nullptr);
                if (FAILED(r)) {
                    const std::lock_guard dataLock(shared_->mutex);
                    shared_->error = r;
                }
            }
        }
        SetEvent(shared_->wake);
        return S_OK;
    }

    STDMETHODIMP OnFlush(DWORD) override
    {
        {
            const std::lock_guard lock(shared_->mutex);
            shared_->flushed = true;
        }
        SetEvent(shared_->wake);
        return S_OK;
    }

    STDMETHODIMP OnEvent(DWORD, IMFMediaEvent* event) override
    {
        MediaEventType type = MEUnknown;
        if (event == nullptr || FAILED(event->GetType(&type))) return S_OK;
        HRESULT error = S_OK;
        if (type == MEVideoCaptureDeviceRemoved) error = MF_E_VIDEO_RECORDING_DEVICE_INVALIDATED;
        else if (type == MEVideoCaptureDevicePreempted) error = MF_E_VIDEO_RECORDING_DEVICE_PREEMPTED;
        else if (type == MEError) {
            HRESULT status = S_OK;
            event->GetStatus(&status);
            error = FAILED(status) ? status : E_FAIL;
        }
        if (FAILED(error)) {
            {
                const std::lock_guard lock(shared_->mutex);
                shared_->error = error;
            }
            SetEvent(shared_->wake);
        }
        return S_OK;
    }

private:
    std::shared_ptr<Shared> shared_;
    std::atomic<long> refs_{ 1 };
};

webcam::Pixels pixelsOf(const GUID& subtype)
{
    if (subtype == MFVideoFormat_NV12) return webcam::Pixels::NV12;
    if (subtype == MFVideoFormat_YUY2) return webcam::Pixels::YUY2;
    if (subtype == MFVideoFormat_MJPG) return webcam::Pixels::MJPG;
    if (subtype == MFVideoFormat_RGB32 || subtype == MFVideoFormat_ARGB32) return webcam::Pixels::RGB32;
    return webcam::Pixels::Other;
}

juce::String subtypeName(const GUID& subtype)
{
    if (subtype == MFVideoFormat_RGB32 || subtype == MFVideoFormat_ARGB32) return "RGB32";
    juce::String name;
    for (int i = 0; i < 4; ++i) {
        const auto c = static_cast<char>((subtype.Data1 >> (8 * i)) & 0xff);
        if (c < 32 || c > 126) return "other";
        name << juce::String::charToString(static_cast<juce::juce_wchar>(c));
    }
    return name.trim();
}

webcam::Format formatOf(IMFMediaType* type)
{
    webcam::Format f;
    GUID subtype = GUID_NULL;
    type->GetGUID(MF_MT_SUBTYPE, &subtype);
    f.pixels = pixelsOf(subtype);
    f.subtype = subtypeName(subtype);
    UINT32 w = 0, h = 0, num = 0, den = 1;
    MFGetAttributeSize(type, MF_MT_FRAME_SIZE, &w, &h);
    MFGetAttributeRatio(type, MF_MT_FRAME_RATE, &num, &den);
    f.width = static_cast<int>(w);
    f.height = static_cast<int>(h);
    f.rateNum = num;
    f.rateDen = den == 0 ? 1 : den;
    return f;
}

} // namespace

int WebcamCapture::Impl::captureOnce(CaptureSession& session)
{
    const auto& wanted = session.device;
    const auto gen = session.generation;
    const auto setStatus = [this, gen](State state, const juce::String& message = {}) { Impl::setStatus(gen, state, message); };
    const auto name = wanted.name.isNotEmpty() ? wanted.name : juce::String("The webcam");
    setStatus(State::Opening);
    if (const auto why = privacyBlock(); why.isNotEmpty()) {
        setStatus(State::Blocked, why);
        return 3000;
    }
    const auto failed = [&](HRESULT hr, const char* what) {
        if (hr == E_ACCESSDENIED) {
            const auto why = privacyBlock();
            setStatus(State::Blocked, why.isNotEmpty() ? why
                                                       : juce::String("Windows does not let EZM use the camera: check Settings > Privacy "
                                                                      "& security > Camera > Let desktop apps access your camera"));
            return 3000;
        }
        if (hr == HRESULT_FROM_WIN32(ERROR_SHARING_VIOLATION) || hr == MF_E_VIDEO_RECORDING_DEVICE_PREEMPTED
            || hr == MF_E_HW_MFT_FAILED_START_STREAMING) {
            setStatus(State::Busy, name + " is in use by another app; EZM tries again");
            return 3000;
        }
        if (hr == MF_E_VIDEO_RECORDING_DEVICE_INVALIDATED || hr == HRESULT_FROM_WIN32(ERROR_DEVICE_REMOVED)
            || hr == HRESULT_FROM_WIN32(ERROR_DEVICE_NOT_CONNECTED) || hr == MF_E_SHUTDOWN) {
            setStatus(State::Disconnected, "Webcam disconnected");
            return 2000;
        }
        if (hr == HRESULT_FROM_WIN32(ERROR_GEN_FAILURE)) { // (also a device held elsewhere, or no USB bandwidth left)
            setStatus(State::Busy, name + " does not respond; EZM tries again");
            return 3000;
        }
        setStatus(State::Failed, name + ": " + what + " failed (" + hex(hr) + ")");
        return 5000;
    };

    std::vector<webcam::Device> devices;
    std::vector<ComPtr<IMFActivate>> activates;
    enumerate(devices, activates);
    const int index = webcam::find(devices, wanted.link, wanted.name);
    if (index < 0) {
        setStatus(State::Disconnected, "Webcam disconnected");
        return 2000;
    }
    const auto activate = activates[static_cast<std::size_t>(index)];
    activates.clear();
    update(gen, [&](Status& s) { s.name = devices[static_cast<std::size_t>(index)].name; });

    ComPtr<IMFMediaSource> source;
    HRESULT hr = activate->ActivateObject(IID_PPV_ARGS(&source));
    if (FAILED(hr)) return failed(hr, "Opening the webcam");

    auto shared = std::make_shared<ReaderCallback::Shared>();
    ComPtr<IMFSourceReader> reader;
    {
        ComPtr<IMFSourceReaderCallback> callback;
        callback.Attach(new ReaderCallback(shared));
        ComPtr<IMFAttributes> attributes;
        hr = MFCreateAttributes(&attributes, 3);
        if (SUCCEEDED(hr)) hr = attributes->SetUnknown(MF_SOURCE_READER_ASYNC_CALLBACK, callback.Get());
        // Decoding (MJPG) and colour conversion where the device's own pixels need it.
        if (SUCCEEDED(hr)) hr = attributes->SetUINT32(MF_SOURCE_READER_ENABLE_ADVANCED_VIDEO_PROCESSING, TRUE);
        if (SUCCEEDED(hr)) hr = attributes->SetUINT32(MF_LOW_LATENCY, TRUE);
        if (SUCCEEDED(hr)) hr = MFCreateSourceReaderFromMediaSource(source.Get(), attributes.Get(), &reader);
    }
    const auto release = [&] {
        if (reader) {
            {
                const std::lock_guard lock(shared->readerMutex);
                shared->stopping = true; // no new requests from the callback
            }
            // A pending request ends with the flush; wait for it (briefly) before letting go.
            if (SUCCEEDED(reader->Flush(static_cast<DWORD>(MF_SOURCE_READER_ALL_STREAMS))))
                for (int i = 0; i < 20; ++i) {
                    {
                        const std::lock_guard lock(shared->mutex);
                        if (shared->flushed) break;
                    }
                    WaitForSingleObject(shared->wake, 50);
                }
            {
                const std::lock_guard lock(shared->readerMutex);
                shared->reader = nullptr;
            }
            reader.Reset();
        }
        {
            const std::lock_guard lock(shared->mutex);
            shared->sample.Reset();
        }
        source->Shutdown();
        source.Reset();
        activate->ShutdownObject(); // releases the device
    };
    if (FAILED(hr)) {
        release();
        return failed(hr, "Opening the webcam");
    }

    // Its native formats, and the one to capture.
    const auto stream = static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM);
    std::vector<ComPtr<IMFMediaType>> types;
    std::vector<webcam::Format> formats;
    for (DWORD i = 0;; ++i) {
        ComPtr<IMFMediaType> type;
        if (FAILED(reader->GetNativeMediaType(stream, i, &type))) break;
        formats.push_back(formatOf(type.Get()));
        types.push_back(type);
    }
    update(gen, [&](Status& s) { s.formats = formats; });
    const int chosen = webcam::choose(formats, session.format);
    if (chosen < 0) {
        release();
        setStatus(State::Failed, name + " sends no format EZM can show");
        return 10000;
    }
    const auto& native = formats[static_cast<std::size_t>(chosen)];
    hr = reader->SetCurrentMediaType(stream, nullptr, types[static_cast<std::size_t>(chosen)].Get());
    if (SUCCEEDED(hr) && native.pixels == webcam::Pixels::MJPG) {
        // Decoded by Windows into something EZM converts.
        hr = E_FAIL;
        for (const auto& subtype : { MFVideoFormat_YUY2, MFVideoFormat_NV12, MFVideoFormat_RGB32 }) {
            ComPtr<IMFMediaType> output;
            if (SUCCEEDED(MFCreateMediaType(&output)) && SUCCEEDED(output->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video))
                && SUCCEEDED(output->SetGUID(MF_MT_SUBTYPE, subtype))
                && SUCCEEDED(hr = reader->SetCurrentMediaType(stream, nullptr, output.Get())))
                break;
        }
    }
    if (SUCCEEDED(hr)) hr = reader->SetStreamSelection(static_cast<DWORD>(MF_SOURCE_READER_ALL_STREAMS), FALSE);
    if (SUCCEEDED(hr)) hr = reader->SetStreamSelection(stream, TRUE);

    // What arrives: its pixels, size, stride and colours (again whenever the reader says
    // they changed).
    webcam::Planes planes;
    LONG defaultStride = 0;
    const auto readCurrentType = [&] {
        ComPtr<IMFMediaType> current;
        HRESULT result = reader->GetCurrentMediaType(stream, &current);
        if (SUCCEEDED(result)) {
            const auto out = formatOf(current.Get());
            planes.pixels = out.pixels;
            planes.width = out.width;
            planes.height = out.height;
            GUID subtype = GUID_NULL;
            current->GetGUID(MF_MT_SUBTYPE, &subtype);
            UINT32 stride = 0;
            if (SUCCEEDED(current->GetUINT32(MF_MT_DEFAULT_STRIDE, &stride))) defaultStride = static_cast<LONG>(static_cast<INT32>(stride));
            else MFGetStrideForBitmapInfoHeader(subtype.Data1, static_cast<DWORD>(out.width), &defaultStride);
            // Unset: what the camera's size suggests (as Windows assumes); JPEG is full-range BT.601.
            const bool jpeg = native.pixels == webcam::Pixels::MJPG;
            const UINT32 matrix = MFGetAttributeUINT32(current.Get(), MF_MT_YUV_MATRIX, MFVideoTransferMatrix_Unknown);
            planes.matrix = matrix == MFVideoTransferMatrix_BT709   ? webcam::Matrix::BT709
                            : matrix == MFVideoTransferMatrix_BT601 ? webcam::Matrix::BT601
                            : !jpeg && out.height >= 720            ? webcam::Matrix::BT709
                                                                    : webcam::Matrix::BT601;
            const UINT32 range = MFGetAttributeUINT32(current.Get(), MF_MT_VIDEO_NOMINAL_RANGE, MFNominalRange_Unknown);
            planes.fullRange = range == MFNominalRange_0_255 || (range == MFNominalRange_Unknown && jpeg);
            if (planes.pixels == webcam::Pixels::Other || planes.pixels == webcam::Pixels::MJPG || planes.width < 2 || planes.height < 2)
                result = MF_E_INVALIDMEDIATYPE;
        }
        return result;
    };
    if (SUCCEEDED(hr)) hr = readCurrentType();
    if (SUCCEEDED(hr)) {
        const std::lock_guard lock(shared->readerMutex);
        shared->reader = reader.Get();
        hr = reader->ReadSample(stream, 0, nullptr, nullptr, nullptr, nullptr);
    }
    if (FAILED(hr)) {
        release();
        return failed(hr, "Starting the webcam");
    }
    update(gen, [&](Status& s) {
        s.state = State::Running;
        s.message = {};
        s.format = native;
    });

    // Each new sample (the newest) becomes a frame; a device that goes quiet is opened afresh.
    juce::uint32 lastSample = nowMs();
    bool anySample = false;
    int retry = 0;
    for (;;) {
        const HANDLE handles[] = { session.stop, shared->wake };
        if (WaitForMultipleObjects(2, handles, FALSE, 500) == WAIT_OBJECT_0) break;
        ComPtr<IMFSample> sample;
        HRESULT error = S_OK;
        bool typeChanged = false;
        {
            const std::lock_guard lock(shared->mutex);
            sample.Swap(shared->sample);
            error = shared->error;
            std::swap(typeChanged, shared->typeChanged);
        }
        if (FAILED(error)) {
            retry = failed(error, "Capturing");
            break;
        }
        if (typeChanged && FAILED(error = readCurrentType())) {
            retry = failed(error, "Capturing");
            break;
        }
        const auto now = nowMs();
        if (!sample) {
            // (A dark scene may slow a webcam down, but not this far; the first frame may take
            // a few seconds.)
            if (now - lastSample > (anySample ? 5000u : 10000u)) {
                setStatus(State::Failed, name + " sends no frames; EZM tries again");
                retry = 1000;
                break;
            }
            continue;
        }
        lastSample = now;
        anySample = true;

        ComPtr<IMFMediaBuffer> buffer;
        if (FAILED(sample->ConvertToContiguousBuffer(&buffer))) continue;
        // A 2D buffer gives its real pitch (padding, bottom-up); IMF2DBuffer2 also its length.
        ComPtr<IMF2DBuffer> buffer2d;
        ComPtr<IMF2DBuffer2> buffer2d2;
        BYTE* data = nullptr;
        LONG pitch = 0;
        DWORD length = 0; // from data on (0: not known)
        bool locked2d = false;
        BYTE* start = nullptr;
        if (SUCCEEDED(buffer.As(&buffer2d2)) && SUCCEEDED(buffer2d2->Lock2DSize(MF2DBuffer_LockFlags_Read, &data, &pitch, &start, &length))) {
            buffer2d = buffer2d2;
            locked2d = true;
            // The bytes from data on (bottom-up: data is the top row, at the buffer's end).
            if (start == nullptr || data < start) length = 0;
            else if (pitch < 0) length = static_cast<DWORD>(data - start) + static_cast<DWORD>(-pitch);
            else length -= static_cast<DWORD>(data - start);
        } else if (SUCCEEDED(buffer.As(&buffer2d)) && SUCCEEDED(buffer2d->Lock2D(&data, &pitch))) {
            locked2d = true;
        } else {
            DWORD maxLength = 0;
            if (FAILED(buffer->Lock(&data, &maxLength, &length))) continue;
            pitch = defaultStride;
            if (pitch < 0) data += static_cast<std::ptrdiff_t>(-pitch) * (planes.height - 1); // bottom-up: the top row is last
        }
        const auto absPitch = static_cast<std::size_t>(pitch < 0 ? -pitch : pitch);
        const std::size_t needed = absPitch * static_cast<std::size_t>(planes.height)
                                   * (planes.pixels == webcam::Pixels::NV12 ? 3 : 2) / 2;
        if (pitch != 0 && (length == 0 || length >= needed)) {
            planes.plane0 = data;
            planes.pitch0 = pitch;
            if (planes.pixels == webcam::Pixels::NV12) {
                // The UV plane follows the Y plane; some drivers pad the Y plane to a multiple of 16 rows.
                int rows = planes.height;
                const int aligned = (planes.height + 15) & ~15;
                if (aligned != rows && length == absPitch * static_cast<std::size_t>(aligned) * 3 / 2) rows = aligned;
                planes.plane1 = data + static_cast<std::ptrdiff_t>(absPitch) * rows;
                planes.pitch1 = static_cast<std::ptrdiff_t>(absPitch);
            }
            auto frame = session.freeImage();
            bool converted = false;
            {
                const juce::Image::BitmapData out(frame, juce::Image::BitmapData::writeOnly);
                converted = session.converter.convert(planes, static_cast<VirtualCamera::Fit>(fit.load()), mirror.load(), out.getLinePointer(0),
                                              out.lineStride, kFrameWidth, kFrameHeight);
            }
            if (converted) publish(gen, std::move(frame));
        }
        if (locked2d) buffer2d->Unlock2D();
        else buffer->Unlock();
    }
    release();
    return retry;
}

void WebcamCapture::Impl::run(const std::shared_ptr<CaptureSession>& session)
{
    // The previous session first lets go of its device (another device or format of the
    // same one may need it free).
    if (!session->previous.empty()) {
        const auto deadline = nowMs() + 5000;
        for (const auto& old : session->previous) {
            const auto now = nowMs();
            const HANDLE handles[] = { session->stop, old->done };
            if (WaitForMultipleObjects(2, handles, FALSE, now < deadline ? deadline - now : 0) == WAIT_OBJECT_0) break;
        }
        session->previous.clear();
    }
    const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (SUCCEEDED(MFStartup(MF_VERSION, MFSTARTUP_LITE))) {
        for (int delay = 0;;) {
            if (WaitForSingleObject(session->stop, static_cast<DWORD>(delay)) == WAIT_OBJECT_0) break;
            delay = captureOnce(*session);
        }
        MFShutdown();
    } else {
        setStatus(session->generation, State::Failed, "Media Foundation is not available");
    }
    if (SUCCEEDED(com)) CoUninitialize();
    session->pool.clear();
    SetEvent(session->done);
}

std::vector<webcam::Device> WebcamCapture::devices()
{
    // On the caller's thread (a background one without COM of its own, WebcamCapture.h).
    std::vector<webcam::Device> devices;
    const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (SUCCEEDED(MFStartup(MF_VERSION, MFSTARTUP_LITE))) {
        std::vector<ComPtr<IMFActivate>> activates;
        enumerate(devices, activates);
        activates.clear();
        MFShutdown();
    }
    if (SUCCEEDED(com)) CoUninitialize();
    return webcam::usable(devices);
}

namespace {

// The device interface classes cameras are listed under: KSCATEGORY_VIDEO_CAMERA (Windows 10
// on) and KSCATEGORY_VIDEO (older drivers).
constexpr GUID kVideoCamera = { 0xe5323777, 0xf976, 0x4f5b, { 0x9b, 0x55, 0xb9, 0x46, 0x99, 0xc4, 0x6e, 0x44 } };
constexpr GUID kVideo = { 0x6994ad05, 0x93ef, 0x11d0, { 0xa3, 0xcc, 0x00, 0xa0, 0xc9, 0x22, 0x31, 0x96 } };

struct DeviceWatch
{
    std::function<void()> changed;
    HCMNOTIFICATION handles[2] = {};
    ~DeviceWatch()
    {
        // (Waits for a callback under way.)
        for (auto h : handles)
            if (h != nullptr) CM_Unregister_Notification(h);
    }
};

DWORD CALLBACK deviceChanged(HCMNOTIFICATION, PVOID context, CM_NOTIFY_ACTION action, PCM_NOTIFY_EVENT_DATA, DWORD)
{
    if (action == CM_NOTIFY_ACTION_DEVICEINTERFACEARRIVAL || action == CM_NOTIFY_ACTION_DEVICEINTERFACEREMOVAL)
        static_cast<DeviceWatch*>(context)->changed();
    return ERROR_SUCCESS;
}

} // namespace

std::shared_ptr<void> WebcamCapture::watchDevices(std::function<void()> changed)
{
    auto watch = std::make_shared<DeviceWatch>();
    watch->changed = std::move(changed);
    const GUID classes[2] = { kVideoCamera, kVideo };
    bool any = false;
    for (int i = 0; i < 2; ++i) {
        CM_NOTIFY_FILTER filter = {};
        filter.cbSize = sizeof filter;
        filter.FilterType = CM_NOTIFY_FILTER_TYPE_DEVICEINTERFACE;
        filter.u.DeviceInterface.ClassGuid = classes[i];
        any = CM_Register_Notification(&filter, watch.get(), deviceChanged, &watch->handles[i]) == CR_SUCCESS || any;
    }
    return any ? std::static_pointer_cast<void>(watch) : nullptr;
}

#else // not Windows: no webcams

std::vector<webcam::Device> WebcamCapture::devices() { return {}; }

std::shared_ptr<void> WebcamCapture::watchDevices(std::function<void()>) { return nullptr; }

#endif

WebcamCapture::WebcamCapture() : impl_(std::make_shared<Impl>()) {}

WebcamCapture::~WebcamCapture()
{
    stop();
#if JUCE_WINDOWS
    // EZM is closing: give the devices a moment to be released properly.
    const auto deadline = nowMs() + 3000;
    for (const auto& old : retiredSessions()) {
        const auto now = nowMs();
        WaitForSingleObject(old->done, now < deadline ? deadline - now : 0);
    }
#endif
}

void WebcamCapture::start(const webcam::Device& device, const juce::String& format)
{
    stop();
    juce::uint64 generation = 0;
    {
        const std::lock_guard lock(impl_->mutex);
        generation = ++impl_->generation;
        impl_->status = {};
        impl_->status.state = State::Opening;
        impl_->status.name = device.name;
    }
#if JUCE_WINDOWS
    auto session = std::make_shared<CaptureSession>();
    session->generation = generation;
    session->device = device;
    session->format = format;
    for (const auto& old : retiredSessions())
        if (webcam::sameDevice(old->device, device)) session->previous.push_back(old);
    impl_->active = session;
    std::thread([impl = impl_, session] { impl->run(session); }).detach();
#else
    juce::ignoreUnused(format);
    impl_->setStatus(generation, State::Failed, "Webcams need Windows");
#endif
}

void WebcamCapture::stop()
{
#if JUCE_WINDOWS
    // Not waited for: the thread releases the device in its own time (CaptureSession).
    auto& retired = retiredSessions();
    retired.erase(std::remove_if(retired.begin(), retired.end(),
                                 [](const std::shared_ptr<CaptureSession>& old) { return WaitForSingleObject(old->done, 0) == WAIT_OBJECT_0; }),
                  retired.end());
    if (impl_->active) {
        SetEvent(impl_->active->stop);
        retired.push_back(std::move(impl_->active));
        impl_->active.reset();
    }
#endif
    const std::lock_guard lock(impl_->mutex);
    ++impl_->generation; // whatever the stopped session still reports is dropped
    const auto name = impl_->status.name;
    impl_->status = {};
    impl_->status.name = name;
    impl_->latest = {};
    impl_->arrivals.clear();
    impl_->anyFrame = false;
}

bool WebcamCapture::running() const noexcept
{
#if JUCE_WINDOWS
    return impl_->active != nullptr;
#else
    return false;
#endif
}

void WebcamCapture::setRender(VirtualCamera::Fit fit, bool mirror)
{
    impl_->fit = static_cast<int>(fit);
    impl_->mirror = mirror;
}

bool WebcamCapture::takeFrame(juce::Image& frame, juce::uint64& serial) const
{
    const std::lock_guard lock(impl_->mutex);
    if (!impl_->latest.isValid() || impl_->latestSerial == serial) return false;
    frame = impl_->latest;
    serial = impl_->latestSerial;
    return true;
}

juce::uint32 WebcamCapture::msSinceLastFrame() const noexcept
{
    return impl_->anyFrame ? nowMs() - impl_->lastFrameAt.load() : 0xFFFFFFFFu;
}

WebcamCapture::Status WebcamCapture::status() const
{
    const std::lock_guard lock(impl_->mutex);
    auto s = impl_->status;
    const auto now = nowMs();
    int recent = 0;
    for (const auto t : impl_->arrivals)
        if (now - t <= 1000) ++recent;
    s.fps = recent;
    return s;
}

juce::String WebcamCapture::describe() const
{
    const auto s = status();
    switch (s.state) {
    case State::Off: return "off";
    case State::Opening: return "opening...";
    case State::Running: return webcam::describe(s.format) + ", " + juce::String(juce::roundToInt(s.fps)) + " fps";
    case State::Disconnected:
    case State::Busy:
    case State::Blocked:
    case State::Failed: break;
    }
    return s.message;
}
