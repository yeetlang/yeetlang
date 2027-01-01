// yeet_net_sockets.h — Yeet Standard Library: Yeet.Net.Sockets
// Yeet usage: import Yeet.Net.Sockets: <names>;
// Part of the Yeet stdlib: module Yeet.Net.Sockets. Compiles on its own after yeet_core.h.
// SPDX-License-Identifier: GPL-3.0-or-later WITH Yeet-Runtime-Library-Exception-1.0
// Part of the Yeet Runtime Library: GPLv3 with the Yeet Runtime Library Exception
// (LICENSE.RUNTIME-EXCEPTION at the repository root). A program built with Yeet may
// include this code and be distributed under terms of its author's choice.

#pragma once

#include "yeet_core.h"
#include "yeet_foundation_eventloop.h"
#include "yeet_foundation_controlbus.h"   // BrokerOverflow: the outbound buffer's overflow policy (B3, network half)
#include "yeet_foundation_crypto.h"       // NET-6: Certificate/KeyPair — peerCertificate + in-memory server contexts
#include "yeet_foundation_tls.h"          // the shared client TLS transport (TLSStream) this wraps

// NET-5: OpenSSL handle types, forward-declared at global scope so this header
// does not drag <openssl/ssl.h> into every program that imports Sockets. The TLS
// implementation includes OpenSSL in yeet_net_sockets.cpp only. (SSL / SSL_CTX are
// typedefs for these structs.)
struct ssl_st;
struct ssl_ctx_st;

// System headers — included at global scope, never inside a namespace.
#include <sys/socket.h>
#include <netdb.h>
#include <unistd.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>   // inet_ntop
#include <cstring>       // strerror
#include <deque>
#include <mutex>
#include <atomic>
#include <cerrno>

// Yeet API breadcrumb macros — defined AFTER the includes (R3 / §5.9): yeet_core.h and
// yeet_foundation_eventloop.h are themselves converted to marks and #undef YEET_API at
// their end, so defining ours earlier would let that #undef remove it. No-ops in a
// normal build.
//
// Return nullability (null-safety, Option A): this module's stub sets
// "derive_ptr_nullability", so a return's nullability is carried by its C++ TYPE, not
// by a mark — a bare ::std::shared_ptr<T> return is nullable (Yeet sees `T?`); a
// ::Yeet::Core::NonNull<T> return is non-optional (`T`). Every factory — TCP connect*/
// listen*/accept, UDPSocket, TLSContext, TLSSocket — throws SocketException on failure and
// never returns null (NonNull); only acceptTimeoutMs: is bare (nil = nothing arrived in time).
#if defined(YEET_GENERATING)
  #define YEET_API                [[clang::annotate("yeet:api")]]
  #define YEET_API_AS(sel)        [[clang::annotate("yeet:api:as=" sel)]]
  #define YEET_PROP               [[clang::annotate("yeet:prop")]]
  #define YEET_LANE_CLOSURE(n, lane)  [[clang::annotate("yeet:closure_lane=" #n ":" #lane)]]
  // Closures as objects: who `self` is inside closure slot n. OWNER(n, Invocation) is a built
  // owner; OWNER_PENDING(n, T) declares the owner a later phase gives it (T1 requires one of them).
  #define YEET_CLOSURE_OWNER(n, owner)          [[clang::annotate("yeet:closure_owner=" #n ":" #owner)]]
#else
  #define YEET_API
  #define YEET_API_AS(sel)
  #define YEET_PROP
  #define YEET_LANE_CLOSURE(n, lane)
  #define YEET_CLOSURE_OWNER(n, owner)
#endif

namespace Yeet::Net::Sockets {

// ---- Module: Socket ----

class SocketException : public ::Yeet::Core::Exception {
public:
SocketException(const ::std::string& msg) : ::Yeet::Core::Exception(msg) {}
};

/// @lane handle
class Socket : public ::std::enable_shared_from_this<Socket>, public ::Yeet::Core::rt::Homed {
public:
int _fd = -1;
bool _connected = false;

Socket() = default;
~Socket() { if (_fd >= 0) ::close(_fd); if (_spareFd >= 0) ::close(_spareFd); }

