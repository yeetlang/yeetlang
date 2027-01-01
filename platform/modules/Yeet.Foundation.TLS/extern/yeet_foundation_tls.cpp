// yeet_foundation_tls.cpp — Yeet.Foundation.TLS implementation (client TLS transport).
// SPDX-License-Identifier: GPL-3.0-or-later WITH Yeet-Runtime-Library-Exception-1.0
//
// The OpenSSL client-transport logic (handshake, STARTTLS upgrade, hardened blocking
// read/write, peer certificate) lives here once, so modules in any package can reuse it
// without crossing a package boundary (R6.platform §3.3). The RSA/AES/cert primitives
// stay in Foundation.Crypto; only the transport is here.

#include "yeet_foundation_tls.h"

#include <openssl/ssl.h>
#include <openssl/err.h>
#include <openssl/x509.h>
#include <openssl/x509_vfy.h>

#include <sys/socket.h>
#include <sys/time.h>
#include <netdb.h>
#include <unistd.h>
#include <arpa/inet.h>    // inet_pton
#include <netinet/in.h>
#include <fcntl.h>        // S-1: non-blocking connect (F_GETFL/F_SETFL/O_NONBLOCK)
#include <poll.h>         // S-1: bounded wait on the connecting socket
#include <cstring>        // strerror
#include <cerrno>
#include <cstdint>
#include <mutex>          // PERF: guards the cached client-ctx
#include <string>
#include <sys/stat.h>     // PERF: detect trust-store changes without reloading it
#include <openssl/x509.h> // X509_get_default_cert_file / _dir

