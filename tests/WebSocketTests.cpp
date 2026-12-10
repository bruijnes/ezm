// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#include "Test.h"

#include "ezm/WebSocket.h"

#include <string>
#include <vector>

using namespace ezm::ws;
namespace bv = ezm::browservideo;

namespace {

std::string hex(const std::array<std::uint8_t, 20>& d)
{
    static const char* digits = "0123456789abcdef";
    std::string s;
    for (auto b : d) {
        s += digits[b >> 4];
        s += digits[b & 15];
    }
    return s;
}

// A client frame, masked with `mask`; `lengthForm` forces the 16- or 64-bit length.
std::vector<std::uint8_t> clientFrame(std::uint8_t first, const std::vector<std::uint8_t>& payload,
                                      std::array<std::uint8_t, 4> mask = { 0x37, 0xFA, 0x21, 0x3D }, int lengthForm = 0)
{
    std::vector<std::uint8_t> f{ first };
    const auto n = payload.size();
    if (n < 126 && lengthForm == 0) {
        f.push_back(static_cast<std::uint8_t>(0x80 | n));
    } else if (n <= 0xFFFF && lengthForm != 64) {
        f.push_back(0x80 | 126);
        f.push_back(static_cast<std::uint8_t>(n >> 8));
        f.push_back(static_cast<std::uint8_t>(n));
    } else {
        f.push_back(0x80 | 127);
        for (int i = 7; i >= 0; --i) f.push_back(static_cast<std::uint8_t>(static_cast<std::uint64_t>(n) >> (8 * i)));
    }
    f.insert(f.end(), mask.begin(), mask.end());
    for (std::size_t i = 0; i < n; ++i) f.push_back(static_cast<std::uint8_t>(payload[i] ^ mask[i & 3]));
    return f;
}

std::vector<std::uint8_t> bytes(std::string_view s) { return { s.begin(), s.end() }; }

std::string upgrade(std::string_view host = "127.0.0.1:47851", std::string_view origin = "chrome-extension://abcdefghijklmnop",
                    std::string_view key = "dGhlIHNhbXBsZSBub25jZQ==")
{
    std::string r = "GET /ezm-camera HTTP/1.1\r\nHost: ";
    r += host;
    r += "\r\nUpgrade: websocket\r\nConnection: keep-alive, Upgrade\r\nSec-WebSocket-Key: ";
    r += key;
    r += "\r\nSec-WebSocket-Version: 13\r\n";
    if (!origin.empty()) {
        r += "Origin: ";
        r += origin;
        r += "\r\n";
    }
    return r + "User-Agent: test\r\n\r\n";
}

Handshake check(const std::string& text, int port = 47851)
{
    const auto end = findHeadEnd(text);
    CHECK(end == text.size());
    const auto request = parseRequest(std::string_view(text).substr(0, end));
    CHECK(request.has_value());
    return request ? checkHandshake(*request, port) : Handshake{};
}

} // namespace

TEST_CASE("websocket: SHA-1 and base64 known answers")
{
    CHECK(hex(sha1("", 0)) == "da39a3ee5e6b4b0d3255bfef95601890afd80709");
    CHECK(hex(sha1("abc", 3)) == "a9993e364706816aba3e25717850c26c9cd0d89d");
    const std::string two = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq"; // 56 bytes: two blocks
    CHECK(hex(sha1(two.data(), two.size())) == "84983e441c3bd26ebaae4aa1f95129e5e54670f1");
    const std::string million(1'000'000, 'a');
    CHECK(hex(sha1(million.data(), million.size())) == "34aa973cd4c4daa4f61eeb2bdbad27316534016f");
    const std::uint8_t f[] = { 'f', 'o', 'o', 'b', 'a', 'r' };
    CHECK(base64Encode(f, 0).empty());
    CHECK(base64Encode(f, 1) == "Zg==");
    CHECK(base64Encode(f, 2) == "Zm8=");
    CHECK(base64Encode(f, 3) == "Zm9v");
    CHECK(base64Encode(f, 6) == "Zm9vYmFy");
}

TEST_CASE("websocket: accept key from RFC 6455")
{
    CHECK(acceptKey("dGhlIHNhbXBsZSBub25jZQ==") == "s3pPLMBiTxaQ9kYGzzhZRbK+xOo=");
}

