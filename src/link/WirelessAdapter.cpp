#include "link/WirelessAdapter.h"

#include <algorithm>
#include <cstring>

#include <mgba/core/timing.h>
#include <mgba/internal/gba/gba.h>
#include <mgba/internal/gba/io.h>
#include <mgba/internal/gba/sio.h>
#include <mgba/internal/gba/video.h>

namespace pl {

namespace {

constexpr uint32_t kIdle = 0x80000000u;    // "nothing to say" on the wire
constexpr uint32_t kHeader = 0x99660000u;  // every command and reply starts with this
constexpr uint32_t kVersion = 8585495;     // what a real adapter answers to 0x12
constexpr int kMaxClients = 4;
constexpr int32_t kPollCycles = 1024;      // how often a waiting adapter checks for news
constexpr int32_t kTurnaround = 600;       // adapter's pause before it clocks a word (~36 us)

// SIOCNT bits in normal mode.
constexpr uint16_t kInternalClock = 0x0001;
constexpr uint16_t kFastClock = 0x0002;
constexpr uint16_t kSi = 0x0004;
constexpr uint16_t kSo = 0x0008;
constexpr uint16_t kStart = 0x0080;
constexpr uint16_t kIrq = 0x4000;

enum Cmd : uint8_t {
    kHello = 0x10,
    kSignal = 0x11,
    kVersionCmd = 0x12,
    kSystemStatus = 0x13,
    kSlotStatus = 0x14,
    kConfigStatus = 0x15,
    kBroadcast = 0x16,
    kSetup = 0x17,
    kStartHost = 0x19,
    kPollConnections = 0x1a,
    kEndHost = 0x1b,
    kSearchStart = 0x1c,
    kSearchPoll = 0x1d,
    kSearchEnd = 0x1e,
    kConnect = 0x1f,
    kConnectPoll = 0x20,
    kConnectEnd = 0x21,
    kSend = 0x24,
    kSendWait = 0x25,
    kReceive = 0x26,
    kWait = 0x27,
    kDataReady = 0x28,     // adapter -> console
    kDisconnected = 0x29,  // adapter -> console
    kDisconnect = 0x30,
    kWaitUnknown = 0x35,
    kRetransmitWait = 0x37,
    kBye = 0x3d,
};

uint32_t ack(uint8_t cmd, size_t len) { return kHeader | (static_cast<uint32_t>(len) << 8) | (cmd + 0x80u); }

// Bytes travel least significant first inside each word.
std::vector<uint8_t> unpack(const std::vector<uint32_t>& words, size_t from, size_t count) {
    std::vector<uint8_t> out;
    out.reserve(count);
    for (size_t i = 0; i < count; ++i) {
        size_t w = from + i / 4;
        out.push_back(w < words.size() ? static_cast<uint8_t>(words[w] >> (8 * (i % 4))) : 0);
    }
    return out;
}

void pack(const std::vector<uint8_t>& bytes, std::vector<uint32_t>& out) {
    for (size_t i = 0; i < bytes.size(); i += 4) {
        uint32_t w = 0;
        for (size_t j = 0; j < 4 && i + j < bytes.size(); ++j) w |= static_cast<uint32_t>(bytes[i + j]) << (8 * j);
        out.push_back(w);
    }
}

}  // namespace

struct WirelessHub::Adapter {
    // mGBA hands the driver pointer back to us; the box leads back to the adapter.
    struct Box {
        GBASIODriver d;
        Adapter* self;
    } box{};
    WirelessHub* hub = nullptr;
    GBA* gba = nullptr;
    mTimingEvent xfer{};
    mTimingEvent poll{};

    // ---- the wire ----
    bool adapterClock = false;     // true while the adapter drives the clock (after a "wait")
    bool si = false;               // the adapter's ready line, as the console sees it
    bool sawGpio = false;          // console drove the pins by hand: that's a reset
    uint16_t prevLow = 0;          // previous word's low half, for the NINTENDO handshake
    // Console-driven commands.
    bool inCommand = false;
    uint8_t cmd = 0;
    size_t cmdLen = 0;
    std::vector<uint32_t> args;
    std::deque<uint32_t> reply;
    bool waitAfterReply = false;
    uint8_t waitCmd = 0;
    // Adapter-driven notices while waiting.
    std::deque<uint32_t> notice;
    bool noticeSent = false;
    uint32_t waitedCycles = 0;

