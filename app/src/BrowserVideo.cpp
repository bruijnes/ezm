// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#include "BrowserVideo.h"

#include <ezm/CameraFrame.h>
#include <ezm/WebSocket.h>

#include <atomic>
#include <deque>
#include <functional>
#include <mutex>

namespace bv = ezm::browservideo;
namespace ws = ezm::ws;

namespace {

constexpr int kHandshakeTimeoutMs = 3000;
constexpr int kHelloTimeoutMs = 5000;
constexpr std::size_t kMaxRequestHead = 8192;
constexpr int kRefusalPauseMs = 500; // after a wrong pairing code: no rapid guessing
constexpr juce::uint32 kIdleTimeoutMs = 60000; // the extension pings every 20 s

class LambdaThread final : public juce::Thread
{
public:
    LambdaThread(const juce::String& name, std::function<void(LambdaThread&)> body) : juce::Thread(name), body_(std::move(body)) {}
    ~LambdaThread() override { stopThread(5000); }
    void run() override { body_(*this); }

private:
    std::function<void(LambdaThread&)> body_;
};

juce::uint32 nowMs() { return juce::Time::getMillisecondCounter(); }

// Waits, but returns soon after the thread is asked to stop.
void pause(juce::Thread& thread, int ms)
{
    for (int waited = 0; waited < ms && !thread.threadShouldExit(); waited += 50) juce::Thread::sleep(50);
}

// Writes everything (the socket may be in non-blocking mode); false when it failed.
bool sendAll(juce::StreamingSocket& socket, const void* data, std::size_t size)
{
    const auto* p = static_cast<const char*>(data);
    const auto deadline = nowMs() + 2000;
    while (size > 0) {
        const int n = socket.write(p, static_cast<int>(std::min<std::size_t>(size, 1 << 20)));
        if (n > 0) {
            p += n;
            size -= static_cast<std::size_t>(n);
            continue;
        }
        if (nowMs() > deadline || socket.waitUntilReady(false, 50) < 0) return false;
    }
    return true;
}

bool sendAll(juce::StreamingSocket& socket, const std::vector<std::uint8_t>& bytes)
{
    return sendAll(socket, bytes.data(), bytes.size());
}

bool sendAll(juce::StreamingSocket& socket, const std::string& text) { return sendAll(socket, text.data(), text.size()); }

} // namespace

struct BrowserVideoServer::Impl
{
    // Settings, from any thread.
    std::atomic<int> port{ 0 };
    std::atomic<int> fit{ 0 }; // VirtualCamera::Fit
    std::atomic<bool> mirror{ false };
    std::atomic<bool> browserSource{ false }, cameraOn{ false };
    std::atomic<int> stateVersion{ 0 };

    mutable std::mutex mutex; // guards everything below
    std::string code;
    Status status;
    std::deque<juce::uint32> arrivals; // when frames arrived, for the frame rate
    std::vector<std::uint8_t> pending;   // the newest JPEG not decoded yet
    bool hasPending = false;
    juce::Image latest;
    juce::uint64 latestSerial = 0;
    std::atomic<juce::uint32> lastFrameAt{ 0 };
    std::atomic<bool> anyFrame{ false };

    juce::WaitableEvent decodeWanted;
    std::unique_ptr<LambdaThread> network, decoder;

    struct Client
    {
        std::unique_ptr<juce::StreamingSocket> socket;
        ws::FrameParser parser{ bv::kMaxFrameBytes };
        int stateSent = -1;
        juce::uint32 lastHeard = nowMs();
    };

    juce::uint32 refusedAt = 0; // network thread only
    bool recentlyRefused = false;

    // Runs while a new connection is being set up, so the paired one keeps flowing.
    using Idle = std::function<void()>;

    void setStatus(const std::function<void(Status&)>& change)
    {
        const std::lock_guard lock(mutex);
        change(status);
    }

    void refused(const juce::String& why)
    {
        setStatus([&](Status& s) { s.lastRefusal = why; });
    }

    std::string stateMessage() const
    {
        return std::string("EZM-STATE source=") + (browserSource ? "browser" : "image") + " camera=" + (cameraOn ? "on" : "off");
    }

