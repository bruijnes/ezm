// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#include "Test.h"

#include "ezm/CameraFrame.h"

#include <cstdlib>
#include <cstring>
#include <memory>
#include <vector>

using namespace ezm::camera;

namespace {

constexpr std::uint64_t kSecond = 10'000'000;

struct Section
{
    // Zeroed, as a fresh Windows section is.
    std::unique_ptr<std::uint8_t[]> bytes{ new std::uint8_t[kSectionBytes]() };
    void* data() { return bytes.get(); }
};

std::vector<std::uint8_t> solidFrame(std::uint8_t b, std::uint8_t g, std::uint8_t r)
{
    std::vector<std::uint8_t> f(kFrameBytes);
    for (std::size_t i = 0; i < f.size(); i += 4) {
        f[i] = b;
        f[i + 1] = g;
        f[i + 2] = r;
        f[i + 3] = 255;
    }
    return f;
}

} // namespace

TEST_CASE("camera: no section, or a section EZM never wrote, is idle")
{
    FrameReader reader;
    auto p = reader.poll(nullptr, 100 * kSecond);
    CHECK(!p.live);
    CHECK(p.changed); // first poll: draw the idle frame
    p = reader.poll(nullptr, 101 * kSecond);
    CHECK(!p.live && !p.changed);

    Section s;
    p = reader.poll(s.data(), 102 * kSecond);
    CHECK(!p.live && !p.changed);
}

TEST_CASE("camera: a written frame is read once, then unchanged")
{
    Section s;
    FrameWriter writer(s.data());
    FrameReader reader;
    const auto red = solidFrame(0, 0, 255);
    writer.write(red.data(), kStride, 100 * kSecond);
    auto p = reader.poll(s.data(), 100 * kSecond);
    CHECK(p.live && p.changed);
    CHECK(reader.frame() == red);
    p = reader.poll(s.data(), 101 * kSecond);
    CHECK(p.live && !p.changed);

    const auto blue = solidFrame(255, 0, 0);
    writer.write(blue.data(), kStride, 101 * kSecond);
    p = reader.poll(s.data(), 101 * kSecond);
    CHECK(p.live && p.changed);
    CHECK(reader.frame() == blue);
}

TEST_CASE("camera: a source stride wider than the frame is honoured")
{
    Section s;
    FrameWriter writer(s.data());
    const std::size_t stride = kStride + 64;
    std::vector<std::uint8_t> src(stride * kHeight, 7);
    for (std::uint32_t row = 0; row < kHeight; ++row) src[row * stride] = static_cast<std::uint8_t>(row);
    writer.write(src.data(), stride, kSecond);
    FrameReader reader;
    CHECK(reader.poll(s.data(), kSecond).live);
    CHECK(reader.frame()[100 * kStride] == 100);
    CHECK(reader.frame()[100 * kStride + 4] == 7);
}

TEST_CASE("camera: without a heartbeat the camera goes idle, and comes back")
{
    Section s;
    FrameWriter writer(s.data());
    FrameReader reader;
    const auto grey = solidFrame(90, 90, 90);
    writer.write(grey.data(), kStride, 100 * kSecond);
    CHECK(reader.poll(s.data(), 100 * kSecond).live);
    CHECK(reader.poll(s.data(), 102 * kSecond).live);
    auto p = reader.poll(s.data(), 104 * kSecond); // 4 s without a heartbeat
    CHECK(!p.live && p.changed);
    writer.heartbeat(105 * kSecond, 42);
    p = reader.poll(s.data(), 105 * kSecond);
    CHECK(p.live && p.changed);
    CHECK(reader.frame() == grey);
    CHECK(static_cast<const SharedHeader*>(s.data())->writerProcess.load() == 42u);
}

