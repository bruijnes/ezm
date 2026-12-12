// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
//
// ezm-camera-probe: diagnostics for "EZM Camera" (camera/, app/src/VirtualCamera.cpp).
//
//   ezm-camera-probe list                     video capture devices: Media Foundation and DirectShow
//   ezm-camera-probe create [session|system] [user|all] [seconds]
//                                             create (and start) the virtual camera; a session
//                                             camera lives while this process waits
//   ezm-camera-probe remove [user|all]        remove a system camera
//   ezm-camera-probe feed <seconds>           write a test pattern as EZM would (quadrants:
//                                             red, green / blue, yellow) for that long
//   ezm-camera-probe watch <seconds> [x,y ...]
//                                             read the shared memory as the media source does and
//                                             print each new frame: the time since the first one
//                                             and the colour at those points (default: the centre)
//   ezm-camera-probe dump <prefix> [count] [interval-ms]
//                                             save what EZM publishes in the shared memory:
//                                             <prefix>-0.bmp ... (count frames, interval apart)
//   ezm-camera-probe capture <out.bmp> [nv12|rgb32] [frames]
//                                             read frames from "EZM Camera", save the last one,
//                                             print the frame rate and the mean colour of regions
//
// Capture must run in the signed-in user's session: the Frame Server serves cameras to
// apps there, not to services in session 0.

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <dshow.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mfvirtualcamera.h>
#include <sddl.h>
#include <wrl/client.h>

#include <EzmCamera.h>
#include <ezm/CameraFrame.h>

#include <chrono>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#pragma comment(lib, "mfplat.lib")
#pragma comment(lib, "mf.lib")
#pragma comment(lib, "mfreadwrite.lib")
#pragma comment(lib, "mfuuid.lib")
#pragma comment(lib, "mfsensorgroup.lib")
#pragma comment(lib, "strmiids.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "oleaut32.lib")

using Microsoft::WRL::ComPtr;
using namespace ezm::camera;

namespace {

int fail(const char* what, HRESULT hr)
{
    std::printf("%s failed: 0x%08lX\n", what, static_cast<unsigned long>(hr));
    return 1;
}

std::string narrow(const wchar_t* s)
{
    if (s == nullptr) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, s, -1, nullptr, 0, nullptr, nullptr);
    std::string out(n > 0 ? n - 1 : 0, '\0');
    if (n > 1) WideCharToMultiByte(CP_UTF8, 0, s, -1, out.data(), n, nullptr, nullptr);
    return out;
}

HRESULT enumerateCameras(IMFActivate*** devices, UINT32* count)
{
    ComPtr<IMFAttributes> attributes;
    HRESULT hr = MFCreateAttributes(&attributes, 1);
    if (SUCCEEDED(hr)) hr = attributes->SetGUID(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE, MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID);
    if (SUCCEEDED(hr)) hr = MFEnumDeviceSources(attributes.Get(), devices, count);
    return hr;
}

int list()
{
    IMFActivate** devices = nullptr;
    UINT32 count = 0;
    const HRESULT hr = enumerateCameras(&devices, &count);
    if (FAILED(hr)) return fail("MFEnumDeviceSources", hr);
    std::printf("Media Foundation: %u camera(s)\n", count);
    for (UINT32 i = 0; i < count; ++i) {
        wchar_t* name = nullptr;
        wchar_t* link = nullptr;
        UINT32 n = 0;
        devices[i]->GetAllocatedString(MF_DEVSOURCE_ATTRIBUTE_FRIENDLY_NAME, &name, &n);
        devices[i]->GetAllocatedString(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_SYMBOLIC_LINK, &link, &n);
        std::printf("  %s\n    %s\n", narrow(name).c_str(), narrow(link).c_str());
        CoTaskMemFree(name);
        CoTaskMemFree(link);
        devices[i]->Release();
    }
    CoTaskMemFree(devices);

    // What DirectShow apps (OBS's "Video Capture Device", older apps) see.
    ComPtr<ICreateDevEnum> devEnum;
    ComPtr<IEnumMoniker> monikers;
    HRESULT dhr = CoCreateInstance(CLSID_SystemDeviceEnum, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&devEnum));
    if (SUCCEEDED(dhr)) dhr = devEnum->CreateClassEnumerator(CLSID_VideoInputDeviceCategory, &monikers, 0);
    std::printf("DirectShow video input devices (0x%08lX):\n", static_cast<unsigned long>(dhr));
    if (dhr == S_OK) {
        ComPtr<IMoniker> moniker;
        while (monikers->Next(1, &moniker, nullptr) == S_OK) {
            ComPtr<IPropertyBag> bag;
            if (SUCCEEDED(moniker->BindToStorage(nullptr, nullptr, IID_PPV_ARGS(&bag)))) {
                VARIANT v;
                VariantInit(&v);
                if (SUCCEEDED(bag->Read(L"FriendlyName", &v, nullptr))) std::printf("  %s\n", narrow(v.bstrVal).c_str());
                VariantClear(&v);
            }
            moniker.Reset();
        }
    }
    return 0;
}