    // ---- the radio ----
    enum class Role { Idle, Host, Searching, Connecting, Client };
    Role role = Role::Idle;
    bool hostOpen = false;          // host still accepts new players
    uint32_t setup = 0;
    std::array<uint32_t, 6> broadcast{};
    uint16_t id = 0;
    // Host side.
    std::array<Adapter*, kMaxClients> clients{};
    std::array<std::vector<uint8_t>, kMaxClients> fromClient;
    std::vector<uint8_t> lastSent;
    // Client side.
    Adapter* host = nullptr;
    int slot = -1;
    bool connectFailed = false;
    std::vector<uint8_t> fromHost;
    bool newFromHost = false;
    std::vector<uint8_t> toHost;    // waits until the host next sends
    bool lostHost = false;          // host went away or dropped us
    uint8_t lostReason = 0;         // 0 = host dropped us, 1 = signal lost

    uint16_t& sioCnt() { return gba->sio.siocnt; }
    uint32_t data32() const {
        return gba->memory.io[REG_SIODATA32_LO >> 1] | (static_cast<uint32_t>(gba->memory.io[REG_SIODATA32_HI >> 1]) << 16);
    }
    void setData32(uint32_t v) {
        gba->memory.io[REG_SIODATA32_LO >> 1] = static_cast<uint16_t>(v);
        gba->memory.io[REG_SIODATA32_HI >> 1] = static_cast<uint16_t>(v >> 16);
    }

    // ---------------------------------------------------------------- radio

    int freeSlot() const {
        for (int i = 0; i < kMaxClients; ++i)
            if (!clients[i]) return i;
        return -1;
    }
    int maxClients() const {
        // Setup bits 16-17: 0 = 4 clients, 1 = 3, 2 = 2, 3 = 1.
        return kMaxClients - static_cast<int>((setup >> 16) & 3);
    }
    int nextSlot() const {
        if (role != Role::Host || !hostOpen) return 0xFF;
        int s = freeSlot();
        return (s < 0 || s >= maxClients()) ? 0xFF : s;
    }

    void leaveHost(uint8_t reason) {
        if (host) {
            host->clients[slot] = nullptr;
            host->fromClient[slot].clear();
        }
        host = nullptr;
        lostHost = true;
        lostReason = reason;
    }

    void dropClient(int s, uint8_t reason) {
        Adapter* c = clients[s];
        if (!c) return;
        clients[s] = nullptr;
        fromClient[s].clear();
        c->host = nullptr;
        c->lostHost = true;
        c->lostReason = reason;
    }

    // Back to how it is when switched on; anyone linked to it loses the link.
    void radioReset() {
        if (role == Role::Host) {
            for (int s = 0; s < kMaxClients; ++s) dropClient(s, 1);
        } else if (host) {
            leaveHost(1);
        }
        role = Role::Idle;
        hostOpen = false;
        setup = 0;
        broadcast.fill(0);
        id = 0;
        clients.fill(nullptr);
        for (auto& f : fromClient) f.clear();
        lastSent.clear();
        host = nullptr;
        slot = -1;
        connectFailed = false;
        fromHost.clear();
        newFromHost = false;
        toHost.clear();
        lostHost = false;
        lostReason = 0;
    }

    std::vector<uint32_t> childList() const {
        std::vector<uint32_t> out;
        for (int s = 0; s < kMaxClients; ++s)
            if (clients[s]) out.push_back(clients[s]->id | (static_cast<uint32_t>(s) << 16));
        return out;
    }

    std::vector<uint32_t> hostList() const {
        std::vector<uint32_t> out;
        for (auto& a : hub->adapters_) {
            if (a.get() == this || a->role != Role::Host || !a->hostOpen) continue;
            out.push_back(a->id | (static_cast<uint32_t>(a->nextSlot()) << 16));
            out.insert(out.end(), a->broadcast.begin(), a->broadcast.end());
            if (out.size() >= 7 * 4) break;
        }
        return out;
    }

