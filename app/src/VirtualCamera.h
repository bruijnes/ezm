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
#include "Away.h"
#include "CameraProfiles.h"
#include "CameraSource.h"
#include "CameraTransition.h"
#include "Overlay.h"
#include "Ticker.h"
#include "Webcam.h"

// "EZM Camera": a Windows 11 virtual camera (MFCreateVirtualCamera) that apps (Discord,
// OBS, browsers) can pick like a webcam. Its media source, EZMCamera.dll (camera/), runs
// in the Windows Camera Frame Server and shows what EZM shares with it: a still image the
// person chose, a video playing in their browser (BrowserVideo.h), or a real webcam
// (Webcam.h), scaled to 1280x720 (ezm/CameraFrame.h).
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

// The registration as found in the registry and on disk.
enum class Installation
{
    Unsupported,   // not Windows 11 (no virtual camera API)
    NotInstalled,  // the COM class is not registered (or its DLL is gone)
    Outdated,      // registered, but the DLL differs from the one next to EZM.exe
    Installed,
};
Installation installation();

// Where a sourceWidth x sourceHeight image lands in a frame of width x height: centred,
// covering the frame (Fill: may reach past its edges) or inside it (Fit).
inline juce::Rectangle<float> placement(int sourceWidth, int sourceHeight, Fit fit, int width, int height)
{
    const juce::RectanglePlacement placement(fit == Fit::Fill ? juce::RectanglePlacement::centred | juce::RectanglePlacement::fillDestination
                                                              : juce::RectanglePlacement::centred);
    return placement.appliedTo(juce::Rectangle<float>(static_cast<float>(sourceWidth), static_cast<float>(sourceHeight)),
                               juce::Rectangle<float>(static_cast<float>(width), static_cast<float>(height)));
}

// Scales `image` into a frame of width x height (black where the image does not reach;
// with `transparent`, as the overlay is rendered: transparent there).
// mirror: flip left-right (a self-view that reads as mirrored, or text on the image).
juce::Image renderFrame(const juce::Image& image, Fit fit, int width, int height, bool mirror = false, bool transparent = false);

} // namespace VirtualCamera

class BrowserVideoServer;
class WebcamCapture;

