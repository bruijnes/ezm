// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#include "ezm/mcu/McuProtocol.h"

#include <algorithm>
#include <cmath>

namespace ezm::mcu {

Event parse(const std::uint8_t* data, std::size_t size) noexcept
{
    Event e;
    if (size < 3) return e;
    const std::uint8_t status = data[0] & 0xF0;
    const int channel = data[0] & 0x0F;

    if (status == 0xE0 && channel <= kMasterFader) {
        e.type = EventType::Fader;
        e.strip = channel;
        e.position = static_cast<float>(data[1] | (data[2] << 7)) / 16383.0f;
    } else if (status == 0x90 || status == 0x80) {
        const std::uint8_t n = data[1];
        const bool pressed = status == 0x90 && data[2] > 0;
        if (n >= note::FaderTouch && n <= note::FaderTouch + kMasterFader) {
            e.type = EventType::FaderTouch;
            e.strip = n - note::FaderTouch;
        } else {
            e.type = EventType::Button;
            e.note = n;
            if (n < note::VPotPush + kNumStrips) e.strip = n % kNumStrips;
        }
        e.pressed = pressed;
    } else if (status == 0xB0) {
        const std::uint8_t cc = data[1];
        const int ticks = data[2] & 0x3F;
        const int delta = (data[2] & 0x40) ? -ticks : ticks;
        if (cc >= 0x10 && cc < 0x10 + kNumStrips) {
            e.type = EventType::VPot;
            e.strip = cc - 0x10;
            e.delta = delta;
        } else if (cc == 0x3C) {
            e.type = EventType::Jog;
            e.delta = delta;
        }
    }
    return e;
}

Message faderPosition(int fader, float position)
{
    const int v = static_cast<int>(std::lround(std::clamp(position, 0.0f, 1.0f) * 16383.0f));
    return { static_cast<std::uint8_t>(0xE0 | (fader & 0x0F)), static_cast<std::uint8_t>(v & 0x7F),
             static_cast<std::uint8_t>((v >> 7) & 0x7F) };
}

Message led(std::uint8_t n, bool on, bool blink)
{
    return { 0x90, n, static_cast<std::uint8_t>(blink ? 0x01 : (on ? 0x7F : 0x00)) };
}

Message meter(int strip, int level)
{
    return { 0xD0, static_cast<std::uint8_t>(((strip & 0x07) << 4) | std::clamp(level, 0, 12)) };
}

Message vpotRing(int strip, float value, bool pan)
{
    // Ring positions 1..11; mode 1 = boost/cut (lights from centre), mode 2 = wrap.
    const int pos = 1 + static_cast<int>(std::lround(std::clamp(value, 0.0f, 1.0f) * 10.0f));
    const int mode = pan ? 1 : 2;
    return { 0xB0, static_cast<std::uint8_t>(0x30 + (strip & 0x07)), static_cast<std::uint8_t>((mode << 4) | pos) };
}

Message lcd(int offset, std::string_view text, std::uint8_t deviceId)
{
    Message m{ 0xF0, 0x00, 0x00, 0x66, deviceId, 0x12, static_cast<std::uint8_t>(std::clamp(offset, 0, 111)) };
    for (char ch : text) m.push_back(static_cast<std::uint8_t>(ch >= 0x20 && ch < 0x7F ? ch : ' '));
    m.push_back(0xF7);
    return m;
}

Message channelMeterMode(int strip, bool signalLed, bool peakHold, bool lcdMeter, std::uint8_t deviceId)
{
    const int mode = (signalLed ? 0x01 : 0) | (peakHold ? 0x02 : 0) | (lcdMeter ? 0x04 : 0);
    return { 0xF0, 0x00, 0x00, 0x66, deviceId, 0x20, static_cast<std::uint8_t>(strip & 0x07),
             static_cast<std::uint8_t>(mode), 0xF7 };
}

Message lcdMeterOrientation(bool vertical, std::uint8_t deviceId)
{
    return { 0xF0, 0x00, 0x00, 0x66, deviceId, 0x21, static_cast<std::uint8_t>(vertical ? 0x01 : 0x00), 0xF7 };
}

int meterLevelFromPeak(float peak) noexcept
{
    if (peak <= 0.0f) return 0;
    const float db = 20.0f * std::log10(peak);
    // 12 segments spanning -60 .. 0 dBFS (5 dB per segment).
    return std::clamp(static_cast<int>(std::floor((db + 60.0f) / 5.0f)) + 1, 0, 12);
}

} // namespace ezm::mcu
