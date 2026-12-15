#pragma once
#include <string>

namespace pl {

// Per-user data folder layout:
//   <data>/saves     battery saves (synced across devices)
//   <data>/states    save states
//   <data>/roms      ROMs imported on phones (copied from the file picker)
//   <data>/bios      optional BIOS files (gba_bios.bin, gb_bios.bin, gbc_bios.bin)
//   <data>/settings.ini
struct AppPaths {
    std::string data, saves, states, roms, bios, settings;
    static AppPaths create();
};

bool fileExists(const std::string& path);
std::string fileName(const std::string& path);
// Human file name from a path or an Android content:// URI.
std::string displayName(const std::string& pathOrUri);

}  // namespace pl
