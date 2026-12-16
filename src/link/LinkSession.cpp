#include "link/LinkSession.h"

#include <cmath>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <cstring>

#include <nlohmann/json.hpp>

#include "net/Http.h"

namespace pl {

namespace {

// Message types (first byte after the relay's target/sender byte).
enum : uint8_t {
    kHello = 1,   // u8 gba, u32 crc, u32 romSize, u32 saveSize, str title
    kStart = 2,   // i64 epochMs, u8 delay, u8 n, u8 slots[n]
    kFile = 3,    // u8 kind (0 rom, 1 save), u32 total, u32 offset, bytes
    kInput = 4,   // u32 firstFrame, u8 count, u16 keys[count]
    kHash = 5,    // u32 frame, u32 hash
    kPing = 6,    // u64 t
    kPong = 7,    // u64 t
};
constexpr uint8_t kAll = 255;
constexpr size_t kChunk = 256 * 1024;

uint64_t nowNs() {
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                     std::chrono::steady_clock::now().time_since_epoch())
                                     .count());
}

struct Writer {
    std::vector<uint8_t> b;
    void u8(uint8_t v) { b.push_back(v); }
    void u16(uint16_t v) { u8(v & 0xff), u8(v >> 8); }
    void u32(uint32_t v) { u16(v & 0xffff), u16(v >> 16); }
    void u64(uint64_t v) { u32(static_cast<uint32_t>(v)), u32(static_cast<uint32_t>(v >> 32)); }
    void str(const std::string& s) {
        u16(static_cast<uint16_t>(std::min<size_t>(s.size(), 200)));
        b.insert(b.end(), s.begin(), s.begin() + std::min<size_t>(s.size(), 200));
    }
    void bytes(const uint8_t* p, size_t n) { b.insert(b.end(), p, p + n); }
};

struct Reader {
    const std::vector<uint8_t>& b;
    size_t pos;
    bool ok = true;
    bool need(size_t n) {
        if (pos + n > b.size()) ok = false;
        return ok;
    }
    uint8_t u8() { return need(1) ? b[pos++] : 0; }
    uint16_t u16() { uint16_t lo = u8(); return static_cast<uint16_t>(lo | (u8() << 8)); }
    uint32_t u32() { uint32_t lo = u16(); return lo | (static_cast<uint32_t>(u16()) << 16); }
    uint64_t u64() { uint64_t lo = u32(); return lo | (static_cast<uint64_t>(u32()) << 32); }
    std::string str() {
        size_t n = u16();
        if (!need(n)) return {};
        std::string s(b.begin() + pos, b.begin() + pos + n);
        pos += n;
        return s;
    }
};

std::string wsUrl(const std::string& server) {
    std::string s = server;
    while (!s.empty() && s.back() == '/') s.pop_back();
    if (s.rfind("https://", 0) == 0) return "wss://" + s.substr(8);
    if (s.rfind("http://", 0) == 0) return "ws://" + s.substr(7);
    return s;
}

}  // namespace

LinkSession::LinkSession() = default;

LinkSession::~LinkSession() { leave(); }

void LinkSession::host(const std::string& server, const std::string& name, int build, LinkGame game) {
    leave();
    game_ = std::move(game);
    connectAsync(server, "", name, build, Mode::HostOnline);
}

void LinkSession::hostLan(const std::string& server, const std::string& name, int build, LinkGame game) {
    leave();
    game_ = std::move(game);
    connectAsync(server, "", name, build, Mode::HostLan);
}

namespace {
constexpr int kLanPort = 47611;
std::string trimServer(std::string s) {
    while (!s.empty() && s.back() == '/') s.pop_back();
    return s;
}
}  // namespace

void LinkSession::lanNotice(const char* method) {
    if (!lan_ || !isHost() || code_.empty() || !lanRoom_) return;
    net::Request req;
    req.method = method;
    req.url = trimServer(server_) + "/v1/link/rooms/" + code_ + "/lan";
    req.timeoutSeconds = 10;
    if (std::string(method) == "POST") {
        nlohmann::json j = {{"addr", lanAddr_}, {"port", lanRoom_->port()}, {"name", peers_.count(0) ? peers_[0].name : "Player"},
                            {"title", game_.title}, {"gba", game_.gba}};
        std::string b = j.dump();
        req.body.assign(b.begin(), b.end());
        req.headers["content-type"] = "application/json";
    }
    std::thread([req] { net::send(req); }).detach();  // best effort; the room works without it
}

