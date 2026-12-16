#pragma once
#include <cstddef>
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
// Android: the file's real name from the file picker (empty if unknown or not Android).
std::string contentDisplayName(const std::string& uri);
// The title stored inside a Game Boy / GBA game (empty if it doesn't look like one),
// and the file extension that fits it (".gb", ".gbc" or ".gba").
std::string romHeaderTitle(const unsigned char* data, size_t size, std::string* ext = nullptr);
bool hasRomExtension(const std::string& name);

}  // namespace pl