    /// Connect a client TCP socket to host:port, optionally bounded by a connect timeout (ms). Throws SocketException (naming the host, port and OS reason) when the host cannot be resolved, the connection is refused or the timeout elapses; the result is never null. Every address the host resolves to is tried in turn (the timeout applies to each).
    /// @blocking
    YEET_API_AS("connect:port:timeoutMs:") static ::Yeet::Core::NonNull<Socket> connect(const ::std::string& host, int64_t port, int64_t timeout_ms = 0);

    /// Read exactly n bytes from the connection (blocking until they arrive); raises on a negative n or one above 1 GiB.
    /// @blocking
    YEET_API_AS("readBytes:") ::Yeet::Core::Bytes readBytes(int64_t n);
    /// Read UP TO n bytes in one read: fewer than n when that is all that has arrived, empty only at a clean EOF, raising on a timeout or error.
    /// @blocking
    YEET_API_AS("readSome:") ::Yeet::Core::Bytes readSome(int64_t n);

    /// Read bytes up to the next NUL byte (consumed, not returned); raises if the connection closes first or no NUL arrives within 1 MiB.
    /// @blocking
    YEET_API_AS("readUntilNull") ::Yeet::Core::Bytes readUntilNull();

    /// Write all the given bytes to the connection.
    /// @lane service
    YEET_API_AS("writeBytes:") void writeBytes(const ::Yeet::Core::Bytes& b);

    /// Write a string to the connection.
    /// @lane service
    YEET_API_AS("writeString:") void writeString(const ::std::string& s);

/// Close the socket and stop watching it on the event loop. Idempotent.
/// @lane service
YEET_API_AS("close") void close();

/// Whether the socket is currently connected.
YEET_API bool get_isConnected() const { return _connected; }

// FFI-2: the underlying OS socket descriptor, or -1 when closed/unconnected.
// Exposed so the fd can be handed to native bindings (e.g. SCM_RIGHTS fd
// passing, or wrapping the socket in a foreign TLS library).
/// The underlying OS socket descriptor, or -1 when closed or unconnected.
/// @query
YEET_API int rawFd() const { return _fd; }

    // ---- NET-7: the local end (kavik requests #2b/#3 — getsockname) ----
    // On a listener bound to port 0 this reads back the OS-assigned port, so
    // `[Socket listenOnHost:"0.0.0.0" port:0]` + `s.localPort` replaces the
    // linear port scan. On a connected socket it names the local end the
    // kernel chose.
    /// The local (bound) port, read back from the kernel — bind port 0 and read this for an OS-assigned listener port. 0 when closed or unbound.
    /// @query
    YEET_API int64_t localPort() const;
    /// The local address as a dotted-quad, read back from the kernel. "" when closed or unbound; "0.0.0.0" when listening on all interfaces (System.localAddresses names the real ones).
    /// @query
    YEET_API ::std::string localAddress() const;

    // ---- NET-4: socket options & timeouts ----
    // Tuning knobs on a connected/listening socket. Each throws SocketException
    // if the underlying setsockopt fails. A read timeout makes a stalled
    // readBytes:/readLine throw rather than block forever (liveness).
    /// Enable or disable TCP_NODELAY (Nagle's algorithm) for lower latency.
    YEET_API_AS("setNoDelay:") void setNoDelay(bool on);            // TCP_NODELAY — disable Nagle for latency
    /// Enable or disable SO_KEEPALIVE to detect dead peers.
    YEET_API_AS("setKeepAlive:") void setKeepAlive(bool on);          // SO_KEEPALIVE — detect dead peers
    /// Set the read timeout in milliseconds; a stalled read then throws instead of blocking forever.
    YEET_API_AS("setReadTimeoutMs:") void setReadTimeoutMs(int64_t ms);   // SO_RCVTIMEO
    /// Set the write timeout in milliseconds.
    YEET_API_AS("setWriteTimeoutMs:") void setWriteTimeoutMs(int64_t ms);  // SO_SNDTIMEO
    /// Set the receive buffer size (SO_RCVBUF), in bytes.
    YEET_API_AS("setReceiveBufferSize:") void setReceiveBufferSize(int64_t bytes);  // SO_RCVBUF
    /// Set the send buffer size (SO_SNDBUF), in bytes. Setting it stops the kernel growing the buffer on its own, which is what lets setOutboundLimit:policy: notice a peer that has stopped reading.
    YEET_API_AS("setSendBufferSize:") void setSendBufferSize(int64_t bytes);     // SO_SNDBUF

