#include "net/Stream.h"

#include <mbedtls/ctr_drbg.h>
#include <mbedtls/entropy.h>
#include <mbedtls/error.h>
#include <mbedtls/net_sockets.h>
#include <mbedtls/ssl.h>
#include <mbedtls/x509_crt.h>
#include <psa/crypto.h>

#include <cstring>
#include <mutex>

#if defined(_WIN32)
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <wincrypt.h>
using SockT = SOCKET;
static const SockT kNoSock = INVALID_SOCKET;
static int lastSockError() { return WSAGetLastError(); }
static bool wouldBlock(int e) { return e == WSAEWOULDBLOCK || e == WSAEINPROGRESS; }
static void closeSock(SockT s) { closesocket(s); }
#else
#include <arpa/inet.h>
#include <cerrno>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
using SockT = int;
static const SockT kNoSock = -1;
static int lastSockError() { return errno; }
static bool wouldBlock(int e) { return e == EAGAIN || e == EWOULDBLOCK || e == EINPROGRESS; }
static void closeSock(SockT s) { ::close(s); }
#endif
#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

#if defined(PL_HAVE_CA_BUNDLE)
extern const char* plCaBundle();  // generated at build time (see CMakeLists.txt)
#endif

namespace pl::net {

namespace {

// Trusted root certificates, loaded once and shared by every connection.
struct TlsGlobals {
    std::mutex mu;
    bool ready = false;
    bool ok = false;
    mbedtls_x509_crt roots;
    mbedtls_entropy_context entropy;
    mbedtls_ctr_drbg_context drbg;
};

TlsGlobals& tlsGlobals() {
    static TlsGlobals g;
    return g;
}

// mbedTLS isn't built with its own locking, so connections on different
// threads share the random generator through this.
int lockedRandom(void* ctx, unsigned char* out, size_t len) {
    static std::mutex rngMu;
    std::lock_guard<std::mutex> l(rngMu);
    return mbedtls_ctr_drbg_random(&static_cast<TlsGlobals*>(ctx)->drbg, out, len);
}

#if !defined(_WIN32)
bool loadRootFile(mbedtls_x509_crt* roots, const char* path) {
    int before = 0;
    for (mbedtls_x509_crt* c = roots; c && c->raw.len; c = c->next) ++before;
    mbedtls_x509_crt_parse_file(roots, path);  // returns > 0 if a few entries fail; that's fine
    int after = 0;
    for (mbedtls_x509_crt* c = roots; c && c->raw.len; c = c->next) ++after;
    return after > before;
}
#endif

bool initTls(std::string* error) {
    TlsGlobals& g = tlsGlobals();
    std::lock_guard<std::mutex> l(g.mu);
    if (g.ready) {
        if (!g.ok && error) *error = "secure connections aren't available on this device";
        return g.ok;
    }
    g.ready = true;
    if (psa_crypto_init() != PSA_SUCCESS) {
        if (error) *error = "can't start secure connections";
        return false;
    }
    mbedtls_x509_crt_init(&g.roots);
    mbedtls_entropy_init(&g.entropy);
    mbedtls_ctr_drbg_init(&g.drbg);
    const char* pers = "pocketlink";
    if (mbedtls_ctr_drbg_seed(&g.drbg, mbedtls_entropy_func, &g.entropy,
                              reinterpret_cast<const unsigned char*>(pers), std::strlen(pers)) != 0) {
        if (error) *error = "can't start secure connections";
        return false;
    }
    bool any = false;
#if defined(_WIN32)
    if (HCERTSTORE store = CertOpenSystemStoreW(0, L"ROOT")) {
        PCCERT_CONTEXT c = nullptr;
        while ((c = CertEnumCertificatesInStore(store, c)) != nullptr) {
            if (c->dwCertEncodingType & X509_ASN_ENCODING) {
                if (mbedtls_x509_crt_parse_der(&g.roots, c->pbCertEncoded, c->cbCertEncoded) == 0) any = true;
            }
        }
        CertCloseStore(store, 0);
    }
#else
    if (const char* env = std::getenv("SSL_CERT_FILE")) any = loadRootFile(&g.roots, env);
    static const char* kPaths[] = {
        "/etc/ssl/certs/ca-certificates.crt",  // Debian, Ubuntu, Arch, Buildroot
        "/etc/pki/tls/certs/ca-bundle.crt",    // Fedora
        "/etc/ssl/ca-bundle.pem",              // openSUSE
        "/etc/ssl/cert.pem",                   // Alpine, macOS
    };
    for (const char* p : kPaths) {
        if (any) break;
        any = loadRootFile(&g.roots, p);
    }
#endif
#if defined(PL_HAVE_CA_BUNDLE)
    if (!any) {
        const char* pem = plCaBundle();
        any = mbedtls_x509_crt_parse(&g.roots, reinterpret_cast<const unsigned char*>(pem), std::strlen(pem) + 1) >= 0 &&
              g.roots.raw.len > 0;
    }
#endif
    if (!any) {
        if (error) *error = "no trusted certificates found on this device";
        return false;
    }
    g.ok = true;
    return true;
}

void initSockets() {
#if defined(_WIN32)
    static std::once_flag once;
    std::call_once(once, [] {
        WSADATA w;
        WSAStartup(MAKEWORD(2, 2), &w);
    });
#endif
}

}  // namespace

struct Stream::Impl {
    SockT sock = kNoSock;
    bool tls = false;
    bool nonBlocking = false;
    bool sslReady = false;
    mbedtls_ssl_context ssl;
    mbedtls_ssl_config conf;
#if defined(_WIN32)
    WSAEVENT sockEvent = WSA_INVALID_EVENT;
    WSAEVENT wakeEvent = WSA_INVALID_EVENT;
#else
    int wakePipe[2] = {-1, -1};
#endif

