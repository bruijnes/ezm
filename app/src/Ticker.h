// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#pragma once

#include <juce_graphics/juce_graphics.h>

#include <algorithm>
#include <atomic>
#include <functional>
#include <mutex>
#include <optional>
#include <vector>

// The ticker along the bottom of EZM Camera's image: short messages from a web portal,
// scrolling right to left in a dark band.
//
// The portal's API: GET {portal}/api/ticker with "Authorization: Bearer <token>" (and
// "If-None-Match: <etag>" once an ETag came). 200: JSON
//   {"messages":[{"id":"…","text":"…","created":"ISO-8601","expires":"ISO-8601 or null"}],
//    "updated":"ISO-8601"}
// with an ETag header; 304: unchanged; 401: the token is wrong.
//
// Feed polls that every kPollSeconds on a thread of its own. CameraOutput (VirtualCamera.h)
// asks it for the messages on the message thread, renders their text once into a strip
// image (renderStrip) and, for every camera frame, draws the band and the strip at the
// scroll position the clock gives (Track, drawBand), after the image was scaled; with the
// camera's Mirror on, the band is mirrored with the image.
namespace ticker {

// An example address, shown in the empty field: never asked (see portalOrNone).
inline constexpr const char* kDefaultPortal = "https://example.com";
inline constexpr int kPollSeconds = 10;
inline constexpr int kTimeoutMs = 8000;
// Bounds on what one answer may bring (a portal gone wrong must not exhaust memory).
inline constexpr std::size_t kMaxMessages = 50;
inline constexpr int kMaxTextLength = 300;
inline constexpr int kMaxStripWidth = 16384; // pixels; messages beyond it wait for others to expire

// The portal address to ask, trimmed; empty when none is set: nothing entered, the example
// address, or the portal earlier versions filled in by themselves (saved in their settings).
juce::String portalOrNone(const juce::String& address);

struct Message
{
    juce::String id;
    juce::String text;    // one line: whitespace (also newlines) collapsed to single spaces
    juce::Time created;
    std::optional<juce::Time> expires; // none: shows until the portal removes it
};

struct Parsed
{
    bool ok = false;
    juce::String error; // when not ok: what was wrong (no message text in it)
    std::vector<Message> messages;
    juce::String updated;
};

// Reads the portal's JSON. Messages without text are skipped; a message with an expiry
// that cannot be read is skipped too (rather than shown forever). At most kMaxMessages,
// each cut to kMaxTextLength characters.
Parsed parse(const juce::String& json);

// The messages to show at `now`: not expired and, with maxAgeHours > 0, posted at most that
// many hours ago (a message without a creation time is kept), in the portal's order.
std::vector<Message> active(const std::vector<Message>& messages, juce::Time now, int maxAgeHours = 0);

// How long the ticker shows a message after it was posted: the choices (0: until the
// portal removes it or it expires), and the default.
inline constexpr int kMaxAgeChoices[] = { 1, 4, 12, 24, 48, 0 };
inline constexpr int kDefaultMaxAgeHours = 24;
juce::StringArray texts(const std::vector<Message>& messages);

enum class Speed
{
    Slow,
    Normal,
    Fast
};
Speed speedFromName(const juce::String& name); // "slow", "normal", "fast" (anything else: normal)
const char* speedName(Speed speed);
// Pixels per second for a frame of that height (the same share of the width per second
// at every size).
double pixelsPerSecond(Speed speed, int frameHeight);

// The band: about 8.5 % of the frame's height, at its bottom.
int bandHeight(int frameHeight);

// The text on a transparent strip of the band's height: the messages joined with " • ",
// and one more separator at the end, so that strips placed end to end read on. Its width
// is one loop of the ticker. Null when there is no text.
juce::Image renderStrip(const juce::StringArray& texts, int bandHeight);

// Where the strips sit as the ticker scrolls. Track positions are pixels; the scroll
// position grows with time (pixelsPerSecond x seconds) and the frame's left edge is at
// that position. Strips are laid end to end: a new one is appended when the last one's
// end comes within the frame, with the strip current at that moment. So a new set of
// messages starts at the next loop boundary, after what is on screen, without a jump.
class Track
{
public:
    struct Segment
    {
        double start = 0; // track position of its left edge
        double width = 0;
        juce::uint64 strip = 0; // which strip (the caller's id)
    };