namespace Yeet::Foundation::TLS {

// Default TLS handshake + I/O deadline (overridable at compile time).
#ifndef YEET_FOUNDATION_TLS_DEFAULT_TIMEOUT_MS
#define YEET_FOUNDATION_TLS_DEFAULT_TIMEOUT_MS 30000
#endif
// A single read is capped so a hostile peer cannot make us commit a huge buffer.
#ifndef YEET_FOUNDATION_TLS_MAX_READ_BYTES
#define YEET_FOUNDATION_TLS_MAX_READ_BYTES (1024LL * 1024 * 1024)
#endif

static void _set_fd_timeouts(int fd, long ms) {
    if (fd < 0 || ms <= 0) return;
    struct timeval tv; tv.tv_sec = ms / 1000; tv.tv_usec = (ms % 1000) * 1000;
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
}

static ::std::string _tls_err(const ::std::string& ctx) {
    unsigned long e = ERR_get_error();
    if (!e) return ctx;
    char buf[256];
    ERR_error_string_n(e, buf, sizeof(buf));
    return ctx + ": " + buf;
}

static inline void _tls_harden(SSL_CTX* ctx) {
    SSL_CTX_set_min_proto_version(ctx, TLS1_2_VERSION);
    SSL_CTX_set_options(ctx, SSL_OP_NO_RENEGOTIATION);
}

// PERF: cache the client SSL_CTX so the system CA store is parsed once, not per connection
// (SSL_CTX_set_default_verify_paths costs milliseconds). The catch: that call reads
// SSL_CERT_FILE / SSL_CERT_DIR and the on-disk store *when called*, so a connection must see
// the trust config current at connect time. We therefore key the verifying ctx on the store's
// identity (path + inode + mtime + size) and rebuild only when it changes — a cheap stat() per
// connect in the common case where nothing changed, a full reload exactly when it did. This
// preserves the per-connection trust semantics of the original code while removing the repeated
// parse. Per-connection identity (SNI, SSL_set_verify, SSL_set1_host / IP) is still set on the
// per-connection SSL object, unchanged.
//
// The returned ctx carries one extra reference for the caller (released once its SSL is made),
// so a concurrent rebuild on another thread can't free it mid-handshake; outstanding SSLs keep
// their ctx alive via OpenSSL's own refcount.
namespace {
struct TrustKey {
    ::std::string file, dir;
    long long fsize = 0, fmtime = 0, fino = 0, dmtime = 0;
    bool operator==(const TrustKey& o) const {
        return file == o.file && dir == o.dir && fsize == o.fsize &&
               fmtime == o.fmtime && fino == o.fino && dmtime == o.dmtime;
    }
};
static TrustKey _current_trust_key() {
    const char* f = ::getenv("SSL_CERT_FILE"); if (!f) f = X509_get_default_cert_file();
    const char* d = ::getenv("SSL_CERT_DIR");  if (!d) d = X509_get_default_cert_dir();
    TrustKey k; k.file = f ? f : ""; k.dir = d ? d : "";
    struct stat st;
    if (!k.file.empty() && ::stat(k.file.c_str(), &st) == 0) {
        k.fsize  = (long long)st.st_size;
        k.fmtime = (long long)st.st_mtim.tv_sec * 1000000000LL + st.st_mtim.tv_nsec;
        k.fino   = (long long)st.st_ino;
    }
    if (!k.dir.empty() && ::stat(k.dir.c_str(), &st) == 0)
        k.dmtime = (long long)st.st_mtim.tv_sec * 1000000000LL + st.st_mtim.tv_nsec;
    return k;
}
}  // namespace

static SSL_CTX* _shared_client_ctx(bool verify) {
    static ::std::mutex m;
    static SSL_CTX* plain = nullptr;        // verify:false — no trust store, cache forever
    static SSL_CTX* verifying = nullptr;    // verify:true  — rebuilt only when the store changes
    static TrustKey verifying_key;
    ::std::lock_guard<::std::mutex> g(m);

    SSL_CTX* result = nullptr;
    if (!verify) {
        if (!plain) {
            plain = SSL_CTX_new(TLS_client_method());
            if (!plain) throw TLSException(_tls_err("TLSStream: SSL_CTX_new failed"));
            _tls_harden(plain);
        }
        result = plain;
    } else {
        TrustKey k = _current_trust_key();
        if (!verifying || !(k == verifying_key)) {
            SSL_CTX* ctx = SSL_CTX_new(TLS_client_method());
            if (!ctx) throw TLSException(_tls_err("TLSStream: SSL_CTX_new failed"));
            _tls_harden(ctx);
            SSL_CTX_set_default_verify_paths(ctx);    // (re)load the store — only when it changed
            if (verifying) SSL_CTX_free(verifying);   // drop the cache's ref; live SSLs keep their own
            verifying = ctx;
            verifying_key = k;
        }
        result = verifying;
    }
    SSL_CTX_up_ref(result);   // hand the caller a ref so a concurrent rebuild can't free it
    return result;
}

// TCP connect with a bounded deadline; returns a connected fd or -1. Review
// (S-1): this was a plain blocking connect(2) with no timeout, so an
// unresponsive or hostile peer wedged the caller for the OS TCP timeout (minutes)
// per address — the handshake/I/O deadline (_set_fd_timeouts) is only armed
// afterward. Each candidate address is now connected non-blocking and waited for
// with poll() under the same default deadline; on success the socket is restored
// to blocking before it is returned, so the handshake and reads keep their blocking
// + SO_RCVTIMEO/SO_SNDTIMEO behaviour unchanged.
static int _tls_tcp_connect(const ::std::string& host, int64_t port) {
    struct addrinfo hints{}, *res = nullptr;
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    ::std::string ps = ::std::to_string(port);
    if (getaddrinfo(host.c_str(), ps.c_str(), &hints, &res) != 0) return -1;
    const int deadline_ms = (YEET_FOUNDATION_TLS_DEFAULT_TIMEOUT_MS > 0)
                              ? (int)YEET_FOUNDATION_TLS_DEFAULT_TIMEOUT_MS : -1;
    int fd = -1;
    for (struct addrinfo* p = res; p; p = p->ai_next) {
        fd = ::Yeet::Core::yeet_socket(p->ai_family, p->ai_socktype, p->ai_protocol);
        if (fd < 0) continue;
        int fl = ::fcntl(fd, F_GETFL, 0);
        if (fl < 0 || ::fcntl(fd, F_SETFL, fl | O_NONBLOCK) < 0) { ::close(fd); fd = -1; continue; }
        int rc = ::connect(fd, p->ai_addr, p->ai_addrlen);
        if (rc != 0 && (errno == EINPROGRESS || errno == EINTR)) {
            struct pollfd pfd; pfd.fd = fd; pfd.events = POLLOUT; pfd.revents = 0;
            int pr;
            do { pr = ::poll(&pfd, 1, deadline_ms); } while (pr < 0 && errno == EINTR);
            if (pr <= 0) { ::close(fd); fd = -1; continue; }   // timed out, or poll error
            int soerr = 0; socklen_t sl = sizeof(soerr);
            if (::getsockopt(fd, SOL_SOCKET, SO_ERROR, &soerr, &sl) != 0 || soerr != 0) { ::close(fd); fd = -1; continue; }
            rc = 0;   // the connection completed within the deadline
        }
        if (rc != 0) { ::close(fd); fd = -1; continue; }
        if (::fcntl(fd, F_SETFL, fl) < 0) { ::close(fd); fd = -1; continue; }   // restore blocking
        break;
    }
    freeaddrinfo(res);
    return fd;
}

TLSStream::~TLSStream() {
    if (_ssl) { SSL_free(_ssl); _ssl = nullptr; }   // also frees the attached BIO
    if (_fd >= 0) { ::close(_fd); _fd = -1; }
    if (_owns_ctx && _ctx) { SSL_CTX_free(_ctx); _ctx = nullptr; }
}

// Run the client handshake over an already-chosen fd. Shared by connectVerify and
// upgradeFd. On failure throws; whether the fd is closed is the caller's concern.
static void _client_handshake(int fd, const ::std::string& host, bool verify,
                              SSL_CTX*& out_ctx, SSL*& out_ssl) {
    // Review, N-1. Verifying a certificate means two things: that a trusted
    // CA issued it, and that it was issued to WHOEVER WE MEANT TO REACH. The second was
    // done only when the host was a name. For an IP address (and for an empty host)
    // the chain alone was checked — so a verifying client that connected by address
    // accepted any valid certificate for any site at all, which is what an attacker in
    // the path presents. With nothing to check the certificate against, there is no
    // verification to do: refuse, rather than quietly do half of it.
    if (verify && host.empty())
        throw TLSException("TLSStream: verification needs the host the certificate must be for — "
                           "pass the server's name or address, or verify:false to skip verification");
    _set_fd_timeouts(fd, YEET_FOUNDATION_TLS_DEFAULT_TIMEOUT_MS);
    // PERF: fetch the cached client ctx for this verify-mode (trust store parsed once, rebuilt
    // only if it changed). It arrives with one extra ref for us; the SSL takes its own ref, so
    // we drop ours right after SSL_new and the stream never owns the ctx (_owns_ctx stays false).
    SSL_CTX* ctx = _shared_client_ctx(verify);

    SSL* ssl = SSL_new(ctx);
    if (!ssl) { SSL_CTX_free(ctx); throw TLSException(_tls_err("TLSStream: SSL_new failed")); }
    SSL_CTX_free(ctx);   // the SSL now holds the surviving ref; ctx lives as long as the SSL
    SSL_set_fd(ssl, fd);
    // SNI is a hostname (RFC 6066); don't send it for an IP literal or an empty host.
    struct in_addr _a4; struct in6_addr _a6;
    bool host_is_ip = inet_pton(AF_INET, host.c_str(), &_a4) == 1 ||
                      inet_pton(AF_INET6, host.c_str(), &_a6) == 1;
    bool use_sni = !host.empty() && !host_is_ip;
    if (use_sni) SSL_set_tlsext_host_name(ssl, host.c_str());
    if (verify) {
        SSL_set_verify(ssl, SSL_VERIFY_PEER, nullptr);
        // The identity the certificate must carry: a DNS name for a host name, an
        // iPAddress subjectAltName for an address (N-1: the address case set nothing).
        // Either call failing would leave the identity unchecked, so it is fatal.
        int idOk = host_is_ip ? X509_VERIFY_PARAM_set1_ip_asc(SSL_get0_param(ssl), host.c_str())
                              : SSL_set1_host(ssl, host.c_str());
        if (idOk != 1) {
            ::std::string msg = _tls_err("TLSStream: cannot set the identity to verify the certificate against ('" + host + "')");
            SSL_free(ssl);   // ctx is shared/process-owned — do not free it
            ERR_clear_error();
            throw TLSException(msg);
        }
    }
    ERR_clear_error();   // see TLSStream::readSome — the queue must be empty before SSL I/O
    if (SSL_connect(ssl) != 1) {
        ::std::string msg = _tls_err("TLSStream: TLS handshake failed");
        long vr = SSL_get_verify_result(ssl);
        if (vr != X509_V_OK)
            msg += " (certificate verify: " + ::std::string(X509_verify_cert_error_string(vr)) + ")";
        SSL_free(ssl);   // ctx is shared/process-owned — do not free it
        throw TLSException(msg);
    }
    out_ctx = ctx; out_ssl = ssl;
}

::Yeet::Core::NonNull<TLSStream> TLSStream::connectVerify(const ::std::string& host, int64_t port, bool verify) {
    int fd = _tls_tcp_connect(host, port);
    if (fd < 0) throw TLSException("TLSStream: TCP connect to " + host + ":" + ::std::to_string(port) + " failed");
    SSL_CTX* ctx = nullptr; SSL* ssl = nullptr;
    try {
        _client_handshake(fd, host, verify, ctx, ssl);
    } catch (...) {
        ::close(fd);   // we opened the fd, so we close it on handshake failure
        throw;
    }
    auto t = ::std::make_shared<TLSStream>();
    t->_fd = fd; t->_ssl = ssl; t->_ctx = ctx; t->_owns_ctx = false;   // ctx is the shared process-wide one
    return t;
}

::Yeet::Core::NonNull<TLSStream> TLSStream::connect(const ::std::string& host, int64_t port) {
    return connectVerify(host, port, true);
}

::Yeet::Core::NonNull<TLSStream> TLSStream::upgradeFd(int64_t fd_, const ::std::string& host, bool verify) {
    // STARTTLS: the fd is already connected and the protocol has spoken plaintext first.
    // Ownership transfers to this stream only on success; on failure the fd is left open
    // for the caller to close.
    int fd = (int)fd_;
    if (fd < 0) throw TLSException("TLSStream.upgradeFd: not a valid socket descriptor");
    SSL_CTX* ctx = nullptr; SSL* ssl = nullptr;
    _client_handshake(fd, host, verify, ctx, ssl);   // throws on failure; fd left to caller
    auto t = ::std::make_shared<TLSStream>();
    t->_fd = fd; t->_ssl = ssl; t->_ctx = ctx; t->_owns_ctx = false;   // ctx is the shared process-wide one
    return t;
}

::std::shared_ptr<TLSStream> TLSStream::adoptServer(int fd, ::ssl_st* ssl) {
    auto t = ::std::make_shared<TLSStream>();
    t->_fd = fd; t->_ssl = ssl; t->_ctx = nullptr; t->_owns_ctx = false;  // ctx stays with TLSContext
    return t;
}

// readSome does ONE SSL_read and returns whatever arrived (up to n): empty ONLY at a
// clean EOF, and a timeout THROWS rather than returning empty, so a caller can tell the
// two apart. readBytes is layered on this (exactly n).
::Yeet::Core::Bytes TLSStream::readSome(int64_t n) {
    if (n < 0)
        throw TLSException("TLSStream.readSome: count must not be negative (got " + ::std::to_string(n) + ")");
    if (n > YEET_FOUNDATION_TLS_MAX_READ_BYTES)
        throw TLSException("TLSStream.readSome: count " + ::std::to_string(n) + " exceeds the maximum single read ("
                              + ::std::to_string((long long)YEET_FOUNDATION_TLS_MAX_READ_BYTES) + " bytes)");
    // A closed stream is not a clean end of stream (N-3): "empty" is reserved for the
    // peer finishing, and a read here means the program lost track of its connection.
    if (!_ssl) throw TLSException("TLSStream.readSome: the stream is closed");
    if (n == 0) return ::Yeet::Core::Bytes();
    // Do NOT size the buffer by the caller-declared n — a peer that announced 1 GiB and
    // sent nothing would make us commit 1 GiB before the first read. One SSL_read returns
    // at most one TLS record (~16 KiB), so a fixed stack chunk is all that is ever useful.
    uint8_t chunk[65536];
    size_t want = static_cast<size_t>(n < (int64_t)sizeof(chunk) ? n : (int64_t)sizeof(chunk));
    //  SSL_get_error reads OpenSSL's per-thread error queue, and
    // OpenSSL requires that queue to be empty before the I/O call. A stale entry left
    // by any earlier OpenSSL user on this thread (a JWT that failed to verify, a PEM
    // that failed to parse) otherwise turns a clean close or a timeout below into a
    // "TLS protocol error" carrying an unrelated message.
    ERR_clear_error();
    int r = SSL_read(_ssl, chunk, static_cast<int>(want));
    if (r > 0) return ::Yeet::Core::Bytes(reinterpret_cast<const char*>(chunk), static_cast<size_t>(r));
    // Distinguish a clean close (empty) and a timeout (throws) from a real TLS protocol
    // error, which must not be swallowed as EOF (a truncation attack then looks like a
    // normal end of stream).
    int err = SSL_get_error(_ssl, r);
    if (err == SSL_ERROR_ZERO_RETURN) return ::Yeet::Core::Bytes();          // clean close_notify
    if (err == SSL_ERROR_WANT_READ || err == SSL_ERROR_WANT_WRITE)
        throw TLSException("TLSStream.readSome: read timed out");             // SO_RCVTIMEO fired
    if (err == SSL_ERROR_SYSCALL) {
        int e = errno;
        // The TCP connection ended with no close_notify: the stream was cut, by a
        // careless peer or by someone in the path, and what arrived may be incomplete.
        // OpenSSL 3 reports this as a protocol error (below); older ones land here.
        // Either way it is not a clean end of stream.
        if (e == 0) throw TLSException("TLSStream.readSome: the connection ended without a TLS close (the stream may be truncated)");
        if (e == EAGAIN || e == EWOULDBLOCK)
            throw TLSException("TLSStream.readSome: read timed out");
        if (e == EINTR) return readSome(n);                                  // retry
        throw TLSException(::std::string("TLSStream.readSome: ") + ::std::strerror(e));
    }
    throw TLSException(_tls_err("TLSStream.readSome: TLS protocol error"));   // SSL_ERROR_SSL etc.
}

// Reads EXACTLY n over TLS — blocking (across SSL records) until n arrive, raising on a
// timeout or on EOF before n.
::Yeet::Core::Bytes TLSStream::readBytes(int64_t n) {
    if (n < 0)
        throw TLSException("TLSStream.readBytes: count must not be negative (got " + ::std::to_string(n) + ")");
    if (n > YEET_FOUNDATION_TLS_MAX_READ_BYTES)
        throw TLSException("TLSStream.readBytes: count " + ::std::to_string(n) + " exceeds the maximum single read ("
                              + ::std::to_string((long long)YEET_FOUNDATION_TLS_MAX_READ_BYTES) + " bytes)");
    ::Yeet::Core::Bytes b;
    if (!_ssl) throw TLSException("TLSStream.readBytes: the stream is closed");   // N-3: "exactly n" cannot be zero bytes of n
    if (n == 0) return b;
    b._buf.reserve(static_cast<size_t>(n < 65536 ? n : 65536));
    int64_t total = 0;
    while (total < n) {
        ::Yeet::Core::Bytes part = readSome(n - total);   // throws on timeout/error
        if (part._buf.empty())                            // clean EOF before n
            throw TLSException("TLSStream.readBytes: connection closed during read");
        b._buf.insert(b._buf.end(), part._buf.begin(), part._buf.end());
        total += static_cast<int64_t>(part._buf.size());
    }
    return b;
}

void TLSStream::writeBytes(const ::Yeet::Core::Bytes& b) {
    // N-3: this returned normally, so a program that wrote to a stream it had closed
    // believed the bytes were sent.
    if (!_ssl) throw TLSException("TLSStream.writeBytes: the stream is closed");
    const uint8_t* data = b._buf.data();
    size_t remaining = b._buf.size();
    while (remaining > 0) {
        int chunk = (remaining > 2147483647u) ? 2147483647 : static_cast<int>(remaining);  // clamp to int
        ERR_clear_error();   // see readSome — the queue must be empty before SSL I/O
        int w = SSL_write(_ssl, data, chunk);
        if (w > 0) { data += w; remaining -= static_cast<size_t>(w); continue; }
        // A failed write must not be silently swallowed, or the caller believes the bytes
        // were sent. A timeout/would-block throws too, which is correct for a one-shot
        // write — the data did not all go out.
        int err = SSL_get_error(_ssl, w);
        if (err == SSL_ERROR_ZERO_RETURN)
            throw TLSException("TLSStream.writeBytes: connection closed before the write completed");
        throw TLSException(_tls_err("TLSStream.writeBytes: TLS write failed"));
    }
}

void TLSStream::writeString(const ::std::string& s) {
    writeBytes(::Yeet::Core::Bytes(s.c_str(), s.size()));
}

// The 30 s deadline set at connect is a default, not a rule (
// ): a raw TLS connection that is meant to sit idle had no way to say so, and
// its reads raised "timed out" half a minute into the quiet.
static void _set_one_timeout(int fd, int which, int64_t ms, const char* what) {
    if (ms < 0) throw TLSException(::std::string(what) + ": the timeout cannot be negative (0 means no limit)");
    if (fd < 0) throw TLSException(::std::string(what) + ": the stream is closed");
    struct timeval tv;
    tv.tv_sec  = (time_t)(ms / 1000);
    tv.tv_usec = (suseconds_t)((ms % 1000) * 1000);
    if (::setsockopt(fd, SOL_SOCKET, which, &tv, sizeof(tv)) != 0)
        throw TLSException(::std::string(what) + ": " + ::strerror(errno));
}
void TLSStream::setReadTimeoutMs(int64_t ms)  { _set_one_timeout(_fd, SO_RCVTIMEO, ms, "TLSStream.setReadTimeoutMs"); }
void TLSStream::setWriteTimeoutMs(int64_t ms) { _set_one_timeout(_fd, SO_SNDTIMEO, ms, "TLSStream.setWriteTimeoutMs"); }

void TLSStream::close() {
    // Clear before (see readSome) and after: a shutdown on a connection the peer has
    // already dropped queues errors nobody reads, and they must not reach the next
    // OpenSSL call on this thread.
    if (_ssl) { ERR_clear_error(); SSL_shutdown(_ssl); SSL_free(_ssl); _ssl = nullptr; ERR_clear_error(); }
    if (_fd >= 0) { ::close(_fd); _fd = -1; }
    if (_owns_ctx && _ctx) { SSL_CTX_free(_ctx); _ctx = nullptr; }
}

// The peer's handshake certificate, as a Crypto Certificate the caller can fingerprint
// and pin (TOFU). SSL_get1_peer_certificate hands us our own reference, owned by the
// returned handle. nil (not a throw) when there is none.
::std::shared_ptr<::Yeet::Foundation::Crypto::Certificate> TLSStream::peerCertificate() const {
    if (!_ssl) return nullptr;
#if defined(SSL_get1_peer_certificate) || OPENSSL_VERSION_NUMBER >= 0x30000000L
    ::X509* x = SSL_get1_peer_certificate(_ssl);
#else
    ::X509* x = SSL_get_peer_certificate(_ssl);   // pre-3.0 name; also returns an owned ref
#endif
    if (!x) return nullptr;
    auto c = ::std::make_shared<::Yeet::Foundation::Crypto::Certificate>();
    c->_x = reinterpret_cast<::x509_st*>(x);
    return c;
}

}  // namespace Yeet::Foundation::TLS
