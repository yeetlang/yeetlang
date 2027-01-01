// yeet_net_sockets.cpp
// SPDX-License-Identifier: GPL-3.0-or-later WITH Yeet-Runtime-Library-Exception-1.0
// Part of the Yeet Runtime Library: GPLv3 with the Yeet Runtime Library Exception
// (LICENSE.RUNTIME-EXCEPTION at the repository root). A program built with Yeet may
// include this code and be distributed under terms of its author's choice.
#include "yeet_net_sockets.h"
#include <algorithm>   // std::remove (readLine)
#include <chrono>
#include <cstdio>        // fopen/fread: naming an encrypted key file
#include <poll.h>        // poll(2): waits that are not limited to descriptors below 1024

// NET-5: TLS implementation (OpenSSL). Included at global scope so SSL/SSL_CTX/
// X509 symbols resolve in the global namespace.
#include <openssl/ssl.h>
#include <openssl/err.h>
#include <openssl/x509.h>
#include <openssl/x509_vfy.h>
#include <vector>
#include <cstring>
#include <csignal>      // ADV-§3 High: ignore SIGPIPE (OpenSSL BIO uses write(2))
#include <sys/time.h>   // ADV-§3 High: struct timeval for SO_RCVTIMEO/SO_SNDTIMEO


namespace Yeet::Net::Sockets {

namespace {
// ADV-§3 High: an OpenSSL SSL_write to a peer that has reset the connection does
// a raw write(2) and raises SIGPIPE; nothing in the runtime handled it, so any
// TLS/WSS peer that vanished mid-write killed the whole process. Ignore SIGPIPE
// process-wide at load time (the plain TCP/UDP paths already pass MSG_NOSIGNAL).
struct _SigpipeIgnorer { _SigpipeIgnorer() { ::signal(SIGPIPE, SIG_IGN); } };
static _SigpipeIgnorer _yeet_sigpipe_ignorer;

// ADV-§3 High: give a socket finite receive/send deadlines. Without them a slow
// or silent TLS/WS peer parked a handshake or a blocking read forever. 0 = leave
// the kernel default (blocking). Applied to the fd before SSL_connect/SSL_accept
// so the handshake and all later blocking SSL I/O inherit the deadline.
inline void _set_fd_timeouts(int fd, long ms) {
    if (fd < 0 || ms <= 0) return;
    struct timeval tv; tv.tv_sec = ms / 1000; tv.tv_usec = (ms % 1000) * 1000;
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
}
// Default TLS handshake + I/O deadline (overridable at compile time).
#ifndef YEET_NET_SOCKETS_TLS_DEFAULT_TIMEOUT_MS
#define YEET_NET_SOCKETS_TLS_DEFAULT_TIMEOUT_MS 30000
#endif
}  // namespace

// TCP producers (null-safety follow-up 5): connect/listen*/accept throw SocketException
// with the OS reason and return ::Yeet::Core::NonNull<Socket>; a failure is never a nil.
// acceptTimeoutMs keeps nil for "nothing arrived in time" (an honest absence).
namespace {
::std::string _where(const ::std::string& host, int64_t port) { return host + ":" + ::std::to_string(port); }

// NET-7 (kavik #2b/#3): the local end of a socket, read back from the kernel.
// getsockname answers both "which port did bind(0) get me" (listener) and
// "which source address did the kernel choose" (connected socket). IPv4,
// matching the listen/UDP paths. Port 0 / "" for a closed or unbound fd.
int64_t _local_port(int fd) {
    if (fd < 0) return 0;
    struct sockaddr_in a{}; socklen_t len = sizeof(a);
    if (::getsockname(fd, (struct sockaddr*)&a, &len) != 0 || a.sin_family != AF_INET) return 0;
    return (int64_t)ntohs(a.sin_port);
}
::std::string _local_address(int fd) {
    if (fd < 0) return "";
    struct sockaddr_in a{}; socklen_t len = sizeof(a);
    if (::getsockname(fd, (struct sockaddr*)&a, &len) != 0 || a.sin_family != AF_INET) return "";
    char buf[INET_ADDRSTRLEN] = {0};
    if (!inet_ntop(AF_INET, &a.sin_addr, buf, sizeof(buf))) return "";
    return buf;
}
}

namespace {
// Wait for one descriptor with poll(2). Review, N-2: this was select(2),
// whose fd_set holds descriptors 0..1023 only. In a process with more than that open —
// an ordinary busy server — FD_SET wrote past the set: glibc aborts the process
// ("bit out of range 0 - FD_SETSIZE"), and without that check it is stack corruption.
// Returns >0 ready, 0 timed out, <0 error. EINTR restarts with the time that is left.
int _wait_fd(int fd, short events, int64_t timeout_ms) {
    auto deadline = ::Yeet::Core::rt::yeet_deadline_after_ms(timeout_ms);   // a huge timeout overflowed into "already expired"
    for (;;) {
        auto left = ::std::chrono::duration_cast<::std::chrono::milliseconds>(deadline - ::std::chrono::steady_clock::now()).count();
        if (left < 0) left = 0;
        if (left > 0x7fffffff) left = 0x7fffffff;
        struct pollfd p{fd, events, 0};
        int r = ::poll(&p, 1, (int)left);
        if (r < 0 && errno == EINTR) continue;
        return r;
    }
}

// One connect attempt to one address. Returns the connected fd, or -1 with `why` set.
int _connect_one(const struct addrinfo* ai, int64_t timeout_ms, ::std::string& why, bool& timedOut) {
    timedOut = false;
    int fd = ::Yeet::Core::yeet_socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
    if (fd < 0) { why = ::std::string("socket() failed: ") + ::std::strerror(errno); return -1; }
    if (timeout_ms <= 0) {
        if (::connect(fd, ai->ai_addr, ai->ai_addrlen) == 0) return fd;
        why = ::std::strerror(errno);
        ::close(fd);
        return -1;
    }
    // A connect timeout: non-blocking connect, wait for writable, read the result.
    int flags = fcntl(fd, F_GETFL, 0);
    fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    int r = ::connect(fd, ai->ai_addr, ai->ai_addrlen);
    if (r < 0 && errno == EINPROGRESS) {
        int w = _wait_fd(fd, POLLOUT, timeout_ms);
        if (w == 0) { timedOut = true; why = "timed out after " + ::std::to_string(timeout_ms) + " ms"; ::close(fd); return -1; }
        int err = 0; socklen_t len = sizeof(err);
        if (w < 0) err = errno;
        else getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &len);
        if (err) { why = ::std::strerror(err); ::close(fd); return -1; }
    } else if (r < 0) {
        why = ::std::strerror(errno);
        ::close(fd);
        return -1;
    }
    fcntl(fd, F_SETFL, flags & ~O_NONBLOCK);       // back to blocking
    return fd;
}
}  // namespace

::Yeet::Core::NonNull<Socket> Socket::connect(const ::std::string& host, int64_t port, int64_t timeout_ms ) {
struct addrinfo hints{}, *res = nullptr;
hints.ai_family = AF_UNSPEC;
hints.ai_socktype = SOCK_STREAM;
::std::string port_str = ::std::to_string(port);
int gai = getaddrinfo(host.c_str(), port_str.c_str(), &hints, &res);
if (gai != 0 || res == nullptr)
    throw SocketException("Socket.connect: cannot resolve " + _where(host, port) + ": " + ::std::string(gai_strerror(gai)));
// Try every address the name resolves to, in order: only the
// first was tried, so a name that resolves to ::1 and then 127.0.0.1 — "localhost" on
// many machines — could not reach a server listening on IPv4 alone. TLSStream's
// connect already did this. The failure reported is the last one; the timeout applies
// to each address.
int fd = -1;
::std::string why;
bool timedOut = false;
for (struct addrinfo* ai = res; ai && fd < 0; ai = ai->ai_next)
    fd = _connect_one(ai, timeout_ms, why, timedOut);
freeaddrinfo(res);
if (fd < 0) {
    if (timedOut) throw SocketException("Socket.connect: connecting to " + _where(host, port) + " " + why);
    throw SocketException("Socket.connect: " + _where(host, port) + ": " + why);
}
// Disable Nagle for low-latency protocol work
int one = 1; setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
auto s = ::std::make_shared<Socket>();
s->_fd = fd; s->_connected = true;
return s;
}