TEST_CASE("websocket: handshake accepted from an extension")
{
    const auto h = check(upgrade());
    CHECK(h.status == 101);
    CHECK(h.accept == "s3pPLMBiTxaQ9kYGzzhZRbK+xOo=");
    const auto response = handshakeResponse(h);
    CHECK(response.rfind("HTTP/1.1 101 ", 0) == 0);
    CHECK(response.find("Sec-WebSocket-Accept: s3pPLMBiTxaQ9kYGzzhZRbK+xOo=\r\n") != std::string::npos);
    CHECK(response.size() >= 4 && response.substr(response.size() - 4) == "\r\n\r\n");
    CHECK(check(upgrade("localhost:47851", "moz-extension://1b2c-3d4e")).status == 101);
    CHECK(check(upgrade("LOCALHOST:47851", "extension://abc")).status == 101);
}

TEST_CASE("websocket: handshake refused for web pages, other hosts, bad keys")
{
    CHECK(check(upgrade("127.0.0.1:47851", "")).status == 403);                        // no Origin
    CHECK(check(upgrade("127.0.0.1:47851", "https://www.youtube.com")).status == 403); // a web page
    CHECK(check(upgrade("127.0.0.1:47851", "null")).status == 403);
    CHECK(check(upgrade("127.0.0.1:47851", "chrome-extension://")).status == 403);
    CHECK(check(upgrade("127.0.0.1:47851", "chrome-extension://abc/x")).status == 403);
    CHECK(check(upgrade("127.0.0.1:47851", "chrome-extension://abc@evil.example")).status == 403);
    CHECK(check(upgrade("127.0.0.1:47851", "https://chrome-extension.example")).status == 403);
    CHECK(check(upgrade("evil.example:47851")).status == 403); // DNS rebinding
    CHECK(check(upgrade("127.0.0.1:47852")).status == 403);
    CHECK(check(upgrade("127.0.0.1:47851", "chrome-extension://abc", "short==")).status == 400);
    CHECK(check(upgrade("127.0.0.1:47851", "chrome-extension://abc", "dGhlIHNhbXBsZSBub25jZR==")).status == 400);
    std::string noUpgrade = upgrade();
    noUpgrade.replace(noUpgrade.find("Upgrade: websocket"), 18, "Upgrade: h2c");
    CHECK(check(noUpgrade).status == 426);
    std::string version = upgrade();
    version.replace(version.find("Version: 13"), 11, "Version: 8");
    const auto old = check(version);
    CHECK(old.status == 426);
    CHECK(handshakeResponse(old).find("Sec-WebSocket-Version: 13") != std::string::npos);
    std::string post = upgrade();
    post.replace(0, 3, "POST");
    CHECK(check(post).status == 405);
    CHECK(handshakeResponse(check(post)).find("Connection: close") != std::string::npos);
}

TEST_CASE("websocket: request parsing edge cases")
{
    CHECK(findHeadEnd("GET / HTTP/1.1\r\nHost: x\r\n") == 0);
    CHECK(!parseRequest("garbage\r\n\r\n").has_value());
    CHECK(!parseRequest("GET / HTTP/1.1\r\nNoColon\r\n\r\n").has_value());
    CHECK(!parseRequest("GET / HTTP/1.1\r\nBad Name: x\r\n\r\n").has_value());
    CHECK(!parseRequest("").has_value());
    const auto r = parseRequest("GET /a HTTP/1.1\r\nX-Thing:   padded  \r\n\r\n");
    CHECK(r.has_value() && r->header("x-thing") == "padded" && r->target == "/a");
}

TEST_CASE("websocket: frames with masking and every length form")
{
    FrameParser parser(1 << 20);
    FrameParser::Message m;
    CHECK(parser.next(m) == FrameParser::Result::NeedMore);

    // RFC 6455 5.7: a masked "Hello".
    const std::uint8_t hello[] = { 0x81, 0x85, 0x37, 0xfa, 0x21, 0x3d, 0x7f, 0x9f, 0x4d, 0x51, 0x58 };
    parser.feed(hello, sizeof hello);
    CHECK(parser.next(m) == FrameParser::Result::Message);
    CHECK(m.opcode == Opcode::Text && std::string(m.payload.begin(), m.payload.end()) == "Hello");

    for (std::size_t size : { std::size_t{ 0 }, std::size_t{ 125 }, std::size_t{ 126 }, std::size_t{ 65535 }, std::size_t{ 65536 },
                              std::size_t{ 300000 } }) {
        std::vector<std::uint8_t> payload(size);
        for (std::size_t i = 0; i < size; ++i) payload[i] = static_cast<std::uint8_t>(i * 7 + 3);
        const auto f = clientFrame(0x82, payload);
        // One byte at a time for the small ones, in two halves for the big ones.
        if (size < 200) {
            for (std::size_t i = 0; i < f.size(); ++i) {
                parser.feed(&f[i], 1);
                if (i + 1 < f.size()) CHECK(parser.next(m) == FrameParser::Result::NeedMore);
            }
        } else {
            parser.feed(f.data(), f.size() / 2);
            CHECK(parser.next(m) == FrameParser::Result::NeedMore);
            parser.feed(f.data() + f.size() / 2, f.size() - f.size() / 2);
        }
        CHECK(parser.next(m) == FrameParser::Result::Message);
        CHECK(m.opcode == Opcode::Binary && m.payload == payload);
    }
    // 64-bit length form for a size that also fits 16 bits is not minimal: refused.
    FrameParser strict(1 << 20);
    const auto nonMinimal = clientFrame(0x82, std::vector<std::uint8_t>(200), { 1, 2, 3, 4 }, 64);
    strict.feed(nonMinimal.data(), nonMinimal.size());
    CHECK(strict.next(m) == FrameParser::Result::Error && strict.closeCode() == kCloseProtocolError);
}

