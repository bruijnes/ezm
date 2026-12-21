// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#pragma once

#include "VirtualCamera.h"
#include "Webcam.h"

#include <juce_graphics/juce_graphics.h>

#include <functional>
#include <memory>
#include <vector>

// Captures a webcam for EZM Camera (Webcam.h), with Media Foundation: a source reader in
// asynchronous mode, one ReadSample always pending, so that the device never queues frames;
// its callback keeps only the newest sample, and a thread of EZM's own converts that into
// a 1280x720 frame (fitted and mirrored as the camera is set up), into one of a few reused
// images. CameraOutput picks the frames up on the message thread, as it does browser video.
// Nothing here touches the audio thread.
//
// While started, the thread keeps trying: when the device is not there (unplugged), busy
// (another app holds it exclusively) or blocked (Windows' camera privacy setting), it says
// so in status() and tries again every few seconds; a device that stops sending frames
// is opened afresh. stop() releases the device. Windows only; elsewhere it never opens one.
class WebcamCapture
{
public:
    WebcamCapture();
    ~WebcamCapture();

    // The video capture devices EZM may use (not EZM Camera). Blocks the calling thread for
    // as long as MFEnumDeviceSources takes: a moment, or seconds when the camera stack is
    // busy or stuck. Background threads only (CameraOutput::listWebcamsInBackground), never
    // the message thread.
    static std::vector<webcam::Device> devices();

    // Calls `changed` (on a thread of Windows', any time until the returned handle is let go)
    // when a video capture device is plugged in or out, so that the list can be asked for
    // again then rather than polled. Asks nothing of the camera stack itself. Elsewhere: null.
    static std::shared_ptr<void> watchDevices(std::function<void()> changed);

    // Captures `device` (found again by link or name, Webcam.h) in `format` (webcam::describe;
    // empty: Auto). Again with other arguments: the device is opened afresh. Message thread.
    void start(const webcam::Device& device, const juce::String& format);
    void stop();
    bool running() const noexcept;

    // How frames become camera frames (from the next frame on). Any thread.
    void setRender(VirtualCamera::Fit fit, bool mirror);

    // The newest camera frame when it is newer than `serial` (which is then updated).
    bool takeFrame(juce::Image& frame, juce::uint64& serial) const;
    // Milliseconds since the last frame (a large number when there was none since start).
    juce::uint32 msSinceLastFrame() const noexcept;

    enum class State
    {
        Off,
        Opening,
        Running,
        Disconnected, // not in Windows' list (unplugged)
        Busy,         // another app has it
        Blocked,      // Windows' camera privacy setting
        Failed,       // something else (message)
    };
    struct Status
    {
        State state = State::Off;
        juce::String name;                   // the device
        webcam::Format format;               // what it sends (Running)
        std::vector<webcam::Format> formats; // its native formats (once opened)
        double fps = 0;                      // frames in the last second or so
        juce::String message;                // for the menu and the preview
    };
    Status status() const;
    // One line for the menu: "1280x720 30 fps MJPG, 30 fps", "disconnected", ...
    juce::String describe() const;

private:
    struct Impl;
    std::shared_ptr<Impl> impl_;
};
