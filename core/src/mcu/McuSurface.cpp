// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#include "ezm/mcu/McuSurface.h"

#include "ezm/FaderLaw.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace ezm::mcu {

namespace {

std::string cell(std::string text)
{
    text.resize(6, ' ');
    return text + ' ';
}

std::string trimText(float db)
{
    char buf[16];
    std::snprintf(buf, sizeof(buf), "T%+.1f", static_cast<double>(db));
    return buf;
}

std::string dbText(float db)
{
    if (db <= fader::kMinDb) return "  -inf";
    char buf[16];
    std::snprintf(buf, sizeof(buf), "%+6.1f", static_cast<double>(db));
    return buf;
}

} // namespace

McuSurface::McuSurface(RoutingGraph& graph, std::uint8_t deviceId)
    : graph_(graph), deviceId_(deviceId)
{
}

void McuSurface::setFaderMaxDb(float maxDb)
{
    faderMaxDb_ = maxDb;
    for (auto& c : cache_) c.faderValue = -1; // move the motors to the new scale
}

void McuSurface::setLayout(std::vector<NodeId> strips)
{
    layout_ = std::move(strips);
    hasLayout_ = true;
    moveBank(0); // keep the bank offset inside the new layout
}

void McuSurface::clearLayout()
{
    layout_.clear();
    hasLayout_ = false;
    moveBank(0);
}

std::vector<NodeId> McuSurface::surfaceStrips() const
{
    if (!hasLayout_) return graph_.nodesOfKind(NodeKind::Strip);
    std::vector<NodeId> strips;
    for (NodeId id : layout_)
        if (const auto* d = graph_.node(id); d && d->kind != NodeKind::Input) strips.push_back(id);
    return strips;
}

NodeId McuSurface::stripAt(int slot) const
{
    const auto strips = surfaceStrips();
    const auto i = static_cast<std::size_t>(bankOffset_ + slot);
    return i < strips.size() ? strips[i] : kInvalidNode;
}

bool McuSurface::hasPanAndTrim(NodeId id) const
{
    const auto* d = graph_.node(id);
    return d != nullptr && d->kind != NodeKind::Control;
}

NodeId McuSurface::faderTarget(int fader) const
{
    return fader == kMasterFader ? master_ : stripAt(fader);
}

void McuSurface::moveBank(int delta)
{
    const int numStrips = static_cast<int>(surfaceStrips().size());
    bankOffset_ = std::clamp(bankOffset_ + delta, 0, std::max(0, numStrips - kNumStrips));
}

void McuSurface::handleMidi(const std::uint8_t* data, std::size_t size)
{
    const Event e = parse(data, size);
    switch (e.type) {
    case EventType::Fader:
        if (auto* st = graph_.state(faderTarget(e.strip))) {
            st->gainDb.store(fader::positionToDb(e.position, faderMaxDb_));
            // Echo the position back, or the motor pulls the fader to its old spot on release.
            cache_[static_cast<std::size_t>(e.strip)].faderValue = -1;
        }
        break;

    case EventType::FaderTouch:
        touched_[static_cast<std::size_t>(e.strip)] = e.pressed;
        break;

    case EventType::VPot:
        if (auto* st = hasPanAndTrim(stripAt(e.strip)) ? graph_.state(stripAt(e.strip)) : nullptr) {
            if (vpotMode_ == VPotMode::Trim)
                st->trimDb.store(std::clamp(st->trimDb.load() + 0.5f * static_cast<float>(e.delta), -kTrimRangeDb, kTrimRangeDb));
            else
                st->pan.store(std::clamp(st->pan.load() + 0.02f * static_cast<float>(e.delta), -1.0f, 1.0f));
        }
        break;

    case EventType::Button: {
        if (!e.pressed) break;
        const NodeId id = e.strip >= 0 ? stripAt(e.strip) : kInvalidNode;
        auto* st = graph_.state(id);
        if (e.note >= note::Mute && e.note < note::Mute + kNumStrips && st)
            st->mute.store(!st->mute.load());
        else if (e.note >= note::Solo && e.note < note::Solo + kNumStrips && st
                 && graph_.node(id)->kind == NodeKind::Strip) // solo is for channels
            st->solo.store(!st->solo.load());
        else if (e.note >= note::Select && e.note < note::Select + kNumStrips && st)
            selected_ = id;
        else if (e.note >= note::VPotPush && e.note < note::VPotPush + kNumStrips && st && hasPanAndTrim(id))
            (vpotMode_ == VPotMode::Trim ? st->trimDb : st->pan).store(0.0f);
        else if (e.note == note::AssignTrack || e.note == note::AssignPan) {
            vpotMode_ = e.note == note::AssignTrack ? VPotMode::Trim : VPotMode::Pan;
            for (auto& c : cache_) { // redraw rings and LCD values
                c.ring = -1;
                c.value.clear();
            }
        }
        else if (e.note == note::BankLeft) moveBank(-kNumStrips);
        else if (e.note == note::BankRight) moveBank(kNumStrips);
        else if (e.note == note::ChannelLeft) moveBank(-1);
        else if (e.note == note::ChannelRight) moveBank(1);
        break;
    }

    case EventType::Jog:
    case EventType::None:
        break;
    }
}