std::vector<LinkSession::NearbyGame> LinkSession::nearby(const std::string& server, bool* ok) {
    std::vector<NearbyGame> out;
    net::Request req;
    req.url = trimServer(server) + "/v1/link/nearby";
    req.timeoutSeconds = 10;
    net::Response r = net::send(req);
    if (ok) *ok = r.ok();
    if (!r.ok()) return out;
    try {
        for (const auto& g : nlohmann::json::parse(r.text()).value("games", nlohmann::json::array())) {
            NearbyGame n;
            n.code = g.value("code", "");
            n.name = g.value("name", "Player");
            n.title = g.value("title", "");
            n.gba = g.value("gba", false);
            if (n.code.size() == 6) out.push_back(n);
        }
    } catch (...) {
    }
    return out;
}

void LinkSession::join(const std::string& server, const std::string& code, const std::string& name,
                       int build, LinkGame game) {
    leave();
    game_ = std::move(game);
    std::string c;
    for (char ch : code) {
        if (std::isalnum(static_cast<unsigned char>(ch))) c += static_cast<char>(std::toupper(ch));
    }
    connectAsync(server, c, name, build, Mode::Join);
}

void LinkSession::connectAsync(const std::string& server, const std::string& code, const std::string& name,
                               int build, Mode mode) {
    state_ = State::Connecting;
    error_.clear();
    code_ = code;
    server_ = server;
    connectDone_ = false;
    ws_ = net::WebSocket::create();
    net::WebSocket* ws = ws_.get();
    std::string lanUrl;  // set when the room is on this device or on the local network
    if (mode == Mode::HostLan) {
        lan_ = true;
        lanAddr_ = net::lanAddress();
        if (const char* dbg = std::getenv("PL_DEBUG_LAN_ADDR")) lanAddr_ = dbg;  // local server tests
        lanRoom_ = std::make_unique<net::LanRoom>();
        std::string err;
        if (lanAddr_.empty()) {
            connectDone_ = true;
            connectError_ = "This device isn't on a Wi-Fi network. Connect to Wi-Fi and try again.";
            connectThread_ = std::thread([] {});
            return;
        }
        if (!lanRoom_->start(kLanPort, &err)) {
            connectDone_ = true;
            connectError_ = err;
            connectThread_ = std::thread([] {});
            return;
        }
        lanUrl = "ws://127.0.0.1:" + std::to_string(lanRoom_->port());
    }
    const bool create = mode != Mode::Join;
    const std::string addr = lanAddr_;
    const int port = lanRoom_ ? lanRoom_->port() : 0;
    const std::string title = game_.title;
    const bool gba = game_.gba;
    connectThread_ = std::thread([this, ws, server, code, name, build, create, lanUrl, addr, port, title, gba] {
        std::string err, roomCode = code, url = lanUrl;
        if (!create && roomCode.size() == 6) {
            // A same-Wi-Fi room? Then the server knows the host's address on the local network.
            net::Request req;
            req.url = server + "/v1/link/rooms/" + roomCode + "/lan";
            req.timeoutSeconds = 10;
            net::Response r = net::send(req);
            if (r.status == 0) err = "Can't reach the server. Check your internet connection.";
            if (r.ok()) {
                try {
                    auto j = nlohmann::json::parse(r.text());
                    std::string a = j.value("addr", "");
                    int p = j.value("port", 0);
                    if (!net::canReach(a, p, 2500)) {
                        err = "This game is hosted on a Wi-Fi network this device can't reach. Join from the "
                              "same Wi-Fi as the host, or ask them to host online instead.";
                    } else {
                        url = "ws://" + a + ":" + std::to_string(p);
                        lan_ = true;
                    }
                } catch (...) {
                    err = "The server sent an unexpected reply.";
                }
            }
        }
        if (err.empty() && create) {
            net::Request req;
            req.method = "POST";
            req.url = server + "/v1/link/rooms";
            if (!lanUrl.empty()) {
                std::string b = nlohmann::json{{"lan", {{"addr", addr}, {"port", port}, {"name", name},
                                                        {"title", title}, {"gba", gba}}}}.dump();
                req.body.assign(b.begin(), b.end());
                req.headers["content-type"] = "application/json";
            }
            net::Response r = net::send(req);
            if (!r.ok()) {
                err = r.status == 0 ? "Can't reach the server. Check your internet connection."
                                    : "The server couldn't create a room (" + std::to_string(r.status) + ").";
            } else {
                try {
                    roomCode = nlohmann::json::parse(r.text()).value("code", "");
                } catch (...) {
                }
                if (roomCode.empty()) err = "The server sent an unexpected reply.";
            }
        }
        if (err.empty() && roomCode.size() != 6) err = "Codes have 6 letters and numbers.";
        if (err.empty()) {
            url = (url.empty() ? wsUrl(server) + "/v1/link/rooms/" + roomCode : url) +
                  "/ws?name=" + net::urlEncode(name) + "&build=" + std::to_string(build);
            if (!ws->connect(url, &err) && err.empty()) err = "Couldn't connect.";
            if (!err.empty() && !lanUrl.empty()) err = "Couldn't start the game on this device: " + err;
        }
        std::lock_guard<std::mutex> l(connectMu_);
        connectError_ = err;
        code_ = roomCode;
        connectDone_ = true;
    });
}

