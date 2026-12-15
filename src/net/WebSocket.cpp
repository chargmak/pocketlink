#include "net/WebSocket.h"

#include <atomic>
#include <cstring>
#include <deque>
#include <mutex>
#include <random>
#include <thread>

#if defined(_WIN32)
#include <windows.h>
#include <winhttp.h>
#elif defined(__ANDROID__)
#include <SDL3/SDL.h>
#include <jni.h>
#else
#include <netdb.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace pl::net {

namespace {

// Thread-safe inbox shared by all backends.
class Inbox {
public:
    void push(WebSocket::Message m) {
        std::lock_guard<std::mutex> l(mu_);
        q_.push_back(std::move(m));
    }
    bool pop(WebSocket::Message* out) {
        std::lock_guard<std::mutex> l(mu_);
        if (q_.empty()) return false;
        *out = std::move(q_.front());
        q_.pop_front();
        return true;
    }
    void setError(std::string e) {
        std::lock_guard<std::mutex> l(mu_);
        if (error_.empty()) error_ = std::move(e);
    }
    std::string error() const {
        std::lock_guard<std::mutex> l(mu_);
        return error_;
    }

private:
    mutable std::mutex mu_;
    std::deque<WebSocket::Message> q_;
    std::string error_;
};

}  // namespace

#if defined(_WIN32)
// ------------------------------------------------------------------ WinHTTP
static std::wstring widen(const std::string& s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    std::wstring w(n > 0 ? n - 1 : 0, L'\0');
    if (n > 1) MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, w.data(), n);
    return w;
}

class WinWebSocket : public WebSocket {
public:
    ~WinWebSocket() override { close(); }

    bool connect(const std::string& url, std::string* error) override {
        auto fail = [&](const char* what) {
            if (error) *error = std::string(what) + " (error " + std::to_string(GetLastError()) + ")";
            close();
            return false;
        };
        std::string u = url;
        if (u.rfind("wss://", 0) == 0) u = "https://" + u.substr(6);
        else if (u.rfind("ws://", 0) == 0) u = "http://" + u.substr(5);
        std::wstring wurl = widen(u);
        URL_COMPONENTS uc{};
        uc.dwStructSize = sizeof(uc);
        wchar_t host[256], path[2048];
        uc.lpszHostName = host;
        uc.dwHostNameLength = 256;
        uc.lpszUrlPath = path;
        uc.dwUrlPathLength = 2048;
        wchar_t extra[2048];
        uc.lpszExtraInfo = extra;
        uc.dwExtraInfoLength = 2048;
        if (!WinHttpCrackUrl(wurl.c_str(), 0, 0, &uc)) return fail("bad address");
        std::wstring fullPath = std::wstring(path, uc.dwUrlPathLength) + std::wstring(extra, uc.dwExtraInfoLength);

        session_ = WinHttpOpen(L"PocketLink/1", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME,
                               WINHTTP_NO_PROXY_BYPASS, 0);
        if (!session_) return fail("can't start networking");
        WinHttpSetTimeouts(session_, 10000, 10000, 10000, 0);
        conn_ = WinHttpConnect(session_, std::wstring(host, uc.dwHostNameLength).c_str(), uc.nPort, 0);
        if (!conn_) return fail("can't reach the server");
        HINTERNET req = WinHttpOpenRequest(conn_, L"GET", fullPath.c_str(), nullptr, WINHTTP_NO_REFERER,
                                           WINHTTP_DEFAULT_ACCEPT_TYPES,
                                           uc.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0);
        if (!req) return fail("can't reach the server");
        WinHttpSetOption(req, WINHTTP_OPTION_UPGRADE_TO_WEB_SOCKET, nullptr, 0);
        if (!WinHttpSendRequest(req, WINHTTP_NO_ADDITIONAL_HEADERS, 0, nullptr, 0, 0, 0) ||
            !WinHttpReceiveResponse(req, nullptr)) {
            WinHttpCloseHandle(req);
            return fail("can't reach the server");
        }
        DWORD status = 0, len = sizeof(status);
        WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr, &status, &len,
                            nullptr);
        if (status != 101) {
            WinHttpCloseHandle(req);
            if (error) *error = "server refused the connection (" + std::to_string(status) + ")";
            close();
            return false;
        }
        ws_ = WinHttpWebSocketCompleteUpgrade(req, 0);
        WinHttpCloseHandle(req);
        if (!ws_) return fail("connection upgrade failed");
        open_ = true;
        reader_ = std::thread([this] { readLoop(); });
        return true;
    }

    bool send(const void* data, size_t size, bool binary) override {
        if (!open_) return false;
        std::lock_guard<std::mutex> l(sendMu_);
        DWORD r = WinHttpWebSocketSend(ws_,
                                       binary ? WINHTTP_WEB_SOCKET_BINARY_MESSAGE_BUFFER_TYPE
                                              : WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE,
                                       const_cast<void*>(data), static_cast<DWORD>(size));
        if (r != NO_ERROR) {
            inbox_.setError("connection lost");
            open_ = false;
            return false;
        }
        return true;
    }

    bool poll(Message* out) override { return inbox_.pop(out); }
    bool isOpen() const override { return open_; }
    std::string error() const override { return inbox_.error(); }

    void close() override {
        if (ws_) {
            if (open_) WinHttpWebSocketClose(ws_, WINHTTP_WEB_SOCKET_SUCCESS_CLOSE_STATUS, nullptr, 0);
            open_ = false;
            WinHttpCloseHandle(ws_);  // unblocks the reader
        }
        if (reader_.joinable()) reader_.join();
        ws_ = nullptr;
        if (conn_) WinHttpCloseHandle(conn_);
        if (session_) WinHttpCloseHandle(session_);
        conn_ = session_ = nullptr;
    }

