// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#pragma once

#include <juce_data_structures/juce_data_structures.h>
#include <juce_graphics/juce_graphics.h>
#include <juce_events/juce_events.h>

#include <atomic>
#include <chrono>
#include <functional>
#include <map>
#include <memory>
#include <vector>

#include "AnimatedImage.h"
#include "Ticker.h"

// "EZM Camera": a Windows 11 virtual camera (MFCreateVirtualCamera) that apps (Discord,
// OBS, browsers) can pick like a webcam. Its media source, EZMCamera.dll (camera/), runs
// in the Windows Camera Frame Server and shows what EZM shares with it: a still image the
// person chose, or a video playing in their browser (BrowserVideo.h), scaled to 1280x720
// (ezm/CameraFrame.h).
//
// Admin is needed once: the DLL's COM class must be registered machine-wide, so EZM runs
// itself elevated with kRegisterFlag (as it does for the audio driver). That copies the
// DLL from next to EZM.exe to "%ProgramFiles%\Deep Media\EZM\Camera" (the Frame Server
// services load it from there; with the installer's default folder that is
// <install dir>\Camera) and registers it under HKLM. The installer runs the same
// registration. Creating the camera needs no admin: EZM
// creates it for the signed-in user with a system lifetime, so it stays in the apps'
// camera lists (also across EZM restarts and reboots; without EZM it shows a dark idle
// frame) until it is disabled here.
namespace VirtualCamera {

inline constexpr const char* kRegisterFlag = "--ezm-register-camera";
inline constexpr const char* kUnregisterFlag = "--ezm-unregister-camera";

// The elevated side, run from main() for those flags. Returns a process exit code.
int runRegisterHelper(bool install);

// Elevated (the installer's cleanup, Legacy.h): moves a registration from the location
// of versions before the installer (%ProgramFiles%\EZM\Camera, HKLM\SOFTWARE\EZM) to the
// current one and removes the old files and keys. One line per action.
juce::StringArray removeOldInstallation();

// What the camera shows.
enum class Source
{
    Image,   // the chosen image
    Browser, // a <video> the browser extension sends (the image while none arrives)
};

enum class Fit
{
    Fill, // cover the whole frame, cropping the image's edges
    Fit,  // show the whole image, with black bars (letterbox)
};

// The registration as found in the registry and on disk.
enum class Installation
{
    Unsupported,   // not Windows 11 (no virtual camera API)
    NotInstalled,  // the COM class is not registered (or its DLL is gone)
    Outdated,      // registered, but the DLL differs from the one next to EZM.exe
    Installed,
};
Installation installation();

// Scales `image` into a frame of width x height (black where the image does not reach).
// mirror: flip left-right (a self-view that reads as mirrored, or text on the image).
juce::Image renderFrame(const juce::Image& image, Fit fit, int width, int height, bool mirror = false);

} // namespace VirtualCamera

class BrowserVideoServer;

// The camera as EZM's settings describe it: enabled, the source, the image and how it
// fits. Writes the frame into the shared memory when it changes and a heartbeat every
// second. An animated GIF plays: its frames are composed and scaled to the camera's size
// on a background thread when the image, fit or mirror changes (the first frame shows
// meanwhile; anim::kMaxFrames bounds the memory), then the timer shows each frame for its
// delay, by the steady clock, looping as the GIF says. While the camera is enabled it also runs the browser video server (on
// 127.0.0.1 only), so that the extension can connect and tell what EZM shows.
class CameraOutput final : private juce::Timer
{
public:
    explicit CameraOutput(juce::PropertiesFile& settings);
    ~CameraOutput() override;

    bool enabled() const noexcept { return enabled_; }
    // Turning it on installs the media source first if needed (UAC prompt), then creates
    // the camera; off removes the camera (the installation stays). done(error) runs on
    // the message thread; an empty error means success.
    void setEnabled(bool enabled, std::function<void(const juce::String&)> done);
    // Installs the DLL next to EZM.exe again (UAC prompt), e.g. after an EZM update.
    void reinstall(std::function<void(const juce::String&)> done);
    // Removes the camera and the installation (UAC prompt).
    void uninstall(std::function<void(const juce::String&)> done);
    bool busy() const noexcept { return busy_; }
    // Why the last enable / install / uninstall failed (empty: it did not).
    const juce::String& lastError() const noexcept { return lastError_; }

    const juce::File& image() const noexcept { return imageFile_; }
    // An empty file clears the image (the camera shows its idle frame). Returns an error
    // when the file cannot be read as an image.
    juce::String setImage(const juce::File& file);
    VirtualCamera::Fit fit() const noexcept { return fit_; }
    void setFit(VirtualCamera::Fit fit);
    bool mirror() const noexcept { return mirror_; }
    void setMirror(bool mirror);

    // The news ticker along the bottom of the frame (Ticker.h): mirrored with the image when
    // Mirror is on (for apps that show the camera mirrored); shown while it is on and there
    // is a standard message or the portal has unexpired messages.
    bool ticker() const noexcept { return tickerOn_; }
    void setTicker(bool on);
    const juce::String& tickerPortal() const noexcept { return tickerPortal_; }
    bool hasTickerToken() const noexcept { return tickerToken_.isNotEmpty(); }
    // A new portal address; a non-empty token replaces the saved one (empty: keep it).
    void setTickerPortal(const juce::String& portal, const juce::String& newToken);
    void forgetTickerToken();
    ticker::Speed tickerSpeed() const noexcept { return tickerSpeed_; }
    void setTickerSpeed(ticker::Speed speed);
    // A message of EZM's own, shown first in every round (empty: none).
    const juce::String& tickerStandard() const noexcept { return tickerStandard_; }
    void setTickerStandard(const juce::String& text);
    ticker::Feed::Snapshot tickerState() const { return tickerFeed_.snapshot(); }
    // Messages the ticker shows, the standard one included (0: the band is hidden).
    int tickerMessages() const noexcept { return tickerTexts_.size(); }