// The camera as EZM's settings (enabled, the browser pairing) and the active profile
// (CameraProfiles.h: two sources, the image and how it fits, the away image, the overlay, the
// ticker) describe it. Every change of a profile's setting is reported (onProfileChanged),
// and applyProfile switches to another profile as a whole. Writes the frame into the shared memory when it changes and a heartbeat every
// second. An animated GIF plays: its frames are composed and scaled to the camera's size
// on a background thread when the image, fit or mirror changes (the first frame shows
// meanwhile; anim::kMaxFrames bounds the memory), then the timer shows each frame for its
// delay, by the steady clock, looping as the GIF says. While the camera is enabled it also runs the browser video server (on
// 127.0.0.1 only), so that the extension can connect and tell what EZM shows. The away
// image is a second such image, swapped in while the session sees no input (Away.h); the
// timer asks for the idle time once a second (every 100 ms while away); the picture
// crossfades to it and back as for a switch. The overlay is a
// third such image, keyed and drawn over whichever shows, before the ticker's band. With the
// webcam source the chosen device is captured (WebcamCapture.h) while the camera is enabled,
// and released otherwise; its frames show as browser video's do. Switching the source
// crossfades the picture under the overlay and the ticker (CameraTransition.h): the old one
// is kept as it was at the switch and mixed into the new one at the camera's frame rate,
// only while the fade lasts.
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

    // The profile's settings as they are now (without its id and name).
    camprofile::Profile profile() const;
    // Applies all of a profile: the picture crossfades from what shows to its primary source
    // over its transition time (fade false: at once, at start-up, keeping the source that
    // showed), the overlay and the ticker switch at once, the ticker's feed asks the new
    // portal in the background. The old profile's webcam is released at the switch (the fade
    // mixes from its last frame, kept).
    void applyProfile(const camprofile::Profile& profile, bool fade = true);
    // A setting of the profile was changed (not by applyProfile): message thread.
    std::function<void()> onProfileChanged;

    // The profile's two sources: the primary (0: the one a profile starts with) and the
    // optional secondary (1). What is on air (live()) is one of them, or any other source
    // switched to live (the buttons under the preview: an image, the browser, each connected
    // webcam), which never changes the profile. shownSlot: the slot on air (-1: another
    // source; saved in the settings, back to the primary with another profile).
    int shownSlot() const noexcept { return shownSlot_; }
    void showSlot(int slot);
    const camprofile::SourceSpec& live() const noexcept { return live_; }
    // A switch to `source` (crossfading). An image or the browser goes on air at once; a
    // webcam is opened first while the old picture stays on air (live), and the switch fades
    // when its first frame comes; one that cannot be opened (busy, blocked, unplugged, or no
    // picture within webcam::Opening::kTimeoutMs) is given up, the old picture stays and
    // switchError() tells why. The same source again: nothing. (Not with the away image's
    // state: see putOnAir.)
    void showSource(const camprofile::SourceSpec& source);
    // As the buttons under the preview do: off the away image (by hand or automatic: this
    // counts as input) and to `source`, in one fade.
    void putOnAir(const camprofile::SourceSpec& source);
    void takeOffAway(); // (back to the source under it)
    // A webcam being opened for a switch (opening(): its spec and the capture's state).
    bool opening() const noexcept { return opening_.active(); }
    const camprofile::SourceSpec& openingSource() const noexcept { return openingSpec_; }
    juce::String openingStatus() const;
    // Why the last switch to a webcam was given up (empty: it was not, or a while ago), and
    // which device that was.
    const juce::String& switchError() const noexcept { return switchError_; }
    const webcam::Device& switchErrorDevice() const noexcept { return switchErrorDevice_; }
    const camprofile::SourceSpec& slot(int slot) const noexcept { return slots_[slot == 1 ? 1 : 0]; }
    bool hasSecondary() const noexcept { return hasSecondary_; }
    // A slot's source (slot 1: also adds the secondary); fades when it is the one showing.
    // Returns an error when its image cannot be read (nothing changes then).
    juce::String setSlot(int slot, const camprofile::SourceSpec& spec);
    void clearSecondary(); // (the primary shows)

    // The source on air's image (browser video's while no video comes).
    const juce::File& image() const noexcept { return spec().image; }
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
    // How long a portal message shows after it was posted, in hours (0: no limit).
    int tickerHours() const noexcept { return tickerHours_; }
    void setTickerHours(int hours);
    // A message of EZM's own, shown first in every round (empty: none).
    const juce::String& tickerStandard() const noexcept { return tickerStandard_; }
    void setTickerStandard(const juce::String& text);
    ticker::Feed::Snapshot tickerState() const { return tickerFeed_.snapshot(); }
    // Messages the ticker shows, the standard one included (0: the band is hidden).
    int tickerMessages() const noexcept { return tickerTexts_.size(); }

    // The away image (Away.h): shown instead of the image while nobody uses the computer
    // (keyboard, mouse, the control surface) for the timeout; with the image source only.
    // Fit and Mirror apply to it, the overlay and the ticker run on over it. The picture
    // crossfades to it and back over the transition time; input during the fade to it turns
    // the fade around from where it is.
    bool awayOn() const noexcept { return awayDetector_.enabled(); }
    void setAwayOn(bool on);
    const juce::File& awayImage() const noexcept { return away_.file; }
    // An empty file clears it (nothing to show: the image stays). Returns an error when the
    // file cannot be read as an image.
    juce::String setAwayImage(const juce::File& file);
    int awayMinutes() const noexcept { return awayDetector_.timeoutMinutes(); }
    void setAwayMinutes(int minutes);
    // "Show now" (not saved): the away image regardless of input, to check its look.
    bool awayTest() const noexcept { return awayDetector_.test(); }
    void setAwayTest(bool on);
    // The away image by hand (the Away button, Ctrl+0; not saved): with any source, until it
    // is taken off (setManualAway(false), putOnAir, another profile). Fades both ways, as
    // the automatic away does. Only when there is an away image (awayAvailable).
    bool manualAway() const noexcept { return awayDetector_.manual(); }
    void setManualAway(bool on);
    bool awayAvailable() const noexcept { return away_.frame.isValid(); }
    // Away by the rules (whether or not there is an away image), and since when (the last
    // input; in this process's wall-clock time, zero when there was none).
    bool away() const noexcept { return awayDetector_.away(); }
    juce::Time awaySince() const;
    // The away image is what shows (instead of the image).
    bool showingAway() const noexcept { return showingAway_; }
    std::size_t awayAnimationFrames() const noexcept { return away_.frames.size(); }
    // Input EZM sees itself (the control surface's buttons and faders): present at once.
    void noteActivity();

    // The overlay (Overlay.h): a graphic drawn over the webcam's picture (or, without
    // overlayWebcamOnly, over all the camera shows: the images, browser video, the away
    // image too) with its key colour keyed out, under the ticker; it fades in and out with
    // a switch between a source that has it and one that does not; scaled to the frame by its own fit and mirrored with the image. An animated
    // GIF plays as the image does. Each overlay frame is keyed once, when it or the key
    // settings change.
    bool overlayOn() const noexcept { return overlayOn_; }
    void setOverlayOn(bool on);
    bool overlayWebcamOnly() const noexcept { return overlayWebcamOnly_; }
    void setOverlayWebcamOnly(bool only);
    const juce::File& overlayImage() const noexcept { return overlay_.file; }
    // As setAwayImage; an empty file clears it.
    juce::String setOverlayImage(const juce::File& file);
    const overlay::KeySettings& overlayKey() const noexcept { return overlayKey_; }
    // save: also write the settings file (false while a slider is being dragged).
    void setOverlayKey(const overlay::KeySettings& key, bool save = true);
    VirtualCamera::Fit overlayFit() const noexcept { return overlayFit_; }
    void setOverlayFit(VirtualCamera::Fit fit);
    // The overlay at the camera's size before keying (to pick the key colour from) and keyed
    // (premultiplied; null when there is none or all of it is keyed away).
    const juce::Image& overlayFrame() const noexcept { return overlay_.frame; }
    const juce::Image& overlayKeyed() const noexcept { return overlayKeyed_.image; }
    juce::uint64 overlaySerial() const noexcept { return overlaySerial_; } // changes whenever it is keyed
    std::size_t overlayAnimationFrames() const noexcept { return overlay_.frames.size(); }
    // The overlay is drawn over what the camera shows now.
    bool showingOverlay() const noexcept { return overlayOn_ && enabled_ && !overlayKeyed_.empty() && overlayLevel() > 0; }
    // What shows under the overlay and the ticker (null: the idle frame).
    const juce::Image& underlayFrame() const noexcept { return layerFrame(); }

    // The kind of source on air (showSource switches; a cut while the camera is off).
    VirtualCamera::Source source() const noexcept { return sourceKind_; }
    // The fade time for source switches, in milliseconds (0: a cut; transition::kChoicesMs).
    int transitionMs() const noexcept { return transitionMs_; }
    void setTransitionMs(int ms);
    // A switch is fading (or waiting for the new source's first frame).
    bool fading() const noexcept { return fade_.active(); }
    // Browser video: the server's state for the menu ("connected, 30 fps", ...), the code
    // the extension must send, and the port it listens on (127.0.0.1).
    juce::String browserStatus() const;
    bool browserConnected() const; // a paired extension is connected
    bool browserSending() const;   // and sends video (also while another source shows)
    const juce::String& pairingCode() const noexcept { return pairingCode_; }
    void newPairingCode();
    int browserPort() const noexcept { return browserPort_; }

    // The webcam on air (Webcam.h): the device (a profile's: saved by link and name, found
    // again on another USB port) and format (webcam::describe; empty: Auto). A new format is
    // also saved in the profile's sources that name that device.
    const webcam::Device& webcamDevice() const noexcept { return spec().webcam; }
    const juce::String& webcamFormat() const noexcept { return spec().webcamFormat; }
    void setWebcamFormat(const juce::String& format);
    // The format a switch to `device` captures in: a profile source's for that device, else Auto.
    juce::String formatFor(const webcam::Device& device) const;
    // The webcams' numbers for the buttons (webcam::Numbers; saved), given to each listed one.
    const webcam::Numbers& webcamNumbers() const noexcept { return webcamNumbers_; }
    // The list of webcams changed (one plugged in or out, a first list): message thread.
    std::function<void()> onWebcamsChanged;
    // The capture's state ("1280x720 30 fps MJPG, 30 fps", "Webcam disconnected", ...),
    // with the device's formats once it was opened.
    juce::String webcamStatus() const;
    // The devices to choose from, as last listed (empty until a list came: webcamsListed),
    // and a fresh list asked for in the background, for the next call. Never waits: listing
    // (MFEnumDeviceSources) can block for seconds when Windows' camera stack is busy or
    // stuck, and froze EZM's window for as long when it was done here (webcam::Listing).
    std::vector<webcam::Device> webcamDevices();
    // The devices as last listed, without asking for a fresh list.
    const std::vector<webcam::Device>& listedWebcams() const noexcept { return webcamDevices_; }
    bool webcamsListed() const noexcept { return webcamListing_.received(); }
    // Lists the devices on a thread of its own (unless one is at it, or just did); the list
    // is taken over on the message thread when it comes. While the camera is on, Windows
    // tells when a camera is plugged in or out (WebcamCapture::watchDevices), and the list is
    // asked for again then (soon after, when one was just asked for).
    void listWebcamsInBackground();
    WebcamCapture& webcamCapture() noexcept { return *webcam_; }
    const WebcamCapture& webcamCapture() const noexcept { return *webcam_; }

    // The timer's work, now (it runs by itself on the message thread; tests call it).
    void poll() { timerCallback(); }

    // One line for the menu: "On", "Off", "Not installed", ...
    juce::String describe() const;

    // What the camera shows now, for EZM's preview (message thread): the 1280x720 frame
    // (null: the idle frame), a serial that changes with it, whether it is a browser or
    // webcam frame, and the browser frames received in the last second.
    const juce::Image& shownFrame() const noexcept { return composedShowing_ ? composed_ : layerFrame(); }
    juce::uint64 shownSerial() const noexcept { return shownSerial_; }
    // An image is loaded (else the idle frame shows, without browser video).
    bool hasImageFrame() const noexcept { return image_.frame.isValid(); }

    bool showingBrowserVideo() const noexcept { return showingVideo_ && sourceKind_ == VirtualCamera::Source::Browser; }
    bool showingWebcam() const noexcept { return showingVideo_ && sourceKind_ == VirtualCamera::Source::Webcam; }
    // The animated GIF's frame count (0: a still image, or its frames are still loading).
    std::size_t animationFrames() const noexcept { return image_.frames.size(); }
    double browserFps() const;