int create(bool system, bool allUsers, int seconds)
{
    ComPtr<IMFVirtualCamera> camera;
    HRESULT hr = MFCreateVirtualCamera(MFVirtualCameraType_SoftwareCameraSource,
                                       system ? MFVirtualCameraLifetime_System : MFVirtualCameraLifetime_Session,
                                       allUsers ? MFVirtualCameraAccess_AllUsers : MFVirtualCameraAccess_CurrentUser,
                                       EZM_CAMERA_FRIENDLY_NAME, EZM_CAMERA_CLSID_STRING, nullptr, 0, &camera);
    if (FAILED(hr)) return fail("MFCreateVirtualCamera", hr);
    std::printf("created\n");
    const auto t0 = std::chrono::steady_clock::now();
    hr = camera->Start(nullptr);
    if (FAILED(hr)) return fail("IMFVirtualCamera::Start", hr);
    std::printf("started in %.0f ms\n", std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
    std::fflush(stdout);
    if (seconds > 0) Sleep(static_cast<DWORD>(seconds) * 1000);
    if (!system) camera->Remove();
    return 0;
}

int remove(bool allUsers)
{
    ComPtr<IMFVirtualCamera> camera;
    HRESULT hr = MFCreateVirtualCamera(MFVirtualCameraType_SoftwareCameraSource, MFVirtualCameraLifetime_System,
                                       allUsers ? MFVirtualCameraAccess_AllUsers : MFVirtualCameraAccess_CurrentUser,
                                       EZM_CAMERA_FRIENDLY_NAME, EZM_CAMERA_CLSID_STRING, nullptr, 0, &camera);
    if (FAILED(hr)) return fail("MFCreateVirtualCamera", hr);
    hr = camera->Remove();
    if (FAILED(hr)) return fail("IMFVirtualCamera::Remove", hr);
    std::printf("removed\n");
    return 0;
}

void fillPattern(std::vector<std::uint8_t>& f)
{
    static const std::uint8_t kRgb[4][3] = { { 220, 40, 40 }, { 40, 200, 60 }, { 40, 60, 220 }, { 230, 210, 40 } };
    for (std::uint32_t y = 0; y < kHeight; ++y)
        for (std::uint32_t x = 0; x < kWidth; ++x) {
            const int q = (y >= kHeight / 2 ? 2 : 0) + (x >= kWidth / 2 ? 1 : 0);
            std::uint8_t* p = f.data() + std::size_t{ y } * kStride + 4 * x;
            p[0] = kRgb[q][2];
            p[1] = kRgb[q][1];
            p[2] = kRgb[q][0];
            p[3] = 255;
        }
}

std::uint64_t wallClock()
{
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    return (static_cast<std::uint64_t>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
}

int feed(int seconds)
{
    // As EZM does: open the section the media source created; create it only where
    // allowed (elevated). Waits up to 15 s for a camera client to start the source.
    HANDLE section = nullptr;
    for (int attempt = 0; attempt < 60 && section == nullptr; ++attempt) {
        section = OpenFileMappingW(FILE_MAP_READ | FILE_MAP_WRITE, FALSE, kSectionName);
        if (section == nullptr && attempt < 59) Sleep(250);
    }
    if (section == nullptr) {
        PSECURITY_DESCRIPTOR sd = nullptr;
        ConvertStringSecurityDescriptorToSecurityDescriptorW(L"D:P(A;;GA;;;SY)(A;;GA;;;BA)(A;;GA;;;LS)(A;;GRGW;;;IU)",
                                                             SDDL_REVISION_1, &sd, nullptr);
        SECURITY_ATTRIBUTES sa = { sizeof sa, sd, FALSE };
        section = CreateFileMappingW(INVALID_HANDLE_VALUE, &sa, PAGE_READWRITE, 0, static_cast<DWORD>(kSectionBytes), kSectionName);
        const DWORD error = GetLastError();
        LocalFree(sd);
        if (section == nullptr) return fail("CreateFileMapping", HRESULT_FROM_WIN32(error));
        std::printf("section created\n");
    } else {
        std::printf("section opened\n");
    }
    void* view = MapViewOfFile(section, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, kSectionBytes);
    if (view == nullptr) return fail("MapViewOfFile", HRESULT_FROM_WIN32(GetLastError()));
    std::vector<std::uint8_t> frame(kFrameBytes);
    fillPattern(frame);
    FrameWriter writer(view);
    writer.write(frame.data(), kStride, wallClock());
    for (int i = 0; i < seconds; ++i) {
        Sleep(1000);
        writer.heartbeat(wallClock(), GetCurrentProcessId());
    }
    UnmapViewOfFile(view);
    CloseHandle(section);
    return 0;
}

int watch(int seconds, const std::vector<std::pair<int, int>>& points)
{
    // Open (or, elevated, create) the section, so that EZM finds it before any camera app ran.
    HANDLE section = OpenFileMappingW(FILE_MAP_READ, FALSE, kSectionName);
    if (section == nullptr) {
        PSECURITY_DESCRIPTOR sd = nullptr;
        ConvertStringSecurityDescriptorToSecurityDescriptorW(L"D:P(A;;GA;;;SY)(A;;GA;;;BA)(A;;GA;;;LS)(A;;GRGW;;;IU)",
                                                             SDDL_REVISION_1, &sd, nullptr);
        SECURITY_ATTRIBUTES sa = { sizeof sa, sd, FALSE };
        section = CreateFileMappingW(INVALID_HANDLE_VALUE, &sa, PAGE_READWRITE, 0, static_cast<DWORD>(kSectionBytes), kSectionName);
        const DWORD error = GetLastError();
        LocalFree(sd);
        if (section == nullptr) return fail("CreateFileMapping", HRESULT_FROM_WIN32(error));
    }
    const void* view = MapViewOfFile(section, FILE_MAP_READ, 0, 0, kSectionBytes);
    if (view == nullptr) return fail("MapViewOfFile", HRESULT_FROM_WIN32(GetLastError()));
    FrameReader reader;
    const auto start = std::chrono::steady_clock::now();
    auto first = start;
    int frames = 0;
    bool wasLive = false;
    while (std::chrono::steady_clock::now() - start < std::chrono::seconds(seconds)) {
        const auto poll = reader.poll(view, wallClock());
        if (poll.changed && poll.live) {
            const auto now = std::chrono::steady_clock::now();
            if (frames++ == 0) first = now;
            std::printf("%7lld ms", static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(now - first).count()));
            for (const auto& [x, y] : points) {
                const std::uint8_t* p = reader.frame().data() + static_cast<std::size_t>(y) * kStride + 4 * static_cast<std::size_t>(x);
                std::printf("  %02X%02X%02X", p[2], p[1], p[0]);
            }
            std::printf("\n");
        } else if (poll.changed && wasLive) {
            std::printf("not live (EZM gone or no image)\n");
        }
        wasLive = poll.live;
        Sleep(2);
    }
    std::printf("%d frames\n", frames);
    UnmapViewOfFile(view);
    CloseHandle(section);
    return 0;
}

bool saveBmp(const char* path, const std::vector<std::uint8_t>& bgra)
{
    BITMAPFILEHEADER file = {};
    BITMAPINFOHEADER info = {};
    info.biSize = sizeof info;
    info.biWidth = static_cast<LONG>(kWidth);
    info.biHeight = -static_cast<LONG>(kHeight); // top-down
    info.biPlanes = 1;
    info.biBitCount = 32;
    info.biCompression = BI_RGB;
    file.bfType = 0x4D42;
    file.bfOffBits = sizeof file + sizeof info;
    file.bfSize = file.bfOffBits + static_cast<DWORD>(bgra.size());
    FILE* f = nullptr;
    if (fopen_s(&f, path, "wb") != 0 || f == nullptr) return false;
    std::fwrite(&file, sizeof file, 1, f);
    std::fwrite(&info, sizeof info, 1, f);
    std::fwrite(bgra.data(), 1, bgra.size(), f);
    std::fclose(f);
    return true;
}

void printRegion(const char* name, const std::vector<std::uint8_t>& bgra, int x0, int y0, int w, int h)
{
    double sum[3] = {};
    for (int y = y0; y < y0 + h; ++y)
        for (int x = x0; x < x0 + w; ++x) {
            const std::uint8_t* p = bgra.data() + static_cast<std::size_t>(y) * kStride + 4 * x;
            sum[0] += p[2];
            sum[1] += p[1];
            sum[2] += p[0];
        }
    const double n = static_cast<double>(w) * h;
    std::printf("  %-12s R %5.1f  G %5.1f  B %5.1f\n", name, sum[0] / n, sum[1] / n, sum[2] / n);
}

int dump(const std::string& prefix, int count, int intervalMs)
{
    HANDLE section = OpenFileMappingW(FILE_MAP_READ, FALSE, kSectionName);
    if (section == nullptr) return fail("OpenFileMapping (no app or EZM made the section yet?)", HRESULT_FROM_WIN32(GetLastError()));
    const void* view = MapViewOfFile(section, FILE_MAP_READ, 0, 0, kSectionBytes);
    if (view == nullptr) return fail("MapViewOfFile", HRESULT_FROM_WIN32(GetLastError()));
    FrameReader reader;
    int saved = 0;
    const auto start = std::chrono::steady_clock::now();
    for (int i = 0; i < count; ++i) {
        const auto due = start + std::chrono::milliseconds(static_cast<long long>(i) * intervalMs);
        while (std::chrono::steady_clock::now() < due) Sleep(1);
        const auto poll = reader.poll(view, wallClock());
        const std::string path = prefix + "-" + std::to_string(i) + ".bmp";
        const long long ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
        if (!poll.live) {
            std::printf("%7lld ms  not live\n", ms);
            continue;
        }
        if (saveBmp(path.c_str(), reader.frame())) ++saved;
        std::printf("%7lld ms  %s\n", ms, path.c_str());
    }
    std::printf("%d frames saved\n", saved);
    UnmapViewOfFile(view);
    CloseHandle(section);
    return 0;
}

int capture(const char* out, bool rgb32, int frames)
{
    IMFActivate** devices = nullptr;
    UINT32 count = 0;
    HRESULT hr = enumerateCameras(&devices, &count);
    if (FAILED(hr)) return fail("MFEnumDeviceSources", hr);
    ComPtr<IMFActivate> device;
    for (UINT32 i = 0; i < count; ++i) {
        wchar_t* name = nullptr;
        UINT32 n = 0;
        // Windows appends a localised " (Windows Virtual Camera)" to the name.
        if (SUCCEEDED(devices[i]->GetAllocatedString(MF_DEVSOURCE_ATTRIBUTE_FRIENDLY_NAME, &name, &n))
            && std::wcsncmp(name, EZM_CAMERA_FRIENDLY_NAME, std::wcslen(EZM_CAMERA_FRIENDLY_NAME)) == 0)
            device = devices[i];
        CoTaskMemFree(name);
        devices[i]->Release();
    }
    CoTaskMemFree(devices);
    if (!device) {
        std::printf("no camera named EZM Camera\n");
        return 2;
    }
    ComPtr<IMFMediaSource> source;
    hr = device->ActivateObject(IID_PPV_ARGS(&source));
    if (FAILED(hr)) return fail("ActivateObject", hr);
    ComPtr<IMFSourceReader> reader;
    hr = MFCreateSourceReaderFromMediaSource(source.Get(), nullptr, &reader);
    if (FAILED(hr)) return fail("MFCreateSourceReaderFromMediaSource", hr);

    // Pick the camera's own type with the wanted subtype (no converter in between).
    const GUID want = rgb32 ? MFVideoFormat_RGB32 : MFVideoFormat_NV12;
    bool found = false;
    for (DWORD i = 0;; ++i) {
        ComPtr<IMFMediaType> type;
        if (FAILED(reader->GetNativeMediaType(static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM), i, &type))) break;
        GUID subtype = GUID_NULL;
        UINT32 w = 0, h = 0, num = 0, den = 0;
        type->GetGUID(MF_MT_SUBTYPE, &subtype);
        MFGetAttributeSize(type.Get(), MF_MT_FRAME_SIZE, &w, &h);
        MFGetAttributeRatio(type.Get(), MF_MT_FRAME_RATE, &num, &den);
        std::printf("native type %lu: %s %ux%u %u/%u fps\n", i, subtype == MFVideoFormat_NV12 ? "NV12" : subtype == MFVideoFormat_RGB32 ? "RGB32" : "other",
                    w, h, num, den);
        if (subtype == want && !found) {
            hr = reader->SetCurrentMediaType(static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM), nullptr, type.Get());
            if (FAILED(hr)) return fail("SetCurrentMediaType", hr);
            found = true;
        }
    }
    if (!found) {
        std::printf("the camera has no %s type\n", rgb32 ? "RGB32" : "NV12");
        return 3;
    }

    std::vector<std::uint8_t> bgra(kFrameBytes);
    int got = 0;
    LONGLONG firstTime = 0, lastTime = 0;
    const auto t0 = std::chrono::steady_clock::now();
    while (got < frames) {
        DWORD stream = 0, flags = 0;
        LONGLONG time = 0;
        ComPtr<IMFSample> sample;
        hr = reader->ReadSample(static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM), 0, &stream, &flags, &time, &sample);
        if (FAILED(hr)) return fail("ReadSample", hr);
        if ((flags & MF_SOURCE_READERF_ENDOFSTREAM) != 0) break;
        if (!sample) continue;
        if (got == 0) firstTime = time;
        lastTime = time;
        ++got;
        ComPtr<IMFMediaBuffer> buffer;
        hr = sample->ConvertToContiguousBuffer(&buffer);
        if (FAILED(hr)) return fail("ConvertToContiguousBuffer", hr);
        BYTE* data = nullptr;
        DWORD length = 0;
        hr = buffer->Lock(&data, nullptr, &length);
        if (FAILED(hr)) return fail("Lock", hr);
        if (rgb32 && length >= kFrameBytes)
            std::memcpy(bgra.data(), data, kFrameBytes);
        else if (!rgb32 && length >= kWidth * kHeight * 3 / 2)
            nv12ToBgra(data, kWidth, data + std::size_t{ kWidth } * kHeight, kWidth, static_cast<int>(kWidth),
                       static_cast<int>(kHeight), bgra.data(), kStride);
        else
            std::printf("short buffer: %lu bytes\n", length);
        buffer->Unlock();
    }
    const double wall = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    std::printf("%d frames in %.2f s wall (%.1f fps); sample times span %.2f s\n", got, wall, got / wall,
                (lastTime - firstTime) / 1e7);
    if (!saveBmp(out, bgra)) std::printf("cannot write %s\n", out);
    const int w = static_cast<int>(kWidth), h = static_cast<int>(kHeight);
    std::printf("mean colours of the last frame:\n");
    printRegion("top-left", bgra, w / 8, h / 8, w / 4, h / 4);
    printRegion("top-right", bgra, w * 5 / 8, h / 8, w / 4, h / 4);
    printRegion("bottom-left", bgra, w / 8, h * 5 / 8, w / 4, h / 4);
    printRegion("bottom-right", bgra, w * 5 / 8, h * 5 / 8, w / 4, h / 4);
    printRegion("left-edge", bgra, 0, 0, w / 16, h);
    printRegion("right-edge", bgra, w - w / 16, 0, w / 16, h);
    printRegion("centre", bgra, w / 2 - 60, h / 2 - 25, 120, 50);
    source->Shutdown();
    return 0;
}

} // namespace