    VirtualCamera::Source source() const noexcept { return sourceKind_; }
    void setSource(VirtualCamera::Source source);
    // Browser video: the server's state for the menu ("connected, 30 fps", ...), the code
    // the extension must send, and the port it listens on (127.0.0.1).
    juce::String browserStatus() const;
    const juce::String& pairingCode() const noexcept { return pairingCode_; }
    void newPairingCode();
    int browserPort() const noexcept { return browserPort_; }

    // One line for the menu: "On", "Off", "Not installed", ...
    juce::String describe() const;

    // What the camera shows now, for EZM's preview (message thread): the 1280x720 frame
    // (null: the idle frame), a serial that changes with it, whether it is a browser
    // frame, and the browser frames received in the last second.
    const juce::Image& shownFrame() const noexcept { return tickerShowing_ ? composed_ : baseFrame(); }
    juce::uint64 shownSerial() const noexcept { return shownSerial_; }
    // An image is loaded (else the idle frame shows, without browser video).
    bool hasImageFrame() const noexcept { return frame_.isValid(); }

    bool showingBrowserVideo() const noexcept { return showingBrowser_; }
    // The animated GIF's frame count (0: a still image, or its frames are still loading).
    std::size_t animationFrames() const noexcept { return animFrames_.size(); }
    double browserFps() const;

private:
    void timerCallback() override;
    void rebuildFrame();
    void publish();
    bool openSection();
    void closeSection();
    void updateBrowserServer();
    void pollBrowser();
    void shownChanged();
    void loadAnimation();
    void stopAnimation();
    void advanceAnimation();
    const juce::Image& baseFrame() const noexcept { return showingBrowser_ ? browserFrame_ : frame_; }
    void configureTicker();
    void updateTicker();
    void hideTicker();
    void composeTicker();
    void runInBackground(std::function<juce::String()> work, std::function<void(const juce::String&)> done);

    juce::PropertiesFile& settings_;
    bool enabled_ = false;
    bool busy_ = false;
    juce::String lastError_;
    juce::File imageFile_;
    VirtualCamera::Fit fit_ = VirtualCamera::Fit::Fill;
    bool mirror_ = false;
    juce::Image source_;  // the loaded image
    juce::Image frame_;   // the image as the camera shows it (null: idle)
    bool dirty_ = true;   // what the camera shows changed, not published yet
    juce::uint64 shownSerial_ = 1;
    juce::uint32 lastHeartbeat_ = 0;

    // Animated GIF (image source): the frames at the camera's size and when each shows.
    std::vector<juce::Image> animFrames_;
    anim::Timeline animTimeline_;
    std::chrono::steady_clock::time_point animStart_; // when the current image was chosen
    std::size_t animIndex_ = 0;                       // the frame in frame_
    std::shared_ptr<std::atomic<bool>> animCancel_;   // the loading job's; set when it is no longer wanted
    juce::ThreadPool animLoader_{ juce::ThreadPoolOptions{}.withThreadName("EZM Camera GIF").withNumberOfThreads(1).withDesiredThreadPriority(
        juce::Thread::Priority::low) };

    VirtualCamera::Source sourceKind_ = VirtualCamera::Source::Image;
    juce::String pairingCode_;
    int browserPort_ = 0;
    std::unique_ptr<BrowserVideoServer> browser_;
    juce::Image browserFrame_;      // the latest browser frame, as the camera shows it
    juce::uint64 browserSerial_ = 0;
    bool showingBrowser_ = false;   // browserFrame_ rather than frame_

    // Ticker: the settings, the portal's feed, the strips of text (by id: the current one
    // and those still on the track), and the frame with the band drawn over it.
    bool tickerOn_ = false;
    juce::String tickerPortal_, tickerToken_, tickerStandard_;
    ticker::Speed tickerSpeed_ = ticker::Speed::Normal;
    ticker::Feed tickerFeed_;
    juce::uint64 tickerFeedSerial_ = 0;
    juce::uint32 tickerLastCheck_ = 0;    // when expiry was last looked at (ms counter; 0: look now)
    juce::StringArray tickerTexts_;       // what the current strip says
    juce::uint64 tickerStripId_ = 0;      // the current strip (0: none)
    juce::uint64 tickerStripCounter_ = 0;
    std::map<juce::uint64, juce::Image> tickerStrips_;
    ticker::Track tickerTrack_;
    ticker::Scroll tickerScroll_;
    bool tickerShowing_ = false;          // composed_ is what shows
    juce::Image composed_, idleFrame_;
    juce::uint64 baseSerial_ = 0, composedBase_ = 0; // the base frame's serial, and the one composed_ was made from
    juce::uint32 lastCompose_ = 0;

    struct Section;
    std::unique_ptr<Section> section_;

    JUCE_DECLARE_WEAK_REFERENCEABLE(CameraOutput)
};
