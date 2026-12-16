#include "link/LinkEngine.h"
#include "link/WirelessAdapter.h"

#include <chrono>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <deque>

#include <mgba/core/blip_buf.h>
#include <mgba/core/config.h>
#include <mgba/core/core.h>
#include <mgba/core/lockstep.h>
#include <mgba-util/vfs.h>
#include <mgba/internal/gb/gb.h>
#include <mgba/internal/gb/sio/lockstep.h>
#include <mgba/internal/gba/gba.h>
#include <mgba/internal/gba/sio/lockstep.h>

namespace pl {

struct LinkEngine::Player {
    int id = 0;
    mCore* core = nullptr;
    std::vector<uint32_t> video;
    unsigned w = 0, h = 0;
    std::vector<uint8_t> rom;  // must outlive the core (loaded from memory)
    std::deque<uint16_t> inputs;
    uint32_t inputBase = 0;    // frame number of inputs.front()
    uint32_t frame = 0;        // frames completed
    bool needKeys = true;      // at a frame boundary, keys not yet set
    std::deque<std::pair<uint32_t, uint32_t>> hashes;  // (frame, RAM hash), recent first-in
    // Lockstep bookkeeping (mirrors mGBA's Qt multiplayer controller).
    bool awake = true;
    unsigned waitMask = 0;
    int32_t cyclesPosted = 0;
    GBSIOLockstepNode gbNode{};
    GBASIOLockstepNode gbaNode{};
};

struct LinkEngine::Impl {
    mPlatform platform = mPLATFORM_NONE;
    GBSIOLockstep gb{};
    GBASIOLockstep gba{};
    WirelessHub wireless;
    mLockstep* lockstep() { return platform == mPLATFORM_GB ? &gb.d : &gba.d; }
    std::vector<std::unique_ptr<Player>>* players = nullptr;
    // Lockstep ids are the link-cable positions, not our player numbers: on a
    // Game Boy, whichever console starts a transfer first becomes id 0.
    Player& p(int id) {
        for (auto& pl : *players) {
            int nodeId = platform == mPLATFORM_GB ? pl->gbNode.id : pl->gbaNode.id;
            if (nodeId == id) return *pl;
        }
        return *(*players)[id];
    }
    int count() const { return static_cast<int>(players->size()); }
};

namespace {

LinkEngine::Impl* implOf(mLockstep* l) { return static_cast<LinkEngine::Impl*>(l->context); }

void wake(LinkEngine::Player& p) { p.awake = true; }
void sleep(LinkEngine::Player& p) { p.awake = false; }

// The callbacks below follow mGBA's own multiplayer controller, with "pause
// this core's thread" replaced by "don't step this core" in our scheduler.
bool lsSignal(mLockstep* l, unsigned mask) {
    auto& m = implOf(l)->p(0);
    m.waitMask &= ~mask;
    if (!m.waitMask && !m.awake) {
        wake(m);
        return true;
    }
    return false;
}

bool lsWait(mLockstep* l, unsigned mask) {
    auto& m = implOf(l)->p(0);
    m.waitMask |= mask;
    if (m.awake) sleep(m);
    return true;
}

void lsAddCycles(mLockstep* l, int id, int32_t cycles) {
    auto* impl = implOf(l);
    if (cycles < 0) std::abort();
    if (impl->platform == mPLATFORM_GBA) {
        if (id == 0) {
            for (int i = 1; i < impl->count(); ++i) {
                auto& s = impl->p(i);
                if (s.gbaNode.d.p->mode > SIO_MULTI) continue;
                s.cyclesPosted += cycles;
                if (!s.awake) s.gbaNode.nextEvent += s.cyclesPosted;
                wake(s);
            }
        } else {
            impl->p(id).cyclesPosted += cycles;
        }
    } else {
        if (id == 0) {
            auto& s = impl->p(1);
            s.cyclesPosted += cycles;
            if (!s.awake) s.gbNode.nextEvent += s.cyclesPosted;
            wake(s);
        } else {
            impl->p(id).cyclesPosted += cycles;
        }
    }
}

int32_t lsUseCycles(mLockstep* l, int id, int32_t cycles) {
    auto& p = implOf(l)->p(id);
    p.cyclesPosted -= cycles;
    if (p.cyclesPosted <= 0) sleep(p);
    return p.cyclesPosted;
}

int32_t lsUnusedCycles(mLockstep* l, int id) { return implOf(l)->p(id).cyclesPosted; }

void lsUnload(mLockstep* l, int id) {
    auto* impl = implOf(l);
    if (id) {
        impl->p(id).cyclesPosted = 0;
        auto& m = impl->p(0);
        m.waitMask &= ~(1u << id);
        if (!m.waitMask && !m.awake) wake(m);
        return;
    }
    for (int i = 1; i < impl->count(); ++i) {
        auto& s = impl->p(i);
        if (impl->platform == mPLATFORM_GBA) s.cyclesPosted += impl->gba.players[0]->eventDiff;
        else s.cyclesPosted += impl->gb.players[0]->eventDiff;
        if (!s.awake) {
            if (impl->platform == mPLATFORM_GBA) s.gbaNode.nextEvent += s.cyclesPosted;
            else s.gbNode.nextEvent += s.cyclesPosted;
            wake(s);
        }
    }
}

}  // namespace

namespace {
// How far this device's local time is ahead of UTC at the moment t.
int64_t utcOffsetSeconds(time_t t) {
    std::tm local{};
#if defined(_WIN32)
    localtime_s(&local, &t);
    return static_cast<int64_t>(_mkgmtime(&local)) - static_cast<int64_t>(t);
#else
    localtime_r(&t, &local);
    return static_cast<int64_t>(timegm(&local)) - static_cast<int64_t>(t);
#endif
}
}  // namespace

int64_t LinkEngine::wallClockNowMs() {
    const int64_t now = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::system_clock::now().time_since_epoch()).count();
    return now + utcOffsetSeconds(static_cast<time_t>(now / 1000)) * 1000;
}

