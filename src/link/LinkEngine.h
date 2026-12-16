// Link cable for online play.
//
// Every device emulates *every* player's console and only exchanges button
// presses. The consoles are wired together with mGBA's lockstep link cable
// and stepped one after another on a single thread, so given the same inputs
// every device computes exactly the same result. That keeps trades and
// battles in sync over any connection, for 2 Game Boys or up to 4 GBAs.
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

struct mCore;

namespace pl {

struct LinkPlayerSetup {
    std::vector<uint8_t> rom;
    std::vector<uint8_t> save;  // battery save at session start (may be empty)
};

class LinkEngine {
public:
    LinkEngine();
    ~LinkEngine();
    LinkEngine(const LinkEngine&) = delete;
    LinkEngine& operator=(const LinkEngine&) = delete;

    // All players must be the same family (all GB/GBC, or all GBA). GB: 2 players, GBA: 2-4.
    // rtcWallMs: the host's local date and time when the session starts, written
    // as if it were UTC (wallClockNowMs). Every console on every device gets this
    // same clock whatever the device's time zone, so games with a clock
    // (Pokemon Gold/Silver/Crystal, Ruby/Sapphire/Emerald) agree.
    // inputDelay: frames of button delay; frames before it use "no buttons" for everyone.
    static int64_t wallClockNowMs();
    // GBA only: instead of a link cable, give every console a Wireless Adapter
    // (Pokemon FireRed/LeafGreen/Emerald Union Room and wireless trades/battles).
    // Set before start().
    void setWirelessAdapter(bool on) { wireless_ = on; }
    bool wirelessAdapter() const { return wireless_; }
    bool start(const std::vector<LinkPlayerSetup>& players, int64_t rtcWallMs, int inputDelay,
               std::string* error);
    void stop();
    bool running() const { return !players_.empty(); }

    int playerCount() const { return static_cast<int>(players_.size()); }
    // Buttons for `player` during `frame`. Frames must be added in order without gaps.
    void addInput(int player, uint32_t frame, uint16_t keys);
    uint32_t inputsKnown(int player) const;  // first frame without input

    // Runs every console as far as the known inputs allow, and no console
    // starts a frame numbered `limit` or later (the app's clock). Consoles
    // can't be held back at an arbitrary point: a GBA child only moves when its
    // parent does, so this stops between rounds. Returns true if anything ran.
    bool advance(uint32_t limit = UINT32_MAX);

    uint32_t frame(int player) const;  // frames completed
    mCore* core(int player);
    const uint32_t* pixels(int player) const;
    unsigned width(int player) const;
    unsigned height(int player) const;

    // Sound comes from one console (the local player's); the others are muted.
    void setAudioPlayer(int player) { audioPlayer_ = player; }
    // Only this player's console draws its picture; the others skip drawing
    // (nobody sees them, and it doesn't change how their games run). Roughly
    // halves the work for each extra console. -1 = everyone draws.
    void setShownPlayer(int player);
    void setAudioRate(int hz);
    size_t readAudio(int16_t* out, size_t maxFrames);  // interleaved stereo

    // Battery save of a player's console right now.
    std::vector<uint8_t> saveData(int player);
    // Cheap fingerprint of a console's RAM, to detect devices drifting apart.
    uint32_t ramHash(int player);
    // RAM fingerprints are recorded automatically every kHashInterval frames;
    // devices compare them to notice if they ever drift apart.
    static constexpr uint32_t kHashInterval = 60;
    bool hashAt(int player, uint32_t frame, uint32_t* out) const;

    struct Player;
    struct Impl;

private:
    std::vector<std::unique_ptr<Player>> players_;
    std::unique_ptr<Impl> impl_;
    int audioPlayer_ = 0;
    bool wireless_ = false;
    bool usingLockstep_ = false;
    int audioRate_ = 48000;
};

}  // namespace pl
