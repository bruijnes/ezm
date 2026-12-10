// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

// Mackie Control Universal (MCU / MCU Pro) protocol, as used by Mackie, Behringer X-Touch
// (MC mode), Icon, etc.
namespace ezm::mcu {

inline constexpr int kNumStrips = 8;
inline constexpr int kMasterFader = 8;
inline constexpr int kLcdWidth = 56; // characters per row, 7 per strip
inline constexpr std::uint8_t kDeviceMcuPro = 0x14;

namespace note {
inline constexpr std::uint8_t Rec = 0x00;      // + strip
inline constexpr std::uint8_t Solo = 0x08;     // + strip
inline constexpr std::uint8_t Mute = 0x10;     // + strip
inline constexpr std::uint8_t Select = 0x18;   // + strip
inline constexpr std::uint8_t VPotPush = 0x20; // + strip
inline constexpr std::uint8_t AssignTrack = 0x28; // EZM: V-Pots trim the input
inline constexpr std::uint8_t AssignPan = 0x2A;   // EZM: V-Pots pan
inline constexpr std::uint8_t BankLeft = 0x2E;
inline constexpr std::uint8_t BankRight = 0x2F;
inline constexpr std::uint8_t ChannelLeft = 0x30;
inline constexpr std::uint8_t ChannelRight = 0x31;
inline constexpr std::uint8_t Flip = 0x32;
inline constexpr std::uint8_t FaderTouch = 0x68; // + strip, 0x70 = master
} // namespace note

enum class EventType { None, Fader, FaderTouch, Button, VPot, Jog };

struct Event
{
    EventType type = EventType::None;
    int strip = -1;         // 0..7, 8 = master (faders/touch)
    float position = 0.0f;  // Fader: 0..1
    bool pressed = false;   // Button / FaderTouch
    int delta = 0;          // VPot / Jog: signed ticks
    std::uint8_t note = 0;  // Button: raw note number
};

Event parse(const std::uint8_t* data, std::size_t size) noexcept;

using Message = std::vector<std::uint8_t>;

Message faderPosition(int fader, float position);
Message led(std::uint8_t note, bool on, bool blink = false);
Message meter(int strip, int level);                 // level 0..12
Message vpotRing(int strip, float value, bool pan);  // value 0..1, pan = boost/cut mode
Message lcd(int offset, std::string_view text, std::uint8_t deviceId = kDeviceMcuPro);
// The surface ignores meter levels until metering is enabled per channel.
Message channelMeterMode(int strip, bool signalLed, bool peakHold, bool lcdMeter,
                         std::uint8_t deviceId = kDeviceMcuPro);
Message lcdMeterOrientation(bool vertical, std::uint8_t deviceId = kDeviceMcuPro);

int meterLevelFromPeak(float peak) noexcept;

} // namespace ezm::mcu
