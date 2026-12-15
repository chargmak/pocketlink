#include "net/Http.h"

#include <algorithm>
#include <cctype>
#include <cstdio>

#if defined(_WIN32)
#include <windows.h>
#include <winhttp.h>
#elif defined(__ANDROID__)
#include <SDL3/SDL.h>
#include <jni.h>
#elif defined(PL_HAVE_CURL)
#include <curl/curl.h>
#else
#include <cstdlib>
#include <cstring>
#include "net/Stream.h"
#endif

namespace pl::net {

std::string urlEncode(const std::string& s) {
    static const char* hex = "0123456789ABCDEF";
    std::string out;
    for (unsigned char c : s) {
        if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
            out += static_cast<char>(c);
        } else {
            out += '%';
            out += hex[c >> 4];
            out += hex[c & 15];
        }
    }
    return out;
}

static std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return std::tolower(c); });
    return s;
}

#if defined(_WIN32)
// ---------------------------------------------------------------- WinHTTP
static std::wstring widen(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int) s.size(), nullptr, 0);
    std::wstring w(n, 0);
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int) s.size(), w.data(), n);
    return w;
}

static std::string narrow(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int) w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, 0);
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int) w.size(), s.data(), n, nullptr, nullptr);
    return s;
}

void initPlatform() {}

Response send(const Request& req) {
    Response res;
    std::wstring url = widen(req.url);
    URL_COMPONENTS uc{};
    uc.dwStructSize = sizeof(uc);
    wchar_t host[256], path[2048];
    uc.lpszHostName = host;
    uc.dwHostNameLength = 256;
    uc.lpszUrlPath = path;
    uc.dwUrlPathLength = 2048;
    if (!WinHttpCrackUrl(url.c_str(), 0, 0, &uc)) {
        res.error = "bad URL";
        return res;
    }
    HINTERNET session = WinHttpOpen(L"PocketLink/1", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                    WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session) {
        res.error = "WinHttpOpen failed";
        return res;
    }
    int ms = req.timeoutSeconds * 1000;
    WinHttpSetTimeouts(session, ms, ms, ms, ms);
    HINTERNET conn = WinHttpConnect(session, host, uc.nPort, 0);
    DWORD flags = uc.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0;
    HINTERNET h = conn ? WinHttpOpenRequest(conn, widen(req.method).c_str(), path, nullptr,
                                            WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags)
                       : nullptr;
    if (!h) {
        res.error = "connection failed";
    } else {
        std::wstring hdrs;
        for (const auto& [k, v] : req.headers) hdrs += widen(k + ": " + v + "\r\n");
        BOOL sent = WinHttpSendRequest(h, hdrs.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : hdrs.c_str(),
                                       (DWORD) -1, (LPVOID) (req.body.empty() ? nullptr : req.body.data()),
                                       (DWORD) req.body.size(), (DWORD) req.body.size(), 0);
        if (sent && WinHttpReceiveResponse(h, nullptr)) {
            DWORD status = 0, len = sizeof(status);
            WinHttpQueryHeaders(h, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                WINHTTP_HEADER_NAME_BY_INDEX, &status, &len, WINHTTP_NO_HEADER_INDEX);
            res.status = (int) status;
            DWORD size = 0;
            WinHttpQueryHeaders(h, WINHTTP_QUERY_RAW_HEADERS_CRLF, WINHTTP_HEADER_NAME_BY_INDEX, nullptr,
                                &size, WINHTTP_NO_HEADER_INDEX);
            if (size) {
                std::wstring raw(size / sizeof(wchar_t), 0);
                if (WinHttpQueryHeaders(h, WINHTTP_QUERY_RAW_HEADERS_CRLF, WINHTTP_HEADER_NAME_BY_INDEX,
                                        raw.data(), &size, WINHTTP_NO_HEADER_INDEX)) {
                    std::string all = narrow(raw);
                    size_t pos = 0;
                    while ((pos = all.find("\r\n", pos)) != std::string::npos) {
                        pos += 2;
                        size_t end = all.find("\r\n", pos);
                        std::string line = all.substr(pos, end - pos);
                        size_t colon = line.find(':');
                        if (colon != std::string::npos) {
                            std::string v = line.substr(colon + 1);
                            v.erase(0, v.find_first_not_of(' '));
                            res.headers[lower(line.substr(0, colon))] = v;
                        }
                    }
                }
            }
            for (;;) {
                DWORD avail = 0;
                if (!WinHttpQueryDataAvailable(h, &avail) || avail == 0) break;
                size_t old = res.body.size();
                res.body.resize(old + avail);
                DWORD read = 0;
                WinHttpReadData(h, res.body.data() + old, avail, &read);
                res.body.resize(old + read);
            }
        } else {
            res.error = "request failed (" + std::to_string(GetLastError()) + ")";
        }
        WinHttpCloseHandle(h);
    }
    if (conn) WinHttpCloseHandle(conn);
    WinHttpCloseHandle(session);
    return res;
}

#elif defined(__ANDROID__)
// ------------------------------------------- Android: MainActivity.httpRequest
static jclass gActivityClass = nullptr;
static jmethodID gHttpMethod = nullptr;

