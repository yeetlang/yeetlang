// yeet_net_websocket.h — Yeet Standard Library: WebSockets (PROTO-1 + PROTO-4)
// Yeet usage: import Yeet.Net.WebSocket: <names>;
//
// A ws:// and wss:// client and server. The RFC 6455 frame protocol — text/
// binary messages, fragmentation reassembly, ping/pong, the close handshake —
// is transport-agnostic and shared verbatim across plain and TLS connections.
// Client frames are masked, server frames are not, per RFC 6455.
//
// Transport: WebSocketConn talks to a WSTransport rather than a concrete socket.
// WSPlainTransport wraps a net Socket (ws://); WSTlsTransport wraps a net
// TLSSocket (wss://). Adding TLS therefore added no new dependency — the net
// module already links OpenSSL for TLSSocket/TLSContext.
// SPDX-License-Identifier: GPL-3.0-or-later WITH Yeet-Runtime-Library-Exception-1.0
// Part of the Yeet Runtime Library: GPLv3 with the Yeet Runtime Library Exception
// (LICENSE.RUNTIME-EXCEPTION at the repository root). A program built with Yeet may
// include this code and be distributed under terms of its author's choice.
#pragma once

#include <chrono>
#include "yeet_core.h"
#include "yeet_net_sockets.h"
#include <string>
#include <memory>
#include <mutex>
#include <atomic>

// Yeet API breadcrumb macros — defined AFTER the includes (R3 / §5.9): yeet_net_sockets.h
// is itself converted to marks and #undefs YEET_API at its end, so defining ours earlier
// would let that #undef remove it. No-ops in a normal build.
//
// Return nullability (null-safety, Option A): this module's stub sets
// "derive_ptr_nullability", so a return's nullability is carried by its C++ TYPE, not
// by a mark — a bare ::std::shared_ptr<T> return is nullable (Yeet sees `T?`); a
// ::Yeet::Core::NonNull<T> return is non-optional (`T`).
// connect*/accept* throw on failure (NonNull — a failed handshake is an error with a reason);
// receive is the one bare return: nil when the peer closes (an honest absence).
#if defined(YEET_GENERATING)
  #define YEET_API          [[clang::annotate("yeet:api")]]
  #define YEET_API_AS(sel)  [[clang::annotate("yeet:api:as=" sel)]]
#else
  #define YEET_API
  #define YEET_API_AS(sel)
#endif

namespace Yeet::Net::WebSocket {

// ── transport abstraction ─────────────────────────────────────────────────────
// The frame/handshake code uses only these primitives, so the same logic runs
// over a plain Socket or a TLSSocket. readLine() is provided here (built on
// readBytes) because TLSSocket has no line reader of its own. Internal: unexported.
class WSTransport {
public:
    virtual ~WSTransport() = default;
    // "up to n": one underlying read, may return fewer; callers fill via a loop.
    // Backed by the sockets' readSome — readBytes now means
    // exactly-n on both Socket and TLSSocket, which is the wrong primitive here.
    virtual ::Yeet::Core::Bytes readSome(int64_t n) = 0;
    virtual void  writeBytes(const ::Yeet::Core::Bytes& b) = 0;
    virtual void  writeString(const ::std::string& s) = 0;
    virtual void  close() = 0;
    virtual int   rawFd() const = 0;

    // Read one CRLF/LF-terminated line (terminator stripped). Reads the socket in
    // chunks into _rbuf rather than one byte per syscall; any bytes past the line's
    // '\n' stay in _rbuf and are handed out by read_n, so the frame stream
    // after the handshake is left intact for framing.
    ::std::string readLine();
    // While the opening handshake is in progress: when it must be finished by (W-2).
    // readLine enforces it, so a peer cannot stretch the handshake by sending a byte
    // just inside each read's own deadline.
    bool _handshaking = false;
    ::std::chrono::steady_clock::time_point _handshakeDeadline{};
    // Bytes pulled from the socket but not yet handed out (handshake over-read, then
    // drained by read_n before it reads the socket). _rpos is the read cursor;
    // [_rpos, size()) is unread.
    ::std::string _rbuf;
    ::std::size_t _rpos = 0;
};
using WSTransportPtr = ::std::shared_ptr<WSTransport>;

class WSPlainTransport : public WSTransport {
public:
    ::std::shared_ptr<::Yeet::Net::Sockets::Socket> _s;
    explicit WSPlainTransport(::std::shared_ptr<::Yeet::Net::Sockets::Socket> s) : _s(::std::move(s)) {}
    ::Yeet::Core::Bytes readSome(int64_t n) override         { return _s->readSome(n); }
    void  writeBytes(const ::Yeet::Core::Bytes& b) override  { _s->writeBytes(b); }
    void  writeString(const ::std::string& s) override { _s->writeString(s); }
    void  close() override                     { if (_s) _s->close(); }
    int   rawFd() const override               { return _s ? _s->rawFd() : -1; }
};

class WSTlsTransport : public WSTransport {
public:
    ::std::shared_ptr<::Yeet::Net::Sockets::TLSSocket> _s;
    explicit WSTlsTransport(::std::shared_ptr<::Yeet::Net::Sockets::TLSSocket> s) : _s(::std::move(s)) {}
    ::Yeet::Core::Bytes readSome(int64_t n) override         { return _s->readSome(n); }    // single SSL_read; may be < n
    void  writeBytes(const ::Yeet::Core::Bytes& b) override  { _s->writeBytes(b); }
    void  writeString(const ::std::string& s) override { _s->writeString(s); }
    void  close() override                     { if (_s) _s->close(); }
    int   rawFd() const override               { return _s ? _s->rawFd() : -1; }
};

// A received data message. receive() never hands back control frames (ping/
// pong/close are handled internally), only text or binary.
/// @lane record
class WebSocketMessage {
public:
    bool _isText = false;
    ::std::string _text;
    ::Yeet::Core::Bytes _bytes;

