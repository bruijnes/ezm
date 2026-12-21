// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#include "VirtualCamera.h"

#include "BrowserVideo.h"
#include "WebcamCapture.h"

#include <EzmCamera.h>
#include <ezm/CameraFrame.h>
#include <ezm/WebSocket.h>

#include <juce_data_structures/juce_data_structures.h>

#include <algorithm>
#include <cstring>
#include <random>

#if JUCE_WINDOWS
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>
#include <sddl.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfvirtualcamera.h>
#include <wincodec.h>
#pragma comment(lib, "mfplat.lib")
#pragma comment(lib, "windowscodecs.lib")
#pragma comment(lib, "advapi32.lib")
#endif

namespace {

constexpr const char* kEnabledKey = "cameraEnabled";
constexpr const char* kPairingCodeKey = "browserVideoCode";
constexpr const char* kBrowserPortKey = "browserVideoPort";
constexpr const char* kShowingKey = "cameraShowing"; // the source showing: 0 primary, 1 secondary
constexpr const char* kWebcamNumbersKey = "cameraWebcamNumbers"; // webcam::Numbers, one key a line
// How long a switch that was given up is told (switchError).
constexpr juce::uint32 kSwitchErrorMs = 15000;
// After Windows told of a camera plugged in or out, the list is asked for again this much
// later too (a camera can take a moment to show in Media Foundation's list).
constexpr juce::uint32 kWebcamRecheckMs = 3000;

juce::String captureKey(const camprofile::SourceSpec& s) { return s.webcam.link + "\n" + s.webcam.name + "\n" + s.webcamFormat; }
// Browser video: after this long without a frame (paused, tab closed) the image shows again.
// A bit over a second: a hidden, muted tab may get its timers only once a second. The
// webcam: the idle frame.
constexpr juce::uint32 kVideoFrameTimeoutMs = 1500;
// After a switch to browser video or a webcam, a first frame that comes this late (the
// fade went to the fallback meanwhile; a webcam can take a second or two to open) still
// fades in.
constexpr juce::uint32 kLateFirstFrameMs = 5000;
// The webcams are listed again (in the background) at most this often (webcam::Listing).
constexpr juce::uint32 kWebcamRelistMs = 2000;

// The away detector's clock.
std::int64_t steadyMs()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

juce::String freshPairingCode()
{
    std::random_device device;
    const auto bits = (static_cast<std::uint64_t>(device()) << 32) ^ device();
    return juce::String(ezm::browservideo::makePairingCode(bits));
}

juce::String describeHelperExitCode(int code)
{
    switch (code) {
    case 0: return {};
    case 2: return "EZMCamera.dll is missing next to EZM.exe.";
    case 3: return "Could not create the folder for the camera in Program Files.";
    case 4: return "Could not copy EZMCamera.dll to Program Files.";
    case 5: return "Could not register the camera (registry).";
    case 6: return "Windows did not start the installer (was the administrator prompt cancelled?).";
    case 7: return "The camera installer did not finish within a minute.";
    default: return "The camera installer failed (code " + juce::String(code) + ").";
    }
}

juce::File localDll()
{
    return juce::File::getSpecialLocation(juce::File::currentExecutableFile).getSiblingFile(juce::String(EZM_CAMERA_DLL_NAME));
}

juce::File installDir()
{
    return juce::File::getSpecialLocation(juce::File::globalApplicationsDirectory).getChildFile(juce::String(EZM_CAMERA_INSTALL_SUBDIR));
}

juce::File oldInstallDir()
{
    return juce::File::getSpecialLocation(juce::File::globalApplicationsDirectory)
        .getChildFile(juce::String(EZM_CAMERA_OLD_INSTALL_SUBDIR));
}

} // namespace

