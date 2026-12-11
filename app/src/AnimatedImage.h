// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#pragma once

#include "GifCompose.h"

#include <juce_graphics/juce_graphics.h>

#include <atomic>
#include <cstddef>
#include <functional>
#include <vector>

// Animated GIFs for EZM Camera's image source: loadAnimation reads the frames and their
// metadata with Windows Imaging Component and composes them (GifCompose.h).
namespace anim {

// Decoding: Windows only (WIC); elsewhere loadAnimation finds nothing.

// The limits of what is animated. Frames are kept at the camera's size (1280x720 BGRA,
// 3.7 MB each), so the frame budget bounds memory: 100 frames = 369 MB at most. Longer
// GIFs are thinned (thinOut). Canvases larger than kMaxCanvasPixels (or kMaxCanvasSide
// on a side) and GIFs with more than kMaxSourceFrames are shown as a still image (the
// first frame), so that a huge file cannot hold the decoder for minutes.
inline constexpr std::size_t kMaxFrames = 100;
inline constexpr int kMaxCanvasSide = 4096;
inline constexpr std::int64_t kMaxCanvasPixels = 3840 * 2160;
inline constexpr std::size_t kMaxSourceFrames = 5000;

struct Animation
{
    std::vector<juce::Image> frames; // as `render` made them
    Timeline timeline;               // one entry per frame
    int canvasWidth = 0, canvasHeight = 0;
    std::size_t sourceFrames = 0;    // in the GIF (more than frames.size() when thinned)
};

// Whether the file starts like a GIF ("GIF87a" / "GIF89a").
bool looksLikeGif(const juce::File& file);

// Decodes an animated GIF and composes its frames; each kept frame's canvas (an ARGB
// software image, transparent where nothing was drawn) goes through `render` (e.g. scale
// to the camera's size) and the result is kept. Returns false for a GIF with a single
// frame, a file that is not a GIF, an error, a GIF over the limits above, or when
// `cancel` became true. Any thread (it initialises COM for itself on Windows).
bool loadAnimation(const juce::File& file, std::size_t maxFrames, const std::function<juce::Image(const juce::Image&)>& render,
                   const std::atomic<bool>& cancel, Animation& out);

} // namespace anim
