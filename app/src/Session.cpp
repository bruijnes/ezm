// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#include "Session.h"

#include "PluginInsert.h"

#include <algorithm>
#include <map>

namespace {

juce::String settingsKey(const juce::String& deviceKey)
{
    return "session:" + deviceKey;
}

juce::StringArray uniqueKeys(const juce::StringArray& names)
{
    std::map<juce::String, int> seen;
    juce::StringArray keys;
    for (const auto& name : names) {
        const int n = seen[name]++;
        keys.add(n == 0 ? name : name + "#" + juce::String(n + 1));
    }
    return keys;
}

} // namespace

juce::String stereoPairName(const juce::String& left, const juce::String& right)
{
    // "EZM Virtual 1 L"/"EZM Virtual 1 R" -> "EZM Virtual 1"
    if (left.endsWith(" L") && right.endsWith(" R") && left.dropLastCharacters(2) == right.dropLastCharacters(2))
        return left.dropLastCharacters(2);
    int common = 0;
    while (common < left.length() && common < right.length() && left[common] == right[common]) ++common;
    // Back up to a word boundary so "Input 10"/"Input 11" gives "Input 10-11", not "Input 10-1".
    while (common > 0 && !juce::CharacterFunctions::isWhitespace(left[common - 1])) --common;
    if (common == 0) return left + "/" + right;
    return left + "-" + right.substring(common);
}

void Session::load(juce::PropertiesFile& settings, const juce::String& deviceKey)
{
    if (const auto xml = settings.getXmlValue(settingsKey(deviceKey)))
        fromXml(*xml);
    else
        fromXml(juce::XmlElement("session"));
}

void Session::save(juce::PropertiesFile& settings, const juce::String& deviceKey) const
{
    settings.setValue(settingsKey(deviceKey), toXml().get());
    settings.saveIfNeeded();
}

void Session::fromXml(const juce::XmlElement& xml)
{
    monitorKey_ = xml.getStringAttribute("monitor", "Main");
    surfaceExtras_ = juce::StringArray::fromTokens(xml.getStringAttribute("surfaceExtras"), "|", "");
    surfaceExtras_.removeEmptyStrings();
    mcuFollowsMixer_ = xml.getBoolAttribute("mcuFollowsMixer", true);
    strips_.clear();
    for (auto* e : xml.getChildWithTagNameIterator("strip")) {
        Strip s;
        s.key = e->getStringAttribute("key");
        if (s.key.isEmpty()) continue;
        s.stereo = e->getBoolAttribute("stereo", false);
        s.inMixer = e->getBoolAttribute("mixer", true);
        s.onSurface = e->getBoolAttribute("surface", true);
        if (e->hasAttribute("to")) s.destinations = juce::StringArray::fromTokens(e->getStringAttribute("to"), "|", "");
        s.gainDb = static_cast<float>(e->getDoubleAttribute("gain", 0.0));
        s.pan = static_cast<float>(e->getDoubleAttribute("pan", 0.0));
        s.trimDb = static_cast<float>(e->getDoubleAttribute("trim", 0.0));
        s.mute = e->getBoolAttribute("mute", false);
        s.solo = e->getBoolAttribute("solo", false);
        s.micGuard = e->getBoolAttribute("mic", false);
        s.meterPost = e->getBoolAttribute("meterPost", false);
        s.customName = e->getStringAttribute("name");
        s.fxFader = e->getBoolAttribute("fx", false);
        for (auto* p : e->getChildWithTagNameIterator("plugin"))
            s.pluginRefs.push_back({ p->getStringAttribute("path"), p->getStringAttribute("state"),
                                     p->getBoolAttribute("bypass", false), p->getStringAttribute("fader"),
                                     p->getStringAttribute("param") });
        strips_.push_back(std::move(s));
    }

    buses_.clear();
    for (auto* e : xml.getChildWithTagNameIterator("bus")) {
        Bus b;
        b.name = e->getStringAttribute("name");
        if (b.name.isEmpty()) continue;
        b.destinations = juce::StringArray::fromTokens(e->getStringAttribute("to"), "|", "");
        b.gainDb = static_cast<float>(e->getDoubleAttribute("gain", 0.0));
        b.mute = e->getBoolAttribute("mute", false);
        buses_.push_back(std::move(b));
    }

    outputLevels_.clear();
    for (auto* e : xml.getChildWithTagNameIterator("output"))
        outputLevels_[e->getStringAttribute("key")] = { static_cast<float>(e->getDoubleAttribute("gain", 0.0)),
                                                        e->getBoolAttribute("mute", false) };
}