namespace VirtualCamera {

juce::Image renderFrame(const juce::Image& image, Fit fit, int width, int height, bool mirror, bool transparent)
{
    juce::Image frame(juce::Image::ARGB, width, height, true, juce::SoftwareImageType());
    juce::Graphics g(frame);
    if (!transparent) g.fillAll(juce::Colours::black);
    if (!image.isValid()) return frame;

    const auto target = placement(image.getWidth(), image.getHeight(), fit, width, height);
    // Halve a large image first (each step averages 2 x 2 pixels), so that the final
    // resampling never shrinks more than 2:1 and does not alias.
    juce::Image source = image;
    while (source.getWidth() > 2 * target.getWidth() + 2 && source.getHeight() > 2 * target.getHeight() + 2)
        source = source.rescaled(source.getWidth() / 2, source.getHeight() / 2, juce::Graphics::highResamplingQuality);
    g.setImageResamplingQuality(juce::Graphics::highResamplingQuality);
    if (mirror) // flip left-right around the frame's centre
        g.addTransform(juce::AffineTransform::scale(-1.0f, 1.0f).translated(static_cast<float>(width), 0.0f));
    g.drawImage(source, target, juce::RectanglePlacement::stretchToFit);
    return frame;
}

#if JUCE_WINDOWS

namespace {

using CreateVirtualCameraFn = HRESULT(STDAPICALLTYPE*)(MFVirtualCameraType, MFVirtualCameraLifetime, MFVirtualCameraAccess,
                                                      LPCWSTR, LPCWSTR, const GUID*, ULONG, IMFVirtualCamera**);

// Windows 11 only: looked up at run time, so that EZM still starts on Windows 10.
CreateVirtualCameraFn createFunction()
{
    static const auto fn = [] {
        const HMODULE module = LoadLibraryExW(L"mfsensorgroup.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        return module != nullptr ? reinterpret_cast<CreateVirtualCameraFn>(GetProcAddress(module, "MFCreateVirtualCamera"))
                                 : nullptr;
    }();
    return fn;
}

juce::String hresultText(const char* what, HRESULT hr)
{
    return juce::String(what) + " failed (0x" + juce::String::toHexString(static_cast<juce::uint32>(hr)).paddedLeft('0', 8) + ").";
}

// Creates (or opens: the same parameters give the same camera) the user's camera, then
// starts or removes it. Any thread; blocks for a moment.
juce::String withCamera(bool remove)
{
    const auto create = createFunction();
    if (create == nullptr) return "Virtual cameras need Windows 11.";
    const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    juce::String error;
    if (SUCCEEDED(MFStartup(MF_VERSION, MFSTARTUP_LITE))) {
        IMFVirtualCamera* camera = nullptr;
        // System lifetime: the camera stays (also across reboots) until it is removed, so
        // apps keep it selected while EZM is closed. Current user: no admin needed.
        HRESULT hr = create(MFVirtualCameraType_SoftwareCameraSource, MFVirtualCameraLifetime_System,
                            MFVirtualCameraAccess_CurrentUser, EZM_CAMERA_FRIENDLY_NAME, EZM_CAMERA_CLSID_STRING, nullptr, 0,
                            &camera);
        if (FAILED(hr))
            error = hresultText("Creating the camera", hr);
        else {
            hr = remove ? camera->Remove() : camera->Start(nullptr);
            if (FAILED(hr)) error = hresultText(remove ? "Removing the camera" : "Starting the camera", hr);
            camera->Release();
        }
        MFShutdown();
    } else {
        error = "Media Foundation is not available.";
    }
    if (SUCCEEDED(com)) CoUninitialize();
    return error;
}

juce::String registeredDllPath()
{
    const auto key = juce::String("SOFTWARE\\Classes\\CLSID\\") + juce::String(EZM_CAMERA_CLSID_STRING) + "\\InprocServer32";
    wchar_t path[MAX_PATH] = {};
    DWORD size = sizeof path;
    if (RegGetValueW(HKEY_LOCAL_MACHINE, key.toWideCharPointer(), nullptr, RRF_RT_REG_SZ, nullptr, path, &size) != ERROR_SUCCESS)
        return {};
    return juce::String(path);
}

juce::String runElevated(const char* flag)
{
    const auto exe = juce::File::getSpecialLocation(juce::File::currentExecutableFile).getFullPathName();
    const juce::String parameters(flag);
    SHELLEXECUTEINFOW info = {};
    info.cbSize = sizeof info;
    info.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC;
    info.lpVerb = L"runas";
    info.lpFile = exe.toWideCharPointer();
    info.lpParameters = parameters.toWideCharPointer();
    info.nShow = SW_HIDE;
    if (!ShellExecuteExW(&info) || info.hProcess == nullptr) return describeHelperExitCode(6);
    DWORD code = 1;
    if (WaitForSingleObject(info.hProcess, 60'000) != WAIT_OBJECT_0) code = 7;
    else GetExitCodeProcess(info.hProcess, &code);
    CloseHandle(info.hProcess);
    return describeHelperExitCode(static_cast<int>(code));
}

// Images JUCE cannot read (BMP, TIFF, HEIC, WebP with the codecs installed): Windows
// Imaging Component.
juce::Image loadWithWic(const juce::File& file)
{
    IWICImagingFactory* factory = nullptr;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)))) return {};
    juce::Image image;
    IWICBitmapDecoder* decoder = nullptr;
    IWICBitmapFrameDecode* frame = nullptr;
    IWICBitmapSource* converted = nullptr;
    UINT w = 0, h = 0;
    if (SUCCEEDED(factory->CreateDecoderFromFilename(file.getFullPathName().toWideCharPointer(), nullptr, GENERIC_READ,
                                                     WICDecodeMetadataCacheOnDemand, &decoder))
        && SUCCEEDED(decoder->GetFrame(0, &frame))
        && SUCCEEDED(WICConvertBitmapSource(GUID_WICPixelFormat32bppPBGRA, frame, &converted))
        && SUCCEEDED(converted->GetSize(&w, &h)) && w > 0 && h > 0 && w <= 16384 && h <= 16384) {
        juce::Image result(juce::Image::ARGB, static_cast<int>(w), static_cast<int>(h), false, juce::SoftwareImageType());
        {
            // JUCE's ARGB is premultiplied BGRA in memory, as requested from WIC.
            juce::Image::BitmapData data(result, juce::Image::BitmapData::writeOnly);
            if (SUCCEEDED(converted->CopyPixels(nullptr, static_cast<UINT>(data.lineStride),
                                                static_cast<UINT>(data.lineStride) * h, data.getLinePointer(0))))
                image = result;
        }
    }
    if (converted != nullptr) converted->Release();
    if (frame != nullptr) frame->Release();
    if (decoder != nullptr) decoder->Release();
    factory->Release();
    return image;
}

std::uint64_t wallClock()
{
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    return (static_cast<std::uint64_t>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
}

// Deletes now, or at the next reboot when the Frame Server still has it loaded.
void deleteOrSchedule(const juce::File& file)
{
    if (!file.existsAsFile() || file.deleteFile()) return;
    const auto parked = file.getSiblingFile(file.getFileName() + "." + juce::String(juce::Time::currentTimeMillis()) + ".old");
    if (file.moveFileTo(parked))
        MoveFileExW(parked.getFullPathName().toWideCharPointer(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT);
    else
        MoveFileExW(file.getFullPathName().toWideCharPointer(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT);
}

// Removes a folder now when it is empty, else at the next reboot (after the files that
// were scheduled before it: Windows runs those in order).
void removeFolderNowOrAtReboot(const juce::File& dir)
{
    if (!dir.isDirectory() || dir.deleteFile()) return;
    MoveFileExW(dir.getFullPathName().toWideCharPointer(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT);
}

// Versions before the installer: the DLL in %ProgramFiles%\EZM\Camera and the camera's
// settings in HKLM\SOFTWARE\EZM\Camera. Moves the settings to EZM_CAMERA_REGISTRY_KEY and
// removes the old files (a DLL the Frame Server still has loaded at the next reboot),
// %ProgramFiles%\EZM when that is empty, and HKLM\SOFTWARE\EZM. Elevated only.
void cleanOldLocation(juce::StringArray& lines)
{
    HKEY old = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, EZM_CAMERA_OLD_REGISTRY_KEY, 0, KEY_READ, &old) == ERROR_SUCCESS) {
        HKEY moved = nullptr;
        DWORD disposition = 0;
        bool copied = false;
        if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, EZM_CAMERA_REGISTRY_KEY, 0, nullptr, 0, KEY_ALL_ACCESS, nullptr, &moved,
                            &disposition)
            == ERROR_SUCCESS) {
            // Only into a new key: settings made at the new place are newer and stay.
            copied = disposition == REG_OPENED_EXISTING_KEY || RegCopyTreeW(old, nullptr, moved) == ERROR_SUCCESS;
            RegCloseKey(moved);
        }
        RegCloseKey(old);
        if (copied) { // removed only once its values are safe
            RegDeleteTreeW(HKEY_LOCAL_MACHINE, EZM_CAMERA_OLD_REGISTRY_KEY);
            lines.add("Moved HKLM\\SOFTWARE\\EZM\\Camera to HKLM\\SOFTWARE\\Deep Media\\EZM\\Camera");
        } else {
            lines.add("Could not move HKLM\\SOFTWARE\\EZM\\Camera: kept");
        }
    }
    // HKLM\SOFTWARE\EZM only held the camera's key: remove it when nothing else is in it.
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, EZM_CAMERA_OLD_REGISTRY_PARENT, 0, KEY_READ, &old) == ERROR_SUCCESS) {
        DWORD subkeys = 0, values = 0;
        const bool empty = RegQueryInfoKeyW(old, nullptr, nullptr, nullptr, &subkeys, nullptr, nullptr, &values, nullptr,
                                            nullptr, nullptr, nullptr)
                               == ERROR_SUCCESS
                           && subkeys == 0 && values == 0;
        RegCloseKey(old);
        if (empty && RegDeleteKeyW(HKEY_LOCAL_MACHINE, EZM_CAMERA_OLD_REGISTRY_PARENT) == ERROR_SUCCESS)
            lines.add("Removed HKLM\\SOFTWARE\\EZM");
        else if (!empty)
            lines.add("Kept HKLM\\SOFTWARE\\EZM: it holds more than the camera's settings");
    }

    const auto dir = oldInstallDir();
    if (dir.isDirectory()) {
        for (const auto& f : dir.findChildFiles(juce::File::findFiles, false, "*")) deleteOrSchedule(f);
        removeFolderNowOrAtReboot(dir);
        const auto parent = dir.getParentDirectory(); // %ProgramFiles%\EZM: removed only when nothing else is in it
        const int others = parent.getNumberOfChildFiles(juce::File::findFilesAndDirectories) - (dir.exists() ? 1 : 0);
        if (others == 0) removeFolderNowOrAtReboot(parent);
        lines.add(dir.exists() ? "Old camera folder " + dir.getFullPathName() + " is in use: removed at the next restart"
                               : "Removed the old camera folder " + dir.getFullPathName());
    }
}

} // namespace

Installation installation()
{
    if (createFunction() == nullptr) return Installation::Unsupported;
    const juce::String path = registeredDllPath();
    if (path.isEmpty() || !juce::File::isAbsolutePath(path) || !juce::File(path).existsAsFile()) return Installation::NotInstalled;
    const auto local = localDll();
    if (local.existsAsFile() && !local.hasIdenticalContentTo(juce::File(path))) return Installation::Outdated;
    return Installation::Installed;
}

int runRegisterHelper(bool install)
{
    const auto dir = installDir();
    const auto dll = dir.getChildFile(juce::String(EZM_CAMERA_DLL_NAME));
    const auto clsidKey = juce::String("SOFTWARE\\Classes\\CLSID\\") + juce::String(EZM_CAMERA_CLSID_STRING);
    // Copies parked by an earlier update, released by now (or after the reboot).
    for (const auto& old : dir.findChildFiles(juce::File::findFiles, false, "*.old")) old.deleteFile();

    juce::StringArray ignored; // the old location's lines (the installer prints its own)

    if (!install) {
        cleanOldLocation(ignored);
        // The camera of the account this runs as (the uninstaller's: normally the person's;
        // EZM's own menu removes it before elevating). Harmless when there is none.
        if (registeredDllPath().isNotEmpty()) withCamera(true);
        RegDeleteTreeW(HKEY_LOCAL_MACHINE, clsidKey.toWideCharPointer());
        RegDeleteTreeW(HKEY_LOCAL_MACHINE, EZM_CAMERA_REGISTRY_KEY);
        deleteOrSchedule(dll);
        // Only when empty: with the installer's default folder, Camera's parents are EZM's install folder.
        dir.deleteFile();
        dir.getParentDirectory().deleteFile();
        dir.getParentDirectory().getParentDirectory().deleteFile();
        return 0;
    }

    const auto source = localDll();
    if (!source.existsAsFile()) return 2;
    if (!dir.createDirectory()) return 3;
    if (!dll.existsAsFile() || !dll.hasIdenticalContentTo(source)) {
        // A loaded DLL cannot be overwritten, but it can be renamed: park it, copy the new one.
        if (!source.copyFileTo(dll)) {
            deleteOrSchedule(dll);
            if (!source.copyFileTo(dll)) return 4;
        }
    }

    HKEY key = nullptr;
    const auto name = juce::String(EZM_CAMERA_FRIENDLY_NAME);
    const auto path = dll.getFullPathName();
    bool ok = RegCreateKeyExW(HKEY_LOCAL_MACHINE, clsidKey.toWideCharPointer(), 0, nullptr, 0, KEY_WRITE, nullptr, &key, nullptr)
              == ERROR_SUCCESS;
    if (ok) {
        RegSetValueExW(key, nullptr, 0, REG_SZ, reinterpret_cast<const BYTE*>(name.toWideCharPointer()),
                       static_cast<DWORD>((name.length() + 1) * sizeof(wchar_t)));
        RegCloseKey(key);
    }
    ok = ok
         && RegCreateKeyExW(HKEY_LOCAL_MACHINE, (clsidKey + "\\InprocServer32").toWideCharPointer(), 0, nullptr, 0, KEY_WRITE,
                            nullptr, &key, nullptr)
                == ERROR_SUCCESS;
    if (ok) {
        static const wchar_t kBoth[] = L"Both";
        ok = RegSetValueExW(key, nullptr, 0, REG_SZ, reinterpret_cast<const BYTE*>(path.toWideCharPointer()),
                            static_cast<DWORD>((path.length() + 1) * sizeof(wchar_t)))
                 == ERROR_SUCCESS
             && RegSetValueExW(key, L"ThreadingModel", 0, REG_SZ, reinterpret_cast<const BYTE*>(kBoth), sizeof kBoth) == ERROR_SUCCESS;
        RegCloseKey(key);
    }
    if (!ok) return 5;
    cleanOldLocation(ignored); // registered here now: the old location can go
    return 0;
}