    /// True when this message arrived as a text (UTF-8) frame.
    YEET_API_AS("isText")   bool          isText()   const { return _isText; }
    /// True when this message arrived as a binary frame.
    YEET_API_AS("isBinary") bool          isBinary() const { return !_isText; }
    /// The payload decoded as text; empty for a binary message.
    YEET_API_AS("text")     ::std::string text()     const { return _text; }
    /// The payload as raw bytes.
    YEET_API_AS("bytes")    ::Yeet::Core::Bytes         bytes()    const { return _bytes; }
};
using WebSocketMessagePtr = ::std::shared_ptr<WebSocketMessage>;

/// @lane handle
class WebSocketConn : public ::std::enable_shared_from_this<WebSocketConn>, public ::Yeet::Core::rt::Homed {
public:
    WSTransportPtr _sock;       // plain or TLS transport
    bool _isClient = false;
    // Homelane phase 1: `close` is a `service` member (any lane) and writes this while receive /
    // isOpen read it on the home lane — atomic, so the frame write stays the only locked part.
    ::std::atomic<bool> _open{false};

    /// Send a text (UTF-8) message to the peer.
    /// @lane service
    YEET_API_AS("sendText:")   void sendText(const ::std::string& s);
    /// Send a binary message to the peer.
    /// @lane service
    YEET_API_AS("sendBinary:") void sendBinary(const ::Yeet::Core::Bytes& b);

    /// Block for the next text or binary message, for as long as it takes (an open connection may be quiet; TCP keepalive ends one whose peer has silently vanished, after about two and a half minutes); nil when the peer closes, the connection drops, or the peer breaks the protocol (a text message that is not UTF-8, a reserved opcode, a malformed fragment sequence). Ping is answered with pong and close is echoed, transparently.
    /// @blocking
    YEET_API_AS("receive") WebSocketMessagePtr receive();

    /// Send a zero-payload ping; the peer's pong is handled internally.
    /// @lane service
    YEET_API_AS("ping")  void ping();                 // zero-payload ping
    /// Close the connection: send a close frame, then shut the TCP connection down. Idempotent. A receive blocked on another lane returns nil.
    /// @lane service
    YEET_API_AS("close") void close();                // send a close frame (idempotent)
    /// Whether the connection is still open — no close frame has been sent or received.
    YEET_API bool get_isOpen() const { return _open.load(::std::memory_order_relaxed); }

    // internals
    bool _readFrame(int& opcode, bool& fin, ::std::string& payload);
    void _fail();               // a protocol violation or a dead transport: mark closed and shut the connection down
    void _writeFrame(int opcode, const ::std::string& payload);
    // ADV-§3 Med: receive() writes PONG/CLOSE control frames while another thread may
    // be in sendText/sendBinary, and OpenSSL's SSL* is not thread-safe — interleaved
    // frames corrupt the stream. Every _writeFrame takes this lock to serialize writes.
    ::std::mutex _write_mtx;
};
using WebSocketConnPtr = ::std::shared_ptr<WebSocketConn>;

// A pending server-side handshake: the client's upgrade
// request, read but not yet answered, so the server can inspect the request path,
// the Origin header (to refuse cross-site WebSocket hijacking on a browser-facing
// endpoint) and any cookie/token header, then choose to accept or refuse. Obtained
// from WebSocket.readRequest: / readRequestSecure:.
/// @lane handle
class WebSocketRequest : public ::Yeet::Core::rt::Homed {
public:
    WSTransportPtr _transport;
    ::std::string  _method;
    ::std::string  _path;
    ::std::vector<::std::string> _headers;   // raw "Name: value" lines
    bool _answered = false;