    // Reads into `buffer` once data is there, up to timeoutMs; false when the peer went
    // away (or the thread is asked to stop). idle, if any, runs between short waits.
    static bool readSome(juce::StreamingSocket& socket, juce::Thread& thread, int timeoutMs, std::vector<std::uint8_t>& buffer,
                         bool& timedOut, const Idle& idle = nullptr)
    {
        timedOut = false;
        const auto deadline = nowMs() + static_cast<juce::uint32>(timeoutMs);
        for (;;) {
            if (thread.threadShouldExit()) return false;
            const auto now = nowMs();
            const int slice = now >= deadline ? 0 : static_cast<int>(std::min<juce::uint32>(deadline - now, idle ? 5 : 100));
            const int ready = socket.waitUntilReady(true, slice);
            if (idle) idle();
            if (ready < 0) return false;
            if (ready == 0) {
                if (nowMs() >= deadline) {
                    timedOut = true;
                    return true;
                }
                continue;
            }
            std::uint8_t chunk[65536];
            const int n = socket.read(chunk, sizeof chunk, false);
            if (n <= 0) return false; // readable but nothing: closed
            buffer.insert(buffer.end(), chunk, chunk + n);
            return true;
        }
    }

    // The opening handshake and the hello with the pairing code. Returns the client when
    // both are right; otherwise answers (HTTP error or a close frame) and returns null.
    std::unique_ptr<Client> open(std::unique_ptr<juce::StreamingSocket> socket, juce::Thread& thread, int listenPort, const Idle& idle)
    {
        std::vector<std::uint8_t> buffer;
        std::size_t headEnd = 0;
        const auto started = nowMs();
        while (headEnd == 0) {
            const int left = kHandshakeTimeoutMs - static_cast<int>(nowMs() - started);
            bool timedOut = false;
            if (left <= 0 || !readSome(*socket, thread, left, buffer, timedOut, idle) || timedOut) return nullptr;
            headEnd = ws::findHeadEnd(std::string_view(reinterpret_cast<const char*>(buffer.data()), buffer.size()));
            if (headEnd == 0 && buffer.size() > kMaxRequestHead) {
                sendAll(*socket, ws::handshakeResponse({ 400, {}, {} }));
                return nullptr;
            }
        }
        const auto request = ws::parseRequest(std::string_view(reinterpret_cast<const char*>(buffer.data()), headEnd));
        const auto handshake = request ? ws::checkHandshake(*request, listenPort) : ws::Handshake{ 400, "malformed request", {} };
        sendAll(*socket, ws::handshakeResponse(handshake));
        if (handshake.status != 101) {
            refused(juce::String(handshake.reason));
            return nullptr;
        }

        auto client = std::make_unique<Client>();
        client->socket = std::move(socket);
        client->parser.feed(buffer.data() + headEnd, buffer.size() - headEnd);
        // The first message must be the hello with the right code.
        const auto helloStarted = nowMs();
        for (;;) {
            ws::FrameParser::Message message;
            const auto result = client->parser.next(message);
            if (result == ws::FrameParser::Result::Error) {
                sendAll(*client->socket, ws::encodeClose(client->parser.closeCode(), client->parser.error()));
                refused("protocol error before pairing");
                return nullptr;
            }
            if (result == ws::FrameParser::Result::Message) {
                if (message.opcode == ws::Opcode::Ping) {
                    sendAll(*client->socket, ws::encodeFrame(ws::Opcode::Pong, message.payload.data(), message.payload.size()));
                    continue;
                }
                std::optional<std::string> given;
                if (message.opcode == ws::Opcode::Text)
                    given = bv::parseHello(std::string_view(reinterpret_cast<const char*>(message.payload.data()), message.payload.size()));
                std::string expected;
                {
                    const std::lock_guard lock(mutex);
                    expected = code;
                }
                if (!given || !bv::pairingCodeMatches(expected, *given)) {
                    sendAll(*client->socket, ws::encodeClose(bv::kCloseBadCode, "wrong pairing code"));
                    refused(given ? "wrong pairing code" : "no pairing code");
                    refusedAt = nowMs();
                    recentlyRefused = true;
                    return nullptr;
                }
                if (!sendAll(*client->socket, ws::encodeText("EZM-WELCOME 1"))) return nullptr;
                return client;
            }
            std::vector<std::uint8_t> more;
            bool timedOut = false;
            const int left = kHelloTimeoutMs - static_cast<int>(nowMs() - helloStarted);
            if (left <= 0 || !readSome(*client->socket, thread, left, more, timedOut, idle) || timedOut) {
                refused("no pairing code");
                return nullptr;
            }
            client->parser.feed(more.data(), more.size());
        }
    }