juce::StringArray removeOldInstallation()
{
    juce::StringArray lines;
    const auto registered = registeredDllPath();
    const auto old = oldInstallDir().getFullPathName() + "\\";
    if (registered.startsWithIgnoreCase(old)) {
        // Registered from the old folder: register from the new one first; the old one goes
        // only when that worked (runRegisterHelper cleans up then).
        const int code = runRegisterHelper(true);
        lines.add(code == 0 ? "EZM Camera now registered from " + installDir().getFullPathName()
                            : "Could not register EZM Camera from its new folder (old one kept): "
                                  + describeHelperExitCode(code));
        if (code != 0) return lines;
    }
    cleanOldLocation(lines);
    return lines;
}

#else // not Windows: no camera

namespace {
juce::String withCamera(bool) { return "Virtual cameras need Windows 11."; }
juce::String runElevated(const char*) { return describeHelperExitCode(6); }
juce::Image loadWithWic(const juce::File&) { return {}; }
std::uint64_t wallClock() { return static_cast<std::uint64_t>(juce::Time::currentTimeMillis()) * 10'000u; }
} // namespace

Installation installation() { return Installation::Unsupported; }
int runRegisterHelper(bool) { return 2; }
juce::StringArray removeOldInstallation() { return {}; }

#endif

} // namespace VirtualCamera

// The shared memory (ezm/CameraFrame.h), mapped read-write.
struct CameraOutput::Section
{
#if JUCE_WINDOWS
    HANDLE handle = nullptr;
    void* view = nullptr;
    ~Section()
    {
        if (view != nullptr) UnmapViewOfFile(view);
        if (handle != nullptr) CloseHandle(handle);
    }
#endif
    std::unique_ptr<ezm::camera::FrameWriter> writer;
};

CameraOutput::CameraOutput(juce::PropertiesFile& settings)
    : settings_(settings), browser_(std::make_unique<BrowserVideoServer>()), webcam_(std::make_unique<WebcamCapture>()),
      webcamNext_(std::make_unique<WebcamCapture>())
{
    shownSlot_ = settings_.getIntValue(kShowingKey, 0) == 1 ? 1 : 0; // (applyProfile keeps it at start-up)
    webcamNumbers_ = webcam::Numbers(juce::StringArray::fromLines(settings_.getValue(kWebcamNumbersKey)));
    pairingCode_ = settings_.getValue(kPairingCodeKey);
    if (ezm::browservideo::normalizeCode(pairingCode_.toStdString()).size() != ezm::browservideo::kCodeLength) {
        pairingCode_ = freshPairingCode();
        settings_.setValue(kPairingCodeKey, pairingCode_);
        settings_.saveIfNeeded();
    }
    browser_->setPairingCode(pairingCode_);
    // Settings file only (no menu): another port when 47851 is taken on this computer;
    // the extension's popup has the same setting.
    browserPort_ = settings_.getIntValue(kBrowserPortKey, ezm::browservideo::kDefaultPort);
    if (browserPort_ < 1024 || browserPort_ > 65535) browserPort_ = ezm::browservideo::kDefaultPort;
    enabled_ = settings_.getBoolValue(kEnabledKey, false);
    // The rest is the active profile's (applyProfile, right after).
    overlayKeyer_ = std::make_shared<const overlay::Keyer>(overlayKey_);
    configureTicker();
    image_.start = away_.start = overlay_.start = std::chrono::steady_clock::now();
    rebuildFrame();
    updateBrowserServer();
    // So that the Camera menu has the webcams when it is first opened (with the camera off,
    // the camera stack is left alone: the menu lists them when it is opened).
    if (enabled_) listWebcamsInBackground();
    // The camera normally exists already (system lifetime); starting it again is harmless
    // and brings it back if it was removed elsewhere (Settings > Cameras).
    if (enabled_ && VirtualCamera::installation() != VirtualCamera::Installation::NotInstalled)
        runInBackground([] { return VirtualCamera::withCamera(false); }, nullptr);
}

CameraOutput::~CameraOutput()
{
    stopTimer();
    stopAnimation(image_);
    stopAnimation(away_);
    stopAnimation(overlay_);
    animLoader_.removeAllJobs(true, 5000);
    overlayKeying_.removeAllJobs(true, 5000);
    deviceWatch_.reset();
    browser_->stop();
    webcamNext_->stop();
    webcam_->stop();
    // EZM is going: show the idle frame now rather than after the heartbeat times out.
    if (section_ && section_->writer) section_->writer->clear(VirtualCamera::wallClock());
    closeSection();
}

void CameraOutput::runInBackground(std::function<juce::String()> work, std::function<void(const juce::String&)> done)
{
    busy_ = true;
    juce::Thread::launch([weak = juce::WeakReference<CameraOutput>(this), work = std::move(work), done = std::move(done)] {
        const auto error = work();
        juce::MessageManager::callAsync([weak, error, done] {
            if (auto* self = weak.get()) {
                self->busy_ = false;
                self->lastError_ = error;
            }
            if (done) done(error);
        });
    });
}

void CameraOutput::setEnabled(bool enabled, std::function<void(const juce::String&)> done)
{
    if (busy_) {
        if (done) done("EZM Camera is still being set up; try again in a moment.");
        return;
    }
    const auto state = VirtualCamera::installation();
    if (enabled && state == VirtualCamera::Installation::Unsupported) {
        if (done) done("Virtual cameras need Windows 11.");
        return;
    }
    enabled_ = enabled;
    settings_.setValue(kEnabledKey, enabled);
    settings_.saveIfNeeded();
    configureTicker();
    if (enabled) listWebcamsInBackground(); // (for the buttons)
    const bool install = enabled && state != VirtualCamera::Installation::Installed;
    runInBackground(
        [enabled, install] {
            if (install)
                if (auto error = VirtualCamera::runElevated(VirtualCamera::kRegisterFlag); error.isNotEmpty()) return error;
            return VirtualCamera::withCamera(!enabled);
        },
        [weak = juce::WeakReference<CameraOutput>(this), enabled, done](const juce::String& error) {
            // Not installed after all (prompt cancelled): back to off.
            if (auto* self = weak.get(); self != nullptr && enabled && error.isNotEmpty()
                                         && VirtualCamera::installation() == VirtualCamera::Installation::NotInstalled) {
                self->enabled_ = false;
                self->settings_.setValue(kEnabledKey, false);
                self->configureTicker();
            }
            if (done) done(error);
        });
}

void CameraOutput::reinstall(std::function<void(const juce::String&)> done)
{
    if (busy_) {
        if (done) done("EZM Camera is still being set up; try again in a moment.");
        return;
    }
    runInBackground(
        [] {
            if (auto error = VirtualCamera::runElevated(VirtualCamera::kRegisterFlag); error.isNotEmpty()) return error;
            return juce::String();
        },
        std::move(done));
}

void CameraOutput::uninstall(std::function<void(const juce::String&)> done)
{
    if (busy_) {
        if (done) done("EZM Camera is still being set up; try again in a moment.");
        return;
    }
    enabled_ = false;
    settings_.setValue(kEnabledKey, false);
    settings_.saveIfNeeded();
    configureTicker();
    runInBackground(
        [] {
            // The camera belongs to this user: remove it here, not in the elevated helper
            // (which may run as another account).
            VirtualCamera::withCamera(true);
            return VirtualCamera::runElevated(VirtualCamera::kUnregisterFlag);
        },
        std::move(done));
}

juce::Image CameraOutput::loadImage(const juce::File& file)
{
    auto image = juce::ImageFileFormat::loadFrom(file);
    if (!image.isValid()) image = VirtualCamera::loadWithWic(file);
    return image;
}

juce::Image CameraOutput::sourceImage(const juce::File& file)
{
    if (file == juce::File()) return {};
    // The last few read, so that switching between two images (or back) reads no file.
    const auto modified = file.getLastModificationTime();
    for (const auto& entry : imageCache_)
        if (entry.file == file && entry.modified == modified) return entry.image;
    auto image = loadImage(file);
    if (image.isValid()) {
        imageCache_.insert(imageCache_.begin(), { file, modified, image });
        if (imageCache_.size() > kImageCacheSize) imageCache_.pop_back();
    }
    return image;
}

void CameraOutput::setPictureFile(Picture& picture, const juce::File& file)
{
    picture.file = file;
    picture.source = sourceImage(file); // (null when it cannot be read: nothing shows, the file is kept)
    picture.start = std::chrono::steady_clock::now(); // a new image plays from its start
}

void CameraOutput::profileChanged()
{
    if (!applying_ && onProfileChanged) onProfileChanged();
}

