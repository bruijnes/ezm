// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#pragma once

// What EZM Camera shows and how a picture fills its frame (VirtualCamera.h; the profiles,
// CameraProfiles.h).
namespace VirtualCamera {

enum class Source
{
    Image,   // the chosen image
    Browser, // a <video> the browser extension sends (the image while none arrives)
    Webcam,  // a video capture device (Webcam.h; the idle frame while none arrives)
};

enum class Fit
{
    Fill, // cover the whole frame, cropping the image's edges
    Fit,  // show the whole image, with black bars (letterbox)
};

} // namespace VirtualCamera