    Impl() {
        mbedtls_ssl_init(&ssl);
        mbedtls_ssl_config_init(&conf);
#if defined(_WIN32)
        wakeEvent = WSACreateEvent();
        sockEvent = WSACreateEvent();
#else
        if (pipe(wakePipe) == 0) {
            fcntl(wakePipe[0], F_SETFL, O_NONBLOCK);
            fcntl(wakePipe[1], F_SETFL, O_NONBLOCK);
        }
#endif
    }
    ~Impl() {
        closeAll();
        mbedtls_ssl_free(&ssl);
        mbedtls_ssl_config_free(&conf);
#if defined(_WIN32)
        WSACloseEvent(wakeEvent);
        WSACloseEvent(sockEvent);
#else
        if (wakePipe[0] >= 0) ::close(wakePipe[0]);
        if (wakePipe[1] >= 0) ::close(wakePipe[1]);
#endif
    }
    void closeAll() {
        if (sock != kNoSock) {
            if (sslReady) mbedtls_ssl_close_notify(&ssl);
#if defined(_WIN32)
            WSAEventSelect(sock, nullptr, 0);
#endif
            closeSock(sock);
            sock = kNoSock;
        }
        sslReady = false;
    }

    static int bioSend(void* ctx, const unsigned char* buf, size_t len) {
        auto* self = static_cast<Impl*>(ctx);
        int n = ::send(self->sock, reinterpret_cast<const char*>(buf), static_cast<int>(len), MSG_NOSIGNAL);
        if (n < 0) return wouldBlock(lastSockError()) ? MBEDTLS_ERR_SSL_WANT_WRITE : MBEDTLS_ERR_NET_SEND_FAILED;
        return n;
    }
    static int bioRecv(void* ctx, unsigned char* buf, size_t len) {
        auto* self = static_cast<Impl*>(ctx);
        int n = ::recv(self->sock, reinterpret_cast<char*>(buf), static_cast<int>(len), 0);
        if (n < 0) return wouldBlock(lastSockError()) ? MBEDTLS_ERR_SSL_WANT_READ : MBEDTLS_ERR_NET_RECV_FAILED;
        if (n == 0) return MBEDTLS_ERR_NET_CONN_RESET;
        return n;
    }

