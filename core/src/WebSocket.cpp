// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#include "ezm/WebSocket.h"

#include <algorithm>
#include <cstring>

namespace ezm::ws {

namespace {

std::uint32_t rotl(std::uint32_t v, int n) noexcept { return (v << n) | (v >> (32 - n)); }

char lower(char c) noexcept { return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c; }

std::string toLower(std::string_view s)
{
    std::string out(s);
    for (auto& c : out) c = lower(c);
    return out;
}

bool equalsIgnoreCase(std::string_view a, std::string_view b) noexcept
{
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i)
        if (lower(a[i]) != lower(b[i])) return false;
    return true;
}

std::string_view trim(std::string_view s) noexcept
{
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) s.remove_suffix(1);
    return s;
}

// Whether a comma-separated header value lists `token` (case-insensitive).
bool listsToken(std::string_view value, std::string_view token) noexcept
{
    while (!value.empty()) {
        const auto comma = value.find(',');
        if (equalsIgnoreCase(trim(value.substr(0, comma)), token)) return true;
        if (comma == std::string_view::npos) break;
        value.remove_prefix(comma + 1);
    }
    return false;
}

int base64Value(char c) noexcept
{
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

// A Sec-WebSocket-Key must be the base64 of 16 bytes: 22 characters and "==".
bool validKey(std::string_view key) noexcept
{
    if (key.size() != 24 || key[22] != '=' || key[23] != '=') return false;
    for (std::size_t i = 0; i < 22; ++i)
        if (base64Value(key[i]) < 0) return false;
    return (base64Value(key[21]) & 0x0F) == 0; // the last character carries 2 bits
}

} // namespace

