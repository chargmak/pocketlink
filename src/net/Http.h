// Minimal blocking HTTPS client with a native backend per platform:
// WinHTTP (Windows), HttpURLConnection via JNI (Android), libcurl (Linux PCs),
// our own sockets + mbedTLS (handhelds such as the TrimUI Brick).
#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace pl::net {

struct Request {
    std::string method = "GET";
    std::string url;
    std::map<std::string, std::string> headers;
    std::vector<uint8_t> body;
    int timeoutSeconds = 20;
};

struct Response {
    int status = 0;  // 0 = network error (see error)
    std::vector<uint8_t> body;
    std::map<std::string, std::string> headers;  // lower-case names
    std::string error;

    bool ok() const { return status >= 200 && status < 300; }
    std::string text() const { return std::string(body.begin(), body.end()); }
};

Response send(const Request& req);

// Android only: call once on the main thread before any request (no-op elsewhere).
void initPlatform();

std::string urlEncode(const std::string& s);

}  // namespace pl::net
