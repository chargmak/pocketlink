#include "update/Updater.h"

#include <cstdio>
#include <fstream>

#include <nlohmann/json.hpp>

#include "monocypher-ed25519.h"

#include "net/Http.h"
#include "sync/Sha256.h"

#if defined(PL_BRICK)
#include <sys/stat.h>
#include <unistd.h>
#include <cstdio>
#include <fstream>
#endif
#if defined(_WIN32)
#include <windows.h>
#elif defined(__ANDROID__)
#include <SDL3/SDL.h>
#include <jni.h>
#endif

#ifndef PL_VERSION
#define PL_VERSION "0.0.0-dev"
#endif
#ifndef PL_BUILD
#define PL_BUILD 0
#endif

namespace pl::updater {

using json = nlohmann::json;

int currentBuild() { return PL_BUILD; }
const char* currentVersion() { return PL_VERSION; }

const char* platformKey() {
#if defined(_WIN32) && (defined(_M_ARM64) || defined(__aarch64__))
    return "windows-arm64";
#elif defined(_WIN32) && (defined(_M_X64) || defined(__x86_64__))
    return "windows-x64";
#elif defined(__ANDROID__)
    return "android";
#elif defined(PL_BRICK)
    return "trimui-brick";
#elif defined(__APPLE__) && defined(PL_IOS)
    return "ios";
#else
    return "";
#endif
}

static bool fromHex(const std::string& hex, uint8_t* out, size_t n) {
    if (hex.size() != n * 2) return false;
    for (size_t i = 0; i < n; ++i) {
        unsigned v = 0;
        if (std::sscanf(hex.c_str() + 2 * i, "%2x", &v) != 1) return false;
        out[i] = static_cast<uint8_t>(v);
    }
    return true;
}

bool verifySignature(const std::string& payload, const std::string& sigHex, const std::string& pubHex) {
    uint8_t sig[64], pub[32];
    if (!fromHex(sigHex, sig, 64) || !fromHex(pubHex, pub, 32)) return false;
    return crypto_ed25519_check(sig, pub, reinterpret_cast<const uint8_t*>(payload.data()), payload.size()) == 0;
}

static std::string trimSlash(std::string s) {
    while (!s.empty() && s.back() == '/') s.pop_back();
    return s;
}

std::optional<UpdateInfo> check(const std::string& server, std::string* error, const char* platform) {
    auto fail = [&](std::string msg) -> std::optional<UpdateInfo> {
        if (error) *error = std::move(msg);
        return std::nullopt;
    };
    if (error) error->clear();
    if (server.empty()) return fail("no server set");
    const std::string base = trimSlash(server);
    const std::string pubHex = PL_UPDATE_PUBKEY;
    const bool signedOnly = pubHex.size() == 64;
    net::Request req;
    // Release builds only trust the signed list: {"payload": "<manifest JSON>", "sig": "<hex>"}.
    req.url = base + (signedOnly ? "/updates/manifest.signed.json" : "/updates/manifest.json");
    net::Response res = net::send(req);
    if (res.status == 0) return fail("offline (" + res.error + ")");
    if (res.status == 404) return std::nullopt;  // nothing published yet
    if (!res.ok()) return fail("server returned " + std::to_string(res.status));

    std::string text = res.text();
    if (signedOnly) {
        json env = json::parse(text, nullptr, false);
        if (env.is_discarded() || !env.is_object()) return fail("bad update list");
        std::string payload = env.value("payload", "");
        if (!verifySignature(payload, env.value("sig", ""), pubHex)) {
            return fail("the update list isn't signed by PocketLink; not updating");
        }
        text = payload;
    }
    json m = json::parse(text, nullptr, false);
    if (m.is_discarded() || !m.is_object()) return fail("bad update list");
    const char* key = platform ? platform : platformKey();
    if (!*key) return std::nullopt;
    const json files = m.value("files", json::object());
    if (!files.contains(key)) return std::nullopt;
    const json& f = files[key];

    UpdateInfo info;
    info.build = m.value("build", 0);
    info.version = m.value("version", "");
    info.notes = m.value("notes", "");
    info.url = f.value("url", "");
    info.sha256 = f.value("sha256", "");
    info.size = f.value("size", size_t(0));
    if (info.url.empty() || info.sha256.size() != 64) return fail("bad update list");
    if (info.url.rfind("http", 0) != 0) info.url = base + (info.url[0] == '/' ? "" : "/") + info.url;
    if (info.build <= currentBuild()) return std::nullopt;
    return info;
}

bool download(const UpdateInfo& info, const std::string& destPath, std::string* error) {
    net::Request req;
    req.url = info.url;
    req.timeoutSeconds = 300;
    net::Response res = net::send(req);
    if (res.status == 0) { if (error) *error = "download failed (" + res.error + ")"; return false; }
    if (!res.ok()) { if (error) *error = "download failed (" + std::to_string(res.status) + ")"; return false; }
    if ((info.size && res.body.size() != info.size) ||
        sha256Hex(res.body.data(), res.body.size()) != info.sha256) {
        if (error) *error = "download was corrupted, try again";
        return false;
    }
    std::ofstream out(destPath, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(res.body.data()), std::streamsize(res.body.size()));
    out.close();
    if (!out) { if (error) *error = "can't write " + destPath; return false; }
    return true;
}

#if defined(_WIN32)
static std::wstring widen(const std::string& s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    std::wstring w(n > 0 ? n - 1 : 0, L'\0');
    if (n > 1) MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, w.data(), n);
    return w;
}