private:
    void readLoop() {
        std::vector<uint8_t> msg;
        std::vector<uint8_t> buf(64 * 1024);
        while (open_) {
            DWORD got = 0;
            WINHTTP_WEB_SOCKET_BUFFER_TYPE type;
            DWORD r = WinHttpWebSocketReceive(ws_, buf.data(), static_cast<DWORD>(buf.size()), &got, &type);
            if (r != NO_ERROR || type == WINHTTP_WEB_SOCKET_CLOSE_BUFFER_TYPE) {
                inbox_.setError(r == NO_ERROR ? "the room closed" : "connection lost");
                open_ = false;
                break;
            }
            msg.insert(msg.end(), buf.begin(), buf.begin() + got);
            if (type == WINHTTP_WEB_SOCKET_BINARY_MESSAGE_BUFFER_TYPE ||
                type == WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE) {
                inbox_.push({type == WINHTTP_WEB_SOCKET_BINARY_MESSAGE_BUFFER_TYPE, std::move(msg)});
                msg.clear();
            }
        }
    }

    HINTERNET session_ = nullptr, conn_ = nullptr, ws_ = nullptr;
    std::atomic<bool> open_{false};
    std::thread reader_;
    std::mutex sendMu_;
    Inbox inbox_;
};

std::unique_ptr<WebSocket> WebSocket::create() { return std::make_unique<WinWebSocket>(); }
void initWebSocketPlatform() {}

#elif defined(__ANDROID__)
// ------------------------------------------------- Android: app.pocketlink.LinkSocket
static jclass gSocketClass = nullptr;

void initWebSocketPlatform() {
    JNIEnv* env = static_cast<JNIEnv*>(SDL_GetAndroidJNIEnv());
    jclass c = env->FindClass("app/pocketlink/LinkSocket");
    if (c) {
        gSocketClass = static_cast<jclass>(env->NewGlobalRef(c));
        env->DeleteLocalRef(c);
    } else {
        env->ExceptionClear();
    }
}

static std::string jstr(JNIEnv* env, jstring s) {
    if (!s) return {};
    const char* c = env->GetStringUTFChars(s, nullptr);
    std::string out = c;
    env->ReleaseStringUTFChars(s, c);
    return out;
}

class AndroidWebSocket : public WebSocket {
public:
    ~AndroidWebSocket() override {
        close();
        if (obj_) static_cast<JNIEnv*>(SDL_GetAndroidJNIEnv())->DeleteGlobalRef(obj_);
    }

    bool connect(const std::string& url, std::string* error) override {
        JNIEnv* env = static_cast<JNIEnv*>(SDL_GetAndroidJNIEnv());
        if (!gSocketClass) {
            if (error) *error = "networking not available";
            return false;
        }
        jmethodID ctor = env->GetMethodID(gSocketClass, "<init>", "()V");
        jobject o = env->NewObject(gSocketClass, ctor);
        obj_ = env->NewGlobalRef(o);
        env->DeleteLocalRef(o);
        mConnect_ = env->GetMethodID(gSocketClass, "connect", "(Ljava/lang/String;)Ljava/lang/String;");
        mSend_ = env->GetMethodID(gSocketClass, "send", "([BZ)Z");
        mPoll_ = env->GetMethodID(gSocketClass, "poll", "()[B");
        mIsOpen_ = env->GetMethodID(gSocketClass, "isOpen", "()Z");
        mError_ = env->GetMethodID(gSocketClass, "error", "()Ljava/lang/String;");
        mClose_ = env->GetMethodID(gSocketClass, "close", "()V");
        jstring jurl = env->NewStringUTF(url.c_str());
        auto err = static_cast<jstring>(env->CallObjectMethod(obj_, mConnect_, jurl));
        env->DeleteLocalRef(jurl);
        if (env->ExceptionCheck()) {
            env->ExceptionClear();
            if (error) *error = "connection failed";
            return false;
        }
        if (err) {
            if (error) *error = jstr(env, err);
            env->DeleteLocalRef(err);
            return false;
        }
        return true;
    }