    /// The request-target path from the request line ("GET /chat?x=1 HTTP/1.1" -> "/chat?x=1").
    YEET_API_AS("path")   ::std::string path()   const { return _path; }
    /// The HTTP method of the request line (a valid upgrade is always "GET").
    YEET_API_AS("method") ::std::string method() const { return _method; }
    /// A request header by name (case-insensitive); "" when it is absent.
    YEET_API_AS("header:") ::std::string header(const ::std::string& name) const;
    /// The Origin header (the page that opened the socket); "" when absent. Compare it
    /// against an allow-list to refuse cross-site WebSocket hijacking.
    YEET_API_AS("origin") ::std::string origin() const { return header("Origin"); }
    /// Every request header, each a raw "Name: value" line.
    YEET_API_AS("headers") ::std::vector<::std::string> headers() const { return _headers; }
    /// Complete the handshake: validate the upgrade and reply 101 Switching Protocols.
    /// Throws if it is not a valid WebSocket upgrade. Call accept OR refuse, once.
    /// @blocking
    YEET_API_AS("accept") ::Yeet::Core::NonNull<WebSocketConn> accept();
    /// Decline the handshake: reply 403 Forbidden and close. Call accept OR refuse, once.
    /// @blocking
    YEET_API_AS("refuse") void refuse();
};
using WebSocketRequestPtr = ::std::shared_ptr<WebSocketRequest>;

// Static entry point.
class WebSocket {
public:
    /// Client: parse a ws://host[:port][/path] or wss://host[:port][/path] URL,
    /// connect (TCP for ws, TCP+TLS for wss, default ports 80/443) and run the
    /// upgrade handshake (verifying Sec-WebSocket-Accept), which is given 30 seconds.
    /// wss:// verifies the server certificate against the system trust store and
    /// that it was issued for the host. A URL containing a space or a control
    /// character is refused. Throws (a Core Exception naming the step: bad URL, the
    /// socket/TLS error, or a rejected upgrade) on failure; the result is never null.
    /// @blocking
    YEET_API_AS("connect:") static ::Yeet::Core::NonNull<WebSocketConn> connect(const ::std::string& url);

    /// Like connect:, but for a wss:// URL the verify flag can disable certificate
    /// verification (self-signed, pinned out of band, or testing). Ignored for ws://.
    /// Throws on failure like connect:; the result is never null.
    /// @blocking
    YEET_API_AS("connectVerify:verify:") static ::Yeet::Core::NonNull<WebSocketConn> connectVerify(const ::std::string& url, bool verify);

    /// Server: read the client's upgrade request on a freshly accepted TCP socket
    /// and reply 101 Switching Protocols. Throws (a Core Exception) if the request
    /// is not a valid WebSocket upgrade or the socket is nil; the result is never null.
    /// This answers the upgrade at once without inspecting the Origin header, so on a
    /// browser-facing endpoint use readRequest: instead and check origin() against an
    /// allow-list before accepting, to refuse cross-site WebSocket hijacking.
    /// @blocking
    YEET_API_AS("accept:") static ::Yeet::Core::NonNull<WebSocketConn> accept(::std::shared_ptr<::Yeet::Net::Sockets::Socket> sock);

    /// Server (wss://): run the same upgrade handshake over an already-established
    /// TLS socket (e.g. from TLSSocket acceptOn:context:). Throws if the request is
    /// not a valid WebSocket upgrade or the socket is nil; the result is never null.
    /// Like accept:, this answers without inspecting the Origin header, so on a
    /// browser-facing endpoint use readRequestSecure: instead and check origin()
    /// against an allow-list before accepting, to refuse cross-site WebSocket hijacking.
    YEET_API_AS("acceptSecure:") static ::Yeet::Core::NonNull<WebSocketConn> acceptSecure(::std::shared_ptr<::Yeet::Net::Sockets::TLSSocket> sock);

    /// Server: read the client's upgrade request on a freshly accepted TCP socket
    /// WITHOUT answering it, so the server can inspect Origin / path / headers and
    /// then [request accept] or [request refuse]. Throws if the
    /// socket is nil; the result is never null.
    /// @blocking
    YEET_API_AS("readRequest:") static ::Yeet::Core::NonNull<WebSocketRequest> readRequest(::std::shared_ptr<::Yeet::Net::Sockets::Socket> sock);

    /// Server (wss://): the same, over an already-established TLS socket.
    /// @blocking
    YEET_API_AS("readRequestSecure:") static ::Yeet::Core::NonNull<WebSocketRequest> readRequestSecure(::std::shared_ptr<::Yeet::Net::Sockets::TLSSocket> sock);
    /// Set, for the whole process, how long an opening handshake may take on either side, in milliseconds (default 30000; 1 to 3600000). A server handshakes on the thread that called accept: or readRequest:, so a client that connects and sends nothing holds it for this long — lower it on a server exposed to untrusted clients.
    YEET_API_AS("setHandshakeTimeoutMs:") static void setHandshakeTimeoutMs(int64_t ms);
};

// Internal/testing hook: the RFC 6455 §1.3 accept-key derivation (SHA-1 of the
// client key + magic GUID, base64-encoded). Exposed so it can be checked
// against the spec's published vector, independent of any self-consistent loop.
::std::string _ws_accept_key(const ::std::string& clientKey);

}  // namespace Yeet::Net::WebSocket

// Module-local scaffolding; leave no unprefixed macro behind (contract R3).
#undef YEET_API
#undef YEET_API_AS