    /// Create a loopback-only listening socket bound to port. Throws SocketException (with the OS reason, e.g. "Address already in use") if the socket cannot be created, bound or listened on; the result is never null.
    YEET_API_AS("listenOnPort:") static ::Yeet::Core::NonNull<Socket> listenOnPort(int64_t port);

    // NET-1: bind a listening socket to a specific host/interface rather than
    // loopback-only. host "0.0.0.0" or "" -> all interfaces (INADDR_ANY); a
    // dotted-quad binds that address; a hostname is resolved. listenOnPort:
    // stays loopback-only for safe-by-default behaviour.
    /// Bind a listening socket to a specific host/interface and port ("0.0.0.0" or "" = all interfaces; a hostname is resolved). Throws SocketException if the host cannot be resolved or the socket cannot be bound or listened on; the result is never null.
    YEET_API_AS("listenOnHost:port:") static ::Yeet::Core::NonNull<Socket> listenOnHost(const ::std::string& host, int64_t port);

    /// Block for the next incoming connection on a listening socket and return it. Throws SocketException if the accept fails (the listener was closed or interrupted); the result is never null.
    /// @blocking
    YEET_API_AS("accept") ::Yeet::Core::NonNull<Socket> accept();

    /// Accept the next incoming connection, waiting at most timeout_ms; nil if none arrived in time (throws SocketException if the accept itself fails).
    /// @blocking
    YEET_API_AS("acceptTimeoutMs:") ::std::shared_ptr<Socket> acceptTimeoutMs(int64_t timeout_ms);

    /// Read one CRLF/LF-terminated line, with the terminator stripped; the line read so far at EOF ("" when nothing came); a stalled read under setReadTimeoutMs: throws, as does a line that reaches 1 MiB with no terminator.
    /// @blocking
    YEET_API_AS("readLine") ::std::string readLine();

    // ---- ASYNC-1: non-blocking mode + readiness handlers ----
    // Registering any handler implies non-blocking mode and registers this
    // socket's fd with EventLoop::shared(). The handler closures keep the
    // Socket alive (via shared_from_this) for as long as it is watched, so a
    // socket with a live handler is never collected out from under the loop.
    /// Put the socket into non-blocking mode (registering any handler implies this).
    YEET_API_AS("setNonBlocking:") void setNonBlocking(bool on = true);

    /// Register a handler called with each chunk of data as it arrives (non-blocking, libuv style).
    YEET_API_AS("onReadable:") YEET_LANE_CLOSURE(0, loop) YEET_CLOSURE_OWNER(0, Socket) void onReadable(::std::function<void(::Yeet::Core::Bytes)> cb);
    /// Register a handler called once each time the bytes queued by writeBytes: have all been handed to the kernel (the queue drained); between drains the socket is not watched for writability, so it never fires idly.
    YEET_API_AS("onWritable:") YEET_LANE_CLOSURE(0, loop) YEET_CLOSURE_OWNER(0, Socket) void onWritable(::std::function<void()> cb);
    /// Register a handler called when the connection closes.
    YEET_API_AS("onClose:") YEET_LANE_CLOSURE(0, loop) YEET_CLOSURE_OWNER(0, Socket) void onClose(::std::function<void()> cb);

