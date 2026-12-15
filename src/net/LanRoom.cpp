#include "net/LanRoom.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#if defined(_WIN32)
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
using SockT = SOCKET;
static const SockT kBad = INVALID_SOCKET;
static int closeSock(SockT s) { return closesocket(s); }
static int pollSocks(WSAPOLLFD* f, size_t n, int ms) { return WSAPoll(f, static_cast<ULONG>(n), ms); }
using PollFd = WSAPOLLFD;
static bool wouldBlock() { return WSAGetLastError() == WSAEWOULDBLOCK; }
static void setNb(SockT s) { u_long on = 1; ioctlsocket(s, FIONBIO, &on); }
static void netInit() {
    static bool done = [] { WSADATA w; return WSAStartup(MAKEWORD(2, 2), &w) == 0; }();
    (void)done;
}
#else
#include <arpa/inet.h>
#include <cerrno>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
using SockT = int;
static const SockT kBad = -1;
static int closeSock(SockT s) { return ::close(s); }
static int pollSocks(pollfd* f, size_t n, int ms) { return ::poll(f, static_cast<nfds_t>(n), ms); }
using PollFd = pollfd;
static bool wouldBlock() { return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR; }
static void setNb(SockT s) { fcntl(s, F_SETFL, fcntl(s, F_GETFL, 0) | O_NONBLOCK); }
static void netInit() {}
#endif

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

namespace pl::net {

namespace {

constexpr int kMaxPlayers = 4;
constexpr size_t kMaxMessage = 4 * 1024 * 1024;  // file chunks are 256 KB

// ---- SHA-1 and base64, for the WebSocket handshake only ----
std::string sha1(const std::string& msg) {
    uint32_t h[5] = {0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0};
    std::string m = msg;
    uint64_t bits = static_cast<uint64_t>(msg.size()) * 8;
    m += static_cast<char>(0x80);
    while (m.size() % 64 != 56) m += '\0';
    for (int i = 7; i >= 0; --i) m += static_cast<char>((bits >> (i * 8)) & 0xff);
    auto rol = [](uint32_t v, int n) { return (v << n) | (v >> (32 - n)); };
    for (size_t off = 0; off < m.size(); off += 64) {
        uint32_t w[80];
        for (int i = 0; i < 16; ++i) {
            const auto* p = reinterpret_cast<const uint8_t*>(m.data() + off + i * 4);
            w[i] = (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3];
        }
        for (int i = 16; i < 80; ++i) w[i] = rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
        for (int i = 0; i < 80; ++i) {
            uint32_t f, k;
            if (i < 20) { f = (b & c) | (~b & d); k = 0x5A827999; }
            else if (i < 40) { f = b ^ c ^ d; k = 0x6ED9EBA1; }
            else if (i < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8F1BBCDC; }
            else { f = b ^ c ^ d; k = 0xCA62C1D6; }
            uint32_t t = rol(a, 5) + f + e + k + w[i];
            e = d; d = c; c = rol(b, 30); b = a; a = t;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e;
    }
    std::string out;
    for (uint32_t v : h)
        for (int i = 3; i >= 0; --i) out += static_cast<char>((v >> (i * 8)) & 0xff);
    return out;
}

std::string base64(const std::string& in) {
    static const char* t = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    size_t i = 0;
    for (; i + 2 < in.size(); i += 3) {
        uint32_t v = (uint8_t(in[i]) << 16) | (uint8_t(in[i + 1]) << 8) | uint8_t(in[i + 2]);
        out += t[v >> 18]; out += t[(v >> 12) & 63]; out += t[(v >> 6) & 63]; out += t[v & 63];
    }
    if (i + 1 == in.size()) {
        uint32_t v = uint8_t(in[i]) << 16;
        out += t[v >> 18]; out += t[(v >> 12) & 63]; out += "==";
    } else if (i + 2 == in.size()) {
        uint32_t v = (uint8_t(in[i]) << 16) | (uint8_t(in[i + 1]) << 8);
        out += t[v >> 18]; out += t[(v >> 12) & 63]; out += t[(v >> 6) & 63]; out += '=';
    }
    return out;
}

std::string jsonEscape(const std::string& s) {
    std::string o;
    for (unsigned char c : s) {
        if (c == '"' || c == '\\') { o += '\\'; o += static_cast<char>(c); }
        else if (c < 0x20) { char b[8]; snprintf(b, sizeof b, "\\u%04x", c); o += b; }
        else o += static_cast<char>(c);
    }
    return o;
}

std::string urlDecode(const std::string& s) {
    std::string o;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '+') o += ' ';
        else if (s[i] == '%' && i + 2 < s.size()) {
            o += static_cast<char>(std::stoi(s.substr(i + 1, 2), nullptr, 16));
            i += 2;
        } else o += s[i];
    }
    return o;
}

std::string queryParam(const std::string& path, const std::string& key) {
    size_t q = path.find('?');
    if (q == std::string::npos) return "";
    std::string qs = path.substr(q + 1);
    size_t pos = 0;
    while (pos <= qs.size()) {
        size_t amp = qs.find('&', pos);
        std::string kv = qs.substr(pos, amp == std::string::npos ? std::string::npos : amp - pos);
        size_t eq = kv.find('=');
        if (eq != std::string::npos && kv.substr(0, eq) == key) {
            try { return urlDecode(kv.substr(eq + 1)); } catch (...) { return ""; }
        }
        if (amp == std::string::npos) break;
        pos = amp + 1;
    }
    return "";
}

struct Client {
    SockT s = kBad;
    std::string in;         // bytes not yet parsed
    std::string out;        // bytes not yet sent
    bool upgraded = false;
    bool closing = false;   // drop once `out` is sent
    bool player = false;    // joined the room
    int slot = -1;
    std::string name;
    int build = 0;
    std::string fragments;  // a message split over several frames
    int fragOpcode = 0;
};

}  // namespace

