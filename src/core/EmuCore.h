// Thin C++ wrapper around libmgba. Platform independent: used by the desktop
// app and (later) the Android app through JNI.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

struct mCore;

namespace pl {

enum class System { None, GB, GBC, GBA };

// How original (non-Color) Game Boy games are coloured. Applies when a game is opened.
enum class GbColors { SuperGameBoy, GameBoyColor, Classic };

// Bit layout matches mGBA's key bits for both GB and GBA cores.
enum Key : uint32_t {
    KeyA = 1u << 0, KeyB = 1u << 1, KeySelect = 1u << 2, KeyStart = 1u << 3,
    KeyRight = 1u << 4, KeyLeft = 1u << 5, KeyUp = 1u << 6, KeyDown = 1u << 7,
    KeyR = 1u << 8, KeyL = 1u << 9,
};

struct CorePaths {
    std::string saveDir;   // battery saves (.sav) – this folder is what gets synced
    std::string stateDir;  // save states (.ss0 – .ss9)
    std::string biosGba;   // optional real GBA BIOS; empty = built-in HLE BIOS
    std::string biosGb;
    std::string biosGbc;
};

class EmuCore {
public:
    EmuCore();
    ~EmuCore();
    EmuCore(const EmuCore&) = delete;
    EmuCore& operator=(const EmuCore&) = delete;

    bool load(const std::string& romPath, const CorePaths& paths, std::string* error = nullptr);
    void unload();
    bool loaded() const { return core_ != nullptr; }

    void reset();
    // Super Game Boy border around SGB-enhanced games (e.g. Pokemon Red/Blue/Yellow).
    void setSgbBorder(bool on);
    bool sgbBorder() const { return sgbBorder_; }
    void setGbColors(GbColors c) { gbColors_ = c; }
    GbColors gbColors() const { return gbColors_; }
    // Hardware being emulated, e.g. "Super Game Boy" (for Help > About).
    std::string modelName() const;
    void runFrame();
    void setKeys(uint32_t keys);

    // Video: XBGR8888 pixels (R in the low byte), width()*height().
    const uint32_t* pixels() const { return video_.data(); }
    unsigned width() const { return width_; }
    unsigned height() const { return height_; }
    double fps() const;  // native refresh rate, e.g. ~59.73 for GBA

    // Audio: interleaved stereo int16 at the rate set by setAudioRate().
    void setAudioRate(int hz);
    size_t readAudio(int16_t* out, size_t maxFrames);

    bool saveState(int slot);
    bool loadState(int slot);
    std::vector<uint8_t> saveStateToMemory();
    bool loadStateFromMemory(const std::vector<uint8_t>& data);

    // Battery save contents as the game sees them right now (empty if the game has none yet).
    std::vector<uint8_t> saveData();
    // Where mGBA keeps this game's battery save on disk.
    const std::string& savePath() const { return savePath_; }
    uint32_t romCrc32() const { return crc32_; }

    System system() const { return system_; }
    const std::string& title() const { return title_; }
    const std::string& romPath() const { return romPath_; }

    mCore* raw() { return core_; }  // for link cable / advanced features

private:
    mCore* core_ = nullptr;
    std::vector<uint32_t> video_;
    unsigned width_ = 0, height_ = 0;
    int audioRate_ = 48000;
    System system_ = System::None;
    std::string title_, romPath_, savePath_;
    uint32_t crc32_ = 0;
    bool sgbBorder_ = true;
    GbColors gbColors_ = GbColors::SuperGameBoy;
};

const char* systemName(System s);

}  // namespace pl