    bool send(const void* data, size_t size, bool binary) override {
        if (!obj_) return false;
        JNIEnv* env = static_cast<JNIEnv*>(SDL_GetAndroidJNIEnv());
        jbyteArray arr = env->NewByteArray(static_cast<jsize>(size));
        env->SetByteArrayRegion(arr, 0, static_cast<jsize>(size), static_cast<const jbyte*>(data));
        jboolean ok = env->CallBooleanMethod(obj_, mSend_, arr, binary ? JNI_TRUE : JNI_FALSE);
        env->DeleteLocalRef(arr);
        if (env->ExceptionCheck()) {
            env->ExceptionClear();
            return false;
        }
        return ok;
    }

    // Java returns the message with a leading byte: 1 = binary, 0 = text.
    bool poll(Message* out) override {
        if (!obj_) return false;
        JNIEnv* env = static_cast<JNIEnv*>(SDL_GetAndroidJNIEnv());
        auto arr = static_cast<jbyteArray>(env->CallObjectMethod(obj_, mPoll_));
        if (!arr) return false;
        jsize n = env->GetArrayLength(arr);
        std::vector<uint8_t> all(static_cast<size_t>(n));
        env->GetByteArrayRegion(arr, 0, n, reinterpret_cast<jbyte*>(all.data()));
        env->DeleteLocalRef(arr);
        if (all.empty()) return false;
        out->binary = all[0] == 1;
        out->data.assign(all.begin() + 1, all.end());
        return true;
    }

    bool isOpen() const override {
        if (!obj_) return false;
        JNIEnv* env = static_cast<JNIEnv*>(SDL_GetAndroidJNIEnv());
        return env->CallBooleanMethod(obj_, mIsOpen_);
    }

    std::string error() const override {
        if (!obj_) return {};
        JNIEnv* env = static_cast<JNIEnv*>(SDL_GetAndroidJNIEnv());
        auto s = static_cast<jstring>(env->CallObjectMethod(obj_, mError_));
        std::string e = jstr(env, s);
        if (s) env->DeleteLocalRef(s);
        return e;
    }

    void close() override {
        if (!obj_) return;
        JNIEnv* env = static_cast<JNIEnv*>(SDL_GetAndroidJNIEnv());
        env->CallVoidMethod(obj_, mClose_);
        if (env->ExceptionCheck()) env->ExceptionClear();
    }

private:
    jobject obj_ = nullptr;
    jmethodID mConnect_{}, mSend_{}, mPoll_{}, mIsOpen_{}, mError_{}, mClose_{};
};

std::unique_ptr<WebSocket> WebSocket::create() { return std::make_unique<AndroidWebSocket>(); }

#else
// --------------------------------------------------- POSIX sockets (ws:// only)
class PosixWebSocket : public WebSocket {
public:
    ~PosixWebSocket() override { close(); }

    bool connect(const std::string& url, std::string* error) override {
        auto fail = [&](const std::string& msg) {
            if (error) *error = msg;
            if (fd_ >= 0) ::close(fd_);
            fd_ = -1;
            return false;
        };
        if (url.rfind("ws://", 0) != 0) return fail("only ws:// is supported in this build");
        std::string rest = url.substr(5);
        size_t slash = rest.find('/');
        std::string hostport = rest.substr(0, slash);
        std::string path = slash == std::string::npos ? "/" : rest.substr(slash);
        std::string host = hostport, port = "80";
        if (size_t c = hostport.find(':'); c != std::string::npos) {
            host = hostport.substr(0, c);
            port = hostport.substr(c + 1);
        }
        addrinfo hints{}, *res = nullptr;
        hints.ai_socktype = SOCK_STREAM;
        if (getaddrinfo(host.c_str(), port.c_str(), &hints, &res) != 0 || !res) return fail("can't find the server");
        for (addrinfo* a = res; a; a = a->ai_next) {
            fd_ = socket(a->ai_family, a->ai_socktype, a->ai_protocol);
            if (fd_ < 0) continue;
            if (::connect(fd_, a->ai_addr, a->ai_addrlen) == 0) break;
            ::close(fd_);
            fd_ = -1;
        }
        freeaddrinfo(res);
        if (fd_ < 0) return fail("can't reach the server");
        std::string req = "GET " + path + " HTTP/1.1\r\nHost: " + hostport +
                          "\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                          "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\nSec-WebSocket-Version: 13\r\n\r\n";
        if (!writeAll(req.data(), req.size())) return fail("can't reach the server");
        std::string head;
        char ch;
        while (head.find("\r\n\r\n") == std::string::npos) {
            if (::recv(fd_, &ch, 1, 0) != 1) return fail("server closed the connection");
            head += ch;
        }
        if (head.find(" 101 ") == std::string::npos) return fail("server refused the connection");
        open_ = true;
        reader_ = std::thread([this] { readLoop(); });
        return true;
    }

