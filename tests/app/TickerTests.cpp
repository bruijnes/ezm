// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#include "../Test.h"

#include "Ticker.h"

namespace {

juce::Time at(const char* iso) { return juce::Time::fromISO8601(iso); }

// The brightest pixel's x in row y of x0..x1 (the strip's text is white).
int brightestX(const juce::Image& image, int y, int x0, int x1)
{
    int best = -1, bestValue = -1;
    for (int x = x0; x < x1; ++x) {
        const auto c = image.getPixelAt(x, y);
        const int v = c.getRed() + c.getGreen() + c.getBlue();
        if (v > bestValue) {
            bestValue = v;
            best = x;
        }
    }
    return best;
}

} // namespace

TEST_CASE("ticker: parses the portal's messages")
{
    const auto p = ticker::parse(R"({"messages":[
        {"id":"a","text":"Welcome to the stream","created":"2026-12-12T10:00:00Z","expires":null},
        {"id":"b","text":"  Two\nlines\tand   spaces ","created":"2026-12-12T10:01:00.250Z","expires":"2026-12-12T12:00:00Z"},
        {"id":"c","text":"no expiry field","created":"2026-12-12T10:02:00+01:00"},
        {"id":"d","text":"empty expiry","expires":""}
      ],"updated":"2026-12-12T10:02:00Z"})");
    CHECK(p.ok);
    CHECK(p.messages.size() == 4);
    CHECK(p.messages[0].id == "a");
    CHECK(p.messages[0].text == "Welcome to the stream");
    CHECK(!p.messages[0].expires.has_value());
    CHECK(p.messages[0].created == at("2026-12-12T10:00:00Z"));
    CHECK(p.messages[1].text == "Two lines and spaces");
    CHECK(p.messages[1].expires.has_value() && *p.messages[1].expires == at("2026-12-12T12:00:00Z"));
    CHECK(!p.messages[2].expires.has_value());
    CHECK(p.messages.size() == 4 && !p.messages[3].expires.has_value());
    CHECK(p.updated == "2026-12-12T10:02:00Z");
}

TEST_CASE("ticker: empty, malformed and odd answers")
{
    const auto empty = ticker::parse(R"({"messages":[],"updated":"2026-12-12T10:00:00Z"})");
    CHECK(empty.ok && empty.messages.empty());

    CHECK(!ticker::parse("").ok);
    CHECK(!ticker::parse("<html>502 Bad Gateway</html>").ok);
    CHECK(!ticker::parse(R"({"messages":)").ok);
    CHECK(!ticker::parse(R"([1,2,3])").ok);
    CHECK(!ticker::parse(R"({"updated":"x"})").ok);
    CHECK(!ticker::parse(R"({"messages":"hello"})").ok);

    // Items that are not usable are skipped, the rest stays.
    const auto mixed = ticker::parse(R"({"messages":[
        42, "text", {"id":"empty","text":"   "}, {"id":"notext"},
        {"id":"badexpiry","text":"never shown","expires":"tomorrow"},
        {"id":"ok","text":"shown","expires":null}]})");
    CHECK(mixed.ok);
    CHECK(mixed.messages.size() == 1);
    CHECK(mixed.messages.size() == 1 && mixed.messages[0].id == "ok");

    // Bounds: at most kMaxMessages, each at most kMaxTextLength characters.
    juce::String many = R"({"messages":[)";
    for (int i = 0; i < 80; ++i) many << (i ? "," : "") << R"({"id":")" << i << R"(","text":")" << juce::String::repeatedString("x", 1000) << R"("})";
    many << "]}";
    const auto big = ticker::parse(many);
    CHECK(big.ok);
    CHECK(big.messages.size() == ticker::kMaxMessages);
    CHECK(big.messages.front().text.length() == ticker::kMaxTextLength);
}