    void submitFrame(std::vector<std::uint8_t>&& jpeg)
    {
        const auto size = bv::jpegSize(jpeg.data(), jpeg.size());
        if (!size || size->first > bv::kMaxFrameWidth || size->second > bv::kMaxFrameHeight) return; // not a usable JPEG
        const auto now = nowMs();
        {
            const std::lock_guard lock(mutex);
            pending = std::move(jpeg); // replaces one the decoder did not get to
            hasPending = true;
            arrivals.push_back(now);
            while (!arrivals.empty() && now - arrivals.front() > 2000) arrivals.pop_front();
        }
        decodeWanted.signal();
    }

    // Handles what the client sent; false when the connection is over.
    bool service(Client& client, juce::Thread& thread, int waitMs)
    {
        if (const int version = stateVersion.load(); version != client.stateSent) {
            client.stateSent = version;
            if (!sendAll(*client.socket, ws::encodeText(stateMessage()))) return false;
        }
        std::vector<std::uint8_t> bytes;
        bool timedOut = false;
        if (!readSome(*client.socket, thread, waitMs, bytes, timedOut)) return false;
        if (timedOut) return nowMs() - client.lastHeard < kIdleTimeoutMs; // a half-open connection
        client.lastHeard = nowMs();
        client.parser.feed(bytes.data(), bytes.size());
        for (;;) {
            ws::FrameParser::Message message;
            switch (client.parser.next(message)) {
            case ws::FrameParser::Result::NeedMore: return true;
            case ws::FrameParser::Result::Error:
                sendAll(*client.socket, ws::encodeClose(client.parser.closeCode(), client.parser.error()));
                return false;
            case ws::FrameParser::Result::Message: break;
            }
            switch (message.opcode) {
            case ws::Opcode::Binary: submitFrame(std::move(message.payload)); break;
            case ws::Opcode::Ping:
                if (!sendAll(*client.socket, ws::encodeFrame(ws::Opcode::Pong, message.payload.data(), message.payload.size())))
                    return false;
                break;
            case ws::Opcode::Close:
                sendAll(*client.socket, ws::encodeClose(ws::kCloseNormal, {}));
                return false;
            default: break; // text and pongs: nothing to do
            }
        }
    }

    void runNetwork(juce::Thread& thread, int listenPort)
    {
        juce::StreamingSocket listener;
        while (!listener.createListener(listenPort, "127.0.0.1")) {
            setStatus([&](Status& s) {
                s.listening = false;
                s.error = "port " + juce::String(listenPort) + " is in use";
            });
            pause(thread, 2000);
            if (thread.threadShouldExit()) return;
        }
        setStatus([](Status& s) {
            s.listening = true;
            s.error = {};
        });
        std::unique_ptr<Client> client;
        auto drop = [&](std::uint16_t closeCode, const char* reason) {
            if (!client) return;
            if (closeCode != 0) sendAll(*client->socket, ws::encodeClose(closeCode, reason));
            client.reset();
            setStatus([](Status& s) { s.connected = false; });
        };
        const Idle serviceCurrent = [&] {
            if (client && !service(*client, thread, 0)) drop(0, nullptr);
        };
        while (!thread.threadShouldExit()) {
            if (listener.waitUntilReady(true, client ? 0 : 100) == 1) {
                if (std::unique_ptr<juce::StreamingSocket> socket(listener.waitForNextConnection()); socket != nullptr) {
                    if (recentlyRefused && nowMs() - refusedAt < static_cast<juce::uint32>(kRefusalPauseMs))
                        continue; // just after a wrong code: no rapid guessing (closes it)
                    if (auto fresh = open(std::move(socket), thread, listenPort, serviceCurrent)) {
                        // One browser at a time: the newest paired one wins (the old one
                        // is often a connection the browser has given up on).
                        drop(bv::kCloseReplaced, "another browser connected");
                        client = std::move(fresh);
                        setStatus([](Status& s) {
                            s.connected = true;
                            s.lastRefusal = {};
                        });
                    }
                }
            }
            if (client && !service(*client, thread, 20)) drop(0, nullptr);
        }
        drop(1001, "EZM is closing");
        setStatus([](Status& s) { s.listening = false; });
    }