std::unique_ptr<juce::XmlElement> Session::toXml() const
{
    auto xml = std::make_unique<juce::XmlElement>("session");
    xml->setAttribute("version", 1);
    xml->setAttribute("monitor", monitorKey_);
    xml->setAttribute("surfaceExtras", surfaceExtras_.joinIntoString("|"));
    xml->setAttribute("mcuFollowsMixer", mcuFollowsMixer_);
    for (const auto& s : strips_) {
        auto* e = xml->createNewChildElement("strip");
        e->setAttribute("key", s.key);
        e->setAttribute("stereo", s.stereo);
        e->setAttribute("mixer", s.inMixer);
        e->setAttribute("surface", s.onSurface);
        e->setAttribute("to", s.destinations.joinIntoString("|"));
        e->setAttribute("gain", s.gainDb);
        e->setAttribute("pan", s.pan);
        e->setAttribute("trim", s.trimDb);
        e->setAttribute("mute", s.mute);
        e->setAttribute("solo", s.solo);
        e->setAttribute("mic", s.micGuard);
        if (s.meterPost) e->setAttribute("meterPost", true);
        if (s.customName.isNotEmpty()) e->setAttribute("name", s.customName);
        if (s.fxFader) e->setAttribute("fx", true);
        auto link = [](juce::XmlElement& p, const juce::String& fader, const juce::String& param) {
            if (fader.isEmpty()) return;
            p.setAttribute("fader", fader);
            p.setAttribute("param", param);
        };
        for (const auto& insert : s.inserts)
            if (auto* plugin = dynamic_cast<PluginInsert*>(insert.get())) {
                juce::MemoryBlock state;
                plugin->plugin().getStateInformation(state);
                auto* p = e->createNewChildElement("plugin");
                p->setAttribute("path", plugin->filePath());
                p->setAttribute("state", state.toBase64Encoding());
                p->setAttribute("bypass", insert->bypassed());
                link(*p, plugin->faderLink().fader, plugin->faderLink().param);
            }
        for (const auto& ref : s.pluginRefs) { // kept so a missing plugin is not lost
            auto* p = e->createNewChildElement("plugin");
            p->setAttribute("path", ref.path);
            p->setAttribute("state", ref.state);
            p->setAttribute("bypass", ref.bypassed);
            link(*p, ref.fader, ref.param);
        }
    }
    for (const auto& b : buses_) {
        auto* e = xml->createNewChildElement("bus");
        e->setAttribute("name", b.name);
        e->setAttribute("to", b.destinations.joinIntoString("|"));
        e->setAttribute("gain", b.gainDb);
        e->setAttribute("mute", b.mute);
    }
    for (const auto& [key, level] : outputLevels_) {
        auto* e = xml->createNewChildElement("output");
        e->setAttribute("key", key);
        e->setAttribute("gain", level.gainDb);
        e->setAttribute("mute", level.mute);
    }
    return xml;
}

Session::Strip& Session::entry(const juce::String& key)
{
    for (auto& s : strips_)
        if (s.key == key && !s.fxFader) return s;
    Strip s;
    s.key = key;
    strips_.push_back(std::move(s));
    return strips_.back();
}

