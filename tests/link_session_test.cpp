// End-to-end online link test: N app instances in one process join a room on
// a running PocketLink server (e.g. `wrangler dev`), swap games and saves,
// and play the link test ROM over the relay.
//   link_session_test <server> <link.gb | link_gba.gba> [players] [lan]
// With "lan" the host runs the room on this machine (same Wi-Fi play) and the
// others find it through the server by code and connect to it directly.
// Player 2 gets a copy of the ROM with one padding byte changed, so the ROM
// transfer path is exercised too.
#include "core/EmuCore.h"
#include "link/LinkSession.h"

#include <mgba/core/core.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <thread>

using namespace pl;

static int fail(const std::string& msg) {
    std::fprintf(stderr, "FAIL: %s\n", msg.c_str());
    return 1;
}

int main(int argc, char** argv) {
    EmuCore quiet;
    if (argc < 3) return fail("usage: link_session_test <server> <rom> [players]");
    const std::string server = argv[1];
    const int n = argc > 3 ? std::atoi(argv[3]) : 2;
    const bool lan = argc > 4 && std::string(argv[4]) == "lan";
    // "wireless": a Wireless Adapter for everyone, with the librfu test game
    // (tools/rfutest): byte 0xBE = player number, 0xBF = players joining the host.
    bool wireless = false;
    for (int i = 4; i < argc; ++i) wireless = wireless || std::string(argv[i]) == "wireless";
    std::ifstream f(argv[2], std::ios::binary);
    std::vector<uint8_t> rom((std::istreambuf_iterator<char>(f)), {});
    if (rom.empty()) return fail("can't read ROM");
    const bool gba = rom.size() > 0xB2 && rom[0xB2] == 0x96;

    std::vector<std::unique_ptr<LinkSession>> s;
    for (int i = 0; i < n; ++i) s.push_back(std::make_unique<LinkSession>());
    auto gameFor = [&](int i) {
        LinkGame g;
        g.rom = rom;
        if (i == 1) g.rom.back() ^= 0x5A;  // different "game" -> must be sent over
        if (wireless) {
            g.rom[0xBE] = static_cast<uint8_t>(i);
            g.rom[0xBF] = static_cast<uint8_t>(n - 1);
        }
        g.crc = static_cast<uint32_t>(std::hash<std::string>()(std::string(g.rom.begin(), g.rom.end())));
        g.gba = gba;
        g.title = "Test " + std::to_string(i + 1);
        if (i == 0) g.save.assign(1000, 0xAB);  // a save that must arrive intact
        return g;
    };
    if (lan) s[0]->hostLan(server, "Host", 7, gameFor(0));
    else s[0]->host(server, "Host", 7, gameFor(0));

    auto pump = [&](auto done, int seconds, const char* what) -> bool {
        auto until = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
        while (std::chrono::steady_clock::now() < until) {
            for (auto& x : s) {
                x->update();
                if (x->state() == LinkSession::State::Playing) {
                    int p = x->localPlayer();
                    int fr = static_cast<int>(x->engine().inputsKnown(p));
                    uint16_t keys = fr < 10 ? 0 : (p == 0 ? 0x01 : 0x02);
                    x->tick(keys);
                }
                if (x->state() == LinkSession::State::Ended) {
                    std::fprintf(stderr, "session ended: %s\n", x->error().c_str());
                    return false;
                }
            }
            if (done()) return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        std::fprintf(stderr, "timed out: %s\n", what);
        for (auto& x : s)
            std::fprintf(stderr, "  slot %d state %d progress %.2f\n", x->mySlot(), int(x->state()),
                         x->transferProgress());
        return false;
    };

    if (!pump([&] { return s[0]->state() == LinkSession::State::Lobby; }, 15, "host connect")) return fail("host");
    std::printf("room code: %s\n", s[0]->code().c_str());
    for (int i = 1; i < n; ++i) s[i]->join(server, s[0]->code(), "Player" + std::to_string(i + 1), 7, gameFor(i));
    if (!pump([&] {
            if (!s[0]->canStart(nullptr)) return false;
            for (auto& x : s) if (x->state() != LinkSession::State::Lobby) return false;
            return s[0]->peers().size() == static_cast<size_t>(n);
        }, 15, "everyone in the lobby"))
        return fail("lobby");
    for (auto& x : s)
        if (x->lan() != lan) return fail("player " + std::to_string(x->mySlot()) + " is on the wrong network path");
    if (lan) {
        bool ok = false;
        auto games = LinkSession::nearby(server, &ok);
        bool listed = false;
        for (auto& g : games) listed |= g.code == s[0]->code();
        if (!ok || !listed) return fail("the Wi-Fi game isn't listed as nearby");
        std::printf("listed nearby: %zu game(s)\n", games.size());
    }
    for (auto& p : s[0]->peers()) {
        std::printf("  slot %d %-8s %s ping %d ms\n", p.slot, p.name.c_str(), p.title.c_str(), p.pingMs);
    }
    // A wrong-version player is turned away.
    if (n < 4) {
        LinkSession late;
        late.join(server, s[0]->code(), "Late", 6, gameFor(0));
        auto until = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (late.state() != LinkSession::State::Ended && std::chrono::steady_clock::now() < until) {
            late.update();
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        std::printf("other version: %s\n", late.error().c_str());
        if (late.error().find("same PocketLink version") == std::string::npos) return fail("version check");
    }

    if (wireless) s[0]->setWireless(true);
    s[0]->start();
    if (!pump([&] {
            for (auto& x : s) if (x->state() != LinkSession::State::Playing) return false;
            return true;
        }, 30, "file transfer"))
        return fail("transfer");
    std::printf("playing, input delay %d frames\n", s[0]->inputDelay());

    const uint32_t kFrames = 600;
    if (!pump([&] {
            for (auto& x : s)
                for (int p = 0; p < n; ++p)
                    if (x->engine().frame(p) < kFrames) return false;
            return true;
        }, 60, "600 frames"))
        return fail("play");

    for (int i = 0; i < n; ++i) {
        if (s[i]->desynced()) return fail("device " + std::to_string(i) + " reported out of sync");
    }
    for (int p = 0; p < n; ++p) {
        for (uint32_t fr = LinkEngine::kHashInterval; fr <= kFrames; fr += LinkEngine::kHashInterval) {
            uint32_t h0 = 0, hi = 0;
            if (!s[0]->engine().hashAt(p, fr, &h0)) continue;  // only the last 64 are kept
            for (int i = 1; i < n; ++i) {
                if (s[i]->engine().hashAt(p, fr, &hi) && hi != h0) return fail("devices drifted apart");
            }
        }
    }
    // The host's save reached the others' copy of the host console.
    for (int i = 1; i < n; ++i) {
        auto sav = s[i]->engine().saveData(0);
        if (!gba && !sav.empty() && sav[0] != 0xAB) return fail("host save didn't arrive");
    }
    if (wireless) {
        for (int i = 0; i < n; ++i)
            if (!s[i]->engine().wirelessAdapter()) return fail("a device didn't plug in the Wireless Adapter");
        mCore* c = s[0]->engine().core(0);
        for (int slot = 0; slot < n - 1; ++slot) {
            uint32_t got = c->rawRead32(c, 0x02000000 + 4 * (15 + slot), -1);  // recvCountFrom[slot]
            std::printf("host got %u messages from wireless slot %d\n", got, slot);
            if (got < 300) return fail("the Wireless Adapters didn't carry the data");
        }
    } else if (gba) {
        mCore* c = s[0]->engine().core(0);
        int good = 0;
        for (int r = 0; r < 200; ++r) {
            uint16_t v = c->rawRead16(c, 0x02000000 + r * 8 + 2, -1);
            good += (v & 0xF000) == 0x2000;
        }
        std::printf("GBA transfers with player 2's data: %d/200\n", good);
        if (good < 150) return fail("link didn't carry the data");
    } else {
        mCore* master = s[0]->engine().core(0);
        mCore* slave = s[0]->engine().core(1);
        int got = 0;
        for (int i = 0; i < 256; ++i) {
            if (master->rawRead8(master, 0xC000 + i, -1) == uint8_t(0x80 + i) &&
                slave->rawRead8(slave, 0xC000 + i, -1) == uint8_t(i))
                ++got;
        }
        std::printf("bytes exchanged: %d/256\n", got);
        if (got < 200) return fail("link cable didn't carry the data");
    }
    for (auto& x : s) x->leave();
    std::printf("PASS\n");
    return 0;
}
