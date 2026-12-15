// Checks the "apply a cloud save" path: replace the .sav on disk while the game
// is unloaded, reload, and the core must see exactly those bytes.
//   save_apply <rom with battery save>
#include "core/EmuCore.h"

#include <cstdio>
#include <filesystem>
#include <fstream>

using namespace pl;

int main(int argc, char** argv) {
    if (argc < 2) return 2;
    auto tmp = std::filesystem::temp_directory_path() / "pl_save_apply";
    std::filesystem::remove_all(tmp);
    std::filesystem::create_directories(tmp / "saves");
    std::filesystem::create_directories(tmp / "states");
    CorePaths cp{(tmp / "saves").string(), (tmp / "states").string()};

    EmuCore core;
    std::string err;
    if (!core.load(argv[1], cp, &err)) { std::fprintf(stderr, "load: %s\n", err.c_str()); return 1; }
    for (int i = 0; i < 30; ++i) core.runFrame();
    auto before = core.saveData();
    std::printf("save path %s, %zu bytes, crc %08X\n", core.savePath().c_str(), before.size(), core.romCrc32());
    if (before.empty()) { std::fprintf(stderr, "FAIL: no save data\n"); return 1; }

    std::vector<uint8_t> cloud(before.size());
    for (size_t i = 0; i < cloud.size(); ++i) cloud[i] = uint8_t(i * 7 + 3);
    std::string rom = core.romPath(), save = core.savePath();
    core.unload();
    { std::ofstream(save, std::ios::binary).write((const char*) cloud.data(), cloud.size()); }
    if (!core.load(rom, cp, &err)) { std::fprintf(stderr, "reload: %s\n", err.c_str()); return 1; }
    auto after = core.saveData();
    if (after != cloud) { std::fprintf(stderr, "FAIL: core did not pick up the new save\n"); return 1; }
    std::printf("PASS\n");
    return 0;
}