TEST_CASE("camera: clear shows the idle frame")
{
    Section s;
    FrameWriter writer(s.data());
    FrameReader reader;
    const auto grey = solidFrame(90, 90, 90);
    writer.write(grey.data(), kStride, 100 * kSecond);
    CHECK(reader.poll(s.data(), 100 * kSecond).live);
    writer.clear(100 * kSecond);
    auto p = reader.poll(s.data(), 100 * kSecond);
    CHECK(!p.live && p.changed);
    p = reader.poll(s.data(), 101 * kSecond);
    CHECK(!p.live && !p.changed);
}

TEST_CASE("camera: a frame being written (odd sequence) is not taken")
{
    Section s;
    FrameWriter writer(s.data());
    FrameReader reader;
    const auto grey = solidFrame(90, 90, 90);
    writer.write(grey.data(), kStride, 100 * kSecond);
    CHECK(reader.poll(s.data(), 100 * kSecond).live);
    auto* header = static_cast<SharedHeader*>(s.data());
    header->sequence.store(header->sequence.load() + 1); // EZM is writing
    std::memset(static_cast<std::uint8_t*>(s.data()) + kFrameOffset, 0, 16);
    auto p = reader.poll(s.data(), 100 * kSecond);
    CHECK(p.live && !p.changed);
    CHECK(reader.frame() == grey);
}

TEST_CASE("camera: a different layout version is ignored")
{
    Section s;
    FrameWriter writer(s.data());
    const auto grey = solidFrame(90, 90, 90);
    writer.write(grey.data(), kStride, 100 * kSecond);
    static_cast<SharedHeader*>(s.data())->version = kVersion + 1;
    FrameReader reader;
    CHECK(!reader.poll(s.data(), 100 * kSecond).live);
}

TEST_CASE("camera: BT.709 NV12 round trip keeps colours")
{
    constexpr int w = 64, h = 32;
    const std::uint8_t colours[][3] = { { 0, 0, 0 },     { 255, 255, 255 }, { 255, 0, 0 },  { 0, 255, 0 },
                                        { 0, 0, 255 },   { 28, 31, 38 },    { 200, 120, 40 } };
    for (const auto& c : colours) {
        std::vector<std::uint8_t> bgra(w * h * 4), back(w * h * 4), y(w * h), uv(w * h / 2);
        for (int i = 0; i < w * h; ++i) {
            bgra[4 * i] = c[2];
            bgra[4 * i + 1] = c[1];
            bgra[4 * i + 2] = c[0];
            bgra[4 * i + 3] = 255;
        }
        bgraToNv12(bgra.data(), w * 4, w, h, y.data(), w, uv.data(), w);
        nv12ToBgra(y.data(), w, uv.data(), w, w, h, back.data(), w * 4);
        for (int k = 0; k < 3; ++k) CHECK_NEAR(back[4 * 100 + k], bgra[4 * 100 + k], 3.0);
    }
    // Studio range: black 16, white 235, neutral chroma 128.
    std::vector<std::uint8_t> white(8 * 2 * 4, 255), y(16), uv(8);
    bgraToNv12(white.data(), 32, 8, 2, y.data(), 8, uv.data(), 8);
    CHECK(y[0] == 235);
    CHECK(uv[0] == 128 && uv[1] == 128);
}

TEST_CASE("camera: idle frame is dark grey with a lighter mark in the middle")
{
    constexpr int w = static_cast<int>(kWidth), h = static_cast<int>(kHeight);
    std::vector<std::uint8_t> f(kFrameBytes);
    renderIdleFrame(f.data(), kStride, w, h);
    CHECK(f[0] == 0x26 && f[1] == 0x1f && f[2] == 0x1c && f[3] == 0xff);
    int lit = 0;
    for (int yy = 0; yy < h; ++yy)
        for (int x = 0; x < w; ++x)
            if (f[static_cast<std::size_t>(yy) * kStride + 4 * x] == 0x70) {
                ++lit;
                CHECK(std::abs(x - w / 2) < 60 && std::abs(yy - h / 2) < 25);
            }
    CHECK(lit > 500 && lit < 3000);
}