ezm::NodeId Session::build(ezm::RoutingGraph& graph, const juce::StringArray& inputs,
                           const juce::StringArray& outputs, const juce::StringArray& extraOutputs)
{
    for (auto& s : strips_) {
        s.id = s.inputId = ezm::kInvalidNode;
        s.canLinkStereo = false;
    }

    // Flat channel index = position among the device's active channels. Outputs come
    // in stereo pairs; the first pair is "Main".
    outputs_.clear();
    for (int i = 0; i < outputs.size(); i += 2) {
        const bool pair = i + 1 < outputs.size();
        const auto key = i == 0 ? juce::String("Main") : pair ? stereoPairName(outputs[i], outputs[i + 1]) : outputs[i];
        std::vector<int> channels{ i };
        if (pair) channels.push_back(i + 1);
        const auto id = graph.addOutput(key.toStdString(), channels);
        const auto& level = outputLevels_[key];
        graph.state(id)->gainDb.store(level.gainDb);
        graph.state(id)->mute.store(level.mute);
        outputs_.emplace_back(key, id);
    }
    // Extra outputs (EZM Virtual Mic n L/R) pair among themselves, after the device's.
    for (int i = 0; i < extraOutputs.size(); i += 2) {
        const bool pair = i + 1 < extraOutputs.size();
        const auto key = pair ? stereoPairName(extraOutputs[i], extraOutputs[i + 1]) : extraOutputs[i];
        std::vector<int> channels{ outputs.size() + i };
        if (pair) channels.push_back(outputs.size() + i + 1);
        const auto id = graph.addOutput(key.toStdString(), channels);
        const auto& level = outputLevels_[key];
        graph.state(id)->gainDb.store(level.gainDb);
        graph.state(id)->mute.store(level.mute);
        outputs_.emplace_back(key, id);
    }
    auto idOf = [this](const juce::String& key) {
        for (const auto& b : buses_)
            if (b.name == key) return b.id;
        for (const auto& [k, id] : outputs_)
            if (k == key) return id;
        return ezm::kInvalidNode;
    };

    ezm::NodeId main = outputs_.empty() ? ezm::kInvalidNode : outputs_.front().second;
    for (const auto& [key, id] : outputs_)
        if (key == monitorKey_) main = id;

    for (auto& b : buses_) {
        b.id = graph.addBus(b.name.toStdString(), 2);
        graph.state(b.id)->gainDb.store(b.gainDb);
        graph.state(b.id)->mute.store(b.mute);
        for (const auto& d : b.destinations)
            for (const auto& [k, id] : outputs_)
                if (k == d) graph.connect(b.id, id);
    }

    const auto keys = uniqueKeys(inputs);
    for (int i = 0; i < inputs.size(); ++i) {
        // Look the entry up by key every time: entry() may append and move the others.
        const bool known = std::any_of(strips_.begin(), strips_.end(), [&](const Strip& st) { return st.key == keys[i]; });
        auto& s = entry(keys[i]);
        // A source that names its channels "... L"/"... R" (EZM Virtual n) starts as one stereo strip.
        if (!known && i + 1 < inputs.size() && inputs[i].endsWith(" L")
            && inputs[i + 1] == inputs[i].dropLastCharacters(1) + "R")
            s.stereo = true;
        const bool pair = s.stereo && i + 1 < inputs.size();
        const auto name = pair ? stereoPairName(inputs[i], inputs[i + 1]) : inputs[i];
        std::vector<int> channels{ i };
        if (pair) channels.push_back(i + 1);

        // A mono mic is processed in stereo: stereo inserts (reverb, doubling) keep their
        // width; the strip still pans and sounds like the mono strip it would be.
        const bool micStereo = !pair && s.micGuard;
        const auto shown = s.customName.isNotEmpty() ? s.customName : name;
        const auto input = graph.addInput(name.toStdString(), channels);
        const auto strip = graph.addStrip(shown.toStdString(), micStereo ? 2 : static_cast<int>(channels.size()), micStereo);
        graph.connect(input, strip);
        for (const auto& d : s.destinations)
            if (const auto to = idOf(d); to != ezm::kInvalidNode) graph.connect(strip, to);
        if (s.micGuard && main != ezm::kInvalidNode) graph.addCoupling(main, input, ezm::LoopPolicy::Dim, -20.0f);

        auto& st = *graph.state(strip);
        st.gainDb.store(s.gainDb);
        st.pan.store(s.pan);
        st.trimDb.store(s.trimDb);
        st.mute.store(s.mute);
        st.solo.store(s.solo);
        st.meterPost.store(s.meterPost);
        st.inserts = s.inserts;

        s.id = strip;
        s.inputId = input;
        s.displayName = shown;
        s.deviceName = name;
        s.canLinkStereo = !pair && i + 1 < inputs.size();
        if (pair) ++i;
    }
    for (auto& s : strips_)
        if (s.fxFader) buildFxFader(graph, s);
    return main;
}