    /// On a listening socket, register a handler called once per accepted connection.
    YEET_API_AS("onConnection:") YEET_LANE_CLOSURE(0, loop) YEET_CLOSURE_OWNER(0, Socket) void onConnection(::std::function<void(::std::shared_ptr<Socket>)> cb);

    /// Stop watching this socket on the event loop.
    YEET_API_AS("unwatch") void unwatch();

    // ---- B3, network half: the outbound buffer of a non-blocking socket ----
    // A write on a WATCHED (non-blocking) socket never blocks the lane and never fails on a
    // full kernel buffer: what send() does not take at once is queued, message by message, and
    // flushed when the fd is writable (Write interest is armed while anything is queued). The
    // queue is UNBOUNDED unless a limit is set; with a limit, the Broker's overflow vocabulary
    // applies to a slow peer exactly as it applies to a slow subscriber:
    // DropNewest drops the message being written, DropOldest sheds queued whole messages from
    // the front to make room (never a message partly on the wire), Disconnect closes the socket
    // (onClose: fires). Block is refused: a lane cannot wait on a peer. Dropped messages are
    // counted. Before  a write to a full peer sent part of the message, threw "Write
    // failed" and marked the socket disconnected (found by the Relay demo).
    /// Bound the outbound buffer of a non-blocking socket to `bytes` and choose what happens to a message that would exceed it: DropNewest, DropOldest or Disconnect (Block is refused — a lane cannot wait on a peer). 0 removes the bound. The bound counts only what this socket is holding back; bytes the kernel has already accepted into its own send buffer are not counted, and Linux grows that buffer to several megabytes on its own — so to drop a peer that has stopped reading, cap it first with setSendBufferSize: (for example 65536), or the limit is reached only megabytes later.
    /// @lane service
    YEET_API_AS("setOutboundLimit:policy:") void setOutboundLimit(int64_t bytes, ::Yeet::Foundation::ControlBus::BrokerOverflow policy);
    /// Bytes queued for the peer and not yet taken by the kernel.
    /// @lane service
    /// @query
    YEET_API int64_t outboundPending() const;
    /// Messages dropped by the outbound buffer's policy so far (DropNewest / DropOldest).
    /// @lane service
    /// @query
    YEET_API int64_t outboundDropped() const;