void LinkSession::leave() {
    if (connectThread_.joinable()) connectThread_.join();
    if (state_ == State::Lobby) lanNotice("DELETE");
    stopSender();
    if (ws_) ws_->close();
    ws_.reset();
    if (lanRoom_) lanRoom_->stop();
    lanRoom_.reset();
    lan_ = false;
    lanAddr_.clear();
    nextLanNoticeNs_ = 0;
    engine_.stop();
    state_ = State::Idle;
    peers_.clear();
    incoming_.clear();
    earlyInputs_.clear();
    remoteHashes_.clear();
    order_.clear();
    startPending_ = false;
    helloSent_.clear();
    mySlot_ = -1;
    localPlayer_ = -1;
    desynced_ = false;
    wireless_ = false;
    advantage_ = 0;
    clockInit_ = false;
    clockFrame_ = 0;
    waiting_ = false;
    nextHashFrame_ = LinkEngine::kHashInterval;
}

void LinkSession::end(const std::string& why) {
    if (state_ == State::Ended) return;
    error_ = why;
    state_ = State::Ended;
    // Keep the engine so the app can still read the final save; stop the network.
    if (ws_) ws_->close();
}

void LinkSession::sendBin(uint8_t target, uint8_t type, const std::vector<uint8_t>& payload) {
    Out o{true, {}};
    o.data.reserve(payload.size() + 2);
    o.data.push_back(target);
    o.data.push_back(type);
    o.data.insert(o.data.end(), payload.begin(), payload.end());
    {
        std::lock_guard<std::mutex> l(sendMu_);
        outbox_.push_back(std::move(o));
    }
    sendCv_.notify_one();
}

void LinkSession::sendTextMsg(const std::string& text) {
    {
        std::lock_guard<std::mutex> l(sendMu_);
        outbox_.push_back(Out{false, std::vector<uint8_t>(text.begin(), text.end())});
    }
    sendCv_.notify_one();
}

void LinkSession::senderLoop() {
    for (;;) {
        Out o;
        {
            std::unique_lock<std::mutex> l(sendMu_);
            sendCv_.wait(l, [&] { return senderStop_ || !outbox_.empty(); });
            if (outbox_.empty()) return;  // stopping
            o = std::move(outbox_.front());
            outbox_.pop_front();
        }
        if (!ws_->send(o.data.data(), o.data.size(), o.binary)) return;
    }
}

void LinkSession::stopSender() {
    if (!sender_.joinable()) return;
    {
        std::lock_guard<std::mutex> l(sendMu_);
        senderStop_ = true;
        outbox_.clear();
    }
    sendCv_.notify_one();
    if (ws_) ws_->close();  // unblocks a send stuck on a dead connection
    sender_.join();
    senderStop_ = false;
}

