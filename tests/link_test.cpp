// Link engine test: two "devices" each emulate every console of a link
// session (2 Game Boys, or 2-4 GBAs). Device A gets all inputs at once; device B gets them in uneven
// chunks, as over a real network. Both must end in exactly the same state,
// and the consoles must have exchanged bytes over the cable.
//   link_test <link.gb | link_gba.gba> [players] [any-rom]
// With "any-rom", only checks that both devices stay identical (for ROMs that
// don't use the cable, e.g. CPU test ROMs that keep the consoles busy).
#include "core/EmuCore.h"
#include "link/LinkEngine.h"

#include <mgba/core/core.h>

#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <iterator>
#include <random>
#include <string>

using namespace pl;

static int fail(const char* msg) {
    std::fprintf(stderr, "FAIL: %s\n", msg);
    return 1;
}

int main(int argc, char** argv) {
    EmuCore quiet;  // installs the quiet mGBA logger
    if (argc < 2) return fail("usage: link_test <rom> [players]");
    const int n = argc > 2 ? std::atoi(argv[2]) : 2;
    std::ifstream f(argv[1], std::ios::binary);
    std::vector<uint8_t> rom((std::istreambuf_iterator<char>(f)), {});
    if (rom.empty()) return fail("can't read ROM");

    const int kFrames = 600, kDelay = 4;
    const bool anyRom = argc > 3 && std::string(argv[3]) == "any-rom";
    auto keysFor = [&](int player, int frame) -> uint16_t {
        if (frame < 10) return 0;
        if (anyRom) {  // pseudo-random buttons, so button-dependent timing gets exercised
            uint32_t h = static_cast<uint32_t>(frame) * 2654435761u ^ static_cast<uint32_t>(player + 1) * 40503u;
            h ^= h >> 13;
            return static_cast<uint16_t>((h & 0x0F) | ((h >> 4) & 0xF0));
        }
        return player == 0 ? 0x01 /* A: master */ : 0x02 /* B: slave */;
    };
    const int kExtra = 240;  // consoles waiting on each other can sit a few frames apart
    std::vector<LinkPlayerSetup> setup(n);
    for (auto& s : setup) s.rom = rom;

    std::string err;
    // Devices in different time zones must give the games the same date and
    // time: mGBA turns the GBA clock into a date with the device's time zone.
    // (Checked where TZ can be switched at run time: Linux CI.)
#if !defined(_WIN32)
    {
        auto dateIn = [&](const char* tz, int* hour, int* day) {
            setenv("TZ", tz, 1);
            tzset();
            LinkEngine e;
            if (!e.start(setup, 1700000000000LL, kDelay, &err)) return false;
            mCore* c = e.core(0);
            time_t t = c->rtc.d.unixTime(&c->rtc.d);
            std::tm d{};
            localtime_r(&t, &d);  // what mGBA's GBA clock does
            *hour = d.tm_hour;
            *day = d.tm_mday;
            return true;
        };
        int h1, d1, h2, d2, h3, d3;
        if (!dateIn("Europe/Brussels", &h1, &d1) || !dateIn("Europe/Athens", &h2, &d2) ||
            !dateIn("America/New_York", &h3, &d3))
            return fail(err.c_str());
        unsetenv("TZ");
        tzset();
        std::printf("game clock: %d:xx day %d / %d:xx day %d / %d:xx day %d\n", h1, d1, h2, d2, h3, d3);
        if (h1 != h2 || d1 != d2 || h1 != h3 || d1 != d3) return fail("time zones give the games different clocks");
    }
#endif

    LinkEngine a, b;
    if (!a.start(setup, 1700000000000LL, kDelay, &err)) return fail(err.c_str());
    if (!b.start(setup, 1700000000000LL, kDelay, &err)) return fail(err.c_str());

    for (int fr = kDelay; fr < kFrames + kDelay + kExtra; ++fr)
        for (int p = 0; p < n; ++p) a.addInput(p, fr, keysFor(p, fr - kDelay));
    a.advance();

    std::mt19937 rng(42);
    std::vector<int> sent(n, kDelay);
    auto doneB = [&] {
        for (int p = 0; p < n; ++p)
            if (b.frame(p) < kFrames) return false;
        return true;
    };
    while (!doneB()) {
        for (int p = 0; p < n; ++p) {  // inputs trickle in unevenly per player
            int n = std::uniform_int_distribution<int>(0, 6)(rng);
            for (int i = 0; i < n && sent[p] < kFrames + kDelay + kExtra; ++i, ++sent[p])
                b.addInput(p, sent[p], keysFor(p, sent[p] - kDelay));
        }
        b.advance();
    }

    // Devices C and D: like two real players, each gets its own buttons
    // right away and everyone else's late and in bursts.
    LinkEngine c, d;
    if (!c.start(setup, 1700000000000LL, kDelay, &err)) return fail(err.c_str());
    if (!d.start(setup, 1700000000000LL, kDelay, &err)) return fail(err.c_str());
    for (int dev = 0; dev < 2; ++dev) {
        LinkEngine& e = dev == 0 ? c : d;
        const int local = dev == 0 ? 0 : n - 1;
        std::vector<int> fed(n, kDelay);
        std::mt19937 r2(7 + dev);
        auto doneE = [&] {
            for (int p = 0; p < n; ++p)
                if (e.frame(p) < static_cast<uint32_t>(kFrames)) return false;
            return true;
        };
        for (int guard = 0; !doneE() && guard < 200000; ++guard) {
            const int lf = static_cast<int>(e.frame(local));
            while (fed[local] <= lf + kDelay && fed[local] < kFrames + kDelay + kExtra) {
                e.addInput(local, fed[local], keysFor(local, fed[local] - kDelay));
                ++fed[local];
            }
            for (int p = 0; p < n; ++p) {
                if (p == local || std::uniform_int_distribution<int>(0, 3)(r2)) continue;
                int burst = std::uniform_int_distribution<int>(1, 9)(r2);
                for (int i = 0; i < burst && fed[p] < kFrames + kDelay + kExtra; ++i, ++fed[p])
                    e.addInput(p, fed[p], keysFor(p, fed[p] - kDelay));
            }
            e.advance();
        }
        if (!doneE()) return fail("device stalled");
    }

    for (int p = 0; p < n; ++p) {
        int compared = 0;
        for (uint32_t fr = LinkEngine::kHashInterval; fr <= kFrames; fr += LinkEngine::kHashInterval) {
            uint32_t ha, hb;
            uint32_t hc, hd;
            if (!a.hashAt(p, fr, &ha) || !b.hashAt(p, fr, &hb) || !c.hashAt(p, fr, &hc) || !d.hashAt(p, fr, &hd))
                return fail("missing RAM fingerprint");
            if (ha != hb || ha != hc || ha != hd) {
                std::fprintf(stderr, "player %d frame %u: %08x %08x %08x %08x\n", p + 1, fr, ha, hb, hc, hd);
                return fail("devices drifted apart");
            }
            ++compared;
        }
        std::printf("player %d: %d fingerprints match\n", p + 1, compared);
    }
    for (int p = 0; p < n; ++p) {
        std::printf("player %d: device A at frame %u, device B at frame %u\n", p + 1, a.frame(p), b.frame(p));
    }
    if (anyRom) {
        // identical fingerprints are all we check
    } else if (a.core(0)->platform(a.core(0)) == mPLATFORM_GBA) {
        // Each record: SIOMULTI0-3. Parent data has 0x1000 set, children 0x2000, absent players 0xFFFF.
        for (int p = 0; p < n; ++p) {
            mCore* c = a.core(p);
            int good = 0;
            for (int r = 0; r < 200; ++r) {
                bool ok = true;
                for (int slot = 0; slot < 4; ++slot) {
                    uint16_t v = c->rawRead16(c, 0x02000000 + r * 8 + slot * 2, -1);
                    if (slot == 0) ok &= (v & 0xF000) == 0x1000;
                    else if (slot < n) ok &= (v & 0xF000) == 0x2000;
                    else ok &= v == 0xFFFF;
                }
                good += ok;
            }
            std::printf("player %d: %d/200 transfers carried every player's data\n", p + 1, good);
            if (good < 150) return fail("multiplayer link didn't carry the data");
        }
    } else {
        mCore* master = a.core(0);
        mCore* slave = a.core(1);
        int got = 0;
        for (int i = 0; i < 256; ++i) {
            uint8_t m = master->rawRead8(master, 0xC000 + i, -1);
            uint8_t s = slave->rawRead8(slave, 0xC000 + i, -1);
            if (m == uint8_t(0x80 + i) && s == uint8_t(i)) ++got;
        }
        std::printf("bytes exchanged correctly: %d/256\n", got);
        if (got < 200) return fail("link cable didn't carry the data");
    }
    std::printf("PASS\n");
    return 0;
}