    void setBlocking(bool block) {
#if defined(_WIN32)
        if (block) {
            WSAEventSelect(sock, nullptr, 0);
            u_long nb = 0;
            ioctlsocket(sock, FIONBIO, &nb);
        } else {
            WSAEventSelect(sock, sockEvent, FD_READ | FD_WRITE | FD_CLOSE);
        }
#else
        int fl = fcntl(sock, F_GETFL, 0);
        fcntl(sock, F_SETFL, block ? (fl & ~O_NONBLOCK) : (fl | O_NONBLOCK));
#endif
        nonBlocking = !block;
    }

    // Raw (TLS or plain) single write/read. Returns bytes, 0 on closed, or
    // -1 = would block reading, -2 = would block writing.
    int rawWrite(const void* p, size_t n) {
        if (tls) {
            int r = mbedtls_ssl_write(&ssl, static_cast<const unsigned char*>(p), n);
            if (r == MBEDTLS_ERR_SSL_WANT_WRITE) return -2;
            if (r == MBEDTLS_ERR_SSL_WANT_READ) return -1;
            return r < 0 ? 0 : r;
        }
        int r = ::send(sock, static_cast<const char*>(p), static_cast<int>(n), MSG_NOSIGNAL);
        if (r < 0) return wouldBlock(lastSockError()) ? -2 : 0;
        return r;
    }
    int rawRead(void* p, size_t n) {
        if (tls) {
            int r;
            do {  // TLS 1.3 session tickets aren't data; read on
                r = mbedtls_ssl_read(&ssl, static_cast<unsigned char*>(p), n);
            } while (r == MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET);
            if (r == MBEDTLS_ERR_SSL_WANT_READ) return -1;
            if (r == MBEDTLS_ERR_SSL_WANT_WRITE) return -2;
            return r < 0 ? 0 : r;
        }
        int r = ::recv(sock, static_cast<char*>(p), static_cast<int>(n), 0);
        if (r < 0) return wouldBlock(lastSockError()) ? -1 : 0;
        return r;
    }
};

Stream::Stream() : d_(std::make_unique<Impl>()) {}
Stream::~Stream() = default;

bool Stream::connect(const std::string& host, int port, bool tls, std::string* error, int timeoutMs) {
    auto fail = [&](const std::string& msg) {
        if (error) *error = msg;
        d_->closeAll();
        return false;
    };
    initSockets();
    close();
    if (tls && !initTls(error)) return false;

    addrinfo hints{}, *res = nullptr;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_family = AF_UNSPEC;
    std::string portStr = std::to_string(port);
    if (getaddrinfo(host.c_str(), portStr.c_str(), &hints, &res) != 0 || !res) return fail("can't find the server (no internet?)");
    for (addrinfo* a = res; a && d_->sock == kNoSock; a = a->ai_next) {
        SockT s = ::socket(a->ai_family, a->ai_socktype, a->ai_protocol);
        if (s == kNoSock) continue;
        d_->sock = s;
#if defined(_WIN32)
        u_long nb = 1;  // non-blocking for the connect wait
        ioctlsocket(s, FIONBIO, &nb);
#else
        fcntl(s, F_SETFL, fcntl(s, F_GETFL, 0) | O_NONBLOCK);
#endif
        int r = ::connect(s, a->ai_addr, static_cast<int>(a->ai_addrlen));
        bool ok = r == 0;
        if (!ok && wouldBlock(lastSockError())) {
#if defined(_WIN32)
            fd_set wr, ex;
            FD_ZERO(&wr);
            FD_ZERO(&ex);
            FD_SET(s, &wr);
            FD_SET(s, &ex);
            timeval tv{timeoutMs / 1000, (timeoutMs % 1000) * 1000};
            ok = select(0, nullptr, &wr, &ex, &tv) > 0 && FD_ISSET(s, &wr);
#else
            pollfd pfd{s, POLLOUT, 0};
            if (poll(&pfd, 1, timeoutMs) > 0) {
                int err = 0;
                socklen_t len = sizeof err;
                getsockopt(s, SOL_SOCKET, SO_ERROR, &err, &len);
                ok = err == 0;
            }
#endif
        }
        if (!ok) {
            closeSock(s);
            d_->sock = kNoSock;
        }
    }
    freeaddrinfo(res);
    if (d_->sock == kNoSock) return fail("can't reach the server");
    d_->setBlocking(true);
    int one = 1;
    setsockopt(d_->sock, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&one), sizeof one);
    // Don't hang forever on a dead connection while blocking.
#if defined(_WIN32)
    DWORD tmo = 20000;
#else
    timeval tmo{20, 0};
#endif
    setsockopt(d_->sock, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&tmo), sizeof tmo);
    setsockopt(d_->sock, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&tmo), sizeof tmo);

    d_->tls = tls;
    if (tls) {
        TlsGlobals& g = tlsGlobals();
        mbedtls_ssl_free(&d_->ssl);
        mbedtls_ssl_config_free(&d_->conf);
        mbedtls_ssl_init(&d_->ssl);
        mbedtls_ssl_config_init(&d_->conf);
        if (mbedtls_ssl_config_defaults(&d_->conf, MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_STREAM,
                                        MBEDTLS_SSL_PRESET_DEFAULT) != 0)
            return fail("can't start a secure connection");
        mbedtls_ssl_conf_authmode(&d_->conf, MBEDTLS_SSL_VERIFY_REQUIRED);
        mbedtls_ssl_conf_ca_chain(&d_->conf, &g.roots, nullptr);
        mbedtls_ssl_conf_rng(&d_->conf, lockedRandom, &g);
        if (mbedtls_ssl_setup(&d_->ssl, &d_->conf) != 0) return fail("can't start a secure connection");
        mbedtls_ssl_set_hostname(&d_->ssl, host.c_str());
        mbedtls_ssl_set_bio(&d_->ssl, d_.get(), Impl::bioSend, Impl::bioRecv, nullptr);
        int r;
        while ((r = mbedtls_ssl_handshake(&d_->ssl)) != 0) {
            if (r != MBEDTLS_ERR_SSL_WANT_READ && r != MBEDTLS_ERR_SSL_WANT_WRITE) break;
        }
        if (r != 0) {
            if (r == MBEDTLS_ERR_X509_CERT_VERIFY_FAILED) return fail("the server's certificate isn't trusted (is the device's clock right?)");
            char buf[128];
            mbedtls_strerror(r, buf, sizeof buf);
            return fail(std::string("secure connection failed: ") + buf);
        }
        d_->sslReady = true;
    }
    return true;
}

