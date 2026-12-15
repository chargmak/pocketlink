#include "core/EmuCore.h"

#include <mgba/core/blip_buf.h>
#include <mgba/core/config.h>
#include <mgba/core/core.h>
#include <mgba/core/cheats.h>
#include <mgba/core/log.h>
#include <mgba/core/rewind.h>
#include <mgba/core/serialize.h>
#include <mgba-util/vfs.h>
#include <mgba/internal/gb/gb.h>

#include <fcntl.h>
#include <iterator>
#include <fstream>
#include <filesystem>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstdarg>
#include <cstdio>

namespace pl {

namespace {

// UTF-8 strings <-> paths (Windows paths aren't UTF-8 natively).
std::filesystem::path toPath(const std::string& s) {
    return std::filesystem::path(reinterpret_cast<const char8_t*>(s.c_str()));
}
std::string fromPath(const std::filesystem::path& p) {
    std::u8string u = p.u8string();
    return std::string(u.begin(), u.end());
}

// True if the file is missing, empty, or holds nothing but 0x00 / 0xFF
// (what a game leaves before it has ever saved).
bool saveIsBlank(const std::string& path) {
    std::ifstream f(toPath(path), std::ios::binary);
    if (!f) return true;
    std::vector<char> d((std::istreambuf_iterator<char>(f)), {});
    if (d.empty()) return true;
    const char first = d[0];
    if (first != 0 && first != static_cast<char>(0xFF)) return false;
    return std::all_of(d.begin(), d.end(), [&](char c) { return c == first; });
}

// The newest save for this game in the ROM's folder or other emulators'
// folders (and their sub-folders, e.g. RetroArch's per-core ones).
std::string findOtherSave(const std::string& base, const std::string& romFile, const std::string& romDir,
                          const std::vector<std::string>& otherDirs, const std::string& ours) {
    namespace fs = std::filesystem;
    std::vector<std::string> names = {base + ".sav", base + ".srm", romFile + ".sav", romFile + ".srm"};
    std::vector<fs::path> dirs;
    if (!romDir.empty()) dirs.push_back(toPath(romDir));
    std::error_code ec;
    for (const auto& d : otherDirs) {
        fs::path p = toPath(d);
        if (!fs::is_directory(p, ec)) continue;
        dirs.push_back(p);
        for (fs::directory_iterator it(p, ec), end; !ec && it != end; it.increment(ec)) {
            if (it->is_directory(ec)) dirs.push_back(it->path());
        }
    }
    std::string best;
    fs::file_time_type bestTime{};
    for (const auto& d : dirs) {
        for (const auto& n : names) {
            fs::path f = d / toPath(n);
            if (!fs::is_regular_file(f, ec) || f == toPath(ours)) continue;
            auto size = fs::file_size(f, ec);
            if (ec || size < 256 || size > 256 * 1024 || saveIsBlank(fromPath(f))) continue;
            auto t = fs::last_write_time(f, ec);
            if (best.empty() || t > bestTime) {
                best = fromPath(f);
                bestTime = t;
            }
        }
    }
    return best;
}

}  // namespace

namespace {
constexpr size_t kAudioBufferSamples = 2048;

// mGBA logs every unusual hardware access by default; only keep real errors.
void quietLog(mLogger*, int category, mLogLevel level, const char* format, va_list args) {
    if (!(level & (mLOG_FATAL | mLOG_ERROR))) return;
    std::fprintf(stderr, "[%s] ", mLogCategoryName(category));
    std::vfprintf(stderr, format, args);
    std::fputc('\n', stderr);
}
mLogger gQuietLogger{quietLog, nullptr};
}

const char* systemName(System s) {
    switch (s) {
    case System::GB: return "Game Boy";
    case System::GBC: return "Game Boy Color";
    case System::GBA: return "Game Boy Advance";
    default: return "None";
    }
}

EmuCore::EmuCore() { mLogSetDefaultLogger(&gQuietLogger); }
EmuCore::~EmuCore() { unload(); }

bool EmuCore::load(const std::string& romPath, const CorePaths& paths, std::string* error) {
    unload();

    mCore* core = mCoreFind(romPath.c_str());
    if (!core) {
        if (error) *error = "Not a Game Boy / Game Boy Color / Game Boy Advance ROM";
        return false;
    }
    if (!core->init(core)) {
        if (error) *error = "Failed to initialise emulator core";
        return false;
    }

    // Configure in-memory only: we never read mGBA's own config.ini so this app
    // is self-contained and behaves the same on every device.
    mCoreInitConfig(core, nullptr);
    mCoreConfigSetDefaultValue(&core->config, "savegamePath", paths.saveDir.c_str());
    mCoreConfigSetDefaultValue(&core->config, "savestatePath", paths.stateDir.c_str());
    mCoreConfigSetDefaultIntValue(&core->config, "audioBuffers", (int) kAudioBufferSamples);
    // mGBA's own frontends set this in their config file; without it the
    // core's master volume stays 0 and every game is silent.
    mCoreConfigSetDefaultIntValue(&core->config, "volume", 0x100);
    mCoreConfigSetDefaultIntValue(&core->config, "sgb.borders", sgbBorder_ ? 1 : 0);
    bool anyBios = false;
    auto setBios = [&](const char* key, const std::string& path) {
        if (!path.empty()) {
            mCoreConfigSetDefaultValue(&core->config, key, path.c_str());
            anyBios = true;
        }
    };
    setBios("gba.bios", paths.biosGba);
    setBios("gb.bios", paths.biosGb);
    setBios("gbc.bios", paths.biosGbc);
    mCoreConfigSetDefaultIntValue(&core->config, "useBios", anyBios ? 1 : 0);
    mCoreLoadForeignConfig(core, &core->config);

    unsigned w = 0, h = 0;
    core->desiredVideoDimensions(core, &w, &h);
    // Allocate for the largest screen (GBA 240x160, SGB 256x224) so later
    // dimension changes never overflow the buffer.
    video_.assign(256 * 224, 0);
    core->setVideoBuffer(core, reinterpret_cast<color_t*>(video_.data()), w);

    if (!mCoreLoadFile(core, romPath.c_str())) {
        if (error) *error = "Could not open ROM file";
        mCoreConfigDeinit(&core->config);
        core->deinit(core);
        return false;
    }
    // Open the battery save ourselves at <saveDir>/<rom name>.sav, so the app
    // (import, cloud sync, link) and the game always use the very same file.
    // (Relying on mGBA's directory mapping put it elsewhere on some Windows PCs.)
    {
        std::string base = romPath;
        size_t slash = base.find_last_of("/\\");
        std::string romDir = slash == std::string::npos ? std::string() : base.substr(0, slash + 1);
        if (slash != std::string::npos) base = base.substr(slash + 1);
        size_t dot = base.find_last_of('.');
        if (dot != std::string::npos) base = base.substr(0, dot);
        std::string dir = paths.saveDir;
        if (!dir.empty() && dir.back() != '/' && dir.back() != '\\') dir += '/';
        savePath_ = dir + base + ".sav";
        // No save of ours yet (or only a blank one)? Bring in one from another
        // emulator, or one that older versions left next to the ROM.
        importedSaveFrom_.clear();
        if (!dir.empty() && saveIsBlank(savePath_)) {
            std::string romFile = slash == std::string::npos ? romPath : romPath.substr(slash + 1);
            std::string found = findOtherSave(base, romFile, romDir, paths.otherSaveDirs, savePath_);
            if (!found.empty()) {
                std::error_code ec;
                std::filesystem::copy_file(toPath(found), toPath(savePath_),
                                           std::filesystem::copy_options::overwrite_existing, ec);
                importedSaveFrom_ = ec ? std::string() : found;
            }
        }
        VFile* sav = VFileOpen(savePath_.c_str(), O_CREAT | O_RDWR);
        if (!sav || !core->loadSave(core, sav)) {
            if (sav) sav->close(sav);
            mCoreAutoloadSave(core);  // fall back to mGBA's own choice
        }
    }
    core->reset(core);

    core->desiredVideoDimensions(core, &w, &h);
    core->setVideoBuffer(core, reinterpret_cast<color_t*>(video_.data()), w);
    width_ = w;
    height_ = h;

    if (core->platform(core) == mPLATFORM_GBA) {
        system_ = System::GBA;
    } else {
        // CGB flag in the cartridge header (0x80 = CGB enhanced, 0xC0 = CGB only)
        uint8_t cgb = static_cast<uint8_t>(core->rawRead8(core, 0x143, -1));
        system_ = (cgb & 0x80) ? System::GBC : System::GB;
    }

    char title[32] = {};
    core->getGameTitle(core, title);
    title_ = title;
    romPath_ = romPath;
    core->checksum(core, &crc32_, mCHECKSUM_CRC32);
    core_ = core;
    {
        std::string base = savePath_.substr(savePath_.find_last_of("/\\") + 1);
        base = base.substr(0, base.size() - 4);  // drop .sav
        std::string dir = paths.stateDir;
        if (!dir.empty() && dir.back() != '/' && dir.back() != '\\') dir += '/';
        cheatPath_ = dir + base + ".cheats";
        if (mCheatDevice* dev = core_->cheatDevice(core_)) {
            if (VFile* vf = VFileOpen(cheatPath_.c_str(), O_RDONLY)) {
                mCheatParseFile(dev, vf);
                vf->close(vf);
            }
        }
    }
    startRewind();
    setAudioRate(audioRate_);
    return true;
}

void EmuCore::unload() {
    if (!core_) return;
    stopRewind();
    if (mCheatDevice* dev = core_->cheatDevice(core_)) mCheatDeviceClear(dev);
    cheatPath_.clear();
    core_->unloadROM(core_);  // flushes battery save to disk
    mCoreConfigDeinit(&core_->config);
    core_->deinit(core_);
    core_ = nullptr;
    system_ = System::None;
    title_.clear();
    romPath_.clear();
    savePath_.clear();
    crc32_ = 0;
}

std::string EmuCore::modelName() const {
    if (!core_) return "";
    if (core_->platform(core_) != mPLATFORM_GB) return "Game Boy Advance";
    switch (static_cast<const GB*>(core_->board)->model) {
    case GB_MODEL_SGB: case GB_MODEL_SGB2: return "Super Game Boy";
    case GB_MODEL_CGB: return "Game Boy Color";
    case GB_MODEL_AGB: return "Game Boy Color (on GBA)";
    case GB_MODEL_SCGB: return "Game Boy Color (SGB)";
    default: return "Game Boy";
    }
}

void EmuCore::setSgbBorder(bool on) {
    sgbBorder_ = on;
    if (!core_) return;
    mCoreConfigSetDefaultIntValue(&core_->config, "sgb.borders", on ? 1 : 0);
    core_->reloadConfigOption(core_, "sgb.borders", &core_->config);
}

void EmuCore::reset() {
    if (core_) core_->reset(core_);
}

void EmuCore::runFrame() {
    if (!core_) return;
    core_->runFrame(core_);
    if (rewind_ && (++rewindTick_ & 1) == 0) mCoreRewindAppend(rewind_, core_);
    unsigned w = 0, h = 0;
    core_->desiredVideoDimensions(core_, &w, &h);
    if (w != width_ || h != height_) {  // e.g. Super Game Boy border toggled
        width_ = w;
        height_ = h;
        core_->setVideoBuffer(core_, reinterpret_cast<color_t*>(video_.data()), w);
    }
}

void EmuCore::setKeys(uint32_t keys) {
    if (core_) core_->setKeys(core_, keys);
}

double EmuCore::fps() const {
    if (!core_) return 60.0;
    return static_cast<double>(core_->frequency(core_)) / core_->frameCycles(core_);
}

void EmuCore::setAudioRate(int hz) {
    audioRate_ = hz;
    if (!core_) return;
    double clock = core_->frequency(core_);
    for (int ch = 0; ch < 2; ++ch) {
        blip_t* b = core_->getAudioChannel(core_, ch);
        blip_set_rates(b, clock, hz);
    }
}

size_t EmuCore::readAudio(int16_t* out, size_t maxFrames) {
    if (!core_) return 0;
    blip_t* left = core_->getAudioChannel(core_, 0);
    blip_t* right = core_->getAudioChannel(core_, 1);
    size_t avail = static_cast<size_t>((std::min)(blip_samples_avail(left), blip_samples_avail(right)));
    size_t n = (std::min)(avail, maxFrames);
    blip_read_samples(left, out, static_cast<int>(n), 1);
    blip_read_samples(right, out + 1, static_cast<int>(n), 1);
    return n;
}

std::vector<uint8_t> EmuCore::saveData() {
    std::vector<uint8_t> out;
    if (!core_) return out;
    void* sram = nullptr;
    size_t size = core_->savedataClone(core_, &sram);
    if (sram && size) out.assign(static_cast<uint8_t*>(sram), static_cast<uint8_t*>(sram) + size);
    std::free(sram);
    return out;
}

bool EmuCore::saveState(int slot) {
    return core_ && mCoreSaveState(core_, slot, SAVESTATE_SAVEDATA | SAVESTATE_SCREENSHOT | SAVESTATE_RTC);
}

bool EmuCore::loadState(int slot) {
    return core_ && mCoreLoadState(core_, slot, SAVESTATE_RTC);
}

std::vector<uint8_t> EmuCore::saveStateToMemory() {
    std::vector<uint8_t> out;
    if (!core_) return out;
    VFile* vf = VFileMemChunk(nullptr, 0);
    if (mCoreSaveStateNamed(core_, vf, SAVESTATE_SAVEDATA | SAVESTATE_RTC)) {
        out.resize(static_cast<size_t>(vf->size(vf)));
        vf->seek(vf, 0, SEEK_SET);
        vf->read(vf, out.data(), out.size());
    }
    vf->close(vf);
    return out;
}

bool EmuCore::loadStateFromMemory(const std::vector<uint8_t>& data) {
    if (!core_ || data.empty()) return false;
    VFile* vf = VFileFromConstMemory(data.data(), data.size());
    bool ok = mCoreLoadStateNamed(core_, vf, SAVESTATE_RTC);
    vf->close(vf);
    return ok;
}

// ------------------------------------------------------------------- rewind

void EmuCore::startRewind() {
    if (!core_ || !rewindOn_ || rewind_) return;
    // libmgba is built with thread types our headers may not see (USE_PTHREADS),
    // so the struct can be bigger than sizeof() here: give it room, zeroed.
    rewind_ = static_cast<mCoreRewindContext*>(std::calloc(1, sizeof(mCoreRewindContext) + 1024));
    mCoreRewindContextInit(rewind_, 900, false);  // 900 x 2 frames = 30 s
    rewindTick_ = 0;
}

void EmuCore::stopRewind() {
    if (!rewind_) return;
    mCoreRewindContextDeinit(rewind_);
    std::free(rewind_);
    rewind_ = nullptr;
}

void EmuCore::setRewindEnabled(bool on) {
    rewindOn_ = on;
    if (on) startRewind();
    else stopRewind();
}

bool EmuCore::rewindStep() {
    if (!core_ || !rewind_) return false;
    if (!mCoreRewindRestore(rewind_, core_)) return false;
    // Show the restored moment and drop its sound.
    core_->runFrame(core_);
    for (int ch = 0; ch < 2; ++ch) blip_clear(core_->getAudioChannel(core_, ch));
    return true;
}

// ------------------------------------------------------------------- cheats

std::vector<EmuCore::Cheat> EmuCore::cheats() const {
    std::vector<Cheat> out;
    if (!core_) return out;
    mCheatDevice* dev = core_->cheatDevice(core_);
    if (!dev) return out;
    for (size_t i = 0; i < mCheatSetsSize(&dev->cheats); ++i) {
        mCheatSet* set = *mCheatSetsGetPointer(&dev->cheats, i);
        Cheat c;
        c.name = set->name ? set->name : "";
        c.enabled = set->enabled;
        for (size_t l = 0; l < StringListSize(&set->lines); ++l) {
            if (l) c.code += "\n";
            c.code += *StringListGetPointer(&set->lines, l);
        }
        out.push_back(c);
    }
    return out;
}

bool EmuCore::addCheat(const std::string& name, const std::string& code, std::string* error) {
    if (!core_) return false;
    mCheatDevice* dev = core_->cheatDevice(core_);
    if (!dev) {
        if (error) *error = "Cheats aren't available for this game";
        return false;
    }
    mCheatSet* set = dev->createSet(dev, name.c_str());
    // One code per line; spaces, dashes and colons inside a code are fine.
    size_t start = 0;
    int lines = 0;
    bool ok = true;
    while (start <= code.size()) {
        size_t end = code.find_first_of("\r\n", start);
        if (end == std::string::npos) end = code.size();
        std::string line = code.substr(start, end - start);
        while (!line.empty() && std::isspace(static_cast<unsigned char>(line.back()))) line.pop_back();
        size_t lead = line.find_first_not_of(" \t");
        line = lead == std::string::npos ? "" : line.substr(lead);
        if (!line.empty()) {
            if (!mCheatAddLine(set, line.c_str(), 0)) {
                ok = false;
                if (error) *error = "This code isn't recognized: " + line;
                break;
            }
            ++lines;
        }
        start = end + 1;
    }
    if (!ok || lines == 0) {
        if (ok && error) *error = "Type or paste a code first";
        mCheatSetDeinit(set);
        return false;
    }
    set->enabled = true;
    mCheatAddSet(dev, set);
    saveCheats();
    return true;
}

void EmuCore::setCheatEnabled(size_t i, bool on) {
    if (!core_) return;
    mCheatDevice* dev = core_->cheatDevice(core_);
    if (!dev || i >= mCheatSetsSize(&dev->cheats)) return;
    mCheatSet* set = *mCheatSetsGetPointer(&dev->cheats, i);
    set->enabled = on;
    mCheatRefresh(dev, set);
    saveCheats();
}

void EmuCore::removeCheat(size_t i) {
    if (!core_) return;
    mCheatDevice* dev = core_->cheatDevice(core_);
    if (!dev || i >= mCheatSetsSize(&dev->cheats)) return;
    mCheatSet* set = *mCheatSetsGetPointer(&dev->cheats, i);
    mCheatRemoveSet(dev, set);
    mCheatSetDeinit(set);
    saveCheats();
}

void EmuCore::saveCheats() {
    if (!core_ || cheatPath_.empty()) return;
    mCheatDevice* dev = core_->cheatDevice(core_);
    if (!dev) return;
    if (VFile* vf = VFileOpen(cheatPath_.c_str(), O_CREAT | O_TRUNC | O_WRONLY)) {
        mCheatSaveFile(dev, vf);
        vf->close(vf);
    }
}

}  // namespace pl

namespace pl {
uint32_t EmuCore::frameCount() const { return core_ ? core_->frameCounter(core_) : 0; }
}  // namespace pl