struct LanRoom::Impl {
    SockT listen = kBad;
    std::vector<Client> clients;
    bool locked = false;

    void frame(Client& c, int opcode, const void* data, size_t n) {
        std::string f;
        f += static_cast<char>(0x80 | opcode);
        if (n < 126) {
            f += static_cast<char>(n);
        } else if (n < 65536) {
            f += static_cast<char>(126);
            f += static_cast<char>(n >> 8);
            f += static_cast<char>(n & 0xff);
        } else {
            f += static_cast<char>(127);
            for (int i = 7; i >= 0; --i) f += static_cast<char>((static_cast<uint64_t>(n) >> (i * 8)) & 0xff);
        }
        f.append(static_cast<const char*>(data), n);
        c.out += f;
        flush(c);
    }
    void text(Client& c, const std::string& s) { frame(c, 1, s.data(), s.size()); }

    void flush(Client& c) {
        while (!c.out.empty()) {
            int n = ::send(c.s, c.out.data(), static_cast<int>(std::min<size_t>(c.out.size(), 1 << 20)), MSG_NOSIGNAL);
            if (n > 0) { c.out.erase(0, static_cast<size_t>(n)); continue; }
            if (n < 0 && wouldBlock()) return;
            c.closing = true;
            c.out.clear();
            return;
        }
    }

    std::string playersJson() {
        std::string j = "[";
        bool first = true;
        for (auto& c : clients) {
            if (!c.player || c.closing) continue;
            if (!first) j += ',';
            first = false;
            j += "{\"slot\":" + std::to_string(c.slot) + ",\"name\":\"" + jsonEscape(c.name) +
                 "\",\"build\":" + std::to_string(c.build) + "}";
        }
        return j + "]";
    }
    void broadcastPlayers() {
        std::string msg = "{\"type\":\"players\",\"players\":" + playersJson() + "}";
        for (auto& c : clients)
            if (c.player && !c.closing) text(c, msg);
    }

    void fail(Client& c, const std::string& message) {
        text(c, "{\"type\":\"error\",\"message\":\"" + jsonEscape(message) + "\"}");
        std::string reason = "\x0f\xa0" + message.substr(0, 100);  // close code 4000
        frame(c, 8, reason.data(), reason.size());
        c.closing = true;
    }

