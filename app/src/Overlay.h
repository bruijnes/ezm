// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#pragma once

#include <juce_graphics/juce_graphics.h>

#include <array>
#include <cstdint>
#include <vector>

// EZM Camera's overlay: a graphic (a frame, a lower third, a logo) on a green, blue or
// magenta background, drawn over the camera's image with that background keyed out.
//
// The keyer is the one OBS's chroma key filter uses: a pixel's distance to the key colour
// in the CbCr plane (BT.709), minus the similarity, over the smoothness gives its alpha
// (soft edges); within the spill range above that, the colour is desaturated towards its
// luma, which takes the key colour's tint off edges and reflections. An overlay that
// already has transparency (PNG, GIF) keeps it: the key multiplies it.
//
// CameraOutput (VirtualCamera.h) keys each overlay frame once (at the camera's size, after
// scaling and mirroring), when it or the settings change, into a premultiplied image with
// the runs of pixels that are not transparent; every camera frame then only blends those
// runs over the image (opaque runs are copied).
namespace overlay {

struct KeySettings
{
    bool keyed = true;                 // false: no keying, only the image's own transparency
    juce::Colour colour{ 0xff00ff00 }; // the key colour (its alpha is ignored)
    float similarity = 0.30f;          // 0..1: distances up to this are fully transparent
    float smoothness = 0.08f;          // 0..1: the soft edge above the similarity
    float spill = 0.10f;               // 0..1: how far above the similarity the key's tint is removed
    float opacity = 1.0f;              // 0..1: the whole overlay
};

inline const juce::Colour kGreen{ 0xff00ff00 }, kBlue{ 0xff0000ff }, kMagenta{ 0xffff00ff };

// The keyer for one set of settings: a table over the CbCr plane (256 x 256) of the mask
// and the spill, so that a pixel costs two dot products and a lookup.
class Keyer
{
public:
    explicit Keyer(const KeySettings& settings);

    // A pixel as JUCE keeps it (premultiplied 0xAARRGGBB) keyed: premultiplied again.
    std::uint32_t key(std::uint32_t premultiplied) const noexcept;

    // The mask (0: transparent .. 255: opaque) and the spill amount (0: fully desaturated
    // .. 255: unchanged) for an unpremultiplied colour.
    std::uint8_t mask(int r, int g, int b) const noexcept { return mask_[index(r, g, b)]; }
    std::uint8_t spillAmount(int r, int g, int b) const noexcept { return spill_[index(r, g, b)]; }

private:
    static std::size_t index(int r, int g, int b) noexcept;

    std::array<std::uint8_t, 256 * 256> mask_{}, spill_{};
    int opacity_ = 255;
};

// A run of non-transparent pixels in one row of a keyed image.
struct Run
{
    int y = 0, x = 0, length = 0;
    bool opaque = false; // every pixel's alpha is 255: copied, not blended
};

struct Keyed
{
    juce::Image image;     // premultiplied ARGB (null: nothing to draw)
    std::vector<Run> runs; // by row, left to right
    std::vector<std::size_t> rowStart; // runs of row y: [rowStart[y], rowStart[y + 1])

    bool empty() const noexcept { return runs.empty(); }
};

// Keys an ARGB image (another format is converted first). A result without runs (all
// keyed away) has a null image.
Keyed key(const juce::Image& source, const KeySettings& settings);
Keyed key(const juce::Image& source, const Keyer& keyer); // (frame after frame: the table made once)

// Draws the keyed overlay over rows [top, bottom) of `frame` (ARGB, the overlay's size;
// opaque, as camera frames are). level: how much of it, 0 (nothing) .. kFull, for a fade.
inline constexpr int kFull = 256;
void blend(juce::Image& frame, const Keyed& overlay, int top, int bottom, int level = kFull);

// The key colour as stored in the settings ("00ff00") and back (anything else: green).
juce::String colourToString(juce::Colour colour);
juce::Colour colourFromString(const juce::String& text);

} // namespace overlay