TEST_CASE("ticker: expired messages are left out")
{
    const auto p = ticker::parse(R"({"messages":[
        {"id":"past","text":"gone","expires":"2026-12-12T09:00:00Z"},
        {"id":"forever","text":"stays","expires":null},
        {"id":"later","text":"until noon","expires":"2026-12-12T12:00:00Z"}]})");
    CHECK(p.ok && p.messages.size() == 3);
    const auto morning = ticker::active(p.messages, at("2026-12-12T10:00:00Z"));
    CHECK(morning.size() == 2);
    CHECK(ticker::texts(morning).joinIntoString("|") == "stays|until noon");
    const auto afternoon = ticker::active(p.messages, at("2026-12-12T13:00:00Z"));
    CHECK(afternoon.size() == 1 && afternoon[0].id == "forever");
    CHECK(ticker::active(p.messages, at("2026-12-12T12:00:00Z")).size() == 1); // expires at that instant
}

TEST_CASE("ticker: messages show for a set time after they were posted")
{
    const auto p = ticker::parse(R"({"messages":[
        {"id":"old","text":"yesterday","created":"2026-12-11T09:00:00Z","expires":null},
        {"id":"new","text":"this morning","created":"2026-12-12T08:00:00Z","expires":null},
        {"id":"undated","text":"no time","expires":null}]})");
    CHECK(p.ok && p.messages.size() == 3);
    const auto now = at("2026-12-12T10:00:00Z");
    CHECK(ticker::active(p.messages, now).size() == 3); // no limit
    CHECK(ticker::texts(ticker::active(p.messages, now, 24)).joinIntoString("|") == "this morning|no time");
    CHECK(ticker::active(p.messages, now, 2).size() == 1); // posted exactly 2 hours ago: gone
    CHECK(ticker::active(p.messages, at("2026-12-12T09:59:59Z"), 2).size() == 2);
    CHECK(ticker::active(p.messages, at("2026-12-12T09:00:00Z"), 24).size() == 2); // 24 h to the second
}

TEST_CASE("ticker: endpoint, speeds and band size")
{
    CHECK(ticker::Feed::endpoint("https://example.com") == "https://example.com/api/ticker");
    CHECK(ticker::Feed::endpoint(" https://example.org/portal/ ") == "https://example.org/portal/api/ticker");
    CHECK(ticker::speedFromName("slow") == ticker::Speed::Slow);
    CHECK(ticker::speedFromName("fast") == ticker::Speed::Fast);
    CHECK(ticker::speedFromName("bogus") == ticker::Speed::Normal);
    CHECK(juce::String(ticker::speedName(ticker::Speed::Fast)) == "fast");
    CHECK(ticker::pixelsPerSecond(ticker::Speed::Slow, 720) < ticker::pixelsPerSecond(ticker::Speed::Normal, 720));
    CHECK(ticker::pixelsPerSecond(ticker::Speed::Normal, 720) < ticker::pixelsPerSecond(ticker::Speed::Fast, 720));
    CHECK_NEAR(ticker::pixelsPerSecond(ticker::Speed::Normal, 1440), 2 * ticker::pixelsPerSecond(ticker::Speed::Normal, 720), 1e-9);
    const int band = ticker::bandHeight(720);
    CHECK(band >= 58 && band <= 66); // 8-9 % of the height
}

TEST_CASE("ticker: track scrolls continuously and loops without gaps")
{
    ticker::Track track;
    const double view = 1280, width = 500;
    track.update(0, view, 1, width);
    // The first strip enters at the right edge.
    CHECK(track.segments().size() == 1);
    CHECK_NEAR(track.segments()[0].start, view, 1e-9);

    // As it scrolls, copies follow end to end: the frame is always covered once the first is in.
    for (double pos = 0; pos < 20000; pos += 37.3) {
        track.update(pos, view, 1, width);
        const auto& s = track.segments();
        CHECK(!s.empty());
        for (std::size_t i = 1; i < s.size(); ++i) CHECK_NEAR(s[i].start, s[i - 1].start + s[i - 1].width, 1e-9);
        CHECK(s.back().start + s.back().width > pos + view); // nothing missing at the right
        CHECK(s.front().start + s.front().width > pos);      // nothing kept that is gone at the left
        if (pos >= view) CHECK(s.front().start <= pos);      // the left edge is covered
    }
}