LinkEngine::LinkEngine() : impl_(std::make_unique<Impl>()) {}
LinkEngine::~LinkEngine() { stop(); }

bool LinkEngine::start(const std::vector<LinkPlayerSetup>& setups, int64_t rtcWallMs, int inputDelay,
                       std::string* error) {
    stop();
    auto fail = [&](const std::string& msg) {
        stop();
        if (error) *error = msg;
        return false;
    };
    if (setups.size() < 2) return fail("a link needs at least 2 players");
    // mGBA turns the GBA cartridge clock into a date with this device's time
    // zone (localtime). Shift it so every device lands on the same date: two
    // players in different time zones would otherwise see different clocks,
    // and their games would drift apart at once (Pokemon Emerald).
    const int64_t rtcEpochMs = rtcWallMs - utcOffsetSeconds(static_cast<time_t>(rtcWallMs / 1000)) * 1000;

    impl_->players = &players_;
    for (size_t i = 0; i < setups.size(); ++i) {
        auto p = std::make_unique<Player>();
        p->id = static_cast<int>(i);
        p->rom = setups[i].rom;
        VFile* romVf = VFileFromConstMemory(p->rom.data(), p->rom.size());
        mCore* core = romVf ? mCoreFindVF(romVf) : nullptr;
        if (!core) {
            if (romVf) romVf->close(romVf);
            return fail("player " + std::to_string(i + 1) + "'s game isn't a Game Boy or GBA game");
        }
        if (!core->init(core)) {
            romVf->close(romVf);
            return fail("couldn't start the emulator");
        }
        // Same settings on every device: no BIOS, no config files.
        mCoreInitConfig(core, nullptr);
        mCoreConfigSetDefaultIntValue(&core->config, "useBios", 0);
        mCoreConfigSetDefaultIntValue(&core->config, "volume", 0x100);
        mCoreConfigSetDefaultIntValue(&core->config, "audioBuffers", 2048);
        mCoreLoadForeignConfig(core, &core->config);

        core->desiredVideoDimensions(core, &p->w, &p->h);
        p->video.assign(256 * 224, 0);
        core->setVideoBuffer(core, reinterpret_cast<color_t*>(p->video.data()), p->w);
        if (!core->loadROM(core, romVf)) {
            core->deinit(core);
            return fail("couldn't load player " + std::to_string(i + 1) + "'s game");
        }
        // The save lives in memory; the app writes the local player's back to disk.
        VFile* saveVf = VFileMemChunk(setups[i].save.data(), setups[i].save.size());
        core->loadSave(core, saveVf);
        core->rtc.override = RTC_FAKE_EPOCH;
        core->rtc.value = rtcEpochMs;
        core->reset(core);

        mPlatform plat = core->platform(core);
        if (i == 0) impl_->platform = plat;
        p->core = core;
        players_.push_back(std::move(p));
        if (plat != impl_->platform) return fail("all players need Game Boy games, or all GBA games");
    }

    const int n = playerCount();
    if (impl_->platform == mPLATFORM_GB && n > 2) return fail("Game Boy games link 2 players");
    if (n > 4) return fail("at most 4 players");

    if (wireless_ && impl_->platform == mPLATFORM_GBA) {
        // Each console gets its own adapter; they run independently and meet in the hub.
        for (auto& p : players_) {
            impl_->wireless.attach(static_cast<GBA*>(p->core->board));
            p->inputs.assign(static_cast<size_t>(inputDelay), 0);
        }
        setAudioRate(audioRate_);
        return true;
    }
    if (wireless_) return fail("the Wireless Adapter is for GBA games");
    usingLockstep_ = true;
    mLockstep* l = impl_->lockstep();
    if (impl_->platform == mPLATFORM_GB) GBSIOLockstepInit(&impl_->gb);
    else GBASIOLockstepInit(&impl_->gba);
    mLockstepInit(l);
    l->context = impl_.get();
    l->signal = lsSignal;
    l->wait = lsWait;
    l->addCycles = lsAddCycles;
    l->useCycles = lsUseCycles;
    l->unusedCycles = lsUnusedCycles;
    l->unload = lsUnload;

    for (auto& p : players_) {
        if (impl_->platform == mPLATFORM_GB) {
            GBSIOLockstepNodeCreate(&p->gbNode);
            GBSIOLockstepAttachNode(&impl_->gb, &p->gbNode);
            GBSIOSetDriver(&static_cast<GB*>(p->core->board)->sio, &p->gbNode.d);
        } else {
            GBASIOLockstepNodeCreate(&p->gbaNode);
            GBASIOLockstepAttachNode(&impl_->gba, &p->gbaNode);
            GBA* gba = static_cast<GBA*>(p->core->board);
            GBASIOSetDriver(&gba->sio, &p->gbaNode.d, SIO_MULTI);
            GBASIOSetDriver(&gba->sio, &p->gbaNode.d, SIO_NORMAL_32);
        }
        // Everyone presses nothing until the delayed inputs start arriving.
        p->inputs.assign(static_cast<size_t>(inputDelay), 0);
    }
    setAudioRate(audioRate_);
    return true;
}