// A blocking read that returned r <= 0. EOF (r == 0) and a failed recv both end the
// connection; a read that merely TIMED OUT (SO_RCVTIMEO: EAGAIN/EWOULDBLOCK) is not a
// closed connection and says so — found by the Lighthouse demo, where
// readLine returned "" after the timeout as if the peer had sent an empty line, and
// readBytes reported "Connection closed" for a stall.
// A timeout leaves `connected` alone — the peer is still there.
[[noreturn]] static void _throw_read_failure(const char* who, ssize_t r, bool& connected) {
    if (r < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
        throw SocketException(::std::string(who) + ": read timed out");
    connected = false;
    if (r == 0) throw SocketException(::std::string(who) + ": connection closed during read");
    throw SocketException(::std::string(who) + ": " + ::strerror(errno));
}

// the three delimited/sized readers below are the ones a protocol parser
// hands untrusted lengths and untrusted streams to.
//   • readBytes:n allocated n bytes BEFORE reading, so a hostile length prefix was a
//     multi-gigabyte allocation (and a negative n a size_t wrap). It now validates n
//     and grows the buffer as data arrives.
//   • readLine / readUntilNull grew without bound, one recv(2) per byte. They now
//     peek a chunk (MSG_PEEK), find the terminator, and consume exactly up to it —
//     two syscalls per line instead of one per byte, the same observable
//     semantics (nothing past the terminator is consumed) — and refuse a line
//     longer than YEET_NET_SOCKETS_MAX_LINE_BYTES with a catchable exception
//     instead of exhausting memory.
#ifndef YEET_NET_SOCKETS_MAX_LINE_BYTES
#define YEET_NET_SOCKETS_MAX_LINE_BYTES (1024 * 1024)
#endif
#ifndef YEET_NET_SOCKETS_MAX_READ_BYTES
#define YEET_NET_SOCKETS_MAX_READ_BYTES (1024LL * 1024 * 1024)
#endif

::Yeet::Core::Bytes Socket::readBytes(int64_t n) {
if (n < 0)
    throw SocketException("Socket.readBytes: count must not be negative (got " + ::std::to_string(n) + ")");
if (n > YEET_NET_SOCKETS_MAX_READ_BYTES)
    throw SocketException("Socket.readBytes: count " + ::std::to_string(n) + " exceeds the maximum single read ("
                          + ::std::to_string((long long)YEET_NET_SOCKETS_MAX_READ_BYTES) + " bytes)");
::Yeet::Core::Bytes b;
b._buf.reserve(static_cast<size_t>(n < 65536 ? n : 65536));
int64_t total = 0;
uint8_t chunk[65536];
while (total < n) {
    size_t want = static_cast<size_t>(n - total);
    if (want > sizeof(chunk)) want = sizeof(chunk);
    ssize_t r = ::recv(_fd, chunk, want, MSG_WAITALL);
    if (r < 0 && errno == EINTR) continue;
    if (r <= 0) _throw_read_failure("Socket.readBytes", r, _connected);
    b._buf.insert(b._buf.end(), chunk, chunk + r);
    total += r;
}
return b;
}

// readSome does ONE recv and returns whatever arrived (up to n),
// so a caller can tell a clean EOF (empty Bytes) from a stall (a thrown timeout) —
// readBytes cannot, as it blocks for exactly n. readBytes is now layered on this.
::Yeet::Core::Bytes Socket::readSome(int64_t n) {
if (n < 0)
    throw SocketException("Socket.readSome: count must not be negative (got " + ::std::to_string(n) + ")");
if (n > YEET_NET_SOCKETS_MAX_READ_BYTES)
    throw SocketException("Socket.readSome: count " + ::std::to_string(n) + " exceeds the maximum single read ("
                          + ::std::to_string((long long)YEET_NET_SOCKETS_MAX_READ_BYTES) + " bytes)");
::Yeet::Core::Bytes b;
if (n == 0) return b;
// One recv, straight into the result buffer. The old path recv'd into a 64 KiB stack
// chunk and then copied it into b, so every received byte was copied twice before the
// caller saw it; readSome is on the hot path for every WebSocket frame read. The buffer
// is sized to the single-read cap, then shrunk to what actually arrived.
size_t want = static_cast<size_t>(n < 65536 ? n : 65536);
b._buf.resize(want);
for (;;) {
    ssize_t r = ::recv(_fd, b._buf.data(), want, 0);
    if (r < 0 && errno == EINTR) continue;
    if (r == 0) { b._buf.clear(); _connected = false; return b; }   // clean EOF -> empty Bytes
    if (r < 0) _throw_read_failure("Socket.readSome", r, _connected);  // timeout/error throws
    b._buf.resize(static_cast<size_t>(r));           // only what arrived
    return b;
}
}

// Read up to and including the first `term` byte, consuming nothing past it.
// Returns the bytes before the terminator; sets `hit` when the terminator was
// seen (false: EOF first — the connection closed, the partial line is returned
// to readLine, an error to readUntilNull, matching their prior behaviour).
static ::std::string _read_delimited(int fd, uint8_t term, const char* who, bool& connected, bool& hit) {
    ::std::string out;
    uint8_t buf[4096];
    hit = false;
    for (;;) {
        ssize_t r = ::recv(fd, buf, sizeof(buf), MSG_PEEK);
        if (r < 0 && errno == EINTR) continue;
        if (r == 0) { connected = false; return out; }
        if (r < 0) _throw_read_failure(who, r, connected);
        size_t take = static_cast<size_t>(r);
        for (size_t i = 0; i < static_cast<size_t>(r); ++i) if (buf[i] == term) { take = i + 1; hit = true; break; }
        if (out.size() + take - (hit ? 1 : 0) > (size_t)YEET_NET_SOCKETS_MAX_LINE_BYTES)
            throw SocketException(::std::string(who) + ": line exceeds the maximum length ("
                                  + ::std::to_string((long long)YEET_NET_SOCKETS_MAX_LINE_BYTES) + " bytes) with no terminator");
        // consume exactly `take` bytes (they were peeked, so they are there)
        size_t got = 0;
        while (got < take) {
            ssize_t c = ::recv(fd, buf + got, take - got, 0);
            if (c < 0 && errno == EINTR) continue;
            if (c <= 0) _throw_read_failure(who, c, connected);
            got += static_cast<size_t>(c);
        }
        out.append(reinterpret_cast<const char*>(buf), hit ? take - 1 : take);
        if (hit) return out;
    }
}

::Yeet::Core::Bytes Socket::readUntilNull() {
bool hit = false;
::std::string s = _read_delimited(_fd, 0, "Socket.readUntilNull", _connected, hit);
if (!hit) throw SocketException("Socket.readUntilNull: connection closed during read");
return ::Yeet::Core::Bytes(s);
}

// D11 (HOMELANE-design §7.1): a write from another lane is POSTED to the socket's home lane —
// the reactor that owns the fd does the send, so a Hub writing to N connections is N enqueues
// drained in parallel by the reactors, not N sends serialized under a lock on the Hub's lane.
// On the home lane it runs inline. A write queued behind an off-home close fails fast.
void Socket::writeBytes(const ::Yeet::Core::Bytes& b) {
if (_closing.load(::std::memory_order_acquire)) throw SocketException("Socket.write: the socket is closed");
if (_off_home() && _loop) {
    _postToHome([data = ::std::string(b._buf.begin(), b._buf.end())](Socket& self) {
        // A failure here belongs to the socket's owner lane: the loop sees the dead peer and runs
        // onClose: (D11: "a dead peer is reported where the socket lives"); the writer hears nothing.
        try { self.writeBytes(::Yeet::Core::Bytes(data)); } catch (const SocketException&) {}
    });
    return;
}
if (_fd < 0) throw SocketException("Socket.write: the socket is closed");
if (_nonblocking) { _writeNonBlocking(::std::string(b._buf.begin(), b._buf.end())); return; }
size_t total = 0;
while (total < b._buf.size()) {
    ssize_t r = ::send(_fd, b._buf.data() + total, b._buf.size() - total, MSG_NOSIGNAL);
    if (r < 0 && errno == EINTR) continue;
    if (r < 0) {
        // SO_SNDTIMEO expired: the peer is still there, the write is not done
        if (errno == EAGAIN || errno == EWOULDBLOCK) throw SocketException("Socket.write: write timed out");
        _connected = false;
        throw SocketException(::std::string("Socket.write: ") + ::std::strerror(errno));
    }
    total += r;
}
}

// ---- B3, network half ----

void Socket::setOutboundLimit(int64_t bytes, ::Yeet::Foundation::ControlBus::BrokerOverflow policy) {
    if (policy == ::Yeet::Foundation::ControlBus::BrokerOverflow::Block)
        throw SocketException("Socket.setOutboundLimit:policy: Block is not a policy for a socket's outbound "
                              "buffer — a lane cannot wait on a peer; choose DropNewest, DropOldest or Disconnect");
    if (_off_home() && _loop) {                     // D11: a mutating service member posts to the home lane
        _postToHome([bytes, policy](Socket& self) { self.setOutboundLimit(bytes, policy); });
        return;
    }
    _outLimit = bytes < 0 ? 0 : bytes;
    _outPolicy = policy;
}
// The two read-only service members: atomics, because an ask-shaped read needs its answer now (D11).
int64_t Socket::outboundPending() const { return _outPending.load(::std::memory_order_relaxed); }
int64_t Socket::outboundDropped() const { return _outDropped.load(::std::memory_order_relaxed); }

// D11: post `fn` to the loop that owns this socket's fd. Weak self: a socket released before
// the post runs owes nothing (a tell to a released receiver is dropped, D10).
void Socket::_postToHome(::std::function<void(Socket&)> fn) {
    ::std::weak_ptr<Socket> w = weak_from_this();
    _loop->postToLoop([w, fn = ::std::move(fn)]() {
        if (auto s = w.lock()) fn(*s);
    });
}

// Send what the kernel will take from the head of the queue onward. Home lane only (D11):
// from the writer (first attempt) or the loop (writable) — one thread either way. Returns false
// when the connection died (the caller reports it); true otherwise (possibly with bytes still queued).
bool Socket::_flushOutbound() {
    while (!_outbound.empty()) {
        auto& m = _outbound.front();
        ssize_t r = ::send(_fd, m.data.data() + m.off, m.data.size() - m.off, MSG_NOSIGNAL);
        if (r < 0 && errno == EINTR) continue;
        if (r < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return true;   // the kernel is full: wait for writable
        if (r < 0) { _outPending.store(0, ::std::memory_order_relaxed); _outbound.clear(); return false; }
        m.off += static_cast<::std::size_t>(r);
        _outPending.fetch_sub(static_cast<int64_t>(r), ::std::memory_order_relaxed);
        if (m.off == m.data.size()) _outbound.pop_front();
    }
    return true;
}

void Socket::_writeNonBlocking(::std::string msg) {
    bool disconnect = false;
    {
        if (_outbound.empty()) {
            // nothing queued: try the wire first (the common case costs no copy into the queue)
            ::std::size_t off = 0;
            while (off < msg.size()) {
                ssize_t r = ::send(_fd, msg.data() + off, msg.size() - off, MSG_NOSIGNAL);
                if (r < 0 && errno == EINTR) continue;
                if (r < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) break;
                if (r < 0) { _connected = false; throw SocketException(::std::string("Socket.write: ") + ::std::strerror(errno)); }
                off += static_cast<::std::size_t>(r);
            }
            if (off == msg.size()) {
                // (drain semantics): the whole write went to the kernel without
                // queueing, so the queue "drained" right here. An onWritable: handler is
                // owed exactly one call per writeBytes: that leaves nothing pending — posted
                // to the loop, never inline (the handler may write again).
                if (_onWritable) _postDrained();
                return;
            }
            // partly on the wire: the rest is the head of the queue and may never be dropped
            _outbound.push_back(_OutMsg{::std::move(msg), off});
            _outPending.fetch_add(static_cast<int64_t>(_outbound.back().data.size() - off), ::std::memory_order_relaxed);
        } else {
            const ::std::size_t need = msg.size();
            ::std::size_t pending = static_cast<::std::size_t>(_outPending.load(::std::memory_order_relaxed));
            if (_outLimit > 0 && pending + need > static_cast<::std::size_t>(_outLimit)) {
                using ::Yeet::Foundation::ControlBus::BrokerOverflow;
                switch (_outPolicy) {
                case BrokerOverflow::DropOldest: {
                    // shed whole queued messages from the front (never the one partly sent)
                    ::std::size_t i = (_outbound.front().off > 0) ? 1 : 0;
                    while (i < _outbound.size() && pending + need > static_cast<::std::size_t>(_outLimit)) {
                        pending -= _outbound[i].data.size();
                        _outPending.fetch_sub(static_cast<int64_t>(_outbound[i].data.size()), ::std::memory_order_relaxed);
                        _outbound.erase(_outbound.begin() + static_cast<long>(i));
                        _outDropped.fetch_add(1, ::std::memory_order_relaxed);
                    }
                    if (pending + need > static_cast<::std::size_t>(_outLimit)) { _outDropped.fetch_add(1, ::std::memory_order_relaxed); return; }   // larger than the bound itself
                    break;
                }
                case BrokerOverflow::Disconnect:
                    _outDropped.fetch_add(1, ::std::memory_order_relaxed);
                    disconnect = true;
                    break;
                case BrokerOverflow::DropNewest:
                default:
                    _outDropped.fetch_add(1, ::std::memory_order_relaxed);
                    return;
                }
            }
            if (!disconnect) {
                _outbound.push_back(_OutMsg{::std::move(msg), 0});
                _outPending.fetch_add(static_cast<int64_t>(need), ::std::memory_order_relaxed);
            }
        }
    }
    if (disconnect) {
        // the slow peer is shed, as a Disconnect mailbox sheds its subscriber; the owner hears it
        _connected = false;
        auto onClose = _onClose;
        close();
        if (onClose) onClose();
        return;
    }
    _rewatch();   // arm Write interest so the loop flushes the queue
}

void Socket::writeString(const ::std::string& s) {
::Yeet::Core::Bytes b(s);
writeBytes(b);
}

::Yeet::Core::NonNull<Socket> Socket::listenOnPort(int64_t port) {
// ADV-§3 Low: validate the port before htons truncates it (70000 -> 4464 silently).
// Port 0 is allowed — it asks the OS to assign a free ephemeral port.
if (port < 0 || port > 65535)
    throw SocketException("Socket.listenOnPort: port out of range (0..65535): " + ::std::to_string(port));
int fd = ::Yeet::Core::yeet_socket(AF_INET, SOCK_STREAM, 0);   // ADV-§3 Low: CLOEXEC
if (fd < 0) throw SocketException(::std::string("Socket.listenOnPort: socket() failed: ") + ::std::strerror(errno));
int one = 1; setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
struct sockaddr_in addr{};
addr.sin_family = AF_INET;
addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
addr.sin_port = htons(static_cast<uint16_t>(port));
if (::bind(fd, (struct sockaddr*)&addr, sizeof(addr)) < 0) { int e = errno; ::close(fd); throw SocketException("Socket.listenOnPort: cannot bind 127.0.0.1:" + ::std::to_string(port) + ": " + ::std::strerror(e)); }
if (::listen(fd, SOMAXCONN) < 0) { int e = errno; ::close(fd); throw SocketException("Socket.listenOnPort: listen() on port " + ::std::to_string(port) + " failed: " + ::std::strerror(e)); }
auto s = ::std::make_shared<Socket>();
s->_fd = fd; s->_connected = true;
return s;
}

::Yeet::Core::NonNull<Socket> Socket::accept() {
int client_fd = ::Yeet::Core::yeet_accept(_fd, nullptr, nullptr);
if (client_fd < 0) throw SocketException(::std::string("Socket.accept: ") + (_fd < 0 ? "the listener is closed" : ::std::strerror(errno)));
int one = 1; setsockopt(client_fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
auto s = ::std::make_shared<Socket>();
s->_fd = client_fd; s->_connected = true;
return s;
}

::std::shared_ptr<Socket> Socket::acceptTimeoutMs(int64_t timeout_ms) {
if (_fd < 0) throw SocketException("Socket.acceptTimeoutMs: the listener is closed");
if (_wait_fd(_fd, POLLIN, timeout_ms) <= 0) return nullptr;   // nothing arrived in time: an honest nil (poll, not select: N-2)
return accept().shared();
}

// EOF keeps the Socket-handle convention: the line read so far, "" when nothing came
// (Console's readLine does the same). A stalled read under setReadTimeoutMs: THROWS, as
// the header promises; before, it returned "" like an empty line (Lighthouse finding).
::std::string Socket::readLine() {
bool hit = false;
::std::string line = _read_delimited(_fd, '\n', "Socket.readLine", _connected, hit);
// strip every '\r' (the old byte loop dropped each one wherever it stood)
line.erase(::std::remove(line.begin(), line.end(), '\r'), line.end());
return line;
}

// ---- ASYNC-1: non-blocking mode + readiness handlers ----

void Socket::setNonBlocking(bool on) {
    if (_fd < 0) return;
    int flags = fcntl(_fd, F_GETFL, 0);
    if (flags < 0) return;
    flags = on ? (flags | O_NONBLOCK) : (flags & ~O_NONBLOCK);
    fcntl(_fd, F_SETFL, flags);
    _nonblocking = on;
}

void Socket::onReadable(::std::function<void(::Yeet::Core::Bytes)> cb) { _onReadable   = ::std::move(cb); _rewatch(); }
void Socket::onWritable(::std::function<void()> cb)      { _onWritable   = ::std::move(cb); _rewatch(); }
void Socket::onClose(::std::function<void()> cb)         { _onClose      = ::std::move(cb); _rewatch(); }   // watched for Hangup
void Socket::onConnection(::std::function<void(::std::shared_ptr<Socket>)> cb) {
    _onConnection = ::std::move(cb);
    if (_onConnection && _spareFd < 0)
        _spareFd = ::open("/dev/null", O_RDONLY | O_CLOEXEC);   // the reserve descriptor (M-2); best effort
    _rewatch();
}

void Socket::unwatch() {
    if (_watching && _fd >= 0 && _loop) _loop->removeFd(_fd);
    _watching = false;
    _outbound.clear();          // an unwatched socket has no loop to flush it
    _outPending.store(0, ::std::memory_order_relaxed);
}

// D11 / spike 2 Q3: `close` is a `service` member — relay's Hub and Server call it from main on
// sockets a reactor is reading. Off the home lane it is POSTED to the loop that owns the fd and
// runs there, after whatever recv the reactor is in; `_closing` makes a write queued behind it
// fail fast. On the home lane (the reactor's own onClose:/_dispatch path, or an unwatched socket)
// it runs inline, as before.
void Socket::close() {
    if (_off_home() && _loop) {
        _closing.store(true, ::std::memory_order_release);
        _postToHome([](Socket& self) { self._closeOnHome(); });
        return;
    }
    _closeOnHome();
}
void Socket::_closeOnHome() {
    _closing.store(true, ::std::memory_order_release);
    unwatch();
    if (_fd >= 0) { ::close(_fd); _fd = -1; _connected = false; }
    if (_spareFd >= 0) { ::close(_spareFd); _spareFd = -1; }
}

void Socket::_rewatch() {
    if (_fd < 0) return;
    setNonBlocking(true);        // registering any handler implies non-blocking mode (header contract),
                                 // even one that leaves nothing to watch yet
    uint32_t interest = 0;
    bool queued = !_outbound.empty();
    if (_onReadable || _onConnection) interest |= static_cast<uint32_t>(::Yeet::Foundation::EventLoop::IoInterest::Read);
    // Write interest follows the QUEUE, not the handler. "Writable" is a
    // level condition that is true almost always; registering for it while nothing is
    // queued called onWritable: on every loop pass (475 799 times in 300 ms, measured)
    // and kept the loop from ever sleeping. onWritable: now means "what you queued has
    // drained" (Node's `drain`): it fires once per drain, and between drains the socket
    // is not watched for Write at all.
    if (queued)                       interest |= static_cast<uint32_t>(::Yeet::Foundation::EventLoop::IoInterest::Write);
    // An onClose: handler alone keeps the fd registered with NO readiness bits: the
    // kernel still reports Hangup on it, so the owner hears about a vanished peer even
    // when nothing is being read or written (a zero-interest registration is legal and
    // costs nothing until the peer goes away).
    if (interest == 0 && !_onClose) { unwatch(); return; }
    interest |= static_cast<uint32_t>(::Yeet::Foundation::EventLoop::IoInterest::Hangup);   // always hear a vanished peer
    // The closure captures a strong ref so the socket outlives nothing-else
    // holding it while it is watched. removeFd() drops this ref.
    auto self = shared_from_this();
    // Register on this socket's lane loop, captured once (created-on). addFd on an
    // already-registered fd is a MOD, so reusing _loop keeps every interest change on
    // the same loop; unwatch() removes via the same pointer. current() == shared() at
    // one lane, so this is byte-identical then (R4).
    if (!_loop) {
        _loop = &::Yeet::Foundation::EventLoop::EventLoop::current();
        // Registration is a move (HOMELANE-design §6.2): from now on the socket lives on the
        // lane whose reactor watches its fd — the lane bound to this thread (lane 0 on main;
        // the worker lane on a reactor thread; unhomed when this thread is bound to no lane).
        _yeet_home_lane = ::Yeet::Core::rt::Lane::current();
    }
    _loop->addFd(_fd, interest, [self](uint32_t ready) { self->_dispatch(ready); });
    _watching = true;
}

namespace {
// C1.4 connection sharding: pick the worker lane a freshly-accepted connection is
// assigned to, round-robin across the worker lanes (1..count-1). Returns nullptr when
// there are no worker lanes (the dark default) — the caller then sets the connection up
// INLINE on the accepting thread, exactly as before C1.4 (R4, byte-identical). This must
// NOT route through a lane at one lane: a pure-sockets program never binds lane 0 to a
// thread, so a post to it would never be drained and the connection would be dropped.
::Yeet::Core::rt::Lane* _shard_pick_lane() {
    auto& reg = ::Yeet::Core::rt::LaneRegistry::instance();
    ::std::size_t n = reg.count();
    if (n <= 1) return nullptr;
    static ::std::atomic<::std::size_t> rr{0};
    ::std::size_t k = 1 + (rr.fetch_add(1, ::std::memory_order_relaxed) % (n - 1));
    return &reg.at(k);
}
}  // namespace

void Socket::_dispatch(uint32_t ready) {
    using ::Yeet::Foundation::EventLoop::IoInterest;
    // the peer is gone (EPOLLERR / EPOLLHUP). Before this the loop never
    // said so, and a socket registered for Write only was redispatched with nothing
    // to do on every pass — 428 105 passes in 300 ms with onClose: never called.
    // Order: a Read-registered socket still drains what the kernel buffered (the
    // recv path below sees EOF / ECONNRESET and closes itself); a Write-only one
    // has nothing to read and is closed here. Either way: onClose: once, unwatch,
    // and the loop goes back to sleep.
    const bool hangup = (ready & static_cast<uint32_t>(IoInterest::Hangup)) != 0;
    const bool readable = (ready & static_cast<uint32_t>(IoInterest::Read)) != 0;
    if (hangup && !(readable && (_onReadable || _onConnection))) {
        _connected = false;
        auto onClose = _onClose;
        unwatch();
        if (onClose) onClose();
        return;
    }
    if (readable) {
        if (_onConnection) {
            // Drain the accept queue (level-triggered, but accept all pending).
            for (;;) {
                int cfd = ::Yeet::Core::yeet_accept(_fd, nullptr, nullptr);
                if (cfd < 0 && (errno == EMFILE || errno == ENFILE) && _spareFd >= 0) {
                    // Out of descriptors (M-2): shed this connection instead of leaving it
                    // queued and spinning on it. Give up the reserve, accept, close, take
                    // the reserve back. If it cannot be taken back (another thread got
                    // there first) the next shortage finds no reserve and falls through.
                    ::close(_spareFd); _spareFd = -1;
                    int shed = ::Yeet::Core::yeet_accept(_fd, nullptr, nullptr);
                    if (shed >= 0) ::close(shed);
                    _spareFd = ::open("/dev/null", O_RDONLY | O_CLOEXEC);
                    if (shed >= 0) continue;   // one shed; see what else is waiting
                    break;
                }
                if (cfd < 0) break;            // EAGAIN/EWOULDBLOCK → done
                auto c = ::std::make_shared<Socket>();
                c->_fd = cfd;
                c->_connected = true;
                // Assign the connection to a lane and run the onConnection handler THERE,
                // so the connection's fd (registered when the handler sets onReadable:/etc.)
                // and its per-connection state are owned by that lane's reactor — created-on,
                // no locking. The handoff rides the target lane's mailbox (post). At one lane
                // the target is this lane and it runs inline (byte-identical, R4).
                auto cb = _onConnection;
                ::Yeet::Core::rt::Lane* target = _shard_pick_lane();
                if (!target || target->is_current()) {
                    // Dark default (no worker lanes), or already on the target lane: inline. The
                    // connection was created on this thread, so it is already homed here (H1).
                    c->setNonBlocking(true);
                    cb(c);
                } else {
                    // The connection MOVES to its lane (HOMELANE-design §6.2: an onConnection: socket is
                    // loop-homed): re-home it before the post, so the handler finds it at home.
                    c->_yeet_home_lane = target;
                    target->post([c, cb]() { c->setNonBlocking(true); cb(c); });
                }
            }
            if (hangup) {                      // a dead listener must not be redispatched forever
                _connected = false;
                auto onClose = _onClose;
                unwatch();
                if (onClose) onClose();
                return;
            }
        } else if (_onReadable) {
            char buf[65536];
            ssize_t n = ::recv(_fd, buf, sizeof(buf), 0);
            if (n > 0) {
                _onReadable(::Yeet::Core::Bytes(reinterpret_cast<const char*>(buf), static_cast<size_t>(n)));
                // The handler may have closed the socket. The Write branch below would
                // then report a "drain" on it (onWritable: after close).
                if (_fd < 0) return;
            } else if (n == 0) {
                // Stop watching FIRST, then tell the owner. The
                // other order left the socket watched when the handler threw: the loop
                // reported the exception, EOF was still there to read, and the handler
                // was called again on the next pass — 39,164 times in 300 ms, measured.
                _connected = false;
                auto onClose = _onClose;
                unwatch();                     // safe: runOnce holds a handler copy
                if (onClose) onClose();
                return;
            } else if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
                _connected = false;
                auto onClose = _onClose;
                unwatch();
                if (onClose) onClose();
                return;
            } else if (hangup) {
                // Hangup with nothing left to read (EAGAIN): the kernel buffer was already
                // drained on an earlier pass; close now rather than spin until EOF shows.
                _connected = false;
                auto onClose = _onClose;
                unwatch();
                if (onClose) onClose();
                return;
            }
        }
    }
    if (ready & static_cast<uint32_t>(IoInterest::Write)) {
        bool alive = _flushOutbound();              // on the loop = the home lane (D11): no lock
        bool empty = _outbound.empty();
        if (!alive) {
            _connected = false;
            auto onClose = _onClose;
            unwatch();                         // before the handler, as above (S-1)
            if (onClose) onClose();
            return;
        }
        if (empty) {
            // (drain semantics): the queue just went from bytes to none. Stop
            // asking for Write FIRST (the level condition is still true), then tell the
            // owner once. A handler that writes again re-arms Write through writeBytes:.
            _rewatch();
            if (_onWritable) _onWritable();
        }
    }
}

// one onWritable: call, on the loop, for a write that drained without
// queueing. Posted (not inline) so the owner's handler never runs mid-write and a
// handler that writes again cannot recurse. Weak: a socket dropped before the post
// runs owes nothing.
void Socket::_postDrained() {
    if (!_loop) _loop = &::Yeet::Foundation::EventLoop::EventLoop::current();
    ::std::weak_ptr<Socket> w = weak_from_this();
    _loop->postToLoop([w]() {
        if (auto s = w.lock()) {
            if (s->_onWritable && s->_fd >= 0) s->_onWritable();
        }
    });
}


// ---- UDP (datagram) sockets — NET-2 ----

namespace {
// Resolve host+port to an IPv4 sockaddr_in for a datagram socket.
// Mirrors Socket::connect's getaddrinfo approach but pinned to AF_INET /
// SOCK_DGRAM. Handles dotted-quad ("127.0.0.1"), "0.0.0.0" (-> INADDR_ANY),
// and hostnames. Returns false if resolution fails.
bool udp_resolve(const ::std::string& host, int64_t port, struct sockaddr_in& out) {
    // A port outside 0..65535 used to reach getaddrinfo and come back as "cannot
    // resolve host <host>" — blaming the host for the port.
    if (port < 0 || port > 65535)
        throw SocketException("UDPSocket: port out of range (0..65535): " + ::std::to_string(port));
    struct addrinfo hints{}, *res = nullptr;
    hints.ai_family   = AF_INET;       // IPv4-first
    hints.ai_socktype = SOCK_DGRAM;
    hints.ai_flags    = AI_PASSIVE;    // "0.0.0.0"/empty host -> INADDR_ANY for bind
    ::std::string ps = ::std::to_string(port);
    const char* h = host.empty() ? nullptr : host.c_str();
    if (getaddrinfo(h, ps.c_str(), &hints, &res) != 0 || res == nullptr) return false;
    out = *reinterpret_cast<struct sockaddr_in*>(res->ai_addr);
    freeaddrinfo(res);
    return true;
}
}  // namespace

// NET-1: listen on an explicit host/interface. Reuses udp_resolve (defined just
// above) — it pins AF_INET and honours AI_PASSIVE, so the IPv4 sockaddr it
// produces is exactly what a stream bind needs; the socktype hint doesn't change
// the address. Mirrors listenOnPort otherwise (SO_REUSEADDR, backlog 16).
::Yeet::Core::NonNull<Socket> Socket::listenOnHost(const ::std::string& host, int64_t port) {
    // ADV-§3 Low: validate the port before it is truncated to uint16 in resolve.
    // Port 0 is allowed — it asks the OS to assign a free ephemeral port.
    if (port < 0 || port > 65535)
        throw SocketException("Socket.listenOnHost: port out of range (0..65535): " + ::std::to_string(port));
    int fd = ::Yeet::Core::yeet_socket(AF_INET, SOCK_STREAM, 0);   // ADV-§3 Low: CLOEXEC
    if (fd < 0) throw SocketException(::std::string("Socket.listenOnHost: socket() failed: ") + ::std::strerror(errno));
    int one = 1; ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in addr{};
    if (!udp_resolve(host, port, addr)) { ::close(fd); throw SocketException("Socket.listenOnHost: cannot resolve bind host: " + host); }
    if (::bind(fd, (struct sockaddr*)&addr, sizeof(addr)) < 0) { int e = errno; ::close(fd); throw SocketException("Socket.listenOnHost: cannot bind " + _where(host, port) + ": " + ::std::strerror(e)); }
    if (::listen(fd, SOMAXCONN) < 0) { int e = errno; ::close(fd); throw SocketException("Socket.listenOnHost: listen() on " + _where(host, port) + " failed: " + ::std::strerror(e)); }
    auto s = ::std::make_shared<Socket>();
    s->_fd = fd; s->_connected = true;
    return s;
}

// UDPSocket / TLSContext / TLSSocket factories are declared NonNull<T> (null-safety,
// Option A): each throws SocketException on every failure and never returns null, and
// the return type now says so in a form the compiler checks.
::Yeet::Core::NonNull<UDPSocket> UDPSocket::makeNew() {
    int fd = ::Yeet::Core::yeet_socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) throw SocketException(::std::string("socket() failed: ") + ::std::strerror(errno));
    auto s = ::std::make_shared<UDPSocket>();
    s->_fd = fd;
    return s;
}

::Yeet::Core::NonNull<UDPSocket> UDPSocket::boundToHost(const ::std::string& host, int64_t port) {
    if (port < 0 || port > 65535)      // before the socket exists: nothing to leak on the throw
        throw SocketException("UDPSocket.boundToHost: port out of range (0..65535): " + ::std::to_string(port));
    int fd = ::Yeet::Core::yeet_socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) throw SocketException(::std::string("socket() failed: ") + ::std::strerror(errno));
    // Match the TCP listen path's SO_REUSEADDR default.
    int one = 1; ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in addr{};
    if (!udp_resolve(host, port, addr)) { ::close(fd); throw SocketException("Cannot resolve bind host: " + host); }
    if (::bind(fd, (struct sockaddr*)&addr, sizeof(addr)) < 0) {
        ::std::string e = ::std::string("bind failed on ") + host + ":" + ::std::to_string(port)
                        + " — " + ::std::strerror(errno);
        ::close(fd);
        throw SocketException(e);
    }
    auto s = ::std::make_shared<UDPSocket>();
    s->_fd = fd;
    return s;
}

