// Thin C++ wrapper around libmgba. Platform independent: used by the desktop
// app and (later) the Android app through JNI.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

struct mCore;
struct mCoreRewindContext;

namespace pl {

enum class System { None, GB, GBC, GBA };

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
    // Other emulators' save folders (e.g. RetroArch on the TrimUI Brick). If
    // this app has no save for a game yet, the newest one found there (or next
    // to the ROM) is copied in once.
    std::vector<std::string> otherSaveDirs;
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
    // Hardware being emulated, e.g. "Super Game Boy" (for Help > About).
    std::string modelName() const;
    void runFrame();
    uint32_t frameCount() const;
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
    // Set by load() when it copied in another emulator's save (empty otherwise).
    const std::string& importedSaveFrom() const { return importedSaveFrom_; }
    uint32_t romCrc32() const { return crc32_; }

    System system() const { return system_; }
    const std::string& title() const { return title_; }
    const std::string& romPath() const { return romPath_; }

    mCore* raw() { return core_; }  // for link cable / advanced features

    // Rewind: the last ~30 seconds are kept; each rewindStep() goes back 2 frames.
    void setRewindEnabled(bool on);
    bool rewindEnabled() const { return rewindOn_; }
    bool rewindStep();  // false when there's nothing older

    // Cheats (GameShark, Action Replay, CodeBreaker, Game Genie; detected automatically).
    // Stored per game next to the save states.
    struct Cheat {
        std::string name;
        std::string code;
        bool enabled = true;
    };
    std::vector<Cheat> cheats() const;
    bool addCheat(const std::string& name, const std::string& code, std::string* error);
    void setCheatEnabled(size_t i, bool on);
    void removeCheat(size_t i);

private:
    mCore* core_ = nullptr;
    std::vector<uint32_t> video_;
    unsigned width_ = 0, height_ = 0;
    int audioRate_ = 48000;
    System system_ = System::None;
    std::string title_, romPath_, savePath_, importedSaveFrom_;
    uint32_t crc32_ = 0;
    bool sgbBorder_ = true;
    bool rewindOn_ = true;
    mCoreRewindContext* rewind_ = nullptr;
    unsigned rewindTick_ = 0;
    std::string cheatPath_;
    void startRewind();
    void stopRewind();
    void saveCheats();
};

const char* systemName(System s);

}  // namespace pl
