#include "net/WebSocket.h"

#include <atomic>
#include <cstring>
#include <deque>
#include <mutex>
#include <random>
#include <thread>

#if defined(__ANDROID__)
#include <SDL3/SDL.h>
#include <jni.h>
#else
#include <algorithm>
#include "net/Stream.h"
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

#if defined(__ANDROID__)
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
// ------------------------------------- Own sockets + mbedTLS (Windows, Linux)
// One I/O thread both reads and writes (a TLS connection can't be shared
// between threads), woken up when there's something to send.
class StreamWebSocket : public WebSocket {
public:
    ~StreamWebSocket() override { close(); }

    bool connect(const std::string& url, std::string* error) override {
        Url u;
        if (!parseUrl(url, &u)) {
            if (error) *error = "bad server address";
            return false;
        }
        if (!stream_.connect(u.host, u.port, u.tls, error)) return false;
        uint8_t keyBytes[16];
        for (auto& b : keyBytes) b = static_cast<uint8_t>(rng_());
        std::string req = "GET " + u.path + " HTTP/1.1\r\nHost: " + u.hostHeader() +
                          "\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Key: " + base64(keyBytes, 16) +
                          "\r\nSec-WebSocket-Version: 13\r\nUser-Agent: PocketLink/" PL_VERSION "\r\n\r\n";
        auto fail = [&](const char* msg) {
            if (error) *error = msg;
            stream_.close();
            return false;
        };
        if (!stream_.writeAll(req.data(), req.size())) return fail("can't reach the server");
        // Read the reply head; anything after it is already WebSocket data.
        std::string head;
        char buf[1024];
        size_t end;
        while ((end = head.find("\r\n\r\n")) == std::string::npos) {
            size_t n = stream_.readSome(buf, sizeof buf);
            if (!n) return fail("server closed the connection");
            head.append(buf, n);
            if (head.size() > 65536) return fail("server sent a bad reply");
        }
        if (head.compare(0, 12, "HTTP/1.1 101") != 0) return fail("server refused the connection");
        rx_.assign(head.begin() + static_cast<long>(end + 4), head.end());
        stream_.setNonBlocking(true);
        open_ = true;
        io_ = std::thread([this] { ioLoop(); });
        return true;
    }

    bool send(const void* data, size_t size, bool binary) override {
        if (!open_) return false;
        std::vector<uint8_t> f;
        f.reserve(size + 14);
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
        std::lock_guard<std::mutex> l(outMu_);
        uint8_t mask[4];
        for (auto& m : mask) m = static_cast<uint8_t>(rng_());
        f.insert(f.end(), mask, mask + 4);
        const uint8_t* d = static_cast<const uint8_t*>(data);
        for (size_t i = 0; i < size; ++i) f.push_back(d[i] ^ mask[i & 3]);
        out_.insert(out_.end(), f.begin(), f.end());
        stream_.wake();
        return true;
    }

    bool poll(Message* out) override { return inbox_.pop(out); }
    bool isOpen() const override { return open_; }
    std::string error() const override { return inbox_.error(); }

    void close() override {
        stop_ = true;
        stream_.wake();
        if (io_.joinable()) io_.join();
        open_ = false;
        stream_.close();
    }

private:
    static std::string base64(const uint8_t* p, size_t n) {
        static const char* t = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        std::string s;
        for (size_t i = 0; i < n; i += 3) {
            uint32_t v = p[i] << 16 | (i + 1 < n ? p[i + 1] << 8 : 0) | (i + 2 < n ? p[i + 2] : 0);
            s += t[v >> 18 & 63];
            s += t[v >> 12 & 63];
            s += i + 1 < n ? t[v >> 6 & 63] : '=';
            s += i + 2 < n ? t[v & 63] : '=';
        }
        return s;
    }

    void queueRaw(const uint8_t* p, size_t n) {
        std::lock_guard<std::mutex> l(outMu_);
        out_.insert(out_.end(), p, p + n);
    }