    void hostSend(const std::vector<uint8_t>& bytes) {
        lastSent = bytes;
        for (int s = 0; s < kMaxClients; ++s) {
            Adapter* c = clients[s];
            if (!c) continue;
            c->fromHost = bytes;
            c->newFromHost = true;
            // A client's data rides along when the host transmits.
            if (!c->toHost.empty()) {
                fromClient[s] = std::move(c->toHost);
                c->toHost.clear();
            }
        }
    }

    // Runs one command; fills `out` with the reply words (without the header).
    // Returns 0 for success, or the error code to report (1 = wrong state, 2 = unknown).
    int run(uint8_t c, const std::vector<uint32_t>& a, std::vector<uint32_t>& out) {
        switch (c) {
        case kHello:
            radioReset();
            return 0;
        case kSignal: {
            uint32_t v = 0;
            if (role == Role::Host) {
                for (int s = 0; s < kMaxClients; ++s)
                    if (clients[s]) v |= 0xFFu << (8 * s);
            } else if (role == Role::Client && host) {
                v = 0xFFu << (8 * slot);
            }
            out.push_back(v);
            return 0;
        }
        case kVersionCmd:
            out.push_back(kVersion);
            return 0;
        case kSystemStatus: {
            uint32_t state = 0, slots = 0;
            switch (role) {
            case Role::Idle: state = 0; break;
            case Role::Host: state = hostOpen ? 2 : 1; break;
            case Role::Searching: state = 3; break;
            case Role::Connecting: state = 4; break;
            case Role::Client:
                state = host ? 5 : 0;
                if (host) slots = 1u << slot;
                break;
            }
            uint32_t shownId = (role == Role::Host || (role == Role::Client && host)) ? id : 0;
            out.push_back(shownId | (slots << 16) | (state << 24));
            return 0;
        }
        case kSlotStatus: {
            out.push_back(static_cast<uint32_t>(nextSlot()));
            auto list = childList();
            out.insert(out.end(), list.begin(), list.end());
            return 0;
        }
        case kConfigStatus:
            if (role == Role::Host) {
                out.insert(out.end(), broadcast.begin(), broadcast.end());
                out.push_back(setup);
            } else {
                out.insert(out.end(), 6, 0u);
            }
            out.push_back(257);
            return 0;
        case kBroadcast:
            for (size_t i = 0; i < 6; ++i) broadcast[i] = i < a.size() ? a[i] : 0;
            return 0;
        case kSetup:
            setup = a.empty() ? 0 : a[0];
            return 0;
        case kStartHost:
            if (role == Role::Client || role == Role::Connecting) return 1;
            if (role != Role::Host) {
                role = Role::Host;
                id = hub->newId();
            }
            hostOpen = true;
            return 0;
        case kPollConnections: {
            if (role != Role::Host || !hostOpen) return 1;
            out = childList();
            return 0;
        }
        case kEndHost:
            if (role != Role::Host) return 1;
            hostOpen = false;
            out = childList();
            return 0;
        case kSearchStart:
            if (role == Role::Host || role == Role::Client) return 1;
            role = Role::Searching;
            return 0;
        case kSearchPoll:
            if (role != Role::Searching) return 1;
            out = hostList();
            return 0;
        case kSearchEnd:
            if (role != Role::Searching) return 1;
            out = hostList();
            role = Role::Idle;
            return 0;
        case kConnect: {
            if (role == Role::Host || role == Role::Client) return 1;
            uint16_t want = a.empty() ? 0 : static_cast<uint16_t>(a[0]);
            role = Role::Connecting;
            connectFailed = true;
            for (auto& h : hub->adapters_) {
                if (h.get() == this || h->role != Role::Host || h->id != want) continue;
                int s = h->nextSlot();
                if (s == 0xFF) break;
                h->clients[s] = this;
                h->fromClient[s].clear();
                host = h.get();
                slot = s;
                id = hub->newId();
                connectFailed = false;
                fromHost.clear();
                newFromHost = false;
                toHost.clear();
                lostHost = false;
                break;
            }
            return 0;
        }
        case kConnectPoll:
        case kConnectEnd: {
            if (role != Role::Connecting && role != Role::Client) return 1;
            uint32_t v;
            if (host) v = id | (static_cast<uint32_t>(slot) << 16);       // status 0: connected
            else if (connectFailed || lostHost) v = 0xFFu << 16 | (2u << 24);  // failed
            else v = 1u << 24;                                          // still trying
            out.push_back(v);
            if (c == kConnectEnd) role = host ? Role::Client : Role::Idle;
            return 0;
        }
        case kSend:
        case kSendWait:
        case kRetransmitWait: {
            if (c == kRetransmitWait) {
                if (role == Role::Host) hostSend(lastSent);
                return 0;
            }
            uint32_t header = a.empty() ? 0 : a[0];
            if (role == Role::Host) {
                size_t n = std::min<size_t>(header & 0x7F, 87);
                std::vector<uint8_t> bytes = unpack(a, 1, n);
                // A header with no data repeats what was last sent.
                for (size_t i = 0; a.size() <= 1 && i < n && i < lastSent.size(); ++i) bytes[i] = lastSent[i];
                hostSend(bytes);
            } else if (role == Role::Client && host) {
                size_t n = std::min<size_t>((header >> (8 + 5 * slot)) & 0x1F, 16);
                toHost = unpack(a, 1, n);
            }
            return 0;
        }
        case kReceive: {
            std::vector<uint8_t> bytes;
            uint32_t head = 0;
            if (role == Role::Host) {
                for (int s = 0; s < kMaxClients; ++s) {
                    head |= static_cast<uint32_t>(fromClient[s].size() & 0x1F) << (8 + 5 * s);
                    bytes.insert(bytes.end(), fromClient[s].begin(), fromClient[s].end());
                    fromClient[s].clear();
                }
            } else if (role == Role::Client) {
                if (newFromHost) {
                    head = static_cast<uint32_t>(fromHost.size() & 0x7F);
                    bytes = fromHost;
                }
                newFromHost = false;
            }
            if (!bytes.empty()) {
                out.push_back(head);
                pack(bytes, out);
            }
            return 0;
        }
        case kWait:
        case kWaitUnknown:
            return 0;
        case kDisconnect: {
            uint32_t mask = a.empty() ? 0 : a[0];
            if (role == Role::Host) {
                for (int s = 0; s < kMaxClients; ++s)
                    if (mask & (1u << s)) dropClient(s, 0);
            } else if (role == Role::Client && host && (mask & (1u << slot))) {
                Adapter* h = host;
                h->clients[slot] = nullptr;
                h->fromClient[slot].clear();
                host = nullptr;
                role = Role::Idle;
            }
            return 0;
        }
        case kBye:
            radioReset();
            return 0;
        case 0x18: case 0x31: case 0x32: case 0x33: case 0x34: case 0x36: case 0x38: case 0x39:
            return 0;  // commands nobody documents; accept them quietly
        default:
            return 2;
        }
    }