static std::wstring selfPath() {
    std::wstring p(32768, L'\0');
    DWORD n = GetModuleFileNameW(nullptr, p.data(), DWORD(p.size()));
    p.resize(n);
    return p;
}

static std::string lastError() { return "Windows error " + std::to_string(GetLastError()); }

bool install(const std::string& path, std::string* error) {
    const std::wstring exe = selfPath();
    const std::wstring old = exe + L".old";
    DeleteFileW(old.c_str());
    // A running exe can be renamed but not overwritten.
    if (!MoveFileExW(exe.c_str(), old.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        if (error) *error = "can't replace the app (" + lastError() + ")";
        return false;
    }
    if (!MoveFileExW(widen(path).c_str(), exe.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_COPY_ALLOWED)) {
        std::string e = lastError();
        MoveFileExW(old.c_str(), exe.c_str(), MOVEFILE_REPLACE_EXISTING);  // roll back
        if (error) *error = "can't install the update (" + e + ")";
        return false;
    }
    std::wstring cmd = L"\"" + exe + L"\"";
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
        if (error) *error = "updated, but couldn't restart: please reopen PocketLink";
        return true;  // the new exe is in place
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
}

void cleanupAfterUpdate() {
    DeleteFileW((selfPath() + L".old").c_str());
}

#elif defined(__ANDROID__)
bool install(const std::string& path, std::string* error) {
    JNIEnv* env = static_cast<JNIEnv*>(SDL_GetAndroidJNIEnv());
    jobject activity = static_cast<jobject>(SDL_GetAndroidActivity());
    jclass cls = env->GetObjectClass(activity);
    // String installApk(String path): null on success, otherwise a message.
    jmethodID m = env->GetMethodID(cls, "installApk", "(Ljava/lang/String;)Ljava/lang/String;");
    bool ok = false;
    if (m) {
        jstring jpath = env->NewStringUTF(path.c_str());
        auto msg = static_cast<jstring>(env->CallObjectMethod(activity, m, jpath));
        if (env->ExceptionCheck()) {
            env->ExceptionClear();
            if (error) *error = "installer failed to start";
        } else if (msg) {
            const char* c = env->GetStringUTFChars(msg, nullptr);
            if (error) *error = c;
            env->ReleaseStringUTFChars(msg, c);
            env->DeleteLocalRef(msg);
        } else {
            ok = true;
        }
        env->DeleteLocalRef(jpath);
    } else {
        env->ExceptionClear();
        if (error) *error = "installer not available";
    }
    env->DeleteLocalRef(cls);
    env->DeleteLocalRef(activity);
    return ok;
}

void cleanupAfterUpdate() {}

#elif defined(PL_BRICK)
// The app is one file in its folder on the SD card: put the new one in its
// place (Linux lets a running program be replaced) and let launch.sh start it
// again (exit code 42).
bool install(const std::string& path, std::string* error) {
    char self[4096];
    ssize_t n = readlink("/proc/self/exe", self, sizeof self - 1);
    if (n <= 0) {
        if (error) *error = "can't find the app";
        return false;
    }
    self[n] = 0;
    std::string next = std::string(self) + ".new";
    // Copy next to the app first (the download may be on another drive), then swap.
    std::ifstream in(path, std::ios::binary);
    std::ofstream out(next, std::ios::binary | std::ios::trunc);
    out << in.rdbuf();
    out.close();
    if (!in || !out) {
        if (error) *error = "can't write the update to the SD card";
        std::remove(next.c_str());
        return false;
    }
    chmod(next.c_str(), 0755);
    if (std::rename(next.c_str(), self) != 0) {
        if (error) *error = "can't replace the app";
        std::remove(next.c_str());
        return false;
    }
    sync();  // SD cards: make sure it's really written before anyone powers off
    std::remove(path.c_str());
    return true;
}

void cleanupAfterUpdate() {}

#else
bool install(const std::string&, std::string* error) {
    if (error) *error = "updates aren't supported on this platform";
    return false;
}

void cleanupAfterUpdate() {}
#endif

}  // namespace pl::updater
