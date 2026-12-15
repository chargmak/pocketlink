#include "app/Paths.h"

#include <SDL3/SDL.h>

namespace pl {

static std::string ensureDir(const std::string& path) {
    SDL_CreateDirectory(path.c_str());
    return path;
}

AppPaths AppPaths::create() {
    AppPaths p;
    char* pref = SDL_GetPrefPath("PocketLink", "PocketLink");
    p.data = pref ? pref : "./";
    SDL_free(pref);
    p.saves = ensureDir(p.data + "saves");
    p.states = ensureDir(p.data + "states");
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