    bool send(const void* data, size_t size, bool binary) override {
        if (!open_) return false;
        std::lock_guard<std::mutex> l(sendMu_);
        std::vector<uint8_t> f;
        f.push_back(0x80 | (binary ? 2 : 1));
        if (size < 126) {
            f.push_back(0x80 | static_cast<uint8_t>(size));
        } else if (size < 65536) {
            f.push_back(0x80 | 126);
            f.push_back(static_cast<uint8_t>(size >> 8));
            f.push_back(static_cast<uint8_t>(size));
        } else {
            f.push_back(0x80 | 127);
            for (int i = 7; i >= 0; --i) f.push_back(static_cast<uint8_t>(uint64_t(size) >> (i * 8)));
        }
        uint8_t mask[4];
        for (auto& m : mask) m = static_cast<uint8_t>(rng_());
        f.insert(f.end(), mask, mask + 4);
        const uint8_t* d = static_cast<const uint8_t*>(data);
        for (size_t i = 0; i < size; ++i) f.push_back(d[i] ^ mask[i & 3]);
        if (!writeAll(f.data(), f.size())) {
            inbox_.setError("connection lost");
            open_ = false;
            return false;
        }
        return true;
    }

    bool poll(Message* out) override { return inbox_.pop(out); }
    bool isOpen() const override { return open_; }
    std::string error() const override { return inbox_.error(); }

    void close() override {
        if (fd_ >= 0) {
            open_ = false;
            ::shutdown(fd_, SHUT_RDWR);
        }
        if (reader_.joinable()) reader_.join();
        if (fd_ >= 0) ::close(fd_);
        fd_ = -1;
    }

private:
    bool writeAll(const void* p, size_t n) {
        const char* c = static_cast<const char*>(p);
        while (n) {
            ssize_t w = ::send(fd_, c, n, MSG_NOSIGNAL);
            if (w <= 0) return false;
            c += w;
            n -= static_cast<size_t>(w);
        }
        return true;
    }
    bool readAll(void* p, size_t n) {
        char* c = static_cast<char*>(p);
        while (n) {
            ssize_t r = ::recv(fd_, c, n, 0);
            if (r <= 0) return false;
            c += r;
            n -= static_cast<size_t>(r);
        }
        return true;
    }
    void readLoop() {
        std::vector<uint8_t> msg;
        bool msgBinary = true;
        while (open_) {
            uint8_t h[2];
            if (!readAll(h, 2)) break;
            uint64_t len = h[1] & 0x7F;
            if (len == 126) {
                uint8_t e[2];
                if (!readAll(e, 2)) break;
                len = (e[0] << 8) | e[1];
            } else if (len == 127) {
                uint8_t e[8];
                if (!readAll(e, 8)) break;
                len = 0;
                for (uint8_t b : e) len = (len << 8) | b;
            }
            std::vector<uint8_t> payload(static_cast<size_t>(len));
            if (len && !readAll(payload.data(), payload.size())) break;
            int op = h[0] & 0x0F;
            if (op == 8) {
                inbox_.setError("the room closed");
                break;
            }
            if (op == 9) {  // ping -> pong
                std::lock_guard<std::mutex> l(sendMu_);
                uint8_t pong[6] = {0x8A, 0x80, 0, 0, 0, 0};
                writeAll(pong, 6);
                continue;
            }
            if (op == 1 || op == 2) {
                msgBinary = op == 2;
                msg = std::move(payload);
            } else if (op == 0) {
                msg.insert(msg.end(), payload.begin(), payload.end());
            } else {
                continue;
            }
            if (h[0] & 0x80) {
                inbox_.push({msgBinary, std::move(msg)});
                msg.clear();
            }
        }
        inbox_.setError("connection lost");
        open_ = false;
    }

    int fd_ = -1;
    std::atomic<bool> open_{false};
    std::thread reader_;
    std::mutex sendMu_;
    std::mt19937 rng_{std::random_device{}()};
    Inbox inbox_;
};

std::unique_ptr<WebSocket> WebSocket::create() { return std::make_unique<PosixWebSocket>(); }
void initWebSocketPlatform() {}
#endif

}  // namespace pl::net
