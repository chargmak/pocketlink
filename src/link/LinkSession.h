// An online link cable session: lobby, file exchange and lockstep play over
// the PocketLink relay (a WebSocket room on the server, joined with a code).
//
// Flow: the host creates a room and shares its 6-letter code. Everyone who
// joins announces their game. When the host starts, the room is locked and
// every player sends their save (and their ROM to anyone who has a different
// one) to the others. Each device then emulates every console and only
// button presses travel over the network (see LinkEngine).
//
// All calls are made from the app's main thread; network sends happen on a
// background thread so a large transfer never freezes the screen.
#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "link/LinkEngine.h"
#include "net/LanRoom.h"
#include "net/WebSocket.h"

namespace pl {

struct LinkGame {
    std::vector<uint8_t> rom;
    std::vector<uint8_t> save;
    uint32_t crc = 0;
    bool gba = false;    // GBA (2-4 players) or Game Boy / Game Boy Color (2 players)
    std::string title;   // shown to the other players
};

class LinkSession {
public:
    enum class State { Idle, Connecting, Lobby, Transferring, Playing, Ended };

    struct Peer {
        int slot = 0;
        std::string name;
        int build = 0;
        bool hasHello = false;
        std::string title;
        bool gba = false;
        uint32_t crc = 0;
        uint32_t romSize = 0;
        uint32_t saveSize = 0;
        int pingMs = -1;
    };

    LinkSession();
    ~LinkSession();
    LinkSession(const LinkSession&) = delete;
    LinkSession& operator=(const LinkSession&) = delete;

    // server: https://... ; both return immediately and connect in the background.
    void host(const std::string& server, const std::string& name, int build, LinkGame game);
    void join(const std::string& server, const std::string& code, const std::string& name, int build,
              LinkGame game);
    // Same Wi-Fi: this device runs the room itself (see net/LanRoom.h). The
    // server only lists it, so friends on the Wi-Fi find it by code or by name.
    void hostLan(const std::string& server, const std::string& name, int build, LinkGame game);
    void leave();
    bool lan() const { return lan_; }  // the session runs over the local network

    // Games hosted on the same network as this device (blocking; call off the main thread).
    struct NearbyGame {
        std::string code, name, title;
        bool gba = false;
    };
    static std::vector<NearbyGame> nearby(const std::string& server, bool* ok);

    // Call once per frame in every state: handles the network.
    void update();
    // Call once per frame while playing, with the local buttons. Advances the game.
    void tick(uint16_t keys);

    State state() const { return state_; }
    bool isHost() const { return mySlot_ == 0; }
    const std::string& code() const { return code_; }
    const std::string& error() const { return error_; }      // why it ended, if it did
    std::vector<Peer> peers() const;                          // sorted by slot, me included
    int mySlot() const { return mySlot_; }
    bool canStart(std::string* why) const;
    void start();                       // host only, in the lobby
    // Host, in the lobby, GBA games only: every console gets a Wireless
    // Adapter instead of a link cable (sent to everyone with the start).
    void setWireless(bool on) { wireless_ = on; }
    bool wireless() const { return wireless_; }
    float transferProgress() const;     // 0..1 while Transferring
    int inputDelay() const { return delay_; }
    bool desynced() const { return desynced_; }
    bool waiting() const { return waiting_; }   // stalled on someone else's buttons
    // Frames this device runs ahead of the slowest other player (negative:
    // behind). The app slows down or speeds up a little to keep it near 0, so
    // nobody waits on late buttons.
    double clockAdvantage() const { return advantage_; }
    static constexpr double kFrameMs = 70224.0 * 1000.0 / 4194304.0;

    LinkEngine& engine() { return engine_; }
    int localPlayer() const { return localPlayer_; }  // index in engine
    int playerOf(int slot) const;
    // Battery save of this device's console (to write back to the local save file).
    std::vector<uint8_t> localSave();

private:
    enum class Mode { HostOnline, HostLan, Join };
    void connectAsync(const std::string& server, const std::string& code, const std::string& name,
                      int build, Mode mode);
    void lanNotice(const char* method);  // tells the server about our Wi-Fi room (POST) or that it's gone
    void sendBin(uint8_t target, uint8_t type, const std::vector<uint8_t>& payload);
    void sendTextMsg(const std::string& text);
    void senderLoop();
    void stopSender();
    void handleText(const std::string& s);
    void handleBinary(const std::vector<uint8_t>& m);
    void sendHello(uint8_t target);
    void beginTransfer();
    void maybeStartEngine();
    void end(const std::string& why);

    std::atomic<State> state_{State::Idle};
    std::atomic<bool> lan_{false};
    std::unique_ptr<net::LanRoom> lanRoom_;
    std::string server_, lanAddr_;
    uint64_t nextLanNoticeNs_ = 0;
    std::unique_ptr<net::WebSocket> ws_;
    std::thread connectThread_;
    std::mutex connectMu_;
    std::string connectError_;
    std::atomic<bool> connectDone_{false};

    // Outgoing messages, sent in order by senderLoop.
    struct Out {
        bool binary;
        std::vector<uint8_t> data;
    };
    std::thread sender_;
    std::mutex sendMu_;
    std::condition_variable sendCv_;
    std::deque<Out> outbox_;
    bool senderStop_ = false;

    LinkGame game_;
    std::string code_;
    std::string error_;
    int mySlot_ = -1;
    std::map<int, Peer> peers_;
    std::set<int> helloSent_;
    uint64_t nextPingNs_ = 0;

    // Session start
    std::vector<int> order_;  // slots in player order
    bool startPending_ = false;
    int64_t epochMs_ = 0;
    int delay_ = 4;
    bool wireless_ = false;
    struct Incoming {
        std::vector<uint8_t> rom, save;
        uint32_t romGot = 0, saveGot = 0;
        bool needRom = false;
    };
    std::map<int, Incoming> incoming_;

    // Play
    LinkEngine engine_;
    int localPlayer_ = -1;
    std::map<int, std::deque<std::pair<uint32_t, uint16_t>>> earlyInputs_;  // before engine start
    std::map<std::pair<int, uint32_t>, uint32_t> remoteHashes_;            // (player, frame) -> hash
    uint32_t nextHashFrame_ = LinkEngine::kHashInterval;
    bool desynced_ = false;
    bool waiting_ = false;
    double advantage_ = 0;
    bool clockInit_ = false;
    uint32_t clockFrame_ = 0;  // frames of real time since the game started
    void updateClock();
};

}  // namespace pl
