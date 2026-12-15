// End-to-end SaveSync test against a running server:
//   sync_test http://localhost:8787
#include "net/Http.h"
#include "sync/SaveSync.h"
#include "sync/Sha256.h"

#include <cstdio>
#include <filesystem>

using namespace pl;
using O = SaveSync::Outcome;

static int failures = 0;
#define CHECK(cond)                                                    \
    do {                                                               \
        if (!(cond)) {                                                 \
            std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #cond); \
            ++failures;                                                \
        }                                                              \
    } while (0)

int main(int argc, char** argv) {
    if (argc < 2) return 2;
    const std::string server = argv[1];
    net::initPlatform();

    CHECK(sha256Hex("abc", 3) == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    CHECK(sha256Hex("", 0) == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    CHECK(SaveSync::cloudName("POKEMON EMER", 0x1F1C08FB) == "POKEMON_EMER-1F1C08FB.sav");

    auto dir = std::filesystem::temp_directory_path() / "pl_sync_test";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    SaveSync pc((dir / "pc.json").string()), phone((dir / "phone.json").string());
    pc.setDeviceName("PC");
    phone.setDeviceName("Phone");

    std::string err;
    CHECK(pc.createAccount(server, &err));
    std::string code = pc.makePairingCode(&err);
    CHECK(code.size() == 6);
    CHECK(phone.joinWithCode(server, code, &err));

    const std::string game = "POKEMON_EMER-1F1C08FB.sav";
    std::vector<uint8_t> blank(1024, 0xFF), v1(1024, 1), v2(1024, 2), v3(1024, 3);

    // Fresh game everywhere: nothing to do.
    CHECK(pc.syncOnLoad(game, blank).outcome == O::UpToDate);
    // PC plays, exits: upload.
    CHECK(pc.push(game, v1).outcome == O::Uploaded);
    CHECK(pc.push(game, v1).outcome == O::UpToDate);
    // Phone opens the game with no save: gets PC's.
    auto r = phone.syncOnLoad(game, blank);
    CHECK(r.outcome == O::Downloaded);
    CHECK(r.data == v1);
    // Phone plays and pushes; PC opens again (unchanged locally): downloads.
    CHECK(phone.push(game, v2).outcome == O::Uploaded);
    r = pc.syncOnLoad(game, v1);
    CHECK(r.outcome == O::Downloaded && r.data == v2);
    // Both play offline from v2: phone pushes v3 first, PC's later push conflicts.
    CHECK(phone.push(game, v3).outcome == O::Uploaded);
    std::vector<uint8_t> pcPlay(1024, 9);
    r = pc.push(game, pcPlay);
    CHECK(r.outcome == O::Conflict && r.otherDevice == "Phone");
    CHECK(pc.syncOnLoad(game, pcPlay).outcome == O::Conflict);
    // User keeps the cloud copy on PC.
    r = pc.resolve(game, pcPlay, false);
    CHECK(r.outcome == O::Downloaded && r.data == v3);
    CHECK(pc.syncOnLoad(game, v3).outcome == O::UpToDate);
    // Or keeps the local copy: forced upload, phone then downloads it.
    CHECK(phone.resolve(game, pcPlay, true).outcome == O::Uploaded);
    r = pc.syncOnLoad(game, v3);
    CHECK(r.outcome == O::Downloaded && r.data == pcPlay);

    // Unreachable server -> Offline, never a crash.
    SaveSync offline((dir / "off.json").string());
    CHECK(!offline.createAccount("http://127.0.0.1:9", &err));

    std::printf(failures ? "FAILED (%d)\n" : "PASS\n", failures);
    return failures ? 1 : 0;
}
