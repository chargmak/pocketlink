// Battery-save sync against the PocketLink server (server/src/index.js).
// Works on save *contents*, so it is independent of how the core stores them.
#pragma once

#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace pl {

class SaveSync {
public:
    enum class Outcome {
        NotPaired,   // sync is off on this device
        UpToDate,    // nothing to do
        Downloaded,  // cloud copy was newer: `data` holds it, caller must apply it
        Uploaded,    // this device's copy was newer and is now in the cloud
        Conflict,    // both changed since the last sync: ask the user
        Offline,     // server unreachable; try again later
        Error,
    };
    struct Result {
        Outcome outcome = Outcome::Error;
        std::vector<uint8_t> data;   // for Downloaded
        std::string otherDevice;     // for Conflict: who changed the cloud copy
        std::string message;         // human readable
    };

    // `stateFile` is where the token and sync bookkeeping are stored (JSON).
    explicit SaveSync(std::string stateFile);

    bool paired() const;
    std::string server() const;
    std::string deviceName() const;
    void setDeviceName(const std::string& name);

    // Pairing. All blocking (call from a worker thread or accept a short wait).
    bool createAccount(const std::string& server, std::string* error);
    bool joinWithCode(const std::string& server, const std::string& code, std::string* error);
    std::string makePairingCode(std::string* error);  // empty on failure
    void unpair();

    // Called when a game starts, before it runs: decides which copy wins.
    Result syncOnLoad(const std::string& name, const std::vector<uint8_t>& local);
    // Called on exit / background / periodically: uploads local changes.
    Result push(const std::string& name, const std::vector<uint8_t>& local);
    // After a Conflict: the user picked one. keepLocal=false returns the cloud data to apply.
    Result resolve(const std::string& name, const std::vector<uint8_t>& local, bool keepLocal);

    // Cloud copy without changing sync bookkeeping (used to back it up before overwriting).
    bool fetch(const std::string& name, std::vector<uint8_t>* out);

    // Stable cloud name for a game, independent of the ROM's file name.
    static std::string cloudName(const std::string& title, uint32_t romCrc32);
    static bool isBlank(const std::vector<uint8_t>& data);

private:
    struct State {
        std::string server, token, device;
        std::map<std::string, std::string> base;  // cloud name -> sha256 at last sync
    };
    void load();
    void save() const;
    Result upload(const std::string& name, const std::vector<uint8_t>& local, const std::string& baseSha);
    Result download(const std::string& name, const std::string& sha);

    std::string file_;
    mutable std::mutex mu_;
    State st_;
};

const char* outcomeName(SaveSync::Outcome o);

}  // namespace pl