void Stream::close() { d_->closeAll(); }
bool Stream::isOpen() const { return d_->sock != kNoSock; }

bool Stream::writeAll(const void* data, size_t size) {
    const char* p = static_cast<const char*>(data);
    while (size) {
        int r = d_->rawWrite(p, size);
        if (r == -1 || r == -2) {
            if (!d_->nonBlocking) return false;  // timed out
            wait(r == -2, 1000);
            continue;
        }
        if (r <= 0) return false;
        p += r;
        size -= static_cast<size_t>(r);
    }
    return true;
}

size_t Stream::readSome(void* data, size_t size) {
    for (;;) {
        int r = d_->rawRead(data, size);
        if (r == -1 || r == -2) {
            if (!d_->nonBlocking) return 0;  // timed out
            wait(r == -2, 1000);
            continue;
        }
        return r < 0 ? 0 : static_cast<size_t>(r);
    }
}

bool Stream::readAll(void* data, size_t size) {
    char* p = static_cast<char*>(data);
    while (size) {
        size_t n = readSome(p, size);
        if (!n) return false;
        p += n;
        size -= n;
    }
    return true;
}

void Stream::setNonBlocking(bool on) { d_->setBlocking(!on); }

Stream::Io Stream::writeSome(const void* data, size_t size, size_t* written) {
    *written = 0;
    int r = d_->rawWrite(data, size);
    if (r == -1) return Io::WantRead;
    if (r == -2) return Io::WantWrite;
    if (r <= 0) return Io::Closed;
    *written = static_cast<size_t>(r);
    return Io::Ok;
}

