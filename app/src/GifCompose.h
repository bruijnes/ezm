// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

// The pure parts of animated GIFs (AnimatedImage.h), without Windows or JUCE: composing
// GIF frames onto a canvas as the GIF's disposal methods say, the playback timeline
// (which frame shows after how long, with the loop count), and thinning a long animation
// down to a frame budget.
namespace anim {

// What happens to a frame's area before the next frame is drawn (GIF Graphic Control
// Extension, "disposal method").
enum class Disposal
{
    Keep,       // 0 (unspecified) and 1 (do not dispose): the next frame draws over it
    Background, // 2: the area becomes transparent (browsers do the same: not the GIF's background colour)
    Previous,   // 3: the area goes back to what it was before the frame was drawn
};

// The GIF's disposal code (0..7) as above; 4..7 are reserved and treated as Keep.
Disposal disposalFromCode(int code) noexcept;

// A frame's delay in milliseconds from the GIF's hundredths of a second. 0 and 1 are
// shown for 100 ms, as browsers do (many GIFs say 0 and expect that).
int delayMs(int centiseconds) noexcept;

// How many times the animation plays (0: forever) from the NETSCAPE2.0 loop count.
// No extension: forever (a camera image should keep moving; browsers would play once).
// 0: forever. N: the first play plus N repeats, as browsers do.
int playsFromLoopCount(bool present, int loopCount) noexcept;

struct Rect
{
    int x = 0, y = 0, w = 0, h = 0;
};

// The logical screen the frames are drawn onto. Pixels are premultiplied BGRA in memory,
// i.e. 0xAARRGGBB as a little-endian std::uint32_t (JUCE's PixelARGB and WIC's
// 32bppPBGRA); it starts fully transparent.
class Canvas
{
public:
    Canvas(int width, int height);

    int width() const noexcept { return width_; }
    int height() const noexcept { return height_; }
    const std::uint32_t* pixels() const noexcept { return pixels_.data(); }
    std::uint32_t at(int x, int y) const noexcept { return pixels_[static_cast<std::size_t>(y) * static_cast<std::size_t>(width_) + static_cast<std::size_t>(x)]; }

    // Disposes of the previous frame's area as its disposal said, then draws a frame of
    // rect.w x rect.h pixels (`stride` pixels from one row to the next) at rect.x, rect.y:
    // transparent pixels leave the canvas as it is, opaque ones replace it (partial alpha
    // blends over it). `disposal` applies before the frame after this one. What lies
    // outside the canvas is dropped.
    void draw(const std::uint32_t* framePixels, int stride, Rect rect, Disposal disposal);

private:
    int width_, height_;
    std::vector<std::uint32_t> pixels_;
    std::vector<std::uint32_t> saved_; // the area under the last frame before it was drawn (Previous)
    Rect last_;                        // the last frame's area, clipped to the canvas
    Disposal lastDisposal_ = Disposal::Keep;
};

// When each frame shows.
class Timeline
{
public:
    Timeline() = default;
    // durationsMs: each frame's time on screen (> 0); plays: 0 = forever.
    Timeline(std::vector<int> durationsMs, int plays);

    std::size_t size() const noexcept { return durations_.size(); }
    int plays() const noexcept { return plays_; }
    const std::vector<int>& durationsMs() const noexcept { return durations_; }
    std::int64_t lengthMs() const noexcept { return ends_.empty() ? 0 : ends_.back(); } // one play

    // The frame showing `elapsedMs` after the start. After the last play the last frame
    // stays. Negative times show the first frame.
    std::size_t frameAt(std::int64_t elapsedMs) const noexcept;

private:
    std::vector<int> durations_;
    std::vector<std::int64_t> ends_; // when each frame ends within one play
    int plays_ = 0;
};

// Keeps at most maxFrames (>= 2) of the frames by merging runs of short frames: each
// kept frame shows the first frame of its run for the run's total time, so one play
// lasts as long as before (just with a lower frame rate). Frames longer than the average
// kept frame stay as they are. Returns the kept source indices and their durations.
struct Thinned
{
    std::vector<std::size_t> sourceIndex;
    std::vector<int> durationsMs;
};
Thinned thinOut(const std::vector<int>& durationsMs, std::size_t maxFrames);

} // namespace anim