    // Parses whole frames out of rx_. Returns false when the server closed the room.
    bool parseFrames() {
        size_t pos = 0;
        for (;;) {
            if (rx_.size() - pos < 2) break;
            const uint8_t* h = rx_.data() + pos;
            size_t hl = 2;
            uint64_t len = h[1] & 0x7F;
            if (len == 126) {
                if (rx_.size() - pos < 4) break;
                len = (h[2] << 8) | h[3];
                hl = 4;
            } else if (len == 127) {
                if (rx_.size() - pos < 10) break;
                len = 0;
                for (int i = 0; i < 8; ++i) len = (len << 8) | h[2 + i];
                hl = 10;
            }
            if (h[1] & 0x80) hl += 4;  // servers don't mask, but be tolerant
            if (rx_.size() - pos < hl + len) break;
            const uint8_t* payload = h + hl;
            int op = h[0] & 0x0F;
            bool fin = h[0] & 0x80;
            if (op == 8) {
                inbox_.setError("the room closed");
                return false;
            }
            if (op == 9) {  // ping -> pong with the same data
                uint8_t pong[2 + 4 + 125];
                size_t pl = std::min<size_t>(len, 125);
                pong[0] = 0x8A;
                pong[1] = 0x80 | static_cast<uint8_t>(pl);
                std::memset(pong + 2, 0, 4);
                std::memcpy(pong + 6, payload, pl);
                queueRaw(pong, 6 + pl);
            } else if (op == 1 || op == 2) {
                msgBinary_ = op == 2;
                msg_.assign(payload, payload + len);
                if (fin) inbox_.push({msgBinary_, std::move(msg_)}), msg_.clear();
            } else if (op == 0) {
                msg_.insert(msg_.end(), payload, payload + len);
                if (fin) inbox_.push({msgBinary_, std::move(msg_)}), msg_.clear();
            }
            pos += hl + static_cast<size_t>(len);
        }
        rx_.erase(rx_.begin(), rx_.begin() + static_cast<long>(pos));
        return true;
    }

    void ioLoop() {
        std::vector<uint8_t> pending;  // bytes being written (must retry with the same data)
        size_t pendingOff = 0;
        uint8_t buf[16384];
        bool ok = parseFrames();
        while (ok && !stop_) {
            bool wantWrite = false;
            // Send everything queued.
            for (;;) {
                if (pendingOff >= pending.size()) {
                    std::lock_guard<std::mutex> l(outMu_);
                    pending.swap(out_);
                    out_.clear();
                    pendingOff = 0;
                    if (pending.empty()) break;
                }
                size_t w;
                Stream::Io r = stream_.writeSome(pending.data() + pendingOff, pending.size() - pendingOff, &w);
                if (r == Stream::Io::Closed) {
                    ok = false;
                    break;
                }
                if (r != Stream::Io::Ok) {
                    wantWrite = r == Stream::Io::WantWrite;
                    break;
                }
                pendingOff += w;
            }
            if (!ok) break;
            // Read everything available.
            bool readAny = false;
            for (;;) {
                size_t got;
                Stream::Io r = stream_.readNb(buf, sizeof buf, &got);
                if (r == Stream::Io::Closed) {
                    ok = false;
                    break;
                }
                if (r != Stream::Io::Ok) {
                    if (r == Stream::Io::WantWrite) wantWrite = true;
                    break;
                }
                rx_.insert(rx_.end(), buf, buf + got);
                readAny = true;
            }
            if (readAny && !parseFrames()) break;
            if (!ok) break;
            bool more;
            {
                std::lock_guard<std::mutex> l(outMu_);
                more = !out_.empty();
            }
            if (!more && !stream_.hasBuffered()) stream_.wait(wantWrite || pendingOff < pending.size(), 1000);
        }
        if (!stop_) inbox_.setError("connection lost");
        open_ = false;
    }

    Stream stream_;
    std::atomic<bool> open_{false};
    std::atomic<bool> stop_{false};
    std::thread io_;
    std::mutex outMu_;
    std::vector<uint8_t> out_;
    std::vector<uint8_t> rx_;
    std::vector<uint8_t> msg_;
    bool msgBinary_ = true;
    std::mt19937 rng_{std::random_device{}()};
    Inbox inbox_;
};

std::unique_ptr<WebSocket> WebSocket::create() { return std::make_unique<StreamWebSocket>(); }
void initWebSocketPlatform() {}
#endif

}  // namespace pl::net
