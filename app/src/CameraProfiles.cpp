// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#include "CameraProfiles.h"

#include <algorithm>
#include <random>

namespace camprofile {

namespace {

constexpr int kFormat = 1; // the files' "ezmCameraProfile"
constexpr const char* kNewerFormat = "made by a newer EZM";

// The flat settings of versions before profiles (CameraOutput's keys then).
namespace flat {
constexpr const char* kImage = "cameraImage";
constexpr const char* kFit = "cameraFit";
constexpr const char* kMirror = "cameraMirror";
constexpr const char* kSource = "cameraSource";
constexpr const char* kTicker = "cameraTicker";
constexpr const char* kTickerPortal = "tickerPortal";
constexpr const char* kTickerToken = "tickerToken";
constexpr const char* kTickerSpeed = "tickerSpeed";
constexpr const char* kTickerStandard = "tickerStandard";
constexpr const char* kTickerHours = "tickerHours";
constexpr const char* kAway = "cameraAway";
constexpr const char* kAwayImage = "cameraAwayImage";
constexpr const char* kAwayMinutes = "cameraAwayMinutes";
constexpr const char* kOverlay = "cameraOverlay";
constexpr const char* kOverlayImage = "cameraOverlayImage";
constexpr const char* kOverlayFit = "cameraOverlayFit";
constexpr const char* kOverlayColour = "cameraOverlayColour";
constexpr const char* kOverlaySimilarity = "cameraOverlaySimilarity";
constexpr const char* kOverlaySmoothness = "cameraOverlaySmoothness";
constexpr const char* kOverlaySpill = "cameraOverlaySpill";
constexpr const char* kOverlayOpacity = "cameraOverlayOpacity";
constexpr const char* kOverlayKeyed = "cameraOverlayKeyed";
constexpr const char* kWebcamLink = "cameraWebcamLink";
constexpr const char* kWebcamName = "cameraWebcamName";
constexpr const char* kWebcamFormat = "cameraWebcamFormat";
constexpr const char* kTransition = "cameraTransition";
} // namespace flat

Source sourceFromName(const juce::String& name)
{
    return name == "browser" ? Source::Browser : name == "webcam" ? Source::Webcam : Source::Image;
}

const char* sourceName(Source source)
{
    return source == Source::Browser ? "browser" : source == Source::Webcam ? "webcam" : "image";
}

const char* fitName(Fit fit) { return fit == Fit::Fit ? "fit" : "fill"; }

juce::File fileFrom(const juce::String& path)
{
    return path.isNotEmpty() && juce::File::isAbsolutePath(path) ? juce::File(path) : juce::File();
}

juce::String pathOf(const juce::File& file) { return file == juce::File() ? juce::String() : file.getFullPathName(); }

float unit(const juce::var& v, float fallback)
{
    return v.isDouble() || v.isInt() || v.isInt64() ? juce::jlimit(0.0f, 1.0f, static_cast<float>(static_cast<double>(v))) : fallback;
}

bool flag(const juce::var& v, bool fallback) { return v.isBool() || v.isInt() ? static_cast<bool>(v) : fallback; }

juce::String text(const juce::var& v, const juce::String& fallback = {}) { return v.isString() ? v.toString() : fallback; }

int number(const juce::var& v, int fallback)
{
    if (!v.isInt() && !v.isInt64() && !v.isDouble()) return fallback;
    return static_cast<int>(juce::jlimit(-1.0e9, 1.0e9, static_cast<double>(v))); // (callers make it sane)
}

juce::var sourceJson(const SourceSpec& s)
{
    auto* o = new juce::DynamicObject();
    o->setProperty("source", sourceName(s.kind));
    o->setProperty("image", pathOf(s.image));
    auto* cam = new juce::DynamicObject();
    cam->setProperty("name", s.webcam.name);
    cam->setProperty("link", s.webcam.link);
    o->setProperty("webcam", juce::var(cam));
    o->setProperty("webcamFormat", s.webcamFormat);
    return juce::var(o);
}

SourceSpec sourceFrom(const juce::var& v)
{
    SourceSpec s;
    s.kind = sourceFromName(text(v["source"], "image"));
    s.image = fileFrom(text(v["image"]));
    s.webcam = { text(v["webcam"]["name"]), text(v["webcam"]["link"]) };
    s.webcamFormat = text(v["webcamFormat"]);
    return s;
}

int naturalCompare(const juce::String& a, const juce::String& b) { return a.compareNatural(b, false); }

} // namespace

bool sameSource(const SourceSpec& a, const SourceSpec& b)
{
    if (a.kind != b.kind) return false;
    switch (a.kind) {
    case Source::Image: return a.image == b.image;
    case Source::Browser: return true;
    case Source::Webcam: return webcam::sameDevice(a.webcam, b.webcam);
    }
    return false;
}

bool sameKey(const overlay::KeySettings& a, const overlay::KeySettings& b)
{
    return a.keyed == b.keyed && a.colour == b.colour && juce::exactlyEqual(a.similarity, b.similarity)
           && juce::exactlyEqual(a.smoothness, b.smoothness) && juce::exactlyEqual(a.spill, b.spill)
           && juce::exactlyEqual(a.opacity, b.opacity);
}

bool Profile::sameSettings(const Profile& o) const
{
    return primary == o.primary && hasSecondary == o.hasSecondary && (!hasSecondary || secondary == o.secondary) && fit == o.fit
           && mirror == o.mirror && transitionMs == o.transitionMs && awayOn == o.awayOn && awayImage == o.awayImage
           && awayMinutes == o.awayMinutes && overlayOn == o.overlayOn && overlayWebcamOnly == o.overlayWebcamOnly
           && overlayImage == o.overlayImage && overlayFit == o.overlayFit
           && sameKey(overlayKey, o.overlayKey) && tickerOn == o.tickerOn && tickerPortal == o.tickerPortal
           && tickerToken == o.tickerToken && tickerStandard == o.tickerStandard && tickerSpeed == o.tickerSpeed
           && tickerHours == o.tickerHours;
}

juce::String shortName(const SourceSpec& spec)
{
    switch (spec.kind) {
    case Source::Browser: return "Browser";
    case Source::Webcam:
        return spec.webcam.name.isNotEmpty() ? "Webcam" + juce::String::fromUTF8(" \xc2\xb7 ") + spec.webcam.name : juce::String("Webcam");
    case Source::Image: break;
    }
    return spec.image != juce::File() ? spec.image.getFileName() : juce::String("Image");
}

juce::String shortName(const Profile& profile, int slot)
{
    if (slot == 0) return shortName(profile.primary);
    return profile.hasSecondary ? shortName(profile.secondary) : juce::String("(none)");
}

juce::var toJson(const Profile& p)
{
    auto* o = new juce::DynamicObject();
    o->setProperty("ezmCameraProfile", kFormat);
    o->setProperty("name", p.name);
    o->setProperty("id", p.id);
    o->setProperty("primary", sourceJson(p.primary));
    o->setProperty("secondary", p.hasSecondary ? sourceJson(p.secondary) : juce::var());
    o->setProperty("fit", fitName(p.fit));
    o->setProperty("mirror", p.mirror);
    o->setProperty("transitionMs", p.transitionMs);

    auto* away = new juce::DynamicObject();
    away->setProperty("on", p.awayOn);
    away->setProperty("image", pathOf(p.awayImage));
    away->setProperty("minutes", p.awayMinutes);
    o->setProperty("away", juce::var(away));

    auto* ov = new juce::DynamicObject();
    ov->setProperty("on", p.overlayOn);
    ov->setProperty("webcamOnly", p.overlayWebcamOnly);
    ov->setProperty("image", pathOf(p.overlayImage));
    ov->setProperty("fit", fitName(p.overlayFit));
    ov->setProperty("keyed", p.overlayKey.keyed);
    ov->setProperty("colour", overlay::colourToString(p.overlayKey.colour));
    ov->setProperty("similarity", p.overlayKey.similarity);
    ov->setProperty("smoothness", p.overlayKey.smoothness);
    ov->setProperty("spill", p.overlayKey.spill);
    ov->setProperty("opacity", p.overlayKey.opacity);
    o->setProperty("overlay", juce::var(ov));

    // The token is not here: it stays in EZM's settings, encrypted (Store).
    auto* t = new juce::DynamicObject();
    t->setProperty("on", p.tickerOn);
    t->setProperty("portal", p.tickerPortal);
    t->setProperty("standard", p.tickerStandard);
    t->setProperty("speed", ticker::speedName(p.tickerSpeed));
    t->setProperty("hours", p.tickerHours);
    o->setProperty("ticker", juce::var(t));
    return juce::var(o);
}

bool fromJson(const juce::var& json, Profile& p, juce::String& error)
{
    if (!json.isObject()) {
        error = "not a JSON object";
        return false;
    }
    if (!json.hasProperty("ezmCameraProfile")) {
        error = "not an EZM camera profile";
        return false;
    }
    if (number(json["ezmCameraProfile"], kFormat) > kFormat) {
        error = kNewerFormat;
        return false;
    }
    p = Profile();
    p.name = text(json["name"]);
    p.id = text(json["id"]);
    if (json["primary"].isObject()) p.primary = sourceFrom(json["primary"]);
    p.hasSecondary = json["secondary"].isObject();
    if (p.hasSecondary) p.secondary = sourceFrom(json["secondary"]);
    p.fit = text(json["fit"], "fill") == "fit" ? Fit::Fit : Fit::Fill;
    p.mirror = flag(json["mirror"], false);
    p.transitionMs = transition::sanitize(number(json["transitionMs"], transition::kDefaultMs));

    const auto& away = json["away"];
    p.awayOn = flag(away["on"], false);
    p.awayImage = fileFrom(text(away["image"]));
    p.awayMinutes = away::clampMinutes(number(away["minutes"], away::kDefaultMinutes));

    const auto& ov = json["overlay"];
    p.overlayOn = flag(ov["on"], false);
    p.overlayWebcamOnly = flag(ov["webcamOnly"], true); // (also for files from before there was a choice)
    p.overlayImage = fileFrom(text(ov["image"]));
    p.overlayFit = text(ov["fit"], "fit") == "fill" ? Fit::Fill : Fit::Fit;
    auto& key = p.overlayKey;
    key.keyed = flag(ov["keyed"], key.keyed);
    key.colour = overlay::colourFromString(text(ov["colour"], overlay::colourToString(key.colour)));
    key.similarity = unit(ov["similarity"], key.similarity);
    key.smoothness = unit(ov["smoothness"], key.smoothness);
    key.spill = unit(ov["spill"], key.spill);
    key.opacity = unit(ov["opacity"], key.opacity);

    const auto& t = json["ticker"];
    p.tickerOn = flag(t["on"], false);
    p.tickerPortal = text(t["portal"]).trim();
    if (p.tickerPortal.isEmpty()) p.tickerPortal = ticker::kDefaultPortal;
    p.tickerStandard = text(t["standard"]).trim();
    p.tickerSpeed = ticker::speedFromName(text(t["speed"], "normal"));
    p.tickerHours = juce::jmax(0, number(t["hours"], ticker::kDefaultMaxAgeHours));
    return true;
}

Profile fromFlatSettings(const juce::PropertiesFile& s)
{
    Profile p;
    p.name = Store::kDefaultName;
    SourceSpec shown;
    shown.kind = sourceFromName(s.getValue(flat::kSource, "image"));
    shown.image = fileFrom(s.getValue(flat::kImage));
    shown.webcam = { s.getValue(flat::kWebcamName), s.getValue(flat::kWebcamLink) };
    shown.webcamFormat = s.getValue(flat::kWebcamFormat);
    p.primary = shown;
    // The other source that was set up, a click away as before (Ctrl+2).
    if (shown.kind != Source::Image && shown.image != juce::File()) {
        p.hasSecondary = true;
        p.secondary = shown;
        p.secondary.kind = Source::Image;
    } else if (shown.kind != Source::Webcam && (shown.webcam.name.isNotEmpty() || shown.webcam.link.isNotEmpty())) {
        p.hasSecondary = true;
        p.secondary = shown;
        p.secondary.kind = Source::Webcam;
    }
    p.fit = s.getValue(flat::kFit, "fill") == "fit" ? Fit::Fit : Fit::Fill;
    p.mirror = s.getBoolValue(flat::kMirror, false);
    p.transitionMs = transition::sanitize(s.getIntValue(flat::kTransition, transition::kDefaultMs));

    p.awayOn = s.getBoolValue(flat::kAway, false);
    p.awayImage = fileFrom(s.getValue(flat::kAwayImage));
    p.awayMinutes = away::clampMinutes(s.getIntValue(flat::kAwayMinutes, away::kDefaultMinutes));

    p.overlayOn = s.getBoolValue(flat::kOverlay, false);
    p.overlayImage = fileFrom(s.getValue(flat::kOverlayImage));
    p.overlayFit = s.getValue(flat::kOverlayFit, "fit") == "fill" ? Fit::Fill : Fit::Fit;
    auto& key = p.overlayKey;
    const auto value = [&s](const char* name, float fallback) {
        return juce::jlimit(0.0f, 1.0f, static_cast<float>(s.getDoubleValue(name, fallback)));
    };
    key.keyed = s.getBoolValue(flat::kOverlayKeyed, true);
    key.colour = overlay::colourFromString(s.getValue(flat::kOverlayColour, overlay::colourToString(key.colour)));
    key.similarity = value(flat::kOverlaySimilarity, key.similarity);
    key.smoothness = value(flat::kOverlaySmoothness, key.smoothness);
    key.spill = value(flat::kOverlaySpill, key.spill);
    key.opacity = value(flat::kOverlayOpacity, key.opacity);

    p.tickerOn = s.getBoolValue(flat::kTicker, false);
    p.tickerPortal = s.getValue(flat::kTickerPortal, ticker::kDefaultPortal).trim();
    if (p.tickerPortal.isEmpty()) p.tickerPortal = ticker::kDefaultPortal;
    p.tickerToken = ticker::unprotectToken(s.getValue(flat::kTickerToken));
    p.tickerSpeed = ticker::speedFromName(s.getValue(flat::kTickerSpeed, "normal"));
    p.tickerStandard = s.getValue(flat::kTickerStandard).trim();
    p.tickerHours = juce::jmax(0, s.getIntValue(flat::kTickerHours, ticker::kDefaultMaxAgeHours));
    return p;
}

juce::String newId()
{
    std::random_device device;
    const auto bits = (static_cast<std::uint64_t>(device()) << 32) ^ device();
    return juce::String::toHexString(static_cast<juce::int64>(bits)).paddedLeft('0', 16);
}

Store::Store(juce::PropertiesFile& settings, juce::File folder) : settings_(settings), folder_(std::move(folder)) {}

Store::~Store() { flush(); }

juce::File Store::defaultFolder(const juce::PropertiesFile& settings)
{
    return settings.getFile().getParentDirectory().getChildFile("Camera profiles");
}

juce::File Store::fileFor(const juce::String& name) const { return folder_.getChildFile(name + ".json"); }

juce::StringArray Store::load()
{
    juce::StringArray warnings;
    profiles_.clear();
    folder_.createDirectory();
    // A rename cut short (a case-only one parks the file): back under its name.
    for (const auto& parked : folder_.findChildFiles(juce::File::findFiles, false, "*.renaming")) {
        const auto name = juce::JSON::parse(parked.loadFileAsString())["name"].toString();
        const auto back = fileFor(name.isNotEmpty() && juce::File::createLegalFileName(name) == name ? name : parked.getFileNameWithoutExtension());
        if (!back.exists()) parked.moveFileTo(back);
    }
    auto files = folder_.findChildFiles(juce::File::findFiles, false, "*.json");
    std::sort(files.begin(), files.end(), [](const juce::File& a, const juce::File& b) {
        return naturalCompare(a.getFileName(), b.getFileName()) < 0;
    });
    // A file's name is its profile's; its "name" says what it was saved as. A copy of a file
    // (in Explorer) has the same id: the one whose name matches keeps it, the copy gets its own.
    std::vector<bool> original;
    juce::StringArray keepIds;
    for (const auto& file : files) {
        Profile p;
        juce::String error;
        const auto parsed = juce::JSON::parse(file.loadFileAsString());
        if (!fromJson(parsed, p, error)) {
            if (error == kNewerFormat) { // left as it is (its token too), for that version
                keepIds.add(parsed["id"].toString());
                warnings.add("Camera profile \"" + file.getFileNameWithoutExtension() + "\" was " + error + " and is not used.");
                continue;
            }
            const auto aside = file.getSiblingFile(file.getFileName() + ".corrupt").getNonexistentSibling(false);
            file.moveFileTo(aside);
            warnings.add("Camera profile \"" + file.getFileNameWithoutExtension() + "\" could not be read (" + error
                         + "); the file was set aside as " + aside.getFileName() + ".");
            continue;
        }
        const bool matches = p.name == file.getFileNameWithoutExtension();
        p.name = file.getFileNameWithoutExtension();
        p.tickerToken = ticker::unprotectToken(settings_.getValue(kTokenKeyPrefix + p.id));
        profiles_.push_back(p);
        original.push_back(matches);
    }
    juce::StringArray claimed;
    for (const bool originals : { true, false })
        for (std::size_t i = 0; i < profiles_.size(); ++i) {
            if (original[i] != originals) continue;
            auto& p = profiles_[i];
            if (p.id.isEmpty() || claimed.contains(p.id)) { // a new id; the token (kept under the other's) is not copied
                p.id = newId();
                p.tickerToken.clear();
                write(p);
            } else if (!originals) {
                write(p); // the name inside as the file's
            }
            claimed.add(p.id);
        }

    const bool migrated = settings_.getBoolValue(kMigratedKey, false);
    if (profiles_.empty()) {
        Profile p = migrated ? Profile() : fromFlatSettings(settings_);
        p.id = newId();
        p.name = uniqueName(kDefaultName); // (a *.corrupt Default does not count)
        profiles_.push_back(p);
        const bool written = write(p);
        writeToken(p);
        if (!written) warnings.add(writeError_);
        else if (migrated && warnings.isEmpty()) warnings.add("No camera profile was found; a new \"" + p.name + "\" one was made.");
        // The old settings are a profile now (only once it is on disk: else they are read again next time).
        if (!migrated && written) {
            settings_.setValue(kMigratedKey, true);
            settings_.removeValue(flat::kTickerToken); // (its copy is the profile's)
        }
    } else if (!migrated) {
        settings_.setValue(kMigratedKey, true); // (profiles were there already: copied in)
        settings_.removeValue(flat::kTickerToken);
    }
    // Tokens of profiles that are gone.
    const auto keys = settings_.getAllProperties().getAllKeys();
    for (const auto& key : keys) {
        const auto id = key.fromFirstOccurrenceOf(kTokenKeyPrefix, false, false);
        if (key.startsWith(kTokenKeyPrefix) && indexOf(id) < 0 && !keepIds.contains(id)) settings_.removeValue(key);
    }

    const auto wanted = settings_.getValue(kActiveKey);
    sort(wanted);
    if (indexOf(wanted) < 0) {
        if (wanted.isNotEmpty() && migrated)
            warnings.add("The active camera profile was not found; \"" + active().name + "\" is used.");
        settings_.setValue(kActiveKey, active().id);
    }
    settings_.saveIfNeeded();
    ++serial_;
    return warnings;
}

void Store::sort(const juce::String& activeId)
{
    std::stable_sort(profiles_.begin(), profiles_.end(),
                     [](const Profile& a, const Profile& b) { return naturalCompare(a.name, b.name) < 0; });
    const int index = indexOf(activeId);
    active_ = index >= 0 ? index : 0;
}

int Store::indexOf(const juce::String& id) const
{
    for (std::size_t i = 0; i < profiles_.size(); ++i)
        if (profiles_[i].id == id) return static_cast<int>(i);
    return -1;
}

void Store::makeActive(int index)
{
    active_ = index;
    settings_.setValue(kActiveKey, active().id);
    settings_.saveIfNeeded();
    ++serial_;
}

bool Store::setActive(const juce::String& id)
{
    const int index = indexOf(id);
    if (index < 0) return false;
    flush();
    if (index != active_) makeActive(index);
    return true;
}

void Store::changed(const Profile& settings)
{
    if (profiles_.empty()) return;
    auto& p = profiles_[static_cast<std::size_t>(active_)];
    if (p.sameSettings(settings)) return;
    const auto id = p.id, name = p.name;
    p = settings;
    p.id = id;
    p.name = name;
    pendingId_ = id;
    startTimer(kSaveDelayMs);
}

void Store::flush()
{
    stopTimer();
    const int index = indexOf(pendingId_);
    if (index < 0) return;
    const auto& p = profiles_[static_cast<std::size_t>(index)];
    writeToken(p);
    if (write(p)) pendingId_.clear();
    else startTimer(10 * kSaveDelayMs); // (tried again; and with the next change)
}

bool Store::write(const Profile& profile)
{
    folder_.createDirectory();
    const auto file = fileFor(profile.name);
    if (!file.replaceWithText(juce::JSON::toString(toJson(profile)) + "\n")) {
        writeError_ = "Could not save the camera profile to " + file.getFullPathName() + ".";
        return false;
    }
    writeError_.clear();
    return true;
}

void Store::writeToken(const Profile& profile)
{
    const auto key = kTokenKeyPrefix + profile.id;
    if (profile.tickerToken.isEmpty()) {
        if (settings_.containsKey(key)) {
            settings_.removeValue(key);
            settings_.saveIfNeeded();
        }
        return;
    }
    // (Encrypting gives other bytes each time: only when it changed.)
    if (ticker::unprotectToken(settings_.getValue(key)) == profile.tickerToken) return;
    settings_.setValue(key, ticker::protectToken(profile.tickerToken));
    settings_.saveIfNeeded();
}

juce::String Store::checkName(const juce::String& name, const juce::String& exceptId) const
{
    const auto n = name.trim();
    if (n.isEmpty()) return "A profile needs a name.";
    if (n != name || n.endsWithChar('.') || juce::File::createLegalFileName(n) != n)
        return "A profile's name cannot contain \\ / : * ? \" < > | or end with a dot or a space.";
    if (n.length() > 64) return "That name is too long (64 characters at most).";
    static const juce::StringArray reserved{ "CON", "PRN", "AUX", "NUL", "COM1", "COM2", "COM3", "COM4", "COM5", "COM6", "COM7",
                                             "COM8", "COM9", "LPT1", "LPT2", "LPT3", "LPT4", "LPT5", "LPT6", "LPT7", "LPT8", "LPT9" };
    if (reserved.contains(n.upToFirstOccurrenceOf(".", false, false).trim(), true)) return "Windows does not allow \"" + n + "\" as a file name.";
    for (const auto& p : profiles_)
        if (p.id != exceptId && p.name.equalsIgnoreCase(n)) return "There is a profile called \"" + p.name + "\" already.";
    return {};
}

juce::String Store::uniqueName(const juce::String& base) const
{
    auto free = [this](const juce::String& n) {
        return std::none_of(profiles_.begin(), profiles_.end(), [&](const Profile& p) { return p.name.equalsIgnoreCase(n); })
               && !fileFor(n).exists();
    };
    if (free(base)) return base;
    for (int i = 2;; ++i)
        if (const auto n = base + " " + juce::String(i); free(n)) return n;
}

juce::String Store::create(const juce::String& name, const Profile& from)
{
    if (auto error = checkName(name); error.isNotEmpty()) return error;
    flush();
    Profile p = from;
    p.id = newId();
    p.name = name;
    if (!write(p)) return writeError_;
    writeToken(p);
    profiles_.push_back(p);
    sort(p.id);
    makeActive(active_);
    return {};
}

juce::String Store::duplicate(const juce::String& id)
{
    const int index = indexOf(id);
    if (index < 0) return "No such profile.";
    flush();
    const Profile from = profiles_[static_cast<std::size_t>(index)];
    return create(uniqueName(from.name + " copy"), from);
}

juce::String Store::rename(const juce::String& id, const juce::String& name)
{
    const int index = indexOf(id);
    if (index < 0) return "No such profile.";
    if (auto error = checkName(name, id); error.isNotEmpty()) return error;
    flush();
    auto& p = profiles_[static_cast<std::size_t>(index)];
    if (p.name == name) return {};
    const auto oldFile = fileFor(p.name);
    // Only the case changes: on Windows that is the same file, so move it out of the way first.
    const auto parked = folder_.getChildFile(id + ".renaming");
    const bool sameFile = p.name.equalsIgnoreCase(name);
    if (sameFile && !oldFile.moveFileTo(parked)) return "Could not rename " + oldFile.getFullPathName() + ".";
    const auto oldName = p.name;
    p.name = name;
    if (!write(p)) {
        p.name = oldName;
        if (sameFile) parked.moveFileTo(oldFile);
        return writeError_;
    }
    (sameFile ? parked : oldFile).deleteFile();
    const auto activeId = active().id;
    sort(activeId);
    ++serial_;
    return {};
}

juce::String Store::remove(const juce::String& id)
{
    const int index = indexOf(id);
    if (index < 0) return "No such profile.";
    if (profiles_.size() <= 1) return "The last profile cannot be deleted.";
    if (index == active_) flush();
    const auto& p = profiles_[static_cast<std::size_t>(index)];
    const auto file = fileFor(p.name);
    if (file.exists() && !file.moveToTrash() && !file.deleteFile()) return "Could not delete " + file.getFullPathName() + ".";
    settings_.removeValue(kTokenKeyPrefix + p.id);
    const bool wasActive = index == active_;
    const auto activeId = active().id;
    profiles_.erase(profiles_.begin() + index);
    if (wasActive) {
        makeActive(0);
    } else {
        sort(activeId);
        settings_.saveIfNeeded();
        ++serial_;
    }
    return {};
}

} // namespace camprofile