camprofile::Profile CameraOutput::profile() const
{
    camprofile::Profile p;
    p.primary = slots_[0];
    p.hasSecondary = hasSecondary_;
    p.secondary = slots_[1];
    p.fit = fit_;
    p.mirror = mirror_;
    p.transitionMs = transitionMs_;
    p.awayOn = awayDetector_.enabled();
    p.awayImage = away_.file;
    p.awayMinutes = awayDetector_.timeoutMinutes();
    p.overlayOn = overlayOn_;
    p.overlayWebcamOnly = overlayWebcamOnly_;
    p.overlayImage = overlay_.file;
    p.overlayFit = overlayFit_;
    p.overlayKey = overlayKey_;
    p.tickerOn = tickerOn_;
    p.tickerPortal = tickerPortal_;
    p.tickerToken = tickerToken_;
    p.tickerStandard = tickerStandard_;
    p.tickerSpeed = tickerSpeed_;
    p.tickerHours = tickerHours_;
    return p;
}

void CameraOutput::applyProfile(const camprofile::Profile& p, bool fade)
{
    const juce::ScopedValueSetter<bool> applying(applying_, true);
    cancelOpening();
    // The fade first, from the picture as it is, by the new profile's time.
    transitionMs_ = transition::sanitize(p.transitionMs);
    if (fade) beginFade();
    else endFade();
    const auto now = steadyMs();
    const auto before = spec();

    const bool rerender = p.fit != fit_ || p.mirror != mirror_;
    fit_ = p.fit;
    mirror_ = p.mirror;
    if (rerender) {
        browser_->setRender(fit_, mirror_); // from the next browser or webcam frame on
        webcam_->setRender(fit_, mirror_);
        webcamNext_->setRender(fit_, mirror_);
    }

    // Away (one by hand ends: the new profile's primary goes on air).
    const bool awayWas = awayWanted();
    awayDetector_.setEnabled(p.awayOn, now);
    awayDetector_.setTimeoutMinutes(p.awayMinutes, now);
    awayDetector_.setManual(false, now);
    const bool awayFile = p.awayImage != away_.file;
    if (awayFile) setPictureFile(away_, p.awayImage);
    if (awayFile || rerender || awayWas != awayWanted()) renderPicture(away_);

    // Overlay: switches at once (it is drawn over the fade).
    const bool overlayWas = overlayOn_, webcamOnlyWas = overlayWebcamOnly_;
    const auto overlayFitWas = overlayFit_;
    overlayOn_ = p.overlayOn;
    overlayWebcamOnly_ = p.overlayWebcamOnly;
    overlayFit_ = p.overlayFit;
    const bool keyChanged = !camprofile::sameKey(p.overlayKey, overlayKey_);
    if (keyChanged) {
        overlayKey_ = p.overlayKey;
        overlayKeyer_ = std::make_shared<const overlay::Keyer>(overlayKey_);
    }
    const bool overlayFile = p.overlayImage != overlay_.file;
    if (overlayFile) setPictureFile(overlay_, p.overlayImage);
    if (overlayFile || rerender || overlayWas != overlayOn_ || overlayFitWas != overlayFit_) renderPicture(overlay_); // (keys it)
    else if (keyChanged) rekeyOverlay();
    if (overlayWas != overlayOn_ || webcamOnlyWas != overlayWebcamOnly_) shownChanged();

    // Ticker: the feed asks the new portal (in the background) when it or the token changed.
    tickerOn_ = p.tickerOn;
    tickerPortal_ = p.tickerPortal.trim().isEmpty() ? juce::String(ticker::kDefaultPortal) : p.tickerPortal.trim();
    tickerToken_ = p.tickerToken;
    tickerStandard_ = p.tickerStandard.trim();
    tickerSpeed_ = p.tickerSpeed;
    tickerHours_ = juce::jmax(0, p.tickerHours);
    configureTicker();
    if (!tickerOn_) hideTicker();

    // The sources: the new profile's primary shows (at start-up: the one that showed).
    slots_[0] = p.primary;
    slots_[1] = p.secondary;
    hasSecondary_ = p.hasSecondary;
    if (fade || !hasSecondary_ || shownSlot_ < 0) shownSlot_ = 0;
    live_ = slots_[shownSlot_];
    settings_.setValue(kShowingKey, shownSlot_);
    if (rerender && spec().image == image_.file) renderPicture(image_); // (else useSpec renders the new one)
    if (useSpec(before, false)) return; // (it showed the new source)
    updateAway(false, fade);
    shownChanged();
    timerCallback();
}

bool CameraOutput::useSpec(const camprofile::SourceSpec& before, bool fade, bool tick)
{
    // What the source shown now needs, after a switch to it (or a change of it): its image
    // (the browser's fallback too), and its video. Fades when the picture changes.
    using VirtualCamera::Source;
    const auto& s = spec();
    const bool imageChanged = s.image != image_.file || (s.image != juce::File() && !image_.source.isValid());
    const bool sameVideo = s.kind == before.kind
                           && (s.kind == Source::Browser
                               || (s.kind == Source::Webcam && s.webcam.link == before.webcam.link && s.webcam.name == before.webcam.name));
    if (s.kind == sourceKind_ && !imageChanged && (sameVideo || s.kind == Source::Image)) {
        updateWebcam(); // (only its format changed, if anything)
        return false;
    }
    if (fade) beginFade(); // from the picture as it is, before anything changes
    fadeLateUntil_ = 0;
    if (fade_.active() && s.kind != Source::Image && !(sameVideo && showingVideo_))
        fadeLateUntil_ = juce::jmax(1u, juce::Time::getMillisecondCounter() + kLateFirstFrameMs);
    sourceKind_ = s.kind;
    if (imageChanged) {
        setPictureFile(image_, s.image);
        renderPicture(image_);
    }
    awayDetector_.setImageSource(s.kind == Source::Image, steadyMs()); // never by itself over video
    updateAway(false, fade);
    if (showingVideo_ && !sameVideo) { // the other source's frame goes now
        showingVideo_ = false;
        videoFrame_ = {};
    }
    if (s.kind == Source::Webcam) listWebcamsInBackground(); // (for the menu)
    shownChanged(); // (the image, or the idle frame for the webcam)
    if (tick) timerCallback(); // switch to the new source's frames now (and start or release the webcam)
    return true;
}

int CameraOutput::slotOf(const camprofile::SourceSpec& source) const noexcept
{
    for (int i = 0; i < (hasSecondary_ ? 2 : 1); ++i)
        if (camprofile::sameSource(slots_[i], source)) return i;
    return -1;
}

void CameraOutput::showSlot(int slot)
{
    if (slot != 0 && slot != 1) return;
    if (slot == 1 && !hasSecondary_) return;
    showSource(slots_[slot]);
}

void CameraOutput::showSource(const camprofile::SourceSpec& source)
{
    using VirtualCamera::Source;
    if (opening_.active()) {
        if (source.kind == Source::Webcam && webcam::sameDevice(source.webcam, openingSpec_.webcam)) return; // (being opened)
        cancelOpening();
    }
    if (camprofile::sameSource(source, live_)) return;
    const int slot = slotOf(source);
    // A webcam while the camera is on: opened first, the old picture stays on air meanwhile.
    if (source.kind == Source::Webcam && enabled_ && (source.webcam.link.isNotEmpty() || source.webcam.name.isNotEmpty())) {
        openingSpec_ = source;
        openingSlot_ = slot;
        openingSerial_ = 0;
        switchError_.clear();
        switchErrorAt_ = 0;
        webcamNext_->setRender(fit_, mirror_);
        webcamNext_->start(source.webcam, source.webcamFormat);
        opening_.start(steadyMs());
        updateBrowserServer(); // (the faster timer)
        return;
    }
    const auto before = spec();
    live_ = source;
    shownSlot_ = slot;
    if (slot >= 0) {
        settings_.setValue(kShowingKey, slot);
        settings_.saveIfNeeded();
    }
    useSpec(before, true);
}

void CameraOutput::cancelOpening()
{
    if (!opening_.active()) return;
    opening_.stop();
    webcamNext_->stop();
}

juce::String CameraOutput::openingStatus() const { return opening_.active() ? webcamNext_->describe() : juce::String(); }