int64_t UDPSocket::sendBytes(const ::Yeet::Core::Bytes& b, const ::std::string& host, int64_t port) {
    struct sockaddr_in dst{};
    if (!udp_resolve(host, port, dst)) throw SocketException("Cannot resolve host: " + host);
    // Empty payload is a valid UDP datagram — sendto with len 0 is allowed.
    ssize_t r;
    do {
        r = ::sendto(_fd, b._buf.data(), b._buf.size(), MSG_NOSIGNAL,
                     (struct sockaddr*)&dst, sizeof(dst));
    } while (r < 0 && errno == EINTR);          // retry on interrupt
    if (r < 0) {
        // EMSGSIZE (payload too large for path) lands here too.
        throw SocketException(::std::string("sendto failed: ") + ::std::strerror(errno));
    }
    return static_cast<int64_t>(r);
}

Datagram UDPSocket::receiveMax(int64_t n) {
    // Default/guard: 65507 is the max UDP-over-IPv4 payload, so the default
    // buffer never truncates a conformant datagram.
    if (n <= 0) n = 65507;
    if (n > 65535) n = 65535;      // no datagram is larger; an unbounded n was an unbounded allocation
    ::std::vector<uint8_t> buf(static_cast<size_t>(n));
    struct sockaddr_in src{};
    socklen_t srclen = sizeof(src);
    ssize_t r;
    do {
        r = ::recvfrom(_fd, buf.data(), buf.size(), 0,
                       (struct sockaddr*)&src, &srclen);
    } while (r < 0 && errno == EINTR);          // retry on interrupt
    if (r < 0) {
        // SO_RCVTIMEO expired (setReceiveTimeoutMs:): nothing arrived in time —
        // said so, matching Socket.readBytes' timeout wording.
        if (errno == EAGAIN || errno == EWOULDBLOCK)
            throw SocketException("UDPSocket.receive: timed out");
        throw SocketException(::std::string("recvfrom failed: ") + ::std::strerror(errno));
    }

    // Build payload from (ptr, len) — preserves embedded NUL / high bytes.
    ::Yeet::Core::Bytes payload(reinterpret_cast<const char*>(buf.data()), static_cast<size_t>(r));

    char ipstr[INET_ADDRSTRLEN] = {0};
    inet_ntop(AF_INET, &src.sin_addr, ipstr, sizeof(ipstr));
    int64_t srcport = static_cast<int64_t>(ntohs(src.sin_port));

    return Datagram(::std::move(payload), ::std::string(ipstr), srcport);
}