void Session::buildFxFader(ezm::RoutingGraph& graph, Strip& s)
{
    s.deviceName = "FX fader";
    s.displayName = s.customName.isNotEmpty() ? s.customName : s.deviceName;
    s.id = graph.addControl(s.displayName.toStdString());
    graph.state(s.id)->gainDb.store(s.gainDb);
    graph.state(s.id)->mute.store(s.mute);
    s.inputId = ezm::kInvalidNode;
    s.stereo = s.canLinkStereo = s.micGuard = false;
    s.fxApplied = false; // the new node's level goes to the linked parameters
}

Session::Strip* Session::find(const juce::String& key)
{
    for (auto& s : strips_)
        if (s.key == key) return &s;
    return nullptr;
}

juce::String Session::addFxFader(const juce::String& name, ezm::RoutingGraph& graph, float gainDb)
{
    int n = 1;
    for (const auto& s : strips_)
        if (s.fxFader) n = std::max(n, s.key.fromFirstOccurrenceOf("fx:", false, false).getIntValue() + 1);
    auto taken = [this](const juce::String& candidate) {
        return std::any_of(strips_.begin(), strips_.end(), [&](const Strip& s) {
            return s.displayName == candidate || s.customName == candidate;
        });
    };
    const auto base = name.trim().isEmpty() ? juce::String("FX") : name.trim();
    auto unique = base;
    for (int i = 2; taken(unique); ++i) unique = base + " " + juce::String(i);
    Strip s;
    s.key = "fx:" + juce::String(n);
    s.fxFader = true;
    s.customName = unique;
    s.gainDb = gainDb;
    s.destinations.clear();
    strips_.push_back(std::move(s));
    buildFxFader(graph, strips_.back());
    return strips_.back().key;
}

void Session::removeFxFader(juce::String key, ezm::RoutingGraph& graph) // (a copy: the strip goes)
{
    auto unlink = [&key](const std::vector<std::shared_ptr<ezm::InsertProcessor>>& inserts) {
        for (const auto& insert : inserts)
            if (auto* plugin = dynamic_cast<PluginInsert*>(insert.get()); plugin && plugin->faderLink().fader == key)
                plugin->faderLink() = {};
    };
    for (auto& s : strips_) {
        if (s.fxFader) continue;
        unlink(s.inserts);
        if (const auto* st = graph.state(s.id)) unlink(st->inserts);
        for (auto& ref : s.pluginRefs)
            if (ref.fader == key) ref.fader = ref.param = {};
    }
    for (const auto& s : strips_)
        if (s.fxFader && s.key == key) graph.removeNode(s.id);
    std::erase_if(strips_, [&](const Strip& s) { return s.fxFader && s.key == key; });
}