std::vector<LinkSession::Peer> LinkSession::peers() const {
    std::vector<Peer> out;
    for (const auto& [slot, p] : peers_) out.push_back(p);
    return out;
}

int LinkSession::playerOf(int slot) const {
    for (size_t i = 0; i < order_.size(); ++i) {
        if (order_[i] == slot) return static_cast<int>(i);
    }
    return -1;
}

void LinkSession::sendHello(uint8_t target) {
    Writer w;
    w.u8(game_.gba ? 1 : 0);
    w.u32(game_.crc);
    w.u32(static_cast<uint32_t>(game_.rom.size()));
    w.u32(static_cast<uint32_t>(game_.save.size()));
    w.str(game_.title);
    sendBin(target, kHello, w.b);
}

void LinkSession::update() {
    if (state_ == State::Connecting) {
        if (!connectDone_) return;
        connectThread_.join();
        std::string err;
        {
            std::lock_guard<std::mutex> l(connectMu_);
            err = connectError_;
        }
        if (!err.empty()) {
            end(err);
            return;
        }
        state_ = State::Lobby;
        sender_ = std::thread([this] { senderLoop(); });
    }
    if (state_ == State::Idle || state_ == State::Ended || !ws_) return;

    net::WebSocket::Message m;
    int handled = 0;
    while (state_ != State::Ended && ws_->poll(&m)) {
        if (m.binary) {
            handleBinary(m.data);
        } else {
            handleText(m.text());
        }
        if (++handled > 2000) break;
    }
    if (state_ == State::Ended) return;
    if (startPending_) {
        bool all = true;
        for (int slot : order_) all = all && peers_.count(slot) && peers_[slot].hasHello;
        if (all) {
            startPending_ = false;
            beginTransfer();
        }
    }
    if (!ws_->isOpen()) {
        std::string e = ws_->error();
        end(e.empty() || e == "connection lost" ? "The connection was lost." : e);
        return;
    }

    // A same-Wi-Fi host keeps its room listed while people can still join.
    if (state_ == State::Lobby && lan_ && isHost()) {
        uint64_t now = nowNs();
        if (nextLanNoticeNs_ == 0) nextLanNoticeNs_ = now + 30000000000ull;  // the room was just listed
        if (now >= nextLanNoticeNs_) {
            nextLanNoticeNs_ = now + 30000000000ull;
            lanNotice("POST");
        }
    }

    // Everyone measures the round trip to everyone: the host picks the button
    // delay from it, and while playing it tells how far behind the others are.
    if (state_ == State::Lobby || state_ == State::Playing) {
        uint64_t now = nowNs();
        if (now >= nextPingNs_) {
            nextPingNs_ = now + 1000000000ull;
            Writer w;
            w.u64(now);
            sendBin(kAll, kPing, w.b);
        }
    }
}

void LinkSession::handleText(const std::string& s) {
    nlohmann::json j;
    try {
        j = nlohmann::json::parse(s);
    } catch (...) {
        return;
    }
    std::string type = j.value("type", "");
    if (type == "error") {
        end(j.value("message", "The server closed the connection."));
        return;
    }
    if (type != "welcome" && type != "players") return;
    if (type == "welcome") mySlot_ = j.value("slot", -1);

    std::map<int, Peer> now;
    for (const auto& p : j.value("players", nlohmann::json::array())) {
        int slot = p.value("slot", -1);
        if (slot < 0) continue;
        Peer peer;
        auto old = peers_.find(slot);
        if (old != peers_.end()) peer = old->second;
        peer.slot = slot;
        peer.name = p.value("name", "Player");
        peer.build = p.value("build", 0);
        if (slot == mySlot_) {
            peer.hasHello = true;
            peer.title = game_.title;
            peer.gba = game_.gba;
            peer.crc = game_.crc;
            peer.romSize = static_cast<uint32_t>(game_.rom.size());
            peer.saveSize = static_cast<uint32_t>(game_.save.size());
            peer.pingMs = 0;
        }
        now[slot] = peer;
    }
    // Tell newcomers which game we have.
    for (const auto& [slot, p] : now) {
        if (slot != mySlot_ && !helloSent_.count(slot) && state_ == State::Lobby) {
            helloSent_.insert(slot);
            sendHello(static_cast<uint8_t>(slot));
        }
    }
    // Someone in the game left: the session can't go on without their console.
    if (state_ == State::Transferring || state_ == State::Playing) {
        for (int slot : order_) {
            if (!now.count(slot)) {
                std::string who = peers_.count(slot) ? peers_[slot].name : "A player";
                peers_ = now;
                end(who + " left the session.");
                return;
            }
        }
    }
    peers_ = now;
}