TEST_CASE("websocket: several frames in one read, fragments and interleaved pings")
{
    FrameParser parser(1 << 20);
    std::vector<std::uint8_t> stream;
    auto add = [&](const std::vector<std::uint8_t>& f) { stream.insert(stream.end(), f.begin(), f.end()); };
    add(clientFrame(0x02, bytes("ab")));     // binary, not final
    add(clientFrame(0x89, bytes("ping!"))); // ping in between
    add(clientFrame(0x00, bytes("cd")));     // continuation, not final
    add(clientFrame(0x80, bytes("ef")));     // continuation, final
    add(clientFrame(0x81, bytes("next")));
    parser.feed(stream.data(), stream.size());
    FrameParser::Message m;
    CHECK(parser.next(m) == FrameParser::Result::Message);
    CHECK(m.opcode == Opcode::Ping && m.payload == bytes("ping!"));
    CHECK(parser.next(m) == FrameParser::Result::Message);
    CHECK(m.opcode == Opcode::Binary && m.payload == bytes("abcdef"));
    CHECK(parser.next(m) == FrameParser::Result::Message);
    CHECK(m.opcode == Opcode::Text && m.payload == bytes("next"));
    CHECK(parser.next(m) == FrameParser::Result::NeedMore);
    CHECK(parser.buffered() == 0);
}

TEST_CASE("websocket: protocol errors close the connection")
{
    auto errorFor = [](const std::vector<std::uint8_t>& f, std::size_t max = 1 << 20) {
        FrameParser p(max);
        p.feed(f.data(), f.size());
        FrameParser::Message m;
        const auto r = p.next(m);
        CHECK(r == FrameParser::Result::Error);
        CHECK(p.next(m) == FrameParser::Result::Error); // stays failed
        return p.closeCode();
    };
    const std::uint8_t unmasked[] = { 0x82, 0x02, 'h', 'i' };
    CHECK(errorFor({ unmasked, unmasked + 4 }) == kCloseProtocolError);
    CHECK(errorFor(clientFrame(0xC2, bytes("x"))) == kCloseProtocolError);  // RSV1 (no extensions)
    CHECK(errorFor(clientFrame(0x83, bytes("x"))) == kCloseProtocolError);  // reserved opcode
    CHECK(errorFor(clientFrame(0x80, bytes("x"))) == kCloseProtocolError);  // continuation without start
    CHECK(errorFor(clientFrame(0x09, bytes("x"))) == kCloseProtocolError);  // fragmented ping
    CHECK(errorFor(clientFrame(0x89, std::vector<std::uint8_t>(126))) == kCloseProtocolError); // long ping
    CHECK(errorFor(clientFrame(0x88, bytes("x"))) == kCloseProtocolError);  // 1-byte close payload
    {
        auto twoStarts = clientFrame(0x01, bytes("a"));
        const auto second = clientFrame(0x81, bytes("b"));
        twoStarts.insert(twoStarts.end(), second.begin(), second.end());
        FrameParser p(100);
        p.feed(twoStarts.data(), twoStarts.size());
        FrameParser::Message m;
        CHECK(p.next(m) == FrameParser::Result::Error);
    }
    // Too big: refused from the header alone (only the first bytes arrived).
    auto big = clientFrame(0x82, std::vector<std::uint8_t>(5000));
    big.resize(20);
    CHECK(errorFor(big, 4096) == kCloseTooBig);
    // ... also when the fragments add up to too much.
    {
        FrameParser p(100);
        auto a = clientFrame(0x02, std::vector<std::uint8_t>(60));
        const auto b = clientFrame(0x80, std::vector<std::uint8_t>(60));
        a.insert(a.end(), b.begin(), b.end());
        p.feed(a.data(), a.size());
        FrameParser::Message m;
        CHECK(p.next(m) == FrameParser::Result::Error && p.closeCode() == kCloseTooBig);
    }
    // A 64-bit length with the top bit set.
    std::vector<std::uint8_t> huge{ 0x82, 0xFF, 0x80, 0, 0, 0, 0, 0, 0, 0, 1, 2, 3, 4 };
    CHECK(errorFor(huge) == kCloseProtocolError);
    std::vector<std::uint8_t> veryLong{ 0x82, 0xFF, 0x00, 0x00, 0x01, 0, 0, 0, 0, 0, 1, 2, 3, 4 };
    CHECK(errorFor(veryLong) == kCloseTooBig);
}