    // ---------------------------------------------------------------- wire

    void resetWire() {
        mTimingDeschedule(&gba->timing, &xfer);
        mTimingDeschedule(&gba->timing, &poll);
        adapterClock = false;
        si = false;
        prevLow = 0;
        inCommand = false;
        args.clear();
        reply.clear();
        waitAfterReply = false;
        notice.clear();
        noticeSent = false;
    }

    void execute() {
        std::vector<uint32_t> out;
        int err = run(cmd, args, out);
        reply.clear();
        if (err) {
            reply.push_back(kHeader | 0x1EE);  // "error", one word follows
            reply.push_back(static_cast<uint32_t>(err));
            waitAfterReply = false;
        } else {
            reply.push_back(ack(cmd, out.size()));
            reply.insert(reply.end(), out.begin(), out.end());
            waitAfterReply = cmd == kSendWait || cmd == kWait || cmd == kWaitUnknown || cmd == kRetransmitWait;
            waitCmd = cmd;
        }
        inCommand = false;
        args.clear();
    }

    // One 32-bit exchange while the console drives the clock.
    uint32_t exchangeFromConsole(uint32_t in) {
        if (adapterClock) {
            // The console took the clock back without waiting for us.
            adapterClock = false;
            notice.clear();
            noticeSent = false;
            mTimingDeschedule(&gba->timing, &poll);
        }
        if (!reply.empty()) {
            uint32_t out = reply.front();
            reply.pop_front();
            if (reply.empty() && waitAfterReply) startWaiting();
            return out;
        }
        if (inCommand) {
            args.push_back(in);
            if (args.size() >= cmdLen) execute();
            return kIdle;
        }
        if ((in >> 16) == (kHeader >> 16)) {
            inCommand = true;
            cmd = static_cast<uint8_t>(in);
            cmdLen = (in >> 8) & 0xFF;
            args.clear();
            if (cmdLen == 0) execute();
            return kIdle;
        }
        // Not a command: the "NINTENDO" greeting after a reset. The adapter
        // echoes the console's half and the complement of the one before.
        const uint16_t low = static_cast<uint16_t>(in);
        const uint32_t out = (static_cast<uint32_t>(low) << 16) | static_cast<uint16_t>(~prevLow);
        prevLow = low;
        if (low == 0x8001) radioReset();  // greeting done: a fresh adapter
        return out;
    }