TEST_CASE("ticker: a new strip starts at the next loop boundary, without a jump")
{
    ticker::Track track;
    const double view = 1280;
    track.update(0, view, 1, 2000);
    track.update(500, view, 1, 2000); // strip 1 from 1280 to 3280
    // New messages: strip 2. What is on screen stays; strip 2 follows strip 1's end.
    track.update(600, view, 2, 900);
    CHECK(track.segments().size() == 1);
    CHECK(track.segments()[0].strip == 1);
    track.update(2100, view, 2, 900); // strip 1's end (3280) is within the frame (2100..3380)
    CHECK(track.segments().size() == 2);
    CHECK(track.segments()[0].strip == 1);
    CHECK_NEAR(track.segments()[0].start, 1280, 1e-9);
    CHECK(track.segments()[1].strip == 2);
    CHECK_NEAR(track.segments()[1].start, 3280, 1e-9);
    CHECK_NEAR(track.segments()[1].width, 900, 1e-9);

    // No more messages: nothing new enters; what is there scrolls out.
    track.update(3000, view, 0, 0);
    CHECK(track.segments().size() == 2);
    track.update(5000, view, 0, 0);
    CHECK(track.empty());
}

TEST_CASE("ticker: scroll position follows the clock, not the frame count")
{
    const double pps = ticker::pixelsPerSecond(ticker::Speed::Normal, 720);
    ticker::Scroll fast, slow, uneven;
    for (int i = 0; i <= 60; ++i) fast.advance(10.0 + i / 30.0, pps); // 2 s at 30 fps
    for (int i = 0; i <= 14; ++i) slow.advance(10.0 + i / 7.0, pps);  // 2 s at 7 fps
    const double times[] = { 10.0, 10.016, 10.05, 10.051, 10.2, 10.33, 10.5, 10.71, 10.9, 11.1, 11.3, 11.5, 11.75, 12.0 };
    for (double t : times) uneven.advance(t, pps);
    CHECK_NEAR(fast.position(), 2 * pps, 1e-6);
    CHECK_NEAR(slow.position(), 2 * pps, 1e-6);
    CHECK_NEAR(uneven.position(), 2 * pps, 1e-6);

    // A speed change goes on from where it is.
    ticker::Scroll s;
    s.advance(0.0, 100);
    s.advance(0.1, 100); // 10
    CHECK_NEAR(s.advance(0.2, 200), 30.0, 1e-9);
    // A stall counts as at most kMaxStepSeconds; time going backwards as none.
    CHECK_NEAR(s.advance(60.0, 200), 30.0 + 200 * ticker::Scroll::kMaxStepSeconds, 1e-9);
    CHECK_NEAR(s.advance(59.0, 200), 80.0, 1e-9);
    s.reset();
    CHECK_NEAR(s.advance(100.0, 200), 0.0, 1e-9);
}

TEST_CASE("ticker: strip is drawn once, white text, loop-length wide")
{
    juce::ScopedJuceInitialiser_GUI gui;
    const int band = ticker::bandHeight(720);
    CHECK(!ticker::renderStrip({}, band).isValid());
    const auto one = ticker::renderStrip({ "Hello" }, band);
    const auto two = ticker::renderStrip({ "Hello", "Hello" }, band);
    CHECK(one.isValid() && one.getHeight() == band);
    CHECK(two.isValid() && std::abs(two.getWidth() - 2 * one.getWidth()) <= 2);
    // Some text pixels are (near) white.
    bool white = false;
    for (int x = 0; x < one.getWidth() && !white; ++x)
        for (int y = 0; y < band; ++y)
            if (const auto c = one.getPixelAt(x, y); c.getAlpha() > 200 && c.getRed() > 200 && c.getGreen() > 200 && c.getBlue() > 200)
                white = true;
    CHECK(white);
    // Far too much text: capped.
    juce::StringArray lots;
    for (int i = 0; i < 200; ++i) lots.add(juce::String::repeatedString("W", 100));
    const auto capped = ticker::renderStrip(lots, band);
    CHECK(capped.isValid() && capped.getWidth() <= ticker::kMaxStripWidth);
}