    // HTTP upgrade request; returns false if more bytes are needed.
    bool handshake(Client& c) {
        size_t end = c.in.find("\r\n\r\n");
        if (end == std::string::npos) {
            if (c.in.size() > 16384) c.closing = true;
            return false;
        }
        std::string head = c.in.substr(0, end);
        c.in.erase(0, end + 4);
        std::string path;
        {
            size_t sp1 = head.find(' '), sp2 = head.find(' ', sp1 + 1);
            if (sp1 != std::string::npos && sp2 != std::string::npos) path = head.substr(sp1 + 1, sp2 - sp1 - 1);
        }
        std::string key;
        for (size_t pos = 0; pos < head.size();) {
            size_t eol = head.find("\r\n", pos);
            std::string line = head.substr(pos, eol == std::string::npos ? std::string::npos : eol - pos);
            std::string lower = line;
            std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char ch) { return std::tolower(ch); });
            if (lower.rfind("sec-websocket-key:", 0) == 0) {
                key = line.substr(18);
                key.erase(0, key.find_first_not_of(' '));
                key.erase(key.find_last_not_of(" \t") + 1);
            }
            if (eol == std::string::npos) break;
            pos = eol + 2;
        }
        if (key.empty() || path.rfind("/ws", 0) != 0) {
            c.out += "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
            flush(c);
            c.closing = true;
            return true;
        }
        std::string accept = base64(sha1(key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"));
        c.out += "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                 "Sec-WebSocket-Accept: " + accept + "\r\n\r\n";
        flush(c);
        c.upgraded = true;
        join(c, queryParam(path, "name"), std::atoi(queryParam(path, "build").c_str()));
        return true;
    }

    void join(Client& c, std::string name, int build) {
        if (locked) return fail(c, "That game has already started.");
        int count = 0;
        const Client* host = nullptr;
        bool used[kMaxPlayers] = {};
        for (auto& o : clients) {
            if (!o.player || o.closing) continue;
            ++count;
            if (o.slot == 0) host = &o;
            if (o.slot >= 0 && o.slot < kMaxPlayers) used[o.slot] = true;
        }
        if (count >= kMaxPlayers) return fail(c, "This room is full (4 players).");
        if (host && host->build != build) {
            return fail(c, "Everyone needs the same PocketLink version. The host has version 0.1." +
                               std::to_string(host->build) + ", you have 0.1." + std::to_string(build) +
                               ". Update and try again.");
        }
        int slot = 0;
        while (used[slot]) ++slot;
        if (name.empty()) name = "Player";
        if (name.size() > 24) name.resize(24);
        c.player = true;
        c.slot = slot;
        c.name = name;
        c.build = build;
        text(c, "{\"type\":\"welcome\",\"slot\":" + std::to_string(slot) + ",\"players\":" + playersJson() + "}");
        broadcastPlayers();
    }

    void message(Client& c, int opcode, std::string& data) {
        if (opcode == 1) {  // text: only {"type":"lock"} from the host matters
            if (c.slot == 0 && data.find("\"lock\"") != std::string::npos) locked = true;
            return;
        }
        if (data.empty()) return;
        const uint8_t target = static_cast<uint8_t>(data[0]);
        data[0] = static_cast<char>(c.slot);
        for (auto& o : clients) {
            if (&o == &c || !o.player || o.closing) continue;
            if (target != 255 && o.slot != target) continue;
            frame(o, 2, data.data(), data.size());
        }
    }

    // Parses as many frames as are complete.
    void frames(Client& c) {
        while (!c.closing) {
            if (c.in.size() < 2) return;
            const auto* p = reinterpret_cast<const uint8_t*>(c.in.data());
            const bool fin = p[0] & 0x80;
            const int opcode = p[0] & 0x0f;
            const bool masked = p[1] & 0x80;
            uint64_t len = p[1] & 0x7f;
            size_t pos = 2;
            if (len == 126) {
                if (c.in.size() < 4) return;
                len = (uint64_t(p[2]) << 8) | p[3];
                pos = 4;
            } else if (len == 127) {
                if (c.in.size() < 10) return;
                len = 0;
                for (int i = 0; i < 8; ++i) len = (len << 8) | p[2 + i];
                pos = 10;
            }
            if (len > kMaxMessage) { c.closing = true; return; }
            const size_t maskPos = pos;
            if (masked) pos += 4;
            if (c.in.size() < pos + len) return;
            std::string data = c.in.substr(pos, static_cast<size_t>(len));
            if (masked)
                for (size_t i = 0; i < data.size(); ++i) data[i] = static_cast<char>(data[i] ^ c.in[maskPos + (i & 3)]);
            c.in.erase(0, pos + static_cast<size_t>(len));

            if (opcode == 8) { frame(c, 8, nullptr, 0); c.closing = true; return; }
            if (opcode == 9) { frame(c, 10, data.data(), data.size()); continue; }
            if (opcode == 10) continue;
            if (opcode == 0) {
                c.fragments += data;
                if (c.fragments.size() > kMaxMessage) { c.closing = true; return; }
                if (fin) { std::string whole; whole.swap(c.fragments); message(c, c.fragOpcode, whole); }
                continue;
            }
            if (!fin) { c.fragOpcode = opcode; c.fragments = data; continue; }
            message(c, opcode, data);
        }
    }
};

LanRoom::LanRoom() : d_(std::make_unique<Impl>()) {}
LanRoom::~LanRoom() { stop(); }

bool LanRoom::start(int preferredPort, std::string* error) {
    stop();
    netInit();
    SockT s = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == kBad) {
        if (error) *error = "Couldn't open a network socket.";
        return false;
    }
    int one = 1;
