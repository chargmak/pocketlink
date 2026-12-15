// A TCP connection with optional TLS (mbedTLS), shared by the WebSocket and
// HTTP clients on Windows and Linux (including the TrimUI Brick). Android
// uses Java's sockets instead.
//
// Small writes go out at once (Nagle's algorithm is off), which matters for
// the link cable: each frame's buttons are a few bytes.
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

namespace pl::net {

class Stream {
public:
    enum class Io { Ok, WantRead, WantWrite, Closed };

    Stream();
    ~Stream();
    Stream(const Stream&) = delete;
    Stream& operator=(const Stream&) = delete;

    // Blocking connect + TLS handshake. timeoutMs bounds the TCP connect.
    bool connect(const std::string& host, int port, bool tls, std::string* error, int timeoutMs = 10000);
    void close();
    bool isOpen() const;

    // Blocking mode (default after connect).
    bool writeAll(const void* data, size_t size);
    // Reads up to `size` bytes; returns 0 when the connection closed.
    size_t readSome(void* data, size_t size);
    bool readAll(void* data, size_t size);

    // Non-blocking mode, for a single I/O thread that both reads and writes.
    void setNonBlocking(bool on);
    // Writes as much as possible; *written gets the count.
    Io writeSome(const void* data, size_t size, size_t* written);
    Io readNb(void* data, size_t size, size_t* got);
    // True if TLS already holds decrypted bytes (poll on the socket won't see them).
    bool hasBuffered() const;
    // Waits until the socket is readable (or writable, if wantWrite) or wake() is called.
    void wait(bool wantWrite, int timeoutMs);
    void wake();  // from any thread

    struct Impl;

private:
    std::unique_ptr<Impl> d_;
};

// Splits "https://host:port/path" (or ws/wss). Returns false on a bad URL.
struct Url {
    bool tls = false;
    std::string host;
    int port = 0;
    std::string path;  // starts with '/'
    std::string hostHeader() const;
};
bool parseUrl(const std::string& url, Url* out);

}  // namespace pl::net
