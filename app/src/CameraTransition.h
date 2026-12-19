// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#pragma once

#include <cstddef>
#include <cstdint>

// EZM Camera's transition between sources (CameraOutput::setSource): the picture under the
// overlay and the ticker crossfades from the old source to the new one. The old source's
// picture is frozen at the switch (its last frame); the new one plays. A new source that has
// no frame yet (browser video, a webcam opening) is waited for briefly, then the fade goes to
// whatever it shows (its fallback: the image or the idle frame). A switch during a fade
// starts a new one from the picture as it is then. This is the part without the camera: the
// timeline and the blend.
namespace transition {

// The fade times the Camera menu offers, in milliseconds (0: a cut).
inline constexpr int kChoicesMs[] = { 0, 250, 500, 1000 };
inline constexpr int kDefaultMs = 500;
inline constexpr int kMaxMs = 5000;
// How long a new source's first frame is waited for before the fade starts anyway.
inline constexpr int kFirstFrameWaitMs = 300;
// The new picture's weight at the end of a fade (blend).
inline constexpr int kOne = 256;

// A saved fade time, made sane (0..kMaxMs).
int sanitize(int ms) noexcept;

// out = a + (b - a) * weight / 256, per byte of `pixels` 32-bit pixels (weight 0: a exactly,
// kOne: b exactly; rounded down in between). A mix of two premultiplied pixels is a valid
// premultiplied pixel. `out` may be `a` or `b`. SSE2 where there is SSE2 (x64), else 32-bit
// words two channels at a time; both give the same bytes.
void blend(const std::uint32_t* a, const std::uint32_t* b, std::uint32_t* out, std::size_t pixels, int weight) noexcept;
// The portable version (tests compare the two).
void blendScalar(const std::uint32_t* a, const std::uint32_t* b, std::uint32_t* out, std::size_t pixels, int weight) noexcept;

// The fade's timeline (milliseconds on any steady clock).
class Fade
{
public:
    enum class Phase
    {
        Idle,    // no fade: the source shows as it is
        Waiting, // the old picture holds while the new source's first frame is awaited
        Fading,  // the old picture mixes into the new
    };
    // What the new fade starts from, for the caller to keep as the old picture.
    enum class From
    {
        Shown, // the source's own picture (there was no fade)
        Held,  // the old picture already kept (the earlier fade had not begun to mix)
        Mix,   // the earlier fade's mix as it is now
    };

    // A switch at `nowMs`, fading over durationMs (0 or less: a cut, nothing to do, Idle).
    // targetReady: the new source has its picture already (the fade begins now; else Waiting).
    From start(std::int64_t nowMs, int durationMs, bool targetReady) noexcept;
    // The new source's first frame came while Waiting: the fade begins now.
    void targetReady(std::int64_t nowMs) noexcept;
    // Moves to nowMs; returns the new picture's weight (0..kOne; kOne once over, then Idle).
    int update(std::int64_t nowMs) noexcept;
    void cancel() noexcept;

    Phase phase() const noexcept { return phase_; }
    bool active() const noexcept { return phase_ != Phase::Idle; }
    int weight() const noexcept { return weight_; } // as of the last update
    // A Waiting or Fading fade that has not begun to mix shows only the old picture.
    bool showsOldOnly() const noexcept { return active() && weight_ == 0; }

private:
    Phase phase_ = Phase::Idle;
    int durationMs_ = 0;
    std::int64_t since_ = 0; // Waiting: when the wait began; Fading: when the mix began
    int weight_ = kOne;
};

} // namespace transition