    // ---- Homelane ----
    // A Socket is a `handle`: one owner at a time, the lane it lives on (the `_yeet_home_lane`
    // word of rt::Homed — set at creation, rewritten when the socket is REGISTERED with a
    // reactor: from then on it lives where its fd is watched). Every non-`service` member is
    // used on that lane only (the compiler's H11 check). The `service` members above —
    // writeBytes:/writeString:, close, setOutboundLimit:policy:, and the two counters — may be
    // called from any lane; D11 says how: a MUTATING service member called off the home lane is
    // POSTED to the loop that owns the fd (one enqueue; the reactor does the work) and runs
    // inline on it, so the outbound queue, the handlers and the fd are touched by one thread
    // and `_outM` is gone; the two read-only counters are atomics (an ask-shaped read needs its
    // answer now). A dead peer is reported where the socket lives — onClose: — never as an
    // exception to a writer on another lane: a posted write that fails is dropped (the loop's
    // own hangup detection follows). `_closing` is set by an off-home close before the post, so
    // a write queued behind it fails fast instead of landing on a socket about to go.
    //
    // Spike 2 Q3 is the case this closes: relay's Hub (main) calling `close` on a socket whose
    // fd a reactor is reading (`yeet_net_sockets.cpp` unwatch vs _dispatch's recv) — TSan at
    // YEET_LANES=1 and 2, every run. With D11 the close runs on the reactor.
    //
    // a socket captured into a cross-lane body is adopted by that body's lane —
    // unless a reactor already watches its fd: then the registration was the move (§6.2) and
    // the reactor stays the owner, so the body's `service` sends post there and anything else
    // faults rather than racing the reactor. (Bundle 4's use-after-move analysis makes this
    // capture a compile error; until then this keeps it safe.) Hides rt::Homed's.
    void yeet_adopt_here() noexcept { if (!_loop) ::Yeet::Core::rt::Homed::yeet_adopt_here(); }

private:
    struct _OutMsg { ::std::string data; ::std::size_t off = 0; };   // off > 0: partly on the wire
    ::std::deque<_OutMsg> _outbound;                 // home lane only (D11)
    ::std::atomic<int64_t> _outPending{0};           // read by any lane (outboundPending), written on the home lane
    int64_t _outLimit = 0;                           // 0 = unbounded; home lane only
    ::Yeet::Foundation::ControlBus::BrokerOverflow _outPolicy = ::Yeet::Foundation::ControlBus::BrokerOverflow::DropNewest;
    ::std::atomic<int64_t> _outDropped{0};           // read by any lane (outboundDropped), written on the home lane
    ::std::atomic<bool> _closing{false};             // an off-home close is on its way (D11)
    bool _nonblocking = false;
    // D11: true when the caller must post rather than touch the socket: it is homed on a bound
    // lane that is not the calling thread's. An unhomed socket (created on the pool, or in a
    // program with no lanes) is single-owned and runs inline, as a blocking socket always did.
    bool _off_home() const noexcept { return _yeet_home_lane != nullptr && !_yeet_home_lane->is_current(); }
    // Post `fn(self)` to the loop that watches this socket (weak: a socket released before the
    // post runs owes nothing). Only meaningful once watched (`_loop` set); an unwatched socket
    // has no reactor and no concurrent reader, so its service members run inline.
    void _postToHome(::std::function<void(Socket&)> fn);
    void _closeOnHome();                             // the close itself, on the home lane
    void _writeNonBlocking(::std::string msg);       // queue-or-send (B3); home lane only
    bool _flushOutbound();                           // on the loop: send what the kernel takes; false = the socket died
    ::std::function<void(::Yeet::Core::Bytes)>                       _onReadable;
    ::std::function<void()>                            _onWritable;
    ::std::function<void()>                            _onClose;
    ::std::function<void(::std::shared_ptr<Socket>)>   _onConnection;
    // The loop this socket's fd is registered on — captured at first watch via
    // EventLoop::current() (the socket's lane), reused for re-watch and removeFd so
    // teardown always hits the SAME loop even from another thread. Lane 0's loop
    // (shared()) at one lane; nullptr until first watched.
    ::Yeet::Foundation::EventLoop::EventLoop* _loop = nullptr;
    bool _watching = false;
    // A watched listener keeps one descriptor in reserve: when the
    // process has none left, accept() fails, the pending connection stays in the kernel's
    // queue, the listener stays readable, and the loop used to redispatch it at once, for
    // ever — 822,384 passes and a full core in 500 ms, measured. With a reserve, the
    // listener gives it up, accepts the connection, closes it (the peer is told now, not
    // left to time out), and takes the reserve back: the queue drains and the loop sleeps.
    int _spareFd = -1;
    void _rewatch();              // (re)register with the loop from current handlers
    void _dispatch(uint32_t ready);
    void _postDrained();                             // one onWritable: for a write that never queued
};


// ---- UDP (datagram) sockets — NET-2 ----
//
// Connectionless datagram sockets. Blocking semantics, consistent with the
// blocking TCP Socket above. IPv4-first: the receive path requires a bind(),
// and the existing TCP listen path is AF_INET only, so UDPSocket matches that
// (IPv6 is a documented follow-up, not half-done here).
//
// `receive` must hand back bytes + source host + source port together. Yeet
// message sends are single-return, so that triple is bundled into a small
// `Datagram` value object — modelled on the existing MatchResult/Match value
// objects (plain value struct, fields surfaced to Yeet as property accessors
// via the manifest `properties` block: d.bytes / d.host / d.port).

// Datagram — value object carrying one received datagram + its sender.
class Datagram {
public:
    /// The received datagram's payload bytes.
    YEET_PROP ::Yeet::Core::Bytes         bytes;        // payload
    /// The sender's IP address, as a dotted-quad string.
    YEET_PROP ::std::string host;         // sender IP (dotted-quad string)
    /// The sender's port.
    YEET_PROP int64_t       port = 0;     // sender port