    void startWaiting() {
        waitAfterReply = false;
        adapterClock = true;
        notice.clear();
        noticeSent = false;
        waitedCycles = 0;
        // The host hears back as soon as its own data has gone out.
        if (role == Role::Host && (waitCmd == kSendWait || waitCmd == kRetransmitWait)) {
            notice.push_back(kHeader | kDataReady);
        }
        mTimingDeschedule(&gba->timing, &poll);
        mTimingSchedule(&gba->timing, &poll, kPollCycles);
    }

    bool checkNews() {
        if (!notice.empty()) return true;
        if (lostHost && role != Role::Host) {
            lostHost = false;
            role = Role::Idle;
            uint32_t slots = slot >= 0 ? (1u << slot) : 0;
            notice.push_back(kHeader | 0x100 | kDisconnected);
            notice.push_back(slots | (static_cast<uint32_t>(lostReason) << 8));
            return true;
        }
        if (role == Role::Client && newFromHost) {
            notice.push_back(kHeader | kDataReady);
            return true;
        }
        if (role == Role::Host) {
            for (auto& f : fromClient)
                if (!f.empty()) {
                    notice.push_back(kHeader | kDataReady);
                    return true;
                }
        }
        const uint32_t frames = setup & 0xFF;
        if (frames && waitedCycles >= frames * static_cast<uint32_t>(VIDEO_TOTAL_LENGTH)) {
            notice.push_back(kHeader | kWait);
            return true;
        }
        return false;
    }

    // One 32-bit exchange while the adapter drives the clock.
    uint32_t exchangeFromAdapter(uint32_t in) {
        if ((in >> 16) == (kHeader >> 16) && noticeSent && notice.empty()) {
            // The console's acknowledgement: it takes the clock back.
            adapterClock = false;
            noticeSent = false;
            mTimingDeschedule(&gba->timing, &poll);
            return kIdle;
        }
        if (!notice.empty()) {
            uint32_t out = notice.front();
            notice.pop_front();
            noticeSent = true;
            return out;
        }
        return kIdle;
    }

    // Starts a transfer if both sides are ready.
    void maybeAdapterTransfer() {
        if (!adapterClock || mTimingIsScheduled(&gba->timing, &xfer)) return;
        if ((sioCnt() & (kStart | kInternalClock)) != kStart) return;  // console not listening
        if (!noticeSent && !checkNews()) return;
        mTimingSchedule(&gba->timing, &xfer, kTurnaround + 32 * 8);
    }

    static void onXfer(mTiming*, void* ctx, uint32_t late) {
        auto* self = static_cast<Adapter*>(ctx);
        self->finishTransfer(late);
    }

    static void onPoll(mTiming* timing, void* ctx, uint32_t) {
        auto* self = static_cast<Adapter*>(ctx);
        if (!self->adapterClock) return;
        self->waitedCycles += kPollCycles;
        self->maybeAdapterTransfer();
        mTimingSchedule(timing, &self->poll, kPollCycles);
    }

    void finishTransfer(uint32_t late) {
        uint16_t cnt = sioCnt();
        if (!(cnt & kStart)) return;
        const uint32_t in = data32();
        if (cnt & kInternalClock) {
            setData32(exchangeFromConsole(in));
            si = true;   // adapter: "got it" until the console raises SO
        } else {
            if (!adapterClock) return;
            setData32(exchangeFromAdapter(in));
            si = false;  // adapter drops its line; console answers by raising SO
        }
        cnt &= ~kStart;
        cnt = si ? (cnt | kSi) : (cnt & ~kSi);
        sioCnt() = cnt;
        gba->memory.io[REG_SIOCNT >> 1] = cnt;
        if (cnt & kIrq) GBARaiseIRQ(gba, GBA_IRQ_SIO, late);
    }

