// Checks the update client against a manifest served from a local folder:
//   update_test <server-url> <expected-sha256-file-name>
// The server must serve updates/manifest.json listing platform "test".
#include <cstdio>
#include <fstream>
#include <string>

#include "update/Updater.h"

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: update_test <server>\n");
        return 2;
    }
    std::string err;
    auto info = pl::updater::check(argv[1], &err, "test");
    if (!info) {
        std::fprintf(stderr, "FAIL: no update found (%s)\n", err.c_str());
        return 1;
    }
    std::printf("found %s (build %d) at %s\n", info->version.c_str(), info->build, info->url.c_str());
    if (pl::updater::check(argv[1], &err, "missing-platform")) {
        std::fprintf(stderr, "FAIL: update offered for an unknown platform\n");
        return 1;
    }
    if (!pl::updater::download(*info, "update_test.bin", &err)) {
        std::fprintf(stderr, "FAIL: download: %s\n", err.c_str());
        return 1;
    }
    pl::UpdateInfo bad = *info;
    bad.sha256[0] = bad.sha256[0] == '0' ? '1' : '0';
    if (pl::updater::download(bad, "update_test_bad.bin", &err)) {
        std::fprintf(stderr, "FAIL: corrupted download accepted\n");
        return 1;
    }
    std::printf("PASS\n");
    return 0;
}