    Datagram() = default;
    Datagram(::Yeet::Core::Bytes b, ::std::string h, int64_t p)
        : bytes(::std::move(b)), host(::std::move(h)), port(p) {}
};

// UDPSocket — reference/handle object (shared_ptr, like Socket).
/// @lane handle
class UDPSocket : public ::std::enable_shared_from_this<UDPSocket>, public ::Yeet::Core::rt::Homed {
public:
int _fd = -1;

UDPSocket() = default;
~UDPSocket() { if (_fd >= 0) ::close(_fd); }

// FFI-2: the underlying OS socket descriptor, or -1 when closed.
/// The underlying OS socket descriptor, or -1 when closed.
/// @query
YEET_API int rawFd() const { return _fd; }

    /// Create an unbound UDP socket, usable for sending only.
    YEET_API_AS("new") static ::Yeet::Core::NonNull<UDPSocket> makeNew();

    /// Create a UDP socket bound to host:port for receiving ("0.0.0.0" = all interfaces). Throws SocketException if the host cannot be resolved or the socket cannot be bound.
    YEET_API_AS("boundToHost:port:") static ::Yeet::Core::NonNull<UDPSocket> boundToHost(const ::std::string& host, int64_t port);

    /// Send a datagram to host:port; returns the number of bytes sent (an empty payload is allowed).
    YEET_API_AS("sendBytes:toHost:port:") int64_t sendBytes(const ::Yeet::Core::Bytes& b, const ::std::string& host, int64_t port);

    /// Block for one datagram, using the default 65507-byte buffer.
    /// @blocking
    YEET_API_AS("receive") Datagram receive();

    /// Block for one datagram, capping the receive buffer at n bytes.
    /// @blocking
    YEET_API_AS("receiveMax:") Datagram receiveMax(int64_t n);

    // ---- NET-7: broadcast & multicast (kavik request #1 — LAN discovery) ----
    // Discovery beacons: a Zeroconf-style responder joins a multicast group and
    // answers "who-is <name>"; broadcast is the blunter fallback. Each throws
    // SocketException when the underlying setsockopt fails. IPv4, matching the
    // rest of UDPSocket.
    /// Allow sending to a broadcast address (SO_BROADCAST) — e.g. 255.255.255.255 or the subnet's x.y.z.255. Off by default; the kernel rejects broadcast sends without it (EACCES).
    YEET_API_AS("setBroadcast:") void setBroadcast(bool on);
    /// Join an IPv4 multicast group (e.g. "239.255.77.77") on all interfaces, so a bound socket receives the group's datagrams. Throws on an invalid group address or a kernel refusal.
    YEET_API_AS("joinMulticastGroup:") void joinMulticastGroup(const ::std::string& group);
    /// Leave a previously joined multicast group.
    YEET_API_AS("leaveMulticastGroup:") void leaveMulticastGroup(const ::std::string& group);
    /// Set the multicast TTL (IP_MULTICAST_TTL): 1 (the default) keeps datagrams link-local — right for LAN discovery.
    YEET_API_AS("setMulticastTTL:") void setMulticastTTL(int64_t ttl);
    /// Choose whether this host's own multicast sends loop back to local listeners (IP_MULTICAST_LOOP, on by default) — helps two processes on one machine find each other in testing.
    YEET_API_AS("setMulticastLoopback:") void setMulticastLoopback(bool on);

    /// Set the receive timeout in milliseconds (SO_RCVTIMEO; 0 clears it): a receive with nothing arriving then throws ("timed out") instead of blocking forever — a discovery client's bounded wait for replies.
    YEET_API_AS("setReceiveTimeoutMs:") void setReceiveTimeoutMs(int64_t ms);