TEST_CASE("ticker: band without mirror reads left to right over any image")
{
    juce::ScopedJuceInitialiser_GUI gui;
    // A strip with one bright column 10 px from its left edge.
    const int band = ticker::bandHeight(720);
    juce::Image strip(juce::Image::ARGB, 200, band, true, juce::SoftwareImageType());
    strip.clear({ 10, 0, 1, band }, juce::Colours::white);

    // A camera frame as VirtualCamera::renderFrame makes it with mirror on: the image (dark
    // left, grey right) flipped, so grey at the left.
    juce::Image frame(juce::Image::ARGB, 1280, 720, true, juce::SoftwareImageType());
    {
        juce::Image source(juce::Image::ARGB, 64, 36, true, juce::SoftwareImageType());
        source.clear({ 0, 0, 32, 36 }, juce::Colour(0xff202020));
        source.clear({ 32, 0, 32, 36 }, juce::Colour(0xff808080));
        juce::Graphics g(frame);
        g.addTransform(juce::AffineTransform::scale(-1.0f, 1.0f).translated(1280.0f, 0.0f));
        g.drawImage(source, juce::Rectangle<float>(0, 0, 1280, 720), juce::RectanglePlacement::stretchToFit);
    }
    CHECK(frame.getPixelAt(100, 100).getRed() > 0x60);

    const double position = 1280 - 300; // the strip's left edge at x = 300
    std::vector<ticker::Track::Segment> segments{ { 1280, 200, 7 } };
    ticker::drawBand(frame, segments, position, [&](juce::uint64 id) { return id == 7 ? strip : juce::Image(); });
    const int y = 720 - band / 2;
    CHECK(brightestX(frame, y, 250, 520) == 310); // not at 300 + 189: the strip reads left to right
    // The band darkens the bottom; the image above it is unchanged.
    CHECK(frame.getPixelAt(100, y).getRed() < frame.getPixelAt(100, 600).getRed());
    CHECK(frame.getPixelAt(100, 600).getRed() > 0x60);
}

TEST_CASE("ticker: with mirror the band flips with the frame")
{
    juce::ScopedJuceInitialiser_GUI gui;
    const int band = ticker::bandHeight(720);
    juce::Image strip(juce::Image::ARGB, 200, band, true, juce::SoftwareImageType());
    strip.clear({ 10, 0, 1, band }, juce::Colours::white);
    // The image under the band: grey at the left, dark at the right (mirrored already).
    juce::Image frame(juce::Image::ARGB, 1280, 720, true, juce::SoftwareImageType());
    frame.clear({ 0, 0, 640, 720 }, juce::Colour(0xff808080));
    frame.clear({ 640, 0, 640, 720 }, juce::Colour(0xff202020));

    const double position = 1280 - 300;
    std::vector<ticker::Track::Segment> segments{ { 1280, 200, 7 } };
    ticker::drawBand(frame, segments, position, [&](juce::uint64 id) { return id == 7 ? strip : juce::Image(); }, true);
    const int y = 720 - band / 2;
    CHECK(brightestX(frame, y, 760, 1030) == 1279 - 310); // the text flipped with the image
    // The image in the band's rows keeps its (mirrored) side: lighter left than right.
    CHECK(frame.getPixelAt(100, y).getRed() > frame.getPixelAt(1180, y).getRed());
    CHECK(frame.getPixelAt(100, 600).getRed() == 0x80);
}