void LinkEngine::stop() {
    if (players_.empty()) return;
    impl_->wireless.detachAll();
    for (auto& p : players_) {
        if (!p->core || !usingLockstep_) continue;
        if (impl_->platform == mPLATFORM_GB) {
            GBSIOSetDriver(&static_cast<GB*>(p->core->board)->sio, nullptr);
        } else if (impl_->platform == mPLATFORM_GBA) {
            GBA* gba = static_cast<GBA*>(p->core->board);
            GBASIOSetDriver(&gba->sio, nullptr, SIO_MULTI);
            GBASIOSetDriver(&gba->sio, nullptr, SIO_NORMAL_32);
        }
    }
    for (auto& p : players_) {
        if (!p->core) continue;
        p->core->unloadROM(p->core);
        mCoreConfigDeinit(&p->core->config);
        p->core->deinit(p->core);
        p->core = nullptr;
    }
    if (usingLockstep_) mLockstepDeinit(impl_->lockstep());
    usingLockstep_ = false;
    players_.clear();
    impl_->platform = mPLATFORM_NONE;
}

void LinkEngine::addInput(int player, uint32_t frame, uint16_t keys) {
    Player& p = *players_[player];
    if (frame != p.inputBase + p.inputs.size()) return;  // duplicate or out of order
    p.inputs.push_back(keys);
}

uint32_t LinkEngine::inputsKnown(int player) const {
    const Player& p = *players_[player];
    return p.inputBase + static_cast<uint32_t>(p.inputs.size());
}