    // Moves to scroll position `position` for a frame `viewWidth` wide; `strip`/`stripWidth`
    // is the strip to append from now on (width <= 0: none, nothing new enters). The first
    // strip enters at the frame's right edge.
    void update(double position, double viewWidth, juce::uint64 strip, double stripWidth);
    void clear() { segments_.clear(); }
    bool empty() const noexcept { return segments_.empty(); }
    const std::vector<Segment>& segments() const noexcept { return segments_; }

private:
    std::vector<Segment> segments_;
};

// The scroll position from a steady clock: pixels per second times the time that passed,
// so the speed is the same at any frame rate. A speed change continues from where the
// ticker is. A gap longer than kMaxStepSeconds (a stall, the computer slept) counts as
// that much, so the text does not leap.
class Scroll
{
public:
    static constexpr double kMaxStepSeconds = 0.25;
    void reset() noexcept { started_ = false; position_ = 0; }
    // seconds: a steady clock's reading. Returns the new position.
    double advance(double seconds, double pixelsPerSecond) noexcept
    {
        if (started_) position_ += pixelsPerSecond * std::clamp(seconds - last_, 0.0, kMaxStepSeconds);
        started_ = true;
        last_ = seconds;
        return position_;
    }
    double position() const noexcept { return position_; }

private:
    bool started_ = false;
    double last_ = 0, position_ = 0;
};

// Draws the band over the bottom of `frame` (ARGB) and the strips in it, each at
// x = segment.start - position (sub-pixel: the motion stays even at any speed).
// `stripFor` maps a segment's strip id to its image (null: skipped). With `mirror` the band
// is flipped with the frame (whose image is mirrored already): the camera's Mirror is for
// apps that show the camera mirrored, which then show the text the right way round.
void drawBand(juce::Image& frame, const std::vector<Track::Segment>& segments, double position,
              const std::function<juce::Image(juce::uint64)>& stripFor, bool mirror = false);

// Flips rows [top, top + rows) of an ARGB image left-right in place.
void flipRows(juce::Image& image, int top, int rows);

// What the ticker shows: the standard message (when set) first, then the portal's.
juce::StringArray withStandard(const juce::String& standard, const juce::StringArray& texts);

// The portal's state, for the settings dialog.
enum class Status
{
    Off,         // the ticker is off: not polling
    NoPortal,    // no portal address entered: nothing is asked
    NoToken,     // no access token entered
    Connecting,  // no answer yet
    Connected,   // the last poll worked
    BadToken,    // 401 / 403
    Unreachable, // no connection / timeout
    BadAnswer,   // another HTTP status, or JSON that cannot be read
};
juce::String describe(Status status);

// Asks the portal every kPollSeconds on its own thread while it runs. Network errors keep
// the last messages. Thread-safe; the token never goes to a log or an error text.
class Feed final : private juce::Thread
{
public:
    Feed();
    ~Feed() override;

    // Starts or stops polling. Starting with other settings, or changing them while it
    // runs, asks again at once. Without a portal (portalOrNone) it makes no request.
    void configure(bool run, const juce::String& address, const juce::String& token);

    struct Snapshot
    {
        std::vector<Message> messages; // as last received (expired ones included)
        juce::uint64 serial = 0;       // changes whenever `messages` does
        Status status = Status::Off;
        juce::String detail;     // e.g. "HTTP 500"
        juce::Time lastUpdate;   // last successful answer (200 or 304); 0: none
        juce::Time lastAttempt;
    };
    Snapshot snapshot() const;
    juce::uint64 serial() const noexcept { return serial_.load(); }

    // The request's URL for a portal address (trailing slashes ignored).
    static juce::String endpoint(const juce::String& portal);

private:
    void run() override;
    void poll();

    mutable std::mutex mutex_;
    bool running_ = false;
    juce::String portal_, token_;
    juce::uint64 configSerial_ = 0;
    Snapshot state_;
    juce::String etag_;
    juce::WebInputStream* request_ = nullptr; // the request in flight (cancelled on change or exit)
    std::atomic<juce::uint64> serial_{ 0 };
};

// The access token as stored in EZM's settings: on Windows encrypted for the signed-in
// user (DPAPI), so that a copy of the settings file does not give it away; where Windows
// cannot (DPAPI fails in some remote or service logons), only Base64-encoded.
juce::String protectToken(const juce::String& token);
juce::String unprotectToken(const juce::String& stored);

} // namespace ticker