void CameraOutput::pollOpening()
{
    if (!opening_.active()) return;
    using State = WebcamCapture::State;
    using Capture = webcam::Opening::Capture;
    juce::Image frame;
    const bool came = webcamNext_->takeFrame(frame, openingSerial_) && frame.isValid();
    const auto status = webcamNext_->status();
    const auto capture = status.state == State::Disconnected || status.state == State::Busy || status.state == State::Blocked
                                 || status.state == State::Failed
                             ? Capture::Problem
                         : status.state == State::Running ? Capture::Running
                                                          : Capture::Opening;
    const auto verdict = opening_.update(steadyMs(), came, capture);
    if (verdict == webcam::Opening::Verdict::Wait) return;
    if (verdict == webcam::Opening::Verdict::Failed) {
        // The old picture stays on air; the button and the preview say why.
        const auto name = openingSpec_.webcam.name.isNotEmpty() ? openingSpec_.webcam.name : juce::String("The webcam");
        const juce::String why = status.state == State::Disconnected ? juce::String("not connected")
                                 : capture == Capture::Problem       ? (status.message.isNotEmpty() ? status.message : webcamNext_->describe())
                                                                     : "no picture within " + juce::String(webcam::Opening::kTimeoutMs / 1000) + " s";
        switchError_ = name + ": " + why;
        switchErrorDevice_ = openingSpec_.webcam;
        switchErrorAt_ = juce::jmax(1u, juce::Time::getMillisecondCounter());
        webcamNext_->stop();
        return;
    }
    // Its first frame: the switch fades from the picture on air (the old source, live until
    // now) to it. The old capture is released (its last picture is the fade's).
    const auto before = spec();
    beginFade();
    std::swap(webcam_, webcamNext_);
    webcamNext_->stop();
    webcamStarted_ = captureKey(openingSpec_);
    webcamSerial_ = openingSerial_;
    live_ = openingSpec_;
    shownSlot_ = openingSlot_;
    if (shownSlot_ >= 0) settings_.setValue(kShowingKey, shownSlot_);
    showingVideo_ = false;
    videoFrame_ = {};
    useSpec(before, false, false);
    fadeLateUntil_ = 0;
    videoFrame_ = frame;
    showingVideo_ = true;
    shownChanged();
}

void CameraOutput::putOnAir(const camprofile::SourceSpec& source)
{
    // Off the away image first: the switch then fades on from it (the fade has not begun to
    // mix, so the away picture stays the old one).
    takeOffAway();
    showSource(source);
}

void CameraOutput::takeOffAway()
{
    setManualAway(false);
    if (awayDetector_.away()) noteActivity();
}

juce::String CameraOutput::setSlot(int slot, const camprofile::SourceSpec& newSpec)
{
    if (slot != 0 && slot != 1) return {};
    if (newSpec.image != juce::File() && newSpec.image != slots_[slot].image && !sourceImage(newSpec.image).isValid())
        return "Could not read " + newSpec.image.getFileName() + " as an image.";
    const auto before = spec();
    slots_[slot] = newSpec;
    if (slot == 1) hasSecondary_ = true;
    profileChanged();
    if (slot == shownSlot_) {
        cancelOpening();
        live_ = newSpec;
        useSpec(before, true);
    }
    return {};
}

void CameraOutput::clearSecondary()
{
    if (!hasSecondary_) return;
    if (shownSlot_ == 1) showSlot(0);
    hasSecondary_ = false;
    if (shownSlot_ == 1) shownSlot_ = -1; // (the primary still opening: it says when it is on air)
    if (openingSlot_ == 1) openingSlot_ = -1;
    profileChanged();
}

juce::String CameraOutput::setAwayImage(const juce::File& file)
{
    if (file != juce::File() && !sourceImage(file).isValid()) return "Could not read " + file.getFileName() + " as an image.";
    setPictureFile(away_, file);
    profileChanged();
    if (file == juce::File()) awayDetector_.setManual(false, steadyMs()); // (nothing to keep on air)
    renderPicture(away_);
    updateAway(false); // none any more: the image again (or now one to show)
    return {};
}

void CameraOutput::setAwayOn(bool on)
{
    if (on == awayDetector_.enabled()) return;
    const bool wanted = awayWanted();
    awayDetector_.setEnabled(on, steadyMs());
    profileChanged();
    if (wanted != awayWanted()) renderPicture(away_); // a GIF's frames are kept only while they can show
    updateAway(true);
}

void CameraOutput::setAwayMinutes(int minutes)
{
    awayDetector_.setTimeoutMinutes(minutes, steadyMs());
    profileChanged();
    updateAway(true);
}

void CameraOutput::setAwayTest(bool on)
{
    if (on == awayDetector_.test()) return;
    const bool wanted = awayWanted();
    awayDetector_.setTest(on, steadyMs());
    if (wanted != awayWanted()) renderPicture(away_);
    updateAway(true);
}

void CameraOutput::setManualAway(bool on)
{
    if (on == awayDetector_.manual() || (on && !awayAvailable())) return;
    const bool wanted = awayWanted();
    awayDetector_.setManual(on, steadyMs());
    if (wanted != awayWanted()) renderPicture(away_);
    updateAway(false);
}

void CameraOutput::setOverlayOn(bool on)
{
    if (on == overlayOn_) return;
    overlayOn_ = on;
    profileChanged();
    renderPicture(overlay_); // a GIF's frames are kept only while it shows
    shownChanged();
    updateBrowserServer(); // the timer's rate
}

void CameraOutput::setOverlayWebcamOnly(bool only)
{
    if (only == overlayWebcamOnly_) return;
    overlayWebcamOnly_ = only;
    profileChanged();
    if (overlayOn_) shownChanged();
}

juce::String CameraOutput::setOverlayImage(const juce::File& file)
{
    if (file != juce::File() && !sourceImage(file).isValid()) return "Could not read " + file.getFileName() + " as an image.";
    setPictureFile(overlay_, file);
    profileChanged();
    renderPicture(overlay_);
    return {};
}

void CameraOutput::setOverlayKey(const overlay::KeySettings& key, bool save)
{
    juce::ignoreUnused(save); // (the profile is written a second after the last change anyway)
    overlayKey_ = key;
    overlayKeyer_ = std::make_shared<const overlay::Keyer>(overlayKey_);
    rekeyOverlay();
    profileChanged();
}

void CameraOutput::setOverlayFit(VirtualCamera::Fit fit)
{
    if (fit == overlayFit_) return;
    overlayFit_ = fit;
    profileChanged();
    renderPicture(overlay_);
}

void CameraOutput::rekeyOverlay(bool inBackground)
{
    // Once per overlay frame or key change; the camera's frames then only blend it (compose).
    // A playing GIF's next frame is keyed on a thread of its own (a photographic one takes
    // 10-20 ms) and shows when that is done; only the newest frame asked for is keyed.
    const auto generation = ++overlayGeneration_;
    overlayLatest_->store(generation);
    if (inBackground && overlay_.frame.isValid()) {
        overlayKeying_.addJob([weak = juce::WeakReference<CameraOutput>(this), frame = overlay_.frame, keyer = overlayKeyer_,
                               latest = overlayLatest_, generation] {
            if (latest->load() != generation) return; // a newer frame (or key) came meanwhile
            auto keyed = std::make_shared<overlay::Keyed>(overlay::key(frame, *keyer));
            juce::MessageManager::callAsync([weak, keyed, latest, generation] {
                auto* self = weak.get();
                if (self == nullptr || latest->load() != generation) return;
                self->setOverlayKeyed(std::move(*keyed));
            });
        });
        return;
    }
    setOverlayKeyed(overlay_.frame.isValid() ? overlay::key(overlay_.frame, *overlayKeyer_) : overlay::Keyed());
}

void CameraOutput::setOverlayKeyed(overlay::Keyed keyed)
{
    overlayKeyed_ = std::move(keyed);
    ++overlaySerial_;
    if (overlayOn_ && overlayLevel() > 0) shownChanged();
}

void CameraOutput::noteActivity()
{
    if (awayDetector_.noteActivity(steadyMs())) updateAway(false);
}

juce::Time CameraOutput::awaySince() const
{
    const auto last = awayDetector_.lastInputMs();
    if (last == away::Detector::kNever) return {};
    return juce::Time::getCurrentTime() - juce::RelativeTime::milliseconds(static_cast<juce::int64>(steadyMs() - last));
}

void CameraOutput::updateAway(bool poll, bool fade)
{
    if (poll) awayDetector_.update(steadyMs(), away::systemIdleMs());
    const bool show = awayDetector_.away() && away_.frame.isValid();
    if (show == showingAway_) return;
    // A fade from the picture as it is (the source's, or a fade's mix: back at input while it
    // fades to the away image turns it around from there).
    if (fade) beginFade();
    showingAway_ = show;
    if (show) { // an animated one plays from its start each time
        away_.start = std::chrono::steady_clock::now();
        if (!away_.frames.empty()) {
            away_.index = 0;
            away_.frame = away_.frames.front();
        }
    }
    shownChanged();
    updateBrowserServer(); // the timer's rate
}

bool CameraOutput::shows(const Picture& picture) const noexcept
{
    return &picture == &away_ ? showingAway_ : !showingAway_ && !showingVideo_ && sourceKind_ != VirtualCamera::Source::Webcam;
}

void CameraOutput::setFit(VirtualCamera::Fit fit)
{
    if (fit == fit_) return;
    fit_ = fit;
    profileChanged();
    rebuildFrame();
}

void CameraOutput::setMirror(bool mirror)
{
    if (mirror == mirror_) return;
    mirror_ = mirror;
    profileChanged();
    rebuildFrame();
}

void CameraOutput::setTransitionMs(int ms)
{
    transitionMs_ = transition::sanitize(ms);
    profileChanged();
}

void CameraOutput::setWebcamFormat(const juce::String& format)
{
    if (format == live_.webcamFormat || live_.kind != VirtualCamera::Source::Webcam) return;
    live_.webcamFormat = format; // (the same device: opened again in that format, no fade)
    bool saved = false;
    for (int i = 0; i < (hasSecondary_ ? 2 : 1); ++i)
        if (slots_[i].kind == VirtualCamera::Source::Webcam && webcam::sameDevice(slots_[i].webcam, live_.webcam)) {
            slots_[i].webcamFormat = format;
            saved = true;
        }
    if (saved) profileChanged();
    updateWebcam();
}