Stream::Io Stream::readNb(void* data, size_t size, size_t* got) {
    *got = 0;
    int r = d_->rawRead(data, size);
    if (r == -1) return Io::WantRead;
    if (r == -2) return Io::WantWrite;
    if (r <= 0) return Io::Closed;
    *got = static_cast<size_t>(r);
    return Io::Ok;
}

bool Stream::hasBuffered() const { return d_->tls && d_->sslReady && mbedtls_ssl_get_bytes_avail(&d_->ssl) > 0; }

void Stream::wait(bool wantWrite, int timeoutMs) {
    if (d_->sock == kNoSock) return;
#if defined(_WIN32)
    if (!d_->nonBlocking) {
        fd_set rd, wr;
        FD_ZERO(&rd);
        FD_ZERO(&wr);
        FD_SET(d_->sock, &rd);
        if (wantWrite) FD_SET(d_->sock, &wr);
        timeval tv{timeoutMs / 1000, (timeoutMs % 1000) * 1000};
        select(0, &rd, wantWrite ? &wr : nullptr, nullptr, &tv);
        return;
    }
    WSAEVENT evs[2] = {d_->sockEvent, d_->wakeEvent};
    DWORD r = WSAWaitForMultipleEvents(2, evs, FALSE, static_cast<DWORD>(timeoutMs), FALSE);
    if (r == WSA_WAIT_EVENT_0) {
        WSANETWORKEVENTS ne;
        WSAEnumNetworkEvents(d_->sock, d_->sockEvent, &ne);  // resets the event
    } else if (r == WSA_WAIT_EVENT_0 + 1) {
        WSAResetEvent(d_->wakeEvent);
    }
#else
    pollfd p[2] = {{d_->sock, static_cast<short>(POLLIN | (wantWrite ? POLLOUT : 0)), 0},
                   {d_->wakePipe[0], POLLIN, 0}};
    if (poll(p, 2, timeoutMs) > 0 && (p[1].revents & POLLIN)) {
        char buf[64];
        while (::read(d_->wakePipe[0], buf, sizeof buf) > 0) {
        }
    }
#endif
}

void Stream::wake() {
#if defined(_WIN32)
    WSASetEvent(d_->wakeEvent);
#else
    if (d_->wakePipe[1] >= 0) {
        char c = 1;
        (void)!::write(d_->wakePipe[1], &c, 1);
    }
#endif
}

std::string Url::hostHeader() const {
    bool defaultPort = (tls && port == 443) || (!tls && port == 80);
    return defaultPort ? host : host + ":" + std::to_string(port);
}

bool parseUrl(const std::string& url, Url* out) {
    size_t scheme = url.find("://");
    if (scheme == std::string::npos) return false;
    std::string s = url.substr(0, scheme);
    if (s == "https" || s == "wss") out->tls = true;
    else if (s == "http" || s == "ws") out->tls = false;
    else return false;
    std::string rest = url.substr(scheme + 3);
    size_t slash = rest.find('/');
    std::string hostport = rest.substr(0, slash);
    out->path = slash == std::string::npos ? "/" : rest.substr(slash);
    out->port = out->tls ? 443 : 80;
    out->host = hostport;
    if (size_t c = hostport.rfind(':'); c != std::string::npos && hostport.find(']') == std::string::npos) {
        out->host = hostport.substr(0, c);
        out->port = std::atoi(hostport.c_str() + c + 1);
    }
    return !out->host.empty() && out->port > 0;
}

}  // namespace pl::net