void McuSurface::invalidate()
{
    cache_ = {};
    meterModeSent_ = false;
    modeLeds_ = -1;
}

std::vector<Message> McuSurface::refresh()
{
    std::vector<Message> out;

    const int modeLeds = vpotMode_ == VPotMode::Trim ? 1 : 2;
    if (modeLeds != modeLeds_) {
        out.push_back(led(note::AssignTrack, vpotMode_ == VPotMode::Trim));
        out.push_back(led(note::AssignPan, vpotMode_ == VPotMode::Pan));
        modeLeds_ = modeLeds;
    }

    if (!meterModeSent_) {
        // Vertical LCD meters use the 7th character of each strip's cell, which the
        // name and value cells leave blank, so they never overwrite the text.
        out.push_back(lcdMeterOrientation(true, deviceId_));
        for (int f = 0; f < kNumStrips; ++f) out.push_back(channelMeterMode(f, true, true, true, deviceId_));
        meterModeSent_ = true;
    }

    for (int f = 0; f <= kNumStrips; ++f) {
        auto& c = cache_[static_cast<std::size_t>(f)];
        const NodeId id = faderTarget(f);
        const NodeDesc* desc = graph_.node(id);
        NodeState* st = desc ? desc->state.get() : nullptr;
        if (c.node != id) {
            c = SlotCache{};
            c.node = id;
        }

        const float db = st ? st->gainDb.load() : fader::kMinDb;
        const int faderValue = static_cast<int>(std::lround(fader::dbToPosition(db, faderMaxDb_) * 16383.0f));
        if (faderValue != c.faderValue && !touched_[static_cast<std::size_t>(f)]) {
            out.push_back(faderPosition(f, static_cast<float>(faderValue) / 16383.0f));
            c.faderValue = faderValue;
        }
        if (f == kMasterFader) continue;

        const auto strip = static_cast<std::uint8_t>(f);
        const int mute = st && st->mute.load();
        const int solo = st && st->solo.load();
        const int select = id != kInvalidNode && id == selected_;
        if (mute != c.mute) out.push_back(led(note::Mute + strip, (c.mute = mute)));
        if (solo != c.solo) out.push_back(led(note::Solo + strip, (c.solo = solo)));
        if (select != c.select) out.push_back(led(note::Select + strip, (c.select = select)));

        const bool trimMode = vpotMode_ == VPotMode::Trim && hasPanAndTrim(id);
        const bool ringOn = st && hasPanAndTrim(id); // an FX fader has no V-Pot: its ring stays dark
        const float ringValue = !ringOn ? 0.5f
                              : trimMode ? (st->trimDb.load() + kTrimRangeDb) / (2.0f * kTrimRangeDb)
                                         : (st->pan.load() + 1.0f) * 0.5f;
        const auto ringMsg = vpotRing(f, ringValue, true);
        if (const int ring = ringOn ? ringMsg[2] : 0; ring != c.ring) {
            out.push_back(ringOn ? ringMsg : Message{ 0xB0, static_cast<std::uint8_t>(0x30 + f), 0x00 });
            c.ring = ring;
        }

        const std::string name = cell(desc ? desc->name : "");
        if (name != c.name) out.push_back(lcd(f * 7, (c.name = name), deviceId_));
        const std::string value = cell(!st ? "" : trimMode ? trimText(st->trimDb.load()) : dbText(db));
        if (value != c.value) out.push_back(lcd(kLcdWidth + f * 7, (c.value = value), deviceId_));

        if (st) {
            const float peak = std::max(st->meters[0].take(kMeterSurface), st->meters[1].take(kMeterSurface));
            out.push_back(meter(f, meterLevelFromPeak(peak)));
        }
    }
    return out;
}

} // namespace ezm::mcu
