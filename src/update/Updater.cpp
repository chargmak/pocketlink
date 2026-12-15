#include "update/Updater.h"

#include <cstdio>
#include <fstream>

#include <nlohmann/json.hpp>

#include "net/Http.h"
#include "sync/Sha256.h"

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
#else
    return "";
#endif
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
    net::Request req;
    req.url = base + "/updates/manifest.json";
    net::Response res = net::send(req);
    if (res.status == 0) return fail("offline (" + res.error + ")");
    if (res.status == 404) return std::nullopt;  // nothing published yet
    if (!res.ok()) return fail("server returned " + std::to_string(res.status));

    json m = json::parse(res.text(), nullptr, false);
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

#else
bool install(const std::string&, std::string* error) {
    if (error) *error = "updates aren't supported on this platform";
    return false;
}

void cleanupAfterUpdate() {}
#endif

}  // namespace pl::updater
