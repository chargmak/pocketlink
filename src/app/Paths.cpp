#include "app/Paths.h"

#include <SDL3/SDL.h>

namespace pl {

// Returns the folder with a trailing separator, so callers can append file names.
static std::string ensureDir(const std::string& path) {
    SDL_CreateDirectory(path.c_str());
    char sep = path.find('\\') != std::string::npos ? '\\' : '/';
    return path + sep;
}

AppPaths AppPaths::create() {
    AppPaths p;
    if (const char* dir = SDL_getenv("PL_DATA_DIR")) {  // handhelds: a folder on the SD card (launch.sh)
        std::string d = dir;
        if (!d.empty() && d.back() != '/' && d.back() != '\\') d += '/';
        SDL_CreateDirectory(d.c_str());
        p.data = d;
    } else if (const char* docs = SDL_GetUserFolder(SDL_FOLDER_DOCUMENTS); docs && SDL_strcmp(SDL_GetPlatform(), "iOS") == 0) {
        // iPhone: Documents shows up in the Files app, so players can add
        // games and copy saves there.
        p.data = docs;
        if (!p.data.empty() && p.data.back() != '/') p.data += '/';
    } else {
        char* pref = SDL_GetPrefPath("PocketLink", "PocketLink");
        p.data = pref ? pref : "./";
        SDL_free(pref);
    }
    p.saves = ensureDir(p.data + "saves");
    p.states = ensureDir(p.data + "states");
    p.roms = ensureDir(p.data + "roms");
    p.bios = ensureDir(p.data + "bios");
    p.settings = p.data + "settings.ini";
    return p;
}

bool fileExists(const std::string& path) {
    SDL_PathInfo info;
    return SDL_GetPathInfo(path.c_str(), &info) && info.type == SDL_PATHTYPE_FILE;
}

std::string fileName(const std::string& path) {
    size_t pos = path.find_last_of("/\\");
    return pos == std::string::npos ? path : path.substr(pos + 1);
}

}  // namespace pl

namespace pl {

std::string displayName(const std::string& in) {
    // Percent-decode (content URIs encode '/' and ':' inside the document id).
    std::string s;
    for (size_t i = 0; i < in.size(); ++i) {
        if (in[i] == '%' && i + 2 < in.size()) {
            s += static_cast<char>(std::stoi(in.substr(i + 1, 2), nullptr, 16));
            i += 2;
        } else {
            s += in[i];
        }
    }
    size_t pos = s.find_last_of("/\\:");
    return pos == std::string::npos ? s : s.substr(pos + 1);
}

}  // namespace pl
