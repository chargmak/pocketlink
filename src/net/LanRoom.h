// Same Wi-Fi link: the host's device runs the link room itself, so button
// presses go straight across the local network instead of through the
// internet relay.
//
// LanRoom speaks exactly the relay's room protocol (see server/src/index.js,
// class LinkRoom) over plain WebSocket, so LinkSession works unchanged: the
// host connects to ws://127.0.0.1:<port>/ws and the others to
// ws://<host's address>:<port>/ws.
//
// The server only keeps a note of the room (code, address, port) so others
// can find it by code or see it under "Games on this Wi-Fi".
#pragma once

#include <atomic>
#include <memory>
#include <string>
#include <thread>

namespace pl::net {

class LanRoom {
public:
    LanRoom();
    ~LanRoom();
    LanRoom(const LanRoom&) = delete;
    LanRoom& operator=(const LanRoom&) = delete;

    // Listens on all interfaces, on `preferredPort` if it is free, otherwise any port.
    bool start(int preferredPort, std::string* error);
    void stop();
    bool running() const { return thread_.joinable(); }
    int port() const { return port_; }

    struct Impl;

private:
    void loop();
    std::unique_ptr<Impl> d_;
    std::thread thread_;
    std::atomic<bool> stop_{false};
    int port_ = 0;
};

// This device's address on the local network (IPv4), or "" if there is none.
// Sends nothing: it asks the system which address it would use for the internet.
std::string lanAddress();

// Connects to host:port and gives up after timeoutMs. True if something listens there.
bool canReach(const std::string& host, int port, int timeoutMs);

}  // namespace pl::net