void initPlatform() {
    JNIEnv* env = static_cast<JNIEnv*>(SDL_GetAndroidJNIEnv());
    jobject activity = static_cast<jobject>(SDL_GetAndroidActivity());
    jclass cls = env->GetObjectClass(activity);
    gActivityClass = static_cast<jclass>(env->NewGlobalRef(cls));
    // static Object[] httpRequest(String method, String url, String[] headers, byte[] body, int timeout)
    //   -> { Integer status, byte[] body, String[] headerPairs, String error }
    gHttpMethod = env->GetStaticMethodID(
        gActivityClass, "httpRequest",
        "(Ljava/lang/String;Ljava/lang/String;[Ljava/lang/String;[BI)[Ljava/lang/Object;");
    env->DeleteLocalRef(cls);
    env->DeleteLocalRef(activity);
}

Response send(const Request& req) {
    Response res;
    if (!gHttpMethod) {
        res.error = "HTTP not initialised";
        return res;
    }
    JNIEnv* env = static_cast<JNIEnv*>(SDL_GetAndroidJNIEnv());  // attaches this thread if needed
    env->PushLocalFrame(32);
    jclass strCls = env->FindClass("java/lang/String");
    jobjectArray hdrs = env->NewObjectArray((jsize) req.headers.size() * 2, strCls, nullptr);
    jsize i = 0;
    for (const auto& [k, v] : req.headers) {
        env->SetObjectArrayElement(hdrs, i++, env->NewStringUTF(k.c_str()));
        env->SetObjectArrayElement(hdrs, i++, env->NewStringUTF(v.c_str()));
    }
    jbyteArray body = nullptr;
    if (!req.body.empty()) {
        body = env->NewByteArray((jsize) req.body.size());
        env->SetByteArrayRegion(body, 0, (jsize) req.body.size(), (const jbyte*) req.body.data());
    }
    auto out = (jobjectArray) env->CallStaticObjectMethod(
        gActivityClass, gHttpMethod, env->NewStringUTF(req.method.c_str()),
        env->NewStringUTF(req.url.c_str()), hdrs, body, (jint) req.timeoutSeconds);
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
        res.error = "Java exception";
    } else if (out) {
        jobject st = env->GetObjectArrayElement(out, 0);
        jclass intCls = env->FindClass("java/lang/Integer");
        res.status = env->CallIntMethod(st, env->GetMethodID(intCls, "intValue", "()I"));
        auto b = (jbyteArray) env->GetObjectArrayElement(out, 1);
        if (b) {
            jsize n = env->GetArrayLength(b);
            res.body.resize(n);
            env->GetByteArrayRegion(b, 0, n, (jbyte*) res.body.data());
        }
        auto hp = (jobjectArray) env->GetObjectArrayElement(out, 2);
        for (jsize j = 0; hp && j + 1 < env->GetArrayLength(hp); j += 2) {
            auto k = (jstring) env->GetObjectArrayElement(hp, j);
            auto v = (jstring) env->GetObjectArrayElement(hp, j + 1);
            const char* ks = env->GetStringUTFChars(k, nullptr);
            const char* vs = env->GetStringUTFChars(v, nullptr);
            res.headers[lower(ks)] = vs;
            env->ReleaseStringUTFChars(k, ks);
            env->ReleaseStringUTFChars(v, vs);
        }
        auto err = (jstring) env->GetObjectArrayElement(out, 3);
        if (err) {
            const char* es = env->GetStringUTFChars(err, nullptr);
            res.error = es;
            env->ReleaseStringUTFChars(err, es);
        }
    }
    env->PopLocalFrame(nullptr);
    return res;
}

#elif defined(PL_HAVE_CURL)
// ---------------------------------------------------------------- libcurl
void initPlatform() { curl_global_init(CURL_GLOBAL_DEFAULT); }

static size_t onBody(char* p, size_t s, size_t n, void* ud) {
    auto* out = static_cast<std::vector<uint8_t>*>(ud);
    out->insert(out->end(), p, p + s * n);
    return s * n;
}

static size_t onHeader(char* p, size_t s, size_t n, void* ud) {
    auto* out = static_cast<std::map<std::string, std::string>*>(ud);
    std::string line(p, s * n);
    size_t colon = line.find(':');
    if (colon != std::string::npos) {
        std::string v = line.substr(colon + 1);
        v.erase(0, v.find_first_not_of(' '));
        while (!v.empty() && (v.back() == '\r' || v.back() == '\n')) v.pop_back();
        (*out)[lower(line.substr(0, colon))] = v;
    }
    return s * n;
}