void LinkSession::handleBinary(const std::vector<uint8_t>& m) {
    if (m.size() < 2) return;
    int from = m[0];
    uint8_t type = m[1];
    Reader r{m, 2};
    switch (type) {
    case kHello: {
        Peer& p = peers_[from];
        p.slot = from;
        p.gba = r.u8() != 0;
        p.crc = r.u32();
        p.romSize = r.u32();
        p.saveSize = r.u32();
        p.title = r.str();
        p.hasHello = r.ok;
        break;
    }
    case kPing: {
        Writer w;
        w.u64(r.u64());
        if (r.ok) sendBin(static_cast<uint8_t>(from), kPong, w.b);
        break;
    }
    case kPong: {
        uint64_t t = r.u64();
        if (r.ok && peers_.count(from)) {
            int ms = static_cast<int>((nowNs() - t) / 1000000);
            int& cur = peers_[from].pingMs;
            cur = cur < 0 ? ms : (cur * 3 + ms) / 4;
        }
        break;
    }
    case kStart: {
        if (state_ != State::Lobby || from != 0) break;
        epochMs_ = static_cast<int64_t>(r.u64());
        delay_ = r.u8();
        int n = r.u8();
        std::vector<int> order;
        for (int i = 0; i < n; ++i) order.push_back(r.u8());
        const bool wireless = (r.u8() & 1) != 0;
        if (!r.ok) break;
        wireless_ = wireless;
        order_ = order;
        // Files may arrive before we know everyone's game: keep them.
        incoming_.clear();
        for (int slot : order_) if (slot != mySlot_) incoming_[slot] = Incoming{};
        startPending_ = true;  // begins once we know everyone's game (see update)
        break;
    }
    case kFile: {
        auto it = incoming_.find(from);
        if (it == incoming_.end()) break;
        uint8_t kind = r.u8();
        uint32_t total = r.u32();
        uint32_t offset = r.u32();
        if (!r.ok || total > (64u << 20)) break;
        std::vector<uint8_t>& dst = kind == 0 ? it->second.rom : it->second.save;
        uint32_t& got = kind == 0 ? it->second.romGot : it->second.saveGot;
        if (dst.size() != total) dst.assign(total, 0);
        size_t n = m.size() - r.pos;
        if (offset + n > total) break;
        std::memcpy(dst.data() + offset, m.data() + r.pos, n);
        got += static_cast<uint32_t>(n);
        maybeStartEngine();
        break;
    }
    case kInput: {
        int player = playerOf(from);
        if (player < 0) break;
        uint32_t first = r.u32();
        int count = r.u8();
        for (int i = 0; i < count && r.ok; ++i) {
            uint16_t keys = r.u16();
            if (!r.ok) break;
            if (engine_.running()) {
                if (first + i == engine_.inputsKnown(player)) engine_.addInput(player, first + i, keys);
            } else {
                earlyInputs_[player].emplace_back(first + i, keys);
            }
        }
        break;
    }
    case kHash: {
        int player = playerOf(from);
        uint32_t frame = r.u32();
        uint32_t hash = r.u32();
        if (player >= 0 && r.ok) remoteHashes_[{player, frame}] = hash;
        break;
    }
    default:
        break;
    }
}

