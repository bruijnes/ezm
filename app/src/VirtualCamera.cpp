// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#include "VirtualCamera.h"

#include "BrowserVideo.h"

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
constexpr const char* kImageKey = "cameraImage";
constexpr const char* kFitKey = "cameraFit"; // "fill" or "fit"
constexpr const char* kMirrorKey = "cameraMirror";
constexpr const char* kSourceKey = "cameraSource"; // "image" or "browser"
constexpr const char* kPairingCodeKey = "browserVideoCode";
constexpr const char* kBrowserPortKey = "browserVideoPort";
constexpr const char* kTickerKey = "cameraTicker";
constexpr const char* kTickerPortalKey = "tickerPortal";
constexpr const char* kTickerTokenKey = "tickerToken"; // ticker::protectToken: encrypted for this user
constexpr const char* kTickerSpeedKey = "tickerSpeed"; // "slow", "normal" or "fast"
constexpr const char* kTickerStandardKey = "tickerStandard"; // shown first in every round
// Browser video: after this long without a frame (paused, tab closed) the image shows again.
// A bit over a second: a hidden, muted tab may get its timers only once a second.
constexpr juce::uint32 kBrowserFrameTimeoutMs = 1500;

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

juce::Image renderFrame(const juce::Image& image, Fit fit, int width, int height, bool mirror)
{
    juce::Image frame(juce::Image::ARGB, width, height, true, juce::SoftwareImageType());
    juce::Graphics g(frame);
    g.fillAll(juce::Colours::black);
    if (!image.isValid()) return frame;

    const juce::RectanglePlacement placement(fit == Fit::Fill
                                                 ? juce::RectanglePlacement::centred | juce::RectanglePlacement::fillDestination
                                                 : juce::RectanglePlacement::centred);
    const auto target = placement.appliedTo(image.getBounds().toFloat(), frame.getBounds().toFloat());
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

CameraOutput::CameraOutput(juce::PropertiesFile& settings) : settings_(settings), browser_(std::make_unique<BrowserVideoServer>())
{
    sourceKind_ = settings_.getValue(kSourceKey, "image") == "browser" ? VirtualCamera::Source::Browser : VirtualCamera::Source::Image;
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
    fit_ = settings_.getValue(kFitKey, "fill") == "fit" ? VirtualCamera::Fit::Fit : VirtualCamera::Fit::Fill;
    mirror_ = settings_.getBoolValue(kMirrorKey, false);
    tickerOn_ = settings_.getBoolValue(kTickerKey, false);
    tickerPortal_ = settings_.getValue(kTickerPortalKey, ticker::kDefaultPortal);
    tickerToken_ = ticker::unprotectToken(settings_.getValue(kTickerTokenKey));
    tickerSpeed_ = ticker::speedFromName(settings_.getValue(kTickerSpeedKey, "normal"));
    tickerStandard_ = settings_.getValue(kTickerStandardKey);
    configureTicker();
    animStart_ = std::chrono::steady_clock::now();
    if (const auto path = settings_.getValue(kImageKey); path.isNotEmpty() && juce::File::isAbsolutePath(path)) {
        imageFile_ = juce::File(path);
        source_ = juce::ImageFileFormat::loadFrom(imageFile_);
        if (!source_.isValid()) source_ = VirtualCamera::loadWithWic(imageFile_);
    }
    rebuildFrame();
    updateBrowserServer();
    // The camera normally exists already (system lifetime); starting it again is harmless
    // and brings it back if it was removed elsewhere (Settings > Cameras).
    if (enabled_ && VirtualCamera::installation() != VirtualCamera::Installation::NotInstalled)
        runInBackground([] { return VirtualCamera::withCamera(false); }, nullptr);
}

CameraOutput::~CameraOutput()
{
    stopTimer();
    stopAnimation();
    animLoader_.removeAllJobs(true, 5000);
    browser_->stop();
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

juce::String CameraOutput::setImage(const juce::File& file)
{
    juce::Image image;
    if (file != juce::File()) {
        image = juce::ImageFileFormat::loadFrom(file);
        if (!image.isValid()) image = VirtualCamera::loadWithWic(file);
        if (!image.isValid()) return "Could not read " + file.getFileName() + " as an image.";
    }
    imageFile_ = file;
    source_ = image;
    animStart_ = std::chrono::steady_clock::now(); // a new image plays from its start
    settings_.setValue(kImageKey, file.getFullPathName());
    settings_.saveIfNeeded();
    rebuildFrame();
    return {};
}

void CameraOutput::setFit(VirtualCamera::Fit fit)
{
    if (fit == fit_) return;
    fit_ = fit;
    settings_.setValue(kFitKey, fit == VirtualCamera::Fit::Fit ? "fit" : "fill");
    settings_.saveIfNeeded();
    rebuildFrame();
}

void CameraOutput::setMirror(bool mirror)
{
    if (mirror == mirror_) return;
    mirror_ = mirror;
    settings_.setValue(kMirrorKey, mirror);
    settings_.saveIfNeeded();
    rebuildFrame();
}

void CameraOutput::setSource(VirtualCamera::Source source)
{
    if (source == sourceKind_) return;
    sourceKind_ = source;
    settings_.setValue(kSourceKey, source == VirtualCamera::Source::Browser ? "browser" : "image");
    settings_.saveIfNeeded();
    timerCallback(); // switch to (or away from) the browser frame now
}

juce::String CameraOutput::browserStatus() const { return browser_->describe(); }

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
    settings_.setValue(kTickerKey, on);
    settings_.saveIfNeeded();
    configureTicker();
    if (!on) hideTicker();
    updateBrowserServer(); // the timer's rate
}

void CameraOutput::setTickerPortal(const juce::String& portal, const juce::String& newToken)
{
    tickerPortal_ = portal.trim().isEmpty() ? juce::String(ticker::kDefaultPortal) : portal.trim();
    settings_.setValue(kTickerPortalKey, tickerPortal_);
    if (newToken.trim().isNotEmpty()) {
        tickerToken_ = newToken.trim();
        settings_.setValue(kTickerTokenKey, ticker::protectToken(tickerToken_));
    }
    settings_.saveIfNeeded();
    configureTicker();
}

void CameraOutput::forgetTickerToken()
{
    tickerToken_.clear();
    settings_.removeValue(kTickerTokenKey);
    settings_.saveIfNeeded();
    configureTicker();
}

void CameraOutput::setTickerSpeed(ticker::Speed speed)
{
    tickerSpeed_ = speed;
    settings_.setValue(kTickerSpeedKey, ticker::speedName(speed));
    settings_.saveIfNeeded();
}

void CameraOutput::setTickerStandard(const juce::String& text)
{
    if (text.trim() == tickerStandard_) return;
    tickerStandard_ = text.trim();
    settings_.setValue(kTickerStandardKey, tickerStandard_);
    settings_.saveIfNeeded();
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
    if (!tickerShowing_) return;
    tickerShowing_ = false;
    composed_ = {};
    shownChanged(); // the plain frame again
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
            tickerStandard_, ticker::texts(ticker::active(tickerFeed_.snapshot().messages, juce::Time::getCurrentTime())));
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

    // At the camera's frame rate (at once when the image under it changed).
    const bool baseChanged = !tickerShowing_ || composedBase_ != baseSerial_;
    if (!baseChanged && nowMs - lastCompose_ < 1000 / ezm::camera::kFrameRate - 4) return;
    lastCompose_ = nowMs;
    composeTicker();
}