Datagram UDPSocket::receive() {
    return receiveMax(65507);
}

// ---- NET-7: broadcast & multicast (kavik #1) + the local end (#2b/#3) -------

void UDPSocket::setBroadcast(bool on) {
    int v = on ? 1 : 0;
    if (::setsockopt(_fd, SOL_SOCKET, SO_BROADCAST, &v, sizeof(v)) < 0)
        throw SocketException(::std::string("UDPSocket.setBroadcast: setsockopt failed: ") + ::std::strerror(errno));
}

namespace {
// Parse an IPv4 multicast group and build the membership request (all
// interfaces: INADDR_ANY). 224.0.0.0/4 is the multicast range; anything else
// is refused up front with a clearer message than the kernel's EINVAL.
struct ip_mreq _mreq_of(const char* who, const ::std::string& group) {
    struct ip_mreq m{};
    if (inet_pton(AF_INET, group.c_str(), &m.imr_multiaddr) != 1)
        throw SocketException(::std::string(who) + ": '" + group + "' is not a dotted-quad IPv4 address");
    uint32_t a = ntohl(m.imr_multiaddr.s_addr);
    if ((a >> 28) != 0xE)   // 224.0.0.0 .. 239.255.255.255
        throw SocketException(::std::string(who) + ": '" + group + "' is not a multicast address (224.0.0.0–239.255.255.255)");
    m.imr_interface.s_addr = htonl(INADDR_ANY);
    return m;
}
}  // namespace