#if !defined(_WIN32)
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&one), sizeof one);
#endif
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    a.sin_port = htons(static_cast<uint16_t>(preferredPort));
    if (::bind(s, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0) {
        a.sin_port = 0;  // taken: any free port will do, the server tells the others which
        if (::bind(s, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0) {
            closeSock(s);
            if (error) *error = "Couldn't open a network port for the game.";
            return false;
        }
    }
    if (::listen(s, 8) != 0) {
        closeSock(s);
        if (error) *error = "Couldn't open a network port for the game.";
        return false;
    }
    socklen_t len = sizeof a;
    getsockname(s, reinterpret_cast<sockaddr*>(&a), &len);
    port_ = ntohs(a.sin_port);
    setNb(s);
    d_->listen = s;
    d_->locked = false;
    stop_ = false;
    thread_ = std::thread([this] { loop(); });
    return true;
}

void LanRoom::stop() {
    if (!thread_.joinable()) return;
    stop_ = true;
    thread_.join();
    for (auto& c : d_->clients) closeSock(c.s);
    d_->clients.clear();
    closeSock(d_->listen);
    d_->listen = kBad;
    port_ = 0;
}

void LanRoom::loop() {
    Impl& d = *d_;
    std::vector<PollFd> fds;
    char buf[65536];
    while (!stop_) {
        fds.clear();
        PollFd l{};
        l.fd = d.listen;
        l.events = POLLIN;
        fds.push_back(l);
        for (auto& c : d.clients) {
            PollFd f{};
            f.fd = c.s;
            f.events = POLLIN | (c.out.empty() ? 0 : POLLOUT);
            fds.push_back(f);
        }
        if (pollSocks(fds.data(), fds.size(), 100) < 0) continue;

        if (fds[0].revents & POLLIN) {
            for (;;) {
                SockT s = ::accept(d.listen, nullptr, nullptr);
                if (s == kBad) break;
                setNb(s);
                int one = 1;
                setsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&one), sizeof one);
#if defined(SO_NOSIGPIPE)
                setsockopt(s, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
#endif
                Client c;
                c.s = s;
                d.clients.push_back(std::move(c));
            }
        }
        // fds[i + 1] belongs to clients[i] for the clients that existed before accept().
        const size_t polled = fds.size() - 1;
        for (size_t i = 0; i < polled && i < d.clients.size(); ++i) {
            Client& c = d.clients[i];
            const auto re = fds[i + 1].revents;
            if (re & POLLOUT) d.flush(c);
            if (re & (POLLIN | POLLHUP | POLLERR)) {
                for (;;) {
                    int n = ::recv(c.s, buf, sizeof buf, 0);
                    if (n > 0) { c.in.append(buf, static_cast<size_t>(n)); continue; }
                    if (n < 0 && wouldBlock()) break;
                    c.closing = true;
                    c.out.clear();
                    break;
                }
                if (!c.upgraded && !c.closing) d.handshake(c);
                if (c.upgraded) d.frames(c);
            }
        }
        // Drop finished connections and tell the room who is left.
        bool playerLeft = false;
        for (auto it = d.clients.begin(); it != d.clients.end();) {
            if (it->closing && it->out.empty()) {
                playerLeft |= it->player;
                closeSock(it->s);
                it = d.clients.erase(it);
            } else {
                ++it;
            }
        }
        if (playerLeft) d.broadcastPlayers();
    }
}

std::string lanAddress() {
    netInit();
    SockT s = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == kBad) return "";
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(53);
    inet_pton(AF_INET, "8.8.8.8", &a.sin_addr);  // a UDP "connect" sends no packets
    std::string out;
    if (::connect(s, reinterpret_cast<sockaddr*>(&a), sizeof a) == 0) {
        sockaddr_in me{};
        socklen_t len = sizeof me;
        if (getsockname(s, reinterpret_cast<sockaddr*>(&me), &len) == 0) {
            char ip[INET_ADDRSTRLEN] = {};
            inet_ntop(AF_INET, &me.sin_addr, ip, sizeof ip);
            out = ip;
            if (out == "0.0.0.0" || out.rfind("127.", 0) == 0) out.clear();
        }
    }
    closeSock(s);
    return out;
}

bool canReach(const std::string& host, int port, int timeoutMs) {
    netInit();
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(static_cast<uint16_t>(port));
    if (inet_pton(AF_INET, host.c_str(), &a.sin_addr) != 1) return false;
    SockT s = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == kBad) return false;
    setNb(s);
    bool ok = false;
    int r = ::connect(s, reinterpret_cast<sockaddr*>(&a), sizeof a);
    if (r == 0) {
        ok = true;
    } else {
        PollFd f{};
        f.fd = s;
        f.events = POLLOUT;
        if (pollSocks(&f, 1, timeoutMs) > 0 && (f.revents & POLLOUT)) {
            int err = 0;
            socklen_t len = sizeof err;
            getsockopt(s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&err), &len);
            ok = err == 0;
        }
    }
    closeSock(s);
    return ok;
}

}  // namespace pl::net
