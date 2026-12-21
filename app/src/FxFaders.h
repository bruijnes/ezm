// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#pragma once

#include "PluginInsert.h"
#include "Session.h"

#include <ezm/RoutingGraph.h>

// FX faders: mixer faders that move one parameter of one or more plugin inserts, e.g. the
// wet level of EZM Reverb on two microphones (one fader for both), or one fader each.
//
// An FX fader is a Session strip with fxFader set, built as a Control node: the mixer, the
// Faders dialog and the MCU treat it like a channel with a fader and a mute (mute: the
// parameters go to the bottom of their range; EZM Reverb's wet to -inf). The link lives
// on each insert (PluginInsert::FaderLink), so removing an insert removes its link.
//
// Everything here runs on the message thread. Parameters are set as a host does
// (setValueNotifyingHost); the plugin's audio thread gets them through the plugin API.
namespace fxfader {

// A parameter's key, stable across sessions: its ID (the VST3 parameter ID), else "#index".
juce::String parameterKey(const juce::AudioProcessorParameter& param);
juce::AudioProcessorParameter* findParameter(juce::AudioProcessor& processor, const juce::String& key);
// What an FX fader can control: automatable parameters, not the bypass.
juce::Array<juce::AudioProcessorParameter*> controllable(juce::AudioProcessor& processor);
// EZM Reverb: its Wet level. Other plugins: nullptr (the person picks a parameter).
juce::AudioProcessorParameter* defaultParameter(juce::AudioProcessor& processor);

// A parameter in dB (label "dB") takes the fader's level in dB as its value, through its
// own text conversion (clamped to its range; -inf and mute: the bottom), when that
// conversion works both ways (a plugin that cannot parse "-12.00" gets the travel). Any
// other parameter follows the fader's travel: 0 at the bottom, 1 at the top.
bool isDecibels(const juce::AudioProcessorParameter& param);
float toParameter(const juce::AudioProcessorParameter& param, float faderDb, bool mute, float faderMaxDb);
float toFaderDb(const juce::AudioProcessorParameter& param, float value, float faderMaxDb);

struct Link
{
    const Session::Strip* strip = nullptr; // the channel the insert is on
    PluginInsert* insert = nullptr;
    juce::AudioProcessorParameter* param = nullptr;
};
// The inserts on present channels linked to the FX fader `faderKey`.
std::vector<Link> linksOf(Session& session, const ezm::RoutingGraph& graph, const juce::String& faderKey);
// "Reverb 1 moves: Mic 1 - EZM Reverb: Wet, ..." for the fader's tooltip.
juce::String describe(Session& session, const ezm::RoutingGraph& graph, const Session::Strip& fader);

// Links the insert's parameter to the fader (moving it from another fader if it had one);
// the fader's level reaches the parameter at the next sync. unlink: the parameter keeps its value.
void link(PluginInsert& insert, const juce::String& faderKey, const juce::String& paramKey);
void unlink(PluginInsert& insert);

// ~30 times a second: a fader that moved (GUI, MCU) sets its parameters; a parameter that
// moved in its plugin (editor, preset) moves the fader, and with it the fader's other
// inserts. Each side remembers what it last set, so neither echoes the other.
void sync(Session& session, const ezm::RoutingGraph& graph, float faderMaxDb);

} // namespace fxfader
