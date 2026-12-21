// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#pragma once

#include "Away.h"
#include "CameraTransition.h"
#include "Overlay.h"
#include "Ticker.h"
#include "CameraSource.h"
#include "Webcam.h"

#include <juce_data_structures/juce_data_structures.h>
#include <juce_events/juce_events.h>

#include <vector>

// EZM Camera's profiles: named sets of all its video settings (the sources, fit and mirror,
// the transition, the away image, the overlay and the ticker), one of them active. What the
// person changes in the Camera menu, its dialogs and the buttons under the preview changes
// the active profile; switching to another applies all of it at once (CameraOutput).
//
// Each profile is a JSON file in "Camera profiles" next to EZM's settings file
// (%APPDATA%\Deep Media\EZM\Camera profiles\<name>.json), readable and easy to back up or
// copy; the file's name is the profile's name. The ticker's access token is a secret: it is
// never written to the file but kept in EZM's settings, encrypted for this Windows user
// (ticker::protectToken), under the profile's id ("cameraProfileToken.<id>"). A copied
// file is a new profile (a new id) and needs its token entered again. EZM's settings hold
// the active profile's id.
namespace camprofile {

using VirtualCamera::Fit;
using VirtualCamera::Source;

// One of a profile's two sources (primary, secondary): what it is, and what it needs.
// The image is also browser video's fallback (it shows while no video arrives).
struct SourceSpec
{
    Source kind = Source::Image;
    juce::File image;
    webcam::Device webcam;
    juce::String webcamFormat; // webcam::describe (empty: Auto)

    bool operator==(const SourceSpec& o) const
    {
        return kind == o.kind && image == o.image && webcam.name == o.webcam.name && webcam.link == o.webcam.link
               && webcamFormat == o.webcamFormat;
    }
    bool operator!=(const SourceSpec& o) const { return !(*this == o); }
};

struct Profile
{
    juce::String id;   // stable (survives a rename); the token is kept under it
    juce::String name; // the file's name

    SourceSpec primary;
    bool hasSecondary = false;
    SourceSpec secondary;
    Fit fit = Fit::Fill;
    bool mirror = false;
    int transitionMs = transition::kDefaultMs;

    bool awayOn = false;
    juce::File awayImage;
    int awayMinutes = away::kDefaultMinutes;

    bool overlayOn = false;
    bool overlayWebcamOnly = true; // over the webcam's picture alone, not the other sources or the away image
    juce::File overlayImage;
    Fit overlayFit = Fit::Fit;
    overlay::KeySettings overlayKey;

    bool tickerOn = false;
    juce::String tickerPortal{ ticker::kDefaultPortal };
    juce::String tickerToken; // in memory only (see above)
    juce::String tickerStandard;
    ticker::Speed tickerSpeed = ticker::Speed::Normal;
    int tickerHours = ticker::kDefaultMaxAgeHours;

    // Everything but the id and the name (the token included).
    bool sameSettings(const Profile& o) const;
};

bool sameKey(const overlay::KeySettings& a, const overlay::KeySettings& b);
// The same picture source on air: the same kind and, for an image its file, for a webcam its
// device (webcam::sameDevice; whatever the format). Browser video is one source.
bool sameSource(const SourceSpec& a, const SourceSpec& b);

// "Webcam · C920", "Browser", "logo.png", "(none)": for the buttons under the preview.
juce::String shortName(const SourceSpec& spec);
juce::String shortName(const Profile& profile, int slot); // 0: primary, 1: secondary ("(none)" without one)

// The JSON object of a profile (never the token), and back: missing or invalid fields keep
// their defaults (out-of-range numbers made sane). false (with why) when it is no profile.
juce::var toJson(const Profile& profile);
bool fromJson(const juce::var& json, Profile& profile, juce::String& error);

// The camera settings of versions before profiles (flat keys in EZM's settings), as a
// profile: the source shown then becomes the primary, and the other one that was set up
// (the image, else the webcam) the secondary.
Profile fromFlatSettings(const juce::PropertiesFile& settings);

// A new random id (16 hex digits).
juce::String newId();

// The profiles on disk and which is active. Changes to the active profile (changed) are
// written a second after the last one (flush writes them now; also on switching, and when
// the store goes).
class Store final : private juce::Timer
{
public:
    static constexpr const char* kActiveKey = "cameraProfile";             // the active profile's id
    static constexpr const char* kMigratedKey = "cameraProfilesMigrated";  // the flat settings became "Default"
    static constexpr const char* kTokenKeyPrefix = "cameraProfileToken.";  // + id: ticker::protectToken
    static constexpr const char* kDefaultName = "Default";
    static constexpr int kSaveDelayMs = 1000;

    // folder: where the profile files go ("Camera profiles" next to the settings file).
    Store(juce::PropertiesFile& settings, juce::File folder);
    ~Store() override;

    static juce::File defaultFolder(const juce::PropertiesFile& settings);

    // Reads the folder: on the first start with profiles the flat settings become "Default";
    // a file that cannot be read is set aside (renamed *.corrupt) and skipped; without any
    // profile a "Default" one is made. Returns what the person should be told (once).
    juce::StringArray load();

    const std::vector<Profile>& profiles() const noexcept { return profiles_; } // by name
    int activeIndex() const noexcept { return active_; }
    const Profile& active() const { return profiles_[static_cast<std::size_t>(active_)]; }
    int indexOf(const juce::String& id) const;
    // Changes on every switch, create, rename and delete (for the UI to notice).
    juce::uint64 serial() const noexcept { return serial_; }

    // Makes another profile active (the pending changes of the old one are written first).
    // false: no such profile.
    bool setActive(const juce::String& id);
    // The active profile's settings now (its id and name stay): written soon.
    void changed(const Profile& settings);
    void flush();

    // An error for the person, or empty. A name must be usable as a file name and not taken.
    juce::String checkName(const juce::String& name, const juce::String& exceptId = {}) const;
    // A new profile with `from`'s settings (the token too), made active. Returns an error or "".
    juce::String create(const juce::String& name, const Profile& from);
    juce::String rename(const juce::String& id, const juce::String& name);
    // A copy named "<name> copy" (" 2", ...), made active.
    juce::String duplicate(const juce::String& id);
    // Never the last one; the active one's place goes to the first of the others.
    juce::String remove(const juce::String& id);
    juce::String uniqueName(const juce::String& base) const;

    const juce::File& folder() const noexcept { return folder_; }
    juce::File fileFor(const juce::String& name) const;
    // A write that failed (the next one tries again); for a warning once.
    const juce::String& lastWriteError() const noexcept { return writeError_; }

private:
    void timerCallback() override { flush(); }
    bool write(const Profile& profile);
    void writeToken(const Profile& profile);
    void sort(const juce::String& activeId);
    void makeActive(int index);

    juce::PropertiesFile& settings_;
    juce::File folder_;
    std::vector<Profile> profiles_;
    int active_ = 0;
    juce::String pendingId_; // the profile with changes not written yet
    juce::uint64 serial_ = 1;
    juce::String writeError_;
};

} // namespace camprofile