void UDPSocket::joinMulticastGroup(const ::std::string& group) {
    struct ip_mreq m = _mreq_of("UDPSocket.joinMulticastGroup", group);
    if (::setsockopt(_fd, IPPROTO_IP, IP_ADD_MEMBERSHIP, &m, sizeof(m)) < 0)
        throw SocketException("UDPSocket.joinMulticastGroup: cannot join " + group + ": " + ::std::strerror(errno));
}

void UDPSocket::leaveMulticastGroup(const ::std::string& group) {
    struct ip_mreq m = _mreq_of("UDPSocket.leaveMulticastGroup", group);
    if (::setsockopt(_fd, IPPROTO_IP, IP_DROP_MEMBERSHIP, &m, sizeof(m)) < 0)
        throw SocketException("UDPSocket.leaveMulticastGroup: cannot leave " + group + ": " + ::std::strerror(errno));
}

void UDPSocket::setMulticastTTL(int64_t ttl) {
    if (ttl < 0 || ttl > 255)
        throw SocketException("UDPSocket.setMulticastTTL: ttl must be 0–255 (1 = link-local)");
    unsigned char v = (unsigned char)ttl;
    if (::setsockopt(_fd, IPPROTO_IP, IP_MULTICAST_TTL, &v, sizeof(v)) < 0)
        throw SocketException(::std::string("UDPSocket.setMulticastTTL: setsockopt failed: ") + ::std::strerror(errno));
}