    // ---- NET-7: the local end (kavik requests #2b/#3) ----
    /// The local (bound) port, read back from the kernel — so binding port 0 and reading the OS-assigned port works. 0 when unbound or closed.
    /// @query
    YEET_API int64_t localPort() const;
    /// The local address as a dotted-quad, read back from the kernel. "" when unbound or closed; "0.0.0.0" when bound to all interfaces (System.localAddresses names the real ones).
    /// @query
    YEET_API ::std::string localAddress() const;

    /// Close the socket. Idempotent — a double close is safe.
    YEET_API_AS("close") void close();
};

// ---- NET-5: TLS ----
//
// TLSSocket wraps a TCP connection in TLS. The client verifies the server's
// certificate against the system trust store and sends SNI; the server presents a
// certificate + key held in a TLSContext. Read/write are blocking and mirror
// Socket so TLSSocket is a near drop-in for secure protocols (custom RPC, secure
// MQTT, line protocols, WebSocket-over-TLS). OpenSSL handle types are
// forward-declared at global scope above, so this stays out of non-TLS programs.

// Server-side TLS configuration: load a PEM certificate chain + private key once,
// then accept many connections with it.
/// @lane service
class TLSContext {
public:
    ::ssl_ctx_st* _ctx = nullptr;
    TLSContext() = default;
    ~TLSContext();

    /// Load a PEM certificate chain and private key into a reusable server TLS context; throws on load failure. The key file must not be passphrase-protected: an encrypted key is refused (it is never prompted for).
    YEET_API_AS("serverWithCertFile:keyFile:") static ::Yeet::Core::NonNull<TLSContext> serverWithCertFile(const ::std::string& certFile,
                                                            const ::std::string& keyFile);

    // NET-6: an in-memory server context — no PEM files on disk. Pairs with
    // Certificate selfSignedWith:subject:days: (Crypto), so the SSH-model server
    // (self-signed cert, clients pin the fingerprint) is three sends end to end.
    /// Build a reusable server TLS context from an in-memory certificate and its key pair (no files). The key pair must hold the private key matching the certificate; throws on a mismatch or load failure.
    YEET_API_AS("serverWithCertificate:key:")
    static ::Yeet::Core::NonNull<TLSContext> serverWithCertificate(const ::std::shared_ptr<::Yeet::Foundation::Crypto::Certificate>& cert,
                                                                   const ::std::shared_ptr<::Yeet::Foundation::Crypto::KeyPair>& key);
};

// @lane-ok: the resource (fd + SSL) is owned by the TLSStream this holds, a `handle` in
// Foundation.TLS; L1 resolves a shared_ptr's target lane_kind only within this module, so
// it cannot see the target is handle-kind (HOMELANE-design §6.3).
/// @lane handle
class TLSSocket : public ::std::enable_shared_from_this<TLSSocket>, public ::Yeet::Core::rt::Homed {
public:
    // The TLS transport now lives in Foundation.TLS (so modules in other packages can
    // reuse it). TLSSocket is a thin wrapper that keeps this module's public API and its
    // SocketException contract, forwarding all I/O to the stream.
    ::std::shared_ptr<::Yeet::Foundation::TLS::TLSStream> _stream;

    TLSSocket() = default;
    ~TLSSocket() = default;

    // --- client ---
    /// Client: TCP connect plus TLS handshake, verifying that the server's certificate chains to the system trust store AND was issued for `host` — a name, or an IP address (matched against the certificate's IP subjectAltName). SNI = host when it is a name. Throws on failure.
    /// @blocking
    YEET_API_AS("connect:port:") static ::Yeet::Core::NonNull<TLSSocket> connect(const ::std::string& host, int64_t port);
    /// Client connect where verify=false accepts any/self-signed certificate (testing or pinned out of band). Throws on failure.
    /// @blocking
    YEET_API_AS("connect:port:verify:") static ::Yeet::Core::NonNull<TLSSocket> connectVerify(const ::std::string& host, int64_t port, bool verify);