private:
    // A chosen image (the image, the away image): the file, as loaded, at the camera's size,
    // and an animated GIF's frames and when each shows.
    struct Picture
    {
        juce::File file;
        juce::Image source; // the loaded image
        juce::Image frame;  // as the camera shows it (null: none)
        std::vector<juce::Image> frames;
        anim::Timeline timeline;
        std::chrono::steady_clock::time_point start; // when it began to play
        std::size_t index = 0;                       // the frame in `frame`
        std::shared_ptr<std::atomic<bool>> cancel;   // the loading job's; set when it is no longer wanted
    };

    void timerCallback() override;
    void rebuildFrame();
    void publish();
    bool openSection();
    void closeSection();
    void updateBrowserServer();
    void updateWebcam();
    void pollVideo();
    void shownChanged();
    static juce::Image loadImage(const juce::File& file);
    juce::Image sourceImage(const juce::File& file); // loadImage, of the last few files read once
    void setPictureFile(Picture& picture, const juce::File& file);
    const camprofile::SourceSpec& spec() const noexcept { return live_; }
    int slotOf(const camprofile::SourceSpec& source) const noexcept; // the profile's slot that is `source` (-1: none)
    // tick: run the timer's work at once (not from the timer itself).
    bool useSpec(const camprofile::SourceSpec& before, bool fade, bool tick = true); // false: nothing to switch
    void pollOpening();
    void cancelOpening();
    void updateDeviceWatch();
    void webcamsArrived(std::vector<webcam::Device> devices);
    void profileChanged();
    void renderPicture(Picture& picture);
    void pictureChanged(Picture& picture, bool playing = false); // playing: a GIF moved to its next frame
    void rekeyOverlay(bool inBackground = false);
    void setOverlayKeyed(overlay::Keyed keyed);
    void loadAnimation(Picture& picture);
    void stopAnimation(Picture& picture);
    bool advanceAnimation(Picture& picture); // whether it moved to another frame
    bool shows(const Picture& picture) const noexcept;
    void updateAway(bool poll, bool fade = true);
    bool awayWanted() const noexcept { return awayDetector_.enabled() || awayDetector_.test() || awayDetector_.manual(); }
    const juce::Image& baseFrame() const noexcept
    {
        return showingAway_                                       ? away_.frame
               : showingVideo_                                    ? videoFrame_
               : sourceKind_ == VirtualCamera::Source::Webcam     ? noFrame_ // the idle frame, never the image
                                                                  : image_.frame;
    }
    // The picture under the overlay and the ticker: the source's, or while a switch fades the
    // old picture (until the mix begins) or the mix.
    const juce::Image& layerFrame() const noexcept
    {
        return !fade_.active() ? baseFrame() : fade_.showsOldOnly() ? fadeFrom_ : fadeMix_;
    }
    // How much of the overlay the picture gets (0..overlay::kFull): by the source, in a fade
    // from the old picture's to the new one's as the mix goes.
    int overlayTarget() const noexcept { return !overlayWebcamOnly_ || (showingWebcam() && !showingAway_) ? overlay::kFull : 0; }
    int overlayLevel() const noexcept
    {
        if (!fade_.active()) return overlayTarget();
        if (fade_.showsOldOnly()) return fadeFromOverlay_;
        return fadeFromOverlay_ + (overlayTarget() - fadeFromOverlay_) * fade_.weight() / transition::kOne;
    }
    const juce::Image& idleFrame();
    bool fadeTargetReady() const noexcept;
    void beginFade();
    void updateFade();
    void endFade();
    void configureTicker();
    void updateTicker();
    void hideTicker();
    void updateComposition();
    void compose(bool whole, bool withOverlay);
    void runInBackground(std::function<juce::String()> work, std::function<void(const juce::String&)> done);

    juce::PropertiesFile& settings_;
    bool enabled_ = false;
    bool busy_ = false;
    juce::String lastError_;
    VirtualCamera::Fit fit_ = VirtualCamera::Fit::Fill;
    bool mirror_ = false;
    Picture image_;       // its frame null: the idle frame
    bool dirty_ = true;   // what the camera shows changed, not published yet
    juce::uint64 shownSerial_ = 1;
    juce::uint32 lastHeartbeat_ = 0;

    // Away: the image, the state, and when the session's idle time was last asked.
    Picture away_;
    away::Detector awayDetector_;
    bool showingAway_ = false; // away_.frame rather than the image or video
    juce::uint32 awayLastPoll_ = 0;

    // Overlay: the picture (its frames rendered with a transparent background), the key and
    // its tables, and the current frame keyed.
    Picture overlay_;
    bool overlayOn_ = false;
    bool overlayWebcamOnly_ = true;
    VirtualCamera::Fit overlayFit_ = VirtualCamera::Fit::Fit;
    overlay::KeySettings overlayKey_;
    std::shared_ptr<const overlay::Keyer> overlayKeyer_;
    juce::uint64 overlayGeneration_ = 0;                // each keying asked for
    std::shared_ptr<std::atomic<juce::uint64>> overlayLatest_ = std::make_shared<std::atomic<juce::uint64>>(0); // the one wanted
    overlay::Keyed overlayKeyed_;
    juce::uint64 overlaySerial_ = 0;

    // Animated GIFs are composed and scaled here.
    juce::ThreadPool animLoader_{ juce::ThreadPoolOptions{}.withThreadName("EZM Camera GIF").withNumberOfThreads(1).withDesiredThreadPriority(
        juce::Thread::Priority::low) };
    // A playing GIF overlay's frames are keyed here (rekeyOverlay).
    juce::ThreadPool overlayKeying_{ juce::ThreadPoolOptions{}.withThreadName("EZM Camera overlay").withNumberOfThreads(1) };

    // The sources (the image's file is the one showing's), the one showing and its kind.
    camprofile::SourceSpec slots_[2];
    bool hasSecondary_ = false;
    int shownSlot_ = 0; // (-1: live_ is none of them)
    camprofile::SourceSpec live_;
    VirtualCamera::Source sourceKind_ = VirtualCamera::Source::Image;
    bool applying_ = false; // applyProfile: no onProfileChanged
    struct CachedImage
    {
        juce::File file;
        juce::Time modified;
        juce::Image image;
    };
    static constexpr std::size_t kImageCacheSize = 3;
    std::vector<CachedImage> imageCache_;
    juce::String pairingCode_;
    int browserPort_ = 0;
    std::unique_ptr<BrowserVideoServer> browser_;
    juce::uint64 browserSerial_ = 0;
    juce::Image videoFrame_;        // the latest browser or webcam frame, as the camera shows it
    bool showingVideo_ = false;     // videoFrame_ rather than the image
    const juce::Image noFrame_;

    // Webcam: the capture, and what it was started with.
    std::unique_ptr<WebcamCapture> webcam_;
    juce::String webcamStarted_; // (empty: not started)
    juce::uint64 webcamSerial_ = 0;
    std::vector<webcam::Device> webcamDevices_; // as last listed
    webcam::Listing webcamListing_;
    webcam::Numbers webcamNumbers_;
    std::shared_ptr<void> deviceWatch_; // (while on)
    juce::uint32 webcamRecheckAt_ = 0;  // (ms counter; 0: none)
    std::shared_ptr<std::atomic<bool>> devicesChanged_ = std::make_shared<std::atomic<bool>>(false); // list again when due
    // A webcam being opened for a switch: its own capture (the one on air goes on meanwhile),
    // the source, the slot it is (-1: none), the frames taken; and a switch given up.
    std::unique_ptr<WebcamCapture> webcamNext_;
    webcam::Opening opening_;
    camprofile::SourceSpec openingSpec_;
    int openingSlot_ = -1;
    juce::uint64 openingSerial_ = 0;
    juce::String switchError_;
    webcam::Device switchErrorDevice_;
    juce::uint32 switchErrorAt_ = 0;

    // Ticker: the settings, the portal's feed, the strips of text (by id: the current one
    // and those still on the track); and the frame with the overlay and the band drawn over it.
    bool tickerOn_ = false;
    juce::String tickerPortal_, tickerToken_, tickerStandard_;
    ticker::Speed tickerSpeed_ = ticker::Speed::Normal;
    int tickerHours_ = ticker::kDefaultMaxAgeHours;
    ticker::Feed tickerFeed_;
    juce::uint64 tickerFeedSerial_ = 0;
    juce::uint32 tickerLastCheck_ = 0;    // when expiry was last looked at (ms counter; 0: look now)
    juce::StringArray tickerTexts_;       // what the current strip says
    juce::uint64 tickerStripId_ = 0;      // the current strip (0: none)
    juce::uint64 tickerStripCounter_ = 0;
    std::map<juce::uint64, juce::Image> tickerStrips_;
    ticker::Track tickerTrack_;
    ticker::Scroll tickerScroll_;
    bool bandShowing_ = false;            // the band is drawn (there are messages)
    bool composedShowing_ = false;        // composed_ is what shows
    bool composedBand_ = false;           // composed_ has the band
    juce::Image composed_, idleFrame_;
    juce::uint64 baseSerial_ = 0, composedBase_ = 0; // the base frame's serial (the overlay's changes included), and the one composed_ was made from
    juce::uint32 lastCompose_ = 0;

    // Transition: the fade time, the timeline (its weight is the mix's: it moves only when the
    // mix is made), the old picture kept at the switch and the mix (camera-sized, made for a
    // fade and reused through it), when the mix was last made (ms counter), and until when a
    // new video source's late first frame still fades in (0: none expected).
    int transitionMs_ = transition::kDefaultMs;
    transition::Fade fade_;
    juce::Image fadeFrom_, fadeMix_;
    int fadeFromOverlay_ = 0; // the overlay's level over the old picture
    juce::uint32 fadeMixAt_ = 0;
    juce::uint32 fadeLateUntil_ = 0;

    struct Section;
    std::unique_ptr<Section> section_;

    JUCE_DECLARE_WEAK_REFERENCEABLE(CameraOutput)
};