bool LinkEngine::advance(uint32_t limit) {
    bool any = false;
    for (int guard = 0; guard < 1000000; ++guard) {
        bool progressed = false;
        // The order the consoles run in must never depend on when buttons
        // arrive (mGBA's link timing depends on that order). So a round runs
        // only once every console that's about to start a frame has its
        // buttons (and the app's clock allows it); otherwise nobody moves.
        for (auto& pp : players_) {
            if (pp->awake && pp->needKeys && (pp->frame >= inputsKnown(pp->id) || pp->frame >= limit)) return any;
        }
        for (auto& pp : players_) {
            Player& p = *pp;
            if (!p.awake) continue;
            if (p.needKeys) {
                // Drop inputs we no longer need.
                while (p.inputBase < p.frame && !p.inputs.empty()) {
                    p.inputs.pop_front();
                    ++p.inputBase;
                }
                p.core->setKeys(p.core, p.inputs.front());
                p.needKeys = false;
            }
            const uint32_t before = p.core->frameCounter(p.core);
            p.core->runLoop(p.core);
            progressed = true;
            if (p.core->frameCounter(p.core) != before) {
                ++p.frame;
                p.needKeys = true;
                if (p.frame % kHashInterval == 0) {
                    p.hashes.emplace_back(p.frame, ramHash(p.id));
                    if (p.hashes.size() > 64) p.hashes.pop_front();
                }
                unsigned w, h;
                p.core->desiredVideoDimensions(p.core, &w, &h);
                if (w != p.w || h != p.h) {
                    p.w = w;
                    p.h = h;
                    p.core->setVideoBuffer(p.core, reinterpret_cast<color_t*>(p.video.data()), w);
                }
                // Only the app reads the local player's sound; keep the others from filling up.
                if (p.id != audioPlayer_) {
                    for (int ch = 0; ch < 2; ++ch) blip_clear(p.core->getAudioChannel(p.core, ch));
                }
            }
        }
        if (!progressed) break;
        any = true;
    }
    return any;
}

void LinkEngine::setShownPlayer(int player) {
    constexpr int kNever = 1 << 30;  // frames between drawn pictures
    for (auto& p : players_) {
        const int skip = (player < 0 || p->id == player) ? 0 : kNever;
        if (impl_->platform == mPLATFORM_GB) {
            GB* gb = static_cast<GB*>(p->core->board);
            gb->video.frameskip = skip;
            gb->video.frameskipCounter = skip;
        } else {
            GBA* gba = static_cast<GBA*>(p->core->board);
            gba->video.frameskip = skip;
            gba->video.frameskipCounter = skip;
        }
    }
}

void LinkEngine::setAudioRate(int hz) {
    audioRate_ = hz;
    for (auto& p : players_) {
        double clock = p->core->frequency(p->core);
        for (int ch = 0; ch < 2; ++ch) blip_set_rates(p->core->getAudioChannel(p->core, ch), clock, hz);
    }
}

size_t LinkEngine::readAudio(int16_t* out, size_t maxFrames) {
    if (audioPlayer_ < 0 || audioPlayer_ >= playerCount()) return 0;
    mCore* c = players_[audioPlayer_]->core;
    blip_t* left = c->getAudioChannel(c, 0);
    blip_t* right = c->getAudioChannel(c, 1);
    int avail = blip_samples_avail(left) < blip_samples_avail(right) ? blip_samples_avail(left)
                                                                       : blip_samples_avail(right);
    size_t n = static_cast<size_t>(avail) < maxFrames ? static_cast<size_t>(avail) : maxFrames;
    blip_read_samples(left, out, static_cast<int>(n), 1);
    blip_read_samples(right, out + 1, static_cast<int>(n), 1);
    return n;
}

bool LinkEngine::hashAt(int player, uint32_t frame, uint32_t* out) const {
    for (const auto& [f, h] : players_[player]->hashes) {
        if (f == frame) {
            *out = h;
            return true;
        }
    }
    return false;
}

uint32_t LinkEngine::frame(int player) const { return players_[player]->frame; }
mCore* LinkEngine::core(int player) { return players_[player]->core; }
const uint32_t* LinkEngine::pixels(int player) const { return players_[player]->video.data(); }
unsigned LinkEngine::width(int player) const { return players_[player]->w; }
unsigned LinkEngine::height(int player) const { return players_[player]->h; }

std::vector<uint8_t> LinkEngine::saveData(int player) {
    std::vector<uint8_t> out;
    mCore* c = players_[player]->core;
    void* sram = nullptr;
    size_t size = c->savedataClone(c, &sram);
    if (sram && size) out.assign(static_cast<uint8_t*>(sram), static_cast<uint8_t*>(sram) + size);
    std::free(sram);
    return out;
}

uint32_t LinkEngine::ramHash(int player) {
    mCore* c = players_[player]->core;
    // FNV-1a over work RAM (GB: C000-DFFF, GBA: 02000000 + 03000000 areas).
    uint32_t h = 2166136261u;
    auto mix = [&](uint32_t start, uint32_t len) {
        for (uint32_t a = start; a < start + len; ++a) {
            h ^= c->rawRead8(c, a, -1);
            h *= 16777619u;
        }
    };
    if (c->platform(c) == mPLATFORM_GB) {
        mix(0xC000, 0x2000);
    } else {
        mix(0x02000000, 0x40000);
        mix(0x03000000, 0x8000);
    }
    return h;
}

}  // namespace pl
