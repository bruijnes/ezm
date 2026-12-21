// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#include "FxFaders.h"

#include <ezm/FaderLaw.h>

namespace fxfader {

namespace {

// A parameter that moved by less than this was not moved by anyone (rounding).
constexpr float kTolerance = 1e-4f;

// The number in a parameter's text: "-12.5", "-12.5 dB", "−3" (Unicode minus); nothing: none.
bool parseDb(const juce::String& text, float& db)
{
    auto t = text.trim().replaceCharacter(',', '.').replace(juce::String::fromUTF8("\xe2\x88\x92"), "-");
    if (t.containsIgnoreCase("inf")) {
        db = ezm::fader::kMinDb;
        return true;
    }
    t = t.retainCharacters("0123456789.-+eE");
    if (!t.containsAnyOf("0123456789")) return false;
    db = t.getFloatValue();
    return true;
}

} // namespace

juce::String parameterKey(const juce::AudioProcessorParameter& param)
{
    if (const auto* hosted = dynamic_cast<const juce::HostedAudioProcessorParameter*>(&param))
        if (const auto id = hosted->getParameterID(); id.isNotEmpty()) return id;
    return "#" + juce::String(param.getParameterIndex());
}

juce::AudioProcessorParameter* findParameter(juce::AudioProcessor& processor, const juce::String& key)
{
    for (auto* p : processor.getParameters())
        if (parameterKey(*p) == key) return p;
    return nullptr;
}

juce::Array<juce::AudioProcessorParameter*> controllable(juce::AudioProcessor& processor)
{
    juce::Array<juce::AudioProcessorParameter*> list;
    auto* bypass = processor.getBypassParameter();
    for (auto* p : processor.getParameters())
        if (p != bypass && p->isAutomatable() && !p->isMetaParameter()) list.add(p);
    return list;
}

juce::AudioProcessorParameter* defaultParameter(juce::AudioProcessor& processor)
{
    if (processor.getName() != "EZM Reverb") return nullptr;
    for (auto* p : controllable(processor))
        if (p->getName(32) == "Wet") return p;
    return nullptr;
}

bool isDecibels(const juce::AudioProcessorParameter& param)
{
    if (!param.getLabel().trim().equalsIgnoreCase("dB")) return false;
    // Hosts get 0 back when the plugin cannot parse the text: check a value inside a
    // typical range (and its neighbours, for ranges that do not hold -12) round trips.
    for (const float probe : { -12.0f, -6.0f, 0.0f }) {
        const float value = param.getValueForText(juce::String(probe, 2));
        float back = 0.0f;
        if (value > 0.0f && value < 1.0f && parseDb(param.getText(value, 32), back) && std::abs(back - probe) < 0.5f) return true;
    }
    return false;
}

namespace {

float toParameter(const juce::AudioProcessorParameter& param, bool decibels, float faderDb, bool mute, float faderMaxDb)
{
    if (!decibels)
        return mute ? 0.0f : ezm::fader::dbToPosition(faderDb, faderMaxDb);
    if (mute || faderDb <= ezm::fader::kMinDb) return 0.0f;
    return juce::jlimit(0.0f, 1.0f, param.getValueForText(juce::String(faderDb, 2)));
}

float toFaderDb(const juce::AudioProcessorParameter& param, bool decibels, float value, float faderMaxDb)
{
    if (!decibels) return ezm::fader::positionToDb(value, faderMaxDb);
    float db = ezm::fader::kMinDb;
    if (!parseDb(param.getText(value, 32), db)) db = ezm::fader::kMinDb;
    return juce::jlimit(ezm::fader::kMinDb, faderMaxDb, db);
}

bool decibelsOf(PluginInsert& insert, const juce::AudioProcessorParameter& param)
{
    auto& link = insert.faderLink();
    if (link.decibels < 0) link.decibels = isDecibels(param) ? 1 : 0;
    return link.decibels == 1;
}

} // namespace

float toParameter(const juce::AudioProcessorParameter& param, float faderDb, bool mute, float faderMaxDb)
{
    return toParameter(param, isDecibels(param), faderDb, mute, faderMaxDb);
}

float toFaderDb(const juce::AudioProcessorParameter& param, float value, float faderMaxDb)
{
    return toFaderDb(param, isDecibels(param), value, faderMaxDb);
}

std::vector<Link> linksOf(Session& session, const ezm::RoutingGraph& graph, const juce::String& faderKey)
{
    std::vector<Link> links;
    for (const auto* strip : session.present()) {
        if (strip->fxFader) continue;
        const auto* st = graph.state(strip->id);
        if (st == nullptr) continue;
        for (const auto& insert : st->inserts) {
            auto* plugin = dynamic_cast<PluginInsert*>(insert.get());
            if (plugin == nullptr || plugin->faderLink().fader != faderKey) continue;
            // Found once per link: a plugin may have thousands of parameters.
            auto& link = plugin->faderLink();
            if (link.cachedFor != link.param || link.cached == nullptr) {
                link.cached = findParameter(plugin->plugin(), link.param);
                link.cachedFor = link.param;
            }
            if (link.cached != nullptr) links.push_back({ strip, plugin, link.cached });
        }
    }
    return links;
}

juce::String describe(Session& session, const ezm::RoutingGraph& graph, const Session::Strip& fader)
{
    const auto links = linksOf(session, graph, fader.key);
    juce::String text = "FX fader \"" + fader.displayName + "\": ";
    if (links.empty())
        return text + "controls nothing yet. Link it from a channel's FX menu (an insert, Control with fader).";
    text << "moves";
    for (const auto& l : links)
        text << "\n  " << l.strip->displayName << ": " << l.insert->plugin().getName() << ", " << l.param->getName(64);
    text << "\nM: off (the parameters go to the bottom; a reverb's wet to -inf). Double-click the name to rename.";
    return text;
}

void link(PluginInsert& insert, const juce::String& faderKey, const juce::String& paramKey)
{
    insert.faderLink() = { faderKey, paramKey, -1.0f };
}

void unlink(PluginInsert& insert)
{
    insert.faderLink() = {};
}

void sync(Session& session, const ezm::RoutingGraph& graph, float faderMaxDb)
{
    for (auto* fader : session.present()) {
        if (!fader->fxFader) continue;
        auto* st = graph.state(fader->id);
        if (st == nullptr) continue;
        const auto links = linksOf(session, graph, fader->key);

        // A parameter moved in its plugin: the fader follows (the first one, if several did).
        const PluginInsert* source = nullptr;
        for (const auto& l : links) {
            auto& link = l.insert->faderLink();
            const float value = l.param->getValue();
            if (link.sent < 0.0f || std::abs(value - link.sent) <= kTolerance) continue;
            link.sent = value;
            st->gainDb.store(toFaderDb(*l.param, decibelsOf(*l.insert, *l.param), value, faderMaxDb));
            st->mute.store(false);
            source = l.insert;
            break;
        }

        // The fader moved (or an insert is new to it): set its parameters.
        const float db = st->gainDb.load();
        const bool mute = st->mute.load();
        const bool moved = !fader->fxApplied || std::abs(db - fader->fxAppliedDb) > 1e-6f || mute != fader->fxAppliedMute;
        for (const auto& l : links) {
            auto& link = l.insert->faderLink();
            if (l.insert == source || (!moved && link.sent >= 0.0f)) continue;
            const float value = toParameter(*l.param, decibelsOf(*l.insert, *l.param), db, mute, faderMaxDb);
            if (std::abs(l.param->getValue() - value) > 1e-6f) l.param->setValueNotifyingHost(value);
            link.sent = l.param->getValue(); // as the plugin keeps it (it may round)
        }
        fader->fxApplied = true;
        fader->fxAppliedDb = db;
        fader->fxAppliedMute = mute;
    }
}

} // namespace fxfader