void CameraOutput::composeTicker()
{
    const int w = static_cast<int>(ezm::camera::kWidth), h = static_cast<int>(ezm::camera::kHeight);
    const int band = ticker::bandHeight(h);
    juce::Image base = baseFrame();
    if (!base.isValid()) { // no image: the band over the camera's idle frame
        if (!idleFrame_.isValid()) {
            idleFrame_ = juce::Image(juce::Image::ARGB, w, h, false, juce::SoftwareImageType());
            const juce::Image::BitmapData data(idleFrame_, juce::Image::BitmapData::writeOnly);
            ezm::camera::renderIdleFrame(data.getLinePointer(0), static_cast<std::size_t>(data.lineStride), w, h);
        }
        base = idleFrame_;
    }
    if (!composed_.isValid()) composed_ = juce::Image(juce::Image::ARGB, w, h, false, juce::SoftwareImageType());
    // The whole frame when the image changed, else only the band's rows (the rest is as it was).
    const bool whole = composedBase_ != baseSerial_ || !tickerShowing_;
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
    composedBase_ = baseSerial_;
    ticker::drawBand(composed_, tickerTrack_.segments(), tickerScroll_.position(), [this](juce::uint64 id) {
        const auto it = tickerStrips_.find(id);
        return it != tickerStrips_.end() ? it->second : juce::Image();
    }, mirror_);
    tickerShowing_ = true;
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
    // Browser frames come at up to 30 per second: poll for them often enough. A GIF's
    // frames change at their own times: look often enough to show each within a tick.
    // The ticker moves every frame.
    const int interval = enabled_ && (browser || !animFrames_.empty() || tickerOn_) ? 15 : 250;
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
    if (sourceKind_ == VirtualCamera::Source::Browser && showingBrowser_) return "On (browser video)";
    return source_.isValid() ? "On" : "On (no image)";
}