    void runDecoder(juce::Thread& thread)
    {
        juce::JPEGImageFormat jpeg;
        while (!thread.threadShouldExit()) {
            decodeWanted.wait(100);
            std::vector<std::uint8_t> bytes;
            {
                const std::lock_guard lock(mutex);
                if (!hasPending) continue;
                bytes.swap(pending);
                hasPending = false;
            }
            juce::MemoryInputStream stream(bytes.data(), bytes.size(), false);
            // As a software image: the native one is Direct2D-backed on Windows, which is
            // not for this thread.
            const auto image = juce::SoftwareImageType().convert(jpeg.decodeImage(stream));
            if (!image.isValid()) continue;
            auto frame = VirtualCamera::renderFrame(image, static_cast<VirtualCamera::Fit>(fit.load()),
                                                    static_cast<int>(ezm::camera::kWidth), static_cast<int>(ezm::camera::kHeight),
                                                    mirror.load());
            {
                const std::lock_guard lock(mutex);
                // The time first, so that a reader that sees the new serial sees it too.
                lastFrameAt = nowMs();
                anyFrame = true;
                latest = std::move(frame);
                ++latestSerial;
            }
        }
    }
};

BrowserVideoServer::BrowserVideoServer() : impl_(std::make_unique<Impl>()) {}

BrowserVideoServer::~BrowserVideoServer() { stop(); }

void BrowserVideoServer::start(int port)
{
    if (running() && impl_->port == port) return;
    stop();
    impl_->port = port;
    impl_->decoder = std::make_unique<LambdaThread>("EZM browser video decoder", [impl = impl_.get()](LambdaThread& t) { impl->runDecoder(t); });
    impl_->network = std::make_unique<LambdaThread>("EZM browser video server",
                                                    [impl = impl_.get(), port](LambdaThread& t) { impl->runNetwork(t, port); });
    impl_->decoder->startThread();
    impl_->network->startThread();
}

void BrowserVideoServer::stop()
{
    if (impl_->network) impl_->network->signalThreadShouldExit();
    if (impl_->decoder) impl_->decoder->signalThreadShouldExit();
    impl_->decodeWanted.signal();
    impl_->network.reset();
    impl_->decoder.reset();
    const std::lock_guard lock(impl_->mutex);
    impl_->status = {};
    impl_->arrivals.clear();
    impl_->latest = {};
    impl_->pending.clear();
    impl_->hasPending = false;
    impl_->anyFrame = false;
}

bool BrowserVideoServer::running() const noexcept { return impl_->network != nullptr; }

void BrowserVideoServer::setPairingCode(const juce::String& code)
{
    const std::lock_guard lock(impl_->mutex);
    impl_->code = code.toStdString();
}

void BrowserVideoServer::setRender(VirtualCamera::Fit fit, bool mirror)
{
    impl_->fit = static_cast<int>(fit);
    impl_->mirror = mirror;
}

void BrowserVideoServer::setCameraState(bool browserSource, bool cameraOn)
{
    if (impl_->browserSource == browserSource && impl_->cameraOn == cameraOn) return;
    impl_->browserSource = browserSource;
    impl_->cameraOn = cameraOn;
    ++impl_->stateVersion;
}

bool BrowserVideoServer::takeFrame(juce::Image& frame, juce::uint64& serial) const
{
    const std::lock_guard lock(impl_->mutex);
    if (!impl_->latest.isValid() || impl_->latestSerial == serial) return false;
    frame = impl_->latest;
    serial = impl_->latestSerial;
    return true;
}

juce::uint32 BrowserVideoServer::msSinceLastFrame() const noexcept
{
    return impl_->anyFrame ? nowMs() - impl_->lastFrameAt.load() : 0xFFFFFFFFu;
}

BrowserVideoServer::Status BrowserVideoServer::status() const
{
    const std::lock_guard lock(impl_->mutex);
    auto s = impl_->status;
    const auto now = nowMs();
    int recent = 0;
    for (const auto t : impl_->arrivals)
        if (now - t <= 1000) ++recent;
    s.fps = recent;
    return s;
}

juce::String BrowserVideoServer::describe() const
{
    const auto s = status();
    if (!running()) return "off";
    if (!s.listening) return s.error.isNotEmpty() ? s.error : juce::String("starting...");
    if (s.connected) return s.fps > 0 ? "connected, " + juce::String(juce::roundToInt(s.fps)) + " fps" : juce::String("connected, no video playing");
    juce::String text = "waiting for the browser extension";
    if (s.lastRefusal.isNotEmpty()) text << " (last attempt refused: " << s.lastRefusal << ")";
    return text;
}