void Session::capture(const ezm::RoutingGraph& graph, ezm::NodeId mainOutput)
{
    auto keyOf = [this](ezm::NodeId id) {
        for (const auto& b : buses_)
            if (b.id == id) return b.name;
        for (const auto& [k, out] : outputs_)
            if (out == id) return k;
        return juce::String();
    };
    // Targets that exist in this build are read from the graph; routes to targets that are
    // absent now (an output the device did not open this time) are kept as they were.
    auto targets = [&](ezm::NodeId from, const juce::StringArray& before) {
        juce::StringArray keys;
        for (const auto& key : before) {
            const bool present = std::any_of(buses_.begin(), buses_.end(), [&](const Bus& b) { return b.name == key; })
                              || std::any_of(outputs_.begin(), outputs_.end(), [&](const auto& o) { return o.first == key; });
            if (!present) keys.add(key);
        }
        for (const auto& r : graph.routes())
            if (r.from == from)
                if (const auto k = keyOf(r.to); k.isNotEmpty()) keys.addIfNotAlreadyThere(k);
        return keys;
    };

    for (const auto& [key, id] : outputs_)
        if (const auto* st = graph.state(id)) outputLevels_[key] = { st->gainDb.load(), st->mute.load() };
    for (auto& b : buses_)
        if (const auto* st = graph.state(b.id)) {
            b.gainDb = st->gainDb.load();
            b.mute = st->mute.load();
            b.destinations = targets(b.id, b.destinations);
        }

    for (auto& s : strips_) {
        const auto* st = graph.state(s.id);
        if (st == nullptr) continue;
        if (s.fxFader) {
            s.gainDb = st->gainDb.load();
            s.mute = st->mute.load();
            continue;
        }
        s.gainDb = st->gainDb.load();
        s.pan = st->pan.load();
        s.trimDb = st->trimDb.load();
        s.mute = st->mute.load();
        s.solo = st->solo.load();
        s.meterPost = st->meterPost.load();
        s.inserts = st->inserts;
        s.destinations = targets(s.id, s.destinations);
        s.micGuard = false;
        for (const auto& c : graph.couplings())
            if (c.output == mainOutput && c.input == s.inputId) s.micGuard = true;
    }
}

std::vector<Session::Destination> Session::destinations() const
{
    std::vector<Destination> list;
    for (const auto& b : buses_) list.push_back({ b.name, b.id, true });
    for (const auto& [key, id] : outputs_) list.push_back({ key, id, false });
    return list;
}

juce::String Session::addBus(const juce::String& name)
{
    auto taken = [this](const juce::String& n) {
        if (n == "Main") return true;
        for (const auto& b : buses_)
            if (b.name == n) return true;
        for (const auto& [k, id] : outputs_)
            if (k == n) return true;
        return false;
    };
    const auto base = name.trim().isEmpty() ? juce::String("Bus") : name.trim();
    auto unique = base;
    for (int n = 2; taken(unique); ++n) unique = base + " " + juce::String(n);
    Bus b;
    b.name = unique;
    buses_.push_back(std::move(b));
    return unique;
}

void Session::setOnSurface(const juce::String& destinationKey, bool on)
{
    if (on)
        surfaceExtras_.addIfNotAlreadyThere(destinationKey);
    else
        surfaceExtras_.removeString(destinationKey);
}

void Session::removeBus(const juce::String& name)
{
    std::erase_if(buses_, [&](const Bus& b) { return b.name == name; });
    surfaceExtras_.removeString(name);
    for (auto& s : strips_) s.destinations.removeString(name);
}

std::vector<Session::Strip*> Session::present()
{
    std::vector<Strip*> list;
    for (auto& s : strips_)
        if (s.id != ezm::kInvalidNode) list.push_back(&s);
    return list;
}

std::vector<ezm::NodeId> Session::mixerOrder() const
{
    std::vector<ezm::NodeId> ids;
    for (const auto& s : strips_)
        if (s.id != ezm::kInvalidNode && s.inMixer) ids.push_back(s.id);
    return ids;
}

std::vector<ezm::NodeId> Session::surfaceOrder() const
{
    std::vector<ezm::NodeId> ids;
    for (const auto& s : strips_)
        if (s.id != ezm::kInvalidNode && effectiveOnSurface(s)) ids.push_back(s.id);
    for (const auto& d : destinations())
        if (d.id != ezm::kInvalidNode && surfaceExtras_.contains(d.key)) ids.push_back(d.id);
    return ids;
}

void Session::move(const Strip& strip, int delta)
{
    // Swap with the nearest present neighbour, skipping channels that are absent now.
    const auto at = static_cast<int>(&strip - strips_.data());
    for (int j = at + delta; j >= 0 && j < static_cast<int>(strips_.size()); j += delta)
        if (strips_[static_cast<std::size_t>(j)].id != ezm::kInvalidNode) {
            std::swap(strips_[static_cast<std::size_t>(at)], strips_[static_cast<std::size_t>(j)]);
            return;
        }
}
