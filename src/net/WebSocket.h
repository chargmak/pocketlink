// Minimal WebSocket client for the link cable relay, with a native backend per
// platform: WinHTTP (Windows), Java sockets via JNI (Android), POSIX sockets
// (Linux; ws:// only, used by tests against a local server).
// connect() blocks; messages are received on a background thread and picked
// up with poll(), so the game loop never waits on the network.
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace pl::net {

class WebSocket {
public:
    struct Message {
        bool binary = true;
        std::vector<uint8_t> data;
        std::string text() const { return std::string(data.begin(), data.end()); }
    };

    static std::unique_ptr<WebSocket> create();
    virtual ~WebSocket() = default;

    virtual bool connect(const std::string& url, std::string* error) = 0;
    virtual bool send(const void* data, size_t size, bool binary) = 0;
    bool sendText(const std::string& s) { return send(s.data(), s.size(), false); }
    virtual bool poll(Message* out) = 0;  // false when nothing is waiting
    virtual bool isOpen() const = 0;
    virtual std::string error() const = 0;  // why the connection closed, if it did
    virtual void close() = 0;
};

// Android: call once on the main thread (no-op elsewhere).
void initWebSocketPlatform();

}  // namespace pl::net