juce::String CameraOutput::formatFor(const webcam::Device& device) const
{
    for (int i = 0; i < (hasSecondary_ ? 2 : 1); ++i)
        if (slots_[i].kind == VirtualCamera::Source::Webcam && webcam::sameDevice(slots_[i].webcam, device)) return slots_[i].webcamFormat;
    return {};
}

std::vector<webcam::Device> CameraOutput::webcamDevices()
{
    listWebcamsInBackground();
    return webcamDevices_;
}

void CameraOutput::listWebcamsInBackground()
{
    const auto now = juce::Time::getMillisecondCounter();
    if (!webcamListing_.due(now, kWebcamRelistMs)) return;
    const auto request = webcamListing_.asked(now);
    juce::Thread::launch([weak = juce::WeakReference<CameraOutput>(this), request] {
        auto devices = std::make_shared<std::vector<webcam::Device>>(WebcamCapture::devices());
        juce::MessageManager::callAsync([weak, devices, request] {
            if (auto* self = weak.get(); self != nullptr && self->webcamListing_.arrived(request)) self->webcamsArrived(std::move(*devices));
        });
    });
}

void CameraOutput::webcamsArrived(std::vector<webcam::Device> devices)
{
    webcamDevices_ = std::move(devices);
    if (webcamNumbers_.assign(webcamDevices_)) {
        settings_.setValue(kWebcamNumbersKey, webcamNumbers_.keys().joinIntoString("\n"));
        settings_.saveIfNeeded();
    }
    if (onWebcamsChanged) onWebcamsChanged();
}

void CameraOutput::updateDeviceWatch()
{
    // Windows tells of cameras plugged in or out while the camera is on (the list is asked
    // for then, by the timer: listing stays off the message thread).
    if (enabled_ && !deviceWatch_)
        deviceWatch_ = WebcamCapture::watchDevices([flag = devicesChanged_] { flag->store(true); });
    else if (!enabled_ && deviceWatch_)
        deviceWatch_.reset();
}

juce::String CameraOutput::webcamStatus() const
{
    if (spec().webcam.name.isEmpty() && spec().webcam.link.isEmpty()) return "no webcam chosen";
    return webcam_->describe();
}

void CameraOutput::updateWebcam()
{
    // Captured only while it can show: the device is released otherwise.
    const auto& device = spec().webcam;
    const auto& format = spec().webcamFormat;
    const bool wanted = enabled_ && sourceKind_ == VirtualCamera::Source::Webcam && (device.link.isNotEmpty() || device.name.isNotEmpty());
    if (!wanted) {
        if (webcamStarted_.isNotEmpty()) {
            webcam_->stop();
            webcamStarted_.clear();
        }
        return;
    }
    const auto key = captureKey(spec());
    if (key == webcamStarted_) return;
    webcam_->setRender(fit_, mirror_);
    webcam_->start(device, format);
    webcamStarted_ = key;
}

juce::String CameraOutput::browserStatus() const { return browser_->describe(); }

bool CameraOutput::browserConnected() const { return browser_->status().connected; }

bool CameraOutput::browserSending() const { return enabled_ && browser_->msSinceLastFrame() <= kVideoFrameTimeoutMs; }

double CameraOutput::browserFps() const { return browser_->status().fps; }

void CameraOutput::shownChanged()
{
    dirty_ = true;
    ++shownSerial_;
    ++baseSerial_;
}

void CameraOutput::setTicker(bool on)
{
    if (on == tickerOn_) return;
    tickerOn_ = on;
    profileChanged();
    configureTicker();
    if (!on) {
        hideTicker();
        updateComposition(); // off the frame now, not at the next (maybe slower) tick
    }
    updateBrowserServer(); // the timer's rate
}

void CameraOutput::setTickerPortal(const juce::String& portal, const juce::String& newToken)
{
    tickerPortal_ = portal.trim().isEmpty() ? juce::String(ticker::kDefaultPortal) : portal.trim();
    if (newToken.trim().isNotEmpty()) tickerToken_ = newToken.trim(); // (kept encrypted, camprofile::Store)
    profileChanged();
    configureTicker();
}

void CameraOutput::forgetTickerToken()
{
    tickerToken_.clear();
    profileChanged();
    configureTicker();
}

void CameraOutput::setTickerHours(int hours)
{
    tickerHours_ = juce::jmax(0, hours);
    profileChanged();
    tickerLastCheck_ = 0; // in the next round
}

void CameraOutput::setTickerSpeed(ticker::Speed speed)
{
    tickerSpeed_ = speed;
    profileChanged();
}

void CameraOutput::setTickerStandard(const juce::String& text)
{
    if (text.trim() == tickerStandard_) return;
    tickerStandard_ = text.trim();
    profileChanged();
    tickerLastCheck_ = 0; // in the next round
}

void CameraOutput::configureTicker()
{
    // Asks the portal only while the camera can show it.
    tickerFeed_.configure(tickerOn_ && enabled_, tickerPortal_, tickerToken_);
    tickerLastCheck_ = 0; // look at the messages at the next tick
}

void CameraOutput::hideTicker()
{
    tickerTrack_.clear();
    tickerScroll_.reset();
    // Only the current strip is still wanted (none: the last set's memory goes too).
    for (auto it = tickerStrips_.begin(); it != tickerStrips_.end();)
        it = it->first == tickerStripId_ ? std::next(it) : tickerStrips_.erase(it);
    bandShowing_ = false; // (updateComposition takes it off the frame)
}

void CameraOutput::updateTicker()
{
    if (!tickerOn_ || !enabled_) {
        hideTicker();
        return;
    }
    // The messages: when the portal sent new ones, and once a second for their expiry.
    const auto nowMs = juce::Time::getMillisecondCounter();
    if (const auto serial = tickerFeed_.serial();
        serial != tickerFeedSerial_ || tickerLastCheck_ == 0 || nowMs - tickerLastCheck_ >= 1000) {
        tickerFeedSerial_ = serial;
        tickerLastCheck_ = nowMs == 0 ? 1 : nowMs;
        const auto texts = ticker::withStandard(
            tickerStandard_, ticker::texts(ticker::active(tickerFeed_.snapshot().messages, juce::Time::getCurrentTime(), tickerHours_)));
        if (texts != tickerTexts_) {
            tickerTexts_ = texts;
            // Rendered once; the strip on screen stays until it has scrolled out (Track).
            const auto strip = ticker::renderStrip(texts, ticker::bandHeight(static_cast<int>(ezm::camera::kHeight)));
            tickerStripId_ = 0;
            if (strip.isValid()) {
                tickerStripId_ = ++tickerStripCounter_;
                tickerStrips_[tickerStripId_] = strip;
            }
        }
    }
    if (tickerStripId_ == 0) { // no standard message and no (unexpired) messages: no band
        hideTicker();
        return;
    }

    const double seconds = juce::Time::getMillisecondCounterHiRes() / 1000.0;
    const double position
        = tickerScroll_.advance(seconds, ticker::pixelsPerSecond(tickerSpeed_, static_cast<int>(ezm::camera::kHeight)));
    const double stripWidth = tickerStrips_[tickerStripId_].getWidth();
    tickerTrack_.update(position, static_cast<double>(ezm::camera::kWidth), tickerStripId_, stripWidth);
    // Strips no longer on the track (and not current) go.
    for (auto it = tickerStrips_.begin(); it != tickerStrips_.end();) {
        const auto id = it->first;
        const auto& segments = tickerTrack_.segments();
        const bool used = id == tickerStripId_
                          || std::any_of(segments.begin(), segments.end(), [id](const ticker::Track::Segment& s) { return s.strip == id; });
        it = used ? std::next(it) : tickerStrips_.erase(it);
    }
    bandShowing_ = true;
}

void CameraOutput::updateComposition()
{
    const bool withOverlay = showingOverlay();
    if (!withOverlay && !bandShowing_) {
        if (composedShowing_) {
            composedShowing_ = false;
            composed_ = {};
            shownChanged(); // the plain frame again
        }
        return;
    }
    // At once when the image under it, the overlay or whether the band shows changed; else
    // (the band moves) at the camera's frame rate.
    const auto nowMs = juce::Time::getMillisecondCounter();
    const bool whole = !composedShowing_ || composedBase_ != baseSerial_ || composedBand_ != bandShowing_;
    if (!whole && (!bandShowing_ || nowMs - lastCompose_ < 1000 / ezm::camera::kFrameRate - 4)) return;
    lastCompose_ = nowMs;
    compose(whole, withOverlay);
}

const juce::Image& CameraOutput::idleFrame()
{
    if (!idleFrame_.isValid()) {
        const int w = static_cast<int>(ezm::camera::kWidth), h = static_cast<int>(ezm::camera::kHeight);
        idleFrame_ = juce::Image(juce::Image::ARGB, w, h, false, juce::SoftwareImageType());
        const juce::Image::BitmapData data(idleFrame_, juce::Image::BitmapData::writeOnly);
        ezm::camera::renderIdleFrame(data.getLinePointer(0), static_cast<std::size_t>(data.lineStride), w, h);
    }
    return idleFrame_;
}