void UDPSocket::setMulticastLoopback(bool on) {
    unsigned char v = on ? 1 : 0;
    if (::setsockopt(_fd, IPPROTO_IP, IP_MULTICAST_LOOP, &v, sizeof(v)) < 0)
        throw SocketException(::std::string("UDPSocket.setMulticastLoopback: setsockopt failed: ") + ::std::strerror(errno));
}

void UDPSocket::setReceiveTimeoutMs(int64_t ms) {
    if (ms < 0) ms = 0;
    struct timeval tv { ms / 1000, (ms % 1000) * 1000 };
    if (::setsockopt(_fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv)) < 0)
        throw SocketException(::std::string("UDPSocket.setReceiveTimeoutMs: setsockopt failed: ") + ::std::strerror(errno));
}

int64_t       UDPSocket::localPort() const    { return _local_port(_fd); }
::std::string UDPSocket::localAddress() const { return _local_address(_fd); }

void UDPSocket::close() {
    if (_fd >= 0) { ::close(_fd); _fd = -1; }   // idempotent
}

// ---- NET-5: TLS implementation ----

static ::std::string _tls_err(const ::std::string& ctx) {
    unsigned long e = ERR_get_error();
    if (!e) return ctx;
    char buf[256];
    ERR_error_string_n(e, buf, sizeof(buf));
    return ctx + ": " + buf;
}

