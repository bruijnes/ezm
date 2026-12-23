// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#include "Ticker.h"

#include <EzmTheme.h>

#include <algorithm>
#include <cmath>

#if JUCE_WINDOWS
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <dpapi.h>
#pragma comment(lib, "crypt32.lib")
#endif

namespace ticker {

namespace {

// One line: control characters and runs of whitespace become single spaces.
juce::String oneLine(const juce::String& text)
{
    juce::String out;
    out.preallocateBytes(text.getNumBytesAsUTF8());
    bool space = false;
    for (auto p = text.getCharPointer(); !p.isEmpty();) {
        const auto c = p.getAndAdvance();
        if (juce::CharacterFunctions::isWhitespace(c) || c < 0x20 || c == 0x7f) {
            space = true;
            continue;
        }
        if (space && out.isNotEmpty()) out << ' ';
        space = false;
        out << juce::String::charToString(c);
    }
    return out;
}

// ISO-8601 to a time; nullopt when it cannot be read (JUCE gives the epoch then).
std::optional<juce::Time> readTime(const juce::var& value)
{
    if (!value.isString()) return std::nullopt;
    const auto text = value.toString().trim();
    if (text.length() < 10) return std::nullopt;
    const auto time = juce::Time::fromISO8601(text);
    if (time.toMilliseconds() == 0) return std::nullopt;
    return time;
}

juce::Font stripFont(int bandHeight)
{
#if JUCE_WINDOWS
    const juce::String name = "Segoe UI"; // Windows' own UI font: plain and very legible
#else
    const juce::String name = juce::Font::getDefaultSansSerifFontName();
#endif
    return juce::Font(juce::FontOptions(name, static_cast<float>(bandHeight) * 0.5f, juce::Font::plain));
}

// The host in an address, in lower case; the scheme may be missing.
juce::String hostOf(const juce::String& address)
{
    auto host = address.trim();
    if (host.contains("://")) host = host.fromFirstOccurrenceOf("://", false, false);
    const int end = host.indexOfAnyOf("/\\?#");
    if (end >= 0) host = host.substring(0, end);
    if (host.containsChar('@')) host = host.fromLastOccurrenceOf("@", false, false);
    return host.upToFirstOccurrenceOf(":", false, false).trimCharactersAtEnd(".").toLowerCase();
}

} // namespace

juce::String portalOrNone(const juce::String& address)
{
    const auto host = hostOf(address);
    // The second is the default of versions up to 0.2.54.
    if (host.isEmpty() || host == hostOf(kDefaultPortal) || host == "discord.vic.ci") return {};
    return address.trim();
}

Parsed parse(const juce::String& json)
{
    Parsed result;
    juce::var root;
    if (const auto r = juce::JSON::parse(json, root); r.failed()) {
        result.error = "not JSON";
        return result;
    }
    if (!root.isObject()) {
        result.error = "not a JSON object";
        return result;
    }
    const auto& list = root["messages"];
    if (!list.isArray()) {
        result.error = "no \"messages\" list";
        return result;
    }
    for (const auto& item : *list.getArray()) {
        if (result.messages.size() >= kMaxMessages) break;
        if (!item.isObject()) continue;
        Message m;
        m.id = item["id"].toString();
        m.text = oneLine(item["text"].toString());
        if (m.text.isEmpty()) continue;
        if (m.text.length() > kMaxTextLength)
            m.text = m.text.substring(0, kMaxTextLength - 1).trimEnd() + juce::String::fromUTF8("\xe2\x80\xa6"); // …
        if (const auto created = readTime(item["created"])) m.created = *created;
        const auto& expires = item["expires"];
        // null, absent or "": no expiry
        if (!expires.isVoid() && !expires.isUndefined() && !(expires.isString() && expires.toString().trim().isEmpty())) {
            const auto when = readTime(expires);
            if (!when) continue;
            m.expires = *when;
        }
        result.messages.push_back(std::move(m));
    }
    result.updated = root["updated"].toString();
    result.ok = true;
    return result;
}

std::vector<Message> active(const std::vector<Message>& messages, juce::Time now, int maxAgeHours)
{
    std::vector<Message> out;
    for (const auto& m : messages) {
        if (m.expires && *m.expires <= now) continue;
        if (maxAgeHours > 0 && m.created.toMilliseconds() != 0
            && now - m.created >= juce::RelativeTime::hours(maxAgeHours))
            continue;
        out.push_back(m);
    }
    return out;
}

juce::StringArray texts(const std::vector<Message>& messages)
{
    juce::StringArray out;
    for (const auto& m : messages) out.add(m.text);
    return out;
}

Speed speedFromName(const juce::String& name)
{
    if (name == "slow") return Speed::Slow;
    if (name == "fast") return Speed::Fast;
    return Speed::Normal;
}

const char* speedName(Speed speed)
{
    switch (speed) {
    case Speed::Slow: return "slow";
    case Speed::Fast: return "fast";
    case Speed::Normal: break;
    }
    return "normal";
}

double pixelsPerSecond(Speed speed, int frameHeight)
{
    // At 720p: a 1280-pixel line crosses in about 21, 13 and 8.5 seconds.
    const double at720 = speed == Speed::Slow ? 60.0 : speed == Speed::Fast ? 150.0 : 100.0;
    return at720 * frameHeight / 720.0;
}

int bandHeight(int frameHeight) { return std::max(12, juce::roundToInt(frameHeight * 0.085)); }

juce::Image renderStrip(const juce::StringArray& texts, int band)
{
    if (texts.isEmpty() || band <= 0) return {};
    const auto font = stripFont(band);
    const float gap = font.getHeight() * 0.85f;      // each side of the separator
    const float dot = std::max(3.0f, font.getHeight() * 0.16f);
    const float separator = 2.0f * gap + dot;

    // Lay out first: the width is the loop's length.
    struct Piece
    {
        juce::String text;
        float x, width;
    };
    std::vector<Piece> pieces;
    float x = 0;
    for (const auto& text : texts) {
        if (text.isEmpty()) continue;
        const float w = std::ceil(juce::GlyphArrangement::getStringWidth(font, text));
        if (x + w + separator > static_cast<float>(kMaxStripWidth)) break; // the rest waits (kMaxStripWidth)
        pieces.push_back({ text, x, w });
        x += w + separator;
    }
    if (pieces.empty()) return {};
    const int width = static_cast<int>(std::ceil(x));

    juce::Image strip(juce::Image::ARGB, width, band, true, juce::SoftwareImageType());
    juce::Graphics g(strip);
    g.setFont(font);
    const float centreY = static_cast<float>(band) * 0.5f;
    for (const auto& p : pieces) {
        g.setColour(juce::Colours::white);
        g.drawText(p.text, juce::Rectangle<float>(p.x, 0.0f, p.width + 2.0f, static_cast<float>(band)),
                   juce::Justification::centredLeft, false);
        g.setColour(ezm::theme::accent);
        g.fillEllipse(p.x + p.width + gap, centreY - dot * 0.5f, dot, dot);
    }
    return strip;
}

void Track::update(double position, double viewWidth, juce::uint64 strip, double stripWidth)
{
    // Gone past the left edge.
    segments_.erase(std::remove_if(segments_.begin(), segments_.end(),
                                   [position](const Segment& s) { return s.start + s.width <= position; }),
                    segments_.end());
    if (stripWidth <= 0) return;
    const double right = position + viewWidth;
    double next = segments_.empty() ? right : segments_.back().start + segments_.back().width;
    while (next <= right) {
        segments_.push_back({ next, stripWidth, strip });
        next += stripWidth;
    }
}

void flipRows(juce::Image& image, int top, int rows)
{
    top = std::clamp(top, 0, image.getHeight());
    rows = std::clamp(rows, 0, image.getHeight() - top);
    if (!image.isValid() || rows == 0 || image.getFormat() != juce::Image::ARGB) return;
    const juce::Image::BitmapData data(image, 0, top, image.getWidth(), rows, juce::Image::BitmapData::readWrite);
    for (int y = 0; y < rows; ++y) {
        auto* line = reinterpret_cast<juce::uint32*>(data.getLinePointer(y));
        std::reverse(line, line + image.getWidth());
    }
}

juce::StringArray withStandard(const juce::String& standard, const juce::StringArray& texts)
{
    juce::StringArray all;
    if (standard.trim().isNotEmpty()) all.add(standard.trim());
    all.addArray(texts);
    return all;
}

void drawBand(juce::Image& frame, const std::vector<Track::Segment>& segments, double position,
              const std::function<juce::Image(juce::uint64)>& stripFor, bool mirror)
{
    if (!frame.isValid()) return;
    const int band = bandHeight(frame.getHeight());
    const auto area = frame.getBounds().removeFromBottom(band);
    // Mirrored: unflip the image under the band, draw, and flip the whole band back.
    if (mirror) flipRows(frame, area.getY(), band);
    struct FlipBack
    {
        juce::Image& frame;
        bool mirror;
        int top, rows;
        ~FlipBack() { if (mirror) flipRows(frame, top, rows); }
    } flipBack{ frame, mirror, area.getY(), band };
    juce::Graphics g(frame);
    g.setColour(ezm::theme::background.withAlpha(0.82f));
    g.fillRect(area);
    // A thin accent line along its top edge.
    g.setColour(ezm::theme::accent.withAlpha(0.9f));
    g.fillRect(area.withHeight(std::max(1, band / 30)));

    g.reduceClipRegion(area);
    g.setImageResamplingQuality(juce::Graphics::mediumResamplingQuality);
    const double width = frame.getWidth();
    for (const auto& s : segments) {
        const double x = s.start - position;
        if (x >= width || x + s.width <= 0) continue;
        const auto strip = stripFor(s.strip);
        if (!strip.isValid()) continue;
        g.drawImageTransformed(strip, juce::AffineTransform::translation(static_cast<float>(x), static_cast<float>(area.getY())));
    }
}

juce::String describe(Status status)
{
    switch (status) {
    case Status::Off: return "Off";
    case Status::NoPortal: return "No portal set yet";
    case Status::NoToken: return "No access token";
    case Status::Connecting: return "Connecting...";
    case Status::Connected: return "Connected";
    case Status::BadToken: return "Access token refused";
    case Status::Unreachable: return "Portal unreachable";
    case Status::BadAnswer: return "Unexpected answer from the portal";
    }
    return {};
}

// ---------------------------------------------------------------------------------------

Feed::Feed() : juce::Thread("EZM Ticker") { startThread(juce::Thread::Priority::low); }

Feed::~Feed()
{
    signalThreadShouldExit();
    {
        const std::lock_guard lock(mutex_);
        if (request_ != nullptr) request_->cancel();
    }
    notify();
    stopThread(kTimeoutMs + 2000);
}

juce::String Feed::endpoint(const juce::String& portal)
{
    auto base = portal.trim();
    while (base.endsWithChar('/')) base = base.dropLastCharacters(1);
    return base + "/api/ticker";
}

void Feed::configure(bool run, const juce::String& address, const juce::String& token)
{
    const auto portal = portalOrNone(address);
    {
        const std::lock_guard lock(mutex_);
        const bool changed = portal != portal_ || token != token_;
        if (run == running_ && !changed) return;
        if (changed) {
            portal_ = portal;
            token_ = token;
            etag_.clear();
            // Messages from another portal (or for another token) no longer hold.
            if (!state_.messages.empty()) {
                state_.messages.clear();
                state_.serial = ++serial_;
            }
            state_.lastUpdate = {};
        }
        running_ = run;
        ++configSerial_;
        state_.status = !run ? Status::Off : portal_.isEmpty() ? Status::NoPortal : token_.isEmpty() ? Status::NoToken : Status::Connecting;
        state_.detail.clear();
        if (request_ != nullptr) request_->cancel(); // an answer for the old settings is not wanted
    }
    notify();
}

Feed::Snapshot Feed::snapshot() const
{
    const std::lock_guard lock(mutex_);
    return state_;
}

void Feed::run()
{
    while (!threadShouldExit()) {
        bool running;
        juce::uint64 config;
        {
            const std::lock_guard lock(mutex_);
            running = running_;
            config = configSerial_;
        }
        if (!running) {
            wait(-1); // until configure() starts it
            continue;
        }
        poll();
        // kPollSeconds until the next poll; sooner only when the settings changed since this
        // one (a wake-up for settings it already used does not ask twice).
        const auto due = juce::Time::getMillisecondCounter() + static_cast<juce::uint32>(kPollSeconds * 1000);
        while (!threadShouldExit()) {
            const auto now = juce::Time::getMillisecondCounter();
            if (static_cast<juce::int32>(due - now) <= 0) break;
            wait(static_cast<int>(due - now));
            const std::lock_guard lock(mutex_);
            if (configSerial_ != config) break;
        }
    }
}

void Feed::poll()
{
    juce::String portal, token, etag;
    juce::uint64 config;
    {
        const std::lock_guard lock(mutex_);
        if (!running_) return; // turned off meanwhile
        portal = portal_;
        token = token_;
        etag = etag_;
        config = configSerial_;
        if (portal.isEmpty()) { // nowhere to ask, and nowhere for the token to go
            state_.status = Status::NoPortal;
            return;
        }
        state_.lastAttempt = juce::Time::getCurrentTime();
        if (token.isEmpty()) {
            state_.status = Status::NoToken;
            return;
        }
    }
    // Only these schemes: the token must not go anywhere else.
    const auto address = endpoint(portal);
    if (!address.startsWithIgnoreCase("https://") && !address.startsWithIgnoreCase("http://")) {
        const std::lock_guard lock(mutex_);
        if (config == configSerial_) {
            state_.status = Status::BadAnswer;
            state_.detail = "the portal address must start with https://";
        }
        return;
    }

    juce::String headers = "Authorization: Bearer " + token + "\r\nAccept: application/json\r\n";
    if (etag.isNotEmpty()) headers << "If-None-Match: " << etag << "\r\n";
    juce::WebInputStream stream(juce::URL(address), false);
    // No redirects: the Authorization header would follow them to wherever they point.
    stream.withExtraHeaders(headers).withConnectionTimeout(kTimeoutMs).withNumRedirectsToFollow(0);
    {
        const std::lock_guard lock(mutex_);
        if (config != configSerial_ || threadShouldExit()) return;
        request_ = &stream;
    }
    const bool connected = stream.connect(nullptr) && !stream.isError();
    const int code = connected ? stream.getStatusCode() : 0;
    juce::String body, newEtag;
    if (code == 200) {
        newEtag = stream.getResponseHeaders()["ETag"];
        juce::MemoryOutputStream out;
        char buffer[8192];
        constexpr juce::int64 kMaxBody = 1 << 20; // 1 MB: far more than kMaxMessages need
        while (!stream.isExhausted() && out.getDataSize() < static_cast<std::size_t>(kMaxBody)) {
            const int n = stream.read(buffer, sizeof buffer);
            if (n <= 0) break;
            out.write(buffer, static_cast<std::size_t>(n));
        }
        body = out.toUTF8();
    }
    const auto parsed = code == 200 ? parse(body) : Parsed{};

    const std::lock_guard lock(mutex_);
    request_ = nullptr;
    if (config != configSerial_) return; // the settings changed meanwhile: ask again (notified)
    state_.detail.clear();
    const auto now = juce::Time::getCurrentTime();
    if (!connected) {
        state_.status = Status::Unreachable; // keep showing what came last
    } else if (code == 304) {
        state_.status = Status::Connected;
        state_.lastUpdate = now;
    } else if (code == 200 && parsed.ok) {
        state_.status = Status::Connected;
        state_.lastUpdate = now;
        state_.messages = parsed.messages;
        state_.serial = ++serial_;
        etag_ = newEtag;
    } else if (code == 200) {
        state_.status = Status::BadAnswer;
        state_.detail = parsed.error;
    } else if (code == 401 || code == 403) {
        state_.status = Status::BadToken;
        etag_.clear();
        if (!state_.messages.empty()) { // no longer allowed to show them
            state_.messages.clear();
            state_.serial = ++serial_;
        }
    } else {
        state_.status = Status::BadAnswer;
        state_.detail = "HTTP " + juce::String(code);
    }
}

// ---------------------------------------------------------------------------------------

namespace {

// Base64 only: where Windows cannot encrypt for the user (DPAPI fails in some service or
// remote logons) and off Windows (tests). The settings file is the user's own either way.
juce::String encodePlain(const juce::String& token) { return "plain:" + juce::Base64::toBase64(token); }

juce::String decodePlain(const juce::String& stored)
{
    juce::MemoryOutputStream raw;
    if (!juce::Base64::convertFromBase64(raw, stored.substring(6))) return {};
    return raw.toString();
}

#if JUCE_WINDOWS
juce::String encrypt(const juce::String& token)
{
    const auto utf8 = token.toRawUTF8();
    DATA_BLOB in{ static_cast<DWORD>(token.getNumBytesAsUTF8()), reinterpret_cast<BYTE*>(const_cast<char*>(utf8)) };
    DATA_BLOB out{};
    if (!CryptProtectData(&in, L"EZM ticker", nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)) return {};
    const auto encoded = juce::Base64::toBase64(out.pbData, out.cbData);
    LocalFree(out.pbData);
    return "dpapi:" + encoded;
}

juce::String decrypt(const juce::String& stored)
{
    juce::MemoryOutputStream raw;
    if (!juce::Base64::convertFromBase64(raw, stored.substring(6))) return {};
    DATA_BLOB in{ static_cast<DWORD>(raw.getDataSize()), static_cast<BYTE*>(const_cast<void*>(raw.getData())) };
    DATA_BLOB out{};
    if (!CryptUnprotectData(&in, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)) return {};
    const auto token = juce::String::fromUTF8(reinterpret_cast<const char*>(out.pbData), static_cast<int>(out.cbData));
    SecureZeroMemory(out.pbData, out.cbData);
    LocalFree(out.pbData);
    return token;
}
#else
juce::String encrypt(const juce::String&) { return {}; }
juce::String decrypt(const juce::String&) { return {}; }
#endif

} // namespace

juce::String protectToken(const juce::String& token)
{
    if (token.isEmpty()) return {};
    if (auto encrypted = encrypt(token); encrypted.isNotEmpty()) return encrypted;
    return encodePlain(token);
}

juce::String unprotectToken(const juce::String& stored)
{
    if (stored.startsWith("dpapi:")) return decrypt(stored);
    if (stored.startsWith("plain:")) return decodePlain(stored);
    return {};
}

} // namespace ticker