TEST_CASE("ticker: the standard message comes first")
{
    juce::StringArray portal{ "one", "two" };
    CHECK(ticker::withStandard("", portal) == portal);
    CHECK(ticker::withStandard("   ", portal) == portal);
    const auto all = ticker::withStandard(" Type at the portal ", portal);
    CHECK(all.size() == 3);
    CHECK(all[0] == "Type at the portal");
    CHECK(all[2] == "two");
    CHECK(ticker::withStandard("Only this", {}).size() == 1);
}

TEST_CASE("ticker: token round trip")
{
    CHECK(ticker::protectToken("").isEmpty());
    const juce::String token = "round-trip-test-value";
    const auto stored = ticker::protectToken(token);
    CHECK(stored.isNotEmpty() && !stored.contains(token));
    CHECK(ticker::unprotectToken(stored) == token);
    CHECK(ticker::unprotectToken("garbage").isEmpty());
}

TEST_CASE("ticker: no portal set")
{
    for (const auto* none : { "", "  ", "https://", ticker::kDefaultPortal, "https://example.com/", "https://discord.vic.ci",
                              " HTTPS://Discord.VIC.ci/ ", "http://discord.vic.ci", "discord.vic.ci", "https://discord.vic.ci:443/x",
                              "https://user@discord.vic.ci./" })
        CHECK(ticker::portalOrNone(none).isEmpty());
    CHECK(ticker::portalOrNone(" https://portal.example/ ") == "https://portal.example/");
    CHECK(ticker::portalOrNone("https://notdiscord.vic.ci") == "https://notdiscord.vic.ci");
    CHECK(ticker::portalOrNone("https://portal.example/discord.vic.ci") == "https://portal.example/discord.vic.ci");

    // The feed says so and never gets to a request, a token or not.
    for (const auto* none : { "", ticker::kDefaultPortal, "https://discord.vic.ci" }) {
        ticker::Feed feed;
        feed.configure(true, none, "test-token");
        CHECK(feed.snapshot().status == ticker::Status::NoPortal);
        juce::Thread::sleep(100); // (its thread has polled)
        const auto state = feed.snapshot();
        CHECK(state.status == ticker::Status::NoPortal);
        CHECK(state.lastAttempt.toMilliseconds() == 0);
        feed.configure(true, none, {});
        CHECK(feed.snapshot().status == ticker::Status::NoPortal);
        feed.configure(false, none, "test-token");
        CHECK(feed.snapshot().status == ticker::Status::Off);
    }
    CHECK(ticker::describe(ticker::Status::NoPortal) == "No portal set yet");
}

// Against a real server, only when asked: EZM_TICKER_TEST_URL (and EZM_TICKER_TEST_TOKEN,
// EZM_TICKER_TEST_EXPECT: connected, badtoken, unreachable or badanswer).
TEST_CASE("ticker: feed against a live server (EZM_TICKER_TEST_URL)")
{
    const auto url = juce::SystemStats::getEnvironmentVariable("EZM_TICKER_TEST_URL", {});
    if (url.isEmpty()) return;
    const auto token = juce::SystemStats::getEnvironmentVariable("EZM_TICKER_TEST_TOKEN", "invalid-token");
    const auto expect = juce::SystemStats::getEnvironmentVariable("EZM_TICKER_TEST_EXPECT", "connected");
    ticker::Feed feed;
    feed.configure(true, url, token);
    auto state = feed.snapshot();
    for (int i = 0; i < 300 && (state.status == ticker::Status::Connecting || state.status == ticker::Status::Off); ++i) {
        juce::Thread::sleep(50);
        state = feed.snapshot();
    }
    std::cout << "  live: " << ticker::describe(state.status) << " " << state.detail << ", " << state.messages.size()
              << " messages\n";
    const auto want = expect == "badtoken"      ? ticker::Status::BadToken
                      : expect == "unreachable" ? ticker::Status::Unreachable
                      : expect == "badanswer"   ? ticker::Status::BadAnswer
                                                : ticker::Status::Connected;
    CHECK(state.status == want);
}