TLSContext::~TLSContext() {
    if (_ctx) { SSL_CTX_free(_ctx); _ctx = nullptr; }
}

// ADV-§3 Low: pin TLS >= 1.2 and disable renegotiation on every context.
static inline void _tls_harden(SSL_CTX* ctx) {
    SSL_CTX_set_min_proto_version(ctx, TLS1_2_VERSION);
    SSL_CTX_set_options(ctx, SSL_OP_NO_RENEGOTIATION);
}

::Yeet::Core::NonNull<TLSContext> TLSContext::serverWithCertFile(const ::std::string& certFile,
                                                            const ::std::string& keyFile) {
    SSL_CTX* ctx = SSL_CTX_new(TLS_server_method());
    if (!ctx) throw SocketException(_tls_err("TLSContext: SSL_CTX_new failed"));
    _tls_harden(ctx);
    // Review, M-1: with no password callback set, OpenSSL asks for the
    // passphrase of an encrypted key file ON THE TERMINAL ("Enter PEM pass phrase:") and
    // waits — a server started from a shell stopped there for ever; one started without
    // a terminal printed the prompt twice and failed with a "UI routines" error. This
    // API takes no passphrase, so an encrypted key is an error, said plainly. (The same
    // fix KeyPair fromPrivatePEM: has had since ADV-§4.)
    SSL_CTX_set_default_passwd_cb(ctx, [](char*, int, int, void*) -> int { return -1; });
    if (SSL_CTX_use_certificate_chain_file(ctx, certFile.c_str()) != 1) {
        SSL_CTX_free(ctx);
        throw SocketException(_tls_err("TLSContext: failed to load certificate " + certFile));
    }
    if (SSL_CTX_use_PrivateKey_file(ctx, keyFile.c_str(), SSL_FILETYPE_PEM) != 1) {
        ::std::string msg = _tls_err("TLSContext: failed to load private key " + keyFile);
        // Say what is wrong with an encrypted key instead of OpenSSL's "bad password read".
        bool encrypted = false;
        if (FILE* f = ::fopen(keyFile.c_str(), "rb")) {
            char buf[4096]; size_t n = ::fread(buf, 1, sizeof(buf) - 1, f); buf[n] = 0; ::fclose(f);
            encrypted = ::strstr(buf, "ENCRYPTED") != nullptr;
        }
        SSL_CTX_free(ctx);
        ERR_clear_error();
        if (encrypted)
            throw SocketException("TLSContext: the private key " + keyFile + " is encrypted with a passphrase, which this call "
                                  "cannot supply — use an unencrypted key file (and protect it with file permissions)");
        throw SocketException(msg);
    }
    if (SSL_CTX_check_private_key(ctx) != 1) {
        SSL_CTX_free(ctx);
        throw SocketException("TLSContext: certificate and private key do not match");
    }
    auto c = ::std::make_shared<TLSContext>();
    c->_ctx = ctx;
    return c;
}

// NET-6: in-memory server context. SSL_CTX_use_certificate/PrivateKey up the
// refcounts, so the Certificate/KeyPair handles may die after this returns.
::Yeet::Core::NonNull<TLSContext> TLSContext::serverWithCertificate(
        const ::std::shared_ptr<::Yeet::Foundation::Crypto::Certificate>& cert,
        const ::std::shared_ptr<::Yeet::Foundation::Crypto::KeyPair>& key) {
    if (!cert || !cert->_x)
        throw SocketException("TLSContext.serverWithCertificate: the certificate is nil or empty");
    if (!key || !key->_pkey)
        throw SocketException("TLSContext.serverWithCertificate: the key pair is nil or empty");
    if (!key->_hasPrivate)
        throw SocketException("TLSContext.serverWithCertificate: the key pair is public-only — a TLS server needs the private key");
    SSL_CTX* ctx = SSL_CTX_new(TLS_server_method());
    if (!ctx) throw SocketException(_tls_err("TLSContext: SSL_CTX_new failed"));
    _tls_harden(ctx);
    if (SSL_CTX_use_certificate(ctx, reinterpret_cast<::X509*>(cert->_x)) != 1) {
        SSL_CTX_free(ctx);
        throw SocketException(_tls_err("TLSContext.serverWithCertificate: failed to load the certificate"));
    }
    if (SSL_CTX_use_PrivateKey(ctx, reinterpret_cast<::EVP_PKEY*>(key->_pkey)) != 1) {
        SSL_CTX_free(ctx);
        throw SocketException(_tls_err("TLSContext.serverWithCertificate: failed to load the private key"));
    }
    if (SSL_CTX_check_private_key(ctx) != 1) {
        SSL_CTX_free(ctx);
        throw SocketException("TLSContext.serverWithCertificate: the certificate and private key do not match");
    }
    auto c = ::std::make_shared<TLSContext>();
    c->_ctx = ctx;
    return c;
}

// TLSSocket now wraps a Foundation.TLS.TLSStream. The client handshake and all I/O live
// in TLSStream; this module keeps its public API and its SocketException contract. A
// helper converts the transport's TLSException into SocketException so callers (and tests)
// that expect SocketException are unaffected.
static SocketException _as_sock_exc(const ::Yeet::Core::Exception& e) {
    return SocketException(e.message);
}

