// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#pragma once

#include <ezm/RoutingGraph.h>

#include <juce_data_structures/juce_data_structures.h>

#include <map>

// The person's mixer setup for one audio device, keyed by channel name so it survives
// restarts and device changes: which channels form stereo pairs, the fader order,
// what shows in the mixer and on the control surface, and the mix itself.
// The RoutingGraph is built from it (build) and read back into it (capture).
class Session
{
public:
    struct Strip
    {
        juce::String key; // name of the strip's first device input channel ("#n" on repeats)
        bool stereo = false; // linked with the next input channel
        bool inMixer = true;
        bool onSurface = true;

        float gainDb = 0.0f;
        float trimDb = 0.0f;
        float pan = 0.0f;
        bool mute = false;
        bool solo = false;
        bool micGuard = false; // a microphone: loop guard on, and processed in stereo (see build)
        bool meterPost = false; // the strip's meters show the level after the fader, not the input
        juce::String customName; // the person's own name for the channel; empty: the device's name
        // An FX fader (FxFaders.h): no channel, a Control node whose level and mute move
        // plugin parameters. Key "fx:n"; its name is customName.
        bool fxFader = false;
        float fxAppliedDb = 0.0f; // FX faders: the level last applied to the linked parameters
        bool fxAppliedMute = false, fxApplied = false;
        std::vector<std::shared_ptr<ezm::InsertProcessor>> inserts;
        juce::StringArray destinations{ "Main" }; // keys of buses and outputs it feeds

        // Plugins read from a saved session, not instantiated yet (or missing on this PC).
        struct PluginRef
        {
            juce::String path;
            juce::String state; // base64 of the plugin's own state
            bool bypassed = false;
            juce::String fader, param; // its FX fader link (PluginInsert::FaderLink)
        };
        std::vector<PluginRef> pluginRefs;

        // Set by build(); invalid when the channel is absent or consumed by a stereo pair.
        ezm::NodeId id = ezm::kInvalidNode;
        ezm::NodeId inputId = ezm::kInvalidNode;
        juce::String displayName; // customName, or else deviceName
        juce::String deviceName;  // the channel (pair) name the device gives it
        bool canLinkStereo = false;
    };

    // A summing bus (e.g. a headphone or stream mix) that feeds device outputs.
    struct Bus
    {
        juce::String name;
        float gainDb = 0.0f;
        bool mute = false;
        juce::StringArray destinations{ "Main" }; // output keys
        ezm::NodeId id = ezm::kInvalidNode;
    };

    // A routing target as the matrix shows it.
    struct Destination
    {
        juce::String key;
        ezm::NodeId id = ezm::kInvalidNode;
        bool isBus = false;
    };

    void load(juce::PropertiesFile& settings, const juce::String& deviceKey);
    void save(juce::PropertiesFile& settings, const juce::String& deviceKey) const;
    std::unique_ptr<juce::XmlElement> toXml() const;
    void fromXml(const juce::XmlElement& xml);
    std::vector<Strip>& strips() noexcept { return strips_; }

    // `inputs`/`outputs` are the names of the device's active channels, in callback order.
    // `extraOutputs` follow the device's outputs in the engine (EZM Virtual Mic n L/R), in
    // pairs of their own; they never become "Main" and nothing is routed to them unasked.
    // Returns the monitor output (see monitorKey), or kInvalidNode without outputs.
    ezm::NodeId build(ezm::RoutingGraph& graph, const juce::StringArray& inputs, const juce::StringArray& outputs,
                      const juce::StringArray& extraOutputs = {});
    void capture(const ezm::RoutingGraph& graph, ezm::NodeId mainOutput);

    // The output with the monitor speakers: the MCU master fader controls it and the
    // loop guard (MIC) dims it. "Main" (the first output pair) unless chosen otherwise.
    const juce::String& monitorKey() const noexcept { return monitorKey_; }
    void setMonitorKey(const juce::String& key) { monitorKey_ = key; }

    // Buses and outputs placed on the surface after the channels.
    bool onSurface(const juce::String& destinationKey) const { return surfaceExtras_.contains(destinationKey); }
    void setOnSurface(const juce::String& destinationKey, bool on);

    // "MCU follows mixer": the surface's channels are exactly the mixer's visible channels,
    // in mixer order. Each strip keeps its own onSurface choice for when this is turned off.
    // Buses and outputs on the surface (above) stay as chosen either way. On by default.
    bool mcuFollowsMixer() const noexcept { return mcuFollowsMixer_; }
    void setMcuFollowsMixer(bool follow) noexcept { mcuFollowsMixer_ = follow; }
    // Whether the strip lands on the surface, taking mcuFollowsMixer into account.
    bool effectiveOnSurface(const Strip& strip) const noexcept
    {
        return mcuFollowsMixer_ ? strip.inMixer : strip.onSurface;
    }

    // Buses first, then outputs ("Main" first).
    std::vector<Destination> destinations() const;
    std::vector<Bus>& buses() noexcept { return buses_; }
    // Returns the bus's name, made unique ("Phones 2") if it is taken.
    juce::String addBus(const juce::String& name);
    void removeBus(const juce::String& name);

    // FX faders (FxFaders.h). addFxFader appends one (named `name`, or "name 2" if that is
    // taken) and adds its Control node to the running graph at once (no rebuild, no audio
    // gap); returns its key. removeFxFader removes it and unlinks every insert that it
    // controlled (their parameters keep their last value). Both may move the strips in
    // memory: Strip pointers from before are invalid afterwards.
    juce::String addFxFader(const juce::String& name, ezm::RoutingGraph& graph, float gainDb);
    void removeFxFader(const juce::String& key, ezm::RoutingGraph& graph);
    Strip* find(const juce::String& key);

    // Strips present in the graph, in fader order.
    std::vector<Strip*> present();
    std::vector<ezm::NodeId> mixerOrder() const;
    std::vector<ezm::NodeId> surfaceOrder() const;
    // Moves a present strip up (-1) or down (+1) among the present strips.
    void move(const Strip& strip, int delta);

private:
    Strip& entry(const juce::String& key);
    void buildFxFader(ezm::RoutingGraph& graph, Strip& s);

    struct Level
    {
        float gainDb = 0.0f;
        bool mute = false;
    };

    std::vector<Strip> strips_;
    std::vector<Bus> buses_;
    juce::String monitorKey_{ "Main" };
    juce::StringArray surfaceExtras_;
    bool mcuFollowsMixer_ = true;
    std::map<juce::String, Level> outputLevels_;       // by output key
    std::vector<std::pair<juce::String, ezm::NodeId>> outputs_; // set by build(), in order
};

// "Loop 1" + "Loop 2" -> "Loop 1-2"; otherwise "A/B".
juce::String stereoPairName(const juce::String& left, const juce::String& right);