    // --- server ---
    /// Server: accept the next connection on a listening socket and run the TLS server handshake using the given context. Throws on failure.
    /// @blocking
    YEET_API_AS("acceptOn:context:") static ::Yeet::Core::NonNull<TLSSocket> acceptOn(::std::shared_ptr<Socket> listener,
                                                 ::std::shared_ptr<TLSContext> ctx);
    /// The same, with a limit on how long this one client may take over the TLS handshake, in milliseconds (1 to 3600000; acceptOn:context: allows 30000). The handshake runs on the accepting thread, so a client that connects and sends nothing delays other connections for this long — give a few seconds on a server exposed to untrusted clients. Reads and writes on the established connection keep their own 30-second limit.
    /// @blocking
    YEET_API_AS("acceptOn:context:handshakeTimeoutMs:") static ::Yeet::Core::NonNull<TLSSocket> acceptOnWithTimeout(::std::shared_ptr<Socket> listener,
                                                 ::std::shared_ptr<TLSContext> ctx, int64_t handshakeTimeoutMs);

    /// Read exactly n bytes over TLS (blocking until they arrive); raises on a negative n, one above 1 GiB, a timeout, EOF before n, or a closed socket.
    /// @blocking
    YEET_API_AS("readBytes:") ::Yeet::Core::Bytes readBytes(int64_t n);
    /// Read UP TO n bytes over TLS in one read: fewer than n when that is all that has arrived, empty only at a clean EOF (the peer's TLS close), raising on a timeout, an error, a connection cut without a TLS close, or a closed socket.
    /// @blocking
    YEET_API_AS("readSome:") ::Yeet::Core::Bytes readSome(int64_t n);
    /// Write all the given bytes over TLS; raises if the socket is closed or the write fails.
    YEET_API_AS("writeBytes:") void  writeBytes(const ::Yeet::Core::Bytes& b);
    /// Write a string over TLS.
    YEET_API_AS("writeString:") void  writeString(const ::std::string& s);
    /// Close the TLS connection. Idempotent.
    YEET_API_AS("close") void  close();                     // idempotent
    /// Set how long a read may wait for the peer, in milliseconds; 0 means no limit. A new TLS socket allows 30000 (30 seconds): a read that waits longer raises. Raise it, or, for a connection that is expected to sit idle. Throws on a negative value or a closed socket.
    YEET_API_AS("setReadTimeoutMs:") void setReadTimeoutMs(int64_t ms);
    /// Set how long a write may wait for the peer to take the data, in milliseconds; 0 means no limit. A new TLS socket allows 30000 (30 seconds). Throws on a negative value or a closed socket.
    YEET_API_AS("setWriteTimeoutMs:") void setWriteTimeoutMs(int64_t ms);
    /// The underlying OS socket descriptor, or -1 when closed.
    /// @query
    YEET_API int   rawFd() const { return _stream ? _stream->rawFd() : -1; }

    // NET-6: the peer's certificate, for TOFU pinning (check its
    // fingerprintSHA256 against the stored pin after a verify:false connect).
    /// The certificate the peer presented in the handshake, or nil when there is none (closed socket, or a server-side socket whose client sent no certificate). A client that connected with verify:false pins its fingerprint here.
    YEET_API_AS("peerCertificate") ::std::shared_ptr<::Yeet::Foundation::Crypto::Certificate> peerCertificate() const;
};

// UnixSocket (AF_UNIX local IPC) lives in the OS module (yeet_foundation_os.h).


}  // namespace Yeet::Net::Sockets

// Module-local scaffolding; leave no unprefixed macro behind (contract R3).
#undef YEET_API
#undef YEET_API_AS
#undef YEET_PROP
#undef YEET_LANE_CLOSURE
#undef YEET_CLOSURE_OWNER
