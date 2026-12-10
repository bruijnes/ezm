// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#pragma once

#include "VirtualCamera.h"

#include <juce_core/juce_core.h>
#include <juce_graphics/juce_graphics.h>

#include <memory>

// "Browser video" for EZM Camera: EZM's browser extension (browser-extension/) sends the
// frames of a <video> the person picked in Chrome or Edge as JPEGs over a WebSocket to
// 127.0.0.1 (ezm/WebSocket.h has the protocol). This is EZM's end: a localhost-only
// server for one browser at a time, which accepts only an extension origin that knows the
// pairing code shown in EZM's Camera menu, and a decoder that turns the latest JPEG into a
// camera frame (scaled, fitted and mirrored as the camera is set up).
//
// Two background threads: the network one (sockets, never blocks on decoding: a frame
// that arrives while the previous one is still being decoded replaces it) and the decoder.
// Neither touches the audio thread; CameraOutput picks the finished frames up on the
// message thread.
class BrowserVideoServer
{
public:
    BrowserVideoServer();
    ~BrowserVideoServer();

    // Listens on 127.0.0.1:port (again, if the port changed). Any thread.
    void start(int port);
    void stop();
    bool running() const noexcept;

    void setPairingCode(const juce::String& code);
    // How received frames become camera frames.
    void setRender(VirtualCamera::Fit fit, bool mirror);
    // What the extension is told about EZM Camera (so it can explain why nothing shows).
    void setCameraState(bool browserSource, bool cameraOn);

    // The newest camera frame (ezm::camera::kWidth x kHeight) when it is newer than
    // `serial` (which is then updated).
    bool takeFrame(juce::Image& frame, juce::uint64& serial) const;
    // Milliseconds since the last frame arrived (a large number when none did).
    juce::uint32 msSinceLastFrame() const noexcept;

    struct Status
    {
        bool listening = false;
        juce::String error;      // e.g. the port is in use
        bool connected = false;  // a paired extension is connected
        double fps = 0;          // frames received in the last second or so
        juce::String lastRefusal; // why the last connection was refused, if one was
    };
    Status status() const;
    // One line for the menu: "connected, 30 fps", "waiting for the browser extension", ...
    juce::String describe() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
