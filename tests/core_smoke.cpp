// Headless smoke test for EmuCore: loads a ROM, runs frames, checks video,
// audio, battery-save folder and save-state round trip. Optionally dumps the
// final frame as a PPM image.
//   core_smoke <rom> <frames> [screenshot.ppm]
#include "core/EmuCore.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <set>
#include <algorithm>
#include <cmath>

using namespace pl;

static int fail(const char* msg) {
    std::fprintf(stderr, "FAIL: %s\n", msg);
    return 1;
}

int main(int argc, char** argv) {
    if (argc < 3) return fail("usage: core_smoke <rom> <frames> [out.ppm]");
    const int frames = std::atoi(argv[2]);
    auto tmp = std::filesystem::temp_directory_path() / "pocketlink_smoke";
    std::filesystem::create_directories(tmp / "saves");
    std::filesystem::create_directories(tmp / "states");

    CorePaths paths;
    paths.saveDir = (tmp / "saves").string();
    paths.stateDir = (tmp / "states").string();

    EmuCore core;
    std::string err;
    if (!core.load(argv[1], paths, &err)) return fail(err.c_str());
    std::printf("system=%s title='%s' %ux%u fps=%.3f\n", systemName(core.system()),
                core.title().c_str(), core.width(), core.height(), core.fps());

    core.setAudioRate(48000);
    size_t audioFrames = 0;
    int peak = 0;
    int16_t buf[8192];
    for (int i = 0; i < frames; ++i) {
        core.runFrame();
        size_t got = core.readAudio(buf, 4096);
        for (size_t s = 0; s < got * 2; ++s) peak = std::max(peak, std::abs(int(buf[s])));
        audioFrames += got;
    }
    std::printf("audio peak amplitude: %d\n", peak);
    if (std::getenv("PL_EXPECT_SOUND") && peak < 1000) return fail("no sound (emulator volume is zero?)");
    double seconds = frames / core.fps();
    std::printf("ran %d frames (%.1f s emulated), audio frames=%zu (%.0f Hz)\n", frames, seconds,
                audioFrames, audioFrames / seconds);
    if (audioFrames < seconds * 48000 * 0.95 || audioFrames > seconds * 48000 * 1.05)
        return fail("audio sample rate is off");

    std::set<uint32_t> colors;
    const size_t n = size_t(core.width()) * core.height();
    for (size_t i = 0; i < n; ++i) colors.insert(core.pixels()[i] & 0xFFFFFF);
    std::printf("distinct colors on screen: %zu\n", colors.size());
    if (colors.size() < 2) return fail("screen is blank");

    // Save state round trip: snapshot, run on, restore, frame must match.
    auto state = core.saveStateToMemory();
    if (state.empty()) return fail("saveStateToMemory returned nothing");
    for (int i = 0; i < 5; ++i) core.runFrame();
    std::vector<uint32_t> expected(core.pixels(), core.pixels() + n);
    if (!core.loadStateFromMemory(state)) return fail("loadStateFromMemory failed");
    for (int i = 0; i < 5; ++i) core.runFrame();
    if (!std::equal(expected.begin(), expected.end(), core.pixels()))
        return fail("frame after state reload differs (non-deterministic restore)");
    std::printf("save state round trip ok (%zu bytes)\n", state.size());

    if (!core.saveState(1)) return fail("saveState(1) failed");
    if (!core.loadState(1)) return fail("loadState(1) failed");

    if (argc > 3) {
        FILE* f = std::fopen(argv[3], "wb");
        std::fprintf(f, "P6\n%u %u\n255\n", core.width(), core.height());
        for (size_t i = 0; i < n; ++i) {
            uint32_t p = core.pixels()[i];
            unsigned char rgb[3] = {uint8_t(p), uint8_t(p >> 8), uint8_t(p >> 16)};
            std::fwrite(rgb, 1, 3, f);
        }
        std::fclose(f);
    }
    core.unload();
    std::printf("PASS\n");
    return 0;
}
