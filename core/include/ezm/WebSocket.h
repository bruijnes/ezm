// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#pragma once

// A minimal WebSocket server side (RFC 6455) for EZM's localhost link with its browser
// extension ("browser video" for EZM Camera), plus that link's own small protocol.
//
// Only what that link needs: the opening handshake (checked strictly: a GET from an
// extension origin to 127.0.0.1/localhost), an incremental parser for client frames
// (masked, fragmented or not, 7/16/64-bit lengths, a size limit), and unmasked server
// frames. No extensions, no subprotocols. Plain C++ without sockets: the app feeds it the
// bytes, the core tests feed it byte strings.

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ezm::ws {

// SHA-1 (only for the handshake's accept key, as RFC 6455 requires) and base64.
std::array<std::uint8_t, 20> sha1(const void* data, std::size_t size) noexcept;
std::string base64Encode(const std::uint8_t* data, std::size_t size);
// Sec-WebSocket-Accept for a client's Sec-WebSocket-Key.
std::string acceptKey(std::string_view clientKey);

// The HTTP request that opens the connection.
struct Request
{
    std::string method, target, version;
    std::vector<std::pair<std::string, std::string>> headers; // names lower-cased, values trimmed
    // The first header with that (lower-case) name; empty when absent.
    std::string_view header(std::string_view lowerName) const noexcept;
};

// Bytes up to and including the blank line that ends the request head, or 0 while it is
// not complete.
std::size_t findHeadEnd(std::string_view buffer) noexcept;
std::optional<Request> parseRequest(std::string_view head);

// chrome-extension://<id> (Chrome, Edge), moz-extension://<uuid>, extension://<id>.
bool isExtensionOrigin(std::string_view origin) noexcept;

struct Handshake
{
    int status = 0;     // 101 when accepted, else the HTTP error to answer with
    std::string reason; // why it was refused (for EZM's log/status)
    std::string accept; // Sec-WebSocket-Accept when accepted
};
// Checks an upgrade request for a server listening on 127.0.0.1:port: GET, a WebSocket
// upgrade of version 13 with a well-formed key, Host 127.0.0.1/localhost (against DNS
// rebinding) and an extension Origin (web pages cannot connect).
Handshake checkHandshake(const Request& request, int port);
// The HTTP response for it: 101 Switching Protocols, or the error with a short body.
std::string handshakeResponse(const Handshake& handshake);

enum class Opcode : std::uint8_t
{
    Continuation = 0x0,
    Text = 0x1,
    Binary = 0x2,
    Close = 0x8,
    Ping = 0x9,
    Pong = 0xA,
};

// Close codes the server uses.
inline constexpr std::uint16_t kCloseNormal = 1000;
inline constexpr std::uint16_t kCloseProtocolError = 1002;
inline constexpr std::uint16_t kCloseTooBig = 1009;

// Parses what a client sends. Feed bytes as they arrive, then call next() until it says
// NeedMore. Data messages come out whole (fragments joined); control frames as they come.
class FrameParser
{
public:
    explicit FrameParser(std::size_t maxMessageBytes) noexcept : maxMessage_(maxMessageBytes) {}

    struct Message
    {
        Opcode opcode = Opcode::Binary; // Text, Binary, Close, Ping or Pong
        std::vector<std::uint8_t> payload;
    };
    enum class Result
    {
        NeedMore,
        Message,
        Error, // the connection must be closed with closeCode()
    };

    void feed(const std::uint8_t* data, std::size_t size);
    Result next(Message& out);

    std::uint16_t closeCode() const noexcept { return closeCode_; }
    const std::string& error() const noexcept { return error_; }
    // Bytes buffered but not parsed yet.
    std::size_t buffered() const noexcept { return buffer_.size() - offset_; }

private:
    Result fail(std::uint16_t code, std::string why);

    std::size_t maxMessage_;
    std::vector<std::uint8_t> buffer_;
    std::size_t offset_ = 0;
    std::vector<std::uint8_t> fragments_; // a data message being assembled
    std::optional<Opcode> fragmentOpcode_;
    std::uint16_t closeCode_ = 0;
    std::string error_;
    bool failed_ = false;
};

// A server frame (unmasked, final).
std::vector<std::uint8_t> encodeFrame(Opcode opcode, const std::uint8_t* payload, std::size_t size);
std::vector<std::uint8_t> encodeText(std::string_view text);
std::vector<std::uint8_t> encodeClose(std::uint16_t code, std::string_view reason);
// A close frame's code (1005 "no status" when it carries none).
std::uint16_t closeCodeOf(const std::vector<std::uint8_t>& closePayload) noexcept;

} // namespace ezm::ws

// What EZM and its browser extension say over that WebSocket.
//
//   extension -> EZM, first message (text):  "EZM-HELLO 1 <pairing code>"
//   EZM -> extension (text):                  "EZM-WELCOME 1"
//   EZM -> extension (text), now and on change: "EZM-STATE source=<image|browser> camera=<on|off>"
//   extension -> EZM (binary):                a JPEG frame, at most kMaxFrameBytes
//   EZM closes with kCloseBadCode when the code is wrong (or missing), kCloseReplaced when
//   another browser connection took over.
namespace ezm::browservideo {

inline constexpr int kDefaultPort = 47851;
inline constexpr std::size_t kMaxFrameBytes = 4u * 1024u * 1024u;
inline constexpr int kMaxFrameWidth = 3840;
inline constexpr int kMaxFrameHeight = 2160;
inline constexpr std::uint16_t kCloseBadCode = 4001;
inline constexpr std::uint16_t kCloseReplaced = 4002;
inline constexpr std::uint16_t kCloseBadFrame = 4003;

// Pairing codes: 6 characters from an alphabet without look-alikes (0/O, 1/I/L).
inline constexpr std::string_view kCodeAlphabet = "ABCDEFGHJKMNPQRSTUVWXYZ23456789";
inline constexpr std::size_t kCodeLength = 6;
// A code from random bits (the caller supplies them from a decent source).
std::string makePairingCode(std::uint64_t random);
// Upper-cased, without spaces and dashes.
std::string normalizeCode(std::string_view code);
// Compares normalized codes in time that does not depend on where they differ.
bool pairingCodeMatches(std::string_view expected, std::string_view given) noexcept;
// The pairing code in a hello message, or nothing when it is not one.
std::optional<std::string> parseHello(std::string_view text);

// Width and height from a JPEG's frame header (SOFn), without decoding it.
std::optional<std::pair<int, int>> jpegSize(const std::uint8_t* data, std::size_t size) noexcept;

} // namespace ezm::browservideo