::Yeet::Core::NonNull<TLSSocket> TLSSocket::connectVerify(const ::std::string& host, int64_t port, bool verify) {
    auto t = ::std::make_shared<TLSSocket>();
    try {
        t->_stream = ::Yeet::Foundation::TLS::TLSStream::connectVerify(host, port, verify);
    } catch (const ::Yeet::Core::Exception& e) { throw _as_sock_exc(e); }
    return t;
}

::Yeet::Core::NonNull<TLSSocket> TLSSocket::connect(const ::std::string& host, int64_t port) {
    return connectVerify(host, port, true);
}

::Yeet::Core::NonNull<TLSSocket> TLSSocket::acceptOn(::std::shared_ptr<Socket> listener,
                                                 ::std::shared_ptr<TLSContext> ctx) {
    return acceptOnWithTimeout(listener, ctx, YEET_NET_SOCKETS_TLS_DEFAULT_TIMEOUT_MS);
}

::Yeet::Core::NonNull<TLSSocket> TLSSocket::acceptOnWithTimeout(::std::shared_ptr<Socket> listener,
                                                 ::std::shared_ptr<TLSContext> ctx, int64_t handshakeTimeoutMs) {
    if (handshakeTimeoutMs < 1 || handshakeTimeoutMs > 3600000)
        throw SocketException("TLSSocket.acceptOn: handshakeTimeoutMs must be between 1 and 3600000 (got "
                              + ::std::to_string(handshakeTimeoutMs) + ")");
    if (!listener || listener->rawFd() < 0)
        throw SocketException("TLSSocket.acceptOn: invalid listening socket");
    if (!ctx || !ctx->_ctx)
        throw SocketException("TLSSocket.acceptOn: invalid TLS context");

    int cfd = ::Yeet::Core::yeet_accept(listener->rawFd(), nullptr, nullptr);
    if (cfd < 0) throw SocketException("TLSSocket.acceptOn: accept failed");
    // The handshake runs on the accepting thread, so a client that connects and then
    // says nothing holds up every connection behind it for as long as this allows.
    // How long is the server's to say: acceptOn:context:handshakeTimeoutMs: (30 s without it).
    _set_fd_timeouts(cfd, (long)handshakeTimeoutMs);

    // The server handshake uses this module's TLSContext; the resulting (fd, ssl) is then
    // handed to a TLSStream, which owns the fd and ssl (the ctx stays with TLSContext).
    SSL* ssl = SSL_new(ctx->_ctx);
    if (!ssl) { ::close(cfd); throw SocketException(_tls_err("TLSSocket.acceptOn: SSL_new failed")); }
    SSL_set_fd(ssl, cfd);
    ERR_clear_error();   // the error queue must be empty before SSL I/O
    if (SSL_accept(ssl) != 1) {
        ::std::string msg = _tls_err("TLSSocket.acceptOn: TLS handshake failed");
        SSL_free(ssl);
        ::close(cfd);
        throw SocketException(msg);
    }
    // The handshake limit was for the handshake; reads and writes on the established
    // connection get the module's usual I/O deadline back.
    _set_fd_timeouts(cfd, YEET_NET_SOCKETS_TLS_DEFAULT_TIMEOUT_MS);
    auto t = ::std::make_shared<TLSSocket>();
    t->_stream = ::Yeet::Foundation::TLS::TLSStream::adoptServer(cfd, ssl);
    return t;
}

// All TLS I/O is delegated to the Foundation.TLS stream. The transport's TLSException is
// converted to SocketException so this module's contract (and its tests) are unchanged.
::Yeet::Core::Bytes TLSSocket::readSome(int64_t n) {
    if (!_stream) throw SocketException("TLSSocket.readSome: the socket is closed");   // N-3: not a clean EOF
    try { return _stream->readSome(n); }
    catch (const ::Yeet::Core::Exception& e) { throw _as_sock_exc(e); }
}

::Yeet::Core::Bytes TLSSocket::readBytes(int64_t n) {
    if (!_stream) throw SocketException("TLSSocket.readBytes: the socket is closed");
    try { return _stream->readBytes(n); }
    catch (const ::Yeet::Core::Exception& e) { throw _as_sock_exc(e); }
}

void TLSSocket::writeBytes(const ::Yeet::Core::Bytes& b) {
    if (!_stream) throw SocketException("TLSSocket.writeBytes: the socket is closed");   // N-3: was a silent no-op
    try { _stream->writeBytes(b); }
    catch (const ::Yeet::Core::Exception& e) { throw _as_sock_exc(e); }
}

void TLSSocket::writeString(const ::std::string& s) {
    writeBytes(::Yeet::Core::Bytes(s.c_str(), s.size()));
}

void TLSSocket::setReadTimeoutMs(int64_t ms) {
    if (!_stream) throw SocketException("TLSSocket.setReadTimeoutMs: the socket is closed");
    try { _stream->setReadTimeoutMs(ms); }
    catch (const ::Yeet::Foundation::TLS::TLSException& e) { throw SocketException(e.message); }
}
void TLSSocket::setWriteTimeoutMs(int64_t ms) {
    if (!_stream) throw SocketException("TLSSocket.setWriteTimeoutMs: the socket is closed");
    try { _stream->setWriteTimeoutMs(ms); }
    catch (const ::Yeet::Foundation::TLS::TLSException& e) { throw SocketException(e.message); }
}

void TLSSocket::close() {
    if (_stream) { _stream->close(); _stream.reset(); }
}

// The peer's handshake certificate, forwarded from the stream (nil when there is none).
::std::shared_ptr<::Yeet::Foundation::Crypto::Certificate> TLSSocket::peerCertificate() const {
    return _stream ? _stream->peerCertificate() : nullptr;
}

// ---- NET-7: the local end of a TCP socket (kavik #2b/#3) --------------------
int64_t       Socket::localPort() const    { return _local_port(_fd); }
::std::string Socket::localAddress() const { return _local_address(_fd); }

// ============================================================================
// NET-4: socket options & timeouts
// ============================================================================
void Socket::setNoDelay(bool on) {
    int v = on ? 1 : 0;
    if (::setsockopt(_fd, IPPROTO_TCP, TCP_NODELAY, &v, sizeof(v)) < 0)
        throw SocketException("Socket.setNoDelay: setsockopt failed");
}
void Socket::setKeepAlive(bool on) {
    int v = on ? 1 : 0;
    if (::setsockopt(_fd, SOL_SOCKET, SO_KEEPALIVE, &v, sizeof(v)) < 0)
        throw SocketException("Socket.setKeepAlive: setsockopt failed");
}
void Socket::setReadTimeoutMs(int64_t ms) {
    struct timeval tv { ms / 1000, (ms % 1000) * 1000 };
    if (::setsockopt(_fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv)) < 0)
        throw SocketException("Socket.setReadTimeoutMs: setsockopt failed");
}
void Socket::setWriteTimeoutMs(int64_t ms) {
    struct timeval tv { ms / 1000, (ms % 1000) * 1000 };
    if (::setsockopt(_fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv)) < 0)
        throw SocketException("Socket.setWriteTimeoutMs: setsockopt failed");
}
void Socket::setReceiveBufferSize(int64_t bytes) {
    int v = (int)bytes;
    if (::setsockopt(_fd, SOL_SOCKET, SO_RCVBUF, &v, sizeof(v)) < 0)
        throw SocketException("Socket.setReceiveBufferSize: setsockopt failed");
}
void Socket::setSendBufferSize(int64_t bytes) {
    int v = (int)bytes;
    if (::setsockopt(_fd, SOL_SOCKET, SO_SNDBUF, &v, sizeof(v)) < 0)
        throw SocketException("Socket.setSendBufferSize: setsockopt failed");
}

}  // namespace Yeet::Net::Sockets