Response send(const Request& req) {
    Response res;
    CURL* c = curl_easy_init();
    if (!c) {
        res.error = "curl init failed";
        return res;
    }
    curl_slist* hdrs = nullptr;
    for (const auto& [k, v] : req.headers) hdrs = curl_slist_append(hdrs, (k + ": " + v).c_str());
    hdrs = curl_slist_append(hdrs, "Expect:");
    curl_easy_setopt(c, CURLOPT_URL, req.url.c_str());
    curl_easy_setopt(c, CURLOPT_CUSTOMREQUEST, req.method.c_str());
    curl_easy_setopt(c, CURLOPT_HTTPHEADER, hdrs);
    curl_easy_setopt(c, CURLOPT_TIMEOUT, (long) req.timeoutSeconds);
    curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(c, CURLOPT_USERAGENT, "PocketLink/1");
    if (!req.body.empty() || req.method == "PUT" || req.method == "POST") {
        curl_easy_setopt(c, CURLOPT_POSTFIELDS, req.body.data());
        curl_easy_setopt(c, CURLOPT_POSTFIELDSIZE, (long) req.body.size());
    }
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, onBody);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, &res.body);
    curl_easy_setopt(c, CURLOPT_HEADERFUNCTION, onHeader);
    curl_easy_setopt(c, CURLOPT_HEADERDATA, &res.headers);
    CURLcode rc = curl_easy_perform(c);
    if (rc == CURLE_OK) {
        long status = 0;
        curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &status);
        res.status = (int) status;
    } else {
        res.error = curl_easy_strerror(rc);
    }
    curl_slist_free_all(hdrs);
    curl_easy_cleanup(c);
    return res;
}

#else
// ------------------------------------------ Own sockets + mbedTLS (handhelds)
void initPlatform() {}

static Response sendOnce(const Request& req, std::string* redirect) {
    Response res;
    Url u;
    if (!parseUrl(req.url, &u)) {
        res.error = "bad address";
        return res;
    }
    Stream s;
    if (!s.connect(u.host, u.port, u.tls, &res.error, req.timeoutSeconds * 1000)) return res;
    std::string head = req.method + " " + u.path + " HTTP/1.1\r\nHost: " + u.hostHeader() +
                       "\r\nUser-Agent: PocketLink/1\r\nConnection: close\r\nAccept-Encoding: identity\r\n";
    for (const auto& [k, v] : req.headers) head += k + ": " + v + "\r\n";
    if (!req.body.empty() || req.method == "PUT" || req.method == "POST")
        head += "Content-Length: " + std::to_string(req.body.size()) + "\r\n";
    head += "\r\n";
    if (!s.writeAll(head.data(), head.size()) || (!req.body.empty() && !s.writeAll(req.body.data(), req.body.size()))) {
        res.error = "connection lost";
        return res;
    }
    // Read everything (Connection: close), then split head and body.
    std::vector<uint8_t> all;
    uint8_t buf[16384];
    for (;;) {
        size_t n = s.readSome(buf, sizeof buf);
        if (!n) break;
        all.insert(all.end(), buf, buf + n);
    }
    std::string text(all.begin(), all.end());
    size_t end = text.find("\r\n\r\n");
    if (end == std::string::npos || text.compare(0, 5, "HTTP/") != 0) {
        res.error = all.empty() ? "no reply from the server" : "bad reply from the server";
        return res;
    }
    size_t sp = text.find(' ');
    res.status = std::atoi(text.c_str() + sp + 1);
    size_t pos = text.find("\r\n") + 2;
    while (pos < end) {
        size_t eol = text.find("\r\n", pos);
        std::string line = text.substr(pos, eol - pos);
        size_t colon = line.find(':');
        if (colon != std::string::npos) {
            std::string v = line.substr(colon + 1);
            v.erase(0, v.find_first_not_of(' '));
            res.headers[lower(line.substr(0, colon))] = v;
        }
        pos = eol + 2;
    }
    std::vector<uint8_t> body(all.begin() + static_cast<long>(end + 4), all.end());
    if (lower(res.headers["transfer-encoding"]).find("chunked") != std::string::npos) {
        std::vector<uint8_t> out;
        size_t i = 0;
        while (i < body.size()) {
            size_t eol = i;
            while (eol + 1 < body.size() && !(body[eol] == '\r' && body[eol + 1] == '\n')) ++eol;
            size_t len = std::strtoul(std::string(body.begin() + static_cast<long>(i), body.begin() + static_cast<long>(eol)).c_str(), nullptr, 16);
            i = eol + 2;
            if (len == 0 || i + len > body.size()) break;
            out.insert(out.end(), body.begin() + static_cast<long>(i), body.begin() + static_cast<long>(i + len));
            i += len + 2;
        }
        body.swap(out);
    } else if (res.headers.count("content-length")) {
        size_t len = std::strtoul(res.headers["content-length"].c_str(), nullptr, 10);
        if (body.size() > len) body.resize(len);
    }
    res.body.swap(body);
    if (res.status >= 300 && res.status < 400 && res.headers.count("location")) *redirect = res.headers["location"];
    return res;
}

Response send(const Request& req) {
    Request r = req;
    for (int hops = 0;; ++hops) {
        std::string next;
        Response res = sendOnce(r, &next);
        if (next.empty() || hops >= 3) return res;
        if (next[0] == '/') {  // same server
            Url u;
            parseUrl(r.url, &u);
            next = (u.tls ? "https://" : "http://") + u.hostHeader() + next;
        }
        r.url = next;
        if (res.status == 303) {
            r.method = "GET";
            r.body.clear();
        }
    }
}
#endif

}  // namespace pl::net