TEST_CASE("websocket: server frames and close codes")
{
    const auto t = encodeText("Hi");
    CHECK(t == (std::vector<std::uint8_t>{ 0x81, 0x02, 'H', 'i' }));
    const std::vector<std::uint8_t> payload(70000, 9);
    const auto b = encodeFrame(Opcode::Binary, payload.data(), payload.size());
    CHECK(b.size() == payload.size() + 10 && b[0] == 0x82 && b[1] == 127 && b[7] == 0x01 && b[8] == 0x11 && b[9] == 0x70);
    const auto m = encodeFrame(Opcode::Binary, payload.data(), 300);
    CHECK(m.size() == 304 && m[1] == 126 && m[2] == 0x01 && m[3] == 0x2C);
    const auto c = encodeClose(4001, "pairing code");
    CHECK(c[0] == 0x88 && c[1] == 14 && c[2] == 0x0F && c[3] == 0xA1);
    CHECK(closeCodeOf({ 0x0F, 0xA1 }) == 4001);
    CHECK(closeCodeOf({}) == 1005);
}

TEST_CASE("browser video: pairing codes and hello")
{
    const auto code = bv::makePairingCode(0x123456789ABCDEFull);
    CHECK(code.size() == bv::kCodeLength);
    for (char c : code) CHECK(bv::kCodeAlphabet.find(c) != std::string_view::npos);
    CHECK(bv::makePairingCode(1) != bv::makePairingCode(2));
    CHECK(bv::pairingCodeMatches("K7QX2M", "K7QX2M"));
    CHECK(bv::pairingCodeMatches("K7QX2M", "k7q-x2m"));
    CHECK(bv::pairingCodeMatches("K7QX2M", " k7q x2m "));
    CHECK(!bv::pairingCodeMatches("K7QX2M", "K7QX2N"));
    CHECK(!bv::pairingCodeMatches("K7QX2M", "K7QX2"));
    CHECK(!bv::pairingCodeMatches("K7QX2M", ""));
    CHECK(!bv::pairingCodeMatches("", ""));
    CHECK(bv::parseHello("EZM-HELLO 1 K7QX2M") == std::optional<std::string>("K7QX2M"));
    CHECK(bv::parseHello("EZM-HELLO 1 ") == std::optional<std::string>(""));
    CHECK(!bv::parseHello("EZM-HELLO 2 K7QX2M").has_value());
    CHECK(!bv::parseHello("hello").has_value());
    CHECK(!bv::parseHello("EZM-HELLO 1 K7\nQX").has_value());
    CHECK(!bv::parseHello("EZM-HELLO 1 " + std::string(100, 'A')).has_value());
}

TEST_CASE("browser video: JPEG size from the frame header")
{
    // SOI, APP0 (JFIF, 16 bytes), SOF0 for 1280x720, then the rest is not looked at.
    std::vector<std::uint8_t> jpeg{ 0xFF, 0xD8, 0xFF, 0xE0, 0x00, 0x10, 'J', 'F', 'I', 'F', 0, 1, 1, 0, 0, 1, 0, 1, 0, 0,
                                    0xFF, 0xC0, 0x00, 0x11, 0x08, 0x02, 0xD0, 0x05, 0x00, 0x03, 1, 0x22, 0, 2, 0x11, 1,
                                    3, 0x11, 1 };
    const auto size = bv::jpegSize(jpeg.data(), jpeg.size());
    CHECK(size.has_value() && size->first == 1280 && size->second == 720);
    // Progressive (SOF2) too.
    jpeg[21] = 0xC2;
    CHECK(bv::jpegSize(jpeg.data(), jpeg.size()).has_value());
    // A DHT (0xC4) is not a frame header.
    auto dht = jpeg;
    dht[21] = 0xC4;
    CHECK(!bv::jpegSize(dht.data(), dht.size()).has_value());
    CHECK(!bv::jpegSize(jpeg.data(), 24).has_value()); // cut off
    const std::uint8_t png[] = { 0x89, 'P', 'N', 'G', 0, 0 };
    CHECK(!bv::jpegSize(png, sizeof png).has_value());
    CHECK(!bv::jpegSize(nullptr, 0).has_value());
}