bool LinkSession::canStart(std::string* why) const {
    auto say = [&](const char* s) {
        if (why) *why = s;
        return false;
    };
    if (state_ != State::Lobby || !isHost()) return say("");
    if (peers_.size() < 2) return say("Waiting for players to join...");
    for (const auto& [slot, p] : peers_) {
        if (!p.hasHello) return say("Waiting for everyone's game...");
        if (p.gba != game_.gba) {
            return say("Game Boy and GBA games can't link together. Everyone needs a game from the same console.");
        }
    }
    if (!game_.gba && peers_.size() > 2) return say("Game Boy games link 2 players.");
    if (peers_.size() > 4) return say("Up to 4 players can link.");
    if (why) why->clear();
    return true;
}

void LinkSession::start() {
    if (!canStart(nullptr)) return;
    // Button delay: enough frames to cover the slowest connection, both ways
    // through the relay, plus some room for jitter.
    int worst = 0;
    for (const auto& [slot, p] : peers_) worst = std::max(worst, p.pingMs);
    // Buttons travel one way (half the round trip); the clocks are kept in
    // step while playing (see clockAdvantage), so this only needs room for that
    // plus jitter.
    int frames = static_cast<int>(std::ceil((worst / 2.0 + 25.0) / kFrameMs));
    delay_ = std::clamp(frames, 3, 20);
    epochMs_ = LinkEngine::wallClockNowMs();  // the host's local time; see LinkEngine::start
    order_.clear();
    incoming_.clear();
    for (const auto& [slot, p] : peers_) {
        order_.push_back(slot);
        if (slot != mySlot_) incoming_[slot] = Incoming{};
    }

    sendTextMsg("{\"type\":\"lock\"}");
    lanNotice("DELETE");  // no longer open to join
    Writer w;
    w.u64(static_cast<uint64_t>(epochMs_));
    w.u8(static_cast<uint8_t>(delay_));
    w.u8(static_cast<uint8_t>(order_.size()));
    for (int s : order_) w.u8(static_cast<uint8_t>(s));
    if (!game_.gba) wireless_ = false;
    w.u8(wireless_ ? 1 : 0);
    sendBin(kAll, kStart, w.b);
    beginTransfer();
}

void LinkSession::beginTransfer() {
    if (playerOf(mySlot_) < 0) {
        end("The game started without you.");
        return;
    }
    state_ = State::Transferring;
    for (int slot : order_) {
        if (slot == mySlot_) continue;
        incoming_[slot].needRom = peers_[slot].crc != game_.crc;
    }
    // Send my save to everyone, and my ROM to anyone with a different game.
    auto sendFile = [&](uint8_t target, uint8_t kind, const std::vector<uint8_t>& data) {
        uint32_t total = static_cast<uint32_t>(data.size());
        for (size_t off = 0; off < data.size() || off == 0; off += kChunk) {
            Writer w;
            w.u8(kind);
            w.u32(total);
            w.u32(static_cast<uint32_t>(off));
            size_t n = std::min(kChunk, data.size() - off);
            w.bytes(data.data() + off, n);
            sendBin(target, kFile, w.b);
            if (data.empty()) break;
        }
    };
    sendFile(kAll, 1, game_.save);
    for (int slot : order_) {
        if (slot != mySlot_ && peers_[slot].crc != game_.crc) sendFile(static_cast<uint8_t>(slot), 0, game_.rom);
    }
    maybeStartEngine();
}

float LinkSession::transferProgress() const {
    uint64_t need = 0, got = 0;
    for (const auto& [slot, in] : incoming_) {
        auto p = peers_.find(slot);
        if (p == peers_.end()) continue;
        need += p->second.saveSize + (in.needRom ? p->second.romSize : 0);
        got += in.saveGot + (in.needRom ? in.romGot : 0);
    }
    return need ? static_cast<float>(got) / static_cast<float>(need) : 1.0f;
}

