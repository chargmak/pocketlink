// Wireless Adapter test: runs a test game built on Pokemon's wireless library
// (librfu) on 2-4 consoles that each have a virtual adapter. Player 1 hosts,
// the others search, find and join it, then they swap data every frame
// (the host sending, the others answering after the adapter wakes them up,
// as Pokemon does). The test game writes what happened at 0x02000000.
//   wireless_test <rfutest.gba> [players] [frames]
// The ROM's byte 0xBE is set to each player's number and 0xBF to how many
// players join the host.
#include "core/EmuCore.h"
#include "link/LinkEngine.h"

#include <mgba/core/core.h>

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <string>

using namespace pl;

namespace {
struct Status {
    uint32_t magic, stage, checkId, lastErr, role, slot, partnerId, frames;
    uint32_t sent, mscCount, recvCount, lastRecv[4], recvCountFrom[4], linkLoss, lossReason, connCount, lastCmd;
};
Status read(mCore* c) {
    Status s{};
    auto* w = reinterpret_cast<uint32_t*>(&s);
    for (size_t i = 0; i < sizeof(s) / 4; ++i) w[i] = c->rawRead32(c, 0x02000000 + 4 * i, -1);
    return s;
}
}  // namespace

int main(int argc, char** argv) {
    EmuCore quiet;
    if (argc < 2) {
        std::fprintf(stderr, "usage: wireless_test <rfutest.gba> [players] [frames]\n");
        return 1;
    }
    const int n = argc > 2 ? std::atoi(argv[2]) : 2;
    const int frames = argc > 3 ? std::atoi(argv[3]) : 900;
    std::ifstream f(argv[1], std::ios::binary);
    std::vector<uint8_t> rom((std::istreambuf_iterator<char>(f)), {});
    if (rom.size() < 0xC0) {
        std::fprintf(stderr, "FAIL: can't read ROM\n");
        return 1;
    }
    std::vector<LinkPlayerSetup> setup(n);
    for (int i = 0; i < n; ++i) {
        setup[i].rom = rom;
        setup[i].rom[0xBE] = static_cast<uint8_t>(i);
        setup[i].rom[0xBF] = static_cast<uint8_t>(n - 1);
    }
    LinkEngine e;
    e.setWirelessAdapter(true);
    std::string err;
    if (!e.start(setup, 0, 2, &err)) {
        std::fprintf(stderr, "FAIL: %s\n", err.c_str());
        return 1;
    }
    for (int fr = 0; fr < frames; ++fr) {
        for (int p = 0; p < n; ++p) e.addInput(p, static_cast<uint32_t>(fr + 2), 0);
        e.advance();
        if (fr % 150 == 149 || fr == frames - 1) {
            for (int p = 0; p < n; ++p) {
                Status s = read(e.core(p));
                std::printf("frame %d player %d: stage %x id %x err %x slot %u partner %x sent %u msc %u recv %u [%u %u %u %u] last %x loss %x/%u conn %u cmd %x\n",
                            fr + 1, p + 1, s.stage, s.checkId, s.lastErr, s.slot, s.partnerId, s.sent, s.mscCount, s.recvCount,
                            s.recvCountFrom[0], s.recvCountFrom[1], s.recvCountFrom[2], s.recvCountFrom[3], s.lastRecv[s.slot],
                            s.linkLoss, s.lossReason, s.connCount, s.lastCmd);
            }
        }
    }
    bool ok = true;
    for (int p = 0; p < n; ++p) {
        Status s = read(e.core(p));
        if (s.magic != 0x52465554) { std::printf("player %d: test game didn't start\n", p + 1); ok = false; continue; }
        const uint32_t need = static_cast<uint32_t>(frames / 3);
        if (p == 0) {
            for (int c = 0; c < n - 1; ++c)
                if (s.recvCountFrom[c] < need) { std::printf("host got only %u messages from slot %d\n", s.recvCountFrom[c], c); ok = false; }
        } else if (s.recvCount < need) {
            std::printf("player %d got only %u messages from the host\n", p + 1, s.recvCount);
            ok = false;
        }
        if (s.linkLoss) { std::printf("player %d lost the link (%x)\n", p + 1, s.linkLoss); ok = false; }
    }
    std::printf(ok ? "PASS\n" : "FAIL\n");
    return ok ? 0 : 1;
}