    uint16_t writeSioCnt(uint16_t value) {
        const bool so = value & kSo;
        if (so) {
            // Console clock: SO up means "ready", and the adapter drops its
            // line when it is too. Adapter clock (inverted roles): SO up means
            // "got it", and the adapter answers by raising its line.
            si = !(value & kInternalClock);
        }
        value = si ? (value | kSi) : (value & ~kSi);
        if (!(value & kStart)) {
            mTimingDeschedule(&gba->timing, &xfer);
            return value;
        }
        if (value & kInternalClock) {
            if (!mTimingIsScheduled(&gba->timing, &xfer)) {
                const int32_t bits = (value & 0x1000) ? 32 : 8;
                const int32_t perBit = (value & kFastClock) ? 8 : 64;
                mTimingSchedule(&gba->timing, &xfer, bits * perBit);
            }
            return value;
        }
        // External clock: the console waits for the adapter.
        sioCnt() = value;  // maybeAdapterTransfer reads it
        maybeAdapterTransfer();
        return value;
    }

    static uint16_t onWrite(GBASIODriver* driver, uint32_t address, uint16_t value) {
        auto* self = reinterpret_cast<Box*>(driver)->self;
        if (address == REG_SIOCNT) return self->writeSioCnt(value);
        return value;
    }

    static bool onUnload(GBASIODriver* driver) {
        auto* self = reinterpret_cast<Box*>(driver)->self;
        // Driving the pins by hand (RCNT general-purpose mode) is how games reset the adapter.
        if ((self->gba->sio.rcnt & 0xC000) == 0x8000) self->sawGpio = true;
        return true;
    }

    static bool onLoad(GBASIODriver* driver) {
        auto* self = reinterpret_cast<Box*>(driver)->self;
        if (self->sawGpio) {
            self->sawGpio = false;
            self->resetWire();
            self->radioReset();
        }
        return true;
    }
};

WirelessHub::WirelessHub() = default;
WirelessHub::~WirelessHub() { detachAll(); }

uint16_t WirelessHub::newId() {
    // Ids only need to be distinct and never zero; derive them from a counter
    // so every device hands out the same ones.
    nextId_ = static_cast<uint16_t>(nextId_ + 0x2B47);
    if (nextId_ == 0) nextId_ = 0x2B47;
    return nextId_;
}

void WirelessHub::attach(GBA* gba) {
    auto a = std::make_unique<Adapter>();
    a->hub = this;
    a->gba = gba;
    a->box.self = a.get();
    a->box.d.writeRegister = Adapter::onWrite;
    a->box.d.load = Adapter::onLoad;
    a->box.d.unload = Adapter::onUnload;
    a->xfer.context = a.get();
    a->xfer.callback = Adapter::onXfer;
    a->xfer.name = "Wireless Adapter transfer";
    a->xfer.priority = 0x80;
    a->poll.context = a.get();
    a->poll.callback = Adapter::onPoll;
    a->poll.name = "Wireless Adapter wait";
    a->poll.priority = 0x81;
    GBASIOSetDriver(&gba->sio, &a->box.d, SIO_NORMAL_32);
    adapters_.push_back(std::move(a));
}

void WirelessHub::detachAll() {
    for (auto& a : adapters_) {
        mTimingDeschedule(&a->gba->timing, &a->xfer);
        mTimingDeschedule(&a->gba->timing, &a->poll);
        GBASIOSetDriver(&a->gba->sio, nullptr, SIO_NORMAL_32);
    }
    adapters_.clear();
    nextId_ = 0;  // same ids on every device, session after session
}

int WirelessHub::hosts() const {
    int n = 0;
    for (auto& a : adapters_) n += a->role == Adapter::Role::Host;
    return n;
}

int WirelessHub::clients() const {
    int n = 0;
    for (auto& a : adapters_) n += a->role == Adapter::Role::Client && a->host;
    return n;
}

}  // namespace pl