void LinkSession::maybeStartEngine() {
    if (state_ != State::Transferring) return;
    for (const auto& [slot, in] : incoming_) {
        const Peer& p = peers_[slot];
        // An empty save still arrives as one empty chunk; mark it by size match.
        if (in.save.size() != p.saveSize || in.saveGot < p.saveSize) return;
        if (in.needRom && (in.rom.size() != p.romSize || in.romGot < p.romSize || p.romSize == 0)) return;
    }
    std::vector<LinkPlayerSetup> setups;
    for (int slot : order_) {
        LinkPlayerSetup s;
        if (slot == mySlot_) {
            s.rom = game_.rom;
            s.save = game_.save;
        } else {
            Incoming& in = incoming_[slot];
            s.rom = in.needRom ? std::move(in.rom) : game_.rom;
            s.save = std::move(in.save);
        }
        setups.push_back(std::move(s));
    }
    incoming_.clear();
    std::string err;
    engine_.setWirelessAdapter(wireless_);
    if (!engine_.start(setups, epochMs_, delay_, &err)) {
        end("Couldn't start the game: " + err);
        return;
    }
    localPlayer_ = playerOf(mySlot_);
    engine_.setAudioPlayer(localPlayer_);
    engine_.setShownPlayer(localPlayer_);
    for (auto& [player, list] : earlyInputs_) {
        for (auto& [frame, keys] : list) {
            if (frame == engine_.inputsKnown(player)) engine_.addInput(player, frame, keys);
        }
    }
    earlyInputs_.clear();
    state_ = State::Playing;
}

void LinkSession::tick(uint16_t keys) {
    if (state_ != State::Playing) return;
    const int me = localPlayer_;
    // One tick = one frame of real time. My buttons for this moment apply
    // `delay` frames from now, which gives them time to reach everyone. They're
    // made by the clock, not by how far my console got: if it had to wait for
    // someone, it catches up, and the delay stays the same.
    ++clockFrame_;
    const uint32_t horizon = clockFrame_ + static_cast<uint32_t>(delay_);
    uint32_t next = engine_.inputsKnown(me);
    if (next < horizon) {
        Writer w;
        w.u32(next);
        uint8_t count = 0;
        std::vector<uint8_t> list;
        for (; next < horizon && count < 60; ++next, ++count) {
            engine_.addInput(me, next, keys);
            list.push_back(static_cast<uint8_t>(keys));
            list.push_back(static_cast<uint8_t>(keys >> 8));
        }
        w.u8(count);
        w.b.insert(w.b.end(), list.begin(), list.end());
        sendBin(kAll, kInput, w.b);
    }
    uint32_t before = engine_.frame(me);
    engine_.advance(clockFrame_);
    (void)before;
    waiting_ = engine_.frame(me) + 1 < clockFrame_;
    updateClock();

    // Share my console's fingerprint and compare everyone else's.
    uint32_t h;
    while (engine_.frame(me) >= nextHashFrame_) {
        if (engine_.hashAt(me, nextHashFrame_, &h)) {
            Writer w;
            w.u32(nextHashFrame_);
            w.u32(h);
            sendBin(kAll, kHash, w.b);
        }
        nextHashFrame_ += LinkEngine::kHashInterval;
    }
    for (auto it = remoteHashes_.begin(); it != remoteHashes_.end();) {
        auto [player, frame] = it->first;
        if (engine_.frame(player) < frame) {
            ++it;
            continue;
        }
        if (engine_.hashAt(player, frame, &h) && h != it->second) desynced_ = true;
        it = remoteHashes_.erase(it);
    }
}

// How many frames this device's game is ahead of the furthest-behind other
// player right now. Each player sends the buttons for frame N + delay while at
// frame N, and they take half a round trip to get here.
void LinkSession::updateClock() {
    const int me = localPlayer_;
    double worst = 1e9;
    bool any = false;
    for (int p = 0; p < static_cast<int>(order_.size()); ++p) {
        if (p == me) continue;
        auto it = peers_.find(order_[p]);
        double travel = it != peers_.end() && it->second.pingMs > 0 ? it->second.pingMs / 2.0 / kFrameMs : 0.0;
        double theirs = static_cast<double>(engine_.inputsKnown(p)) - delay_ + travel;
        worst = std::min(worst, theirs);
        any = true;
    }
    if (!any) return;
    double adv = static_cast<double>(clockFrame_) - worst;
    advantage_ = clockInit_ ? advantage_ * 0.95 + adv * 0.05 : adv;  // smooth out jitter
    clockInit_ = true;
}

std::vector<uint8_t> LinkSession::localSave() {
    if (!engine_.running() || localPlayer_ < 0) return {};
    return engine_.saveData(localPlayer_);
}

}  // namespace pl