namespace {

bool isCameraFrame(const juce::Image& image)
{
    return image.isValid() && image.getFormat() == juce::Image::ARGB && image.getWidth() == static_cast<int>(ezm::camera::kWidth)
           && image.getHeight() == static_cast<int>(ezm::camera::kHeight);
}

// A camera-sized image of our own (made once, then reused).
void ensureCameraFrame(juce::Image& image)
{
    if (isCameraFrame(image)) return;
    image = juce::Image(juce::Image::ARGB, static_cast<int>(ezm::camera::kWidth), static_cast<int>(ezm::camera::kHeight), false,
                        juce::SoftwareImageType());
}

} // namespace

bool CameraOutput::fadeTargetReady() const noexcept
{
    // The image (or the away image) is there at once; video once its first frame came.
    return sourceKind_ == VirtualCamera::Source::Image || showingVideo_ || showingAway_;
}

void CameraOutput::beginFade()
{
    // Off (nobody sees it) or Cut: the switch shows at once.
    if (!enabled_ || transitionMs_ <= 0) {
        endFade();
        return;
    }
    using From = transition::Fade::From;
    const juce::Image current = layerFrame(); // (before the fade's new state changes what that is)
    fadeFromOverlay_ = overlayLevel();        // (likewise)
    const auto from = fade_.start(steadyMs(), transitionMs_, false); // ready or not: updateFade looks
    if (from == From::Mix) {
        std::swap(fadeFrom_, fadeMix_); // the mix as it shows now is the old picture
    } else if (from == From::Shown) {
        const juce::Image& source = current.isValid() ? current : idleFrame();
        if (!isCameraFrame(source)) { // (every source renders at the camera's size)
            endFade();
            return;
        }
        ensureCameraFrame(fadeFrom_);
        const juce::Image::BitmapData src(source, juce::Image::BitmapData::readOnly);
        const juce::Image::BitmapData dst(fadeFrom_, juce::Image::BitmapData::writeOnly);
        for (int y = 0; y < src.height; ++y)
            std::memcpy(dst.getLinePointer(y), src.getLinePointer(y), static_cast<std::size_t>(src.width) * 4);
    } // From::Held: fadeFrom_ is it already
    fadeMixAt_ = 0;
    shownChanged();
}

void CameraOutput::updateFade()
{
    if (!fade_.active()) return;
    const auto now = steadyMs();
    if (fade_.phase() == transition::Fade::Phase::Waiting && fadeTargetReady()) fade_.targetReady(now);
    // A new mix at the camera's frame rate (the timer ticks faster).
    const auto ms = juce::Time::getMillisecondCounter();
    if (fadeMixAt_ != 0 && ms - fadeMixAt_ < 1000 / ezm::camera::kFrameRate - 4) return;
    const int weight = fade_.update(now);
    if (!fade_.active()) { // over: the new source as it is
        endFade();
        return;
    }
    if (weight == 0) return; // still the old picture alone
    const juce::Image& base = baseFrame();
    const juce::Image& target = base.isValid() ? base : idleFrame();
    if (!isCameraFrame(target)) {
        endFade();
        return;
    }
    ensureCameraFrame(fadeMix_);
    {
        const juce::Image::BitmapData a(fadeFrom_, juce::Image::BitmapData::readOnly);
        const juce::Image::BitmapData b(target, juce::Image::BitmapData::readOnly);
        const juce::Image::BitmapData out(fadeMix_, juce::Image::BitmapData::writeOnly);
        for (int y = 0; y < out.height; ++y)
            transition::blend(reinterpret_cast<const std::uint32_t*>(a.getLinePointer(y)),
                              reinterpret_cast<const std::uint32_t*>(b.getLinePointer(y)),
                              reinterpret_cast<std::uint32_t*>(out.getLinePointer(y)), static_cast<std::size_t>(out.width), weight);
    }
    fadeMixAt_ = ms == 0 ? 1 : ms;
    shownChanged();
}

void CameraOutput::endFade()
{
    if (!fade_.active() && !fadeFrom_.isValid()) return;
    const bool wasShowing = fade_.active();
    fade_.cancel();
    fadeFrom_ = {}; // (7 MB: only while fading)
    fadeMix_ = {};
    if (wasShowing) shownChanged();
}

// The base frame, then the overlay, then the ticker's band (each mirrored as the image is).
void CameraOutput::compose(bool whole, bool withOverlay)
{
    const int w = static_cast<int>(ezm::camera::kWidth), h = static_cast<int>(ezm::camera::kHeight);
    const int band = ticker::bandHeight(h);
    juce::Image base = layerFrame();
    if (!base.isValid()) base = idleFrame(); // no image: the band over the camera's idle frame
    if (!composed_.isValid()) composed_ = juce::Image(juce::Image::ARGB, w, h, false, juce::SoftwareImageType());
    // The whole frame when the image or the overlay changed, else only the band's rows (the
    // rest is as it was).
    const int top = whole ? 0 : h - band;
    if (base.getFormat() == juce::Image::ARGB && base.getWidth() == w && base.getHeight() == h) {
        const juce::Image::BitmapData src(base, 0, top, w, h - top, juce::Image::BitmapData::readOnly);
        const juce::Image::BitmapData dst(composed_, 0, top, w, h - top, juce::Image::BitmapData::writeOnly);
        for (int y = 0; y < h - top; ++y)
            std::memcpy(dst.getLinePointer(y), src.getLinePointer(y), static_cast<std::size_t>(w) * 4);
    } else {
        juce::Graphics g(composed_);
        g.setColour(juce::Colours::black);
        g.fillRect(0, top, w, h - top);
        g.reduceClipRegion(0, top, w, h - top);
        g.drawImageAt(base, 0, 0);
    }
    if (withOverlay) overlay::blend(composed_, overlayKeyed_, top, h, overlayLevel());
    if (bandShowing_)
        ticker::drawBand(composed_, tickerTrack_.segments(), tickerScroll_.position(), [this](juce::uint64 id) {
            const auto it = tickerStrips_.find(id);
            return it != tickerStrips_.end() ? it->second : juce::Image();
        }, mirror_);
    composedBase_ = baseSerial_;
    composedBand_ = bandShowing_;
    composedShowing_ = true;
    dirty_ = true;
    ++shownSerial_;
}

void CameraOutput::newPairingCode()
{
    pairingCode_ = freshPairingCode();
    settings_.setValue(kPairingCodeKey, pairingCode_);
    settings_.saveIfNeeded();
    browser_->setPairingCode(pairingCode_);
}

void CameraOutput::updateBrowserServer()
{
    const bool browser = sourceKind_ == VirtualCamera::Source::Browser;
    if (enabled_) browser_->start(browserPort_);
    else browser_->stop();
    browser_->setCameraState(browser, enabled_);
    updateWebcam();
    updateDeviceWatch();
    // Browser and webcam frames come at up to 30 per second: poll for them often enough. A GIF's
    // frames change at their own times: look often enough to show each within a tick.
    // The ticker moves every frame.
    const bool animating = (showingAway_ ? !away_.frames.empty() : !image_.frames.empty()) || (overlayOn_ && !overlay_.frames.empty());
    const bool video = browser || sourceKind_ == VirtualCamera::Source::Webcam;
    const int interval = enabled_ && (video || animating || tickerOn_ || fade_.active() || opening_.active()) ? 15 : 250;
    if (getTimerInterval() != interval) startTimer(interval);
}

juce::String CameraOutput::describe() const
{
    using VirtualCamera::Installation;
    if (busy_) return "Setting up...";
    switch (VirtualCamera::installation()) {
    case Installation::Unsupported: return "Needs Windows 11";
    case Installation::NotInstalled: return enabled_ ? "Not installed" : "Off";
    case Installation::Outdated:
    case Installation::Installed: break;
    }
    if (!enabled_) return "Off";
    if (lastError_.isNotEmpty()) return "Error: " + lastError_;
    if (showingAway_) return "On (away)";
    if (showingBrowserVideo()) return "On (browser video)";
    if (showingWebcam()) return "On (webcam)";
    if (sourceKind_ == VirtualCamera::Source::Webcam) return "On (webcam: " + webcamStatus() + ")";
    return image_.source.isValid() ? "On" : "On (no image)";
}

void CameraOutput::rebuildFrame()
{
    endFade(); // (the old picture has the old fit and mirror: the new one shows at once)
    browser_->setRender(fit_, mirror_); // from the next browser or webcam frame on
    webcam_->setRender(fit_, mirror_);
    webcamNext_->setRender(fit_, mirror_);
    renderPicture(image_);
    renderPicture(away_);
    renderPicture(overlay_);
}