std::array<std::uint8_t, 20> sha1(const void* data, std::size_t size) noexcept
{
    std::uint32_t h[5] = { 0x67452301u, 0xEFCDAB89u, 0x98BADCFEu, 0x10325476u, 0xC3D2E1F0u };
    const auto* bytes = static_cast<const std::uint8_t*>(data);
    const std::uint64_t bitLength = static_cast<std::uint64_t>(size) * 8u;
    // Message, 0x80, zeros, 64-bit length: processed block by block.
    const std::size_t total = ((size + 8) / 64 + 1) * 64;
    std::uint8_t block[64];
    for (std::size_t start = 0; start < total; start += 64) {
        for (std::size_t i = 0; i < 64; ++i) {
            const std::size_t at = start + i;
            if (at < size) block[i] = bytes[at];
            else if (at == size) block[i] = 0x80;
            else if (at >= total - 8) block[i] = static_cast<std::uint8_t>(bitLength >> (8 * (total - 1 - at)));
            else block[i] = 0;
        }
        std::uint32_t w[80];
        for (int i = 0; i < 16; ++i)
            w[i] = (std::uint32_t{ block[4 * i] } << 24) | (std::uint32_t{ block[4 * i + 1] } << 16)
                   | (std::uint32_t{ block[4 * i + 2] } << 8) | std::uint32_t{ block[4 * i + 3] };
        for (int i = 16; i < 80; ++i) w[i] = rotl(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
        std::uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
        for (int i = 0; i < 80; ++i) {
            std::uint32_t f, k;
            if (i < 20) f = (b & c) | (~b & d), k = 0x5A827999u;
            else if (i < 40) f = b ^ c ^ d, k = 0x6ED9EBA1u;
            else if (i < 60) f = (b & c) | (b & d) | (c & d), k = 0x8F1BBCDCu;
            else f = b ^ c ^ d, k = 0xCA62C1D6u;
            const std::uint32_t t = rotl(a, 5) + f + e + k + w[i];
            e = d;
            d = c;
            c = rotl(b, 30);
            b = a;
            a = t;
        }
        h[0] += a;
        h[1] += b;
        h[2] += c;
        h[3] += d;
        h[4] += e;
    }
    std::array<std::uint8_t, 20> digest{};
    for (std::size_t i = 0; i < 20; ++i) digest[i] = static_cast<std::uint8_t>(h[i / 4] >> (24 - 8 * (i % 4)));
    return digest;
}

std::string base64Encode(const std::uint8_t* data, std::size_t size)
{
    static constexpr char kTable[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve((size + 2) / 3 * 4);
    for (std::size_t i = 0; i < size; i += 3) {
        const std::uint32_t n = (std::uint32_t{ data[i] } << 16) | (i + 1 < size ? std::uint32_t{ data[i + 1] } << 8 : 0u)
                                | (i + 2 < size ? std::uint32_t{ data[i + 2] } : 0u);
        out += kTable[(n >> 18) & 63];
        out += kTable[(n >> 12) & 63];
        out += i + 1 < size ? kTable[(n >> 6) & 63] : '=';
        out += i + 2 < size ? kTable[n & 63] : '=';
    }
    return out;
}

std::string acceptKey(std::string_view clientKey)
{
    std::string text(clientKey);
    text += "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
    const auto digest = sha1(text.data(), text.size());
    return base64Encode(digest.data(), digest.size());
}

std::string_view Request::header(std::string_view lowerName) const noexcept
{
    for (const auto& [name, value] : headers)
        if (name == lowerName) return value;
    return {};
}

std::size_t findHeadEnd(std::string_view buffer) noexcept
{
    const auto at = buffer.find("\r\n\r\n");
    return at == std::string_view::npos ? 0 : at + 4;
}

std::optional<Request> parseRequest(std::string_view head)
{
    Request request;
    bool first = true;
    while (!head.empty()) {
        const auto eol = head.find("\r\n");
        if (eol == std::string_view::npos) return std::nullopt;
        const auto line = head.substr(0, eol);
        head.remove_prefix(eol + 2);
        if (line.empty()) break; // the blank line
        if (first) {
            first = false;
            const auto s1 = line.find(' ');
            const auto s2 = s1 == std::string_view::npos ? s1 : line.find(' ', s1 + 1);
            if (s2 == std::string_view::npos || line.find(' ', s2 + 1) != std::string_view::npos) return std::nullopt;
            request.method = std::string(line.substr(0, s1));
            request.target = std::string(line.substr(s1 + 1, s2 - s1 - 1));
            request.version = std::string(line.substr(s2 + 1));
            if (request.method.empty() || request.target.empty() || request.version.rfind("HTTP/", 0) != 0) return std::nullopt;
            continue;
        }
        const auto colon = line.find(':');
        if (colon == std::string_view::npos || colon == 0) return std::nullopt;
        const auto name = line.substr(0, colon);
        if (name.find_first_of(" \t") != std::string_view::npos) return std::nullopt;
        request.headers.emplace_back(toLower(name), std::string(trim(line.substr(colon + 1))));
        if (request.headers.size() > 100) return std::nullopt;
    }
    if (first) return std::nullopt;
    return request;
}

bool isExtensionOrigin(std::string_view origin) noexcept
{
    for (const std::string_view scheme : { std::string_view("chrome-extension://"), std::string_view("moz-extension://"),
                                           std::string_view("extension://") }) {
        if (origin.size() <= scheme.size() || origin.substr(0, scheme.size()) != scheme) continue;
        const auto id = origin.substr(scheme.size());
        // An origin is scheme://host: no path, port, user info or spaces.
        return std::all_of(id.begin(), id.end(), [](char c) {
            return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '.';
        });
    }
    return false;
}

Handshake checkHandshake(const Request& request, int port)
{
    auto refuse = [](int status, std::string why) { return Handshake{ status, std::move(why), {} }; };
    if (request.method != "GET") return refuse(405, "not a GET request");
    if (request.version != "HTTP/1.1") return refuse(400, "not HTTP/1.1");
    const auto host = request.header("host");
    const auto portText = ":" + std::to_string(port);
    if (!equalsIgnoreCase(host, "127.0.0.1" + portText) && !equalsIgnoreCase(host, "localhost" + portText))
        return refuse(403, "unexpected Host header");
    if (!isExtensionOrigin(request.header("origin"))) return refuse(403, "the request does not come from a browser extension");
    if (!listsToken(request.header("upgrade"), "websocket") || !listsToken(request.header("connection"), "upgrade"))
        return refuse(426, "not a WebSocket upgrade");
    if (request.header("sec-websocket-version") != "13") return refuse(426, "unsupported WebSocket version");
    const auto key = request.header("sec-websocket-key");
    if (!validKey(key)) return refuse(400, "bad Sec-WebSocket-Key");
    return Handshake{ 101, {}, acceptKey(key) };
}

std::string handshakeResponse(const Handshake& handshake)
{
    if (handshake.status == 101)
        return "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: "
               + handshake.accept + "\r\n\r\n";
    const char* text = handshake.status == 403   ? "Forbidden"
                       : handshake.status == 405 ? "Method Not Allowed"
                       : handshake.status == 426 ? "Upgrade Required"
                                                 : "Bad Request";
    const std::string body = std::string(text) + "\n";
    std::string response = "HTTP/1.1 " + std::to_string(handshake.status) + " " + text + "\r\n";
    if (handshake.status == 426) response += "Sec-WebSocket-Version: 13\r\n";
    response += "Content-Type: text/plain\r\nContent-Length: " + std::to_string(body.size()) + "\r\nConnection: close\r\n\r\n";
    return response + body;
}

void FrameParser::feed(const std::uint8_t* data, std::size_t size)
{
    if (failed_ || size == 0) return;
    // Drop what was parsed already before growing.
    if (offset_ > 0 && offset_ >= buffer_.size() / 2) {
        buffer_.erase(buffer_.begin(), buffer_.begin() + static_cast<std::ptrdiff_t>(offset_));
        offset_ = 0;
    }
    buffer_.insert(buffer_.end(), data, data + size);
}

FrameParser::Result FrameParser::fail(std::uint16_t code, std::string why)
{
    failed_ = true;
    closeCode_ = code;
    error_ = std::move(why);
    buffer_.clear();
    offset_ = 0;
    fragments_.clear();
    return Result::Error;
}

FrameParser::Result FrameParser::next(Message& out)
{
    if (failed_) return Result::Error;
    for (;;) {
        const std::uint8_t* p = buffer_.data() + offset_;
        const std::size_t avail = buffer_.size() - offset_;
        if (avail < 2) return Result::NeedMore;
        const bool fin = (p[0] & 0x80) != 0;
        if ((p[0] & 0x70) != 0) return fail(kCloseProtocolError, "reserved bits set");
        const auto opcode = static_cast<Opcode>(p[0] & 0x0F);
        const bool masked = (p[1] & 0x80) != 0;
        if (!masked) return fail(kCloseProtocolError, "client frame not masked");
        std::uint64_t length = p[1] & 0x7F;
        std::size_t headerSize = 2;
        if (length == 126) {
            if (avail < 4) return Result::NeedMore;
            length = (std::uint64_t{ p[2] } << 8) | p[3];
            if (length < 126) return fail(kCloseProtocolError, "length not minimally encoded");
            headerSize = 4;
        } else if (length == 127) {
            if (avail < 10) return Result::NeedMore;
            length = 0;
            for (int i = 0; i < 8; ++i) length = (length << 8) | p[2 + i];
            if ((length >> 63) != 0) return fail(kCloseProtocolError, "length out of range");
            if (length <= 0xFFFF) return fail(kCloseProtocolError, "length not minimally encoded");
            headerSize = 10;
        }
        const bool control = (static_cast<std::uint8_t>(opcode) & 0x08) != 0;
        switch (opcode) {
        case Opcode::Continuation:
            if (!fragmentOpcode_) return fail(kCloseProtocolError, "continuation without a message");
            break;
        case Opcode::Text:
        case Opcode::Binary:
            if (fragmentOpcode_) return fail(kCloseProtocolError, "new message inside a fragmented one");
            break;
        case Opcode::Close:
        case Opcode::Ping:
        case Opcode::Pong:
            if (!fin || length > 125) return fail(kCloseProtocolError, "bad control frame");
            break;
        default: return fail(kCloseProtocolError, "unknown opcode");
        }
        // Refuse an oversized message from its header, before buffering it.
        if (!control && length > maxMessage_ - std::min<std::size_t>(fragments_.size(), maxMessage_))
            return fail(kCloseTooBig, "message too big");
        const std::size_t frameSize = headerSize + 4 + static_cast<std::size_t>(length);
        if (avail < frameSize) return Result::NeedMore;

        const std::uint8_t* mask = p + headerSize;
        const std::uint8_t* data = mask + 4;
        auto unmaskInto = [&](std::vector<std::uint8_t>& dest) {
            const std::size_t base = dest.size();
            dest.resize(base + static_cast<std::size_t>(length));
            for (std::size_t i = 0; i < length; ++i) dest[base + i] = static_cast<std::uint8_t>(data[i] ^ mask[i & 3]);
        };
        if (control) {
            out.opcode = opcode;
            out.payload.clear();
            unmaskInto(out.payload);
            offset_ += frameSize;
            if (opcode == Opcode::Close && out.payload.size() == 1) return fail(kCloseProtocolError, "bad close frame");
            return Result::Message;
        }
        if (opcode != Opcode::Continuation) fragmentOpcode_ = opcode;
        unmaskInto(fragments_);
        offset_ += frameSize;
        if (fin) {
            out.opcode = *fragmentOpcode_;
            out.payload = std::move(fragments_);
            fragments_.clear();
            fragmentOpcode_.reset();
            return Result::Message;
        }
    }
}

std::vector<std::uint8_t> encodeFrame(Opcode opcode, const std::uint8_t* payload, std::size_t size)
{
    std::vector<std::uint8_t> frame;
    frame.reserve(size + 10);
    frame.push_back(static_cast<std::uint8_t>(0x80 | static_cast<std::uint8_t>(opcode)));
    if (size < 126) {
        frame.push_back(static_cast<std::uint8_t>(size));
    } else if (size <= 0xFFFF) {
        frame.push_back(126);
        frame.push_back(static_cast<std::uint8_t>(size >> 8));
        frame.push_back(static_cast<std::uint8_t>(size));
    } else {
        frame.push_back(127);
        for (int i = 7; i >= 0; --i) frame.push_back(static_cast<std::uint8_t>(static_cast<std::uint64_t>(size) >> (8 * i)));
    }
    if (size > 0) frame.insert(frame.end(), payload, payload + size);
    return frame;
}

std::vector<std::uint8_t> encodeText(std::string_view text)
{
    return encodeFrame(Opcode::Text, reinterpret_cast<const std::uint8_t*>(text.data()), text.size());
}

std::vector<std::uint8_t> encodeClose(std::uint16_t code, std::string_view reason)
{
    std::vector<std::uint8_t> payload{ static_cast<std::uint8_t>(code >> 8), static_cast<std::uint8_t>(code) };
    payload.insert(payload.end(), reason.begin(), reason.begin() + static_cast<std::ptrdiff_t>(std::min<std::size_t>(reason.size(), 123)));
    return encodeFrame(Opcode::Close, payload.data(), payload.size());
}

std::uint16_t closeCodeOf(const std::vector<std::uint8_t>& closePayload) noexcept
{
    if (closePayload.size() < 2) return 1005;
    return static_cast<std::uint16_t>((closePayload[0] << 8) | closePayload[1]);
}

} // namespace ezm::ws

namespace ezm::browservideo {

std::string makePairingCode(std::uint64_t random)
{
    std::string code;
    for (std::size_t i = 0; i < kCodeLength; ++i) {
        code += kCodeAlphabet[static_cast<std::size_t>(random % kCodeAlphabet.size())];
        random /= kCodeAlphabet.size();
    }
    return code;
}

std::string normalizeCode(std::string_view code)
{
    std::string out;
    for (char c : code) {
        if (c == ' ' || c == '-' || c == '\t') continue;
        out += (c >= 'a' && c <= 'z') ? static_cast<char>(c - 'a' + 'A') : c;
    }
    return out;
}

bool pairingCodeMatches(std::string_view expected, std::string_view given) noexcept
{
    std::string a, b;
    try {
        a = normalizeCode(expected);
        b = normalizeCode(given);
    } catch (...) {
        return false;
    }
    if (a.empty() || a.size() != b.size()) return false;
    unsigned diff = 0;
    for (std::size_t i = 0; i < a.size(); ++i) diff |= static_cast<unsigned>(static_cast<unsigned char>(a[i]) ^ static_cast<unsigned char>(b[i]));
    return diff == 0;
}

std::optional<std::string> parseHello(std::string_view text)
{
    constexpr std::string_view prefix = "EZM-HELLO 1 ";
    if (text.size() > 64 || text.substr(0, prefix.size()) != prefix) return std::nullopt;
    auto code = text.substr(prefix.size());
    for (char c : code)
        if (static_cast<unsigned char>(c) < 0x20 || static_cast<unsigned char>(c) > 0x7E) return std::nullopt;
    return std::string(code);
}

std::optional<std::pair<int, int>> jpegSize(const std::uint8_t* data, std::size_t size) noexcept
{
    if (size < 4 || data[0] != 0xFF || data[1] != 0xD8) return std::nullopt;
    std::size_t at = 2;
    while (at + 4 <= size) {
        if (data[at] != 0xFF) return std::nullopt;
        const std::uint8_t marker = data[at + 1];
        if (marker == 0xFF) { // fill byte
            ++at;
            continue;
        }
        if (marker == 0xD8 || marker == 0x01 || (marker >= 0xD0 && marker <= 0xD7)) { // no length
            at += 2;
            continue;
        }
        if (marker == 0xD9 || marker == 0xDA) return std::nullopt; // end or scan before a frame header
        const std::size_t length = (std::size_t{ data[at + 2] } << 8) | data[at + 3];
        if (length < 2) return std::nullopt;
        const bool sof = marker >= 0xC0 && marker <= 0xCF && marker != 0xC4 && marker != 0xC8 && marker != 0xCC;
        if (sof) {
            if (length < 7 || at + 9 > size) return std::nullopt;
            const int height = (data[at + 5] << 8) | data[at + 6];
            const int width = (data[at + 7] << 8) | data[at + 8];
            if (width == 0 || height == 0) return std::nullopt;
            return std::make_pair(width, height);
        }
        at += 2 + length;
    }
    return std::nullopt;
}

} // namespace ezm::browservideo
