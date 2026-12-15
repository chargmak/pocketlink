// In-app updates: reads <server>/updates/manifest.json, downloads the build for
// this platform, checks its SHA-256 and installs it.
#pragma once

#include <optional>
#include <string>

namespace pl {

struct UpdateInfo {
    int build = 0;
    std::string version;
    std::string notes;
    std::string url;      // absolute
    std::string sha256;   // lower-case hex
    size_t size = 0;
};

namespace updater {

// Version of this binary (set by CI; dev builds are build 0, "0.0.0-dev").
int currentBuild();
const char* currentVersion();

// "windows-x64", "windows-arm64", "android", or "" where updates are unsupported.
const char* platformKey();

// Returns the newer build for this platform, std::nullopt when up to date.
// On failure returns std::nullopt and sets *error.
// `platform` overrides platformKey() (for tests).
std::optional<UpdateInfo> check(const std::string& server, std::string* error, const char* platform = nullptr);
// Ed25519 check of the signed update list (hex signature and public key).
bool verifySignature(const std::string& payload, const std::string& sigHex, const std::string& pubHex);

// Downloads and verifies the update into `destPath`.
bool download(const UpdateInfo& info, const std::string& destPath, std::string* error);

// Starts installing a downloaded update.
// Windows: swaps the running exe and starts the new one; the caller should quit.
// Android: opens the system installer (the user confirms).
bool install(const std::string& path, std::string* error);

// Windows: removes the exe left over from the last update. No-op elsewhere.
void cleanupAfterUpdate();

}  // namespace updater
}  // namespace pl