int main(int argc, char** argv)
{
    if (argc < 2) {
        std::printf("usage: ezm-camera-probe list | create [session|system] [user|all] [seconds] | remove [user|all]\n"
                    "       | feed <seconds> | watch <seconds> [x,y ...] | dump <prefix> [count] [interval-ms]\n"
                    "       | capture <out.bmp> [nv12|rgb32] [frames]\n");
        return 1;
    }
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    MFStartup(MF_VERSION);
    const std::string command = argv[1];
    auto arg = [&](int i, const char* fallback) { return argc > i ? std::string(argv[i]) : std::string(fallback); };
    int result = 1;
    if (command == "list")
        result = list();
    else if (command == "create")
        result = create(arg(2, "session") == "system", arg(3, "user") == "all", std::atoi(arg(4, "0").c_str()));
    else if (command == "remove")
        result = remove(arg(2, "user") == "all");
    else if (command == "feed")
        result = feed(std::atoi(arg(2, "10").c_str()));
    else if (command == "watch") {
        std::vector<std::pair<int, int>> points;
        for (int i = 3; i < argc; ++i) {
            int x = 0, y = 0;
            if (std::sscanf(argv[i], "%d,%d", &x, &y) == 2 && x >= 0 && y >= 0 && x < static_cast<int>(kWidth)
                && y < static_cast<int>(kHeight))
                points.emplace_back(x, y);
        }
        if (points.empty()) points.emplace_back(static_cast<int>(kWidth) / 2, static_cast<int>(kHeight) / 2);
        result = watch(std::atoi(arg(2, "10").c_str()), points);
    } else if (command == "dump")
        result = dump(arg(2, "frame"), std::atoi(arg(3, "1").c_str()), std::atoi(arg(4, "500").c_str()));
    else if (command == "capture")
        result = capture(arg(2, "capture.bmp").c_str(), arg(3, "nv12") == "rgb32", std::atoi(arg(4, "90").c_str()));
    MFShutdown();
    CoUninitialize();
    return result;
}