void CameraOutput::rebuildFrame()
{
    frame_ = source_.isValid() ? VirtualCamera::renderFrame(source_, fit_, static_cast<int>(ezm::camera::kWidth),
                                                            static_cast<int>(ezm::camera::kHeight), mirror_)
                               : juce::Image();
    browser_->setRender(fit_, mirror_); // from the next browser frame on
    shownChanged();
    loadAnimation(); // a GIF's frames at the new size, fit or mirror (the first frame until then)
}

void CameraOutput::stopAnimation()
{
    if (animCancel_) animCancel_->store(true);
    animCancel_.reset();
    animFrames_.clear(); // before a new job makes its own: never two sets in memory
    animTimeline_ = {};
    animIndex_ = 0;
}

void CameraOutput::loadAnimation()
{
    stopAnimation();
    if (!source_.isValid() || !anim::looksLikeGif(imageFile_)) return;
    auto cancel = std::make_shared<std::atomic<bool>>(false);
    animCancel_ = cancel;
    animLoader_.addJob([weak = juce::WeakReference<CameraOutput>(this), cancel, file = imageFile_, fit = fit_, mirror = mirror_] {
        auto result = std::make_shared<anim::Animation>();
        const auto render = [fit, mirror](const juce::Image& canvas) {
            return VirtualCamera::renderFrame(canvas, fit, static_cast<int>(ezm::camera::kWidth), static_cast<int>(ezm::camera::kHeight),
                                              mirror);
        };
        if (!anim::loadAnimation(file, anim::kMaxFrames, render, *cancel, *result)) return; // a still image (or cancelled)
        juce::MessageManager::callAsync([weak, cancel, result] {
            auto* self = weak.get();
            if (self == nullptr || cancel->load() || self->animCancel_ != cancel) return; // replaced meanwhile
            self->animFrames_ = std::move(result->frames);
            self->animTimeline_ = result->timeline;
            self->animIndex_ = 0;
            self->frame_ = self->animFrames_.front();
            if (!self->showingBrowser_) self->shownChanged();
            self->advanceAnimation(); // to where the clock is (after a fit change: where it was)
            self->updateBrowserServer(); // the faster timer
        });
    });
}

void CameraOutput::advanceAnimation()
{
    if (animFrames_.empty()) return;
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - animStart_).count();
    const auto index = std::min(animTimeline_.frameAt(elapsed), animFrames_.size() - 1);
    if (index == animIndex_) return;
    animIndex_ = index;
    frame_ = animFrames_[index];
    // Under browser video it is not shown: no new frame for the camera (pollBrowser marks
    // the change when the image shows again).
    if (!showingBrowser_) shownChanged();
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
    if (!enabled_) {
        if (showingBrowser_) {
            showingBrowser_ = false;
            shownChanged();
        }
        hideTicker();
        if (section_) {
            section_->writer->clear(VirtualCamera::wallClock());
            closeSection();
        }
        return;
    }
    // Before the shared memory exists too (no app has opened the camera yet), so that
    // EZM's preview shows the browser video.
    pollBrowser();
    advanceAnimation();
    updateTicker();
    if (!section_ && !openSection()) return;
    if (dirty_) publish();
    if (const auto now = juce::Time::getMillisecondCounter(); now - lastHeartbeat_ >= 1000) {
        lastHeartbeat_ = now;
        section_->writer->heartbeat(VirtualCamera::wallClock());
    }
}

void CameraOutput::pollBrowser()
{
    if (sourceKind_ == VirtualCamera::Source::Browser) {
        juce::Image frame;
        const bool taken = browser_->takeFrame(frame, browserSerial_);
        const bool fresh = browser_->msSinceLastFrame() <= kBrowserFrameTimeoutMs;
        if (taken && fresh) {
            browserFrame_ = frame;
            showingBrowser_ = true;
            shownChanged();
        } else if (showingBrowser_ && !fresh) {
            showingBrowser_ = false; // nothing new for a second: back to the image
            shownChanged();
        }
    } else if (showingBrowser_) {
        showingBrowser_ = false;
        shownChanged();
    }
}