void CameraOutput::renderPicture(Picture& picture)
{
    // The overlay by its own fit, transparent where it does not reach.
    const bool isOverlay = &picture == &overlay_;
    picture.frame = picture.source.isValid()
                        ? VirtualCamera::renderFrame(picture.source, isOverlay ? overlayFit_ : fit_, static_cast<int>(ezm::camera::kWidth),
                                                     static_cast<int>(ezm::camera::kHeight), mirror_, isOverlay)
                        : juce::Image();
    pictureChanged(picture);
    // A GIF's frames at the new size, fit or mirror (the first frame until then); the away
    // image's and the overlay's only while they can show, so that an unused one takes no memory.
    const bool wanted = isOverlay ? overlayOn_ : &picture != &away_ || awayWanted();
    if (wanted) loadAnimation(picture);
    else stopAnimation(picture);
}

void CameraOutput::pictureChanged(Picture& picture, bool playing)
{
    if (&picture == &overlay_) rekeyOverlay(playing);
    else if (shows(picture)) shownChanged();
}

void CameraOutput::stopAnimation(Picture& picture)
{
    if (picture.cancel) picture.cancel->store(true);
    picture.cancel.reset();
    picture.frames.clear(); // before a new job makes its own: never two sets in memory
    picture.timeline = {};
    picture.index = 0;
}

void CameraOutput::loadAnimation(Picture& picture)
{
    stopAnimation(picture);
    if (!picture.source.isValid() || !anim::looksLikeGif(picture.file)) return;
    auto cancel = std::make_shared<std::atomic<bool>>(false);
    picture.cancel = cancel;
    const bool isOverlay = &picture == &overlay_;
    Picture CameraOutput::*const member = &picture == &away_ ? &CameraOutput::away_ : isOverlay ? &CameraOutput::overlay_ : &CameraOutput::image_;
    animLoader_.addJob([weak = juce::WeakReference<CameraOutput>(this), member, cancel, file = picture.file,
                        fit = isOverlay ? overlayFit_ : fit_, mirror = mirror_, isOverlay] {
        auto result = std::make_shared<anim::Animation>();
        const auto render = [fit, mirror, isOverlay](const juce::Image& canvas) {
            return VirtualCamera::renderFrame(canvas, fit, static_cast<int>(ezm::camera::kWidth), static_cast<int>(ezm::camera::kHeight),
                                              mirror, isOverlay);
        };
        if (!anim::loadAnimation(file, anim::kMaxFrames, render, *cancel, *result)) return; // a still image (or cancelled)
        juce::MessageManager::callAsync([weak, member, cancel, result] {
            auto* self = weak.get();
            if (self == nullptr || cancel->load()) return;
            auto& pic = self->*member;
            if (pic.cancel != cancel) return; // replaced meanwhile
            pic.frames = std::move(result->frames);
            pic.timeline = result->timeline;
            pic.index = 0;
            pic.frame = pic.frames.front();
            // To where the clock is (after a fit change: where it was); the first frame
            // when it is there already (an overlay's is keyed once either way).
            if (!self->advanceAnimation(pic)) self->pictureChanged(pic);
            self->updateBrowserServer(); // the faster timer
        });
    });
}

bool CameraOutput::advanceAnimation(Picture& picture)
{
    if (picture.frames.empty()) return false;
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - picture.start).count();
    const auto index = std::min(picture.timeline.frameAt(elapsed), picture.frames.size() - 1);
    if (index == picture.index) return false;
    picture.index = index;
    picture.frame = picture.frames[index];
    // Not shown (browser video, or away): no new frame for the camera (what shows again
    // later marks the change then). The overlay's frame is keyed now (in the background).
    pictureChanged(picture, true);
    return true;
}

bool CameraOutput::openSection()
{
#if JUCE_WINDOWS
    // The media source creates the section when an app opens the camera (EZM may not
    // create global objects unless it runs elevated); until then, try again every tick.
    HANDLE handle = OpenFileMappingW(FILE_MAP_READ | FILE_MAP_WRITE, FALSE, ezm::camera::kSectionName);
    if (handle == nullptr) {
        PSECURITY_DESCRIPTOR sd = nullptr;
        if (ConvertStringSecurityDescriptorToSecurityDescriptorW(L"D:P(A;;GA;;;SY)(A;;GA;;;BA)(A;;GA;;;LS)(A;;GRGW;;;IU)",
                                                                 SDDL_REVISION_1, &sd, nullptr)) {
            SECURITY_ATTRIBUTES sa = { sizeof sa, sd, FALSE };
            handle = CreateFileMappingW(INVALID_HANDLE_VALUE, &sa, PAGE_READWRITE, 0,
                                        static_cast<DWORD>(ezm::camera::kSectionBytes), ezm::camera::kSectionName);
            LocalFree(sd);
        }
    }
    if (handle == nullptr) return false;
    void* view = MapViewOfFile(handle, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, ezm::camera::kSectionBytes);
    if (view == nullptr) {
        CloseHandle(handle);
        return false;
    }
    section_ = std::make_unique<Section>();
    section_->handle = handle;
    section_->view = view;
    section_->writer = std::make_unique<ezm::camera::FrameWriter>(view);
    section_->writer->heartbeat(VirtualCamera::wallClock(), static_cast<std::uint32_t>(GetCurrentProcessId()));
    dirty_ = true;
    return true;
#else
    return false;
#endif
}

void CameraOutput::closeSection() { section_.reset(); }

void CameraOutput::publish()
{
    if (!section_ || !section_->writer) return;
    const auto now = VirtualCamera::wallClock();
    const auto& shown = shownFrame();
    if (shown.isValid()) {
        const juce::Image::BitmapData data(shown, juce::Image::BitmapData::readOnly);
        section_->writer->write(data.getLinePointer(0), static_cast<std::size_t>(data.lineStride), now);
    } else {
        section_->writer->clear(now);
    }
    dirty_ = false;
}

void CameraOutput::timerCallback()
{
    updateBrowserServer();
    // The session's idle time: once a second, and often while away (back at the first input).
    if (const auto now = juce::Time::getMillisecondCounter(); now - awayLastPoll_ >= (showingAway_ ? 100u : 1000u)) {
        awayLastPoll_ = now;
        updateAway(true);
    }
    if (const auto now = juce::Time::getMillisecondCounter(); switchErrorAt_ != 0 && now - switchErrorAt_ >= kSwitchErrorMs) {
        switchError_.clear();
        switchErrorAt_ = 0;
    }
    if (!enabled_) {
        cancelOpening();
        endFade();
        if (showingVideo_) {
            showingVideo_ = false;
            videoFrame_ = {};
            shownChanged();
        }
        hideTicker();
        updateComposition();
        if (section_) {
            section_->writer->clear(VirtualCamera::wallClock());
            closeSection();
        }
        return;
    }
    // Before the shared memory exists too (no app has opened the camera yet), so that
    // EZM's preview shows the browser video or the webcam.
    // Cameras plugged in or out (Windows said so): the list again, and once more a moment later.
    if (const auto now = juce::Time::getMillisecondCounter();
        (devicesChanged_->load() || (webcamRecheckAt_ != 0 && static_cast<juce::int32>(now - webcamRecheckAt_) >= 0))
        && webcamListing_.due(now, kWebcamRelistMs)) {
        webcamRecheckAt_ = devicesChanged_->exchange(false) ? juce::jmax(1u, now + kWebcamRecheckMs) : 0;
        listWebcamsInBackground();
    }
    pollVideo();
    pollOpening();
    advanceAnimation(showingAway_ ? away_ : image_);
    if (overlayOn_) advanceAnimation(overlay_);
    updateFade();
    updateTicker();
    updateComposition();
    if (!section_ && !openSection()) return;
    if (dirty_) publish();
    if (const auto now = juce::Time::getMillisecondCounter(); now - lastHeartbeat_ >= 1000) {
        lastHeartbeat_ = now;
        section_->writer->heartbeat(VirtualCamera::wallClock());
    }
}

void CameraOutput::pollVideo()
{
    using VirtualCamera::Source;
    juce::Image frame;
    bool taken = false, fresh = false;
    if (sourceKind_ == Source::Browser) {
        taken = browser_->takeFrame(frame, browserSerial_);
        fresh = browser_->msSinceLastFrame() <= kVideoFrameTimeoutMs;
    } else if (sourceKind_ == Source::Webcam) {
        taken = webcam_->takeFrame(frame, webcamSerial_);
        fresh = webcam_->msSinceLastFrame() <= kVideoFrameTimeoutMs;
    }
    if (taken && fresh) {
        if (!showingVideo_ && fadeLateUntil_ != 0) {
            // The first frame after a switch, late: the fallback shown meanwhile (or the fade
            // to it, from where it is) fades into it. (While waiting, updateFade takes it.)
            if (fade_.phase() != transition::Fade::Phase::Waiting
                && static_cast<juce::int32>(fadeLateUntil_ - juce::Time::getMillisecondCounter()) > 0)
                beginFade();
            fadeLateUntil_ = 0;
        }
        videoFrame_ = frame;
        showingVideo_ = true;
        if (!showingAway_) shownChanged(); // (under the away image it shows nowhere)
    } else if (showingVideo_ && !fresh) {
        // Nothing new for a while: back to the image (browser video) or the idle frame (the
        // webcam: unplugged, or taken by another app).
        showingVideo_ = false;
        videoFrame_ = {};
        shownChanged();
    }
}
