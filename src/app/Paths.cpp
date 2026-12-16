#include "app/Paths.h"

#include <SDL3/SDL.h>

#include <cctype>
#include <cstring>

#if defined(__ANDROID__)
#include <jni.h>
#endif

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

namespace pl {

std::string contentDisplayName(const std::string& uri) {
#if defined(__ANDROID__)
    JNIEnv* env = static_cast<JNIEnv*>(SDL_GetAndroidJNIEnv());
    jobject activity = static_cast<jobject>(SDL_GetAndroidActivity());
    if (!env || !activity) return {};
    std::string out;
    jclass cls = env->GetObjectClass(activity);
    jmethodID m = env->GetStaticMethodID(cls, "displayName", "(Ljava/lang/String;)Ljava/lang/String;");
    if (m) {
        jstring juri = env->NewStringUTF(uri.c_str());
        auto r = static_cast<jstring>(env->CallStaticObjectMethod(cls, m, juri));
        if (env->ExceptionCheck()) env->ExceptionClear();
        if (r) {
            const char* c = env->GetStringUTFChars(r, nullptr);
            out = c;
            env->ReleaseStringUTFChars(r, c);
            env->DeleteLocalRef(r);
        }
        env->DeleteLocalRef(juri);
    } else if (env->ExceptionCheck()) {
        env->ExceptionClear();
    }
    env->DeleteLocalRef(cls);
    env->DeleteLocalRef(activity);
    return out;
#else
    (void)uri;
    return {};
#endif
}

bool hasRomExtension(const std::string& name) {
    size_t dot = name.find_last_of('.');
    if (dot == std::string::npos) return false;
    std::string e = name.substr(dot);
    for (auto& c : e) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return e == ".gb" || e == ".gbc" || e == ".gba" || e == ".sgb" || e == ".zip" || e == ".7z";
}

std::string romHeaderTitle(const unsigned char* d, size_t size, std::string* ext) {
    auto clean = [](const unsigned char* p, size_t n) {
        std::string t;
        for (size_t i = 0; i < n && p[i]; ++i)
            if (p[i] >= 0x20 && p[i] < 0x7F) t += static_cast<char>(p[i]);
        while (!t.empty() && t.back() == ' ') t.pop_back();
        return t;
    };
    // GBA: fixed byte 0x96 at 0xB2, title at 0xA0 (12 characters).
    if (size >= 0xC0 && d[0xB2] == 0x96) {
        if (ext) *ext = ".gba";
        return clean(d + 0xA0, 12);
    }
    // Game Boy: Nintendo logo starts CE ED 66 66 at 0x104, title at 0x134.
    static const unsigned char logo[] = {0xCE, 0xED, 0x66, 0x66};
    if (size >= 0x150 && std::memcmp(d + 0x104, logo, 4) == 0) {
        const bool color = d[0x143] == 0x80 || d[0x143] == 0xC0;
        if (ext) *ext = color ? ".gbc" : ".gb";
        return clean(d + 0x134, color ? 15 : 16);
    }
    return {};
}

}  // namespace pl
